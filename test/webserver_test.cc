// Host tests of the library: crypto, sessions, header parsing, routing and
// the API path list, the auth API, the stream parser and the posix backend
// end to end (a socket client against webserver::Server).

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "auth_generated.h"
#include "flatbuffers/flatbuffer_builder.h"
#include "flatbuffers/verifier.h"
#include "logging/logger.h"
#include "web_resources.h"
#include "webserver/api_paths.h"
#include "webserver/auth/auth_api.h"
#include "webserver/auth/build_credentials.h"
#include "webserver/auth/session_manager.h"
#include "webserver/auth/sha256.h"
#include "webserver/detail/http_connection.h"
#include "webserver/http_headers.h"
#include "webserver/http_server.h"
#include "webserver/server.h"

namespace {

int failures = 0;

#define EXPECT_TRUE(condition)                                            \
  do {                                                                    \
    if (!(condition)) {                                                   \
      std::printf("%s:%d: EXPECT_TRUE(%s) failed\n", __FILE__, __LINE__, \
                  #condition);                                            \
      ++failures;                                                         \
    }                                                                     \
  } while (false)

#define EXPECT_EQ(actual, expected)                                        \
  do {                                                                     \
    const auto a_ = (actual);                                              \
    const auto e_ = (expected);                                            \
    if (!(a_ == e_)) {                                                     \
      std::printf("%s:%d: EXPECT_EQ(%s, %s) failed\n", __FILE__, __LINE__, \
                  #actual, #expected);                                     \
      ++failures;                                                          \
    }                                                                      \
  } while (false)

using webserver::HttpMethod;
using webserver::HttpRequest;
using webserver::HttpResponse;
using webserver::HttpStatus;
namespace api = webserver::api;
namespace auth = webserver::auth;

std::span<const std::uint8_t> Bytes(std::string_view text) {
  return {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
}

std::string Hex(std::span<const std::uint8_t> data) {
  constexpr std::string_view kDigits = "0123456789abcdef";
  std::string text;
  for (std::uint8_t byte : data) {
    text += kDigits[byte >> 4];
    text += kDigits[byte & 0x0F];
  }
  return text;
}

// ---------------------------------------------------------------------------
// Crypto

void TestSha256() {
  EXPECT_EQ(Hex(auth::Sha256Of({})),
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  EXPECT_EQ(Hex(auth::Sha256Of(Bytes("abc"))),
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  // 56 bytes: the length no longer fits into the first padding block.
  EXPECT_EQ(Hex(auth::Sha256Of(Bytes(
                "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"))),
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
  // Fed in odd pieces.
  auth::Sha256 sha;
  const std::string million(1'000'000, 'a');
  for (std::size_t i = 0; i < million.size(); i += 997) {
    sha.Update(Bytes(std::string_view(million).substr(i, 997)));
  }
  EXPECT_EQ(Hex(sha.Finish()),
            "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

void TestHmacAndPbkdf2() {
  // RFC 4231, test cases 2 and 6 (key longer than a block).
  EXPECT_EQ(Hex(auth::HmacSha256(Bytes("Jefe"))
                    .Compute(Bytes("what do ya want for nothing?"))),
            "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
  const std::vector<std::uint8_t> long_key(131, 0xaa);
  EXPECT_EQ(Hex(auth::HmacSha256(long_key).Compute(Bytes(
                "Test Using Larger Than Block-Size Key - Hash Key First"))),
            "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");

  std::array<std::uint8_t, 32> key{};
  auth::Pbkdf2HmacSha256(Bytes("password"), Bytes("salt"), 1, key);
  EXPECT_EQ(Hex(key),
            "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b");
  auth::Pbkdf2HmacSha256(Bytes("password"), Bytes("salt"), 4096, key);
  EXPECT_EQ(Hex(key),
            "c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a");
  // Two output blocks.
  std::array<std::uint8_t, 40> long_output{};
  auth::Pbkdf2HmacSha256(Bytes("passwordPASSWORDpassword"),
                         Bytes("saltSALTsaltSALTsaltSALTsaltSALTsalt"), 4096,
                         long_output);
  EXPECT_EQ(Hex(long_output),
            "348c89dbcbd32b2f32d814b8116e84cf2b17347ebc1800181c4e2a1fb8dd53e1"
            "c635518c7dac47e9");

  EXPECT_TRUE(auth::ConstantTimeEqual(Bytes("abc"), Bytes("abc")));
  EXPECT_TRUE(!auth::ConstantTimeEqual(Bytes("abc"), Bytes("abd")));
  EXPECT_TRUE(!auth::ConstantTimeEqual(Bytes("abc"), Bytes("ab")));
}

// ---------------------------------------------------------------------------
// Sessions

std::uint32_t fake_now_ms = 0;
std::uint8_t fake_random_seed = 0;

webserver::Platform FakePlatform() {
  return {.now_ms = [] noexcept { return fake_now_ms; },
          .random = [](std::span<std::uint8_t> bytes) noexcept {
            for (std::uint8_t& byte : bytes) {
              byte = fake_random_seed++;
            }
            return true;
          }};
}

std::string_view View(const auth::SessionManager::Token& token) {
  return {token.data(), token.size()};
}

void TestSessions() {
  // Built with the default login admin/admin.
  const auth::Credentials credentials = auth::BuildCredentials();
  EXPECT_EQ(credentials.username, std::string_view("admin"));
  const auth::SessionPolicy policy{
      .idle_timeout_ms = 1000, .max_failures = 3, .lockout_ms = 500};
  auth::SessionManager sessions(credentials, FakePlatform(), policy);
  fake_now_ms = 0;

  EXPECT_EQ(sessions.Login("admin", "wrong").error(),
            auth::LoginError::kInvalidCredentials);
  EXPECT_EQ(sessions.Login("root", "admin").error(),
            auth::LoginError::kInvalidCredentials);
  const auto token = sessions.Login("admin", "admin");
  EXPECT_TRUE(token.has_value());
  EXPECT_TRUE(sessions.Validate(View(*token)));
  EXPECT_TRUE(!sessions.Validate("not a token"));
  EXPECT_TRUE(!sessions.Validate(std::string(32, '0')));

  // The idle timer restarts on use.
  fake_now_ms = 900;
  EXPECT_TRUE(sessions.Validate(View(*token)));
  fake_now_ms = 1800;
  EXPECT_TRUE(sessions.Validate(View(*token)));
  fake_now_ms = 2800;
  EXPECT_TRUE(!sessions.Validate(View(*token)));

  // Logout.
  const auto second = sessions.Login("admin", "admin");
  sessions.Logout(View(*second));
  EXPECT_TRUE(!sessions.Validate(View(*second)));

  // Lockout after max_failures, also for the right password, until it ends.
  for (int i = 0; i < 3; ++i) {
    static_cast<void>(sessions.Login("admin", "bad"));
  }
  EXPECT_EQ(sessions.Login("admin", "admin").error(),
            auth::LoginError::kLockedOut);
  fake_now_ms += 500;
  EXPECT_TRUE(sessions.Login("admin", "admin").has_value());

  // The least recently used session makes room for a new one.
  std::vector<auth::SessionManager::Token> tokens;
  for (std::size_t i = 0; i < auth::SessionManager::kMaxSessions; ++i) {
    ++fake_now_ms;
    tokens.push_back(*sessions.Login("admin", "admin"));
  }
  ++fake_now_ms;
  EXPECT_TRUE(sessions.Validate(View(tokens[0])));  // Now the newest use.
  ++fake_now_ms;
  const auto extra = sessions.Login("admin", "admin");
  EXPECT_TRUE(sessions.Validate(View(*extra)));
  EXPECT_TRUE(sessions.Validate(View(tokens[0])));
  EXPECT_TRUE(!sessions.Validate(View(tokens[1])));

  EXPECT_EQ(auth::BearerToken("Bearer abc"), std::string_view("abc"));
  EXPECT_EQ(auth::BearerToken("bearer  abc "), std::string_view("abc"));
  EXPECT_TRUE(auth::BearerToken("Basic abc").empty());
  EXPECT_TRUE(auth::BearerToken("Bearer").empty());
}

void TestPasswordChange() {
  const auth::SessionPolicy policy{
      .idle_timeout_ms = 100'000, .max_failures = 3, .lockout_ms = 500};
  auth::SessionManager sessions(auth::BuildCredentials(), FakePlatform(),
                                policy);
  fake_now_ms = 0;
  EXPECT_TRUE(!sessions.password_changed());
  const auto mine = *sessions.Login("admin", "admin");
  const auto other = *sessions.Login("admin", "admin");

  EXPECT_EQ(sessions.ChangePassword("admin", "short", View(mine)).error(),
            auth::PasswordError::kInvalidPassword);
  EXPECT_EQ(sessions
                .ChangePassword("admin", std::string(65, 'x'), View(mine))
                .error(),
            auth::PasswordError::kInvalidPassword);
  EXPECT_EQ(sessions.ChangePassword("wrong", "new password", View(mine))
                .error(),
            auth::PasswordError::kWrongPassword);
  EXPECT_TRUE(!sessions.password_changed());
  EXPECT_TRUE(sessions.ChangePassword("admin", "new password", View(mine))
                  .has_value());
  EXPECT_TRUE(sessions.password_changed());
  // Only the session that changed it survives.
  EXPECT_TRUE(sessions.Validate(View(mine)));
  EXPECT_TRUE(!sessions.Validate(View(other)));
  EXPECT_EQ(sessions.Login("admin", "admin").error(),
            auth::LoginError::kInvalidCredentials);
  EXPECT_TRUE(sessions.Login("admin", "new password").has_value());
  // Same iterations and key size, new salt.
  const auth::Credentials& now = sessions.credentials();
  EXPECT_EQ(now.iterations, auth::BuildCredentials().iterations);
  EXPECT_EQ(now.derived_key.size(), auth::BuildCredentials().derived_key.size());
  EXPECT_EQ(now.salt.size(), 16U);

  // Wrong current passwords count towards the lockout.
  for (int i = 0; i < 3; ++i) {
    static_cast<void>(
        sessions.ChangePassword("bad", "another password", View(mine)));
  }
  EXPECT_EQ(sessions.Login("admin", "new password").error(),
            auth::LoginError::kLockedOut);
  EXPECT_EQ(sessions
                .ChangePassword("new password", "another password",
                                View(mine))
                .error(),
            auth::PasswordError::kLockedOut);
  fake_now_ms += 500;

  // A key from saved settings; out-of-range ones change nothing.
  auth::SessionManager restored(auth::BuildCredentials(), FakePlatform());
  const std::vector<std::uint8_t> salt(now.salt.begin(), now.salt.end());
  const std::vector<std::uint8_t> key(now.derived_key.begin(),
                                      now.derived_key.end());
  EXPECT_TRUE(!restored.SetPasswordKey({}, now.iterations, key));
  EXPECT_TRUE(!restored.SetPasswordKey(salt, 0, key));
  EXPECT_TRUE(!restored.SetPasswordKey(
      salt, auth::SessionManager::kMaxIterations + 1, key));
  EXPECT_TRUE(!restored.SetPasswordKey(salt, now.iterations,
                                       std::span(key).first(8)));
  EXPECT_TRUE(!restored.password_changed());
  EXPECT_TRUE(restored.Login("admin", "admin").has_value());
  EXPECT_TRUE(restored.SetPasswordKey(salt, now.iterations, key));
  EXPECT_TRUE(restored.Login("admin", "new password").has_value());
  EXPECT_EQ(restored.Login("admin", "admin").error(),
            auth::LoginError::kInvalidCredentials);
}

// ---------------------------------------------------------------------------
// Headers

void TestHeaders() {
  namespace http = webserver::http;
  constexpr std::string_view kHead =
      "POST /api/x?a=1 HTTP/1.1\r\nHost: dev\r\n"
      "content-type: application/x-flatbuffers; charset=x\r\n"
      "Authorization:  Bearer t0k \r\nContent-Length: 12";
  static_assert(http::FindHeader(kHead, "Host") == "dev");
  static_assert(http::FindHeader(kHead, "AUTHORIZATION") == "Bearer t0k");
  static_assert(http::FindHeader(kHead, "Content-Length") == "12");
  static_assert(http::FindHeader(kHead, "Accept").empty());
  static_assert(http::MediaType(http::FindHeader(kHead, "Content-Type")) ==
                "application/x-flatbuffers");
  static_assert(http::PathOf("/api/x?a=1") == "/api/x");
  static_assert(http::ParseMethod("DELETE") == HttpMethod::kDelete);
  static_assert(http::ParseMethod("PATCH") == HttpMethod::kUnknown);

  HttpResponse response;
  response.content_encoding = "gzip";
  std::array<char, 128> buffer;
  EXPECT_EQ(http::FormatExtraHeaders(response, buffer),
            std::string_view("Content-Encoding: gzip\r\n"
                             "Cache-Control: no-store\r\n"
                             "X-Content-Type-Options: nosniff\r\n"));
  // NUL-terminated after the returned text, whatever the buffer held (NetX
  // checks strlen() against the length).
  buffer.fill('x');
  const std::string_view text = http::FormatExtraHeaders(response, buffer);
  EXPECT_EQ(buffer[text.size()], '\0');
  std::array<char, 30> small;
  small.fill('x');
  const std::string_view first = http::FormatExtraHeaders(response, small);
  EXPECT_EQ(first, std::string_view("Content-Encoding: gzip\r\n"));
  EXPECT_EQ(small[first.size()], '\0');
  std::array<char, 24> exact;  // No room for the terminator: left out.
  EXPECT_TRUE(http::FormatExtraHeaders(response, exact).empty());
  EXPECT_EQ(webserver::StatusLine(HttpStatus::kUnprocessableEntity),
            std::string_view("422 Unprocessable Entity"));
}

// ---------------------------------------------------------------------------
// Routing, resources and the auth API

using webserver::Access;
using webserver::Route;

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

std::string_view Text(const HttpResponse& response) {
  return {reinterpret_cast<const char*>(response.body().data()),
          response.body().size()};
}

std::vector<std::uint8_t> Finished(flatbuffers::FlatBufferBuilder& builder) {
  return {builder.GetBufferPointer(),
          builder.GetBufferPointer() + builder.GetSize()};
}

std::vector<std::uint8_t> LoginBody(std::string_view user,
                                    std::string_view password) {
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(api::CreateLoginRequest(builder, builder.CreateString(user),
                                         builder.CreateString(password)));
  return Finished(builder);
}

std::vector<std::uint8_t> PasswordBody(std::string_view current,
                                       std::string_view next) {
  flatbuffers::FlatBufferBuilder builder;
  builder.Finish(api::CreateChangePasswordRequest(
      builder, builder.CreateString(current), builder.CreateString(next)));
  return Finished(builder);
}

// The test application: the auth routes plus /api/hello (session) and
// /api/echo (public), the files of test/www.
struct TestApplication {
  struct Saved {
    int saves = 0;
    std::size_t scratch_size = 0;
  };

  explicit TestApplication(webserver::auth::PasswordStore store = {})
      : sessions(auth::BuildCredentials(), FakePlatform()),
        auth_api(sessions, store),
        auth_routes(auth_api.Routes()),
        routes{auth_routes[0],
               auth_routes[1],
               auth_routes[2],
               {HttpMethod::kGet, "/api/hello", Access::kSession, {&Hello, nullptr}},
               {HttpMethod::kPost, "/api/echo", Access::kPublic, {&Echo, nullptr}}},
        http({.resources = webserver::WebResources(),
              .routes = routes,
              .authorizer = auth_api.authorizer()}) {}

  auth::SessionManager sessions;
  auth::AuthApi auth_api;
  std::array<Route, 3> auth_routes;
  std::array<Route, 5> routes;
  webserver::HttpServer http;
};

const HttpResponse& Send(const webserver::HttpServer& server,
                         HttpResponse& response, HttpMethod method,
                         std::string_view path,
                         std::span<const std::uint8_t> body = {},
                         std::string_view authorization = {},
                         std::string_view content_type =
                             webserver::kFlatBufferType) {
  const HttpRequest request{
      .method = method,
      .path = path,
      .content_type = body.empty() ? std::string_view{} : content_type,
      .authorization = authorization,
      .body = body,
  };
  response.Reset();
  server.HandleRequest(request, response);
  return response;
}

void TestRouting() {
  TestApplication app;
  HttpResponse response;
  const auto& http = app.http;

  // Embedded files: "/" is index.html; HEAD has no body.
  EXPECT_EQ(Send(http, response, HttpMethod::kGet, "/").status, HttpStatus::kOk);
  EXPECT_EQ(response.content_type, std::string_view("text/html"));
  EXPECT_EQ(response.cache_control, std::string_view("no-cache"));
  EXPECT_EQ(Send(http, response, HttpMethod::kGet, "/assets/app-00000000.js").cache_control,
            std::string_view("public, max-age=31536000, immutable"));
  EXPECT_TRUE(Send(http, response, HttpMethod::kHead, "/index.html").body().empty());
  EXPECT_EQ(response.status, HttpStatus::kOk);
  EXPECT_EQ(Send(http, response, HttpMethod::kGet, "/missing").status,
            HttpStatus::kNotFound);
  EXPECT_EQ(Send(http, response, HttpMethod::kPost, "/index.html").status,
            HttpStatus::kMethodNotAllowed);

  // API: unknown path, wrong method, session required.
  EXPECT_EQ(Send(http, response, HttpMethod::kGet, "/api/nothing").status,
            HttpStatus::kNotFound);
  EXPECT_EQ(Send(http, response, HttpMethod::kPost, "/api/hello").status,
            HttpStatus::kMethodNotAllowed);
  EXPECT_EQ(Send(http, response, HttpMethod::kGet, "/api/hello").status,
            HttpStatus::kUnauthorized);
  const std::string_view echo_body = "ping";
  EXPECT_EQ(Text(Send(http, response, HttpMethod::kPost, "/api/echo",
                      Bytes(echo_body), {}, "text/plain")),
            echo_body);

  // Every route is in the path list; one that is not is found.
  EXPECT_TRUE(webserver::FindUndeclaredRoute(http.routes(), webserver::ApiPaths()) ==
              nullptr);
  EXPECT_EQ(webserver::ApiPaths().size(), 5U);
  const std::array<Route, 1> stray{
      {{HttpMethod::kGet, "/api/stray", Access::kPublic, {&Hello, nullptr}}}};
  EXPECT_TRUE(webserver::FindUndeclaredRoute(stray, webserver::ApiPaths()) ==
              &stray[0]);
}

void TestAuthApi() {
  TestApplication::Saved saved;
  TestApplication app({.save = [](void* context, const auth::Credentials&,
                                  std::span<std::uint8_t> scratch) noexcept {
                         auto& self = *static_cast<TestApplication::Saved*>(context);
                         ++self.saves;
                         self.scratch_size = scratch.size();
                         return true;
                       },
                       .context = &saved});
  HttpResponse response;
  const auto& http = app.http;
  fake_now_ms = 0;

  const auto wrong = LoginBody("admin", "wrong");
  EXPECT_EQ(Send(http, response, HttpMethod::kPost, "/api/auth/login", wrong).status,
            HttpStatus::kUnauthorized);
  EXPECT_EQ(Send(http, response, HttpMethod::kPost, "/api/auth/login", wrong, {},
                 "text/plain")
                .status,
            HttpStatus::kUnsupportedMediaType);
  const std::vector<std::uint8_t> garbage{1, 2, 3};
  EXPECT_EQ(Send(http, response, HttpMethod::kPost, "/api/auth/login", garbage).status,
            HttpStatus::kBadRequest);

  const auto login = LoginBody("admin", "admin");
  Send(http, response, HttpMethod::kPost, "/api/auth/login", login);
  EXPECT_EQ(response.status, HttpStatus::kOk);
  flatbuffers::Verifier verifier(response.body().data(), response.body().size());
  EXPECT_TRUE(verifier.VerifyBuffer<api::LoginResponse>(nullptr));
  const auto* result = flatbuffers::GetRoot<api::LoginResponse>(response.body().data());
  const std::string bearer = "Bearer " + std::string(result->token()->string_view());

  EXPECT_EQ(Text(Send(http, response, HttpMethod::kGet, "/api/hello", {}, bearer)),
            std::string_view("hello"));

  // A changed password goes to the PasswordStore with the response buffer.
  const auto change = PasswordBody("admin", "new password");
  EXPECT_EQ(Send(http, response, HttpMethod::kPost, "/api/auth/password", change,
                 bearer)
                .status,
            HttpStatus::kNoContent);
  EXPECT_EQ(saved.saves, 1);
  EXPECT_EQ(saved.scratch_size, HttpResponse::kBufferSize);

  EXPECT_EQ(Send(http, response, HttpMethod::kPost, "/api/auth/logout", {}, bearer)
                .status,
            HttpStatus::kNoContent);
  EXPECT_EQ(Send(http, response, HttpMethod::kGet, "/api/hello", {}, bearer).status,
            HttpStatus::kUnauthorized);
}

// ---------------------------------------------------------------------------
// Stream parser (lwIP, POSIX)

using webserver::detail::HttpConnection;

// Feeds `stream` in pieces of `piece` bytes until the request is complete or
// failed; the number of bytes it took.
std::size_t FeedInPieces(HttpConnection& connection, std::string_view stream,
                         std::size_t piece) {
  std::size_t offset = 0;
  while (offset < stream.size() &&
         connection.state() == HttpConnection::State::kReading) {
    const std::size_t count = std::min(piece, stream.size() - offset);
    offset += connection.Feed(Bytes(stream.substr(offset, count)));
  }
  return offset;
}

void TestHttpConnection() {
  static HttpConnection connection;
  constexpr std::string_view kNext = "GET / HTTP/1.1\r\n\r\n";
  const std::string stream = std::string(
      "POST /api/echo?x=1 HTTP/1.1\r\nHost: a\r\n"
      "Content-Type: text/plain; charset=utf-8\r\nContent-Length: 5\r\n\r\n"
      "hello") + std::string(kNext);
  // Every split, including one byte at a time.
  for (std::size_t piece = 1; piece <= stream.size(); ++piece) {
    connection.Reset();
    const std::size_t used = FeedInPieces(connection, stream, piece);
    EXPECT_EQ(connection.state(), HttpConnection::State::kComplete);
    const HttpRequest request = connection.request();
    EXPECT_EQ(request.method, HttpMethod::kPost);
    EXPECT_EQ(request.path, std::string_view("/api/echo"));
    EXPECT_EQ(request.content_type, std::string_view("text/plain"));
    EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(request.body.data()),
                               request.body.size()),
              std::string_view("hello"));
    EXPECT_TRUE(connection.keep_alive());
    EXPECT_EQ(std::string_view(stream).substr(used), kNext);
  }
  connection.Reset();
  EXPECT_EQ(connection.Feed(Bytes(kNext)), kNext.size());
  EXPECT_EQ(connection.state(), HttpConnection::State::kComplete);
  EXPECT_TRUE(connection.request().body.empty());

  const auto expect_error = [](std::string_view text, HttpStatus status) {
    connection.Reset();
    FeedInPieces(connection, text, 7);
    EXPECT_EQ(connection.state(), HttpConnection::State::kError);
    EXPECT_EQ(connection.error(), status);
    EXPECT_TRUE(!connection.keep_alive());
  };
  expect_error("GARBAGE\r\n\r\n", HttpStatus::kBadRequest);
  expect_error("GET / SPDY/3\r\n\r\n", HttpStatus::kBadRequest);
  expect_error("POST /a HTTP/1.1\r\nContent-Length: 1x\r\n\r\n",
               HttpStatus::kBadRequest);
  expect_error("POST /a HTTP/1.1\r\nContent-Length: 513\r\n\r\n",
               HttpStatus::kPayloadTooLarge);
  expect_error("POST /a HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n",
               HttpStatus::kNotImplemented);
  expect_error("GET /" + std::string(webserver::kMaxRequestHeaderSize, 'a'),
               HttpStatus::kBadRequest);

  connection.Reset();
  FeedInPieces(connection, "GET / HTTP/1.0\r\n\r\n", 100);
  EXPECT_TRUE(!connection.keep_alive());
  connection.Reset();
  FeedInPieces(connection, "GET / HTTP/1.0\r\nConnection: Keep-Alive\r\n\r\n", 100);
  EXPECT_TRUE(connection.keep_alive());
  connection.Reset();
  FeedInPieces(connection, "GET / HTTP/1.1\r\nConnection: close\r\n\r\n", 100);
  EXPECT_TRUE(!connection.keep_alive());

  HttpResponse response;
  response.SetText(HttpStatus::kOk, "hi");
  std::array<char, webserver::detail::kMaxResponseHeadSize> buffer;
  EXPECT_EQ(webserver::detail::FormatResponseHead(response, false, buffer),
            std::string_view("HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n"
                             "Content-Length: 2\r\nCache-Control: no-store\r\n"
                             "X-Content-Type-Options: nosniff\r\n"
                             "Connection: close\r\n\r\n"));
  std::array<char, 40> small;
  EXPECT_TRUE(webserver::detail::FormatResponseHead(response, true, small).empty());
}

// ---------------------------------------------------------------------------
// posix backend, end to end

// One request over a new connection; the whole answer (the server closes).
std::string Exchange(std::uint16_t port, std::string_view request) {
  const int client = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = htons(port);
  std::string answer;
  if (::connect(client, reinterpret_cast<const sockaddr*>(&address),
                sizeof(address)) == 0 &&
      ::send(client, request.data(), request.size(), MSG_NOSIGNAL) ==
          static_cast<ssize_t>(request.size())) {
    std::array<char, 4096> chunk;
    ssize_t count = 0;
    while ((count = ::recv(client, chunk.data(), chunk.size(), 0)) > 0) {
      answer.append(chunk.data(), static_cast<std::size_t>(count));
    }
  }
  ::close(client);
  return answer;
}

void TestPosixServer() {
  TestApplication app;
  webserver::Server server{app.http, {.port = 0, .loopback_only = true}};
  EXPECT_TRUE(server.Start().has_value());
  EXPECT_EQ(server.Start().error(), webserver::ServerError::kAlreadyStarted);
  const std::uint16_t port = server.port();
  EXPECT_TRUE(port != 0);

  const std::string page = Exchange(port, "GET / HTTP/1.1\r\nHost: x\r\n\r\n");
  EXPECT_TRUE(page.starts_with("HTTP/1.1 200 OK\r\n"));
  EXPECT_TRUE(page.find("Content-Type: text/html\r\n") != std::string::npos);
  EXPECT_TRUE(page.find("Connection: close\r\n") != std::string::npos);

  const std::string echo = Exchange(
      port, "POST /api/echo HTTP/1.1\r\nContent-Type: text/plain\r\n"
            "Content-Length: 4\r\n\r\npong");
  EXPECT_TRUE(echo.starts_with("HTTP/1.1 200 OK\r\n"));
  EXPECT_TRUE(echo.ends_with("\r\n\r\npong"));
  EXPECT_TRUE(Exchange(port, "GET /api/hello HTTP/1.1\r\n\r\n")
                  .starts_with("HTTP/1.1 401 Unauthorized\r\n"));
  EXPECT_TRUE(Exchange(port, "POST /api/echo HTTP/1.1\r\nContent-Length: 9999\r\n\r\n")
                  .starts_with("HTTP/1.1 413 Payload Too Large\r\n"));
  server.Stop();
  server.Stop();  // Harmless.

  // A route missing from the path list keeps the server from starting.
  const std::array<Route, 1> stray{
      {{HttpMethod::kGet, "/api/stray", Access::kPublic, {&Hello, nullptr}}}};
  webserver::HttpServer stray_http({.resources = {}, .routes = stray});
  webserver::Server stray_server{stray_http, {.port = 0, .loopback_only = true}};
  EXPECT_EQ(stray_server.Start().error(), webserver::ServerError::kUndeclaredPath);
}

}  // namespace

int main() {
  logging::Init({
      .core = "test",
      .sink = {[](void*, std::span<const std::uint8_t> line) noexcept {
                 return ::write(STDOUT_FILENO, line.data(), line.size()) >= 0;
               },
               nullptr},
      .level = logging::Level::kInfo,
  });
  TestSha256();
  TestHmacAndPbkdf2();
  TestSessions();
  TestPasswordChange();
  TestHeaders();
  TestRouting();
  TestAuthApi();
  TestHttpConnection();
  TestPosixServer();
  if (failures != 0) {
    std::printf("%d check(s) failed\n", failures);
    return EXIT_FAILURE;
  }
  std::printf("all webserver tests passed\n");
  return EXIT_SUCCESS;
}
