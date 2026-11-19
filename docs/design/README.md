# embedded-webserver: platform-independent library (design)

Status: **agreed**; steps 1-3 of section 6 done (core, auth, flatbuffers,
resources, stream parser, netxduo and posix backends; the application moved
out), steps 4 (Zephyr) and 5 (lwIP) open. Describes how the library is split
from the application that grew inside it (the STM32 UART/bridge web UI of
`stm32_webserver`) and how the network stack is hidden behind one interface.

## 1. Goal

A web server library for embedded systems that runs on several network
stacks (NetX Duo, Zephyr, lwIP; POSIX for the PC) without the application
seeing which one:

- The application writes its routes, handlers and web UI once. The backend
  is chosen in CMake. The only platform-specific code the application writes
  is the backend configuration (which IP instance, which thread stack), and
  that is data, not callback wiring.
- No heap, no exceptions, no RTTI. Handlers are `noexcept`, buffers have
  compile-time sizes, callbacks are function pointer + `void* context`.
- No MCU dependency. The library uses no HAL, LL, CMSIS or driver library.
  What it needs from the platform (time, random numbers, storage) are hooks
  that the application fills, on the STM32 with CppHalDriver.

Non-goals: TLS (left to the stack, see `docs/TODO.md` of the application),
WebSocket, HTTP/2, more than one listening port.

## 2. What is wrong today

| Problem | Where |
|---|---|
| The library is one fixed application: `WebApplication` builds exactly 8 routes (auth, system, UART, bridge, settings reset) into a `std::array<Route, 8>`; an application cannot add or remove routes. | `include/webserver/web_application.h` |
| UART and Ethernet-UART bridge concepts live in the library: `UartPort`, `UartService`, `UartServiceLock`, port capabilities, bridge settings, their API and FlatBuffers codec. | `include/webserver/uart/`, `source/uart/` |
| The project's schemas and persisted settings: `uart.fbs`, `system.fbs`, `settings.fbs` (`SavedSettings` = UART ports + bridges + password). `SettingsStore` knows `UartService`. | `schema/`, `settings/` |
| The project's web UI: per-port pages, bridge card, device page, `configure_bridge.mjs`. | `web/` |
| The project's path list, in a public header, because Zephyr needs paths at compile time. | `WEBSERVER_API_PATHS` |
| Every stack has its own API towards the application: NetX `Adapter::HandleRequest(server, type, resource, packet)` that the application wires into `nx_web_http_server_create()` itself; Zephyr `HTTP_SERVICE_DEFINE` plus two library macros in application code; POSIX `HttpListener::Run(port)`. | `adapters/*`, `CM7/app/source/app/netxduo_app.cc` |
| No lwIP support. | |
| The PC host program is the project's application with simulated UART ports. | `host/` |

What is already generic and stays: the request/response types, the header
parser, `ApiRouter`, `HttpServer` (API + embedded files), `ResourceRegistry`,
`Platform`, login and sessions (`SessionManager`, SHA-256/HMAC/PBKDF2,
`AuthApi`), the FlatBuffers arena and I/O helpers, and the build step that
embeds a directory of files as gzipped byte arrays. The library does not use
the ST HAL/LL today either: it has no hardware access at all.

## 3. Target structure

![components](components.puml)

### 3.1 Modules

| Module | Content | CMake |
|---|---|---|
| core | `http_types.h`, `http_headers.h`, `api_router.h`, `http_server.h`, `resource_registry.h`, `platform.h`, `server.h` | `webserver_add(<target> BACKEND <b> API_PATHS <header>)` |
| backends | `backends/{netxduo,zephyr,lwip,posix}`: each implements `webserver::Server` for its stack | selected by `BACKEND` |
| auth (optional) | `SessionManager`, crypto, `AuthApi` (login, logout, password), `auth.fbs`, build-time credentials | `webserver_add_auth(<target>)` |
| flatbuffers (optional) | `FlatBufferArena`, request/response helpers, schema code generation | `webserver_add_flatbuffers(<target> SCHEMAS ...)` |
| resources | embeds a directory of built files (`WebResources()`, X-macro list for Zephyr) | `webserver_add_resources(<target> DIR <dist>)` |
| web client (optional) | TypeScript sources the application's UI imports: HTTP client with bearer token, session handling, FlatBuffers helpers, the auth API calls (the views stay the application's) | `web/lib/` (no build of its own) |

The application owns its routes, handlers, schemas, persisted settings and
the UI build (npm, bundler, CSS). The library embeds the result.

### 3.2 Application code

Platform independent (the same file on every backend):

```cpp
// web_app/source/routes.cc
constexpr webserver::Route kRoutes[] = {
    {HttpMethod::kGet, "/api/uart/ports", Access::kSession, BindHandler<&UartApi::ListPorts>(uart_api)},
    {HttpMethod::kPost, "/api/uart/config", Access::kSession, BindHandler<&UartApi::Configure>(uart_api)},
    // ... plus webserver::auth::Routes(auth_api)
};
webserver::HttpServer http{{.routes = kRoutes, .resources = webserver::WebResources(),
                            .authorizer = auth_api.authorizer()}};
```

Platform glue (one file per platform, data only):

```cpp
// CM7/app/source/app/netxduo_app.cc
webserver::Server server{http, {.ip = &ip, .packet_pool = &http_pool,
                                .stack = http_stack, .priority = 4, .port = 80}};
server.Start();
```

`webserver::Server` has the same members on every backend:

```cpp
class Server {
 public:
  Server(const HttpServer& http, const BackendConfig& config) noexcept;
  std::expected<void, Error> Start() noexcept;  // Error: kStack, kConfig, kPaths
  void Stop() noexcept;                         // not on Zephyr (services are static)
};
```

