# embedded-webserver

A web server library for embedded systems on several network stacks. The
application writes its routes, handlers and web UI once; the network stack
is chosen in CMake and stays out of the application code. No heap, no
exceptions, no RTTI; handlers are `noexcept`, buffers have compile-time
sizes. No MCU or driver dependency: what the library needs from the
platform (time, random numbers, where to keep a changed password) are hooks
the application fills.

Design and decisions: [docs/design/README.md](docs/design/README.md).

| Backend | Stack | Status |
|---|---|---|
| `netxduo` | NetX Duo web server addon (ThreadX) | used by the STM32H755 firmware of stm32_webserver |
| `posix` | BSD sockets, one server thread | PC: UI development, host tests |
| `zephyr` | Zephyr HTTP server | `test/zephyr` on `native_sim` (curl and the login checked by hand) |
| `lwip` | lwIP raw/altcp API (NO_SYS or tcpip thread) | host test on lwIP's loopback netif, `LWIP_ALTCP` 0 and 1 |

## Layout

| Path | What |
|---|---|
| `include/webserver/` | core: `http_types.h` (request, response, status), `http_headers.h`, `api_router.h` (`Route`, `Access`, `BindHandler`), `http_server.h` (`HttpServer`: routes + embedded files), `resource_registry.h`, `platform.h`, `api_paths.h` (the application's path list), `server.h` (`webserver::Server`) |
| `include/webserver/auth/` | auth module: `SessionManager`, `AuthApi`, `PasswordStore`, SHA-256/HMAC/PBKDF2, `BuildCredentials()` |
| `include/webserver/flatbuffer_io.h` | FlatBuffers request decoding and response building in the response buffer (`FlatBufferArena`, `ResponseBuilder`, `DecodeRequest`) |
| `include/webserver/detail/` | the HTTP/1.1 stream parser of the lwIP and POSIX backends (not for applications) |
| `backends/<name>/` | `webserver::Server` for one stack and its `BackendConfig` (`include/webserver/backend_config.h`) |
| `schema/auth.fbs` | login and password payloads |
| `tools/` | `embed_resources.mjs` (a directory of files into C++ arrays), `derive_key.mjs` (the build-time password key) |
| `web/lib/` | TypeScript for the application's UI: `http.ts` (requests with the bearer token, `ApiError`), `session.ts`, `flatbuffers.ts`, `auth.ts` (login, logout, password) |
| `webserver.cmake` | the CMake functions below |
| `test/` | host tests (the top-level `CMakeLists.txt` builds them) |

## Using it

```cmake
include(<embedded-webserver>/webserver.cmake)
webserver_add(my_firmware BACKEND netxduo
  API_PATHS my_app/api_paths.h API_PATHS_MACRO MY_APP_API_PATHS)
webserver_add_auth(my_firmware)                         # optional
webserver_add_flatbuffers(my_firmware SCHEMAS my.fbs)   # optional
webserver_add_resources(my_firmware DIR <built UI> DEPENDS <its stamp>)
target_link_libraries(my_firmware PRIVATE embedded_core::logging)
```

The functions add sources to the target, so they compile with its flags and
its stack configuration (`nx_user.h`, ...). Tools are paths, never searched
in `PATH`: `FLATC_EXECUTABLE` (schemas, auth) and `NODE_EXECUTABLE` (auth,
resources), as cache or environment variables.

Application code, the same on every backend:

```cpp
// my_app/api_paths.h: every API path once (webserver/api_paths.h)
#define MY_APP_API_PATHS(X, ...)            \
  WEBSERVER_AUTH_API_PATHS(X, __VA_ARGS__)  \
  X(__VA_ARGS__, status, "/api/status")

// my_app.cc
webserver::auth::SessionManager sessions{webserver::auth::BuildCredentials(), platform};
webserver::auth::AuthApi auth{sessions};
const auto auth_routes = auth.Routes();
const webserver::Route routes[] = {
    auth_routes[0], auth_routes[1], auth_routes[2],
    {webserver::HttpMethod::kGet, "/api/status", webserver::Access::kSession,
     webserver::BindHandler<&StatusApi::Get>(status_api)},
};
webserver::HttpServer http{{.resources = webserver::WebResources(),
                            .routes = routes,
                            .authorizer = auth.authorizer()}};
```

Platform glue, the only code that names the stack (data, no callbacks):

```cpp
webserver::Server server{http, {.ip = &ip, .packet_pool = &http_pool,
                                .stack = http_stack, .port = 80}};  // netxduo
webserver::Server server{http, {.port = 8080}};                     // posix, zephyr
if (!server.Start()) { /* ServerError: path list, config, stack */ }
```

`Server::Start()` first checks that every route's path is in the path list
(`ServerError::kUndeclaredPath`, logged), on every backend: the Zephyr
backend defines its resources from that list at compile time, and the check
keeps the list complete wherever the application runs first. Handlers run on
the backend's server thread, one request at a time.

### Requests and responses

`HttpRequest` has the method, the path without the query, the media type,
the `Authorization` value and the body (at most `kMaxRequestBodySize` = 512
bytes; headers at most `kMaxRequestHeaderSize` = 2 KiB; the backends answer
413/400 beyond). A handler fills `HttpResponse`: a text, an empty status, or
a body in `response.buffer()` (4 KiB, FlatBuffers are built there with
`ResponseBuilder`) or in static memory (embedded files).

### Auth module

Login with a build-time account (`WEBSERVER_ADMIN_USER`,
`WEBSERVER_ADMIN_PASSWORD`, default admin/admin with a CMake warning,
`WEBSERVER_PASSWORD_ITERATIONS`): only a PBKDF2-HMAC-SHA-256 key with a
random per-build-directory salt goes into the image. Sessions are
`Authorization: Bearer <32 hex digits>` tokens in RAM (4 at most, least
recently used evicted, 15 min idle timeout); 5 failed logins in a row lock
logins for 30 s. The password can be changed (`POST /api/auth/password`,
8..64 bytes, new salt); `PasswordStore::save` lets the application keep it,
`SessionManager::SetPasswordKey()` restores it at start. Plain HTTP sends
the password in clear text: trusted networks only.

| Method, path | Access | Request | Answer |
|---|---|---|---|
| `POST /api/auth/login` | public | `LoginRequest` | 200 `LoginResponse {token, idle_timeout_s}`, 401, 429 |
| `POST /api/auth/logout` | session | - | 204 |
| `POST /api/auth/password` | session | `ChangePasswordRequest` | 204 (other sessions end); 403 wrong current password; 422 invalid new one; 429 locked out; 500 changed but not saved |

### Embedded files

`webserver_add_resources(<target> DIR <dir>)` embeds every file under the
directory (`tools/embed_resources.mjs`): served at its relative path,
`/index.html` also at `/`, gzipped when smaller, `Cache-Control` by name
(`*.html` no-cache, `assets/` immutable for content-hashed names, others one
day). It generates `web_resources.h` with `WebResources()` and the
`WEBSERVER_WEB_RESOURCES` X-macro. Building the UI is the application's
(any bundler); its UI can import `web/lib/` (see that directory's files)
and the TypeScript of `schema/auth.fbs` under the `@webserver-api` alias.

## Building and testing on the PC

```bash
git submodule update --init --recursive
cmake -S . -B build -G Ninja -DFLATC_EXECUTABLE=<flatc> -DNODE_EXECUTABLE=<node>
cmake --build build && ctest --test-dir build --output-on-failure
```

embedded-core comes from `external/embedded-core`, or from a checkout next to
this one (`../embedded-core`); `WEBSERVER_EMBEDDED_CORE_DIR` overrides both.
`webserver_lwip_test0/1` cover the lwip backend (see "lwIP"; lwIP from
`external/lwip` or `WEBSERVER_LWIP_DIR`, skipped without it).
`webserver_test` covers SHA-256/HMAC/PBKDF2 vectors, sessions, password
change, header parsing, routing and embedded files, the path list check, the
auth API with its password store, the stream parser fed in every split, and
the posix backend end to end over a socket.

## Zephyr

`webserver_add(app BACKEND zephyr ...)` in a Zephyr application: the
backend defines the HTTP service (`webserver_service`), one dynamic
resource per path of the API path list and one static resource per
embedded file, and adds their linker section (`backends/zephyr/sections-rom.ld`);
the application only calls `Server::Start()`. Zephyr serves the embedded
files itself (GET only, its own headers: no `Cache-Control`) and answers 404
for unknown paths. Kconfig: `CONFIG_HTTP_SERVER`,
`CONFIG_HTTP_SERVER_CAPTURE_HEADERS`, `CONFIG_HTTP_SERVER_MAX_HEADER_LEN=64`
(checked), see `test/zephyr/prj.conf`. The test application:

```bash
west build -b native_sim/native/64 test/zephyr -- \
  -DFLATC_EXECUTABLE=<flatc> -DNODE_EXECUTABLE=<node>
build/zephyr/zephyr.exe     # port 8080 (CONFIG_TEST_HTTP_PORT), host sockets
```

## lwIP

`webserver_add(fw BACKEND lwip ...)`; the target brings lwIP's headers and
its `lwipopts.h` (its lwIP library). The backend uses the altcp API, so it
works with `LWIP_ALTCP` 0 (plain `tcp_*`) or 1 (then
`BackendConfig::allocator` can be an `altcp_tls` allocator for HTTPS).
`Start()`, `Stop()` and the handlers run in lwIP's context: the NO_SYS main
loop, or the tcpip thread (`tcpip_callback()`, or with `LOCK_TCPIP_CORE()`);
handlers must not block. Up to `WEBSERVER_LWIP_MAX_CONNECTIONS` (4)
connections, each with its own request parser (2.5 KiB); keep-alive and
pipelining; one response is queued at a time (the others wait): its head
and a dynamic body are copied into lwIP, embedded files are sent in place
from flash. Idle connections close after `BackendConfig::idle_timeout_s`.
The test (`test/lwip/`) runs lwIP with NO_SYS on its loopback netif against
raw TCP clients in the same process: files, a body larger than the send
buffer, pipelining, three connections at once, errors, the idle timeout,
too many connections, `Stop()`.

## Adding a backend

A backend is `backends/<name>/include/webserver/backend_config.h`
(`BackendConfig`, `detail::BackendState`, a forward declaration of
`detail::BackendAccess`) and a source that defines `Server::Start()`,
`Stop()`, `port()` and `detail::BackendAccess` (which reaches `http_` and
`state_`). `Start()` begins with `CheckRoutes()`. A stack with its own HTTP
server copies requests into `HttpRequest` (netxduo); a byte stream uses
`detail::HttpConnection` and `detail::FormatResponseHead()` (posix). Add the
name to `WEBSERVER_BACKENDS` and its sources to `webserver_add()`.
