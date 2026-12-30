#pragma once

/// @file
/// @brief Git repository service, reactive status/branch observables, and `git://` VFS integration.
///
/// Wraps `HuxerUI::Git` (`libgit2`) on native platforms (macOS, Windows, Linux, Android, iOS)
/// and degrades gracefully with `IoErrorCode::Unsupported` on WebAssembly builds where local
/// libgit2 access is disabled. Also registers the read-only `git://` scheme onto `VfsRegistry`
/// so historical blobs such as `git://head/<repo-relative-path>` open seamlessly through VFS
/// and the side-by-side Diff editor.
///
/// @see huxerui/ide/vfs.h
/// @see huxerui/ide/workbench.h

#include <memory>
#include <string>
#include <vector>

#include <huxerui/file.h>
#include <huxerui/ide/vfs.h>
#include <huxerui/state.h>
#include <huxerui/task.h>

namespace huxerui::ide {

/// @brief Working-tree and index status flags for a single repository-relative file path.
struct GitFileChange {
  /// Repository-relative POSIX path (using `'/'` separators).
  std::string path;
  /// Previous repository-relative path for renames (equals `path` for ordinary modifications).
  std::string previous_path;
  /// `true` when staged changes exist between `HEAD` and the Git index.
  bool staged = false;
  /// `true` when unstaged changes exist between the Git index and the working tree.
  bool unstaged = false;
  /// `true` when the file is untracked in the working tree.
  bool untracked = false;
  /// `true` when the path has unresolved merge or rebase conflicts.
  bool conflicted = false;
  /// `true` when the path was deleted in the index or working tree.
  bool deleted = false;

  bool operator==(const GitFileChange&) const = default;
};

/// @brief Immutable observable summary of the currently attached workspace Git repository.
struct GitRepositorySummary {
  /// `true` when a valid Git repository is attached to the active workspace.
  bool is_repository = false;
  /// Canonical `VirtualFile` URI of the repository working directory root.
  std::string work_directory_uri;
  /// Human-readable branch label (`"main"`, `"HEAD (a1b2c3d)"`, or unborn branch name).
  std::string branch_name;
  /// `true` when `HEAD` points directly to a commit instead of a local branch.
  bool detached = false;
  /// Ordered list of staged, unstaged, untracked, and conflicted repository paths.
  std::vector<GitFileChange> changes;

  bool operator==(const GitRepositorySummary&) const = default;
};

/// @brief Local or remote-tracking Git branch metadata returned by `IdeGitService::ListBranchesAsync()`.
struct GitBranchInfo {
  /// Short branch name (for example `"main"` or `"origin/main"`).
  std::string name;
  /// Configured upstream tracking ref when present.
  std::string upstream;
  /// `true` when this branch is the currently checked-out `HEAD`.
  bool is_current = false;
  /// `true` for remote-tracking branches.
  bool is_remote = false;

  bool operator==(const GitBranchInfo&) const = default;
};

/// @brief Compact commit history entry returned by `IdeGitService::RecentCommitsAsync()`.
struct GitCommitEntry {
  /// Full 40-character commit SHA-1 hex identifier.
  std::string id;
  /// Short 7-character display hash.
  std::string short_id;
  /// First line (subject) of the commit message.
  std::string subject;
  /// Author display name.
  std::string author_name;
  /// Commit timestamp in seconds since the Unix epoch.
  std::int64_t committed_epoch_sec = 0;

  bool operator==(const GitCommitEntry&) const = default;
};

/// @brief File-level delta within a historical commit returned by `IdeGitService::CommitFilesAsync()`.
struct GitCommitFileDelta {
  /// New (or deleted) repository-relative POSIX path.
  std::string path;
  /// Previous path for renames (empty or equal to `path` otherwise).
  std::string previous_path;
  /// Single-letter status indicator (`"A"`, `"M"`, `"D"`, `"R"`).
  std::string status_letter;

  bool operator==(const GitCommitFileDelta&) const = default;
};

/// @brief Compact Git stash entry returned by `IdeGitService::ListStashesAsync()`.
struct GitStashEntry {
  /// Zero-based stash stack position (`0` is the latest stash).
  std::size_t index = 0;
  /// Full 40-character SHA-1 identifier of the stash commit.
  std::string id;
  /// Human-readable stash description message.
  std::string message;

