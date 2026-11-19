#ifndef WEBSERVER_INCLUDE_WEBSERVER_SERVER_
#define WEBSERVER_INCLUDE_WEBSERVER_SERVER_

#include <cstdint>
#include <expected>

#include "webserver/backend_config.h"  // Of the backend webserver_add() chose.
#include "webserver/http_server.h"

namespace webserver {

enum class ServerError : std::uint8_t {
  kUndeclaredPath,  // A route's path is not in the API path list (logged).
  kInvalidConfig,   // A required BackendConfig field is missing.
  kAlreadyStarted,
  kStack,           // The network stack refused (its status is logged).
};

// The HTTP server on the network stack of the backend chosen in CMake
// (webserver_add(... BACKEND netxduo|posix ...)). The same class on every
// backend; only BackendConfig (webserver/backend_config.h of the backend)
// differs, and it is plain data:
//
//   webserver::Server server{http, {.ip = &ip, .packet_pool = &pool,
//                                   .stack = stack}};    // NetX Duo
//   webserver::Server server{http, {.port = 8080}};      // POSIX
//   if (!server.Start()) { ... }
//
// Handlers run on the backend's server thread, one request at a time (see
// BackendConfig). One Server per program.
class Server {
 public:
  Server(const HttpServer& http, const BackendConfig& config) noexcept
      : http_(http), config_(config) {}

  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;

  // Checks the routes against the API path list, then starts listening.
  // Returns once the server runs (it serves on its own thread).
  std::expected<void, ServerError> Start() noexcept;
  // Stops listening; Start() may be called again.
  void Stop() noexcept;

  // The port it listens on (with port 0 on POSIX: the one it got).
  std::uint16_t port() const noexcept;

 private:
  friend struct detail::BackendAccess;

  // The check Start() does first; shared by the backends.
  std::expected<void, ServerError> CheckRoutes() const noexcept;

  const HttpServer& http_;
  BackendConfig config_;
  detail::BackendState state_;
};

}  // namespace webserver

#endif  // WEBSERVER_INCLUDE_WEBSERVER_SERVER_
