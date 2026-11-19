// webserver::Server on BSD sockets (backend "posix").

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

#include "logging/logger.h"
#include "webserver/detail/http_connection.h"
#include "webserver/server.h"

namespace webserver {
namespace detail {

struct BackendAccess {
  static bool SendAll(int socket, std::span<const std::uint8_t> data) noexcept {
    while (!data.empty()) {
      const ssize_t sent =
          ::send(socket, data.data(), data.size(), MSG_NOSIGNAL);
      if (sent <= 0) {
        return false;
      }
      data = data.subspan(static_cast<std::size_t>(sent));
    }
    return true;
  }

  // One request per connection: read it, answer it, close.
  static void Serve(Server& server, int client) noexcept {
    BackendState& state = server.state_;
    state.connection.Reset();
    state.response.Reset();
    std::array<std::uint8_t, 1024> chunk;
    while (state.connection.state() == HttpConnection::State::kReading) {
      const ssize_t count = ::recv(client, chunk.data(), chunk.size(), 0);
      if (count <= 0) {
        return;
      }
      state.connection.Feed(
          std::span(chunk).first(static_cast<std::size_t>(count)));
    }
    state.connection.Respond(server.http_, state.response);
    std::array<char, kMaxResponseHeadSize> head_buffer;
    const std::string_view head =
        FormatResponseHead(state.response, false, head_buffer);
    if (head.empty() ||
        !SendAll(client, {reinterpret_cast<const std::uint8_t*>(head.data()),
                          head.size()})) {
      return;
    }
    static_cast<void>(SendAll(client, state.response.body()));
  }

  static void* Run(void* argument) noexcept {
    Server& server = *static_cast<Server*>(argument);
    while (server.state_.running.load()) {
      const int client = ::accept(server.state_.listener, nullptr, nullptr);
      if (client < 0) {
        break;  // Stop() closed the listener, or a real error.
      }
      Serve(server, client);
      ::close(client);
    }
    return nullptr;
  }
};

}  // namespace detail

std::expected<void, ServerError> Server::Start() noexcept {
  if (state_.running.load()) {
    return std::unexpected(ServerError::kAlreadyStarted);
  }
  if (auto checked = CheckRoutes(); !checked) {
    return checked;
  }
  const int listener = ::socket(AF_INET, SOCK_STREAM, 0);
  if (listener < 0) {
    return std::unexpected(ServerError::kStack);
  }
  const int reuse = 1;
  ::setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr =
      htonl(config_.loopback_only ? INADDR_LOOPBACK : INADDR_ANY);
  address.sin_port = htons(config_.port);
  socklen_t length = sizeof(address);
  if (::bind(listener, reinterpret_cast<const sockaddr*>(&address),
             sizeof(address)) != 0 ||
      ::listen(listener, 8) != 0 ||
      ::getsockname(listener, reinterpret_cast<sockaddr*>(&address),
                    &length) != 0) {
    logging::Error("web", "cannot listen on port {}", config_.port);
    ::close(listener);
    return std::unexpected(ServerError::kStack);
  }
  state_.listener = listener;
  state_.port = ntohs(address.sin_port);
  state_.running.store(true);
  if (::pthread_create(&state_.thread, nullptr, &detail::BackendAccess::Run,
                       this) != 0) {
    state_.running.store(false);
    ::close(listener);
    state_.listener = -1;
    return std::unexpected(ServerError::kStack);
  }
  logging::Info("web", "listening on http://localhost:{}/", state_.port);
  return {};
}

void Server::Stop() noexcept {
  if (!state_.running.exchange(false)) {
    return;
  }
  // Wakes the blocking accept().
  ::shutdown(state_.listener, SHUT_RDWR);
  ::close(state_.listener);
  ::pthread_join(state_.thread, nullptr);
  state_.listener = -1;
}

std::uint16_t Server::port() const noexcept {
  return state_.running.load() ? state_.port : config_.port;
}

}  // namespace webserver