  bool operator==(const GitStashEntry&) const = default;
};

/// @brief Cross-platform Git facade backed by `HuxerUI::Git` (`libgit2`) with reactive UI observables.
///
/// Registers a read-only `git://` `VirtualFileSystem` backend onto the supplied `VfsRegistry`
/// at construction so `git://head/<repo-relative-path>` URIs resolve directly to `HEAD` blobs.
/// All repository I/O runs asynchronously off the UI thread and updates `ObservableStatus()`
/// and `ObservableBranch()` atomically on completion.
///
/// @code{.cpp}
/// auto status = co_await runtime->Git()->OpenRepositoryAsync(workspace_root);
/// if (status.Succeeded() && status->is_repository) {
///   auto head_text = co_await runtime->Git()->ReadHeadFileTextAsync("src/main.cpp");
/// }
/// @endcode
class IdeGitService final {
public:
  /// @brief Constructs the Git service and registers the `git://` scheme on `vfs`.
  /// @param vfs Shared VFS registry onto which the read-only `git://` scheme is installed.
  explicit IdeGitService(std::shared_ptr<VfsRegistry> vfs);
  IdeGitService(const IdeGitService&) = delete;
  IdeGitService& operator=(const IdeGitService&) = delete;
  ~IdeGitService();

  /// @brief Reports whether this binary was compiled with `HuxerUI::Git` (`libgit2`) support.
  /// @return `true` on native builds with Git enabled; `false` on Web or Git-disabled builds.
  static bool IsSupported() noexcept;

  /// @brief Configures the fallback commit author name and email used when the Git repository has no configured `user.name`/`user.email`.
  /// @param name Fallback author display name (ignored when empty).
  /// @param email Fallback author email address (ignored when empty).
  void SetFallbackIdentity(std::string name, std::string email);

  /// @brief Discovers and opens the Git repository enclosing `root`, then refreshes status.
  ///
  /// Passing `nullptr` or a directory outside any Git repository closes any active repository
  /// and resets observable state without error.
  ///
  /// @param root Workspace root directory handle, or `nullptr` to close.
  /// @return Lazy `Task` resolving to the updated `GitRepositorySummary`, or an `IoError`.
  Task<IoResult<GitRepositorySummary>> OpenRepositoryAsync(std::shared_ptr<VirtualFile> root);

  /// @brief Closes any currently open Git repository and clears observable status synchronously.
  void CloseRepository();

  /// @brief Initializes a new Git repository at `directory` and attaches it as active.
  /// @param directory Local filesystem directory in which to create `.git/`.
  /// @return Lazy `Task` resolving to the initial `GitRepositorySummary`, or `IoErrorCode::Unsupported` on Web.
  Task<IoResult<GitRepositorySummary>> InitRepositoryAsync(File directory);

  /// @brief Re-reads `HEAD`, branch name, index, and working-tree status for the attached repository.
  /// @return Lazy `Task` resolving to the refreshed `GitRepositorySummary`, or an `IoError`.
  Task<IoResult<GitRepositorySummary>> RefreshStatusAsync();

  /// @brief Stages the specified repository-relative paths into the Git index and refreshes status.
  /// @param paths Repository-relative POSIX file paths to stage.
  /// @return Lazy `Task` resolving to success or an `IoError` (`IoErrorCode::NotFound` if no repo is attached).
  Task<IoResult<void>> StageFilesAsync(std::vector<std::string> paths);

  /// @brief Stages all unstaged and untracked working-tree changes and refreshes status.
  /// @return Lazy `Task` resolving to success or an `IoError`.
  Task<IoResult<void>> StageAllAsync();

  /// @brief Resets staged changes for the specified repository-relative paths back to `HEAD` and refreshes status.
  /// @param paths Repository-relative POSIX file paths to unstage.
  /// @return Lazy `Task` resolving to success or an `IoError`.
  Task<IoResult<void>> UnstageFilesAsync(std::vector<std::string> paths);

  /// @brief Unstages all currently staged index entries back to `HEAD` and refreshes status.
  /// @return Lazy `Task` resolving to success or an `IoError`.
  Task<IoResult<void>> UnstageAllAsync();

  /// @brief Discards working-tree modifications (restoring from index) or deletes untracked files, then refreshes status.
  /// @param paths Repository-relative POSIX file paths to discard.
  /// @return Lazy `Task` resolving to success or an `IoError`.
  Task<IoResult<void>> DiscardFilesAsync(std::vector<std::string> paths);

  /// @brief Creates a new commit (or amends `HEAD` when `amend` is `true`) from the currently staged index.
  /// @param message Non-empty UTF-8 commit message.
  /// @param amend When `true`, amends the current `HEAD` commit instead of creating a new child commit.
  /// @return Lazy `Task` resolving to the 40-character commit SHA-1 hex string, or an `IoError`.
  Task<IoResult<std::string>> CommitAsync(std::string message, bool amend = false);

  /// @brief Lists local and remote-tracking branches in the attached repository.
  /// @return Lazy `Task` resolving to ordered `GitBranchInfo` entries, or an `IoError`.
  Task<IoResult<std::vector<GitBranchInfo>>> ListBranchesAsync() const;