`BackendConfig` is the selected backend's configuration struct (one header
per backend, `webserver/backend_config.h` resolves to it). It is the only
type that differs between platforms:

| Backend | `BackendConfig` | Thread that runs the handlers |
|---|---|---|
| netxduo | `NX_IP*`, HTTP packet pool, thread stack and priority, port | the NetX web server thread; the backend owns `NX_WEB_HTTP_SERVER` and its request callback |
| zephyr | port (the service is defined by the backend from the generated lists) | Zephyr's HTTP server thread |
| lwip | port, number of connections | the tcpip thread (raw/altcp API): handlers must not block |
| posix | port | the thread that calls `Start()` (blocks) |

### 3.3 Zephyr and the path list

Zephyr's HTTP server defines resources at compile time
(`HTTP_RESOURCE_DEFINE` in iterable linker sections) and gives a dynamic
resource to one client at a time, answering 409 to the others. One catch-all
resource therefore fails the browser's parallel requests, and every API path
needs its own resource defined at namespace scope.

Proposal: the application lists its API paths once, in a header named in
CMake, on every backend:

```cpp
// web_app/include/web_app/api_paths.h
#define WEB_APP_API_PATHS(X, ...)            \
  X(__VA_ARGS__, 0, "/api/auth/login")       \
  X(__VA_ARGS__, 1, "/api/uart/ports")       \
  ...
```

```cmake
webserver_add(stm32_webserver_CM7 BACKEND netxduo
  API_PATHS web_app/api_paths.h MACRO WEB_APP_API_PATHS)
```

- The Zephyr backend generates its service and one resource per path from it
  (and one static resource per embedded file from the resources list). No
  Zephyr code in the application.
- Every backend's `Start()` checks that each route path is in the list
  (`Error::kPaths`), so a route forgotten in the list fails on the PC and on
  the NetX board, not only on Zephyr.
- `webserver::auth::kApiPaths` gives the auth module's own paths for the
  list.

(Rejected: requiring the list only with `BACKEND zephyr`; a missing entry
would show up only there.)

### 3.4 Stream backends (lwIP, POSIX)

NetX Duo and Zephyr bring an HTTP server; lwIP's `httpd` is file/CGI based
and has no usable request hook for an API, and POSIX has none. Both get the
same HTTP/1.1 connection parser on top of a byte stream
(`source/detail/http_connection.cc`: request line, headers into a fixed
buffer, `Content-Length` body, keep-alive, response serialization,
`kMaxRequestHeaderSize`/`kMaxRequestBodySize` limits). The posix backend
already contains most of it; it moves into the shared part and gets host
tests that feed it in arbitrary chunk sizes.

![request](request_sequence.puml)

### 3.5 Platform hooks

Unchanged in spirit, collected in `webserver::Platform`:

- `now_ms` (session timeouts, login lockout),
- `random` (session tokens, password salt),
- for auth: `PasswordStore{save}` to keep a changed password; the
  application decides where (on the CM7: inside its own settings record in
  the flash log, as today).

The library does not have a settings store any more: what is saved and how
it is encoded is the application's (it was UART + bridges + password).

## 4. What moves to the application (stm32_webserver)

A platform-independent `web_app/` in the superproject, linked by the CM7
image and by the PC host program:

| From the library | To `web_app/` |
|---|---|
| `include/webserver/uart/*`, `source/uart/*` (`UartPort`, `UartService`, API, codec) | `web_app/include/web_app/uart/`, `web_app/source/uart/` |
| `system/system_api.*`, `settings/*`, `web_application.*` | `web_app/` (the composition of the routes is the application's) |
| `schema/{uart,system,settings}.fbs` | `web_app/schema/` |
| `web/` except the generic client parts | `web_app/web/` (its own `npm` build) |
| `host/` (simulated ports, `webserver_host`) and the UART/settings/application tests | `web_app/host/` |

`CM7/app/source/app/web_uart_ports.cc` and `settings_storage.cc` stay where
they are and connect `web_app` to CppHalDriver and the flash log.

## 5. Tests

| Where | What |
|---|---|
| library `test/` | headers, router, `HttpServer`, resources, auth and crypto, FlatBuffers helpers, the stream parser (chunked input, limits), path list check, a minimal example application on the posix backend (curl-like requests over a socket) |
| `web_app/host/` | UART API and service, bridge settings, settings encoding bounds, the whole application on the posix backend, the UI smoke test |
| board | the existing UI smoke test and bridge suite (`tools/bridge_test/`) against the CM7 |

lwIP is tested on the PC with lwIP's unix port (tap interface) once the
backend exists; there is no lwIP target board in this project.

## 6. Steps

1. This design (agreed before code).
2. Library: `Server`/`BackendConfig`, route table and path list check,
   shared stream parser; netxduo and posix backends on the new interface;
   auth, flatbuffers and resources as separate CMake functions; host tests.
3. Application: `web_app/` with the moved code, schemas and UI; CM7 on the
   new interface; `webserver_host` from `web_app/host/`. Firmware build,
   host tests, then the UI smoke test and bridge suite on the board.
4. Zephyr backend on the new interface (built for `native_sim`, as before).
5. lwIP backend (raw/altcp API on the shared parser), tested with the unix
   port.

Each step is committed in the library first, then the gitlink here.

## 7. Decisions (2026-11-19)

1. The API path list is required on every backend (section 3.3).
2. The lwIP backend uses the raw/altcp API on the tcpip thread; handlers
   must not block.
3. The web client is plain TypeScript in `web/lib/`, bundled by the
   application's UI build.
