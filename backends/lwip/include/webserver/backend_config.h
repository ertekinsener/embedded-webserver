#ifndef WEBSERVER_BACKENDS_LWIP_INCLUDE_WEBSERVER_BACKEND_CONFIG_
#define WEBSERVER_BACKENDS_LWIP_INCLUDE_WEBSERVER_BACKEND_CONFIG_

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

#include "lwip/altcp.h"
#include "lwip/pbuf.h"
#include "webserver/detail/http_connection.h"
#include "webserver/http_types.h"

// Connections served at a time; each costs one request parser
// (kMaxRequestHeaderSize + kMaxRequestBodySize bytes) and a TCP PCB.
#ifndef WEBSERVER_LWIP_MAX_CONNECTIONS
#define WEBSERVER_LWIP_MAX_CONNECTIONS 4
#endif

namespace webserver {

// lwIP backend: the raw/altcp API, so it runs with NO_SYS=1 as well as on
// the tcpip thread. Start(), Stop() and port() must be called from lwIP's
// context (the tcpip thread, with LOCK_TCPIP_CORE() held, or the NO_SYS
// main loop); handlers run there too and must not block. Keep-alive and
// pipelined requests, one response at a time (the others wait).
struct BackendConfig {
  std::uint16_t port = 80;
  // Connections without traffic are closed after this long.
  std::uint16_t idle_timeout_s = 30;
#if LWIP_ALTCP
  // E.g. an altcp_tls allocator for HTTPS; nullptr: plain TCP.
  altcp_allocator_t* allocator = nullptr;
#endif
};

class Server;

namespace detail {

struct BackendAccess;

struct LwipConnection {
  Server* server = nullptr;
  altcp_pcb* pcb = nullptr;
  HttpConnection parser;
  // Received bytes not fed to the parser yet (after a complete request).
  pbuf* input = nullptr;
  bool keep_alive = false;
  // Work left (a request, or bytes after one) while another connection
  // had the response.
  bool waiting = false;
  std::uint16_t idle_polls = 0;
};

struct BackendState {
  altcp_pcb* listener = nullptr;
  std::uint16_t port = 0;
  std::array<LwipConnection, WEBSERVER_LWIP_MAX_CONNECTIONS> connections;
  // The connection whose response is being queued, and what is left of it.
  LwipConnection* owner = nullptr;
  HttpResponse response;
  std::array<char, kMaxResponseHeadSize> head{};
  std::string_view head_left;
  std::span<const std::uint8_t> body_left;
  bool copy_body = false;  // The body lies in response.buffer().
};

}  // namespace detail
}  // namespace webserver

#endif  // WEBSERVER_BACKENDS_LWIP_INCLUDE_WEBSERVER_BACKEND_CONFIG_
