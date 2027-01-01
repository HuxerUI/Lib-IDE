#pragma once

/// @file
/// @brief Internal runtime utilities shared across Lib-IDE core and UI sources:
/// `ReactiveCell<T>`, `ActiveEditorHooks`, per-URI `EditorDocumentCache`, and `RuntimeInternal`.

#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <huxerui/ide/app.h>
#include <huxerui/ide/storage.h>
#include <huxerui/state.h>

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
#include <huxerui/codeeditor.h>
#endif

namespace huxerui::ide::detail {

/// Synchronizes a thread-safe backing value with a lazily created HuxerUI `State<T>` cell.
///
/// Safe to read and mutate headlessly (before any HuxerUI Runtime exists) and guarantees that
/// UI observables and non-reactive getters never drift out of sync. Never invokes HuxerUI
/// observers while holding its internal mutex.
template <class T>
class ReactiveCell final {
public:
  explicit ReactiveCell(T initial = {}) : value_(std::move(initial)) {}

  /// Reads a copy of the authoritative backing value safely from any thread.
  T Get() const {
    std::lock_guard lock(mutex_);
    return value_;
  }

  /// Updates the backing value and propagates to any bound `State<T>` cell atomically.
  void Set(T next) {
    State<T> handle;
    {
      std::lock_guard lock(mutex_);
      value_ = next;
      handle = state_;
    }
    if (handle.IsValid()) {
      try {
        handle = std::move(next);
      } catch (const std::logic_error&) {
        // The owning HuxerUI Runtime has already retired or stopped (for example
        // during service teardown at application exit); retain the updated backing
        // value without throwing out of noexcept destructors.
      }
    }
  }

  /// Returns (lazily creating on the UI thread) the reactive `State<T>` bound to this cell.
  State<T> Observable() const {
    T snapshot;
    {
      std::lock_guard lock(mutex_);
      if (state_.IsValid()) {
        return state_;
      }
      snapshot = value_;
    }
    State<T> created(std::move(snapshot));
    std::lock_guard lock(mutex_);
    if (!state_.IsValid()) {
      state_ = created;
    }
    return state_;
  }

private:
  mutable std::mutex mutex_;
  T value_{};
  mutable State<T> state_;
};

/// Imperative callbacks registered by each mounted editor surface so menus,
/// shortcuts, and the mobile symbol accessory bar route cleanly to the focused split pane.
struct ActiveEditorHooks final {
  /// Unique mounted editor pane identifier.
  std::string pane_id;
  /// Owning editor tab instance identifier inside `WorkbenchController`'s split layout.
  std::string tab_id;
  /// Canonical URI of the document bound to these hooks.
  std::string uri;
  /// Inserts UTF-8 text at the active caret (or replaces selection).
  std::function<bool(std::string_view)> insert_text;
  /// Triggers editor undo.
  std::function<bool()> undo;
  /// Triggers editor redo.
  std::function<bool()> redo;
  /// Moves caret and scrolls to a 0-based line / UTF-16 column position.
  std::function<bool(TextPosition)> goto_position;
  /// Optional fallback text reader for non-CodeEditor surfaces.
  std::function<std::optional<std::string>()> read_text;
  /// Returns the currently selected text (or active line when selection is collapsed).
  std::function<std::string()> selected_text;
  /// Triggers interactive completion popup at the active caret.
  std::function<void()> trigger_completion;
  /// Displays hover documentation and diagnostics at the active caret.
  std::function<void()> show_hover;
  /// Navigates to symbol definition at the active caret.
  std::function<void()> goto_definition;
  /// Navigates to implementation target(s) for the symbol at the active caret.
  std::function<void()> goto_implementation;
  /// Navigates to type definition target(s) for the symbol at the active caret.
  std::function<void()> goto_type_definition;
  /// Opens Call Hierarchy for the symbol at the active caret.
  std::function<void()> show_call_hierarchy;
  /// Lists all symbol references at the active caret.
  std::function<void()> find_references;
  /// Opens the inline rename prompt for the symbol at the active caret.
  std::function<void()> rename_symbol;
  /// Opens the Quick Fix / Code Actions menu for the active selection or caret.
  std::function<void()> quick_fix;
  /// Displays parameter signature help for the active call expression.
  std::function<void()> show_signature_help;
  /// Formats the active selection or entire document via the active language server.
  std::function<void()> format_document;
  /// Toggles a debug breakpoint at the active editor caret line.
  std::function<void()> toggle_breakpoint;
  /// Jumps to the next Git working-tree diff hunk in the active editor.
  std::function<bool()> next_git_hunk;
  /// Jumps to the previous Git working-tree diff hunk in the active editor.
  std::function<bool()> prev_git_hunk;
  /// Reverts the Git diff hunk covering the active caret in one undoable edit.
  std::function<bool()> revert_git_hunk;
  /// Toggles live CodeEditor inline unified Git diff presentation for the active editor.
  std::function<bool()> toggle_inline_git_diff;
  /// Jumps to the next search match in the active editor (or opens Find if no search is active).
  std::function<void()> find_next;
  /// Jumps to the previous search match in the active editor (or opens Find if no search is active).
  std::function<void()> find_previous;
  /// Dismisses any visible editor language overlays (hover, signature help, references, code actions, rename).
  std::function<bool()> dismiss_overlays;
};

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)

