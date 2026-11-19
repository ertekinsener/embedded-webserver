#ifndef WEBSERVER_INCLUDE_WEBSERVER_AUTH_AUTH_API_
#define WEBSERVER_INCLUDE_WEBSERVER_AUTH_AUTH_API_

#include <array>
#include <cstdint>
#include <span>

#include "webserver/api_router.h"
#include "webserver/auth/session_manager.h"
#include "webserver/http_types.h"

// The auth module's paths, for the application's API path list
// (webserver/api_paths.h).
#define WEBSERVER_AUTH_API_PATHS(X, ...)                 \
  X(__VA_ARGS__, auth_login, "/api/auth/login")        \
  X(__VA_ARGS__, auth_logout, "/api/auth/logout")      \
  X(__VA_ARGS__, auth_password, "/api/auth/password")

namespace webserver::auth {

// Keeps a changed password across restarts; where and how is the
// application's (e.g. in its own settings record). Called from the HTTP
// server thread after SessionManager::ChangePassword() succeeded, with the
// new key in `sessions.credentials()`. `scratch` is the response buffer of
// the request (HttpResponse::kBufferSize bytes), free for encoding.
struct PasswordStore {
  bool (*save)(void* context, const Credentials& credentials,
               std::span<std::uint8_t> scratch) noexcept = nullptr;
  void* context = nullptr;
};

// /api/auth/* handlers (schema/auth.fbs) and the authorizer of the
// Access::kSession routes:
//
//   auth::SessionManager sessions{auth::BuildCredentials(), platform};
//   auth::AuthApi auth{sessions, password_store};
//   const auto auth_routes = auth.Routes();  // into the route table
//   HttpServer http{{.resources = ..., .routes = routes,
//                    .authorizer = auth.authorizer()}};
class AuthApi {
 public:
  explicit AuthApi(SessionManager& sessions, PasswordStore store = {}) noexcept
      : sessions_(sessions), store_(store) {}

  AuthApi(const AuthApi&) = delete;
  AuthApi& operator=(const AuthApi&) = delete;

  // POST /api/auth/login: LoginRequest -> 200 LoginResponse; 401 wrong
  // credentials, 429 locked out after repeated failures.
  void Login(const HttpRequest& request, HttpResponse& response) noexcept;
  // POST /api/auth/logout: 204.
  void Logout(const HttpRequest& request, HttpResponse& response) noexcept;
  // POST /api/auth/password: ChangePasswordRequest -> 204; 403 wrong
  // current password, 422 invalid new password, 429 locked out, 500
  // changed but not saved (lost on restart).
  void ChangePassword(const HttpRequest& request,
                      HttpResponse& response) noexcept;
  // True if the request carries the bearer token of a live session.
  bool Authorize(const HttpRequest& request) noexcept;

  // The three routes above (paths of WEBSERVER_AUTH_API_PATHS).
  std::array<Route, 3> Routes() noexcept;
  ApiRouter::Authorizer authorizer() noexcept;

 private:
  SessionManager& sessions_;
  PasswordStore store_;
};

}  // namespace webserver::auth

#endif  // WEBSERVER_INCLUDE_WEBSERVER_AUTH_AUTH_API_
