#ifndef WEBSERVER_INCLUDE_WEBSERVER_DETAIL_HTTP_CONNECTION_
#define WEBSERVER_INCLUDE_WEBSERVER_DETAIL_HTTP_CONNECTION_

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "webserver/http_server.h"
#include "webserver/http_types.h"

// HTTP/1.1 on a byte stream, for backends whose stack has no HTTP server
// (lwIP, POSIX sockets). Not part of the application's API.
namespace webserver::detail {

// Collects one request from the bytes of a connection, in whatever pieces
// they arrive: request line and headers up to kMaxRequestHeaderSize, a
// Content-Length body up to kMaxRequestBodySize. No chunked requests.
class HttpConnection {
 public:
  enum class State : std::uint8_t {
    kReading,   // Needs more bytes.
    kComplete,  // request() is valid.
    kError,     // error() is the status to answer; then close.
  };

  HttpConnection() = default;
  HttpConnection(const HttpConnection&) = delete;
  HttpConnection& operator=(const HttpConnection&) = delete;

  // Ready for the next request on the same or a new connection.
  void Reset() noexcept;

  // Takes bytes of the stream while kReading; returns how many it used.
  // Bytes after a complete request belong to the next one.
  std::size_t Feed(std::span<const std::uint8_t> data) noexcept;

  State state() const noexcept { return state_; }
  // The request; its views point into this connection (valid until Reset()).
  HttpRequest request() const noexcept;
  HttpStatus error() const noexcept { return error_; }
  // HTTP/1.1 without "Connection: close", or 1.0 with "keep-alive"; false
  // after an error.
  bool keep_alive() const noexcept { return keep_alive_; }

  // Lets `server` answer the complete request, or writes the error text.
  // `response` must be Reset().
  void Respond(const HttpServer& server, HttpResponse& response) const noexcept;

 private:
  void Fail(HttpStatus status) noexcept;
  void ParseHead() noexcept;

  std::array<char, kMaxRequestHeaderSize> head_{};
  alignas(8) std::array<std::uint8_t, kMaxRequestBodySize> body_{};
  std::size_t head_size_ = 0;
  std::size_t head_end_ = std::string_view::npos;  // Offset of "\r\n\r\n".
  std::size_t body_size_ = 0;
  std::size_t content_length_ = 0;
  std::string_view method_;
  std::string_view target_;
  State state_ = State::kReading;
  HttpStatus error_ = HttpStatus::kBadRequest;
  bool keep_alive_ = false;
};

// Largest response head FormatResponseHead() writes.
inline constexpr std::size_t kMaxResponseHeadSize = 512;

// The status line and headers of `response` ("Connection: keep-alive" or
// "close"), up to the blank line; empty if they do not fit `buffer`.
std::string_view FormatResponseHead(const HttpResponse& response,
                                    bool keep_alive,
                                    std::span<char> buffer) noexcept;

}  // namespace webserver::detail

#endif  // WEBSERVER_INCLUDE_WEBSERVER_DETAIL_HTTP_CONNECTION_
