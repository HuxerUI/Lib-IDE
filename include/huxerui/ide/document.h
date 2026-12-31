#pragma once

/// @file
/// @brief Open document model, `LargeFilePolicy`, atomic save management, `DocumentEventBus`, and `SyntaxRegistry`.
///
/// Coordinates every open file or draft across code editors, custom document views, language
/// providers, and session persistence. Files exceeding `LargeFilePolicy` automatically enter
/// large-file mode so huge memory-mapped files avoid redundant string copies and heavy semantic
/// synchronization.
///
/// @see huxerui/ide/vfs.h
/// @see huxerui/ide/types.h
/// @see huxerui/ide/workbench.h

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

/// @brief Dominant line-ending convention detected or selected for a text document.
enum class LineEnding : std::uint8_t {
  /// Unix line feed (`\n`).
  Lf = 0,
  /// Windows carriage return + line feed (`\r\n`).
  Crlf = 1,
  /// Legacy carriage return (`\r`).
  Cr = 2,
};

/// @brief Thresholds governing automatic large-file mode for huge files.
///
/// When a file exceeds either threshold, `DocumentModel::is_large_file` becomes `true`:
/// initial full-buffer loading is bypassed for mmap-capable local files, and language providers
/// skip heavy semantic synchronization to preserve billion-line editing responsiveness.
struct LargeFilePolicy {
  /// Byte size threshold above which large-file mode activates (default `4 MiB`).
  std::uint64_t max_bytes = 4ull * 1024ull * 1024ull;
  /// Logical line count threshold above which large-file mode activates (default `100,000` lines).
  std::uint64_t max_lines = 100'000ull;

  bool operator==(const LargeFilePolicy&) const = default;
};

/// @brief Lifecycle and text mutation event category dispatched on `DocumentEventBus`.
enum class DocumentEventKind : std::uint8_t {
  /// A document was opened or created in `DocumentManager`.
  DidOpen = 0,
  /// Document contents were edited and its version incremented.
  DidChange,
  /// Document contents were persisted successfully to storage.
  DidSave,
  /// A document was closed and removed from `DocumentManager`.
  DidClose,
  /// The active workbench editor tab switched to this document.
  DidActivate,
};

/// @brief Event payload delivered to `DocumentEventBus` subscribers on the application UI thread.
struct DocumentEvent {
  /// Event kind (`DidOpen`, `DidChange`, `DidSave`, `DidClose`, `DidActivate`).
  DocumentEventKind kind = DocumentEventKind::DidChange;
  /// Canonical `VirtualFile` URI of the affected document.
  std::string uri;
  /// Monotonic document edit version after this event.
  std::uint64_t version = 0;
  /// Canonical lowercase language identifier of the document.
  std::string language_id;
  /// Ordered incremental edits for `DidChange` events (empty for lifecycle events).
  std::vector<DocumentChange> changes;
  /// `true` when the document is in large-file mode (providers should bypass heavy semantic sync).
  bool is_large_file = false;
  /// `true` for synthetic non-file custom view tabs opened via `OpenSyntheticDocument()`.
  bool is_synthetic = false;
  /// Optional identifier of the view/pane originating this mutation to prevent mirror echo loops.
  std::string origin_view_id;
};

/// @brief UI-thread event bus broadcasting open document lifecycle transitions and incremental edits.
///
/// Safe for listener unsubscription during dispatch (iterates a snapshot) and guards against
/// synchronous reentrant `DidChange` feedback loops via an internal reentrancy depth limit.
class DocumentEventBus final {
public:
  /// @brief Constructs an empty event bus.
  DocumentEventBus();
  DocumentEventBus(const DocumentEventBus&) = delete;
  DocumentEventBus& operator=(const DocumentEventBus&) = delete;
  ~DocumentEventBus();

  /// @brief Registers a listener invoked synchronously on the UI thread for every published `DocumentEvent`.
  /// @param listener Callback receiving each dispatched `DocumentEvent`.
  /// @return Move-only `IdeSubscription` controlling the lifetime of `listener`.
  IdeSubscription Subscribe(std::function<void(const DocumentEvent&)> listener);

