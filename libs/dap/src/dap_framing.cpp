#include <huxerui/dap.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstring>
#include <utility>

namespace huxerui::dap {
namespace {

std::string ToLowerAscii(std::string_view input) {
  std::string lowered;
  lowered.reserve(input.size());
  for (const char ch : input) {
    lowered.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return lowered;
}

std::string_view TrimAscii(std::string_view value) {
  while (!value.empty() && (value.front() == ' ' || value.front() == '\t' || value.front() == '\r')) {
    value.remove_prefix(1);
  }
  while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r')) {
    value.remove_suffix(1);
  }
  return value;
}

} // namespace

Bytes DapFramer::EncodeFrame(std::string_view json_payload) {
  const std::string header = "Content-Length: " + std::to_string(json_payload.size()) + "\r\n\r\n";
  Bytes out(header.size() + json_payload.size());
  std::memcpy(out.data(), header.data(), header.size());
  if (!json_payload.empty()) {
    std::memcpy(out.data() + header.size(), json_payload.data(), json_payload.size());
  }
  return out;
}

void DapFramer::Feed(std::span<const std::byte> chunk) {
  if (chunk.empty()) {
    return;
  }
  buffer_.append(reinterpret_cast<const char*>(chunk.data()), chunk.size());
}

IoResult<std::optional<std::string>> DapFramer::TryExtractMessage() {
  if (!expected_length_) {
    std::size_t sep_pos = buffer_.find("\r\n\r\n");
    std::size_t sep_len = 4;
    if (sep_pos == std::string::npos) {
      sep_pos = buffer_.find("\n\n");
      sep_len = 2;
    }
    if (sep_pos == std::string::npos) {
      if (buffer_.size() > 16 * 1024) {
        return IoResult<std::optional<std::string>>::Failure(
            {IoErrorCode::TooLarge, "DAP header section exceeded 16 KiB without terminator"}
        );
      }
      return IoResult<std::optional<std::string>>::Success(std::nullopt);
    }

    const std::string_view headers(buffer_.data(), sep_pos);
    std::optional<std::size_t> content_length;
    std::size_t line_start = 0;
    while (line_start <= headers.size()) {
      const std::size_t line_end = headers.find('\n', line_start);
      const std::string_view line = line_end == std::string_view::npos
                                        ? headers.substr(line_start)
                                        : headers.substr(line_start, line_end - line_start);
      const std::size_t colon = line.find(':');
      if (colon != std::string_view::npos) {
        const std::string name = ToLowerAscii(TrimAscii(line.substr(0, colon)));
        if (name == "content-length") {
          const std::string_view raw_value = TrimAscii(line.substr(colon + 1));
          std::size_t parsed = 0;
          const auto [ptr, ec] = std::from_chars(raw_value.data(), raw_value.data() + raw_value.size(), parsed);
          if (ec != std::errc{} || ptr != raw_value.data() + raw_value.size()) {
            return IoResult<std::optional<std::string>>::Failure(
                {IoErrorCode::InvalidEncoding, "Invalid DAP Content-Length header value"}
            );
          }
          if (parsed > kMaxMessageBytes) {
            return IoResult<std::optional<std::string>>::Failure(
                {IoErrorCode::TooLarge, "DAP message exceeds maximum payload limit"}
            );
          }
          content_length = parsed;
        }
      }
      if (line_end == std::string_view::npos) {
        break;
      }
      line_start = line_end + 1;
    }

    if (!content_length) {
      return IoResult<std::optional<std::string>>::Failure(
          {IoErrorCode::InvalidEncoding, "Missing DAP Content-Length header"}
      );
    }

    buffer_.erase(0, sep_pos + sep_len);
    expected_length_ = *content_length;
  }

  if (buffer_.size() < *expected_length_) {
    return IoResult<std::optional<std::string>>::Success(std::nullopt);
  }

  const std::size_t len = *expected_length_;
  std::string message(buffer_.data(), len);
  buffer_.erase(0, len);
  expected_length_.reset();
  return IoResult<std::optional<std::string>>::Success(std::move(message));
}

void DapFramer::Reset() noexcept {
  buffer_.clear();
  expected_length_.reset();
}

struct DapTransport::Impl final {
  AsyncInputStream input;
  AsyncOutputStream output;
  DapFramer framer;

  Impl(AsyncInputStream in, AsyncOutputStream out) : input(std::move(in)), output(std::move(out)) {}
};

DapTransport::DapTransport(AsyncInputStream input, AsyncOutputStream output)
    : impl_(std::make_shared<Impl>(std::move(input), std::move(output))) {}

DapTransport::DapTransport(DapTransport&& other) noexcept = default;
DapTransport& DapTransport::operator=(DapTransport&& other) noexcept = default;
DapTransport::~DapTransport() = default;

Task<IoResult<void>> DapTransport::SendMessageAsync(std::string json_payload) {
  auto impl = impl_;
  if (!impl) {
    co_return IoResult<void>::Failure({IoErrorCode::Io, "DAP transport is closed"});
  }
  Bytes frame = DapFramer::EncodeFrame(json_payload);
  co_return co_await impl->output.WriteAsync(std::move(frame));
}

Task<IoResult<std::optional<std::string>>> DapTransport::ReceiveMessageAsync() {
  auto impl = impl_;
  if (!impl) {
    co_return IoResult<std::optional<std::string>>::Failure({IoErrorCode::Io, "DAP transport is closed"});
  }
  for (;;) {
    auto extracted = impl->framer.TryExtractMessage();
    if (!extracted.Succeeded()) {
      co_return extracted;
    }
    if (extracted->has_value()) {
      co_return extracted;
    }
    auto chunk = co_await impl->input.ReadAsync(64 * 1024);
    if (!chunk.Succeeded()) {
      co_return IoResult<std::optional<std::string>>::Failure(chunk.Error());
    }
    if (chunk->empty()) {
      if (impl->framer.BufferedBytes() > 0) {
        co_return IoResult<std::optional<std::string>>::Failure(
            {IoErrorCode::InvalidEncoding, "Unexpected EOF in the middle of a DAP message"}
        );
      }
      co_return IoResult<std::optional<std::string>>::Success(std::nullopt);
    }
    impl->framer.Feed(chunk.Value());
  }
}

Task<IoResult<void>> DapTransport::RunReadLoopAsync(MessageHandler on_message) {
  for (;;) {
    auto received = co_await ReceiveMessageAsync();
    if (!received.Succeeded()) {
      co_return IoResult<void>::Failure(received.Error());
    }
    if (!received->has_value()) {
      co_return IoResult<void>::Success();
    }
    if (on_message) {
      on_message(std::move(*received.Value()));
    }
  }
}

Task<IoResult<void>> DapTransport::CloseAsync() {
  auto impl = impl_;
  if (!impl) {
    co_return IoResult<void>::Success();
  }
  co_return co_await impl->output.CloseAsync();
}

} // namespace huxerui::dap
