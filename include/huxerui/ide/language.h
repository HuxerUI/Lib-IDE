#pragma once

/// @file
/// @brief Domain-agnostic language intelligence manager and generic stdio LSP adapter.
///
/// Orchestrates `sdk::LanguageProvider` implementations (both built-in stdio LSP servers such as
/// `clice`, `clangd`, `jdtls`, `rust-analyzer`, or `pyright` and external `Lib-PluginKit` plugins).
/// Supports exclusive `ProviderRole::Primary` replacement (suppressing lower-priority primaries
/// without spawning them), parallel `ProviderRole::Supplement` overlays, per-provider bucketed
/// diagnostics, `DocumentEventBus` incremental synchronization, `ProjectManager` compile-environment
/// propagation, and cross-file workspace edit application.
///
/// @see huxerui/ide/contracts.h
/// @see huxerui/ide/document.h
/// @see huxerui/ide/project.h

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <huxerui/ide/contracts.h>
#include <huxerui/ide/document.h>
#include <huxerui/ide/subscription.h>
#include <huxerui/ide/types.h>
#include <huxerui/ide/vfs.h>
#include <huxerui/ide/workspace.h>
#include <huxerui/state.h>
#include <huxerui/task.h>

namespace huxerui::ide {

class DocumentViewRegistry;

namespace detail {
struct LanguageInternal;
}

// Executable Discovery & Generic Stdio LSP Server Configuration

/// @brief Resolves an executable basename on `PATH` or verifies an explicit executable file path.
/// @param executable_or_path Bare program name (for example `"clice"`, `"clangd"`) or filesystem path.
/// @return Resolved local filesystem path when found and executable, or `std::nullopt`.
std::optional<std::string> FindExecutableOnPath(std::string_view executable_or_path);

/// @brief Configuration describing an external stdio Language Server Protocol (LSP 3.17) server.
///
/// Consumed by `LspLanguageAdapter` to drive any standard stdio LSP server (`clice`, `clangd`,
/// `jdtls`, `rust-analyzer`, `pyright`, `typescript-language-server`, etc.) with zero hardcoded
/// server logic inside `Lib-IDE`.
struct LspServerConfig {
  /// Stable unique provider identifier (for example `"lsp.clice"`, `"lsp.clangd"`).
  std::string provider_id;
  /// User-facing server display name shown in status and diagnostics UI.
  std::string display_name;
  /// Default executable basename on `PATH` or explicit filesystem path.
  std::string executable;
  /// Default command-line arguments passed when launching the server (for example `{"--mode=pipe"}`).
  std::vector<std::string> base_arguments;
  /// Optional callback returning a dynamic executable override (for example read from `SettingsRegistry`).
  std::function<std::string()> resolve_executable;
  /// Optional callback producing launch arguments for a synchronized `LanguageWorkspaceEnv`.
  std::function<std::vector<std::string>(const sdk::LanguageWorkspaceEnv&)> resolve_arguments;
  /// Optional callback producing a JSON object string for `initializationOptions` from a synchronized `LanguageWorkspaceEnv`.
  std::function<std::string(const sdk::LanguageWorkspaceEnv&)> resolve_initialization_options;
  /// Optional static JSON object string sent as `initializationOptions` when `resolve_initialization_options` is unset or empty.
  std::string initialization_options_json;
  /// Optional async launch resolver (used for plugin-contributed `sdk::LspServerProvider`s).
  /// When set, invoked inside `SubscribeEventsAsync()` to obtain executable, arguments,
  /// `initializationOptions`, environment overrides, and timeout for the workspace environment.
  std::function<Task<std::optional<sdk::LspLaunchSpec>>(const sdk::LanguageWorkspaceEnv&)>
      resolve_launch_spec_async;
  /// Default completion trigger characters merged with server-advertised `triggerCharacters`.
  std::vector<std::string> trigger_characters = {"."};
  /// Per-request JSON-RPC timeout in milliseconds (default `10000`).
  std::int64_t request_timeout_ms = 10000;
  /// Optional callback receiving server stderr and `window/logMessage` lines for Output-panel logging.
  std::function<void(std::string_view line, bool is_error)> log_callback;
};

/// @brief Generic stdio LSP 3.17 client implementing `sdk::LanguageProvider`.
///
/// Communicates with any standard stdio LSP server using `Content-Length`-framed JSON-RPC 2.0 over
/// `HuxerUI::Process`. Handles incremental document synchronization, push/pull diagnostics,
/// `$/progress`, completion, hover, definition, references, rename, document symbols, code actions,
/// inlay hints, and clean shutdown/restart. Safely reports unavailable on platforms without local
/// subprocess support (iOS and WebAssembly).
class LspLanguageAdapter final : public sdk::LanguageProvider {
public:
  /// @brief Constructs a lazy LSP adapter; the child process starts only on first `SubscribeEventsAsync()`.
  /// @param config Server executable, arguments, timeout, and optional logging hooks.
  /// @param task_scope Optional UI-thread `TaskScope` used to marshal push notifications (auto-supplied by `LanguageManager`).
  explicit LspLanguageAdapter(LspServerConfig config, std::optional<TaskScope> task_scope = std::nullopt);
  LspLanguageAdapter(const LspLanguageAdapter&) = delete;
  LspLanguageAdapter& operator=(const LspLanguageAdapter&) = delete;
  ~LspLanguageAdapter() override;

