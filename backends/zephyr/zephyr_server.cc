// webserver::Server on Zephyr's HTTP server (backend "zephyr"). Built with
// the application's API path list (WEBSERVER_API_PATHS_HEADER/_MACRO) and,
// if the target has embedded files, web_resources.h: the HTTP service and
// its resources are defined here, at compile time, as Zephyr requires.
//
// Zephyr gives a dynamic resource to one client at a time and answers 409
// to the others, so a single catch-all resource would fail a browser's
// parallel requests: every API path gets its own resource, and the embedded
// files are static resources served by Zephyr itself.

#include <zephyr/net/http/server.h>
#include <zephyr/net/http/service.h>
#include <zephyr/sys/util.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <span>
#include <string_view>

#include "logging/logger.h"
#include "webserver/auth/session_manager.h"
#include "webserver/http_headers.h"
#include "webserver/http_types.h"
#include "webserver/server.h"

#include WEBSERVER_API_PATHS_HEADER
#if __has_include("web_resources.h")
#include "web_resources.h"
#define WEBSERVER_ZEPHYR_HAS_RESOURCES 1
#endif

// Longer header values are dropped by Zephyr before the callback sees them.
static_assert(CONFIG_HTTP_SERVER_MAX_HEADER_LEN >=
                  sizeof("Bearer ") +
                      webserver::auth::SessionManager::kTokenLength,
              "Set CONFIG_HTTP_SERVER_MAX_HEADER_LEN=64 for the session "
              "token in the Authorization header");

HTTP_SERVER_REGISTER_HEADER_CAPTURE(webserver_authorization, "Authorization");
HTTP_SERVER_REGISTER_HEADER_CAPTURE(webserver_content_type, "Content-Type");

namespace webserver {
namespace {

// State of one API resource. Zephyr serves all clients from one thread and
// a POST body may arrive in several callbacks, interleaved with other
// resources' callbacks, so each resource collects its own request.
struct Endpoint {
  alignas(8) std::array<std::uint8_t, kMaxRequestBodySize> body{};
  std::size_t body_size = 0;
  bool too_large = false;
  bool started = false;
  // Captured headers. Longer values are not ones an API accepts, so they
  // are dropped (the router then answers 401 or 415).
  std::array<char, 64> authorization{};  // "Bearer " and a session token
  std::size_t authorization_size = 0;
  std::array<char, 48> content_type{};
  std::size_t content_type_size = 0;
};

// The callbacks have only the resource's user data: the one server.
Server* active_server = nullptr;

HttpMethod ToHttpMethod(enum http_method method) noexcept {
  switch (method) {
    case HTTP_GET:
      return HttpMethod::kGet;
    case HTTP_HEAD:
      return HttpMethod::kHead;
    case HTTP_POST:
      return HttpMethod::kPost;
    case HTTP_PUT:
      return HttpMethod::kPut;
    case HTTP_DELETE:
      return HttpMethod::kDelete;
    default:
      return HttpMethod::kUnknown;
  }
}

bool HasBody(enum http_method method) noexcept {
  return method == HTTP_POST || method == HTTP_PUT;
}

void Reset(Endpoint& endpoint) noexcept {
  endpoint.body_size = 0;
  endpoint.too_large = false;
  endpoint.started = false;
  endpoint.authorization_size = 0;
  endpoint.content_type_size = 0;
}

template <std::size_t kSize>
void Store(std::string_view value, std::array<char, kSize>& buffer,
           std::size_t& size) noexcept {
  if (value.size() <= buffer.size()) {
    value.copy(buffer.data(), value.size());
    size = value.size();
  }
}

// The captured headers come with the first callback of a request only.
void CaptureHeaders(const http_request_ctx& request,
                    Endpoint& endpoint) noexcept {
  if (request.headers_status != HTTP_HEADER_STATUS_OK) {
    return;
  }
  for (std::size_t i = 0; i < request.header_count; ++i) {
    const http_header& header = request.headers[i];
    if (http::EqualsIgnoreCase(header.name, "Authorization")) {
      Store(header.value, endpoint.authorization, endpoint.authorization_size);
    } else if (http::EqualsIgnoreCase(header.name, "Content-Type")) {
      Store(http::MediaType(header.value), endpoint.content_type,
            endpoint.content_type_size);
    }
  }
}

void AppendBody(const http_request_ctx& request, Endpoint& endpoint) noexcept {
  if (request.data_len > endpoint.body.size() - endpoint.body_size) {
    endpoint.too_large = true;
    return;
  }
  std::memcpy(endpoint.body.data() + endpoint.body_size, request.data,
              request.data_len);
  endpoint.body_size += request.data_len;
}

}  // namespace

namespace detail {

struct BackendAccess {
  // http_resource_dynamic_cb_t; `user_data` is the resource's Endpoint.
  static int Callback(http_client_ctx* client,
                      enum http_transaction_status status,
                      const http_request_ctx* request_ctx,
                      http_response_ctx* response_ctx, void* user_data) {
    Endpoint& endpoint = *static_cast<Endpoint*>(user_data);
    if (status == HTTP_SERVER_TRANSACTION_ABORTED ||
        status == HTTP_SERVER_TRANSACTION_COMPLETE) {
      Reset(endpoint);
      return 0;
    }
    if (!endpoint.started) {
      endpoint.started = true;
      CaptureHeaders(*request_ctx, endpoint);
    }
    // For GET and DELETE the data is the query string, not a body.
    if (HasBody(client->method) && !endpoint.too_large) {
      AppendBody(*request_ctx, endpoint);
    }
    if (status != HTTP_SERVER_REQUEST_DATA_FINAL) {
      return 0;  // Answer once the whole body is in.
    }
    if (active_server == nullptr) {
      return -1;
    }
    Server& server = *active_server;
    HttpResponse& response = server.state_.response;
    response.Reset();
    if (endpoint.too_large) {
      response.SetText(HttpStatus::kPayloadTooLarge, "Payload Too Large");
    } else {
      const auto* url = reinterpret_cast<const char*>(client->url_buffer);
      const HttpRequest request{
          .method = ToHttpMethod(client->method),
          .path = http::PathOf(url),
          .content_type = {endpoint.content_type.data(),
                           endpoint.content_type_size},
          .authorization = {endpoint.authorization.data(),
                            endpoint.authorization_size},
          .body = std::span(endpoint.body).first(endpoint.body_size),
      };
      server.http_.HandleRequest(request, response);
    }
    Respond(server.state_, response_ctx);
    return 0;
  }