  /// @brief Dispatches `event` to all currently subscribed listeners.
  /// @param event Event payload to deliver.
  /// @return `true` if delivered, or `false` if suppressed due to exceeding the maximum reentrancy depth.
  bool Publish(const DocumentEvent& event);

  /// @brief Returns the number of currently active subscribers.
  /// @return Active listener count.
  std::size_t SubscriberCount() const noexcept;

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

/// @brief Authoritative state and metadata of an open document managed by `DocumentManager`.
struct DocumentModel {
  /// Canonical `VirtualFile` URI acting as the unique key in `DocumentManager`.
  std::string uri;
  /// User-facing tab title (basename or `Untitled-1`).
  std::string display_name;
  /// Detected or explicitly assigned lowercase language identifier (`"cpp"`, `"cmake"`, `"markdown"`, etc.).
  std::string language_id = "plaintext";
  /// Backing `VirtualFile` handle (`nullptr` only for pure synthetic non-file documents such as `diff://`).
  std::shared_ptr<VirtualFile> file;
  /// Monotonic edit revision counter (starts at `1`).
  std::uint64_t version = 1;
  /// Revision counter last persisted to storage (document is dirty iff `version != saved_version`).
  std::uint64_t saved_version = 1;
  /// `true` when byte size or line count exceeds `LargeFilePolicy`.
  bool is_large_file = false;
  /// `true` when the backing `VirtualFile` is read-only or the tab is locked against editing.
  bool is_read_only = false;
  /// `true` for unsaved `memory://` scratch drafts not yet saved to a persistent URI.
  bool is_untitled = false;
  /// `true` for synthetic non-file custom view tabs (such as Diff, Settings, or plugin views).
  bool is_synthetic = false;
  /// `true` when the tab is pinned to the leading tab group.
  bool is_pinned = false;
  /// `true` when the backing file changed on disk while this document had unsaved edits.
  bool has_external_change = false;
  /// `true` when the backing file was deleted from disk while this document remained open.
  bool external_deleted = false;
  /// Detected or selected line-ending style.
  LineEnding line_ending = LineEnding::Lf;
  /// Observed file size in bytes at load or last save.
  std::uint64_t byte_size = 0;
  /// Cached UTF-8 text snapshot for initial load and custom views (empty when lazy-mapped huge file).
  std::string text;
  /// Last tracked cursor coordinate (zero-based logical line and UTF-16 column).
  TextPosition cursor;
  /// Last tracked vertical scroll offset in logical dp.
  float scroll_y = 0.0F;

  /// @brief Reports whether the document has unsaved edits.
  /// @return `true` when `version != saved_version`.
  bool IsDirty() const noexcept { return version != saved_version; }
};

/// @brief Lightweight value summary emitted to reactive tab bars and status bars without copying document text.
struct DocumentTabSummary {
  /// Canonical document URI.
  std::string uri;
  /// Display tab title.
  std::string display_name;
  /// Canonical lowercase language identifier.
  std::string language_id;
  /// `true` when the document has unsaved modifications.
  bool is_dirty = false;
  /// `true` when editing is disabled on this document.
  bool is_read_only = false;
  /// `true` when large-file mode is active.
  bool is_large_file = false;
  /// `true` for synthetic non-file custom view tabs (such as Diff, Settings, or plugin views).
  bool is_synthetic = false;
  /// `true` when the tab is pinned to the leading tab group.
  bool is_pinned = false;
  /// `true` when the backing file changed externally while unsaved edits are present.
  bool has_external_change = false;
  /// `true` when the backing file was deleted on disk.
  bool external_deleted = false;
  /// Active line-ending style.
  LineEnding line_ending = LineEnding::Lf;

