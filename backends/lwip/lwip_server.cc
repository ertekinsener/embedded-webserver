// webserver::Server on lwIP's raw/altcp API (backend "lwip"), with the
// shared HTTP/1.1 stream parser (detail::HttpConnection).
//
// Every callback runs in lwIP's context. One response is queued at a time:
// its head and dynamic body are copied into lwIP (TCP_WRITE_FLAG_COPY), an
// embedded file is referenced in place; what does not fit the send buffer
// follows from the sent callback. Connections whose request completes
// meanwhile wait for the response. Bytes after a complete request stay in
// their pbuf (and the TCP window shut) until that response is out.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

#include "logging/logger.h"
#include "lwip/altcp.h"
#include "lwip/err.h"
#include "lwip/ip_addr.h"
#include "lwip/pbuf.h"
#include "lwip/tcp.h"
#include "webserver/detail/http_connection.h"
#include "webserver/server.h"

namespace webserver {
namespace detail {
namespace {

// The poll callback's interval in TCP coarse timer ticks (500 ms): 1 s.
constexpr std::uint8_t kPollInterval = 2;

}  // namespace

struct BackendAccess {
  static BackendState& State(LwipConnection& connection) noexcept {
    return connection.server->state_;
  }

  static void Detach(altcp_pcb* pcb) noexcept {
    altcp_arg(pcb, nullptr);
    altcp_recv(pcb, nullptr);
    altcp_sent(pcb, nullptr);
    altcp_err(pcb, nullptr);
    altcp_poll(pcb, nullptr, 0);
  }

  // Forgets the connection (its PCB is closed, aborted or already freed)
  // and gives the response to a waiting one.
  static void Release(LwipConnection& connection) noexcept {
    BackendState& state = State(connection);
    if (connection.input != nullptr) {
      pbuf_free(connection.input);
      connection.input = nullptr;
    }
    connection.pcb = nullptr;
    connection.waiting = false;
    if (state.owner == &connection) {
      state.owner = nullptr;
      ServeWaiting(state);
    }
  }

  // ERR_ABRT if the PCB had to be aborted (to return from a callback).
  static err_t Close(LwipConnection& connection) noexcept {
    altcp_pcb* const pcb = connection.pcb;
    Detach(pcb);
    Release(connection);
    if (altcp_close(pcb) != ERR_OK) {
      altcp_abort(pcb);
      return ERR_ABRT;
    }
    return ERR_OK;
  }

  static err_t Abort(LwipConnection& connection) noexcept {
    altcp_pcb* const pcb = connection.pcb;
    Detach(pcb);
    Release(connection);
    altcp_abort(pcb);
    return ERR_ABRT;
  }

  static void ServeWaiting(BackendState& state) noexcept {
    for (LwipConnection& other : state.connections) {
      if (state.owner != nullptr) {
        return;
      }
      if (other.pcb != nullptr && other.waiting) {
        other.waiting = false;
        static_cast<void>(Process(other));
      }
    }
  }

  // Feeds what was received to the parser and answers a complete request.
  static err_t Process(LwipConnection& connection) noexcept {
    while (connection.input != nullptr &&
           connection.parser.state() == HttpConnection::State::kReading) {
      pbuf* const first = connection.input;
      const std::span<const std::uint8_t> data(
          static_cast<const std::uint8_t*>(first->payload), first->len);
      const std::size_t used = connection.parser.Feed(data);
      connection.input = pbuf_free_header(first, static_cast<u16_t>(used));
      altcp_recved(connection.pcb, static_cast<u16_t>(used));
      if (used < data.size()) {
        break;  // The rest belongs to the next request.
      }
    }
    if (connection.parser.state() == HttpConnection::State::kReading) {
      return ERR_OK;
    }
    return Respond(connection);
  }

