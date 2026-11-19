// Host test of the lwip backend: lwIP with NO_SYS on its loopback netif,
// the server and raw TCP clients in this process, time advanced by hand.
// Small send buffer (lwipopts.h), so that responses go out in parts.

#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "logging/logger.h"
#include "lwip/init.h"
#include "lwip/ip_addr.h"
#include "lwip/netif.h"
#include "lwip/tcp.h"
#include "lwip/timeouts.h"
#include "web_resources.h"
#include "webserver/api_paths.h"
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

std::uint32_t now_ms = 0;

}  // namespace

extern "C" u32_t sys_now(void) { return now_ms; }
extern "C" u32_t lwip_port_rand(void) { return static_cast<u32_t>(std::rand()); }

namespace {

using webserver::Access;
using webserver::HttpMethod;
using webserver::HttpRequest;
using webserver::HttpResponse;
using webserver::HttpStatus;
using webserver::Route;

void Hello(void*, const HttpRequest&, HttpResponse& response) noexcept {
  response.SetText(HttpStatus::kOk, "hello");
}

std::string BigBody() {
  std::string text(3000, ' ');
  for (std::size_t i = 0; i < text.size(); ++i) {
    text[i] = static_cast<char>('a' + i % 26);
  }
  return text;
}

// Several send buffers' worth, from the response buffer (copied into lwIP).
void Big(void*, const HttpRequest&, HttpResponse& response) noexcept {
  response.SetText(HttpStatus::kOk, BigBody());
}

void Echo(void*, const HttpRequest& request, HttpResponse& response) noexcept {
  response.SetText(HttpStatus::kOk,
                   {reinterpret_cast<const char*>(request.body.data()), request.body.size()});
}

const std::array<Route, 3> kRoutes{{
    {HttpMethod::kGet, "/api/hello", Access::kPublic, {&Hello, nullptr}},
    {HttpMethod::kGet, "/api/big", Access::kPublic, {&Big, nullptr}},
    {HttpMethod::kPost, "/api/echo", Access::kPublic, {&Echo, nullptr}},
}};

// Runs lwIP (loopback delivery, timers) until `done` or `max_ms` pass.
void RunUntil(const std::function<bool()>& done, std::uint32_t max_ms = 5000) {
  for (std::uint32_t elapsed = 0; elapsed < max_ms && !done(); elapsed += 5) {
    netif_poll_all();
    sys_check_timeouts();
    now_ms += 5;
  }
  netif_poll_all();
}

// A raw TCP client: sends `request` once connected, collects the answer.
struct Client {
  tcp_pcb* pcb = nullptr;
  std::string request;
  std::string received;
  bool closed = false;  // By the server (FIN) or reset.
  bool reset = false;

  void Connect(std::uint16_t port, std::string text) {
    request = std::move(text);
    pcb = tcp_new();
    tcp_arg(pcb, this);
    tcp_recv(pcb, [](void* arg, tcp_pcb* p, pbuf* data, err_t) -> err_t {
      auto& self = *static_cast<Client*>(arg);
      if (data == nullptr) {
        self.closed = true;
        tcp_arg(p, nullptr);
        tcp_recv(p, nullptr);
        tcp_err(p, nullptr);
        tcp_close(p);
        self.pcb = nullptr;
        return ERR_OK;
      }
      for (pbuf* q = data; q != nullptr; q = q->next) {
        self.received.append(static_cast<const char*>(q->payload), q->len);
      }
      tcp_recved(p, data->tot_len);
      pbuf_free(data);
      return ERR_OK;
    });
    tcp_err(pcb, [](void* arg, err_t) {
      if (arg == nullptr) return;
      auto& self = *static_cast<Client*>(arg);
      self.closed = true;
      self.reset = true;
      self.pcb = nullptr;
    });
    ip_addr_t loopback;
    IP_ADDR4(&loopback, 127, 0, 0, 1);
    tcp_connect(pcb, &loopback, port, [](void* arg, tcp_pcb* p, err_t) -> err_t {
      auto& self = *static_cast<Client*>(arg);
      if (!self.request.empty()) {
        tcp_write(p, self.request.data(), static_cast<u16_t>(self.request.size()),
                  TCP_WRITE_FLAG_COPY);
        tcp_output(p);
      }
      return ERR_OK;
    });
  }

  void Close() {
    if (pcb != nullptr) {
      tcp_arg(pcb, nullptr);
      tcp_recv(pcb, nullptr);  // lwIP's default drops what still comes.
      tcp_err(pcb, nullptr);
      tcp_close(pcb);
      pcb = nullptr;
    }
  }