  bool operator==(const DocumentTabSummary&) const = default;
};

namespace detail {
struct DocumentInternal;
} // namespace detail

/// @brief Authoritative manager for open documents, language detection, large-file policy, atomic saving, and tab state.
///
/// Publishes all lifecycle and edit events onto `EventBus()` and drives fine-grained UI updates
/// through `ObservableTabs()` and `ObservableActiveUri()`.
class DocumentManager final {
public:
  /// @brief Constructs a document manager backed by `vfs` and governed by `policy`.
  /// @param vfs Shared VFS registry used to resolve URIs and allocate `memory://` drafts.
  /// @param policy Thresholds controlling automatic large-file mode.
  explicit DocumentManager(std::shared_ptr<VfsRegistry> vfs, LargeFilePolicy policy = {});
  DocumentManager(const DocumentManager&) = delete;
  DocumentManager& operator=(const DocumentManager&) = delete;
  ~DocumentManager();

  // Open, Create, Edit, Save, Close

  /// @brief Opens a `VirtualFile` (or focuses it if already open) and publishes `DidOpen` / `DidActivate`.
  ///
  /// Queries `StatAsync()` first so files exceeding `LargeFilePolicy::max_bytes` on mmap-capable
  /// local files bypass full-buffer text reading.
  ///
  /// @param file Resolved `VirtualFile` handle to open.
  /// @return Lazy `Task` resolving to the opened `DocumentModel`, or an `IoError`.
  Task<IoResult<std::shared_ptr<DocumentModel>>> OpenFileAsync(std::shared_ptr<VirtualFile> file);

  /// @brief Resolves a canonical URI through `VfsRegistry` and opens it via `OpenFileAsync()`.
  /// @param uri Target `VirtualFile` URI.
  /// @return Lazy `Task` resolving to the opened `DocumentModel`, or an `IoError`.
  Task<IoResult<std::shared_ptr<DocumentModel>>> OpenUriAsync(std::string uri);

  /// @brief Creates and activates a new in-memory `memory://` scratch draft immediately (0 ms cold start).
  /// @param initial_text Optional initial UTF-8 text content.
  /// @param suggested_name Optional tab filename (auto-generates `Untitled-N` when empty).
  /// @param language_id Optional canonical language identifier (auto-detected from `suggested_name` when empty).
  /// @return Newly created and activated `DocumentModel`.
  std::shared_ptr<DocumentModel> CreateDraft(std::string initial_text = {}, std::string suggested_name = {},
      std::string language_id = {});

  /// @brief Opens (or updates and focuses) a synthetic non-file document tab synchronously.
  ///
  /// Used for virtual workbench tabs such as `diff://` sessions and custom preview documents.
  ///
  /// @param uri Canonical synthetic URI (for example `"diff://git/src/main.cpp"`).
  /// @param display_name User-facing tab title (leave empty to inherit the matched `DocumentViewDescriptor::title`).
  /// @param language_id Canonical lowercase language identifier (default `"plaintext"`).
  /// @param read_only Whether editing is disabled on this synthetic document (default `true`).
  /// @return Opened or updated `DocumentModel`.
  std::shared_ptr<DocumentModel> OpenSyntheticDocument(std::string uri, std::string display_name,
      std::string language_id = "plaintext", bool read_only = true);

  /// @brief Records a document mutation, increments `DocumentModel::version`, and publishes `DidChange`.
  ///
  /// Passing `std::nullopt` for `new_text` (used on high-frequency `CodeEditor` keystrokes when
  /// the live editor buffer owns the authoritative text) avoids O(N) string copies while still
  /// updating version, dirty state, and incremental `changes` notifications.
  ///
  /// @param uri Canonical URI of the edited document.
  /// @param new_text Optional updated full UTF-8 text snapshot (`std::nullopt` to skip copying).
  /// @param changes Incremental edit descriptors forwarded to language providers and split previews.
  /// @param origin_view_id Identifier of the originating editor/pane to avoid echo loops.
  /// @return `true` if the open document existed and was updated, `false` otherwise.
  bool UpdateDocumentText(std::string_view uri, std::optional<std::string> new_text,
      std::vector<DocumentChange> changes = {}, std::string origin_view_id = {});

  /// @brief Updates the tracked cursor coordinate and vertical scroll position for an open document.
  /// @param uri Canonical document URI.
  /// @param cursor Latest zero-based line / UTF-16 column cursor position.
  /// @param scroll_y Latest vertical scroll offset in logical dp.
  void UpdateCursor(std::string_view uri, TextPosition cursor, float scroll_y = 0.0F);

