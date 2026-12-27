#pragma once

/// @file
/// @brief Cross-platform subprocess management with process-tree cleanup and HuxerUI streams.
///
/// Standalone zero-business-dependency library (`HuxerUI::Process`) providing safe child process
/// spawning across POSIX (`posix_spawn` / process groups / `CLOEXEC` pipes) and Windows
/// (`CreateProcessW` with explicit handle inheritance allowlists and Job Objects for process-tree
/// cleanup), plus bounded-memory output capture with timeout and cooperative `Task` cancellation.
///
/// Platforms without local subprocess execution (iOS and WebAssembly) report
/// `Process::IsSupported() == false` and return `IoErrorCode::Unsupported` from spawn calls.
///
/// @see huxerui/fswatch.h
/// @see huxerui/dap.h

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <huxerui/stream.h>
#include <huxerui/task.h>

namespace huxerui::process {

/// @brief Configures how a child process standard I/O descriptor (`stdin`, `stdout`, `stderr`) is attached.
enum class StdioMode : std::uint8_t {
  /// Inherits the parent process's corresponding standard descriptor.
  Inherit = 0,
  /// Creates an OS pipe exposed once via `Process::Take*()` / `Take*Async()`.
  Pipe,
  /// Redirects the descriptor to the platform null sink (`/dev/null` on POSIX, `NUL` on Windows).
  Null,
};

/// @brief Launch configuration passed to `Process::Spawn()`, `SpawnAsync()`, or `RunToCompletionAsync()`.
struct ProcessOptions {
  /// Executable basename (searched along `PATH`) or explicit filesystem path.
  std::string executable;
  /// Command-line arguments passed after `argv[0]`.
  std::vector<std::string> arguments;
  /// Optional working directory for the spawned child process (inherits parent CWD when absent).
  std::optional<std::string> working_directory;
  /// Environment variables overlaid onto the inherited environment (or replacing it when `clear_environment` is `true`).
  std::map<std::string, std::string> environment;
  /// When `true`, starts from an empty environment containing only `environment` entries.
  bool clear_environment = false;
  /// Standard input attachment mode.
  StdioMode stdin_mode = StdioMode::Pipe;
  /// Standard output attachment mode.
  StdioMode stdout_mode = StdioMode::Pipe;
  /// Standard error attachment mode.
  StdioMode stderr_mode = StdioMode::Pipe;
  /// Places the child in its own POSIX process group or Windows Job Object for reliable process-tree cleanup.
  bool create_process_group = true;
  /// When `true`, destroying a still-running `Process` handle forcefully terminates its process tree.
  bool kill_on_destroy = false;
};

/// @brief Terminal exit status observed once a child process finishes.
struct ProcessExit {
  /// Process exit code (or `128 + signal` when terminated by a POSIX signal).
  std::int32_t exit_code = 0;
  /// Terminating POSIX signal number when killed by a signal (`std::nullopt` on normal exit or Windows).
  std::optional<std::int32_t> signal;
  /// `true` when termination was caused by a signal, explicit kill request, or Windows Job Object termination.
  bool terminated = false;

  bool operator==(const ProcessExit&) const = default;
};

/// @brief Aggregated exit status and bounded captured streams returned by `Process::RunToCompletionAsync()`.
struct ProcessOutput {
  /// Final process exit status.
  ProcessExit exit;
  /// Captured standard output bytes (bounded by `max_output_bytes`).
  std::string stdout_text;
  /// Captured standard error bytes (bounded by `max_output_bytes`).
  std::string stderr_text;
  /// `true` when `stdout` exceeded `max_output_bytes` and excess bytes were drained and discarded.
  bool stdout_truncated = false;
  /// `true` when `stderr` exceeded `max_output_bytes` and excess bytes were drained and discarded.
  bool stderr_truncated = false;
};

/// @brief Move-only handle owning a spawned child process, its stdio pipes, and process-tree lifetime.
///
/// Platforms without local subprocess execution (iOS and Web) report `IsSupported() == false` and
/// return `IoErrorCode::Unsupported` from `Spawn()`, `SpawnAsync()`, and `RunToCompletionAsync()`.
/// Each piped stdio endpoint may be extracted at most once (synchronously or asynchronously).
///
/// @code{.cpp}
/// auto result = co_await huxerui::process::Process::RunToCompletionAsync({
///     .executable = "git",
///     .arguments = {"--version"},
/// });
/// if (result.Succeeded()) {
///   const std::string& version = result->stdout_text;
/// }
/// @endcode
class Process final {
public:
  Process(const Process&) = delete;
  Process& operator=(const Process&) = delete;
  /// @brief Transfers ownership of a running or exited child process handle.
  Process(Process&& other) noexcept;
  /// @brief Releases any held handle (honoring `kill_on_destroy`) and moves from `other`.
  Process& operator=(Process&& other) noexcept;
  /// @brief Releases OS handles and kills the process tree if `ProcessOptions::kill_on_destroy` was enabled.
  ~Process();

  /// @brief Reports whether the current platform supports spawning local subprocesses.
  /// @return `true` on macOS, Windows, Linux, and Android; `false` on iOS and Web.
  static bool IsSupported() noexcept;

