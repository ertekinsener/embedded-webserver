#include "webserver/detail/http_connection.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <system_error>

#include "webserver/http_headers.h"

namespace webserver::detail {
namespace {

constexpr std::string_view kHeadEnd = "\r\n\r\n";

// Appends to a fixed buffer; remembers when something did not fit.
class Writer {
 public:
  explicit Writer(std::span<char> buffer) noexcept : buffer_(buffer) {}

  void Append(std::string_view text) noexcept {
    if (text.size() > buffer_.size() - size_) {
      overflow_ = true;
      return;
    }
    std::memcpy(buffer_.data() + size_, text.data(), text.size());
    size_ += text.size();
  }
  void Append(std::size_t value) noexcept {
    std::array<char, 20> digits;
    const auto [end, error] = std::to_chars(digits.begin(), digits.end(), value);
    static_cast<void>(error);  // 20 digits hold any size_t.
    Append(std::string_view(digits.data(), end));
  }
  std::string_view View() const noexcept {
    return overflow_ ? std::string_view{} : std::string_view(buffer_.data(), size_);
  }

 private:
  std::span<char> buffer_;
  std::size_t size_ = 0;
  bool overflow_ = false;
};

}  // namespace

void HttpConnection::Reset() noexcept {
  head_size_ = 0;
  head_end_ = std::string_view::npos;
  body_size_ = 0;
  content_length_ = 0;
  method_ = {};
  target_ = {};
  state_ = State::kReading;
  error_ = HttpStatus::kBadRequest;
  keep_alive_ = false;
}

void HttpConnection::Fail(HttpStatus status) noexcept {
  state_ = State::kError;
  error_ = status;
  // The rest of the stream cannot be framed any more.
  keep_alive_ = false;
}

std::size_t HttpConnection::Feed(std::span<const std::uint8_t> data) noexcept {
  std::size_t used = 0;
  while (state_ == State::kReading) {
    if (head_end_ == std::string_view::npos) {
      if (used == data.size()) {
        break;
      }
      const std::size_t count =
          std::min(data.size() - used, head_.size() - head_size_);
      std::memcpy(head_.data() + head_size_, data.data() + used, count);
      // The terminator may straddle the previous piece.
      const std::size_t from = head_size_ >= 3 ? head_size_ - 3 : 0;
      const std::size_t end =
          std::string_view(head_.data(), head_size_ + count).find(kHeadEnd, from);
      if (end == std::string_view::npos) {
        head_size_ += count;
        used += count;
        if (head_size_ == head_.size()) {
          Fail(HttpStatus::kBadRequest);  // Header block too large.
        }
        continue;
      }
      // Only the bytes up to the terminator are head; the rest is body.
      const std::size_t head_bytes = end + kHeadEnd.size() - head_size_;
      used += head_bytes;
      head_size_ = end + kHeadEnd.size();
      head_end_ = end;
      ParseHead();
    } else {
      const std::size_t count =
          std::min(data.size() - used, content_length_ - body_size_);
      std::memcpy(body_.data() + body_size_, data.data() + used, count);
      body_size_ += count;
      used += count;
    }
    if (state_ == State::kReading && head_end_ != std::string_view::npos &&
        body_size_ == content_length_) {
      state_ = State::kComplete;
    }
    if (used == data.size() && state_ == State::kReading &&
        head_end_ != std::string_view::npos) {
      break;
    }
  }
  return used;
}

void HttpConnection::ParseHead() noexcept {
  const std::string_view head(head_.data(), head_end_);
  // Request line: METHOD SP target SP version.
  const std::string_view line = head.substr(0, head.find("\r\n"));
  const std::size_t method_end = line.find(' ');
  const std::size_t target_end =
      method_end == std::string_view::npos ? std::string_view::npos
                                           : line.find(' ', method_end + 1);
  if (target_end == std::string_view::npos) {
    Fail(HttpStatus::kBadRequest);
    return;
  }
  method_ = line.substr(0, method_end);
  target_ = line.substr(method_end + 1, target_end - method_end - 1);
  const std::string_view version = line.substr(target_end + 1);
  if (!version.starts_with("HTTP/1.")) {
    Fail(HttpStatus::kBadRequest);
    return;
  }

  const std::string_view connection = http::FindHeader(head, "Connection");
  keep_alive_ = version == "HTTP/1.1"
                    ? !http::EqualsIgnoreCase(connection, "close")
                    : http::EqualsIgnoreCase(connection, "keep-alive");

  if (!http::FindHeader(head, "Transfer-Encoding").empty()) {
    Fail(HttpStatus::kNotImplemented);  // Chunked request bodies.
    return;
  }
  const std::string_view length = http::FindHeader(head, "Content-Length");
  if (!length.empty()) {
    const auto [end, error] = std::from_chars(
        length.data(), length.data() + length.size(), content_length_);
    if (error != std::errc{} || end != length.data() + length.size()) {
      Fail(HttpStatus::kBadRequest);
      return;
    }
  }
  if (content_length_ > body_.size()) {
    Fail(HttpStatus::kPayloadTooLarge);
  }
}

HttpRequest HttpConnection::request() const noexcept {
  const std::string_view head(head_.data(),
                              head_end_ == std::string_view::npos ? 0 : head_end_);
  return {
      .method = http::ParseMethod(method_),
      .path = http::PathOf(target_),
      .content_type = http::MediaType(http::FindHeader(head, "Content-Type")),
      .authorization = http::FindHeader(head, "Authorization"),
      .body = std::span(body_).first(body_size_),
  };
}

void HttpConnection::Respond(const HttpServer& server,
                             HttpResponse& response) const noexcept {
  switch (state_) {
    case State::kComplete:
      server.HandleRequest(request(), response);
      return;
    case State::kError:
      response.SetText(error_, StatusLine(error_));
      return;
    case State::kReading:
      response.SetText(HttpStatus::kBadRequest, "Incomplete request");
      return;
  }
}

std::string_view FormatResponseHead(const HttpResponse& response,
                                    bool keep_alive,
                                    std::span<char> buffer) noexcept {
  std::array<char, 256> extra;
  Writer out(buffer);
  out.Append("HTTP/1.1 ");
  out.Append(StatusLine(response.status));
  out.Append("\r\nContent-Type: ");
  out.Append(response.content_type);
  out.Append("\r\nContent-Length: ");
  out.Append(response.body().size());
  out.Append("\r\n");
  out.Append(http::FormatExtraHeaders(response, extra));
  out.Append(keep_alive ? "Connection: keep-alive\r\n\r\n"
                        : "Connection: close\r\n\r\n");
  return out.View();
}

}  // namespace webserver::detail
