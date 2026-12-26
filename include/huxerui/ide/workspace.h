#pragma once

/// @file
/// @brief Progressive L0/L1/L2 workspace service, Quick Open fuzzy path index, and workspace text search.
///
/// Implements the three-tier progressive workspace model:
/// - **L0 (`WorkspaceMode::L0_SingleFile`)**: Single file or scratch draft; zero `FileWatcher`
///   and zero `ProjectSystem` overhead for 0 ms cold start.
/// - **L1 (`WorkspaceMode::L1_Directory`)**: Plain folder mode with file tree, Quick Open index,
///   text search, debounced native `FileWatcher`, and optional Git/Terminal.
/// - **L2 (`WorkspaceMode::L2_Projects`)**: Structured multi-project workspace hosting `0..N`
///   coexisting `ProjectSnapshot`s (for example CMake + Android Gradle).
///
/// @see huxerui/ide/vfs.h
/// @see huxerui/ide/types.h
/// @see huxerui/ide/app.h

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <huxerui/ide/subscription.h>
#include <huxerui/ide/types.h>
#include <huxerui/ide/vfs.h>
#include <huxerui/state.h>
#include <huxerui/task.h>

namespace huxerui::ide {

// ---------------------------------------------------------------------------
// Progressive Workspace (L0 Single File -> L1 Directory -> L2 0..N Projects)
// ---------------------------------------------------------------------------

/// @brief Progressive workspace complexity tier controlling active background services.
enum class WorkspaceMode : std::uint8_t {
  /// L0: Single file or scratch draft (zero `FileWatcher`, zero `ProjectSystem`, 0 ms cold start).
  L0_SingleFile = 0,
  /// L1: Plain directory workspace (file tree, search, `FileWatcher`, optional Git/Terminal).
  L1_Directory = 1,
  /// L2: Structured project workspace with one or more synchronized `ProjectSnapshot`s.
  L2_Projects = 2,
};

/// @brief Root directory attached to an L1 or L2 workspace.
struct WorkspaceFolder {
  /// Canonical `VirtualFile` URI of the folder root.
  std::string uri;
  /// Display name of the folder shown in window titles, Explorer, and the status bar.
  std::string name;
  /// Optional `FileReference` persistence key used to restore scoped platform grants across restarts.
  std::optional<std::string> remember_key;

  bool operator==(const WorkspaceFolder&) const = default;
};

/// @brief Immutable observable snapshot of the current workspace state.
struct WorkspaceSnapshot {
  /// Active progressive workspace tier (`L0_SingleFile`, `L1_Directory`, or `L2_Projects`).
  WorkspaceMode mode = WorkspaceMode::L0_SingleFile;
  /// Mounted workspace root folders (empty in `L0_SingleFile`).
  std::vector<WorkspaceFolder> folders;
  /// Canonical URI of the primary active folder (empty in `L0_SingleFile`).
  std::string active_folder_uri;
  /// Synchronized project models (non-empty only in `L2_Projects`).
  std::vector<ProjectSnapshot> projects;
  /// `true` while a directory scan or project synchronization is actively running.
  bool syncing = false;

  bool operator==(const WorkspaceSnapshot&) const = default;
};

/// @brief Coalesced filesystem change notification emitted by the active L1/L2 workspace watcher.
struct WorkspaceFileChange {
  /// Change classification (`"created"`, `"modified"`, `"removed"`, `"renamed"`, or `"rescan"`).
  std::string kind;
  /// Canonical `VirtualFile` URI of the affected entry (or workspace root for `"rescan"`).
  std::string uri;

  bool operator==(const WorkspaceFileChange&) const = default;
};

/// @brief Manages the progressive L0 -> L1 -> L2 workspace lifecycle and native `FileWatcher` orchestration.
///
/// Snapshot queries (`Snapshot()`, `Mode()`, `FindFolderRoot()`, `IsWatching()`) are thread-safe.
/// Observable `State<WorkspaceSnapshot>` updates and `SubscribeFileChanges()` callbacks are marshaled
/// onto the UI thread when a `TaskScope` has been bound via `BindTaskScope()`.
class WorkspaceService final {
public:
  /// @brief Move-only RAII subscription handle that unsubscribes a workspace watcher listener on destruction.
  using WatchSubscription = IdeSubscription;