  /// @brief Checks whether local subprocess execution is supported and the configured server binary exists.
  /// @return `true` when the server executable can be located on this host.
  bool IsAvailable() const;

  /// @brief Returns completion trigger characters advertised by the server (or configured fallbacks).
  /// @return Vector of single-character UTF-8 trigger strings.
  std::vector<std::string> TriggerCharacters() const;

  /// @brief Returns signature-help trigger and retrigger characters advertised by the server.
  /// @return Vector of single-character UTF-8 trigger strings (for example `{"(", ","}`).
  std::vector<std::string> SignatureTriggerCharacters() const;

  /// @brief Gracefully sends LSP `shutdown`/`exit` and terminates any running server process.
  /// @return Lazy `Task` completing once the transport threads and process have exited.
  Task<void> ShutdownAsync();

  // sdk::LanguageProvider

  Task<sdk::Subscription<>> SubscribeEventsAsync(sdk::LanguageWorkspaceEnv env,
      std::shared_ptr<sdk::DiagnosticSink> sink) override;

  Task<sdk::DocumentSyncResult> DidOpenAsync(std::string uri, std::string language_id, std::uint64_t version,
      std::string text) override;

  Task<sdk::DocumentSyncResult> DidChangeAsync(std::string uri, std::uint64_t version,
      std::vector<sdk::DocumentChange> changes) override;

  Task<sdk::DocumentSyncResult> DidSaveAsync(std::string uri, std::uint64_t version) override;

  Task<void> DidCloseAsync(std::string uri) override;

  Task<sdk::DiagnosticsReport> PullDiagnosticsAsync(sdk::DiagnosticsRequest request) override;

  Task<std::vector<sdk::CompletionItem>> CompleteAsync(std::string uri, sdk::TextPosition position,
      std::optional<std::string> trigger_character) override;

  Task<std::optional<sdk::HoverInfo>> HoverAsync(std::string uri, sdk::TextPosition position) override;

  Task<std::vector<sdk::Location>> DefinitionAsync(std::string uri, sdk::TextPosition position) override;

  Task<std::vector<sdk::Location>> ImplementationAsync(std::string uri, sdk::TextPosition position) override;

  Task<std::vector<sdk::Location>> TypeDefinitionAsync(std::string uri, sdk::TextPosition position) override;

  Task<std::optional<std::string>> SwitchSourceHeaderAsync(std::string uri) override;

  Task<std::vector<sdk::CallHierarchyItem>> PrepareCallHierarchyAsync(std::string uri,
      sdk::TextPosition position) override;

  Task<std::vector<sdk::CallHierarchyCall>> IncomingCallsAsync(sdk::CallHierarchyItem item) override;

  Task<std::vector<sdk::CallHierarchyCall>> OutgoingCallsAsync(sdk::CallHierarchyItem item) override;

  Task<std::vector<sdk::Location>> ReferencesAsync(std::string uri, sdk::TextPosition position,
      bool include_declaration) override;

