#pragma once
#ifndef HUXERUI_IDE_TYPES_H
#define HUXERUI_IDE_TYPES_H

/// @file
/// @brief Wire-safe C++20 data transfer objects shared across `Lib-IDE` and external plugins.
///
/// Every type in `huxerui::ide::sdk` conforms strictly to `Lib-PluginKit` v1 aggregate wire
/// rules (fixed-width integers, fixed-width `enum class`, standard containers/variants, and
/// non-recursive aggregates). Host-facing value types (`TextPosition`, `TextRange`, `TextEdit`,
/// `DocumentChange`, `ProjectSnapshot`) are re-exported into `huxerui::ide` for ergonomic use
/// in host applications.
///
/// @see huxerui/ide/contracts.h
/// @see huxerui/ide/receivers.h
/// @see huxerui/ide/ui_contracts.h

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace huxerui::ide::sdk {

// Core Coordinates, Edits, and Progress

/// @brief Zero-based logical line and UTF-16 code-unit column coordinate.
///
/// Matches both `HuxerUI::CodeEditor` and the Language Server Protocol (LSP) coordinate system.
struct TextPosition {
  /// Zero-based logical line index.
  std::uint32_t line = 0;
  /// Zero-based UTF-16 code-unit offset within the line.
  std::uint32_t column = 0;

  bool operator==(const TextPosition&) const = default;
};

/// @brief Half-open document range `[start, end)` in logical line / UTF-16 column coordinates.
struct TextRange {
  /// Inclusive start coordinate.
  TextPosition start;
  /// Exclusive end coordinate.
  TextPosition end;

  /// @brief Reports whether the range is collapsed (`start == end`).
  /// @return `true` when `start` equals `end`.
  bool IsEmpty() const noexcept { return start == end; }

  bool operator==(const TextRange&) const = default;
};

/// @brief Atomic text replacement targeting a half-open range within one document.
struct TextEdit {
  /// Half-open range to replace.
  TextRange range;
  /// UTF-8 replacement text (empty string deletes `range`).
  std::string new_text;

  bool operator==(const TextEdit&) const = default;
};

/// @brief Source location identified by a canonical VFS URI and half-open range.
struct Location {
  /// Canonical `VirtualFile` URI (for example `file:///path/to/file.cpp`).
  std::string uri;
  /// Highlighted or target source range within the document.
  TextRange range;

  bool operator==(const Location&) const = default;
};

/// @brief Ordered batch of non-overlapping text edits targeting a single document URI.
struct FileTextEdits {
  /// Canonical target document URI.
  std::string uri;
  /// Non-overlapping edits expressed in pre-batch coordinates.
  std::vector<TextEdit> edits;

  bool operator==(const FileTextEdits&) const = default;
};

/// @brief Incremental or full-document text mutation emitted on `DocumentEventBus`.
struct DocumentChange {
  /// Replaced range in pre-edit coordinates; `std::nullopt` denotes a full-document replacement.
  std::optional<TextRange> range;
  /// Inserted UTF-8 text.
  std::string text;

  bool operator==(const DocumentChange&) const = default;
};

/// @brief Structured progress notification shared by language, project, and background jobs.
struct ProgressUpdate {
  /// Stable opaque token correlating updates for one ongoing operation.
  std::string token;
  /// Short user-facing title of the operation (for example `"Indexing workspace"`).
  std::string title;
  /// Optional secondary detail text (for example the active file or phase).
  std::string message;
  /// Optional completion percentage in `[0, 100]`; `std::nullopt` indicates indeterminate progress.
  std::optional<std::uint32_t> percentage;
  /// `true` once the operation has finished and its progress indicator may be dismissed.
  bool done = false;

  bool operator==(const ProgressUpdate&) const = default;
};

// Language Intelligence DTOs

/// @brief Severity classification for compiler, linter, and language-service diagnostics.
enum class DiagnosticSeverity : std::uint8_t {
  /// Fatal compile or semantic error.
  Error = 1,
  /// Non-fatal compiler or analyzer warning.
  Warning = 2,
  /// Informational note or suggestion.
  Information = 3,
  /// Subtle editorial or refactoring hint.
  Hint = 4,
};

/// @brief Optional semantic metadata tags rendered on diagnostic ranges.
enum class DiagnosticTag : std::uint8_t {
  /// Marks unused or unreachable code (typically rendered faded).
  Unnecessary = 1,
  /// Marks deprecated symbols (typically rendered with strikethrough).
  Deprecated = 2,
};

/// @brief Secondary source location providing context for a diagnostic (such as a prior declaration).
struct DiagnosticRelatedInfo {
  /// Related document URI and range.
  Location location;
  /// Human-readable explanation for the related site.
  std::string message;

  bool operator==(const DiagnosticRelatedInfo&) const = default;
};

/// @brief Single compiler, static-analyzer, or language-provider diagnostic entry.
struct Diagnostic {
  /// Source range covered by this diagnostic.
  TextRange range;
  /// Severity classification controlling squiggle color and Problems-panel grouping.
  DiagnosticSeverity severity = DiagnosticSeverity::Error;
  /// Optional numeric or string diagnostic identifier (`std::monostate` when absent).
  std::variant<std::monostate, std::int32_t, std::string> code;
  /// Originating analyzer or server name (for example `"clangd"`, `"clice"`, `"huxerui"`).
  std::string source;
  /// Human-readable diagnostic description.
  std::string message;
  /// Optional semantic presentation tags (unnecessary, deprecated).
  std::vector<DiagnosticTag> tags;
  /// Optional related locations explaining the diagnostic.
  std::vector<DiagnosticRelatedInfo> related;

  bool operator==(const Diagnostic&) const = default;
};

/// @brief Bitmask constants advertising capabilities implemented by a `LanguageProvider`.
/// @see LanguageDescriptor::capabilities
struct LanguageCapabilities {
  /// No capabilities advertised.
  static constexpr std::uint64_t kNone = 0;
  /// Push diagnostics delivered through `DiagnosticSink`.
  static constexpr std::uint64_t kDiagnostics = 1ull << 0;
  /// Auto-completion via `CompleteAsync()`.
  static constexpr std::uint64_t kCompletion = 1ull << 1;
  /// Hover documentation via `HoverAsync()`.
  static constexpr std::uint64_t kHover = 1ull << 2;
  /// Go-to-definition via `DefinitionAsync()`.
  static constexpr std::uint64_t kDefinition = 1ull << 3;
  /// Go-to-declaration support.
  static constexpr std::uint64_t kDeclaration = 1ull << 4;
  /// Find-all-references via `ReferencesAsync()`.
  static constexpr std::uint64_t kReferences = 1ull << 5;
  /// Cross-file symbol rename via `RenameAsync()`.
  static constexpr std::uint64_t kRename = 1ull << 6;
  /// Document outline symbols via `DocumentSymbolsAsync()`.
  static constexpr std::uint64_t kDocumentSymbols = 1ull << 7;
  /// Workspace-wide symbol search.
  static constexpr std::uint64_t kWorkspaceSymbols = 1ull << 8;
  /// Semantic syntax token classification.
  static constexpr std::uint64_t kSemanticTokens = 1ull << 9;
  /// Inline type/parameter hints via `InlayHintsAsync()`.
  static constexpr std::uint64_t kInlayHints = 1ull << 10;
  /// Quick fixes and refactorings via `CodeActionsAsync()`.
  static constexpr std::uint64_t kCodeActions = 1ull << 11;
  /// Document and range formatting.
  static constexpr std::uint64_t kFormatting = 1ull << 12;
  /// Semantic code folding ranges.
  static constexpr std::uint64_t kFoldingRanges = 1ull << 13;
  /// On-demand pull diagnostics via `PullDiagnosticsAsync()` (LSP 3.17 compatible).
  static constexpr std::uint64_t kPullDiagnostics = 1ull << 14;
  /// Same-symbol occurrence highlights via `DocumentHighlightsAsync()`.
  static constexpr std::uint64_t kDocumentHighlights = 1ull << 15;
  /// Function/method call signature help via `SignatureHelpAsync()`.
  static constexpr std::uint64_t kSignatureHelp = 1ull << 16;
  /// Go-to-implementation via `ImplementationAsync()`.
  static constexpr std::uint64_t kImplementation = 1ull << 17;
  /// Go-to-type-definition via `TypeDefinitionAsync()`.
  static constexpr std::uint64_t kTypeDefinition = 1ull << 18;
  /// Call hierarchy inspection via `PrepareCallHierarchyAsync()` / `IncomingCallsAsync()` / `OutgoingCallsAsync()`.
  static constexpr std::uint64_t kCallHierarchy = 1ull << 19;
};

/// @brief Scheduling role of a `LanguageProvider` registered for a language identifier.
enum class ProviderRole : std::uint8_t {
  /// Primary engine; the highest-priority primary suppresses lower-priority primaries without launching them.
  Primary = 0,
  /// Supplemental analyzer running alongside the active primary under timeout isolation and bucketed diagnostics.
  Supplement = 1,
};

/// @brief Static manifest metadata describing a registered `LanguageProvider`.
struct LanguageDescriptor {
  /// Stable unique provider identifier (for example `"lsp.clangd"` or `"clice.cpp"`).
  std::string provider_id;
  /// User-facing provider display name shown in status and settings UI.
  std::string display_name;
  /// Canonical lowercase language identifiers handled by this provider (`"cpp"`, `"c"`, `"cmake"`, etc.).
  std::vector<std::string> language_ids;
  /// Scheduling role (`Primary` exclusive replacement vs `Supplement` parallel overlay).
  ProviderRole role = ProviderRole::Primary;
  /// Priority used to rank competing `Primary` providers for the same language (higher wins).
  std::int32_t priority = 0;
  /// Bitwise OR of `LanguageCapabilities` flags supported by this provider.
  std::uint64_t capabilities = LanguageCapabilities::kNone;
  /// Optional completion trigger characters declared by this provider (for example `{"."}` or `{".", ":", ">"}`).
  std::vector<std::string> trigger_characters;

  bool operator==(const LanguageDescriptor&) const = default;
};

/// @brief Toolchain and workspace environment exported by a `ProjectSystem` to a `LanguageProvider`.
struct LanguageWorkspaceEnv {
  /// Canonical URI of the workspace root directory.
  std::string workspace_root_uri;
  /// Target canonical lowercase language identifier.
  std::string language_id;
  /// Optional SDK, sysroot, or compiler toolchain root path.
  std::optional<std::string> toolchain_root;
  /// Extra provider-specific key/value properties (for example `cpp.compile_commands_dir`, `java.home`, `android.sdk`, target triple).
  std::map<std::string, std::string> properties;

  bool operator==(const LanguageWorkspaceEnv&) const = default;
};

/// @brief Stdio Language Server Protocol (LSP) launch specification produced by an `LspServerProvider`.
struct LspLaunchSpec {
  /// Local LSP server executable basename on `PATH` or explicit filesystem path.
  std::string executable;
  /// Command-line arguments forwarded to `executable`.
  std::vector<std::string> arguments;
  /// Optional serialized JSON object sent as LSP `initialize.initializationOptions`.
  std::string initialization_options_json;
  /// Optional environment variable overrides merged into the spawned server process.
  std::map<std::string, std::string> environment;
  /// Per-request JSON-RPC timeout in milliseconds (`<= 0` uses host default).
  std::int64_t request_timeout_ms = 0;

  bool operator==(const LspLaunchSpec&) const = default;
};

/// @brief Acknowledgement returned by document synchronization calls on `LanguageProvider`.
struct DocumentSyncResult {
  /// Monotonic diagnostics revision currently known to the provider for this document.
  std::uint64_t diagnostics_revision = 0;
  /// `true` when updated diagnostics are available to pull via `PullDiagnosticsAsync()`.
  bool has_diagnostics_update = false;

  bool operator==(const DocumentSyncResult&) const = default;
};

/// @brief Request parameters for on-demand pull diagnostics (`LanguageProvider::PullDiagnosticsAsync`).
struct DiagnosticsRequest {
  /// Canonical URI of the target document.
  std::string uri;
  /// Document version expected by the IDE host.
  std::uint64_t document_version = 0;
  /// Previous opaque `result_id` returned by this provider, enabling unchanged short-circuit replies.
  std::optional<std::string> previous_result_id;

  bool operator==(const DiagnosticsRequest&) const = default;
};

/// @brief Response payload returned by `LanguageProvider::PullDiagnosticsAsync` or pushed to `DiagnosticSink`.
struct DiagnosticsReport {
  /// Canonical URI of the target document.
  std::string uri;
  /// Document version for which these diagnostics were computed.
  std::uint64_t document_version = 0;
  /// Opaque revision token passed back in subsequent `DiagnosticsRequest::previous_result_id`.
  std::optional<std::string> result_id;
  /// When `true`, diagnostics match `previous_result_id` and `items` is empty.
  bool unchanged = false;
  /// Full diagnostic list for this provider bucket when `unchanged == false`.
  std::vector<Diagnostic> items;

  bool operator==(const DiagnosticsReport&) const = default;
};

/// @brief Semantic completion item icon kind aligned with LSP `CompletionItemKind`.
enum class CompletionKind : std::uint8_t {
  /// Plain text completion.
  Text = 1,
  /// Member method.
  Method = 2,
  /// Free function.
  Function = 3,
  /// Type constructor.
  Constructor = 4,
  /// Class or struct data field.
  Field = 5,
  /// Local or global variable.
  Variable = 6,
  /// Class type.
  Class = 7,
  /// Interface or abstract protocol.
  Interface = 8,
  /// Namespace, module, or package.
  Module = 9,
  /// Getter/setter property.
  Property = 10,
  /// Enumeration type or enumerator.
  Enum = 13,
  /// Language keyword.
  Keyword = 14,
  /// Tab-stop code snippet.
  Snippet = 15,
  /// File or include path.
  File = 17,
  /// Compile-time constant.
  Constant = 21,
  /// Aggregate struct type.
  Struct = 22,
};

/// @brief Single auto-completion candidate displayed in the editor completion popup.
struct CompletionItem {
  /// Primary candidate label displayed in the popup row.
  std::string label;
  /// Optional short type or function signature shown beside `label`.
  std::string detail;
  /// Optional Markdown documentation displayed in the detail pane.
  std::string documentation;
  /// Text inserted when accepted (falls back to `label` when empty and `text_edit` is absent).
  std::string insert_text;
  /// Optional explicit replacement edit overriding default word replacement.
  std::optional<TextEdit> text_edit;
  /// Semantic kind controlling the candidate icon.
  CompletionKind kind = CompletionKind::Text;
  /// Optional sort key overriding lexicographical ordering by `label`.
  std::string sort_text;
  /// Optional matching string overriding `label` during prefix/fuzzy filtering (LSP `filterText`).
  std::string filter_text;
  /// When `true`, `insert_text` / `text_edit->new_text` uses LSP snippet tab-stop syntax.
  bool is_snippet = false;
  /// Additional non-overlapping edits applied atomically on acceptance (for example auto-inserted `#include`).
  std::vector<TextEdit> additional_text_edits;

  bool operator==(const CompletionItem&) const = default;
};

/// @brief Hover tooltip payload returned by `LanguageProvider::HoverAsync`.
struct HoverInfo {
  /// Markdown-formatted hover documentation.
  std::string markdown;
  /// Optional source range highlighted while the hover popup is open.
  std::optional<TextRange> range;

  bool operator==(const HoverInfo&) const = default;
};

/// @brief Flat outline symbol node (non-recursive so it satisfies PluginKit wire rules).
struct DocumentSymbolEntry {
  /// Symbol display name.
  std::string name;
  /// Optional type signature or qualifier detail.
  std::string detail;
  /// Numeric LSP `SymbolKind` code.
  std::uint32_t kind = 0;
  /// Full symbol range including its body.
  TextRange range;
  /// Identifier range targeted when jumping to the symbol.
  TextRange selection_range;
  /// Zero-based index of the parent entry in the enclosing vector, or `-1` for top-level symbols.
  std::int32_t parent_index = -1;

  bool operator==(const DocumentSymbolEntry&) const = default;
};

/// @brief Cross-file symbol match returned by workspace symbol search (`workspace/symbol`).
struct WorkspaceSymbolEntry {
  /// Symbol display name.
  std::string name;
  /// Optional enclosing namespace, class, or module name.
  std::string container_name;
  /// Numeric LSP `SymbolKind` code.
  std::uint32_t kind = 0;
  /// Target file URI and source range for jumping to the symbol.
  Location location;

  bool operator==(const WorkspaceSymbolEntry&) const = default;
};

/// @brief Symbol anchor returned by call-hierarchy preparation and incoming/outgoing queries.
struct CallHierarchyItem {
  /// Symbol display name (for example function or method name).
  std::string name;
  /// Optional qualifier or signature detail (for example enclosing class or namespace).
  std::string detail;
  /// Numeric LSP `SymbolKind` code (defaults to `12` = Function).
  std::uint32_t kind = 12;
  /// Canonical `VirtualFile` URI containing this symbol.
  std::string uri;
  /// Full symbol source range including its body.
  TextRange range;
  /// Identifier range targeted when jumping to the symbol.
  TextRange selection_range;
  /// Opaque server-supplied JSON payload (LSP `CallHierarchyItem.data`) preserved for follow-up queries.
  std::string opaque_data_json;

  bool operator==(const CallHierarchyItem&) const = default;
};

/// @brief Directed incoming or outgoing call-hierarchy edge with call-site ranges.
struct CallHierarchyCall {
  /// Caller (for incoming calls) or callee (for outgoing calls) symbol descriptor.
  CallHierarchyItem item;
  /// Ranges within the caller body where the call occurs.
  std::vector<TextRange> from_ranges;

  bool operator==(const CallHierarchyCall&) const = default;
};

/// @brief Executable quick-fix or refactoring action returned by `LanguageProvider::CodeActionsAsync`.
struct CodeAction {
  /// User-facing action title shown in the light-bulb menu.
  std::string title;
  /// Hierarchical action kind (for example `"quickfix"`, `"refactor.extract"`).
  std::string kind;
  /// `true` when this action is the preferred automatic fix for the range.
  bool is_preferred = false;
  /// Multi-file edits applied atomically when the user accepts the action.
  std::vector<FileTextEdits> edits;

  bool operator==(const CodeAction&) const = default;
};

/// @brief Inline editor hint rendered beside code (inferred types or parameter names).
struct InlayHint {
  /// Document anchor coordinate where the hint renders.
  TextPosition position;
  /// Rendered hint text.
  std::string label;
  /// Hint classification: `1` = type hint, `2` = parameter name hint.
  std::uint8_t kind = 1;
  /// Whether to insert leading visual padding before `label`.
  bool padding_left = false;
  /// Whether to insert trailing visual padding after `label`.
  bool padding_right = false;

  bool operator==(const InlayHint&) const = default;
};

/// @brief Canonical language-agnostic semantic token classification aligned with LSP 3.17.
enum class SemanticTokenKind : std::uint8_t {
  /// Namespace, package, or module identifier.
  Namespace = 0,
  /// Generic or alias type name.
  Type = 1,
  /// Class type.
  Class = 2,
  /// Enumeration type.
  Enum = 3,
  /// Interface or protocol type.
  Interface = 4,
  /// Aggregate struct type.
  Struct = 5,
  /// Generic or template type parameter.
  TypeParameter = 6,
  /// Function or method parameter.
  Parameter = 7,
  /// Local or global variable.
  Variable = 8,
  /// Member field or property.
  Property = 9,
  /// Enumeration constant member.
  EnumMember = 10,
  /// Free function.
  Function = 11,
  /// Member method.
  Method = 12,
  /// Preprocessor macro.
  Macro = 13,
  /// Language keyword.
  Keyword = 14,
  /// Source comment.
  Comment = 15,
  /// String literal.
  String = 16,
  /// Numeric literal.
  Number = 17,
  /// Operator token.
  Operator = 18,
  /// Attribute, annotation, or decorator.
  Decorator = 19,
};

/// @brief Bitmask constants describing semantic token modifiers aligned with LSP 3.17.
struct SemanticTokenModifiers {
  /// No modifiers set.
  static constexpr std::uint32_t kNone = 0;
  /// Symbol declaration site.
  static constexpr std::uint32_t kDeclaration = 1u << 0;
  /// Symbol definition site.
  static constexpr std::uint32_t kDefinition = 1u << 1;
  /// Immutable or `const` symbol.
  static constexpr std::uint32_t kReadonly = 1u << 2;
  /// Static class/file member.
  static constexpr std::uint32_t kStatic = 1u << 3;
  /// Deprecated symbol (rendered with strikethrough).
  static constexpr std::uint32_t kDeprecated = 1u << 4;
  /// Abstract type or method.
  static constexpr std::uint32_t kAbstract = 1u << 5;
  /// Asynchronous function or callable.
  static constexpr std::uint32_t kAsync = 1u << 6;
  /// Write/mutation access.
  static constexpr std::uint32_t kModification = 1u << 7;
  /// Documentation comment or symbol.
  static constexpr std::uint32_t kDocumentation = 1u << 8;
  /// Standard library or built-in runtime symbol.
  static constexpr std::uint32_t kDefaultLibrary = 1u << 9;
};

/// @brief Single decoded semantic highlight token on a zero-based logical line in UTF-16 columns.
struct SemanticToken {
  /// Zero-based logical line index.
  std::uint32_t line = 0;
  /// Zero-based UTF-16 starting column.
  std::uint32_t start_column = 0;
  /// Token length in UTF-16 code units.
  std::uint32_t length = 0;
  /// Canonical semantic classification.
  SemanticTokenKind kind = SemanticTokenKind::Variable;
  /// Bitwise OR of `SemanticTokenModifiers` flags.
  std::uint32_t modifiers = SemanticTokenModifiers::kNone;

  bool operator==(const SemanticToken&) const = default;
};

/// @brief Semantic access classification for one occurrence returned by `DocumentHighlightsAsync()`.
enum class DocumentHighlightKind : std::uint8_t {
  /// Generic textual occurrence.
  Text = 1,
  /// Read access to the symbol.
  Read = 2,
  /// Write or mutation access to the symbol.
  Write = 3,
};

/// @brief Highlighted same-symbol occurrence within the active document.
struct DocumentHighlight {
  /// Half-open UTF-16 source range of this occurrence.
  TextRange range;
  /// Read/write/text classification.
  DocumentHighlightKind kind = DocumentHighlightKind::Text;

  bool operator==(const DocumentHighlight&) const = default;
};

/// @brief Single parameter entry within a `SignatureInfo` overload signature.
struct ParameterInfo {
  /// Display label for this parameter (either explicit text or slice of `SignatureInfo::label`).
  std::string label;
  /// Optional Markdown or plain-text parameter documentation.
  std::string documentation;
  /// Optional inclusive UTF-16 start offset within `SignatureInfo::label` (when `label_end > label_start`).
  std::uint32_t label_start = 0;
  /// Optional exclusive UTF-16 end offset within `SignatureInfo::label`.
  std::uint32_t label_end = 0;

  bool operator==(const ParameterInfo&) const = default;
};

/// @brief Single function or method overload signature returned by `SignatureHelpAsync()`.
struct SignatureInfo {
  /// Full formatted call signature label.
  std::string label;
  /// Optional Markdown or plain-text overload documentation.
  std::string documentation;
  /// Ordered parameter descriptors for this overload.
  std::vector<ParameterInfo> parameters;
  /// Optional overload-specific active parameter index overriding `SignatureHelp::active_parameter`.
  std::optional<std::uint32_t> active_parameter;

  bool operator==(const SignatureInfo&) const = default;
};

/// @brief Active call signature help response returned by `SignatureHelpAsync()`.
struct SignatureHelp {
  /// Available overload signatures.
  std::vector<SignatureInfo> signatures;
  /// Zero-based index of the currently active signature inside `signatures`.
  std::uint32_t active_signature = 0;
  /// Zero-based index of the currently active parameter inside the active signature.
  std::uint32_t active_parameter = 0;

  bool operator==(const SignatureHelp&) const = default;
};

/// @brief Indentation and whitespace options passed to `FormatDocumentAsync()`.
struct FormattingOptions {
  /// Number of columns per indentation level.
  std::uint32_t tab_size = 2;
  /// `true` to indent with spaces, `false` for literal tab characters.
  bool insert_spaces = true;
  /// `true` to trim trailing whitespace on formatted lines.
  bool trim_trailing_whitespace = true;
  /// `true` to ensure a trailing newline at end of file.
  bool insert_final_newline = false;

  bool operator==(const FormattingOptions&) const = default;
};

// Project System & Debug Adapter DTOs

/// @brief Result returned when probing whether a directory is owned by a `ProjectSystem`.
struct ProjectProbeResult {
  /// `true` when the directory contains a recognized project for this system.
  bool detected = false;
  /// Human-readable project display name when `detected` is `true`.
  std::string project_name;
  /// Confidence score in `[0, 100]` used to order multiple coexisting project systems.
  std::int32_t confidence = 0;
  /// Canonical URIs of matched marker files (for example `file:///repo/CMakeLists.txt`).
  std::vector<std::string> marker_uris;

  bool operator==(const ProjectProbeResult&) const = default;
};

/// @brief Logical build module, library, or executable target within a synchronized project.
struct ProjectModule {
  /// Stable unique module identifier within its `ProjectSystem`.
  std::string id;
  /// User-facing module display name.
  std::string name;
  /// Canonical URI of the module root directory.
  std::string root_uri;
  /// Primary canonical language identifiers compiled inside this module.
  std::vector<std::string> languages;
  /// Canonical URIs of source-code root directories belonging to this module.
  std::vector<std::string> source_root_uris;

  bool operator==(const ProjectModule&) const = default;
};

/// @brief Selectable build configuration or variant (such as Debug/Release or Android product flavor).
struct BuildVariant {
  /// Stable variant identifier.
  std::string id;
  /// User-facing variant name.
  std::string name;
  /// Optional target platform or ABI descriptor (for example `"macos-arm64"`, `"android-arm64-v8a"`).
  std::string target_platform;

  bool operator==(const BuildVariant&) const = default;
};

/// @brief Executable build, test, clean, or packaging task exposed by a `ProjectSystem`.
struct ProjectTask {
  /// Stable task identifier passed to `ProjectSystem::RunTaskAsync()`.
  std::string id;
  /// User-facing task title (for example `"Build"`, `"Run Tests"`).
  std::string name;
  /// Optional `ProjectModule::id` owning this task.
  std::string module_id;
  /// Task category (`"build"`, `"test"`, `"clean"`, `"package"`).
  std::string category;

  bool operator==(const ProjectTask&) const = default;
};

/// @brief Structured compiler, build-tool, or runtime diagnostic emitted by a `ProjectSystem`.
///
/// Preferred over host-side log scraping for project systems and plugins that already produce
/// structured diagnostics (such as Gradle Problems API, Maven/javac/kotlinc parsers, or resolved
/// stack frames whose source files require module-root lookup).
struct BuildDiagnostic {
  /// Canonical `VirtualFile` URI of the referenced source file (empty when unlocated).
  std::string uri;
  /// Zero-based logical line index.
  std::uint32_t line = 0;
  /// Zero-based UTF-16 column index.
  std::uint32_t column = 0;
  /// Diagnostic severity (`Error`, `Warning`, `Information`, or `Hint`).
  DiagnosticSeverity severity = DiagnosticSeverity::Error;
  /// Human-readable diagnostic message displayed in the Build/Run console.
  std::string message;
  /// Optional concise location label (defaults to `<filename>:<line+1>:<column+1>` when empty).
  std::string display_location;

  bool operator==(const BuildDiagnostic&) const = default;
};

/// @brief Runnable target discovered and synthesized by a `ProjectSystem`.
struct RunTarget {
  /// Stable target identifier within its project.
  std::string id;
  /// User-facing target title.
  std::string name;
  /// Associated `ProjectModule::id`.
  std::string module_id;
  /// Optional default `ProjectTask::id` executed by the host before launching.
  std::string build_task_id;
  /// Target kind (`"app"`, `"test"`, `"service"`, or empty for default runnable).
  std::string kind;
  /// `true` when this target can be debugged via `ResolveLaunchAsync()`.
  bool supports_debug = false;

  bool operator==(const RunTarget&) const = default;
};

/// @brief Target execution host, simulator, emulator, physical device, or remote companion.
struct TargetDevice {
  /// Stable unique device identifier.
  std::string id;
  /// User-facing device display name.
  std::string name;
  /// Platform category (`"macos"`, `"windows"`, `"linux"`, `"android"`, `"ios"`, `"web"`, `"remote"`).
  std::string platform;
  /// `true` when the device is currently connected and reachable.
  bool online = true;

  bool operator==(const TargetDevice&) const = default;
};

/// @brief Debug Adapter Protocol (DAP) launch specification produced by a `ProjectSystem` or `DebugProvider`.
struct DapLaunchSpec {
  /// Adapter family identifier (for example `"lldb-dap"`, `"gdb"`, `"jdwp"`).
  std::string adapter_id;
  /// Local adapter executable path when spawning a stdio DAP server.
  std::string adapter_executable;
  /// Command-line arguments forwarded to `adapter_executable`.
  std::vector<std::string> adapter_arguments;
  /// Optional TCP or WebSocket endpoint URI when connecting to an already running or remote adapter.
  std::optional<std::string> remote_endpoint;
  /// Serialized JSON object passed as DAP `launch` or `attach` request arguments.
  std::string launch_arguments_json;

  bool operator==(const DapLaunchSpec&) const = default;
};

/// @brief Execution strategy resolved by `ProjectSystem::ResolveLaunchAsync()`.
enum class LaunchMode : std::uint8_t {
  /// Host launches `LaunchPlan::program` directly for Run and attaches a DAP adapter for Debug.
  LocalExecutable = 0,
  /// Execution is delegated to `ProjectSystem::RunTargetAsync()` (e.g. Android ADB, Web dev server, Makefile, CTest).
  CustomRunner = 1,
};

/// @brief Unified launch plan returned by `ProjectSystem::ResolveLaunchAsync()` for both Run and Debug.
struct LaunchPlan {
  /// Whether the host runs a local binary directly or delegates to `ProjectSystem::RunTargetAsync()`.
  LaunchMode mode = LaunchMode::LocalExecutable;
  /// Local executable path (required when `mode == LaunchMode::LocalExecutable`).
  std::string program;
  /// Default target command-line arguments prepended before user-supplied arguments.
  std::vector<std::string> args;
  /// Default working directory path (local filesystem path).
  std::string cwd;
  /// Default environment variable overrides (user overrides take precedence).
  std::map<std::string, std::string> env;
  /// Optional DAP adapter family (for example `"lldb-dap"`). Empty uses the host's default `DebugProvider`.
  std::string debug_adapter_id;
  /// Optional explicit DAP launch specification for non-local debuggers (such as JDWP or remote adapters).
  std::optional<DapLaunchSpec> custom_debug_spec;

  bool operator==(const LaunchPlan&) const = default;
};

/// @brief User-supplied launch overrides forwarded to `ProjectSystem::RunTargetAsync()` for custom-runner targets.
struct RunTargetOptions {
  /// Command-line arguments (variable-expanded by the host).
  std::vector<std::string> args;
  /// Working directory override (local filesystem path; empty uses the project default).
  std::string cwd;
  /// Environment variable overrides merged on top of the inherited environment.
  std::map<std::string, std::string> env;

  bool operator==(const RunTargetOptions&) const = default;
};

/// @brief Complete synchronized project model returned by `ProjectSystem::SyncAsync()`.
///
/// Multiple `ProjectSnapshot`s may coexist in a single L2 workspace (for example CMake + Android Gradle).
struct ProjectSnapshot {
  /// Project system identifier (for example `"cmake"`, `"mcpp"`, `"gradle"`).
  std::string system_id;
  /// Canonical URI of the project root directory.
  std::string root_uri;
  /// User-facing project name.
  std::string name;
  /// Discovered build modules or targets.
  std::vector<ProjectModule> modules;
  /// Available build variants.
  std::vector<BuildVariant> variants;
  /// Identifier of the currently selected `BuildVariant`.
  std::string active_variant_id;
  /// Executable build/test tasks.
  std::vector<ProjectTask> tasks;
  /// Discovered runnable/debuggable targets.
  std::vector<RunTarget> run_targets;
  /// Language environment descriptors forwarded to matching `LanguageProvider`s.
  std::vector<LanguageWorkspaceEnv> language_envs;

  bool operator==(const ProjectSnapshot&) const = default;
};

// Test Explorer & Runner DTOs

/// @brief Structural classification of a node returned by `TestProvider::DiscoverTestsAsync()`.
enum class TestNodeKind : std::uint8_t {
  /// Container group holding child suites or test cases.
  Suite = 0,
  /// Executable leaf test case.
  Case = 1,
};

/// @brief Live execution status of a discovered test suite or test case.
enum class TestStatus : std::uint8_t {
  /// Not yet executed in the current session.
  Unknown = 0,
  /// Queued for execution in an active test run.
  Queued = 1,
  /// Currently executing.
  Running = 2,
  /// Completed and passed.
  Passed = 3,
  /// Completed with one or more failed assertions or non-zero exit code.
  Failed = 4,
  /// Skipped or disabled by test framework filter.
  Skipped = 5,
  /// Aborted due to runner crash, build failure, or harness error.
  Errored = 6,
};

/// @brief Single discovered test suite or test case (flat parent-indexed for PluginKit wire rules).
struct TestItem {
  /// Stable unique identifier within the owning `TestProvider` (for example `"ctest::ide_test_git_workflows"`).
  std::string id;
  /// Identifier of the parent suite within the same provider (`""` for top-level roots).
  std::string parent_id;
  /// Human-readable display label shown in the Testing panel tree.
  std::string label;
  /// Suite container vs executable leaf test case.
  TestNodeKind kind = TestNodeKind::Case;
  /// Optional canonical `VirtualFile` URI of the test declaration or `CMakeLists.txt` definition.
  std::string source_uri;
  /// Zero-based line index inside `source_uri` for click/double-click navigation.
  std::uint32_t source_line = 0;
  /// `true` when this item can be launched under a debugger via `TestProvider::ResolveDebugLaunchAsync()`.
  bool can_debug = false;

  bool operator==(const TestItem&) const = default;
};

/// @brief Streaming status and log update delivered to `TestResultSink::OnTestUpdateAsync()`.
struct TestRunUpdate {
  /// Target `TestItem::id` receiving this update (or empty for run-level output).
  std::string test_id;
  /// Current or terminal execution status.
  TestStatus status = TestStatus::Running;
  /// Measured duration in milliseconds (populated upon completion).
  std::int64_t duration_ms = 0;
  /// Concise failure or status summary shown alongside the test row.
  std::string message;
  /// Incremental stdout/stderr chunk appended to this test's output log.
  std::string output_chunk;
  /// Optional failure source location for direct jump-to-failure.
  std::optional<Location> failure_location;

  bool operator==(const TestRunUpdate&) const = default;
};

// Project Template & New Project Wizard DTOs

/// @brief Input control kind rendered by the host New Project Wizard for a template option.
enum class ProjectTemplateOptionKind : std::uint8_t {
  /// Single-line text input (for example project ID, C++ namespace, or custom package spec).
  Text = 0,
  /// Boolean toggle switch (default/value represented as `"true"` or `"false"`).
  Bool = 1,
  /// Single-choice selector (segmented control when <= 3 choices, dropdown select otherwise).
  Choice = 2,
  /// Multi-choice chip selector (default/value represented as comma-separated choice values).
  MultiChoice = 3,
};

/// @brief Single selectable choice for `ProjectTemplateOptionKind::Choice` or `MultiChoice`.
struct ProjectTemplateOptionChoice {
  /// Machine-readable value sent in `CreateProjectRequest::option_values`.
  std::string value;
  /// Localized human-readable label displayed in the wizard.
  std::string label;

  bool operator==(const ProjectTemplateOptionChoice&) const = default;
};

/// @brief Dynamic parameter declared by a `ProjectTemplateDescriptor` and rendered generically by the host wizard.
struct ProjectTemplateOption {
  /// Stable option key (for example `"build_system"`, `"platforms"`, `"vcs"`, `"cpp_standard"`).
  std::string id;
  /// Localized field label shown beside or above the control.
  std::string label;
  /// Optional helper caption or placeholder hint.
  std::string description;
  /// Control type determining how the host renders and encodes this option.
  ProjectTemplateOptionKind kind = ProjectTemplateOptionKind::Text;
  /// Default encoded value (`"true"`/`"false"` for `Bool`, comma-separated values for `MultiChoice`).
  std::string default_value;
  /// Ordered choice list for `Choice` and `MultiChoice` options.
  std::vector<ProjectTemplateOptionChoice> choices;
  /// When `true`, an empty value prevents project creation.
  bool required = false;
  /// When `true`, folded under the collapsible "Advanced Options" section by default.
  bool advanced = false;

  bool operator==(const ProjectTemplateOption&) const = default;
};

/// @brief Metadata and configurable option schema describing one project template.
struct ProjectTemplateDescriptor {
  /// Stable unique template identifier within its owning `ProjectTemplateProvider` (for example `"mcpp.bin"`).
  std::string id;
  /// Localized display name (for example `"mcpp Application"`).
  std::string name;
  /// Grouping category label (for example `"C++"`, `"HuxerUI"`).
  std::string category;
  /// Concise one- or two-sentence summary shown above the wizard form.
  std::string description;
  /// Logical IDE icon identifier used when no packaged plugin icon overrides it.
  std::string icon_id;
  /// Compact visual badges (for example `{"C++23", "Modules"}` or `{"CMake"}`).
  std::vector<std::string> tags;
  /// Ordering priority (higher appears earlier in the template list).
  std::int32_t priority = 50;
  /// Suggested initial project/directory name (for example `"hello_mcpp"`).
  std::string default_project_name;
  /// Dynamic template-specific configuration fields rendered by the wizard.
  std::vector<ProjectTemplateOption> options;

  bool operator==(const ProjectTemplateDescriptor&) const = default;
};

/// @brief Parameters passed to `ProjectTemplateProvider::CreateProjectAsync()`.
struct CreateProjectRequest {
  /// Target `ProjectTemplateDescriptor::id` selected by the user.
  std::string template_id;
  /// Validated project and target subdirectory name (for example `"my_app"`).
  std::string project_name;
  /// Canonical `file://` URI of the parent directory inside which `<project_name>` will be created.
  std::string parent_directory_uri;
  /// Encoded option values keyed by `ProjectTemplateOption::id`.
  std::map<std::string, std::string> option_values;

  bool operator==(const CreateProjectRequest&) const = default;
};

/// @brief Outcome returned by `ProjectTemplateProvider::CreateProjectAsync()`.
struct CreateProjectResult {
  /// `true` when the project directory was generated successfully.
  bool succeeded = false;
  /// Canonical `file://` URI of the newly created project root directory.
  std::string created_directory_uri;
  /// Optional canonical `file://` URIs of entry files to open immediately in the editor.
  std::vector<std::string> open_file_uris;
  /// Concise human-readable error message when `succeeded == false`.
  std::string error_message;

  bool operator==(const CreateProjectResult&) const = default;
};

} // namespace huxerui::ide::sdk

namespace huxerui::ide {

/// @brief Re-exported host alias for `sdk::DocumentChange`.
using sdk::DocumentChange;
/// @brief Re-exported host alias for `sdk::ProjectSnapshot`.
using sdk::ProjectSnapshot;
/// @brief Re-exported host alias for `sdk::TextEdit`.
using sdk::TextEdit;
/// @brief Re-exported host alias for `sdk::TextPosition`.
using sdk::TextPosition;
/// @brief Re-exported host alias for `sdk::TextRange`.
using sdk::TextRange;

} // namespace huxerui::ide

#endif // HUXERUI_IDE_TYPES_H