/// Per-URI cached CodeEditor document buffer, syntax provider, and language configuration.
///
/// Retained in IdeRuntime until `DocumentEventKind::DidClose` so switching tabs preserves
/// live edits, zero-copy mmap handles, and SweetLine lexical/fold caches without re-reading disk.
struct CachedEditorDocument final {
  huxerui::codeeditor::Document document;
  std::shared_ptr<huxerui::codeeditor::DecorationProvider> syntax_provider;
  std::shared_ptr<const huxerui::codeeditor::LanguageConfiguration> language_config;
  std::string language_id;
  /// False while an asynchronous large-file mmap load is still in flight.
  bool loaded_from_disk = false;
  /// Pane ID currently bound directly to `document` (empty when unmounted).
  std::string primary_pane_id;
  /// Additional mounted split panes showing the same URI concurrently with independent buffers.
  std::vector<std::pair<std::string, huxerui::codeeditor::Document>> secondary_panes;
};

#endif // HUXERUI_IDE_HAS_CODEEDITOR

/// Fast Git-style (`buffer_is_binary`) check: scans up to 8 KiB for NUL (`0x00`) bytes.
/// Legacy non-UTF-8 text encodings (e.g. GBK / Latin-1) contain no NUL bytes and return `false`.
inline bool IsBinaryContent(std::string_view data) noexcept {
  constexpr std::size_t kSampleBytes = 8192;
  const std::size_t limit = std::min(data.size(), kSampleBytes);
  return data.substr(0, limit).find('\0') != std::string_view::npos;
}

/// Returns `true` iff the entire byte sequence is structurally valid UTF-8.
inline bool IsValidUtf8(std::string_view data) noexcept {
  const std::size_t n = data.size();
  std::size_t i = 0;
  while (i < n) {
    const unsigned char c0 = static_cast<unsigned char>(data[i]);
    if (c0 < 0x80U) {
      ++i;
      continue;
    }
    if (c0 >= 0xC2U && c0 <= 0xDFU) {
      if (i + 1 >= n || (static_cast<unsigned char>(data[i + 1]) & 0xC0U) != 0x80U) {
        return false;
      }
      i += 2;
      continue;
    }
    if (c0 >= 0xE0U && c0 <= 0xEFU) {
      if (i + 2 >= n) {
        return false;
      }
      const unsigned char c1 = static_cast<unsigned char>(data[i + 1]);
      const unsigned char c2 = static_cast<unsigned char>(data[i + 2]);
      if ((c1 & 0xC0U) != 0x80U || (c2 & 0xC0U) != 0x80U ||
          (c0 == 0xE0U && c1 < 0xA0U) || (c0 == 0xEDU && c1 >= 0xA0U)) {
        return false;
      }
      i += 3;
      continue;
    }
    if (c0 >= 0xF0U && c0 <= 0xF4U) {
      if (i + 3 >= n) {
        return false;
      }
      const unsigned char c1 = static_cast<unsigned char>(data[i + 1]);
      const unsigned char c2 = static_cast<unsigned char>(data[i + 2]);
      const unsigned char c3 = static_cast<unsigned char>(data[i + 3]);
      if ((c1 & 0xC0U) != 0x80U || (c2 & 0xC0U) != 0x80U || (c3 & 0xC0U) != 0x80U ||
          (c0 == 0xF0U && c1 < 0x90U) || (c0 == 0xF4U && c1 >= 0x90U)) {
        return false;
      }
      i += 4;
      continue;
    }
    return false;
  }
  return true;
}

