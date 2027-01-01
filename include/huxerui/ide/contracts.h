#pragma once
#ifndef HUXERUI_IDE_CONTRACTS_H
#define HUXERUI_IDE_CONTRACTS_H

/// @file
/// @brief Headless plugin extension contracts (`LanguageProvider`, `LspServerProvider`, `ProjectSystem`, `DebugProvider`).
///
/// Intentionally excludes `<huxerui/view.h>` so headless plugins (such as `clice`, Gradle/Android,
/// CMake, or DAP adapters) generate zero `HuxerUI::RemoteRender` UI dependencies via `hpk gen`.
/// Document-mutating calls are serialized on each handle, while read-only queries and headless
/// event subscriptions are annotated with `IDE_CONCURRENT` for non-blocking concurrency.
///
/// @see huxerui/ide/receivers.h
/// @see huxerui/ide/ui_contracts.h

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <huxerui/ide/detail/contract_macros.h>
#include <huxerui/ide/extension_points.h>
#include <huxerui/ide/receivers.h>
#include <huxerui/ide/types.h>
#include <huxerui/task.h>

namespace huxerui::ide::sdk {

/// @brief Native IDE language intelligence contract.
///
/// Implemented by both built-in adapters (such as `LspLanguageAdapter`) and external
/// `Lib-PluginKit` worker plugins (such as `clice` or framework-specific analyzers).
/// Supports exclusive `ProviderRole::Primary` replacement (suppressing lower-priority primaries
/// without spawning them), parallel `ProviderRole::Supplement` overlays, concurrent read queries
/// (`IDE_CONCURRENT`), pull diagnostics, and headless push subscriptions.
class IDE_REMOTE_CONTRACT("huxerui.ide.language-provider", 1) LanguageProvider {
public:
  virtual ~LanguageProvider() = default;

  /// @brief Configures the workspace environment and opens a headless push-event subscription.
  /// @param env Workspace root URI, target language identifier, and project-supplied compile/SDK properties.
  /// @param sink Host receiver retained until the returned `Subscription` closes.
  /// @return Move-only `Subscription` controlling the lifetime of `sink`.
  IDE_CONCURRENT virtual Task<Subscription<>> SubscribeEventsAsync(LanguageWorkspaceEnv env,
      std::shared_ptr<DiagnosticSink> sink) = 0;

  /// @brief Notifies the provider that a document has been opened in the workbench.
  /// @param uri Canonical `VirtualFile` URI of the opened document.
  /// @param language_id Canonical lowercase language identifier.
  /// @param version Initial monotonic document version.
  /// @param text Full initial UTF-8 document text.
  /// @return Synchronization acknowledgement indicating whether diagnostics should be pulled.
  virtual Task<DocumentSyncResult> DidOpenAsync(std::string uri, std::string language_id, std::uint64_t version,
      std::string text) = 0;

  /// @brief Delivers ordered incremental (or full) edits for an open document.
  /// @param uri Canonical document URI.
  /// @param version Monotonic document version after applying `changes`.
  /// @param changes Ordered edit descriptors emitted by `DocumentEventBus`.
  /// @return Synchronization acknowledgement indicating whether diagnostics changed.
  virtual Task<DocumentSyncResult> DidChangeAsync(std::string uri, std::uint64_t version,
      std::vector<DocumentChange> changes) = 0;

  /// @brief Notifies the provider that an open document was persisted to storage.
  /// @param uri Canonical document URI.
  /// @param version Saved document version.
  /// @return Synchronization acknowledgement.
  virtual Task<DocumentSyncResult> DidSaveAsync(std::string uri, std::uint64_t version) = 0;

  /// @brief Notifies the provider that a document was closed in the workbench.
  /// @param uri Canonical document URI.
  /// @return Task completing once provider-side per-document state is released.
  virtual Task<void> DidCloseAsync(std::string uri) = 0;

  /// @brief Pulls diagnostics for one document on demand (LSP 3.17 pull-diagnostics model).
  /// @param request Document URI, expected version, and optional previous `result_id`.
  /// @return Complete or short-circuited (`unchanged == true`) diagnostics report.
  IDE_CONCURRENT virtual Task<DiagnosticsReport> PullDiagnosticsAsync(DiagnosticsRequest request) = 0;