  /// @brief Marks an open document clean at its current version (for example when Undo reaches saved state).
  /// @param uri Canonical document URI.
  void MarkClean(std::string_view uri);

  /// @brief Pins or unpins an open tab, keeping pinned tabs grouped at the start of the tab strip.
  /// @param uri Canonical document URI.
  /// @param pinned `true` to pin the tab, `false` to unpin it.
  /// @return `true` if the document was open and updated, `false` otherwise.
  bool SetPinned(std::string_view uri, bool pinned);

  /// @brief Updates the active line-ending convention for an open document, normalizing cached text and marking dirty.
  /// @param uri Canonical document URI.
  /// @param ending Target `LineEnding` style (`Lf`, `Crlf`, or `Cr`).
  void SetLineEnding(std::string_view uri, LineEnding ending);

  /// @brief Rebinds an open document after its underlying file was renamed on disk.
  /// @param old_uri Previous canonical document URI.
  /// @param new_file Renamed `VirtualFile` handle.
  /// @return `true` if a matching open document was rebound, `false` otherwise.
  bool NotifyFileRenamed(std::string_view old_uri, std::shared_ptr<VirtualFile> new_file);

  /// @brief Reloads an open file-backed document from storage if its contents changed externally.
  ///
  /// When `force` is `false`, documents with unsaved edits (`DocumentModel::IsDirty()`), synthetic
  /// views, untitled drafts, and large-file documents are left untouched and resolve to `false`.
  /// When disk text differs from the open snapshot, updates `DocumentModel::text`, keeps the
  /// document clean (`saved_version == version`), and publishes a full-document `DidChange` event
  /// so mounted editors and language providers synchronize automatically.
  ///
  /// @param uri Canonical URI of the open document to check and reload.
  /// @param force When `true`, overwrites unsaved in-memory edits with the current storage contents.
  /// @return Lazy `Task` resolving to `true` if content changed and was reloaded, `false` if skipped
  ///         or unchanged, or an `IoError` when reading storage fails.
  Task<IoResult<bool>> ReloadFromDiskAsync(std::string uri, bool force = false);

  /// @brief Persists an open document asynchronously.
  ///
  /// Uses atomic temp-file replacement for local `file://` targets (preventing mmap `SIGBUS` on
  /// POSIX and `FILE_SHARE_READ` conflicts on Windows) and falls back to `VirtualFile::WriteTextAsync()`
  /// for scoped grants (`ref://`) and virtual backends (`memory://`).
  ///
  /// @param uri Canonical URI of the open document to save.
  /// @param text_override Optional live UTF-8 buffer snapshot overriding `DocumentModel::text`.
  /// @return Lazy `Task` resolving to success or an `IoError` (`IoErrorCode::NotFound` if not open).
  Task<IoResult<void>> SaveAsync(std::string uri, std::optional<std::string> text_override = std::nullopt);

  /// @brief Saves an open document (such as an untitled draft) to a new `VirtualFile` and rebinds its URI.
  /// @param source_uri Canonical URI of the existing open document.
  /// @param destination Target `VirtualFile` handle to write into.
  /// @param text_override Optional live UTF-8 buffer snapshot overriding `DocumentModel::text`.
  /// @return Lazy `Task` resolving to the rebound `DocumentModel`, or an `IoError`.
  Task<IoResult<std::shared_ptr<DocumentModel>>> SaveAsAsync(std::string source_uri,
      std::shared_ptr<VirtualFile> destination, std::optional<std::string> text_override = std::nullopt);

  /// @brief Closes an open document across all editor groups, publishes `DidClose`, and activates a neighbor if needed.
  ///
  /// To close only a single tab instance in a split group while keeping other split views of the same document open,
  /// use `WorkbenchController::CloseEditorTab()`.
  ///
  /// @param uri Canonical URI of the document to close.
  /// @return `true` if the document was open and closed, `false` otherwise.
  bool Close(std::string_view uri);