  static void Respond(BackendState& state,
                      http_response_ctx* response_ctx) noexcept {
    const HttpResponse& response = state.response;
    std::size_t count = 0;
    const auto add = [&](const char* name, std::string_view value) {
      if (!value.empty()) {
        // The header values are NUL-terminated literals (see HttpResponse).
        state.headers[count++] = {.name = name, .value = value.data()};
      }
    };
    add("Content-Type", response.content_type);
    add("Content-Encoding", response.content_encoding);
    add("Cache-Control", response.cache_control);
    add("X-Content-Type-Options", "nosniff");

    response_ctx->status =
        static_cast<enum http_status>(static_cast<int>(response.status));
    response_ctx->headers = state.headers.data();
    response_ctx->header_count = count;
    response_ctx->body = response.body().data();
    response_ctx->body_len = response.body().size();
    response_ctx->final_chunk = true;
  }
};

}  // namespace detail

namespace {

// Methods the API resources accept; the router answers 405 for the others.
constexpr std::uint32_t kApiMethods =
    BIT(HTTP_GET) | BIT(HTTP_POST) | BIT(HTTP_PUT) | BIT(HTTP_DELETE);

// The service's port; Server::Start() sets it before http_server_start().
std::uint16_t service_port = 80;

}  // namespace
}  // namespace webserver

// The service and its resources, at namespace scope as Zephyr requires.
// Unknown paths get Zephyr's 404 (no detail, no fallback resource).
HTTP_SERVICE_DEFINE(webserver_service, nullptr, &::webserver::service_port,
                    CONFIG_HTTP_SERVER_MAX_CLIENTS, 4, nullptr, nullptr,
                    nullptr);

#define WEBSERVER_ZEPHYR_API_RESOURCE(unused, x_name, x_path)                  \
  static ::webserver::Endpoint webserver_endpoint_##x_name;                    \
  static struct http_resource_detail_dynamic webserver_detail_##x_name = {     \
      .common = {.bitmask_of_supported_http_methods =                          \
                     ::webserver::kApiMethods,                                 \
                 .type = HTTP_RESOURCE_TYPE_DYNAMIC,                           \
                 .content_type = "text/plain"},                                \
      .cb = &::webserver::detail::BackendAccess::Callback,                     \
      .user_data = &webserver_endpoint_##x_name,                               \
  };                                                                           \
  HTTP_RESOURCE_DEFINE(webserver_resource_##x_name, webserver_service, x_path, \
                       &webserver_detail_##x_name);
WEBSERVER_API_PATHS_MACRO(WEBSERVER_ZEPHYR_API_RESOURCE, ~)
#undef WEBSERVER_ZEPHYR_API_RESOURCE

#ifdef WEBSERVER_ZEPHYR_HAS_RESOURCES
#define WEBSERVER_ZEPHYR_STATIC_RESOURCE(unused, x_n, x_path, x_type,         \
                                         x_encoding, x_cache, x_data)         \
  static struct http_resource_detail_static webserver_static_detail_##x_n = { \
      .common = {.bitmask_of_supported_http_methods = BIT(HTTP_GET),          \
                 .type = HTTP_RESOURCE_TYPE_STATIC,                           \
                 .content_encoding =                                          \
                     (x_encoding)[0] != '\0' ? (x_encoding) : nullptr,        \
                 .content_type = (x_type)},                                   \
      .static_data = (x_data),                                                \
      .static_data_len = sizeof(x_data),                                      \
  };                                                                          \
  HTTP_RESOURCE_DEFINE(webserver_static_##x_n, webserver_service, x_path,     \
                       &webserver_static_detail_##x_n);
WEBSERVER_WEB_RESOURCES(WEBSERVER_ZEPHYR_STATIC_RESOURCE, ~)
#undef WEBSERVER_ZEPHYR_STATIC_RESOURCE
#endif

namespace webserver {

std::expected<void, ServerError> Server::Start() noexcept {
  if (state_.started) {
    return std::unexpected(ServerError::kAlreadyStarted);
  }
  if (auto checked = CheckRoutes(); !checked) {
    return checked;
  }
  service_port = config_.port;
  active_server = this;
  if (const int status = http_server_start(); status != 0) {
    logging::Error("web", "http_server_start: {}", status);
    active_server = nullptr;
    return std::unexpected(ServerError::kStack);
  }
  state_.started = true;
  logging::Info("web", "listening on port {}", config_.port);
  return {};
}

void Server::Stop() noexcept {
  if (!state_.started) {
    return;
  }
  static_cast<void>(http_server_stop());
  state_.started = false;
  active_server = nullptr;
}

std::uint16_t Server::port() const noexcept { return config_.port; }

}  // namespace webserver
