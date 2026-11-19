// Built with the application's path list: webserver_add() defines
// WEBSERVER_API_PATHS_HEADER (a quoted include) and WEBSERVER_API_PATHS_MACRO.

#include "webserver/api_paths.h"

#include <span>
#include <string_view>

#include WEBSERVER_API_PATHS_HEADER

namespace webserver {
namespace {

#define WEBSERVER_INTERNAL_API_PATH(unused, name, path) path,
constexpr std::string_view kPaths[] = {
    WEBSERVER_API_PATHS_MACRO(WEBSERVER_INTERNAL_API_PATH, ~)};
#undef WEBSERVER_INTERNAL_API_PATH

}  // namespace

std::span<const std::string_view> ApiPaths() noexcept { return kPaths; }

}  // namespace webserver