/// Replaces any invalid UTF-8 byte sequences with U+FFFD (`\xEF\xBF\xBD`) so legacy non-UTF-8
/// text files (e.g. GBK / Latin-1) remain viewable without crashing platform text shapers.
inline std::string SanitizeUtf8Lossy(std::string_view data) {
  if (IsValidUtf8(data)) {
    return std::string(data);
  }
  std::string out;
  out.reserve(data.size() + 16);
  const std::size_t n = data.size();
  std::size_t i = 0;
  while (i < n) {
    const unsigned char c0 = static_cast<unsigned char>(data[i]);
    if (c0 < 0x80U) {
      out.push_back(data[i]);
      ++i;
      continue;
    }
    if (c0 >= 0xC2U && c0 <= 0xDFU && i + 1 < n &&
        (static_cast<unsigned char>(data[i + 1]) & 0xC0U) == 0x80U) {
      out.append(data.data() + i, 2);
      i += 2;
      continue;
    }
    if (c0 >= 0xE0U && c0 <= 0xEFU && i + 2 < n) {
      const unsigned char c1 = static_cast<unsigned char>(data[i + 1]);
      const unsigned char c2 = static_cast<unsigned char>(data[i + 2]);
      if ((c1 & 0xC0U) == 0x80U && (c2 & 0xC0U) == 0x80U &&
          !(c0 == 0xE0U && c1 < 0xA0U) && !(c0 == 0xEDU && c1 >= 0xA0U)) {
        out.append(data.data() + i, 3);
        i += 3;
        continue;
      }
    }
    if (c0 >= 0xF0U && c0 <= 0xF4U && i + 3 < n) {
      const unsigned char c1 = static_cast<unsigned char>(data[i + 1]);
      const unsigned char c2 = static_cast<unsigned char>(data[i + 2]);
      const unsigned char c3 = static_cast<unsigned char>(data[i + 3]);
      if ((c1 & 0xC0U) == 0x80U && (c2 & 0xC0U) == 0x80U && (c3 & 0xC0U) == 0x80U &&
          !(c0 == 0xF0U && c1 < 0x90U) && !(c0 == 0xF4U && c1 >= 0x90U)) {
        out.append(data.data() + i, 4);
        i += 4;
        continue;
      }
    }
    out.append("\xEF\xBF\xBD", 3);
    ++i;
  }
  return out;
}

/// Server-initiated decoration cache invalidation category.
enum class LanguageDecorationRefreshKind : std::uint8_t {
  SemanticTokens = 0,
  InlayHints = 1,
};

/// Internal completion candidate carrying an optional serialized LSP item for lazy `completionItem/resolve`.
struct DetailedCompletionItem {
  sdk::CompletionItem item;
  std::string resolve_payload_json;
};

/// Rich completion reply preserving `isIncomplete` and `completionItem/resolve` metadata for CodeEditor.
struct DetailedCompletionResult {
  std::vector<DetailedCompletionItem> items;
  bool is_incomplete = false;
  bool supports_resolve = false;
  std::string provider_id;
};

/// Resolved deferred fields returned by LSP `completionItem/resolve`.
struct ResolvedCompletionDetails {
  std::string detail;
  std::string documentation;
  std::vector<sdk::TextEdit> additional_text_edits;
};

/// Friend bridge exposing non-lossy language decoration queries and refresh hooks to editor views.
struct LanguageInternal final {
  static Task<DetailedCompletionResult> CompleteDetailedAsync(LanguageManager& manager, std::string uri,
      TextPosition position, int trigger_kind, std::optional<std::string> trigger_character = std::nullopt);
  static Task<std::optional<ResolvedCompletionDetails>> ResolveCompletionItemAsync(LanguageManager& manager,
      std::string provider_id, std::string raw_item_json);
  static Task<std::optional<std::vector<sdk::InlayHint>>> TryInlayHintsAsync(LanguageManager& manager, std::string uri,
      TextRange range);
  static Task<std::optional<std::vector<sdk::SemanticToken>>> TrySemanticTokensAsync(LanguageManager& manager,
      std::string uri, std::optional<TextRange> range = std::nullopt);
  static bool HasActivePrimaryForUri(const LanguageManager& manager, std::string_view uri);
  static IdeSubscription SubscribeDecorationsRefresh(LanguageManager& manager,
      std::function<void(LanguageDecorationRefreshKind kind)> listener);
  static Task<std::vector<sdk::TextEdit>> FormatDocumentWithTimeoutAsync(LanguageManager& manager, std::string uri,
      std::optional<TextRange> range, sdk::FormattingOptions options, std::int64_t timeout_ms);
  static void SetWorkspaceEditUndoChangedCallback(LanguageManager& manager, std::function<void(bool can_undo)> callback);
  static void SetLiveTextReader(LanguageManager& manager,
      std::function<std::optional<std::string>(std::string_view uri)> reader);
  static void UpdateWorkspaceEnvs(LanguageManager& manager, std::vector<sdk::LanguageWorkspaceEnv> envs);
  static void HandleDocumentEvent(LanguageManager& manager, const DocumentEvent& event);
  static void ResetForWorkspaceChange(LanguageManager& manager);
  static void BindAdapterTaskScope(LspLanguageAdapter& adapter, TaskScope scope);