  /// @brief Constructs a workspace service initially in `WorkspaceMode::L0_SingleFile`.
  /// @param vfs Shared VFS registry used to resolve local directories and URIs.
  explicit WorkspaceService(std::shared_ptr<VfsRegistry> vfs);
  WorkspaceService(const WorkspaceService&) = delete;
  WorkspaceService& operator=(const WorkspaceService&) = delete;
  ~WorkspaceService();

  /// @brief Opens a directory handle as an L1 workspace.
  ///
  /// Starts a debounced native `FileWatcher` when the directory is local and supported by the host,
  /// while keeping zero project-system overhead until `SetProjects()` promotes the workspace to L2.
  ///
  /// @param folder Resolved `VirtualFile` handle referencing a directory.
  /// @param remember_key Optional persistent `FileReference` key stored on `WorkspaceFolder`.
  /// @return Lazy `Task` resolving to the updated `WorkspaceSnapshot`, or `IoErrorCode::NotDirectory` / `IoError`.
  Task<IoResult<WorkspaceSnapshot>> OpenFolderAsync(
      std::shared_ptr<VirtualFile> folder,
      std::optional<std::string> remember_key = std::nullopt
  );

  /// @brief Convenience helper opening a native local directory path as an L1 workspace.
  /// @param directory_path Local filesystem directory path.
  /// @return Lazy `Task` resolving to the updated `WorkspaceSnapshot`, or an `IoError`.
  Task<IoResult<WorkspaceSnapshot>> OpenLocalDirectoryAsync(std::string directory_path);

  /// @brief Resets the workspace back to `WorkspaceMode::L0_SingleFile`.
  ///
  /// Clears mounted folders, stops any running `FileWatcher`, and drops all project snapshots.
  void ResetToSingleFileMode();

  /// @brief Replaces the synchronized project model set.
  ///
  /// Promotes an L1 workspace to `WorkspaceMode::L2_Projects` when `projects` is non-empty,
  /// or demotes back to `WorkspaceMode::L1_Directory` when cleared (while mounted folders exist).
  ///
  /// @param projects Synchronized project snapshots from active `ProjectSystem`s.
  void SetProjects(std::vector<ProjectSnapshot> projects);

  /// @brief Returns the latest workspace snapshot synchronously (thread-safe).
  /// @return Copy of the current `WorkspaceSnapshot`.
  WorkspaceSnapshot Snapshot() const;

  /// @brief Returns the active progressive workspace tier (`L0_SingleFile`, `L1_Directory`, or `L2_Projects`).
  /// @return Current `WorkspaceMode`.
  WorkspaceMode Mode() const;

  /// @brief Looks up the mounted `VirtualFile` directory handle for a folder URI.
  /// @param folder_uri Canonical or raw folder URI.
  /// @return Mounted `VirtualFile` directory handle, or `nullptr` if not mounted.
  std::shared_ptr<VirtualFile> FindFolderRoot(std::string_view folder_uri) const;

  /// @brief Reports whether a native `FileWatcher` is actively monitoring the workspace.
  /// @return `true` when watching an L1/L2 local folder; always `false` in `L0_SingleFile` and on mobile/Web.
  bool IsWatching() const noexcept;

  /// @brief Returns the reactive `State` cell updated whenever mode, folders, or projects change.
  /// @return Observable `State<WorkspaceSnapshot>` for composable UI scopes.
  State<WorkspaceSnapshot> ObservableSnapshot() const;

  /// @brief Subscribes to debounced workspace filesystem change batches.
  /// @param listener Callback receiving non-empty batches of `WorkspaceFileChange`.
  /// @return Move-only `WatchSubscription` that unsubscribes upon destruction or `Reset()`.
  WatchSubscription SubscribeFileChanges(std::function<void(std::vector<WorkspaceFileChange>)> listener);

  /// @brief Binds an application `TaskScope` used to marshal background watcher events onto the UI thread.
  /// @param scope Active UI-thread `TaskScope` owned by the application lifecycle.
  void BindTaskScope(TaskScope scope);

  /// @brief Returns the default directory names/prefix patterns ignored across indexing, watching, and scanning.
  ///
  /// Patterns ending in `*` match directory name prefixes (for example `"cmake-build-*"`).
  static std::vector<std::string> DefaultIgnoredDirectories();

  /// @brief Replaces the ignored directory segment patterns consulted by `PathIndex`, Explorer, and `ProjectManager`.
  /// @param patterns Directory names or trailing-`*` prefix patterns (empty disables directory filtering).
  void SetIgnoredDirectories(std::vector<std::string> patterns);

