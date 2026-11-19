#ifndef WEBSERVER_INCLUDE_WEBSERVER_HTTP_SERVER_
#define WEBSERVER_INCLUDE_WEBSERVER_HTTP_SERVER_

#include <span>

#include "webserver/api_router.h"
#include "webserver/http_types.h"
#include "webserver/resource_registry.h"

namespace webserver {

struct HttpServerConfig {
  // Embedded files (WebResources() of webserver_add_resources()).
  std::span<const WebResource> resources;
  // The application's API: "/api/..." paths. Every path must also be in the
  // application's API path list (webserver/api_paths.h).
  std::span<const Route> routes;
  // Decides about Access::kSession routes (e.g. auth::AuthApi::authorizer());
  // without one they all answer 401.
  ApiRouter::Authorizer authorizer{};
};

// Routes "/api/..." to the routes and everything else to the embedded files
// (GET and HEAD only). Independent of the network stack: a webserver::Server
// (server.h) feeds it the requests of its backend. The spans of the config
// must outlive the server.
class HttpServer {
 public:
  explicit HttpServer(const HttpServerConfig& config) noexcept
      : resources_(config.resources),
        routes_(config.routes),
        api_(config.routes, config.authorizer) {}

  HttpServer(const HttpServer&) = delete;
  HttpServer& operator=(const HttpServer&) = delete;

  // `response` must be Reset() (as after construction).
  void HandleRequest(const HttpRequest& request,
                     HttpResponse& response) const noexcept;

  std::span<const Route> routes() const noexcept { return routes_; }

 private:
  void ServeFile(const HttpRequest& request,
                 HttpResponse& response) const noexcept;

  ResourceRegistry resources_;
  std::span<const Route> routes_;
  ApiRouter api_;
};

}  // namespace webserver

#endif  // WEBSERVER_INCLUDE_WEBSERVER_HTTP_SERVER_