  static err_t Respond(LwipConnection& connection) noexcept {
    BackendState& state = State(connection);
    if (state.owner != nullptr) {
      connection.waiting = true;
      return ERR_OK;
    }
    state.owner = &connection;
    HttpResponse& response = state.response;
    response.Reset();
    connection.parser.Respond(connection.server->http_, response);
    connection.keep_alive = connection.parser.keep_alive();
    state.head_left = FormatResponseHead(response, connection.keep_alive, state.head);
    state.body_left = response.body();
    const std::span<std::uint8_t> buffer = response.buffer();
    state.copy_body = state.body_left.data() >= buffer.data() &&
                      state.body_left.data() < buffer.data() + buffer.size();
    if (state.head_left.empty()) {
      return Abort(connection);  // Cannot happen with kMaxResponseHeadSize.
    }
    return Send(connection);
  }

  // Queues as much of the response as the send buffer takes.
  static err_t Send(LwipConnection& connection) noexcept {
    BackendState& state = State(connection);
    altcp_pcb* const pcb = connection.pcb;
    while (!state.head_left.empty() || !state.body_left.empty()) {
      const bool head = !state.head_left.empty();
      const std::size_t left = head ? state.head_left.size() : state.body_left.size();
      const void* data = head ? static_cast<const void*>(state.head_left.data())
                              : static_cast<const void*>(state.body_left.data());
      const std::size_t room = altcp_sndbuf(pcb);
      if (room == 0) {
        break;
      }
      const auto count = static_cast<u16_t>(std::min<std::size_t>({left, room, 0xFFFF}));
      u8_t flags = head || state.copy_body ? TCP_WRITE_FLAG_COPY : 0;
      if (count < left || (head && !state.body_left.empty())) {
        flags |= TCP_WRITE_FLAG_MORE;
      }
      const err_t error = altcp_write(pcb, data, count, flags);
      if (error == ERR_MEM) {
        break;  // The queue is full; the sent callback continues.
      }
      if (error != ERR_OK) {
        return Abort(connection);
      }
      if (head) {
        state.head_left.remove_prefix(count);
      } else {
        state.body_left = state.body_left.subspan(count);
      }
    }
    static_cast<void>(altcp_output(pcb));
    if (!state.head_left.empty() || !state.body_left.empty()) {
      return ERR_OK;
    }
    // All queued: the response is free again.
    state.owner = nullptr;
    if (!connection.keep_alive) {
      const err_t closed = Close(connection);  // Sends what is queued, then FIN.
      ServeWaiting(state);
      return closed;
    }
    connection.parser.Reset();
    connection.idle_polls = 0;
    ServeWaiting(state);
    if (connection.input == nullptr) {
      return ERR_OK;
    }
    if (state.owner == nullptr) {
      return Process(connection);  // A pipelined request.
    }
    connection.waiting = true;  // Parsed when the response is free.
    return ERR_OK;
  }

  static err_t Accept(void* arg, altcp_pcb* pcb, err_t error) {
    if (error != ERR_OK || pcb == nullptr || arg == nullptr) {
      return ERR_VAL;
    }
    Server& server = *static_cast<Server*>(arg);
    auto& connections = server.state_.connections;
    const auto free = std::ranges::find(connections, nullptr, &LwipConnection::pcb);
    if (free == connections.end()) {
      altcp_abort(pcb);
      return ERR_ABRT;
    }
    LwipConnection& connection = *free;
    connection.server = &server;
    connection.pcb = pcb;
    connection.parser.Reset();
    connection.input = nullptr;
    connection.keep_alive = false;
    connection.waiting = false;
    connection.idle_polls = 0;
    altcp_arg(pcb, &connection);
    altcp_recv(pcb, &Received);
    altcp_sent(pcb, &Sent);
    altcp_err(pcb, &Failed);
    altcp_poll(pcb, &Poll, kPollInterval);
    // The head and the body go out as written, not held back for more.
    altcp_nagle_disable(pcb);
    return ERR_OK;
  }

  static err_t Received(void* arg, altcp_pcb* /*pcb*/, pbuf* p, err_t error) {
    LwipConnection& connection = *static_cast<LwipConnection*>(arg);
    if (p == nullptr) {
      return Close(connection);  // The client closed its side.
    }
    if (error != ERR_OK) {
      pbuf_free(p);
      return error;
    }
    connection.idle_polls = 0;
    if (connection.input != nullptr) {
      pbuf_cat(connection.input, p);  // Behind bytes not parsed yet.
    } else {
      connection.input = p;
    }
    if (State(connection).owner == &connection) {
      return ERR_OK;  // Parsed once this connection's response is out.
    }
    return Process(connection);
  }