  static Task<DetailedCompletionResult> TryAdapterCompleteDetailedAsync(LspLanguageAdapter& adapter, std::string uri,
      sdk::TextPosition position, int trigger_kind, std::optional<std::string> trigger_character);
  static Task<std::optional<ResolvedCompletionDetails>> ResolveAdapterCompletionItemAsync(LspLanguageAdapter& adapter,
      std::string raw_item_json);
  static Task<std::optional<std::vector<sdk::InlayHint>>> TryAdapterInlayHintsAsync(LspLanguageAdapter& adapter,
      std::string uri, sdk::TextRange range);
  static Task<std::optional<std::vector<sdk::SemanticToken>>> TryAdapterSemanticTokensAsync(LspLanguageAdapter& adapter,
      std::string uri, std::optional<sdk::TextRange> range);
  static Task<std::vector<sdk::WorkspaceSymbolEntry>> TryAdapterWorkspaceSymbolsAsync(LspLanguageAdapter& adapter,
      std::string query);
  static Task<std::vector<sdk::TextEdit>> TryAdapterFormatDocumentAsync(LspLanguageAdapter& adapter, std::string uri,
      std::optional<sdk::TextRange> range, sdk::FormattingOptions options, std::int64_t timeout_ms);
  static void SetAdapterDecorationsRefreshCallback(LspLanguageAdapter& adapter,
      std::function<void(LanguageDecorationRefreshKind kind)> callback);
};

/// Friend bridge exposing host navigation, diagnostic logging, and lifecycle hooks on `DebugManager`.
struct DebugInternal final {
  static void SetSourceNavigator(DebugManager& manager,
      std::function<void(std::string uri, TextPosition position)> callback);
  static void SetDiagnosticLogger(DebugManager& manager,
      std::function<void(std::string_view source, std::string message, bool is_error)> callback);
  static void HandleDocumentEvent(DebugManager& manager, const DocumentEvent& evt);
  static Task<void> ResetAndRestoreForWorkspaceAsync(DebugManager& manager);
};

/// Friend bridge exposing cancellation and workspace reset hooks on `TestManager`.
struct TestInternal final {
  static std::shared_ptr<IdeProcessCancelToken> ActiveCancelToken(const TestManager& manager);
  static void ResetForWorkspaceChange(TestManager& manager);
};

/// Friend bridge exposing cancellation and provider-availability hooks on `ProjectTemplateManager`.
struct ProjectTemplateInternal final {
  static std::shared_ptr<IdeProcessCancelToken> ActiveCancelToken(const ProjectTemplateManager& manager);
  static void SetProvidersChangedCallback(ProjectTemplateManager& manager, std::function<void(bool has_providers)> cb);
};

/// Friend bridge exposing internal project-model publication on `WorkspaceService`.
struct WorkspaceInternal final {
  static void SetProjects(WorkspaceService& workspace, std::vector<ProjectSnapshot> projects);
};

/// Friend bridge exposing workspace file-change and reset hooks on `ProjectManager`.
struct ProjectInternal final {
  static void HandleWorkspaceFileChange(ProjectManager& projects, std::string_view changed_uri);
  static void ResetForWorkspaceChange(ProjectManager& projects);
};

/// Friend bridge exposing internal snapshot refresh on `IdePluginManager`.
struct PluginInternal final {
  static void RefreshSnapshot(IdePluginManager& plugins);
};

/// Per-URI live Git working-tree diff summary published by mounted code editors for breadcrumb badges.
struct EditorGitDiffStats final {
  std::uint32_t added_lines = 0;
  std::uint32_t deleted_lines = 0;
  std::uint32_t hunk_count = 0;
  bool inline_diff_active = false;

  bool operator==(const EditorGitDiffStats&) const = default;
};

/// Versioned category focus request emitted by `IdeRuntime::OpenSettingsTab(initial_category)`.
struct SettingsCategoryRequest final {
  std::uint64_t seq = 0;
  std::string category;

  bool operator==(const SettingsCategoryRequest&) const = default;
};

/// Friend bridge exposing internal pin-state, URI-change, and external-modification state on DocumentManager.
struct DocumentInternal final {
  static void SetPinnedObserver(DocumentManager& documents,
      std::function<void(std::string_view uri, bool pinned)> observer);
  static void SetUriChangedObserver(DocumentManager& documents,
      std::function<void(std::string_view old_uri, std::string_view new_uri)> observer);
  static void SetExternalChangeState(DocumentManager& documents, std::string_view uri,
      bool has_external_change, bool external_deleted);
  static bool MatchesLastKnownDiskText(const DocumentManager& documents, std::string_view uri,
      std::string_view disk_text);
};

/// Internal relative cycling direction for editor groups and tabs.
enum class EditorCycleDirection : std::uint8_t {
  Previous = 0,
  Next = 1,
};