  Task<std::vector<sdk::FileTextEdits>> RenameAsync(std::string uri, sdk::TextPosition position,
      std::string new_name) override;

  Task<std::vector<sdk::DocumentSymbolEntry>> DocumentSymbolsAsync(std::string uri) override;

  Task<std::vector<sdk::CodeAction>> CodeActionsAsync(std::string uri, sdk::TextRange range,
      std::vector<sdk::Diagnostic> context_diagnostics) override;

  Task<std::vector<sdk::InlayHint>> InlayHintsAsync(std::string uri, sdk::TextRange range) override;

  Task<std::vector<sdk::SemanticToken>> SemanticTokensAsync(std::string uri,
      std::optional<sdk::TextRange> range) override;

  Task<std::vector<sdk::DocumentHighlight>> DocumentHighlightsAsync(std::string uri,
      sdk::TextPosition position) override;

  Task<std::optional<sdk::SignatureHelp>> SignatureHelpAsync(std::string uri, sdk::TextPosition position,
      std::optional<std::string> trigger_character) override;

  Task<std::vector<sdk::TextEdit>> FormatDocumentAsync(std::string uri, std::optional<sdk::TextRange> range,
      sdk::FormattingOptions options) override;

private:
  friend struct detail::LanguageInternal;
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

// LanguageManager & Observable Diagnostics / Server State

/// @brief Flattened diagnostic entry pairing a canonical document URI and provider bucket with a diagnostic.
struct LanguageDiagnosticItem {
  /// Canonical `VirtualFile` URI of the document containing this diagnostic.
  std::string uri;
  /// Originating `sdk::LanguageDescriptor::provider_id`.
  std::string provider_id;
  /// Structured diagnostic range, severity, code, source, and message.
  sdk::Diagnostic diagnostic;

  bool operator==(const LanguageDiagnosticItem&) const = default;
};

/// @brief Live operational status for one registered `sdk::LanguageProvider`.
struct LanguageServerStatus {
  /// Stable unique provider identifier.
  std::string provider_id;
  /// Human-readable server display name.
  std::string display_name;
  /// Canonical lowercase language identifiers handled by this provider.
  std::vector<std::string> language_ids;
  /// Scheduling role (`Primary` or `Supplement`).
  sdk::ProviderRole role = sdk::ProviderRole::Primary;
  /// `true` when this provider currently has an active initialized session.
  bool active = false;
  /// `true` when this provider is available on the host (executable present or custom probe passed).
  bool available = true;
  /// `true` while background indexing or analysis progress is active.
  bool indexing = false;
  /// Concise current progress title/message (empty when idle).
  std::string progress_message;
  /// Most recent non-empty launch or runtime error string (cleared on successful sync).
  std::string last_error;

  bool operator==(const LanguageServerStatus&) const = default;
};

/// @brief Immutable observable snapshot published by `LanguageManager` for the status bar and Problems panel.
struct LanguageServiceSnapshot {
  /// Status summaries for all registered language providers ordered by descending priority.
  std::vector<LanguageServerStatus> servers;
  /// Total `DiagnosticSeverity::Error` count across all open diagnostic buckets.
  std::uint32_t error_count = 0;
  /// Total `DiagnosticSeverity::Warning` count across all open diagnostic buckets.
  std::uint32_t warning_count = 0;
  /// Total `DiagnosticSeverity::Information` count across all open diagnostic buckets.
  std::uint32_t info_count = 0;
  /// Total `DiagnosticSeverity::Hint` count across all open diagnostic buckets.
  std::uint32_t hint_count = 0;

  bool operator==(const LanguageServiceSnapshot&) const = default;
};

/// @brief Line-level before/after preview snippet for one edit inside a `WorkspaceEditFilePreview`.
struct WorkspaceEditLinePreview {
  /// Zero-based starting line number in the pre-edit document.
  std::uint32_t line = 0;
  /// First affected line text before applying the edit (without trailing line break).
  std::string before_text;
  /// First affected line text after applying the edit (without trailing line break).
  std::string after_text;
  /// Number of additional pre-edit lines collapsed when an edit spans multiple lines.
  std::uint32_t before_extra_lines = 0;
  /// Number of additional post-edit lines collapsed when the replacement spans multiple lines.
  std::uint32_t after_extra_lines = 0;