  static err_t Sent(void* arg, altcp_pcb* /*pcb*/, u16_t /*length*/) {
    LwipConnection& connection = *static_cast<LwipConnection*>(arg);
    connection.idle_polls = 0;
    if (State(connection).owner == &connection) {
      return Send(connection);
    }
    return ERR_OK;
  }

  static err_t Poll(void* arg, altcp_pcb* /*pcb*/) {
    LwipConnection& connection = *static_cast<LwipConnection*>(arg);
    BackendState& state = State(connection);
    if (state.owner == &connection) {
      return Send(connection);  // In case a write failed for memory.
    }
    ++connection.idle_polls;
    const std::uint32_t idle_s = connection.idle_polls * kPollInterval / 2;
    if (!connection.waiting && idle_s >= connection.server->config_.idle_timeout_s) {
      return Close(connection);
    }
    return ERR_OK;
  }

  // The PCB is freed already.
  static void Failed(void* arg, err_t /*error*/) {
    if (arg != nullptr) {
      Release(*static_cast<LwipConnection*>(arg));
    }
  }
};

}  // namespace detail

std::expected<void, ServerError> Server::Start() noexcept {
  if (state_.listener != nullptr) {
    return std::unexpected(ServerError::kAlreadyStarted);
  }
  if (auto checked = CheckRoutes(); !checked) {
    return checked;
  }
#if LWIP_ALTCP
  altcp_pcb* const pcb = altcp_new_ip_type(config_.allocator, IPADDR_TYPE_ANY);
#else
  altcp_pcb* const pcb = altcp_new_ip_type(nullptr, IPADDR_TYPE_ANY);
#endif
  if (pcb == nullptr) {
    return std::unexpected(ServerError::kStack);
  }
  if (const err_t error = altcp_bind(pcb, IP_ANY_TYPE, config_.port); error != ERR_OK) {
    logging::Error("web", "cannot bind port {}: {}", config_.port, static_cast<int>(error));
    altcp_abort(pcb);
    return std::unexpected(ServerError::kStack);
  }
  altcp_pcb* const listener =
      altcp_listen_with_backlog(pcb, WEBSERVER_LWIP_MAX_CONNECTIONS);
  if (listener == nullptr) {
    altcp_abort(pcb);
    return std::unexpected(ServerError::kStack);
  }
  ip_addr_t address;
  u16_t port = config_.port;
#if LWIP_ALTCP
  static_cast<void>(altcp_get_tcp_addrinfo(listener, 1, &address, &port));
#else
  // lwIP 2.2.1 maps altcp_get_tcp_addrinfo to tcp_get_tcp_addrinfo, which
  // does not exist; the function is tcp_tcp_get_tcp_addrinfo.
  static_cast<void>(tcp_tcp_get_tcp_addrinfo(listener, 1, &address, &port));
#endif
  state_.listener = listener;
  state_.port = port;
  altcp_arg(listener, this);
  altcp_accept(listener, &detail::BackendAccess::Accept);
  logging::Info("web", "listening on port {}", state_.port);
  return {};
}

void Server::Stop() noexcept {
  if (state_.listener == nullptr) {
    return;
  }
  // Nothing may start responding while the connections go.
  state_.owner = nullptr;
  for (detail::LwipConnection& connection : state_.connections) {
    connection.waiting = false;
  }
  for (detail::LwipConnection& connection : state_.connections) {
    if (connection.pcb != nullptr) {
      static_cast<void>(detail::BackendAccess::Abort(connection));
    }
  }
  altcp_arg(state_.listener, nullptr);
  altcp_accept(state_.listener, nullptr);
  if (altcp_close(state_.listener) != ERR_OK) {
    altcp_abort(state_.listener);
  }
  state_.listener = nullptr;
  state_.owner = nullptr;
}

std::uint16_t Server::port() const noexcept {
  return state_.listener != nullptr ? state_.port : config_.port;
}

}  // namespace webserver