/// Friend bridge exposing internal DockTree access and editor-group synchronization on WorkbenchController.
struct WorkbenchInternal final {
  static void BindDocuments(WorkbenchController& controller, std::shared_ptr<DocumentManager> documents,
      std::function<void(std::size_t group_count)> on_group_count_changed = {});
  static DockTree EditorLayoutTree(const WorkbenchController& controller);
  static bool ApplyEditorDockTree(WorkbenchController& controller, DockTree proposed);
  static void SyncTabPinnedOrder(WorkbenchController& controller);
  static bool FocusAdjacentEditorGroup(WorkbenchController& controller, EditorCycleDirection direction);
  static bool ActivateAdjacentEditorTab(WorkbenchController& controller, EditorCycleDirection direction);
  static bool MoveEditorTabToAdjacentGroup(WorkbenchController& controller, std::string_view tab_id,
      EditorCycleDirection direction);
  static std::size_t CloseOtherTabsInGroup(WorkbenchController& controller, std::string_view keep_tab_id);
  static std::size_t CloseTabsToRightInGroup(WorkbenchController& controller, std::string_view anchor_tab_id);
  static std::size_t CloseSavedTabsInGroup(WorkbenchController& controller, std::size_t group_index);
  /// Split-aware calculators returning only document URIs that would lose their LAST open tab.
  static std::vector<std::string> CollectClosingUrisForTab(const WorkbenchController& controller,
      std::string_view tab_id);
  static std::vector<std::string> CollectClosingUrisForOtherTabs(const WorkbenchController& controller,
      std::string_view keep_tab_id);
  static std::vector<std::string> CollectClosingUrisForTabsToRight(const WorkbenchController& controller,
      std::string_view anchor_tab_id);
  static std::vector<std::string> CollectClosingUrisForGroup(const WorkbenchController& controller,
      std::size_t group_index);
  static void OnDocumentOpened(WorkbenchController& controller, std::string_view uri);
  static void OnDocumentActivated(WorkbenchController& controller, std::string_view uri);
  static void OnDocumentClosed(WorkbenchController& controller, std::string_view uri);
  static void OnDocumentUriChanged(WorkbenchController& controller, std::string_view old_uri, std::string_view new_uri);
  static std::optional<EditorLayoutNode> ExportEditorLayoutSession(const WorkbenchController& controller,
      const DocumentManager& documents);
  static void RestoreEditorLayoutSession(WorkbenchController& controller, const DocumentManager& documents,
      const EditorLayoutNode& root);
  static void SetEditorGitDiffStats(WorkbenchController& controller, std::string_view uri, EditorGitDiffStats stats);
  static void ClearEditorGitDiffStats(WorkbenchController& controller, std::string_view uri);
  static EditorGitDiffStats GetEditorGitDiffStats(const WorkbenchController& controller, std::string_view uri);
  static State<std::uint64_t> ObservableGitDiffRevision(const WorkbenchController& controller);
  static std::optional<NavigationLocation> StepNavigateBack(WorkbenchController& controller,
      std::optional<NavigationLocation> current = std::nullopt);
  static std::optional<NavigationLocation> StepNavigateForward(WorkbenchController& controller,
      std::optional<NavigationLocation> current = std::nullopt);
  static void SetNavigationSuppress(WorkbenchController& controller, bool suppress);
  static void SetStatusTextResolver(WorkbenchController& controller,
      std::function<std::string(const StringVariant&)> resolver);
  static void TriggerStatusAction(WorkbenchController& controller);
  static bool UpdatePanelPresentation(PanelRegistry& panels, std::string_view panel_id, StringVariant title,
      std::optional<ImageVariant> icon);
  static bool UpdateViewPresentation(DocumentViewRegistry& views, std::string_view view_id, StringVariant title,
      std::optional<ImageVariant> icon);
  static State<bool> ObservableLeftVisible(const WorkbenchController& controller);
  static State<bool> ObservableRightVisible(const WorkbenchController& controller);
  static State<bool> ObservableBottomVisible(const WorkbenchController& controller);
  static State<std::string> ObservableActiveLeftPanel(const WorkbenchController& controller);
  static State<std::string> ObservableActiveRightPanel(const WorkbenchController& controller);
  static State<std::string> ObservableActiveBottomPanel(const WorkbenchController& controller);
  static State<float> ObservableLeftWidthDp(const WorkbenchController& controller);
  static State<float> ObservableRightWidthDp(const WorkbenchController& controller);
  static State<float> ObservableBottomHeightDp(const WorkbenchController& controller);
  static State<std::uint64_t> ObservableLayoutRevision(const WorkbenchController& controller);
  static State<std::uint64_t> ObservableEditorLayoutRevision(const WorkbenchController& controller);
  static State<bool> ObservableCompactDrawerOpen(const WorkbenchController& controller);
  static State<bool> ObservableCompactBottomSheetOpen(const WorkbenchController& controller);
  static State<bool> ObservableQuickOpenVisible(const WorkbenchController& controller);
  static State<bool> ObservableCommandPaletteVisible(const WorkbenchController& controller);
  static State<TextPosition> ObservableActiveCursor(const WorkbenchController& controller);
  static State<StringVariant> ObservableStatusMessage(const WorkbenchController& controller);
  static State<bool> ObservableStatusIsError(const WorkbenchController& controller);
  static State<StringVariant> ObservableStatusActionLabel(const WorkbenchController& controller);
  static State<std::uint64_t> ObservableViewModeRevision(const WorkbenchController& controller);
  static State<bool> ObservableFindBarVisible(const WorkbenchController& controller);
  static State<bool> ObservableFindBarReplaceMode(const WorkbenchController& controller);
  static State<std::uint64_t> ObservableFindBarFocusRevision(const WorkbenchController& controller);
  static State<bool> ObservableGotoLineVisible(const WorkbenchController& controller);
  static State<SymbolPickerMode> ObservableSymbolPickerMode(const WorkbenchController& controller);
  static State<bool> ObservableRecentPickerVisible(const WorkbenchController& controller);
  static State<std::uint64_t> ObservableNavigationRevision(const WorkbenchController& controller);
  static State<std::string> ObservableRevealExplorerUri(const WorkbenchController& controller);
  static State<std::uint64_t> ObservableRevealExplorerRevision(const WorkbenchController& controller);
  static State<std::vector<OutputLogEntry>> ObservableOutputLogs(const WorkbenchController& controller);
};

