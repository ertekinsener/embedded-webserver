#ifndef WEBSERVER_BACKENDS_ZEPHYR_INCLUDE_WEBSERVER_BACKEND_CONFIG_
#define WEBSERVER_BACKENDS_ZEPHYR_INCLUDE_WEBSERVER_BACKEND_CONFIG_

#include <zephyr/net/http/server.h>

#include <array>
#include <cstdint>

#include "webserver/http_types.h"

namespace webserver {

// Zephyr backend: Zephyr's HTTP server (CONFIG_HTTP_SERVER). The backend
// defines the HTTP service with one dynamic resource per path of the API
// path list and one static resource per embedded file, so the application
// writes no Zephyr code. Handlers run on Zephyr's HTTP server thread, one
// request at a time. Needs CONFIG_HTTP_SERVER_CAPTURE_HEADERS and
// CONFIG_HTTP_SERVER_MAX_HEADER_LEN >= 64 (the session token).
struct BackendConfig {
  std::uint16_t port = 80;
};

namespace detail {

struct BackendAccess;

struct BackendState {
  bool started = false;
  // One response at a time: Zephyr sends it before another client's
  // callback runs.
  HttpResponse response;
  std::array<http_header, 4> headers{};
};

}  // namespace detail
}  // namespace webserver

#endif  // WEBSERVER_BACKENDS_ZEPHYR_INCLUDE_WEBSERVER_BACKEND_CONFIG_
