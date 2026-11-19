// webserver::Server on the NetX Duo web server addon (backend "netxduo").

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

#include "logging/logger.h"
#include "nx_api.h"
#include "nx_web_http_server.h"
#include "webserver/http_headers.h"
#include "webserver/server.h"

namespace webserver {
namespace {

// Body bytes for `packet`: what still fits into it and into one TCP segment.
// A packet longer than the MSS would be split by NetX into a second packet
// from the same pool, and one that overflows its buffer would be chained;
// both cost packets the small HTTP pool does not have to spare.
std::size_t ChunkSize(const NX_PACKET& packet, ULONG mss,
                      std::size_t remaining) noexcept {
  const auto room = static_cast<std::size_t>(packet.nx_packet_data_end -
                                             packet.nx_packet_append_ptr);
  const std::size_t segment_room =
      mss > packet.nx_packet_length ? mss - packet.nx_packet_length : 0;
  return std::min({remaining, room, segment_room});
}

// The request notify callback gets NX_WEB_HTTP_SERVER_*_REQUEST values, not
// NX_WEB_HTTP_METHOD_* (where 2 means PUT, not POST).
HttpMethod ToHttpMethod(UINT request_type) noexcept {
  switch (request_type) {
    case NX_WEB_HTTP_SERVER_GET_REQUEST:
      return HttpMethod::kGet;
    case NX_WEB_HTTP_SERVER_HEAD_REQUEST:
      return HttpMethod::kHead;
    case NX_WEB_HTTP_SERVER_POST_REQUEST:
      return HttpMethod::kPost;
    case NX_WEB_HTTP_SERVER_PUT_REQUEST:
      return HttpMethod::kPut;
    case NX_WEB_HTTP_SERVER_DELETE_REQUEST:
      return HttpMethod::kDelete;
    default:
      return HttpMethod::kUnknown;
  }
}

// Copies the start of the request (the first packet) into `buffer` and
// returns the header block, without the blank line. Empty if there is no
// complete header block in it.
std::string_view ReadHeaders(NX_PACKET* packet,
                             std::span<char> buffer) noexcept {
  ULONG copied = 0;
  if (packet == nullptr ||
      nx_packet_data_extract_offset(packet, 0, buffer.data(), buffer.size(),
                                    &copied) != NX_SUCCESS) {
    return {};
  }
  const std::string_view data{buffer.data(), copied};
  const std::size_t end = data.find("\r\n\r\n");
  return end == std::string_view::npos ? std::string_view{}
                                       : data.substr(0, end);
}

enum class BodyStatus : std::uint8_t { kOk, kTooLarge, kUnreadable };

// Reads the whole body (Content-Length bytes) into `buffer`. NetX receives
// further TCP segments as needed; a body split over several packets is
// common for POST. An absent Content-Length means no body.
BodyStatus ReadBody(NX_WEB_HTTP_SERVER* server, NX_PACKET* packet,
                    std::span<std::uint8_t> buffer,
                    std::span<const std::uint8_t>& body) noexcept {
  body = {};
  ULONG length = 0;
  if (nx_web_http_server_content_length_get(packet, &length) != NX_SUCCESS ||
      length == 0) {
    return BodyStatus::kOk;
  }
  if (length > buffer.size()) {
    return BodyStatus::kTooLarge;
  }
  ULONG received = 0;
  while (received < length) {
    UINT chunk = 0;
    if (nx_web_http_server_content_get_extended(
            server, packet, received,
            reinterpret_cast<CHAR*>(buffer.data() + received),
            static_cast<UINT>(length - received), &chunk) != NX_SUCCESS ||
        chunk == 0) {
      return BodyStatus::kUnreadable;
    }
    received += chunk;
  }
  body = buffer.first(length);
  return BodyStatus::kOk;
}

// NetX takes the header values as non-const C strings it does not modify.
CHAR* AsNetx(std::string_view text) noexcept {
  return const_cast<CHAR*>(text.data());
}


// The NetX request callback has no context argument: the one server.
Server* active_server = nullptr;

}  // namespace

namespace detail {

struct BackendAccess {
  static UINT RequestNotify(NX_WEB_HTTP_SERVER* server, UINT request_type,
                            CHAR* resource, NX_PACKET* packet) {
    if (active_server == nullptr) {
      return NX_NOT_SUCCESSFUL;
    }
    return Handle(*active_server, server, request_type, resource, packet);
  }