/// Friend bridge exposing internal keymap persistence, preset registration, and recorder suppression on CommandRegistry.
struct CommandInternal final {
  static void SetKeymapChangeCallback(CommandRegistry& registry, std::function<void()> callback);
  static void LoadUserBindings(CommandRegistry& registry,
      std::map<std::string, std::vector<KeyBinding>, std::less<>> overrides);
  static void SetShortcutDispatchSuppressed(CommandRegistry& registry, bool suppressed);
  static bool IsShortcutDispatchSuppressed(const CommandRegistry& registry);
  static void RegisterBuiltinKeymapPresets(CommandRegistry& registry);
  /// Collects the single-chord shortcuts currently claimed by DesktopMenuBar for the active command context.
  static std::vector<KeyChord> CollectMenuBarBoundChords(const CommandRegistry& commands, const MenuRegistry& menus);
};

/// Friend bridge exposing internal resource attachment and workspace-scope persistence on SettingsRegistry.
struct SettingsInternal final {
  static void AttachResources(SettingsRegistry& registry, std::shared_ptr<Resources> resources);
  static Task<void> BindWorkspaceFolderAsync(SettingsRegistry& registry, std::shared_ptr<VfsRegistry> vfs,
      std::shared_ptr<VirtualFile> workspace_root, std::string config_dir_name);
  static Task<void> ReloadWorkspaceSettingsAsync(SettingsRegistry& registry);
  static std::string WorkspaceSettingsUri(const SettingsRegistry& registry);
};

/// Effective per-file editor formatting settings merging SettingsRegistry (User/Workspace) with `.editorconfig`.
struct EffectiveEditorFormatPolicy final {
  std::int64_t tab_size = 2;
  bool insert_spaces = true;
  bool trim_trailing_whitespace = false;
  bool insert_final_newline = false;
  std::optional<LineEnding> line_ending;
  bool from_editorconfig = false;

  bool operator==(const EffectiveEditorFormatPolicy&) const = default;
};

/// Active Call Hierarchy traversal direction displayed by `CallHierarchyPanelView`.
enum class CallHierarchyDirection : std::uint8_t {
  Incoming = 0,
  Outgoing = 1,
};

/// Observable root session state powering the on-demand Right-zone Call Hierarchy panel.
struct CallHierarchySessionState final {
  std::uint64_t revision = 0;
  std::vector<sdk::CallHierarchyItem> roots;
  CallHierarchyDirection direction = CallHierarchyDirection::Incoming;

  bool operator==(const CallHierarchySessionState&) const = default;
};

/// Cross-module imperative terminal action delivered to the lazy-mounted `TerminalPanelView`.
enum class TerminalActionKind : std::uint8_t {
  None = 0,
  NewInDirectory,
  SendText,
};

struct TerminalActionRequest final {
  std::uint64_t revision = 0;
  TerminalActionKind kind = TerminalActionKind::None;
  std::string directory_path;
  std::string text;
  bool execute = true;

  bool operator==(const TerminalActionRequest&) const = default;
};

struct DetectedTerminalFileLink final {
  std::size_t start = 0;
  std::size_t length = 0;
  std::string uri;
  std::uint32_t line0 = 0;
  std::uint32_t col0 = 0;

  bool operator==(const DetectedTerminalFileLink&) const = default;
};

/// Resolves clickable `file:line:col`, `file(line,col)`, or existing workspace file paths in a terminal line.
std::optional<DetectedTerminalFileLink> DetectTerminalFileLinkInLine(std::string_view line, std::size_t byte_offset,
    std::string_view tab_cwd, std::string_view workspace_dir);

/// Active remote Git transfer category reported to the UI chrome.
enum class GitTransferKind : std::uint8_t {
  None = 0,
  Fetch,
  Pull,
  Push,
};