  bool operator==(const WorkspaceEditLinePreview&) const = default;
};

/// @brief Per-file change summary produced by `LanguageManager::PreviewWorkspaceEditsAsync()`.
struct WorkspaceEditFilePreview {
  /// Canonical `VirtualFile` URI of the affected file.
  std::string uri;
  /// Workspace-relative display path (or basename when outside the active workspace).
  std::string display_path;
  /// `true` when the file is currently open as an editor document.
  bool is_open = false;
  /// `true` when the file is read-only or in large-file mode and will be skipped when applying.
  bool is_read_only = false;
  /// Total number of `sdk::TextEdit` operations targeting this file.
  std::size_t edit_count = 0;
  /// Preview snippets for affected lines (capped per file for compact presentation).
  std::vector<WorkspaceEditLinePreview> hunks;

  bool operator==(const WorkspaceEditFilePreview&) const = default;
};

/// @brief Read-only preview summary of a multi-file `WorkspaceEdit` batch before applying it.
struct WorkspaceEditPreview {
  /// Descriptive operation title (for example `"Rename to NewName"` or a Code Action title).
  std::string title;
  /// Per-file edit previews ordered deterministically.
  std::vector<WorkspaceEditFilePreview> files;
  /// Total number of `sdk::TextEdit` operations across all editable files.
  std::size_t total_edits = 0;
  /// Number of affected editable files that are currently closed and will be modified directly on disk.
  std::size_t closed_file_count = 0;

  bool operator==(const WorkspaceEditPreview&) const = default;
};

/// @brief Coordinates registered `sdk::LanguageProvider` instances, document sync, and bucketed diagnostics.
///
/// Enforces exclusive `ProviderRole::Primary` replacement per language (suppressing lower-priority
/// primaries without starting them), parallel `ProviderRole::Supplement` overlays, lazy activation on
/// first opened document, automatic bypass of large files, and reactive updates for `CodeEditor`,
/// the Problems panel, the Outline panel, and the workbench status bar.
class LanguageManager final {
public:
  /// @brief Constructs a `LanguageManager` bound to workspace, document, VFS, and optional view/index/task services.
  /// @param workspace Shared `WorkspaceService` supplying mounted folder roots.
  /// @param documents Shared `DocumentManager` supplying open document buffers.
  /// @param vfs Shared `VfsRegistry` for URI resolution and closed-file workspace edits.
  /// @param document_views Optional `DocumentViewRegistry` excluding non-code custom viewers from LSP sync.
  /// @param path_index Optional `PathIndex` supporting non-LSP sibling/header-source switching across workspace folders.
  /// @param task_scope Optional UI-thread `TaskScope` for asynchronous document sync and server tasks.
  LanguageManager(std::shared_ptr<WorkspaceService> workspace, std::shared_ptr<DocumentManager> documents,
      std::shared_ptr<VfsRegistry> vfs, std::shared_ptr<DocumentViewRegistry> document_views = nullptr,
      std::shared_ptr<PathIndex> path_index = nullptr, std::optional<TaskScope> task_scope = std::nullopt);
  LanguageManager(const LanguageManager&) = delete;
  LanguageManager& operator=(const LanguageManager&) = delete;
  ~LanguageManager();

  /// @brief Reports whether `uri` represents a text/source document eligible for language intelligence.
  ///
  /// Returns `false` for synthetic non-file view tabs (`DocumentModel::is_synthetic`), large files,
  /// and files handled by non-split custom viewers (`DocumentViewDescriptor::supports_split == false`).
  ///
  /// @param uri Canonical document URI.
  /// @return `true` when language services and document outline apply to `uri`.
  bool IsSemanticDocument(std::string_view uri) const;

  /// @brief Re-evaluates cached availability probes for all registered language providers.
  ///
  /// Call after updating custom executable path settings so newly installed or reconfigured servers
  /// become eligible immediately without scanning `PATH` on every status snapshot.
  void RefreshAvailability();

