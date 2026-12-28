#pragma once

/// @file
/// @brief Persistent IDE state storage (`IdeStateStore`) backed by `Lib-SQLite` on native targets and JSON on Web.
///
/// Persists recent files and workspaces, per-workspace editor tab and dock layout sessions
/// (plus the global L0 session keyed by an empty `workspace_uri`), and arbitrary key-value
/// user preferences across application restarts.
///
/// @see huxerui/ide/app.h
/// @see huxerui/ide/workbench.h

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <huxerui/file.h>
#include <huxerui/stream.h>
#include <huxerui/task.h>

namespace huxerui::ide {

/// @brief Recently opened file or workspace directory entry stored for Quick Open and Welcome surfaces.
struct RecentEntry {
  /// Canonical `VirtualFile` URI of the file or directory.
  std::string uri;
  /// User-facing display label (filename or workspace folder name).
  std::string display_name;
  /// `true` when the entry represents a workspace directory rather than a single file.
  bool is_directory = false;
  /// Optional `FileReference` persistence key restored via `FileReference::RestoreAsync()`.
  std::optional<std::string> remember_key;
  /// Last opened timestamp in milliseconds since the Unix epoch.
  std::int64_t last_opened_epoch_ms = 0;

  bool operator==(const RecentEntry&) const = default;
};

/// @brief Persisted editor tab state restored when reopening a workspace or L0 session.
struct TabSessionEntry {
  /// Canonical document URI.
  std::string uri;
  /// Zero-based logical line cursor coordinate.
  std::uint32_t cursor_line = 0;
  /// Zero-based UTF-16 code-unit column cursor coordinate.
  std::uint32_t cursor_column = 0;
  /// Vertical scroll offset in logical dp.
  float scroll_y = 0.0F;
  /// `true` when the tab was pinned in the tab bar.
  bool pinned = false;

  bool operator==(const TabSessionEntry&) const = default;
};

/// @brief Persisted dockable panel visibility, active tab selection, and split extents in logical dp.
struct WorkbenchLayoutRecord {
  /// Whether the left sidebar zone is visible on desktop viewports.
  bool left_visible = false;
  /// Whether the right sidebar zone is visible on desktop viewports.
  bool right_visible = false;
  /// Whether the bottom panel zone is visible on desktop viewports.
  bool bottom_visible = false;
  /// Identifier of the selected panel in `PanelZone::Left` (empty if unset).
  std::string active_left_panel;
  /// Identifier of the selected panel in `PanelZone::Right` (empty if unset).
  std::string active_right_panel;
  /// Identifier of the selected panel in `PanelZone::Bottom` (empty if unset).
  std::string active_bottom_panel;
  /// Saved width of the left sidebar in logical dp.
  float left_width_dp = 260.0F;
  /// Saved width of the right sidebar in logical dp.
  float right_width_dp = 300.0F;
  /// Saved height of the bottom panel in logical dp.
  float bottom_height_dp = 220.0F;

  bool operator==(const WorkbenchLayoutRecord&) const = default;
};

/// @brief Structural node kind in a persisted multi-group editor split tree.
enum class EditorLayoutNodeKind : std::uint8_t {
  /// Leaf tab group containing `tab_uris` and `active_uri`.
  Group = 0,
  /// Side-by-side horizontal split containing left-to-right `children`.
  HorizontalSplit = 1,
  /// Stacked vertical split containing top-to-bottom `children`.
  VerticalSplit = 2,
};

/// @brief Recursive serialized editor split layout node persisted inside `WorkspaceSessionRecord`.
struct EditorLayoutNode {
  /// Structural node kind (`Group`, `HorizontalSplit`, or `VerticalSplit`).
  EditorLayoutNodeKind kind = EditorLayoutNodeKind::Group;
  /// Proportional grow weight of this node within its parent split (`> 0`).
  float weight = 1.0F;
  /// Ordered document URIs for a `Group` leaf node.
  std::vector<std::string> tab_uris;
  /// Canonical URI of the selected tab inside a `Group` leaf node.
  std::string active_uri;
  /// `true` when this `Group` leaf held workbench editor focus when saved.
  bool is_active_group = false;
  /// Child nodes for `HorizontalSplit` / `VerticalSplit` container nodes.
  std::vector<EditorLayoutNode> children;

  bool operator==(const EditorLayoutNode&) const = default;
};

/// @brief Complete persisted workbench session record for one workspace (or global single-file session).
struct WorkspaceSessionRecord {
  /// Canonical workspace root URI, or empty string for the global single-file session.
  std::string workspace_uri;
  /// Optional `FileReference` persistence key used to restore platform folder access grants.
  std::optional<std::string> workspace_remember_key;
  /// Restorable open editor tabs in display order.
  std::vector<TabSessionEntry> open_tabs;
  /// Canonical URI of the tab focused when the session was saved.
  std::string active_tab_uri;
  /// Persisted dockable zone visibility, active panel IDs, and split extents.
  WorkbenchLayoutRecord layout;
  /// Optional multi-group editor split layout restored when reopening the workspace.
  std::optional<EditorLayoutNode> editor_layout;

