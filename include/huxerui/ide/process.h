#pragma once
#ifndef HUXERUI_IDE_PROCESS_H
#define HUXERUI_IDE_PROCESS_H

/// @file
/// @brief Cooperative streaming subprocess execution and build-log diagnostic parsing helpers.
///
/// Decoupled from `ProjectManager` so headless build adapters, LSP/DAP utilities, and tools can
/// spawn cancellable child process trees and parse compiler output without pulling in project
/// orchestration headers.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <huxerui/ide/receivers.h>
#include <huxerui/stream.h>
#include <huxerui/task.h>

namespace huxerui::ide {

// ---------------------------------------------------------------------------
// Cooperative Streaming Subprocess Execution (Public Facade over libs/process)
// ---------------------------------------------------------------------------

/// @brief Specification for launching an external build tool, CLI, or compiled executable.
struct IdeProcessSpec {
  /// Executable basename (searched on `PATH`) or explicit filesystem path.
  std::string executable;
  /// Command-line arguments passed after `argv[0]`.
  std::vector<std::string> arguments;
  /// Optional working directory path (inherits parent CWD when absent).
  std::optional<std::string> working_directory;
  /// Environment variables overlaid onto (or replacing) the inherited process environment.
  std::map<std::string, std::string> environment;
  /// When `true`, starts from an empty environment containing only `environment` entries.
  bool clear_environment = false;
  /// Optional timeout in milliseconds (`0` disables timeout).
  std::int64_t timeout_ms = 0;
};

/// @brief Thread-safe cooperative cancellation handle shared between `ProjectManager::StopActive()`
///        and in-flight `RunProcessStreamingAsync()` invocations.
class IdeProcessCancelToken final {
public:
  IdeProcessCancelToken();
  IdeProcessCancelToken(const IdeProcessCancelToken&) = delete;
  IdeProcessCancelToken& operator=(const IdeProcessCancelToken&) = delete;
  ~IdeProcessCancelToken();

  /// @brief Signals cancellation and immediately invokes all registered process-termination callbacks.
  void Cancel() noexcept;

  /// @brief Reports whether cancellation has been requested.
  /// @return `true` once `Cancel()` has been called.
  bool IsCancelled() const noexcept;

  /// @brief Registers a callback executed immediately on `Cancel()` (or synchronously if already cancelled).
  /// @param callback Termination hook (must not throw).
  /// @return Registration token passed to `RemoveCallback()` on normal completion.
  std::uint64_t AddCallback(std::function<void()> callback);

  /// @brief Unregisters a previously installed cancellation callback.
  /// @param token Token returned by `AddCallback()`.
  void RemoveCallback(std::uint64_t token) noexcept;

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

/// @brief Reports whether the current platform supports spawning local build/run subprocesses.
/// @return `true` on macOS, Windows, Linux, and Android; `false` on iOS and Web.
bool IsSubprocessSupported() noexcept;

/// @brief Spawns a subprocess, streams stdout/stderr live to `output`, and terminates the entire
///        process tree immediately if `cancel` is triggered or `spec.timeout_ms` expires.
/// @param spec Command, arguments, working directory, environment, and optional timeout.
/// @param output Optional receiver receiving UTF-8 output chunks on the owning task thread.
/// @param cancel Optional cooperative cancellation token wired to `ProjectManager::StopActive()`.
/// @return Lazy `Task` resolving to the process exit code (`0` on success), or an `IoError`
///         (`IoErrorCode::Unsupported` on iOS/Web, `IoErrorCode::Timeout` on timeout).
Task<IoResult<std::int32_t>> RunProcessStreamingAsync(
    IdeProcessSpec spec,
    std::shared_ptr<sdk::OutputSink> output = nullptr,
    std::shared_ptr<IdeProcessCancelToken> cancel = nullptr
);

/// @brief Runs a short-lived command (such as `cmake --version`) and captures stdout.
/// @param spec Command specification (`timeout_ms` defaults to 15 seconds when `0`).
/// @param max_output_bytes Per-stream RAM capture cap (default `4 MiB`).
/// @return Lazy `Task` resolving to captured stdout text when exit code is `0`, or an `IoError`.
Task<IoResult<std::string>> RunProcessCaptureAsync(
    IdeProcessSpec spec,
    std::size_t max_output_bytes = 4 * 1024 * 1024
);

// ---------------------------------------------------------------------------
// Build / Run Output Diagnostics & Log Parsing
// ---------------------------------------------------------------------------

/// @brief Classification of one formatted line in the Build & Run output log.
enum class BuildLogSeverity : std::uint8_t {
  /// Standard build or program output line.
  Info = 0,
  /// Command invocation banner (`$ <command> ...`).
  Command = 1,
  /// Compiler, linker, or build-system warning line.
  Warning = 2,
  /// Compiler, linker, or build-system error line.
  Error = 3,
};

/// @brief Clickable source location parsed from a compiler, linker, or build-system diagnostic line.
struct BuildDiagnosticLink {
  /// Canonical `file://` URI of the referenced source file.
  std::string uri;
  /// Zero-based logical line index ready for `IdeRuntime::OpenFileAtPositionAsync()`.
  std::uint32_t line = 0;
  /// Zero-based UTF-16 column index.
  std::uint32_t column = 0;
  /// Diagnostic severity extracted from the log line.
  BuildLogSeverity severity = BuildLogSeverity::Error;
  /// Short display label (e.g. `src/main.cpp:42:10`).
  std::string display_location;

  bool operator==(const BuildDiagnosticLink&) const = default;
};

/// @brief Single ANSI-cleaned line stored in the Build & Run console buffer.
struct BuildLogLine {
  /// Clean UTF-8 text with ANSI escape codes stripped.
  std::string text;
  /// `true` when emitted on standard error.
  bool is_stderr = false;
  /// Classified log severity used for visual styling and error filtering.
  BuildLogSeverity severity = BuildLogSeverity::Info;
  /// Optional clickable source location when a compiler/build diagnostic path was matched.
  std::optional<BuildDiagnosticLink> link;

  bool operator==(const BuildLogLine&) const = default;
};

/// @brief Custom build-log line matcher returning a clickable `BuildDiagnosticLink` when matched.
using BuildLogParser = std::function<std::optional<BuildDiagnosticLink>(
    std::string_view clean_line,
    bool is_stderr,
    std::string_view base_directory_path
)>;

/// @brief Strips ANSI SGR/CSI/OSC escape sequences from terminal/compiler output.
/// @param input Raw output chunk or line.
/// @return Clean plain UTF-8 string.
std::string StripAnsiSequences(std::string_view input);

/// @brief Parses one compiler/build output line, stripping ANSI codes and detecting clickable locations.
///
/// Recognizes Clang/GCC/Swift/Rust (`file:line:col: error|warning:`), MSVC (`file(line,col): error|warning`),
/// and CMake (`CMake Error at file:line`) formats. Relative paths are resolved against `base_directory_path`.
///
/// @param raw_line Raw output line (without trailing newline).
/// @param is_stderr Whether the line came from standard error.
/// @param base_directory_path Optional local base directory used to resolve relative diagnostic paths.
/// @return Structured `BuildLogLine` with optional `BuildDiagnosticLink`.
BuildLogLine ParseBuildLogLine(
    std::string_view raw_line,
    bool is_stderr,
    std::string_view base_directory_path = {}
);

} // namespace huxerui::ide

#endif // HUXERUI_IDE_PROCESS_H