/// Live transfer indicator observed by the Status Bar and Source Control toolbar.
struct GitTransferStatus final {
  bool active = false;
  GitTransferKind kind = GitTransferKind::None;
  bool authenticating = false;
  std::size_t completed = 0;
  std::size_t total = 0;

  bool operator==(const GitTransferStatus&) const = default;
};

/// Interactive HTTP/HTTPS credential prompt issued when system credentials are unavailable or rejected.
struct GitAuthPrompt final {
  std::string endpoint;
  std::string suggested_username;
  bool rejected = false;
};

/// Ephemeral credentials returned by the modal authentication dialog (never persisted on disk).
struct GitAuthCredentials final {
  std::string username;
  std::string password;
};

/// Callback registered by the UI host to display the Git credentials dialog for an active transfer.
using GitAuthChallenger = std::function<void(
    GitAuthPrompt prompt, std::function<void(std::optional<GitAuthCredentials>)> answer)>;

/// Parsed 2-way or diff3 Git merge conflict marker block (`<<<<<<<` / optional `|||||||` / `=======` / `>>>>>>>`).
struct GitConflictBlock final {
  std::uint32_t start_line = 0;
  std::uint32_t base_line = 0;
  std::uint32_t separator_line = 0;
  std::uint32_t end_line = 0;
  bool has_base = false;
  std::string current_label;
  std::string incoming_label;

  bool operator==(const GitConflictBlock&) const = default;
};

/// Side choice applied to one parsed `GitConflictBlock` in the editor.
enum class GitConflictChoice : std::uint8_t {
  Current = 0,
  Incoming,
  Both,
};

/// Friend bridge exposing internal Git transfer observation, interactive auth challenger, and conflict parsing.
struct GitInternal final {
  static void SetAuthChallenger(IdeGitService& git, GitAuthChallenger challenger);
  static GitTransferStatus TransferStatus(const IdeGitService& git);
  static State<GitTransferStatus> ObservableTransferStatus(const IdeGitService& git);
  static std::vector<GitConflictBlock> ParseConflictBlocks(std::string_view text);
  static std::optional<sdk::TextEdit> BuildConflictResolutionEdit(std::string_view text,
      const GitConflictBlock& block, GitConflictChoice choice);
};

/// Friend bridge exposing internal UI plumbing on IdeRuntime without polluting `<huxerui/ide/app.h>`.
struct RuntimeInternal final {
  static std::optional<DiffSessionRequest> FindDiffSession(const IdeRuntime& runtime, std::string_view uri);
  static std::optional<TextPosition> ConsumePendingNavigation(IdeRuntime& runtime, std::string_view uri);
  static State<SettingsCategoryRequest> ObservableSettingsCategoryRequest(const IdeRuntime& runtime);
  static SettingsCategoryRequest GetSettingsCategoryRequest(const IdeRuntime& runtime);
  static void SetActiveEditorHooks(IdeRuntime& runtime, ActiveEditorHooks hooks);
  static void ClearActiveEditorHooks(IdeRuntime& runtime, std::string_view pane_id_or_uri);
  static std::optional<ActiveEditorHooks> GetActiveEditorHooks(const IdeRuntime& runtime);
  static std::optional<std::string> ReadLiveEditorText(const IdeRuntime& runtime, std::string_view uri);
  static std::optional<TaskScope> AppTaskScope(const IdeRuntime& runtime);
  static bool InsertTextIntoActiveEditor(IdeRuntime& runtime, std::string_view text);
  static bool UndoActiveEditor(IdeRuntime& runtime);
  static bool RedoActiveEditor(IdeRuntime& runtime);

  /// Pure helper computing minimal non-overlapping UTF-16 `sdk::TextEdit`s for save-time cleanup.
  static std::vector<sdk::TextEdit> ComputeSaveCleanupEdits(std::string_view text, LineEnding eol,
      bool trim_trailing_whitespace, bool insert_final_newline);
  /// Applies UTF-16 `sdk::TextEdit`s onto a UTF-8 buffer without side effects.
  static std::string ApplyTextEditsToUtf8(std::string_view source, const std::vector<sdk::TextEdit>& edits);

  /// Interactive UI presenters registered by `AdaptiveWorkbenchRoot` (null in headless mode).
  using DirtyClosePresenter =
      std::function<void(std::vector<std::shared_ptr<DocumentModel>> dirty_docs, std::function<void()> on_proceed)>;
  using SaveUntitledPresenter = std::function<void(std::string uri, std::function<void(bool saved)> on_done)>;
  using WorkspaceEditPreviewPresenter = std::function<void(WorkspaceEditPreview preview,
      std::vector<sdk::FileTextEdits> edits, std::string description,
      std::function<void(std::size_t modified_files)> on_applied)>;
  using WorkspaceEditUndoConflictPresenter =
      std::function<void(std::string conflict_summary, std::function<void()> on_force_undo)>;
  using RunConfigEditorPresenter = std::function<void(std::string initial_config_id)>;
  using NewProjectWizardPresenter = std::function<void()>;