  bool operator==(const WorkspaceSessionRecord&) const = default;
};

/// @brief Asynchronous persistence interface for recents, workspace sessions, and preferences.
///
/// Implementations serialize concurrent access internally and execute storage I/O off the UI thread.
class IdeStateStore {
public:
  virtual ~IdeStateStore() = default;

  /// @brief Initializes underlying storage tables or files and applies schema migrations.
  ///
  /// Safe and idempotent to invoke multiple times.
  ///
  /// @return Lazy `Task` resolving to success or an `IoError`.
  virtual Task<IoResult<void>> InitializeAsync() = 0;

  /// @brief Loads the most recently opened files and directories ordered newest first.
  /// @param limit Maximum number of entries returned (default `20`).
  /// @return Lazy `Task` resolving to ordered `RecentEntry` items, or an `IoError`.
  virtual Task<IoResult<std::vector<RecentEntry>>> LoadRecentsAsync(std::uint32_t limit = 20) = 0;

  /// @brief Inserts or updates a recent file or workspace directory record keyed by `entry.uri`.
  /// @param entry Recent entry metadata including timestamp and optional `remember_key`.
  /// @return Lazy `Task` resolving to success or an `IoError`.
  virtual Task<IoResult<void>> RecordRecentAsync(RecentEntry entry) = 0;

  /// @brief Loads the persisted session record for `workspace_uri`.
  /// @param workspace_uri Canonical workspace URI, or empty string to load the global single-file session.
  /// @return Lazy `Task` resolving to the stored session, `std::nullopt` if none exists, or an `IoError`.
  virtual Task<IoResult<std::optional<WorkspaceSessionRecord>>> LoadSessionAsync(std::string workspace_uri) = 0;

  /// @brief Saves or overwrites the persisted session record for `session.workspace_uri`.
  /// @param session Complete session record to persist.
  /// @return Lazy `Task` resolving to success or an `IoError`.
  virtual Task<IoResult<void>> SaveSessionAsync(WorkspaceSessionRecord session) = 0;

  /// @brief Reads a UTF-8 user preference value by key.
  /// @param key Preference key (for example `"theme.dark"`).
  /// @return Lazy `Task` resolving to the stored string, `std::nullopt` when unset, or an `IoError`.
  virtual Task<IoResult<std::optional<std::string>>> GetPreferenceAsync(std::string key) = 0;

  /// @brief Writes or overwrites a UTF-8 user preference value.
  /// @param key Preference key.
  /// @param value UTF-8 preference payload.
  /// @return Lazy `Task` resolving to success or an `IoError`.
  virtual Task<IoResult<void>> SetPreferenceAsync(std::string key, std::string value) = 0;
};

/// @brief Reports whether this binary was compiled with `HuxerUI::SQLite` state-store support.
/// @return `true` on native builds compiled with SQLite enabled; `false` on Web or SQLite-disabled builds.
bool IsSqliteStateStoreAvailable() noexcept;

/// @brief Creates a JSON-file-backed `IdeStateStore` supported across all six platforms (including Web).
/// @param json_file Target JSON file path (parent directories are created automatically on write).
/// @return Shared pointer to the newly constructed `IdeStateStore`.
std::shared_ptr<IdeStateStore> CreateFileStateStore(File json_file);

/// @brief Creates a `Lib-SQLite`-backed `IdeStateStore` at `db_file`.
///
/// On builds without `HUXERUI_IDE_ENABLE_SQLITE`, gracefully falls back to a sibling JSON file store.
///
/// @param db_file Target SQLite database file path.
/// @return Shared pointer to the newly constructed `IdeStateStore`.
std::shared_ptr<IdeStateStore> CreateSqliteStateStore(File db_file);

/// @brief Creates the recommended platform-default `IdeStateStore` inside `data_directory`.
///
/// Uses `CreateSqliteStateStore(data_directory / "ide_state.sqlite")` when SQLite is available,
/// and automatically falls back to `CreateFileStateStore(data_directory / "ide_state.json")` on Web
/// or SQLite-disabled builds.
///
/// @param data_directory Writable application data directory (typically from `AppDirectories::Data()`).
/// @return Shared pointer to the newly constructed `IdeStateStore`.
std::shared_ptr<IdeStateStore> CreateDefaultStateStore(File data_directory);

} // namespace huxerui::ide
