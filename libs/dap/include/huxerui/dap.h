#pragma once

/// @file
/// @brief Stream-based Debug Adapter Protocol (DAP) wire framing and async transport session.
///
/// Standalone zero-business-dependency library (`HuxerUI::DAP`) operating over arbitrary HuxerUI
/// `AsyncInputStream` / `AsyncOutputStream` pairs (local subprocess stdio pipes, TCP sockets,
/// WebSocket streams, or `Lib-LocalNetwork` transports) across all six target platforms.
///
/// @see huxerui/process.h
/// @see huxerui/ide/types.h

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <huxerui/data.h>
#include <huxerui/stream.h>
#include <huxerui/task.h>

namespace huxerui::dap {

/// @brief Maximum permitted `Content-Length` payload size (`32 MiB`) guarding against malformed streams.
inline constexpr std::size_t kMaxMessageBytes = 32 * 1024 * 1024;

/// @brief Incremental `Content-Length` wire framer for Debug Adapter Protocol (and LSP-compatible) streams.
///
/// Tolerates arbitrary transport chunk boundaries, `CRLF` or `LF` header line endings, and
/// case-insensitive `Content-Length` headers while enforcing `kMaxMessageBytes`.
///
/// @code{.cpp}
/// huxerui::dap::DapFramer framer;
/// huxerui::Bytes encoded = huxerui::dap::DapFramer::EncodeFrame(R"({"seq":1,"type":"request"})");
/// framer.Feed(encoded);
/// auto msg = framer.TryExtractMessage();
/// @endcode
class DapFramer final {
public:
  /// @brief Constructs an empty framer with zero buffered bytes.
  DapFramer() = default;
  DapFramer(const DapFramer&) = default;
  DapFramer& operator=(const DapFramer&) = default;
  DapFramer(DapFramer&&) noexcept = default;
  DapFramer& operator=(DapFramer&&) noexcept = default;
  ~DapFramer() = default;

  /// @brief Encodes a UTF-8 JSON payload into a DAP wire frame (`Content-Length: N\r\n\r\n<payload>`).
  /// @param json_payload Complete UTF-8 JSON message body.
  /// @return Owned `Bytes` buffer ready to write onto an `OutputStream` or `AsyncOutputStream`.
  static Bytes EncodeFrame(std::string_view json_payload);

  /// @brief Appends raw incoming transport bytes into the internal parse buffer.
  /// @param chunk Received transport byte slice.
  void Feed(std::span<const std::byte> chunk);

  /// @brief Attempts to decode and remove the next complete JSON payload from buffered input.
  ///
  /// Call in a loop after each `Feed()` until `std::nullopt` is returned.
  ///
  /// @return Decoded UTF-8 JSON message, `std::nullopt` when more bytes are needed, or `IoError`
  ///         when headers are malformed or declare a payload exceeding `kMaxMessageBytes`.
  IoResult<std::optional<std::string>> TryExtractMessage();

  /// @brief Returns the number of unconsumed bytes currently held in the internal buffer.
  /// @return Buffered byte count.
  std::size_t BufferedBytes() const noexcept { return buffer_.size(); }

  /// @brief Discards all buffered input bytes and resets header parsing state.
  void Reset() noexcept;

private:
  std::string buffer_;
  std::optional<std::size_t> expected_length_;
};

/// @brief Callback invoked with each decoded UTF-8 DAP JSON message received by `DapTransport::RunReadLoopAsync()`.
using MessageHandler = std::function<void(std::string json_message)>;

/// @brief Asynchronous bidirectional DAP message transport running over any HuxerUI async stream pair.
///
/// Works uniformly over local `HuxerUI::Process` stdio pipes on desktop platforms as well as
/// remote WebSocket / TCP / `Lib-LocalNetwork` transports on mobile and WebAssembly hosts.
class DapTransport final {
public:
  /// @brief Constructs a transport over an open asynchronous input/output stream pair.
  /// @param input Incoming byte stream from the debug adapter.
  /// @param output Outgoing byte stream to the debug adapter.
  DapTransport(AsyncInputStream input, AsyncOutputStream output);
  DapTransport(const DapTransport&) = delete;
  DapTransport& operator=(const DapTransport&) = delete;
  /// @brief Transfers ownership of an active transport.
  DapTransport(DapTransport&& other) noexcept;
  /// @brief Releases any held transport and transfers ownership from `other`.
  DapTransport& operator=(DapTransport&& other) noexcept;
  /// @brief Destroys the transport handle.
  ~DapTransport();

  /// @brief Frames and writes a single DAP JSON message asynchronously.
  /// @param json_payload Complete UTF-8 JSON message payload.
  /// @return Lazy `Task` resolving to success or an `IoError`.
  Task<IoResult<void>> SendMessageAsync(std::string json_payload);

  /// @brief Reads and decodes the next complete DAP JSON message asynchronously.
  /// @return Lazy `Task` resolving to the next UTF-8 JSON message, `std::nullopt` on clean EOF,
  ///         or an `IoError` on framing or transport failure.
  Task<IoResult<std::optional<std::string>>> ReceiveMessageAsync();

  /// @brief Continuously receives framed DAP messages and invokes `on_message` until EOF, error, or cancellation.
  /// @param on_message Callback invoked once per decoded JSON payload.
  /// @return Lazy `Task` resolving to success on clean EOF or an `IoError`.
  Task<IoResult<void>> RunReadLoopAsync(MessageHandler on_message);

  /// @brief Flushes and closes the outgoing byte stream cleanly.
  /// @return Lazy `Task` resolving to success or an `IoError`.
  Task<IoResult<void>> CloseAsync();

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

} // namespace huxerui::dap