  static UINT Handle(Server& owner, NX_WEB_HTTP_SERVER* server,
                     UINT request_type, CHAR* resource,
                     NX_PACKET* packet) noexcept {
    BackendState& state = owner.state_;
    HttpResponse& response = state.response;
    response.Reset();
    const std::string_view target =
        resource != nullptr ? std::string_view(resource) : "";

    const std::string_view headers = ReadHeaders(packet, state.header_buffer);
    if (headers.empty()) {
      logging::Warning("web", "{}: headers larger than {} B", target,
                       kMaxRequestHeaderSize);
      response.SetText(HttpStatus::kBadRequest, "Bad Request");
      return SendResponse(server, response);
    }
    std::span<const std::uint8_t> body;
    switch (ReadBody(server, packet, state.body_buffer, body)) {
      case BodyStatus::kOk:
        break;
      case BodyStatus::kTooLarge:
        response.SetText(HttpStatus::kPayloadTooLarge, "Payload Too Large");
        return SendResponse(server, response);
      case BodyStatus::kUnreadable:
        response.SetText(HttpStatus::kBadRequest, "Bad Request");
        return SendResponse(server, response);
    }

    const HttpRequest request{
        .method = ToHttpMethod(request_type),
        .path = http::PathOf(target),
        .content_type =
            http::MediaType(http::FindHeader(headers, "Content-Type")),
        .authorization = http::FindHeader(headers, "Authorization"),
        .body = body,
    };
    owner.http_.HandleRequest(request, response);
    return SendResponse(server, response);
  }

  static UINT SendResponse(NX_WEB_HTTP_SERVER* server,
                           const HttpResponse& response) noexcept {
    std::array<char, 256> extra;
    const std::string_view extra_headers =
        http::FormatExtraHeaders(response, extra);
    const std::string_view status_line = StatusLine(response.status);
    std::span<const std::uint8_t> body = response.body();

    NX_PACKET* packet = nullptr;
    UINT status = nx_web_http_server_callback_generate_response_header_extended(
        server, &packet, AsNetx(status_line),
        static_cast<UINT>(status_line.size()), static_cast<UINT>(body.size()),
        AsNetx(response.content_type),
        static_cast<UINT>(response.content_type.size()),
        AsNetx(extra_headers), static_cast<UINT>(extra_headers.size()));
    if (status != NX_SUCCESS) {
      return status;
    }
    NX_PACKET_POOL* const pool = server->nx_web_http_server_packet_pool_ptr;
    const ULONG mss = server->nx_web_http_server_current_session_ptr
                          ->nx_tcp_session_socket.nx_tcp_socket_connect_mss;
    // The first packet carries the header and the start of the body, every
    // further one the next segment's worth.
    while (true) {
      const std::span<const std::uint8_t> chunk =
          body.first(ChunkSize(*packet, mss, body.size()));
      if (!chunk.empty()) {
        status = nx_packet_data_append(
            packet, const_cast<std::uint8_t*>(chunk.data()),
            static_cast<ULONG>(chunk.size()), pool, NX_WAIT_FOREVER);
      }
      if (status == NX_SUCCESS) {
        status = nx_web_http_server_callback_packet_send(server, packet);
      }
      if (status != NX_SUCCESS) {
        static_cast<void>(nx_packet_release(packet));
        return status;
      }
      body = body.subspan(chunk.size());
      if (body.empty()) {
        return NX_WEB_HTTP_CALLBACK_COMPLETED;
      }
      status = nx_packet_allocate(pool, &packet, NX_TCP_PACKET, NX_WAIT_FOREVER);
      if (status != NX_SUCCESS) {
        return status;
      }
    }
  }
};

}  // namespace detail

std::expected<void, ServerError> Server::Start() noexcept {
  if (state_.created) {
    return std::unexpected(ServerError::kAlreadyStarted);
  }
  if (auto checked = CheckRoutes(); !checked) {
    return checked;
  }
  if (config_.ip == nullptr || config_.packet_pool == nullptr ||
      config_.stack.empty()) {
    return std::unexpected(ServerError::kInvalidConfig);
  }
  active_server = this;
  UINT status = nx_web_http_server_create(
      &state_.server, const_cast<CHAR*>("web server"), config_.ip,
      config_.port, NX_NULL, config_.stack.data(), config_.stack.size(),
      config_.packet_pool, NX_NULL, &detail::BackendAccess::RequestNotify);
  if (status != NX_SUCCESS) {
    logging::Error("web", "nx_web_http_server_create: 0x{:x}", status);
    active_server = nullptr;
    return std::unexpected(ServerError::kStack);
  }
  state_.created = true;
  status = nx_web_http_server_start(&state_.server);
  if (status != NX_SUCCESS) {
    // The server stays created (Stop() deletes it): calling Stop() here
    // would link the stop/delete paths of NetX and ThreadX into every image.
    logging::Error("web", "nx_web_http_server_start: 0x{:x}", status);
    return std::unexpected(ServerError::kStack);
  }
  logging::Info("web", "listening on port {}", config_.port);
  return {};
}

void Server::Stop() noexcept {
  if (!state_.created) {
    return;
  }
  static_cast<void>(nx_web_http_server_stop(&state_.server));
  static_cast<void>(nx_web_http_server_delete(&state_.server));
  state_.created = false;
  active_server = nullptr;
}

std::uint16_t Server::port() const noexcept { return config_.port; }

}  // namespace webserver
