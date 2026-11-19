#ifndef WEBSERVER_BACKENDS_POSIX_INCLUDE_WEBSERVER_BACKEND_CONFIG_
#define WEBSERVER_BACKENDS_POSIX_INCLUDE_WEBSERVER_BACKEND_CONFIG_

#include <pthread.h>

#include <atomic>
#include <cstdint>

#include "webserver/detail/http_connection.h"
#include "webserver/http_types.h"

namespace webserver {

// POSIX backend: BSD sockets and one server thread, for the PC (UI
// development, host tests). One connection at a time, each closed after its
// response; handlers run on the server thread.
struct BackendConfig {
  std::uint16_t port = 8080;  // 0: any free port (Server::port()).
  bool loopback_only = false;  // Listen on 127.0.0.1 instead of all interfaces.
};

namespace detail {

struct BackendAccess;

struct BackendState {
  int listener = -1;
  std::uint16_t port = 0;
  pthread_t thread{};
  std::atomic<bool> running{false};
  HttpConnection connection;
  HttpResponse response;
};

}  // namespace detail
}  // namespace webserver

#endif  // WEBSERVER_BACKENDS_POSIX_INCLUDE_WEBSERVER_BACKEND_CONFIG_