  /// @brief Subscribes to changes made via `SetPrimaryOverride()` (for example from the status bar menu).
  /// @param listener Callback invoked with `(language_id, override_value)`.
  /// @return Move-only RAII `IdeSubscription` cancelling the registration on destruction or `Reset()`.
  IdeSubscription SubscribePrimaryOverrideChanged(
      std::function<void(std::string_view language_id, std::string_view override_value)> listener);

  /// @brief Registers or replaces a `sdk::LanguageProvider` keyed by `descriptor.provider_id`.
  /// @param descriptor Provider identity, supported languages, role, priority, and capabilities.
  /// @param provider Shared provider instance (ignored when null).
  /// @param plugin_id Optional owning plugin identifier for unloading via `UnregisterPlugin()`.
  /// @param availability_probe Optional predicate checking whether this provider can run on the host.
  void RegisterProvider(
      sdk::LanguageDescriptor descriptor,
      std::shared_ptr<sdk::LanguageProvider> provider,
      std::string plugin_id = {},
      std::function<bool()> availability_probe = {}
  );

  /// @brief Unregisters one provider by identifier, releasing its subscription and clearing its diagnostics.
  /// @param provider_id Registered `sdk::LanguageDescriptor::provider_id`.
  /// @return `true` when a provider was removed.
  bool UnregisterProvider(std::string_view provider_id);

  /// @brief Unregisters every provider contributed by `plugin_id`.
  /// @param plugin_id Owning plugin identifier.
  /// @return Number of removed providers.
  std::size_t UnregisterPlugin(std::string_view plugin_id);

  /// @brief Returns metadata for all registered providers sorted by descending priority.
  /// @return Ordered vector of `sdk::LanguageDescriptor`.
  std::vector<sdk::LanguageDescriptor> RegisteredProviders() const;

  /// @brief Resolves the highest-priority available `Primary` provider for `language_id`.
  /// @param language_id Canonical lowercase language identifier (for example `"cpp"`).
  /// @return Selected provider descriptor, or `std::nullopt` when disabled or none available.
  std::optional<sdk::LanguageDescriptor> ActivePrimaryForLanguage(std::string_view language_id) const;

  /// @brief Sets a user override for the active primary provider of `language_id`.
  /// @param language_id Canonical lowercase language identifier.
  /// @param provider_id_or_auto `""` or `"auto"` for priority auto-selection, `"disabled"` to disable,
  ///        or an explicit registered `provider_id`.
  void SetPrimaryOverride(std::string language_id, std::string provider_id_or_auto);

  /// @brief Returns the configured primary override for `language_id` (`"auto"` when unset).
  /// @param language_id Canonical lowercase language identifier.
  /// @return Override value string.
  std::string PrimaryOverrideForLanguage(std::string_view language_id) const;

  /// @brief Controls whether inline type/parameter hints are requested and rendered in editors.
  /// @param enabled `true` to enable inlay hints; `false` to hide them.
  void SetInlayHintsEnabled(bool enabled);

  /// @brief Reports whether inlay hints are currently enabled.
  /// @return `true` when inlay hints are enabled.
  bool IsInlayHintsEnabled() const noexcept;

  /// @brief Returns the reactive inlay-hints enabled state for editor observation.
  /// @return Observable `State<bool>`.
  State<bool> ObservableInlayHintsEnabled() const;

  /// @brief Controls whether LSP semantic highlighting spans are layered on top of lexical syntax highlighting.
  /// @param enabled `true` to enable semantic highlighting; `false` to use lexical highlighting only.
  void SetSemanticHighlightingEnabled(bool enabled);

  /// @brief Reports whether semantic highlighting is currently enabled.
  /// @return `true` when semantic highlighting is enabled.
  bool IsSemanticHighlightingEnabled() const noexcept;

  /// @brief Returns the reactive semantic-highlighting enabled state for editor observation.
  /// @return Observable `State<bool>`.
  State<bool> ObservableSemanticHighlightingEnabled() const;

  /// @brief Restarts the active primary provider for `language_id` and re-synchronizes open documents.
  /// @param language_id Canonical lowercase language identifier.
  /// @return Lazy `Task` completing once restart and re-sync finish.
  Task<void> RestartLanguageAsync(std::string language_id);

