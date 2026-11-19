#include "webserver/api_router.h"

#include <algorithm>
#include <span>
#include <string_view>

#include "logging/logger.h"
#include "webserver/api_paths.h"

namespace webserver {

void ApiRouter::Handle(const HttpRequest& request,
                       HttpResponse& response) const noexcept {
  bool path_known = false;
  for (const Route& route : routes_) {
    if (route.path != request.path) {
      continue;
    }
    path_known = true;
    if (route.method != request.method) {
      continue;
    }
    if (route.access == Access::kSession && !Authorized(request)) {
      response.SetText(HttpStatus::kUnauthorized, "Login required");
      return;
    }
    route.handler(request, response);
    return;
  }
  if (path_known) {
    response.SetText(HttpStatus::kMethodNotAllowed, "Method Not Allowed");
    return;
  }
  logging::Warning("web", "no API route for {}", request.path);
  response.SetText(HttpStatus::kNotFound, "Not Found");
}

const Route* FindUndeclaredRoute(
    std::span<const Route> routes,
    std::span<const std::string_view> paths) noexcept {
  for (const Route& route : routes) {
    if (std::ranges::find(paths, route.path) == paths.end()) {
      return &route;
    }
  }
  return nullptr;
}

}  // namespace webserver
