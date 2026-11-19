#ifndef WEBSERVER_INCLUDE_WEBSERVER_API_PATHS_
#define WEBSERVER_INCLUDE_WEBSERVER_API_PATHS_

#include <span>
#include <string_view>

#include "webserver/api_router.h"

/* The application lists its API paths once, as an X-macro in a header it
   names in CMake:

     // my_app/api_paths.h
     #include "webserver/auth/auth_api.h"
     #define MY_APP_API_PATHS(X, ...)          \
       WEBSERVER_AUTH_API_PATHS(X, __VA_ARGS__) \
       X(__VA_ARGS__, status, "/api/status")

     webserver_add(my_app BACKEND netxduo
       API_PATHS my_app/api_paths.h API_PATHS_MACRO MY_APP_API_PATHS)
*/
// Each entry is X(<args>..., <name>, <path>); <name> is a C identifier
// unique in the list. Backends whose HTTP server defines its resources at
// compile time (Zephyr) build them from the list; every backend's
// Server::Start() checks that each route's path is in it, so the list is
// complete on every platform.

namespace webserver {

// The paths of the application's list.
std::span<const std::string_view> ApiPaths() noexcept;

// The first route whose path is not in `paths`; nullptr if there is none.
const Route* FindUndeclaredRoute(std::span<const Route> routes,
                                 std::span<const std::string_view> paths) noexcept;

}  // namespace webserver

#endif  // WEBSERVER_INCLUDE_WEBSERVER_API_PATHS_