  std::size_t Responses() const {
    std::size_t count = 0;
    for (std::size_t at = received.find("HTTP/1.1 "); at != std::string::npos;
         at = received.find("HTTP/1.1 ", at + 1)) {
      ++count;
    }
    return count;
  }
};

void TestServer() {
  webserver::HttpServer http{{.resources = webserver::WebResources(), .routes = kRoutes}};
  webserver::Server server{http, {.port = 8080, .idle_timeout_s = 2}};
  EXPECT_TRUE(server.Start().has_value());
  EXPECT_TRUE(server.Start().error() == webserver::ServerError::kAlreadyStarted);
  const std::uint16_t port = server.port();

  // An embedded file (referenced, not copied), then the server closes.
  Client page;
  page.Connect(port, "GET / HTTP/1.1\r\nConnection: close\r\n\r\n");
  RunUntil([&] { return page.closed; });
  EXPECT_TRUE(page.received.starts_with("HTTP/1.1 200 OK\r\n"));
  EXPECT_TRUE(page.received.find("Content-Type: text/html\r\n") != std::string::npos);
  EXPECT_TRUE(page.received.find("Connection: close\r\n") != std::string::npos);
  EXPECT_TRUE(!page.reset);

  // A dynamic body larger than the send buffer.
  Client big;
  big.Connect(port, "GET /api/big HTTP/1.1\r\nConnection: close\r\n\r\n");
  RunUntil([&] { return big.closed; });
  EXPECT_TRUE(big.received.ends_with("\r\n\r\n" + BigBody()));

  // Keep-alive with a pipelined second request; the last one closes.
  Client pipelined;
  pipelined.Connect(port,
                    "GET /api/hello HTTP/1.1\r\n\r\n"
                    "POST /api/echo HTTP/1.1\r\nContent-Length: 4\r\n"
                    "Connection: close\r\n\r\npong");
  RunUntil([&] { return pipelined.closed; });
  EXPECT_TRUE(pipelined.Responses() == 2);
  EXPECT_TRUE(pipelined.received.find("Connection: keep-alive\r\n") != std::string::npos);
  EXPECT_TRUE(pipelined.received.find("\r\n\r\nhello") != std::string::npos);
  EXPECT_TRUE(pipelined.received.ends_with("\r\n\r\npong"));

  // Three at once: one response at a time, all of them complete.
  std::array<Client, 3> parallel;
  for (Client& client : parallel) {
    client.Connect(port, "GET /api/big HTTP/1.1\r\nConnection: close\r\n\r\n");
  }
  RunUntil([&] {
    return std::ranges::all_of(parallel, [](const Client& c) { return c.closed; });
  });
  for (const Client& client : parallel) {
    EXPECT_TRUE(client.received.ends_with("\r\n\r\n" + BigBody()) && !client.reset);
  }

  // Errors close the connection.
  Client large;
  large.Connect(port, "POST /api/echo HTTP/1.1\r\nContent-Length: 9999\r\n\r\n");
  RunUntil([&] { return large.closed; });
  EXPECT_TRUE(large.received.starts_with("HTTP/1.1 413 Payload Too Large\r\n"));
  Client missing;
  missing.Connect(port, "GET /nothing HTTP/1.1\r\nConnection: close\r\n\r\n");
  RunUntil([&] { return missing.closed; });
  EXPECT_TRUE(missing.received.starts_with("HTTP/1.1 404 Not Found\r\n"));

  // An idle keep-alive connection is closed after idle_timeout_s.
  Client idle;
  idle.Connect(port, "GET /api/hello HTTP/1.1\r\n\r\n");
  RunUntil([&] { return idle.Responses() == 1; });
  EXPECT_TRUE(!idle.closed);
  RunUntil([&] { return idle.closed; }, 5000);
  EXPECT_TRUE(idle.closed && !idle.reset);

  // More connections than slots: the extra one is reset.
  std::array<Client, WEBSERVER_LWIP_MAX_CONNECTIONS + 1> crowd;
  for (Client& client : crowd) {
    client.Connect(port, "");
  }
  RunUntil([&] { return crowd.back().closed; }, 500);
  EXPECT_TRUE(crowd.back().reset);
  for (Client& client : crowd) {
    client.Close();
  }
  RunUntil([] { return false; }, 200);

  // After Stop() nobody listens.
  server.Stop();
  Client refused;
  refused.Connect(port, "GET / HTTP/1.1\r\n\r\n");
  RunUntil([&] { return refused.closed; }, 500);
  EXPECT_TRUE(refused.reset);

  // A route missing from the path list keeps the server from starting.
  const std::array<Route, 1> stray{{{HttpMethod::kGet, "/api/stray", Access::kPublic,
                                     {&Hello, nullptr}}}};
  webserver::HttpServer stray_http{{.resources = {}, .routes = stray}};
  webserver::Server stray_server{stray_http, {.port = 8081}};
  EXPECT_TRUE(stray_server.Start().error() == webserver::ServerError::kUndeclaredPath);
}

}  // namespace

int main() {
  logging::Init({
      .core = "lwip",
      .sink = {[](void*, std::span<const std::uint8_t> line) noexcept {
                 return ::write(STDOUT_FILENO, line.data(), line.size()) >= 0;
               },
               nullptr},
  });
  lwip_init();
  TestServer();
  if (failures != 0) {
    std::printf("%d check(s) failed\n", failures);
    return EXIT_FAILURE;
  }
  std::printf("all lwip backend tests passed (LWIP_ALTCP=%d)\n", LWIP_ALTCP);
  return EXIT_SUCCESS;
}
