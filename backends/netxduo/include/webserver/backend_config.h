#ifndef WEBSERVER_BACKENDS_NETXDUO_INCLUDE_WEBSERVER_BACKEND_CONFIG_
#define WEBSERVER_BACKENDS_NETXDUO_INCLUDE_WEBSERVER_BACKEND_CONFIG_

#include <array>
#include <cstdint>
#include <span>

#include "nx_api.h"
#include "nx_web_http_server.h"
#include "webserver/http_types.h"

namespace webserver {

// NetX Duo backend: the web server addon (NX_WEB_HTTP_SERVER) on the
// application's IP instance. The backend creates and owns the server and
// answers its request callback; handlers run on the web server thread
// (priority NX_WEB_HTTP_SERVER_PRIORITY of nx_user.h), one request at a time.
// The addon includes fx_api.h unless NX_WEB_HTTP_NO_FILEX is defined, so the
// image links FileX (only what the server references stays).
struct BackendConfig {
  NX_IP* ip = nullptr;                    // Created, TCP enabled.
  NX_PACKET_POOL* packet_pool = nullptr;  // The server's packets (responses).
  std::span<std::uint8_t> stack;          // The web server thread's stack.
  std::uint16_t port = 80;
};

namespace detail {

struct BackendAccess;

struct BackendState {
  NX_WEB_HTTP_SERVER server{};
  bool created = false;
  std::array<char, kMaxRequestHeaderSize> header_buffer{};
  alignas(8) std::array<std::uint8_t, kMaxRequestBodySize> body_buffer{};
  HttpResponse response;
};

}  // namespace detail
}  // namespace webserver

#endif  // WEBSERVER_BACKENDS_NETXDUO_INCLUDE_WEBSERVER_BACKEND_CONFIG_
