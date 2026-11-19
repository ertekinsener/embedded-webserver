// The library's test application on Zephyr: the auth routes, /api/hello
// (session) and /api/echo (public), the files of test/www. The same
// application code as on the other backends; only BackendConfig is
// Zephyr's.

#include <zephyr/kernel.h>
#include <zephyr/random/random.h>
#include <zephyr/sys/printk.h>

#include <array>
#include <cstdint>
#include <span>

#include "logging/logger.h"
#include "web_resources.h"
#include "webserver/auth/auth_api.h"
#include "webserver/auth/build_credentials.h"
#include "webserver/auth/session_manager.h"
#include "webserver/http_server.h"
#include "webserver/platform.h"
#include "webserver/server.h"

namespace {

using webserver::Access;
using webserver::HttpMethod;
using webserver::HttpRequest;
using webserver::HttpResponse;
using webserver::HttpStatus;

void Hello(void* /*context*/, const HttpRequest& /*request*/,
           HttpResponse& response) noexcept {
  response.SetText(HttpStatus::kOk, "hello");
}

void Echo(void* /*context*/, const HttpRequest& request,
          HttpResponse& response) noexcept {
  response.SetText(HttpStatus::kOk,
                   {reinterpret_cast<const char*>(request.body.data()),
                    request.body.size()});
}

const webserver::Platform kPlatform{
    .now_ms = [] noexcept { return static_cast<std::uint32_t>(k_uptime_get()); },
    .random = [](std::span<std::uint8_t> bytes) noexcept {
      return sys_csrand_get(bytes.data(), bytes.size()) == 0;
    },
};

webserver::auth::SessionManager sessions{webserver::auth::BuildCredentials(),
                                         kPlatform};
webserver::auth::AuthApi auth_api{sessions};
const std::array<webserver::Route, 3> auth_routes = auth_api.Routes();
const std::array<webserver::Route, 5> routes{
    auth_routes[0],
    auth_routes[1],
    auth_routes[2],
    webserver::Route{HttpMethod::kGet, "/api/hello", Access::kSession, {&Hello, nullptr}},
    webserver::Route{HttpMethod::kPost, "/api/echo", Access::kPublic, {&Echo, nullptr}},
};
webserver::HttpServer http{{.resources = webserver::WebResources(),
                            .routes = routes,
                            .authorizer = auth_api.authorizer()}};
webserver::Server server{http, {.port = CONFIG_TEST_HTTP_PORT}};

bool PrintLine(void* /*context*/, std::span<const std::uint8_t> line) noexcept {
  printk("%.*s", static_cast<int>(line.size()),
         reinterpret_cast<const char*>(line.data()));
  return true;
}

}  // namespace

int main() {
  logging::Init({.core = "zephyr", .sink = {&PrintLine, nullptr}});
  if (!server.Start()) {
    return 1;
  }
  return 0;  // The HTTP server runs on its own thread.
}