  /// @brief Spawns a child process synchronously on the calling thread.
  /// @param options Executable path, arguments, working directory, environment, and stdio modes.
  /// @return Running `Process` handle, or `IoError` (`IoErrorCode::Unsupported` on iOS/Web,
  ///         `IoErrorCode::NotFound` if executable cannot be located).
  static IoResult<Process> Spawn(const ProcessOptions& options);

  /// @brief Spawns a child process asynchronously on a worker thread.
  /// @param options Process launch configuration moved into the background task.
  /// @return Lazy `Task` resolving to a running `Process` handle or an `IoError`.
  static Task<IoResult<Process>> SpawnAsync(ProcessOptions options);

  /// @brief Spawns a process, concurrently drains `stdout`/`stderr` with bounded memory, and waits for completion.
  ///
  /// Prevents pipe-buffer deadlocks by draining both streams concurrently, bounds RAM usage to
  /// `max_output_bytes` per stream while continuing to drain overflow bytes, and kills the entire
  /// process tree if `timeout` expires or the HuxerUI `Task` is cancelled.
  ///
  /// @param options Launch options (`stdout_mode` and `stderr_mode` are forced to `StdioMode::Pipe`).
  /// @param timeout Maximum wall-clock duration before killing the process tree (`<= 0` disables timeout).
  /// @param max_output_bytes Per-stream capture cap in bytes (default `16 MiB`).
  /// @return Lazy `Task` resolving to `ProcessOutput`, or `IoErrorCode::Timeout` / `IoError`.
  static Task<IoResult<ProcessOutput>> RunToCompletionAsync(
      ProcessOptions options,
      std::chrono::milliseconds timeout = std::chrono::milliseconds{0},
      std::size_t max_output_bytes = 16 * 1024 * 1024
  );

  /// @brief Returns the OS process identifier of the child process.
  /// @return Non-zero OS PID, or `0` on a moved-from handle.
  std::uint64_t Pid() const noexcept;

  /// @brief Reports whether the child process has not yet been observed to exit.
  /// @return `true` while still running; `false` after exit observation or on a moved-from handle.
  bool IsRunning() const noexcept;

  /// @brief Transfers single-owner access to the synchronous `stdin` pipe writer.
  /// @return Open `OutputStream`, or `IoErrorCode::NotFound` when not piped or already taken.
  IoResult<OutputStream> TakeStdin();

  /// @brief Transfers single-owner access to the synchronous `stdout` pipe reader.
  /// @return Open `InputStream`, or `IoErrorCode::NotFound` when not piped or already taken.
  IoResult<InputStream> TakeStdout();

  /// @brief Transfers single-owner access to the synchronous `stderr` pipe reader.
  /// @return Open `InputStream`, or `IoErrorCode::NotFound` when not piped or already taken.
  IoResult<InputStream> TakeStderr();

  /// @brief Transfers single-owner access to the asynchronous `stdin` pipe writer.
  /// @return Open `AsyncOutputStream`, or `IoErrorCode::NotFound` when not piped or already taken.
  IoResult<AsyncOutputStream> TakeStdinAsync();

  /// @brief Transfers single-owner access to the asynchronous `stdout` pipe reader.
  /// @return Open `AsyncInputStream`, or `IoErrorCode::NotFound` when not piped or already taken.
  IoResult<AsyncInputStream> TakeStdoutAsync();

  /// @brief Transfers single-owner access to the asynchronous `stderr` pipe reader.
  /// @return Open `AsyncInputStream`, or `IoErrorCode::NotFound` when not piped or already taken.
  IoResult<AsyncInputStream> TakeStderrAsync();

  /// @brief Waits synchronously for the child process to exit.
  /// @param timeout Maximum wait duration; negative waits indefinitely, zero polls without blocking.
  /// @return `ProcessExit` on exit, `IoErrorCode::Timeout` if still running when `timeout` elapses, or `IoError`.
  IoResult<ProcessExit> Wait(std::chrono::milliseconds timeout = std::chrono::milliseconds{-1});

  /// @brief Waits asynchronously on a worker thread for the child process to exit.
  /// @param timeout Maximum wait duration; negative waits indefinitely.
  /// @return Lazy `Task` resolving to `ProcessExit` or an `IoError` (`IoErrorCode::Timeout` on expiry).
  Task<IoResult<ProcessExit>> WaitAsync(std::chrono::milliseconds timeout = std::chrono::milliseconds{-1});

  /// @brief Requests graceful termination (`SIGTERM` on POSIX, Job Object / `TerminateProcess` on Windows).
  /// @param kill_tree When `true` and `create_process_group` was enabled, terminates all child descendants too.
  /// @return Success or an `IoError`.
  IoResult<void> Terminate(bool kill_tree = true);

  /// @brief Forcefully kills the child immediately (`SIGKILL` on POSIX, Job Object / `TerminateProcess` on Windows).
  /// @param kill_tree When `true` and `create_process_group` was enabled, kills all child descendants too.
  /// @return Success or an `IoError`.
  IoResult<void> ForceKill(bool kill_tree = true);

private:
  struct Impl;
  explicit Process(std::shared_ptr<Impl> impl);
  void CancelOutputPipes() noexcept;

  std::shared_ptr<Impl> impl_;
};

} // namespace huxerui::process