  /// @brief Computes auto-completion candidates at a cursor coordinate.
  /// @param uri Canonical document URI.
  /// @param position Zero-based line and UTF-16 column coordinate.
  /// @param trigger_character Optional character that triggered completion (for example `"."`, `"::"`).
  /// @return Ranked list of completion candidates.
  IDE_CONCURRENT virtual Task<std::vector<CompletionItem>> CompleteAsync(std::string uri, TextPosition position,
      std::optional<std::string> trigger_character) = 0;

  /// @brief Computes hover documentation for the symbol under a cursor coordinate.
  /// @param uri Canonical document URI.
  /// @param position Zero-based line and UTF-16 column coordinate.
  /// @return Hover Markdown payload, or `std::nullopt` when no symbol documentation applies.
  IDE_CONCURRENT virtual Task<std::optional<HoverInfo>> HoverAsync(std::string uri, TextPosition position) = 0;

  /// @brief Resolves definition target locations for the symbol at `position`.
  /// @param uri Canonical document URI.
  /// @param position Zero-based line and UTF-16 column coordinate.
  /// @return Zero or more target `Location`s.
  IDE_CONCURRENT virtual Task<std::vector<Location>> DefinitionAsync(std::string uri, TextPosition position) = 0;

  /// @brief Resolves implementation target locations for an interface, abstract method, or virtual symbol.
  /// @param uri Canonical document URI.
  /// @param position Zero-based line and UTF-16 column coordinate.
  /// @return Zero or more implementation `Location`s.
  IDE_CONCURRENT virtual Task<std::vector<Location>> ImplementationAsync(std::string uri, TextPosition position) = 0;

  /// @brief Resolves type definition locations for the expression or symbol at `position`.
  /// @param uri Canonical document URI.
  /// @param position Zero-based line and UTF-16 column coordinate.
  /// @return Zero or more type definition `Location`s.
  IDE_CONCURRENT virtual Task<std::vector<Location>> TypeDefinitionAsync(std::string uri, TextPosition position) = 0;

  /// @brief Resolves the paired header or source file URI for `uri` (for example C/C++/Objective-C `.h` <-> `.cpp`).
  /// @param uri Canonical document URI.
  /// @return Paired file URI, or `std::nullopt` when unavailable.
  IDE_CONCURRENT virtual Task<std::optional<std::string>> SwitchSourceHeaderAsync(std::string uri) = 0;

  /// @brief Resolves call-hierarchy anchor items for the symbol at `position`.
  /// @param uri Canonical document URI.
  /// @param position Zero-based line and UTF-16 column coordinate.
  /// @return Zero or more `CallHierarchyItem` anchors.
  IDE_CONCURRENT virtual Task<std::vector<CallHierarchyItem>> PrepareCallHierarchyAsync(std::string uri,
      TextPosition position) = 0;

  /// @brief Resolves callers invoking `item`.
  /// @param item Anchor item returned by `PrepareCallHierarchyAsync()` or a prior hierarchy query.
  /// @return Incoming caller edges and call-site ranges.
  IDE_CONCURRENT virtual Task<std::vector<CallHierarchyCall>> IncomingCallsAsync(CallHierarchyItem item) = 0;

  /// @brief Resolves callees invoked by `item`.
  /// @param item Anchor item returned by `PrepareCallHierarchyAsync()` or a prior hierarchy query.
  /// @return Outgoing callee edges and call-site ranges.
  IDE_CONCURRENT virtual Task<std::vector<CallHierarchyCall>> OutgoingCallsAsync(CallHierarchyItem item) = 0;

  /// @brief Finds workspace-wide references to the symbol at `position`.
  /// @param uri Canonical document URI.
  /// @param position Zero-based line and UTF-16 column coordinate.
  /// @param include_declaration Whether to include the symbol's own declaration site.
  /// @return Matching source locations across the workspace.
  IDE_CONCURRENT virtual Task<std::vector<Location>> ReferencesAsync(std::string uri, TextPosition position,
      bool include_declaration) = 0;

  /// @brief Computes multi-file workspace edits renaming the symbol at `position`.
  /// @param uri Canonical document URI.
  /// @param position Zero-based line and UTF-16 column coordinate.
  /// @param new_name Replacement identifier text.
  /// @return Per-file edit batches to apply atomically.
  IDE_CONCURRENT virtual Task<std::vector<FileTextEdits>> RenameAsync(std::string uri, TextPosition position,
      std::string new_name) = 0;