  static void SetInteractivePresenters(IdeRuntime& runtime, DirtyClosePresenter dirty_close,
      SaveUntitledPresenter save_untitled, WorkspaceEditPreviewPresenter workspace_edit_preview,
      WorkspaceEditUndoConflictPresenter workspace_edit_undo_conflict,
      RunConfigEditorPresenter run_config_editor = {},
      NewProjectWizardPresenter new_project_wizard = {});
  static void ClearInteractivePresenters(IdeRuntime& runtime);

  static void RequestOpenRunConfigEditor(IdeRuntime& runtime, std::string initial_config_id = {});
  static void RequestOpenNewProjectWizard(IdeRuntime& runtime);

  static void RequestCloseGuard(IdeRuntime& runtime, std::vector<std::string> closing_uris,
      std::function<void()> on_proceed);
  static void RequestCloseTab(IdeRuntime& runtime, std::string_view tab_id);
  static void RequestCloseOtherTabs(IdeRuntime& runtime, std::string_view keep_tab_id);
  static void RequestCloseTabsToRight(IdeRuntime& runtime, std::string_view anchor_tab_id);
  static void RequestCloseEditorGroup(IdeRuntime& runtime, std::size_t group_index);
  static void RequestCloseAllTabs(IdeRuntime& runtime);
  static void RequestWorkspaceSwitchGuard(IdeRuntime& runtime, std::function<void()> on_proceed);
  static void RequestSaveDocumentInteractive(IdeRuntime& runtime, std::string uri,
      std::function<void(bool saved)> on_done = {});
  static void RequestSaveAllInteractive(IdeRuntime& runtime, std::function<void(bool all_saved)> on_done = {});
  static void RequestApplyWorkspaceEditsInteractive(IdeRuntime& runtime, std::vector<sdk::FileTextEdits> edits,
      std::string title, std::function<void(std::size_t modified_files)> on_applied = {});
  static void RequestUndoWorkspaceEditInteractive(IdeRuntime& runtime);
  static void HandleWindowLifecycleInactive(IdeRuntime& runtime);
  static Task<void> ReloadCleanOpenDocumentsAsync(IdeRuntime& runtime);
  static EffectiveEditorFormatPolicy EffectiveFormatPolicyForUri(const IdeRuntime& runtime, std::string_view uri);
  static State<std::uint64_t> ObservableEditorConfigRevision(const IdeRuntime& runtime);
  static void BumpEditorConfigRevision(IdeRuntime& runtime);

  static void ShowCallHierarchy(IdeRuntime& runtime, std::vector<sdk::CallHierarchyItem> roots,
      CallHierarchyDirection direction = CallHierarchyDirection::Incoming);
  static void SetCallHierarchyDirection(IdeRuntime& runtime, CallHierarchyDirection direction);
  static void ClearCallHierarchy(IdeRuntime& runtime);
  static State<CallHierarchySessionState> ObservableCallHierarchy(const IdeRuntime& runtime);

  static void RequestOpenTerminalInDirectory(IdeRuntime& runtime, std::string directory_path = {});
  static void RequestSendTextToTerminal(IdeRuntime& runtime, std::string text, bool execute = true);
  static State<TerminalActionRequest> ObservableTerminalActionRequest(const IdeRuntime& runtime);

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
  static std::shared_ptr<CachedEditorDocument> GetOrCreateEditorEntry(IdeRuntime& runtime,
      const std::shared_ptr<DocumentModel>& doc);
  /// Checks out a `CodeEditor::Document` for `pane_id`. The first mounted pane claims the cached
  /// document directly; concurrent split panes on the same URI receive an independent synced copy.
  static huxerui::codeeditor::Document CheckoutEditorDocument(IdeRuntime& runtime,
      const std::shared_ptr<DocumentModel>& doc, std::string_view pane_id, bool& out_is_primary);
  /// Releases `pane_id` on unmount, promoting a surviving secondary pane to primary when present.
  static void ReleaseEditorDocument(IdeRuntime& runtime, std::string_view uri, std::string_view pane_id);
  /// Updates a secondary pane's stored buffer handle after a full-document disk reload.
  static void UpdatePaneEditorDocument(IdeRuntime& runtime, std::string_view uri, std::string_view pane_id,
      huxerui::codeeditor::Document reloaded_doc);
  static void FinishLargeFileLoad(IdeRuntime& runtime, std::string_view uri, huxerui::codeeditor::Document loaded_doc);
  static std::shared_ptr<const huxerui::codeeditor::EditorKeyMap> SharedKeyMap(
      EditorKeymapStyle style = EditorKeymapStyle::JetBrains);
#endif
};

} // namespace huxerui::ide::detail