  /// @brief Returns a thread-safe snapshot of the currently configured ignored directory patterns.
  std::vector<std::string> IgnoredDirectories() const;

  /// @brief Reports whether a single directory segment name matches any configured ignored pattern.
  /// @param directory_name Basename of a directory segment (for example `"build"` or `"cmake-build-debug"`).
  bool IsDirectoryNameIgnored(std::string_view directory_name) const;

  /// @brief Reports whether any path segment in `relative_path` matches a configured ignored directory pattern.
  /// @param relative_path Slash-separated path relative to a workspace or project root.
  bool IsPathIgnored(std::string_view relative_path) const;

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

// ---------------------------------------------------------------------------
// Quick Open Fuzzy Path Index
// ---------------------------------------------------------------------------

/// @brief Single workspace file record stored in `PathIndex` for Quick Open and text search.
struct IndexedFileEntry {
  /// Canonical `VirtualFile` URI of the file.
  std::string uri;
  /// Slash-separated path relative to the workspace root (for example `"src/main.cpp"`).
  std::string relative_path;
  /// Basename segment used for prioritized filename fuzzy scoring.
  std::string file_name;

  bool operator==(const IndexedFileEntry&) const = default;
};

/// @brief Ranked fuzzy-match candidate returned by `PathIndex::Search()`.
struct PathMatch {
  /// Matched workspace file entry.
  IndexedFileEntry entry;
  /// Relevance score (higher values rank earlier).
  std::int32_t score = 0;

  bool operator==(const PathMatch&) const = default;
};

/// @brief Thread-safe fuzzy file-path index backing Quick Open (`Cmd+P` / `Ctrl+P`) and workspace search.
///
/// Supports asynchronous recursive directory indexing with directory exclusion filters,
/// incremental `FileWatcher` updates (`Upsert()` / `RemoveByUri()`), and fast subsequence
/// ranking with filename, path-boundary, and consecutive-character bonuses.
class PathIndex final {
public:
  /// @brief Constructs an empty path index.
  PathIndex();
  PathIndex(const PathIndex&) = delete;
  PathIndex& operator=(const PathIndex&) = delete;
  ~PathIndex();

  /// @brief Recursively indexes all non-ignored files under a `VirtualFile` directory asynchronously.
  ///
  /// Runs traversal on worker threads, honors cooperative `Task` cancellation, and atomically
  /// replaces the index contents upon completion.
  ///
  /// @param root Mounted directory handle to scan.
  /// @param ignored_directories Directory segment names skipped before descending.
  /// @param max_files Safety cap on total indexed files (default `100'000`).
  /// @return Lazy `Task` resolving to the total number of indexed files, or an `IoError`.
  Task<IoResult<std::size_t>> IndexDirectoryAsync(
      std::shared_ptr<VirtualFile> root,
      std::vector<std::string> ignored_directories = WorkspaceService::DefaultIgnoredDirectories(),
      std::size_t max_files = 100'000
  );

  /// @brief Atomically replaces the entire indexed entry set.
  /// @param entries New collection of indexed workspace files.
  void ReplaceAll(std::vector<IndexedFileEntry> entries);

  /// @brief Inserts or updates a single indexed file entry (for incremental watcher `Created`/`Renamed` events).
  /// @param entry Entry keyed by canonical `IndexedFileEntry::uri`.
  void Upsert(IndexedFileEntry entry);

  /// @brief Removes an indexed file entry by canonical URI (for incremental watcher `Removed` events).
  /// @param uri Canonical or raw URI to remove.
  void RemoveByUri(std::string_view uri);

  /// @brief Removes all entries from the index.
  void Clear();

  /// @brief Returns the number of files currently indexed.
  /// @return Indexed file count.
  std::size_t Size() const;

  /// @brief Returns a thread-safe snapshot copy of all indexed file entries.
  /// @return Vector of all currently indexed entries.
  std::vector<IndexedFileEntry> AllFiles() const;