  /// @brief Computes a flat parent-indexed outline symbol list for one document.
  /// @param uri Canonical document URI.
  /// @return Flat list of `DocumentSymbolEntry` nodes.
  IDE_CONCURRENT virtual Task<std::vector<DocumentSymbolEntry>> DocumentSymbolsAsync(std::string uri) = 0;

  /// @brief Computes quick fixes and refactoring actions applicable to a source range.
  /// @param uri Canonical document URI.
  /// @param range Selected or caret half-open range.
  /// @param context_diagnostics Diagnostics intersecting `range` to guide quick-fix generation.
  /// @return Applicable `CodeAction` items.
  IDE_CONCURRENT virtual Task<std::vector<CodeAction>> CodeActionsAsync(std::string uri, TextRange range,
      std::vector<Diagnostic> context_diagnostics) = 0;

  /// @brief Computes inline type and parameter hints within a visible viewport range.
  /// @param uri Canonical document URI.
  /// @param range Half-open visible line range.
  /// @return Inlay hints intersecting `range`.
  IDE_CONCURRENT virtual Task<std::vector<InlayHint>> InlayHintsAsync(std::string uri, TextRange range) = 0;

  /// @brief Computes semantic syntax tokens for a full document or visible viewport line range.
  /// @param uri Canonical document URI.
  /// @param range Optional visible half-open range; when omitted requests full-document tokens.
  /// @return Decoded `SemanticToken` entries ordered by line and column.
  IDE_CONCURRENT virtual Task<std::vector<SemanticToken>> SemanticTokensAsync(std::string uri,
      std::optional<TextRange> range) = 0;

  /// @brief Resolves all read/write occurrences of the symbol at `position` within `uri`.
  /// @param uri Canonical document URI.
  /// @param position Zero-based line and UTF-16 column coordinate.
  /// @return Matching `DocumentHighlight` spans in `uri`.
  IDE_CONCURRENT virtual Task<std::vector<DocumentHighlight>> DocumentHighlightsAsync(std::string uri,
      TextPosition position) = 0;

  /// @brief Computes call signature help overloads and active parameter info at `position`.
  /// @param uri Canonical document URI.
  /// @param position Zero-based line and UTF-16 column coordinate.
  /// @param trigger_character Optional character that triggered signature help (for example `"("`, `","`).
  /// @return Active `SignatureHelp` payload, or `std::nullopt` when outside a call expression.
  IDE_CONCURRENT virtual Task<std::optional<SignatureHelp>> SignatureHelpAsync(std::string uri, TextPosition position,
      std::optional<std::string> trigger_character) = 0;

  /// @brief Computes formatting edits for an entire document or a selected source range.
  /// @param uri Canonical document URI.
  /// @param range Optional non-empty selection range to format; when omitted formats the full document.
  /// @param options Indentation and whitespace formatting preferences.
  /// @return Ordered pre-edit `TextEdit` operations to apply atomically.
  IDE_CONCURRENT virtual Task<std::vector<TextEdit>> FormatDocumentAsync(std::string uri,
      std::optional<TextRange> range, FormattingOptions options) = 0;
};

/// @brief Stdio LSP server launch resolver bridged onto the host's built-in `LspLanguageAdapter`.
///
/// Mirrors `DebugProvider` for language servers: plugins supply lightweight, workspace-aware launch
/// parameters (`LspLaunchSpec`) while `Lib-IDE` runs the native LSP 3.17 client directly in the host
/// process (zero double-IPC hops, full `completionItem/resolve`, decoration refresh, and Output logs).
class IDE_REMOTE_CONTRACT("huxerui.ide.lsp-server-provider", 1) LspServerProvider {
public:
  virtual ~LspServerProvider() = default;

  /// @brief Resolves launch executable, arguments, and `initializationOptions` for `env`.
  /// @param env Synchronized workspace root, language identifier, and project properties.
  /// @return Resolved `LspLaunchSpec`, or `std::nullopt` when this server cannot run in `env`.
  IDE_CONCURRENT virtual Task<std::optional<LspLaunchSpec>> ResolveLaunchSpecAsync(LanguageWorkspaceEnv env) = 0;
};

/// @brief Generic build and project system contract supporting `0..N` coexisting projects per workspace.
///
/// Implemented by built-in systems (CMake, mcpp, HuxerUI CLI, Makefile) and external plugins
/// (Gradle/Android, Kotlin Multiplatform, Cargo, etc.).
class IDE_REMOTE_CONTRACT("huxerui.ide.project-system", 1) ProjectSystem {
public:
  virtual ~ProjectSystem() = default;