  /// @brief Closes all unpinned open tabs except `keep_uri`.
  /// @param keep_uri Canonical URI of the tab to keep open.
  /// @return Number of closed documents.
  std::size_t CloseOthers(std::string_view keep_uri);

  /// @brief Closes all unpinned open tabs positioned to the right of `anchor_uri`.
  /// @param anchor_uri Canonical URI of the anchor tab.
  /// @return Number of closed documents.
  std::size_t CloseToRight(std::string_view anchor_uri);

  /// @brief Closes all clean (non-dirty), unpinned open tabs.
  /// @return Number of closed documents.
  std::size_t CloseSaved();

  /// @brief Closes all open tabs.
  /// @param include_pinned When `false`, pinned tabs remain open.
  /// @return Number of closed documents.
  std::size_t CloseAll(bool include_pinned = true);

  /// @brief Reports whether a recently closed non-synthetic file tab can be reopened.
  /// @return `true` when the closed-tab history stack is non-empty.
  bool CanReopenClosedTab() const;

  /// @brief Reopens the most recently closed persistent file tab asynchronously.
  /// @return Lazy `Task` resolving to the reopened `DocumentModel`, or `IoErrorCode::NotFound` if history is empty.
  Task<IoResult<std::shared_ptr<DocumentModel>>> ReopenLastClosedAsync();

  // Queries, Active Tab, and Observables

  /// @brief Looks up an open `DocumentModel` by canonical URI.
  /// @param uri Canonical or raw document URI.
  /// @return Shared pointer to the open `DocumentModel`, or `nullptr` if not open.
  std::shared_ptr<DocumentModel> Find(std::string_view uri) const;

  /// @brief Returns all currently open documents in tab order.
  /// @return Snapshot vector of open `DocumentModel` handles.
  std::vector<std::shared_ptr<DocumentModel>> OpenDocuments() const;

  /// @brief Reports whether any open editable non-synthetic document has unsaved edits.
  /// @return `true` if at least one dirty document is open.
  bool HasDirtyDocuments() const;

  /// @brief Returns all open editable non-synthetic documents that currently have unsaved edits.
  /// @return Ordered snapshot of dirty `DocumentModel` handles.
  std::vector<std::shared_ptr<DocumentModel>> DirtyDocuments() const;

  /// @brief Returns the canonical URI of the currently active editor tab, or empty when no tab is open.
  /// @return Canonical active document URI string.
  std::string ActiveUri() const;

  /// @brief Activates an already open document tab and publishes `DocumentEventKind::DidActivate`.
  /// @param uri Canonical URI of the open document to focus.
  /// @return `true` if the document is open (whether newly activated or already active), `false` otherwise.
  bool SetActive(std::string_view uri);

  /// @brief Returns the configured `LargeFilePolicy`.
  /// @return Immutable reference to the active policy thresholds.
  const LargeFilePolicy& Policy() const noexcept;

  /// @brief Returns the shared UI-thread `DocumentEventBus`.
  /// @return Reference to the bus publishing all document lifecycle and edit events.
  DocumentEventBus& EventBus() noexcept;

  /// @brief Returns the fine-grained observable tab summary list for tab-bar UI recomposition.
  /// @return Observable `State<std::vector<DocumentTabSummary>>`.
  State<std::vector<DocumentTabSummary>> ObservableTabs() const;

  /// @brief Returns the fine-grained observable active document URI.
  /// @return Observable `State<std::string>` (empty string when no document is open).
  State<std::string> ObservableActiveUri() const;

  // Extensible File/Language Associations & Static Utilities

  /// @brief Registers a custom file extension -> canonical language identifier mapping on this manager.
  ///
  /// Leading dots and ASCII case are normalized automatically (for example `".wgsl"` or `"WGSL"` -> `"wgsl"`).
  /// Registered associations take precedence over built-in heuristics in `DetectLanguageForPath()`.
  ///
  /// @param extension File extension with or without a leading dot.
  /// @param language_id Canonical lowercase language identifier (for example `"wgsl"`, `"zig"`).
  void RegisterFileExtension(std::string extension, std::string language_id);

