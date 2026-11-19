#include "webserver/server.h"

#include <expected>

#include "logging/logger.h"
#include "webserver/api_paths.h"

namespace webserver {

std::expected<void, ServerError> Server::CheckRoutes() const noexcept {
  if (const Route* route = FindUndeclaredRoute(http_.routes(), ApiPaths());
      route != nullptr) {
    logging::Error("web", "route {} is missing from the API path list",
                   route->path);
    return std::unexpected(ServerError::kUndeclaredPath);
  }
  return {};
}

}  // namespace webserver