  /// @brief Probes whether `directory_uri` contains a project managed by this system.
  /// @param directory_uri Canonical URI of the candidate workspace folder.
  /// @return Probe result containing detection flag, confidence score, and marker URIs.
  IDE_CONCURRENT virtual Task<ProjectProbeResult> ProbeAsync(std::string directory_uri) = 0;

  /// @brief Synchronizes the project model asynchronously and streams configure logs to `output`.
  /// @param directory_uri Canonical URI of the project root directory.
  /// @param requested_variant_id Optional variant identifier to activate during sync.
  /// @param output Receiver capturing configure stdout/stderr and progress updates.
  /// @return Synchronized `ProjectSnapshot` with modules, tasks, run configs, and language environments.
  virtual Task<ProjectSnapshot> SyncAsync(std::string directory_uri, std::optional<std::string> requested_variant_id,
      std::shared_ptr<OutputSink> output) = 0;

  /// @brief Opens a headless event subscription for device hot-plug and project-file invalidations.
  /// @param directory_uri Canonical URI of the project root directory.
  /// @param sink Host receiver retained for the lifetime of the returned `Subscription`.
  /// @return Move-only `Subscription` controlling the lifetime of `sink`.
  IDE_CONCURRENT virtual Task<Subscription<>> SubscribeEventsAsync(std::string directory_uri,
      std::shared_ptr<ProjectEventSink> sink) = 0;

  /// @brief Executes a build, clean, test, or packaging task asynchronously.
  /// @param directory_uri Canonical URI of the project root directory.
  /// @param task_id Identifier from `ProjectSnapshot::tasks`.
  /// @param device_id Optional target `TargetDevice::id` for deploy/run tasks.
  /// @param output Receiver streaming process output and progress updates.
  /// @return Process exit code (`0` on success).
  virtual Task<std::int32_t> RunTaskAsync(std::string directory_uri, std::string task_id,
      std::optional<std::string> device_id, std::shared_ptr<OutputSink> output) = 0;

  /// @brief Resolves how to launch or debug a discovered target on the selected device.
  ///
  /// Returning `LaunchMode::LocalExecutable` lets the host run and debug the built binary directly
  /// with uniform variable expansion and user argument/environment merging. Returning
  /// `LaunchMode::CustomRunner` delegates execution to `RunTargetAsync()` (for example Android ADB,
  /// Web dev server, Makefile, or CTest).
  ///
  /// @param directory_uri Canonical URI of the project root directory.
  /// @param target_id Identifier from `ProjectSnapshot::run_targets`.
  /// @param device_id Optional target `TargetDevice::id`.
  /// @return Resolved `LaunchPlan`, or `std::nullopt` when the target cannot be resolved.
  IDE_CONCURRENT virtual Task<std::optional<LaunchPlan>> ResolveLaunchAsync(std::string directory_uri,
      std::string target_id, std::optional<std::string> device_id) = 0;

  /// @brief Executes a custom-runner target (`LaunchMode::CustomRunner`) and streams output.
  ///
  /// Pre-launch build tasks (`RunTarget::build_task_id`) are orchestrated by the host before
  /// calling `RunTargetAsync()`.
  ///
  /// @param directory_uri Canonical URI of the project root directory.
  /// @param target_id Identifier from `ProjectSnapshot::run_targets`.
  /// @param device_id Optional target `TargetDevice::id`.
  /// @param options Host-expanded user arguments, working directory, and environment overrides.
  /// @param output Receiver streaming launch stdout, stderr, and progress updates.
  /// @return Process exit code (`0` on normal exit).
  virtual Task<std::int32_t> RunTargetAsync(std::string directory_uri, std::string target_id,
      std::optional<std::string> device_id, RunTargetOptions options,
      std::shared_ptr<OutputSink> output) = 0;

  /// @brief Lists target execution devices currently visible to this project system.
  /// @param directory_uri Canonical URI of the project root directory.
  /// @return Snapshot of local, simulator, emulator, or remote target devices.
  IDE_CONCURRENT virtual Task<std::vector<TargetDevice>> ListDevicesAsync(std::string directory_uri) = 0;
};

/// @brief Provides debug adapter discovery and launch specification synthesis for DAP sessions.
class IDE_REMOTE_CONTRACT("huxerui.ide.debug-provider", 1) DebugProvider {
public:
  virtual ~DebugProvider() = default;