  /// @brief Registers a custom exact filename (case-insensitive) -> canonical language identifier mapping.
  ///
  /// Useful for extensionless build or config filenames such as `"Justfile"` or `"BUILD"`.
  ///
  /// @param filename Basename to match case-insensitively.
  /// @param language_id Canonical lowercase language identifier.
  void RegisterFileName(std::string filename, std::string language_id);

  /// @brief Resolves a canonical lowercase language identifier for `name_or_uri`, consulting custom
  ///        associations registered on this manager before falling back to `DetectLanguageId()`.
  /// @param name_or_uri Basename, filesystem path, or URI.
  /// @return Canonical lowercase language identifier (falls back to `"plaintext"`).
  std::string DetectLanguageForPath(std::string_view name_or_uri) const;

  /// @brief Infers a canonical lowercase language identifier from a filename, path, or URI using built-in rules.
  ///
  /// Recognizes well-known filenames (`CMakeLists.txt`, `Makefile`, `Dockerfile`) as well as
  /// standard source extensions (`cpp`, `h`, `md`, `json`, `py`, `rs`, `ts`, etc.).
  ///
  /// @param name_or_uri Basename, filesystem path, or URI.
  /// @return Canonical lowercase language identifier (falls back to `"plaintext"`).
  static std::string DetectLanguageId(std::string_view name_or_uri);

  /// @brief Detects the dominant line-ending convention from a sample text prefix.
  /// @param sample Prefix of UTF-8 file text.
  /// @return Detected `LineEnding` (`LineEnding::Lf` when no line breaks are present).
  static LineEnding DetectLineEnding(std::string_view sample) noexcept;

  /// @brief Returns the short status-bar display label for a `LineEnding` value.
  /// @param ending Line ending enum value.
  /// @return `"LF"`, `"CRLF"`, or `"CR"`.
  static std::string_view LineEndingLabel(LineEnding ending) noexcept;

private:
  friend struct detail::DocumentInternal;
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

/// @brief Thread-safe registry storing SweetLine syntax grammar JSON definitions by canonical language ID.
///
/// Host applications and language plugins register bundled or external syntax grammars
/// through this registry without exposing SweetLine headers in `Lib-IDE`'s public ABI.
///
/// @code{.cpp}
/// runtime->Syntaxes()->RegisterGrammarJson("cpp", cpp_grammar_json);
/// runtime->Syntaxes()->RegisterAlias("cxx", "cpp");
/// @endcode
class SyntaxRegistry final {
public:
  /// @brief Constructs an empty syntax grammar registry.
  SyntaxRegistry();
  SyntaxRegistry(const SyntaxRegistry&) = delete;
  SyntaxRegistry& operator=(const SyntaxRegistry&) = delete;
  ~SyntaxRegistry();

  /// @brief Registers or replaces the SweetLine JSON grammar for a canonical language identifier.
  /// @param language_id Canonical lowercase language identifier (for example `"cpp"`, `"markdown"`).
  /// @param grammar_json Complete UTF-8 SweetLine syntax grammar JSON document.
  void RegisterGrammarJson(std::string language_id, std::string grammar_json);

  /// @brief Registers an alias language identifier forwarding to an existing target grammar.
  /// @param alias_id Alias language identifier (for example `"json"` or `"cxx"`).
  /// @param target_language_id Canonical language identifier registered via `RegisterGrammarJson()`.
  void RegisterAlias(std::string alias_id, std::string target_language_id);

  /// @brief Looks up the SweetLine JSON grammar for `language_id`, resolving aliases automatically.
  /// @param language_id Canonical or aliased language identifier (matched case-insensitively).
  /// @return Grammar JSON string, or `std::nullopt` when no grammar is registered.
  std::optional<std::string> GrammarJson(std::string_view language_id) const;

  /// @brief Returns all registered canonical language identifiers in sorted lexicographical order.
  /// @return Sorted list of canonical language identifiers.
  std::vector<std::string> RegisteredLanguages() const;

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

} // namespace huxerui::ide