  /// @brief Switches `HEAD` to the named local branch and refreshes status.
  /// @param branch_name Local branch name (for example `"main"`).
  /// @return Lazy `Task` resolving to the updated `GitRepositorySummary`, or an `IoError`.
  Task<IoResult<GitRepositorySummary>> SwitchBranchAsync(std::string branch_name);

  /// @brief Creates a new local branch at `HEAD` and optionally checks it out.
  /// @param branch_name New local branch name (for example `"feat/search"`).
  /// @param checkout When `true`, immediately switches to the created branch.
  /// @return Lazy `Task` resolving to the updated `GitRepositorySummary`, or an `IoError`.
  Task<IoResult<GitRepositorySummary>> CreateBranchAsync(std::string branch_name, bool checkout = true);

  /// @brief Reads up to `limit` most recent commits reachable from `HEAD`.
  /// @param limit Maximum number of commits to return (default `25`).
  /// @return Lazy `Task` resolving to ordered `GitCommitEntry` items, or an `IoError`.
  Task<IoResult<std::vector<GitCommitEntry>>> RecentCommitsAsync(std::uint32_t limit = 25) const;

  /// @brief Lists the files changed by a historical commit relative to its first parent.
  /// @param commit_id Full 40-character SHA-1 commit identifier.
  /// @return Lazy `Task` resolving to `GitCommitFileDelta` items, or an `IoError`.
  Task<IoResult<std::vector<GitCommitFileDelta>>> CommitFilesAsync(std::string commit_id) const;

  /// @brief Reads the UTF-8 contents of `repo_relative_path` at a specific commit (or its parent via `"<sha>~1"`).
  /// @param revision Revision expression or commit SHA-1 hex string.
  /// @param repo_relative_path Repository-relative POSIX path.
  /// @return Lazy `Task` resolving to the blob text (empty string when absent in that revision), or an `IoError`.
  Task<IoResult<std::string>> ReadCommitFileTextAsync(std::string revision, std::string repo_relative_path) const;

  /// @brief Reads the UTF-8 contents of `repo_relative_path` at `HEAD`.
  /// @param repo_relative_path Repository-relative POSIX path.
  /// @return Lazy `Task` resolving to the `HEAD` blob text (empty string for new or unborn files), or an `IoError`.
  Task<IoResult<std::string>> ReadHeadFileTextAsync(std::string repo_relative_path) const;

  /// @brief Lists recorded Git stashes in stack order (`index == 0` is the most recent stash).
  /// @return Lazy `Task` resolving to ordered `GitStashEntry` items, or an `IoError`.
  Task<IoResult<std::vector<GitStashEntry>>> ListStashesAsync() const;

  /// @brief Saves dirty working-tree and index changes into a new Git stash and refreshes status.
  /// @param message Stash description message (defaults to `"WIP"` when empty).
  /// @param include_untracked When `true`, untracked files are also captured into the stash.
  /// @return Lazy `Task` resolving to success or an `IoError`.
  Task<IoResult<void>> SaveStashAsync(std::string message = {}, bool include_untracked = false);

  /// @brief Applies and removes the latest stash (`stash@{0}`) and refreshes status.
  /// @return Lazy `Task` resolving to success or an `IoError` (`IoErrorCode::NotFound` if no stash exists).
  Task<IoResult<void>> PopLatestStashAsync();

  /// @brief Returns the latest non-reactive repository summary synchronously (thread-safe).
  ///
  /// Safe to call outside an active HuxerUI UI runtime (such as headless tests).
  ///
  /// @return Copy of the most recently observed `GitRepositorySummary`.
  GitRepositorySummary Snapshot() const;

  /// @brief Reports whether any asynchronous Git repository scan or mutation is currently in progress.
  ///
  /// Safe to call from any thread outside an active HuxerUI UI runtime.
  ///
  /// @return `true` while discovery, status refresh, staging, committing, branching, stashing,
  ///         or commit history inspection is actively running; `false` when idle.
  bool IsBusy() const;

  /// @brief Returns the reactive status summary driving the Source Control sidebar panel.
  /// @return Observable `State<GitRepositorySummary>`.
  State<GitRepositorySummary> ObservableStatus() const;

  /// @brief Returns the leaf reactive branch label for lightweight StatusBar recomposition.
  /// @return Observable `State<std::string>` (empty string when detached from any repository).
  State<std::string> ObservableBranch() const;

  /// @brief Returns the reactive busy flag driving indeterminate progress indicators in the UI.
  /// @return Observable `State<bool>` that becomes `true` during asynchronous Git scans and operations.
  State<bool> ObservableBusy() const;

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

} // namespace huxerui::ide