  /// @brief Resolves a DAP launch specification for the requested adapter and workspace.
  /// @param adapter_id Requested adapter family identifier (for example `"lldb-dap"`, `"gdb"`, `"jdwp"`).
  /// @param workspace_root_uri Canonical URI of the active workspace root.
  /// @param target_binary_or_config Optional binary path or configuration identifier.
  /// @return Launch specification, or `std::nullopt` if the adapter cannot be resolved on this host.
  IDE_CONCURRENT virtual Task<std::optional<DapLaunchSpec>> ResolveLaunchSpecAsync(std::string adapter_id,
      std::string workspace_root_uri, std::optional<std::string> target_binary_or_config) = 0;

  /// @brief Lists adapter identifiers supported by this provider on the current host.
  /// @return Adapter identifier strings (for example `{"lldb-dap"}`).
  IDE_CONCURRENT virtual Task<std::vector<std::string>> ListAdaptersAsync() = 0;
};

/// @brief Discovers, executes, and optionally resolves debug launches for automated tests.
class IDE_REMOTE_CONTRACT("huxerui.ide.test-provider", 1) TestProvider {
public:
  virtual ~TestProvider() = default;

  /// @brief Discovers test suites and cases in `directory_uri`.
  /// @param directory_uri Canonical URI of the workspace or project root directory.
  /// @return Flat list of `TestItem` nodes linked by `parent_id`.
  IDE_CONCURRENT virtual Task<std::vector<TestItem>> DiscoverTestsAsync(std::string directory_uri) = 0;

  /// @brief Executes all discovered tests (when `test_ids` is empty) or the requested subset, streaming updates to `sink`.
  /// @param directory_uri Canonical URI of the workspace or project root directory.
  /// @param test_ids Subset of `TestItem::id` values to execute; empty executes all tests owned by this provider.
  /// @param sink Host receiver capturing incremental status, timing, and stdout/stderr output.
  /// @return Aggregate exit code (`0` when all executed tests passed).
  virtual Task<std::int32_t> RunTestsAsync(std::string directory_uri, std::vector<std::string> test_ids,
      std::shared_ptr<TestResultSink> sink) = 0;

  /// @brief Resolves a `LaunchPlan` (typically `LaunchMode::LocalExecutable`) to debug one test case under DAP.
  /// @param directory_uri Canonical URI of the workspace or project root directory.
  /// @param test_id Stable `TestItem::id` of the test case to debug.
  /// @return Resolved `LaunchPlan`, or `std::nullopt` when debugging is unsupported for `test_id`.
  IDE_CONCURRENT virtual Task<std::optional<LaunchPlan>> ResolveDebugLaunchAsync(std::string directory_uri,
      std::string test_id) = 0;
};

/// @brief Supplies project scaffolding templates and creates new projects from user-configured parameters.
///
/// Implemented by toolchain plugins (such as `nib.mcpp`, `nib.huxerui`, `nib.cpp`, or third-party SDKs)
/// while `Lib-IDE` remains completely domain-agnostic and renders the New Project Wizard generically.
class IDE_REMOTE_CONTRACT("huxerui.ide.project-template-provider", 1) ProjectTemplateProvider {
public:
  virtual ~ProjectTemplateProvider() = default;

  /// @brief Returns project templates offered by this provider localized for `locale_tag`.
  /// @param locale_tag BCP-47 locale tag of the active UI (for example `"zh-CN"` or `"en"`).
  /// @return Ordered list of `ProjectTemplateDescriptor` items.
  IDE_CONCURRENT virtual Task<std::vector<ProjectTemplateDescriptor>> ListTemplatesAsync(
      std::string locale_tag) = 0;

  /// @brief Generates a new project according to `request`, streaming CLI or generator output to `output`.
  /// @param request Selected template ID, project name, parent directory URI, and option values.
  /// @param output Receiver capturing live stdout/stderr progress lines.
  /// @return `CreateProjectResult` reporting created root URI, initial files to open, or error details.
  virtual Task<CreateProjectResult> CreateProjectAsync(CreateProjectRequest request,
      std::shared_ptr<OutputSink> output) = 0;
};

} // namespace huxerui::ide::sdk

#endif // HUXERUI_IDE_CONTRACTS_H