  /// @brief Returns completion trigger characters for the active primary provider of `language_id`.
  /// @param language_id Canonical lowercase language identifier.
  /// @return Vector of UTF-8 trigger character strings.
  std::vector<std::string> TriggerCharactersForLanguage(std::string_view language_id) const;

  /// @brief Returns signature-help trigger characters for the active primary provider of `language_id`.
  /// @param language_id Canonical lowercase language identifier.
  /// @return Vector of UTF-8 trigger character strings (for example `{"(", ","}`).
  std::vector<std::string> SignatureTriggerCharactersForLanguage(std::string_view language_id) const;

  // Semantic Query Facade

  /// @brief Computes completion candidates at `position` in `uri`.
  Task<std::vector<sdk::CompletionItem>> CompleteAsync(std::string uri, TextPosition position,
      std::optional<std::string> trigger_character = std::nullopt);

  /// @brief Computes hover documentation at `position` in `uri`.
  Task<std::optional<sdk::HoverInfo>> HoverAsync(std::string uri, TextPosition position);

  /// @brief Resolves symbol definition targets at `position` in `uri`.
  Task<std::vector<sdk::Location>> DefinitionAsync(std::string uri, TextPosition position);

  /// @brief Resolves implementation targets for the interface or virtual symbol at `position` in `uri`.
  Task<std::vector<sdk::Location>> ImplementationAsync(std::string uri, TextPosition position);

  /// @brief Resolves type definition targets for the symbol or expression at `position` in `uri`.
  Task<std::vector<sdk::Location>> TypeDefinitionAsync(std::string uri, TextPosition position);

  /// @brief Resolves the paired header or source file URI for `uri` via active LSP with heuristic sibling fallback.
  Task<std::optional<std::string>> SwitchSourceHeaderAsync(std::string uri);

  /// @brief Prepares call-hierarchy anchor items for the symbol at `position` in `uri`.
  Task<std::vector<sdk::CallHierarchyItem>> PrepareCallHierarchyAsync(std::string uri, TextPosition position);

  /// @brief Resolves callers invoking `item`.
  Task<std::vector<sdk::CallHierarchyCall>> IncomingCallsAsync(sdk::CallHierarchyItem item);

  /// @brief Resolves callees invoked by `item`.
  Task<std::vector<sdk::CallHierarchyCall>> OutgoingCallsAsync(sdk::CallHierarchyItem item);

  /// @brief Finds workspace-wide symbol references at `position` in `uri`.
  Task<std::vector<sdk::Location>> ReferencesAsync(std::string uri, TextPosition position,
      bool include_declaration = true);

  /// @brief Computes workspace rename edits for the symbol at `position` in `uri`.
  Task<std::vector<sdk::FileTextEdits>> RenameAsync(std::string uri, TextPosition position, std::string new_name);

  /// @brief Computes the flat parent-indexed outline symbol tree for `uri`.
  Task<std::vector<sdk::DocumentSymbolEntry>> DocumentSymbolsAsync(std::string uri);

  /// @brief Searches symbols across the active workspace via LSP `workspace/symbol` (with open-document fallback).
  /// @param query Case-insensitive substring or fuzzy filter passed to active language servers.
  /// @return Matching cross-file `sdk::WorkspaceSymbolEntry` results.
  Task<std::vector<sdk::WorkspaceSymbolEntry>> WorkspaceSymbolsAsync(std::string query = {});

  /// @brief Computes quick fixes and refactoring code actions intersecting `range` in `uri`.
  Task<std::vector<sdk::CodeAction>> CodeActionsAsync(std::string uri, TextRange range,
      std::vector<sdk::Diagnostic> context_diagnostics = {});

  /// @brief Computes inline type and parameter hints within visible `range` of `uri`.
  Task<std::vector<sdk::InlayHint>> InlayHintsAsync(std::string uri, TextRange range);

  /// @brief Computes semantic highlight tokens for `uri` (optionally scoped to visible `range`).
  Task<std::vector<sdk::SemanticToken>> SemanticTokensAsync(std::string uri,
      std::optional<TextRange> range = std::nullopt);

  /// @brief Resolves read/write same-symbol highlights for `position` within `uri`.
  Task<std::vector<sdk::DocumentHighlight>> DocumentHighlightsAsync(std::string uri, TextPosition position);

