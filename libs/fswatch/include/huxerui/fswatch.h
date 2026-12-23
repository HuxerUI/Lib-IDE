#pragma once

/// @file
/// @brief Cross-platform recursive filesystem watcher with pre-filtering, targeted allowlists, and debouncing.
///
/// Standalone zero-business-dependency library (`HuxerUI::FileWatch`) wrapping native OS directory
/// monitors:
/// - **macOS**: `FSEvents` on a dedicated serial GCD queue.
/// - **Windows**: `ReadDirectoryChangesW` with overflow detection (`WatchEventKind::RescanRequired`).
/// - **Linux**: `inotify` with pre-filtered directory descent so ignored subtrees (such as
///   `node_modules/` or `build/`) do not exhaust watch descriptors while targeted `allowed_subpaths`
///   (such as `.git/HEAD` or `build/compile_commands.json`) remain observed.
/// - **Mobile / Web**: reports `FileWatcher::IsSupported() == false` and returns `IoErrorCode::Unsupported`.
///
/// @see huxerui/process.h
/// @see huxerui/ide/workspace.h

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <huxerui/stream.h>

namespace huxerui::fswatch {

/// @brief Filesystem mutation category reported inside a `WatchEvent`.
enum class WatchEventKind : std::uint8_t {
  /// A file or directory was created.
  Created = 0,
  /// A file or directory's contents or metadata changed.
  Modified,
  /// A file or directory was deleted.
  Removed,
  /// A file or directory was renamed or moved.
  Renamed,
  /// The OS event queue overflowed or dropped history; callers should rescan watched state.
  RescanRequired,
};

/// @brief Single coalesced filesystem change notification delivered in a `WatchCallback` batch.
struct WatchEvent {
  /// Mutation classification.
  WatchEventKind kind = WatchEventKind::Modified;
  /// Normalized absolute path (using `'/'` separators), or watched root path for `RescanRequired`.
  std::string path;
  /// Previous normalized path when reported by the OS for `Renamed` events.
  std::optional<std::string> old_path;

  bool operator==(const WatchEvent&) const = default;
};

/// @brief Configuration parameters passed to `FileWatcher::Start()`.
struct WatchOptions {
  /// Existing local root directory path to monitor.
  std::string root_directory;
  /// When `true`, monitors subdirectories recursively; when `false`, reports direct children only.
  bool recursive = true;
  /// Coalescing debounce window for bursty editor/build writes (default `100 ms`; recommended `80-150 ms`).
  std::chrono::milliseconds debounce_interval{100};
  /// Directory segment names ignored during watch registration and event filtering.
  std::vector<std::string> ignored_directories = {
      ".git",
      "build",
      "cmake-build-debug",
      "cmake-build-release",
      "node_modules",
      "target",
      ".gradle",
      ".huxerui",
  };
  /// Relative subpath prefixes explicitly observed even when nested beneath `ignored_directories`
  /// (for example `".git/HEAD"` or `"build/compile_commands.json"`).
  std::vector<std::string> allowed_subpaths = {
      ".git/HEAD",
      ".git/index",
      ".git/refs",
      "build/compile_commands.json",
      ".cmake/api/v1/reply",
  };
};

/// @brief Callback invoked on an internal background delivery thread with each debounced batch of events.
///
/// UI callers must marshal state updates onto the application UI thread (for example via `TaskScope`).
using WatchCallback = std::function<void(std::vector<WatchEvent>)>;

/// @brief Move-only handle owning an active native filesystem watcher.
///
/// Stops watching cleanly on destruction or explicit `Stop()`, joining internal delivery threads so
/// no callback executes after `Stop()` or `~FileWatcher()` returns.
///
/// @code{.cpp}
/// auto watcher = huxerui::fswatch::FileWatcher::Start(
///     {.root_directory = "/path/to/workspace"},
///     [](std::vector<huxerui::fswatch::WatchEvent> batch) {
///       // Marshal batch onto the UI TaskScope.
///     }
/// );
/// @endcode
class FileWatcher final {
public:
  FileWatcher(const FileWatcher&) = delete;
  FileWatcher& operator=(const FileWatcher&) = delete;
  /// @brief Transfers ownership of an active watcher handle.
  FileWatcher(FileWatcher&& other) noexcept;
  /// @brief Stops any previously held watcher and transfers ownership from `other`.
  FileWatcher& operator=(FileWatcher&& other) noexcept;
  /// @brief Stops watching and waits for in-flight callbacks to finish.
  ~FileWatcher();

  /// @brief Reports whether the current platform ships a native local directory watcher.
  /// @return `true` on macOS, Windows, and Linux; `false` on Android, iOS, and Web.
  static bool IsSupported() noexcept;

  /// @brief Starts monitoring `options.root_directory` and delivers coalesced event batches to `on_events`.
  /// @param options Root path, recursion mode, ignore lists, targeted allowlists, and debounce interval.
  /// @param on_events Required non-empty callback invoked on an internal delivery thread.
  /// @return Active `FileWatcher` handle, or `IoError` (`IoErrorCode::Unsupported` on mobile/Web,
  ///         `IoErrorCode::NotDirectory` if `root_directory` is missing or not a directory).
  static IoResult<FileWatcher> Start(WatchOptions options, WatchCallback on_events);

  /// @brief Evaluates whether a path relative to `root_directory` passes ignore and allowlist rules.
  /// @param relative_path Relative path using `'/'` or `'\\'` separators.
  /// @param options `WatchOptions` supplying `ignored_directories` and `allowed_subpaths`.
  /// @return `true` when events for `relative_path` should be emitted to `WatchCallback`.
  static bool ShouldWatchPath(std::string_view relative_path, const WatchOptions& options);

  /// @brief Evaluates whether a directory must be descended into during per-directory watch setup.
  ///
  /// Accounts for `allowed_subpaths` nested underneath `ignored_directories` (for example allowing
  /// descent into `.git` to reach `.git/HEAD` without descending into `.git/objects`).
  ///
  /// @param relative_dir Relative directory path using `'/'` or `'\\'` separators.
  /// @param options `WatchOptions` supplying `ignored_directories` and `allowed_subpaths`.
  /// @return `true` when the watcher should descend into `relative_dir`.
  static bool ShouldDescendDirectory(std::string_view relative_dir, const WatchOptions& options);

  /// @brief Stops monitoring and blocks until any in-flight `WatchCallback` invocation finishes. Idempotent.
  void Stop();

  /// @brief Reports whether this watcher is actively observing its target directory.
  /// @return `true` while active; `false` after `Stop()` or on a moved-from handle.
  bool IsRunning() const noexcept;

private:
  struct Impl;
  explicit FileWatcher(std::unique_ptr<Impl> impl);

  std::unique_ptr<Impl> impl_;
};

} // namespace huxerui::fswatch