  /// @brief Computes top-N ranked fuzzy subsequence matches for `query`.
  ///
  /// An empty query returns up to `limit` entries ordered by relative path.
  ///
  /// @param query User-entered fuzzy filter text.
  /// @param limit Maximum number of ranked matches returned (default `50`).
  /// @return Matches sorted by descending `PathMatch::score`.
  std::vector<PathMatch> Search(std::string_view query, std::size_t limit = 50) const;

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

// ---------------------------------------------------------------------------
// Workspace Multi-File Text Search
// ---------------------------------------------------------------------------

/// @brief Query parameters controlling workspace-wide text search (`Cmd+Shift+F` / `Ctrl+Shift+F`).
struct TextSearchQuery {
  /// Literal search string or ECMAScript regular expression pattern.
  std::string pattern;
  /// When `true`, matches character case strictly.
  bool case_sensitive = false;
  /// When `true`, restricts matches to whole identifier word boundaries.
  bool whole_word = false;
  /// When `true`, interprets `pattern` as an ECMAScript regular expression.
  bool use_regex = false;
  /// Maximum aggregate number of line matches returned across all files.
  std::uint32_t max_results = 2000;
  /// Maximum file byte size scanned per file; larger files are skipped to preserve responsiveness.
  std::uint64_t max_file_bytes = 2ull * 1024ull * 1024ull;
  /// Optional comma-separated include glob patterns (for example `"*.cpp, *.h, src/*"`).
  std::string include_glob;
  /// Optional comma-separated exclude glob patterns (for example `"tests/*, *.md"`).
  std::string exclude_glob;

  bool operator==(const TextSearchQuery&) const = default;
};

/// @brief Summary returned by `TextSearchService::ReplaceInFilesAsync()`.
struct TextReplaceSummary {
  /// Number of files modified on storage.
  std::uint32_t files_modified = 0;
  /// Total number of individual occurrences replaced across all modified files.
  std::uint32_t replacements = 0;

  bool operator==(const TextReplaceSummary&) const = default;
};

/// @brief Single matching line occurrence within a searched file.
struct TextSearchMatch {
  /// Zero-based logical line number.
  std::uint32_t line = 0;
  /// Zero-based UTF-16 code-unit start column of the match.
  std::uint32_t column = 0;
  /// Match span length in UTF-16 code units.
  std::uint32_t length = 0;
  /// Trimmed single-line preview snippet containing the match.
  std::string preview_line;

  bool operator==(const TextSearchMatch&) const = default;
};

/// @brief Grouped text search matches belonging to a single workspace file.
struct TextSearchFileResult {
  /// Canonical `VirtualFile` URI of the matching file.
  std::string uri;
  /// Workspace-relative display path.
  std::string relative_path;
  /// Ordered line matches discovered inside this file.
  std::vector<TextSearchMatch> matches;

  bool operator==(const TextSearchFileResult&) const = default;
};

/// @brief Asynchronous multi-file workspace text search engine.
///
/// Executes literal and ECMAScript regex scans off the UI thread, skips binary payloads
/// (NUL-byte heuristic) and files exceeding `TextSearchQuery::max_file_bytes`, and honors
/// cooperative HuxerUI `Task` cancellation.
class TextSearchService final {
public:
  /// @brief Constructs a search service reading candidate files through `vfs`.
  /// @param vfs Shared VFS registry used to resolve and read candidate URIs.
  explicit TextSearchService(std::shared_ptr<VfsRegistry> vfs);
  TextSearchService(const TextSearchService&) = delete;
  TextSearchService& operator=(const TextSearchService&) = delete;
  ~TextSearchService();

  /// @brief Searches the provided file list asynchronously on worker threads.
  /// @param files Candidate file entries (typically obtained from `PathIndex::AllFiles()`).
  /// @param query Pattern, matching flags, include/exclude globs, and result/size caps.
  /// @return Lazy `Task` resolving to per-file match groups, or `IoErrorCode::InvalidEncoding` on invalid regex.
  Task<IoResult<std::vector<TextSearchFileResult>>> SearchFilesAsync(
      std::vector<IndexedFileEntry> files,
      TextSearchQuery query
  ) const;

  /// @brief Replaces all occurrences matching `query` across the filtered `files` asynchronously.
  /// @param files Candidate workspace files to evaluate.
  /// @param query Pattern, matching flags, and include/exclude globs.
  /// @param replacement UTF-8 replacement text written in place of every match.
  /// @return Lazy `Task` resolving to `TextReplaceSummary`, or an `IoError`.
  Task<IoResult<TextReplaceSummary>> ReplaceInFilesAsync(
      std::vector<IndexedFileEntry> files,
      TextSearchQuery query,
      std::string replacement
  ) const;

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

} // namespace huxerui::ide