  /// @brief Computes function/method call signature help at `position` within `uri`.
  Task<std::optional<sdk::SignatureHelp>> SignatureHelpAsync(std::string uri, TextPosition position,
      std::optional<std::string> trigger_character = std::nullopt);

  /// @brief Computes document or selection formatting edits for `uri`.
  Task<std::vector<sdk::TextEdit>> FormatDocumentAsync(std::string uri, std::optional<TextRange> range = std::nullopt,
      sdk::FormattingOptions options = {});

  /// @brief Computes a read-only preview of multi-file workspace edits without modifying open buffers or disk files.
  /// @param file_edits Ordered per-file edit batches in pre-edit UTF-16 coordinates.
  /// @param title Optional descriptive title displayed in preview dialogs.
  /// @return Structured `WorkspaceEditPreview`, or an `IoError`.
  Task<IoResult<WorkspaceEditPreview>> PreviewWorkspaceEditsAsync(
      const std::vector<sdk::FileTextEdits>& file_edits, std::string title = {});

  /// @brief Applies multi-file workspace edits (from Rename or Code Actions) to open buffers and disk files.
  ///
  /// When edits span multiple files or modify closed files on disk, records an atomic undo transaction
  /// reversible via `UndoLastWorkspaceEditAsync()`.
  ///
  /// @param file_edits Ordered per-file edit batches in pre-edit UTF-16 coordinates.
  /// @param description Optional human-readable description stored on the undo transaction stack.
  /// @return Number of modified files on success, or an `IoError`.
  Task<IoResult<std::size_t>> ApplyWorkspaceEditsAsync(std::vector<sdk::FileTextEdits> file_edits,
      std::string description = {});

  /// @brief Reports whether at least one multi-file workspace edit transaction is available to undo.
  bool CanUndoWorkspaceEdit() const;

  /// @brief Returns the human-readable description of the most recent undoable multi-file workspace edit.
  std::string LastWorkspaceEditDescription() const;

  /// @brief Returns the reactive `State<bool>` tracking `CanUndoWorkspaceEdit()`.
  State<bool> ObservableCanUndoWorkspaceEdit() const;

  /// @brief Reverts the most recent multi-file workspace edit transaction across open buffers and disk files.
  ///
  /// Verifies content consistency before reverting unless `force` is `true`, reporting modified files
  /// as `IoErrorCode::AlreadyExists` (conflict) without silently overwriting subsequent manual edits.
  ///
  /// @param force When `true`, overwrites any subsequent manual edits in the affected files.
  /// @return Number of restored files on success, or an `IoError`.
  Task<IoResult<std::size_t>> UndoLastWorkspaceEditAsync(bool force = false);

  // Diagnostics & Reactive State

  /// @brief Returns merged diagnostics from all active provider buckets for `uri`.
  /// @param uri Canonical document URI.
  /// @return Diagnostics sorted by severity, start line, and start column.
  std::vector<sdk::Diagnostic> DiagnosticsForUri(std::string_view uri) const;

  /// @brief Returns all diagnostics across all documents sorted by URI, severity, line, and column.
  /// @return Flattened list of `LanguageDiagnosticItem`.
  std::vector<LanguageDiagnosticItem> AllDiagnostics() const;

  /// @brief Returns a thread-safe copy of the latest `LanguageServiceSnapshot`.
  LanguageServiceSnapshot Snapshot() const;

  /// @brief Returns the reactive `State<LanguageServiceSnapshot>` for UI observation.
  State<LanguageServiceSnapshot> ObservableSnapshot() const;

  /// @brief Returns a monotonic revision counter incremented whenever any diagnostic bucket updates.
  State<std::uint64_t> ObservableDiagnosticsRevision() const;

  /// @brief Subscribes to per-URI diagnostic updates (used by mounted editor decoration providers).
  /// @param listener Callback invoked with the affected canonical URI (or empty string on global clear).
  /// @return Move-only RAII `IdeSubscription` cancelling the registration on destruction or `Reset()`.
  IdeSubscription SubscribeDiagnosticsChanged(std::function<void(std::string_view uri)> listener);

private:
  friend struct detail::LanguageInternal;
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

} // namespace huxerui::ide
