#pragma once

/// @file
/// @brief Headless Debug Adapter Protocol (DAP) manager, breakpoint store, variable inspection,
///        watch expressions, and Debug Console model (`DebugManager`).
///
/// Completely debugger-, language-, and brand-agnostic: host applications and external plugins
/// register `sdk::DebugProvider` adapters (such as `lldb-dap`, `gdb`, `codelldb`, `debugpy`,
/// or `jdwp`) and synthesize launch specs via `sdk::ProjectSystem::PrepareDebugAsync()`.
/// Intentionally excludes `<huxerui/view.h>` so headless services and tests link with zero UI
/// dependencies.
///
/// @see huxerui/ide/contracts.h
/// @see huxerui/ide/project.h
/// @see huxerui/ide/app.h

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <huxerui/ide/contracts.h>
#include <huxerui/ide/document.h>
#include <huxerui/ide/project.h>
#include <huxerui/ide/storage.h>
#include <huxerui/ide/subscription.h>
#include <huxerui/ide/types.h>
#include <huxerui/ide/workspace.h>
#include <huxerui/state.h>
#include <huxerui/task.h>

namespace huxerui::ide {

// ---------------------------------------------------------------------------
// Lifecycle & Console Classifications
// ---------------------------------------------------------------------------

/// @brief Operational lifecycle status of the active DAP debug session managed by `DebugManager`.
enum class DebugSessionStatus : std::uint8_t {
  /// No debug session is running.
  Idle = 0,
  /// Executing the target's prerequisite build task before launching the adapter.
  Building = 1,
  /// Spawning the debug adapter and completing DAP `initialize` / `launch` / `configurationDone`.
  Starting = 2,
  /// Target process is actively executing under debugger supervision.
  Running = 3,
  /// Target process is paused (breakpoint, step completion, exception, or pause request).
  Paused = 4,
  /// Sending DAP `disconnect` and cleaning up the debug adapter and debuggee process tree.
  Terminating = 5,
};

/// @brief Semantic classification for one line in the Debug Console.
enum class DebugConsoleCategory : std::uint8_t {
  /// Debugger lifecycle or informational message (`"console"`).
  Console = 0,
  /// Target process standard output (`"stdout"`).
  Stdout = 1,
  /// Target process standard error (`"stderr"`).
  Stderr = 2,
  /// User-submitted REPL expression (`> expr`).
  Input = 3,
  /// Evaluated REPL expression result.
  Result = 4,
  /// Adapter or evaluation error message.
  Error = 5,
};

// ---------------------------------------------------------------------------
// Provider Metadata & Debug Domain Models
// ---------------------------------------------------------------------------

/// @brief Static metadata describing a registered `sdk::DebugProvider`.
struct DebugProviderDescriptor {
  /// Unique provider identifier (for example `"host.debug.lldb-dap"`).
  std::string provider_id;
  /// Human-readable display name (for example `"LLDB DAP"`).
  std::string display_name;
  /// Adapter family identifiers handled by this provider (for example `{"lldb-dap"}`).
  std::vector<std::string> adapter_ids;
  /// Priority ordering when multiple providers match the same `adapter_id` (higher wins).
  std::int32_t priority = 50;
  /// Optional owning plugin identifier enabling bulk cleanup via `UnregisterPlugin()`.
  std::string plugin_id;

  bool operator==(const DebugProviderDescriptor&) const = default;
};

/// @brief Source-line breakpoint persisted per workspace and synchronized with active DAP sessions.
struct DebugBreakpoint {
  /// Stable host-assigned monotonic identifier.
  std::uint64_t id = 0;
  /// Canonical `VirtualFile` URI of the source file containing this breakpoint.
  std::string uri;
  /// Zero-based logical line index requested by the user (adjusted on document line insertions/deletions).
  std::uint32_t line = 0;
  /// `true` when the breakpoint is active and sent to the debug adapter.
  bool enabled = true;
  /// Optional boolean condition expression evaluated by the debug adapter before pausing.
  std::string condition;
  /// Optional hit-count condition expression (for example `"> 5"` or `"3"`).
  std::string hit_condition;
  /// Optional logpoint message template; when non-empty the debugger logs instead of pausing.
  std::string log_message;
  /// Runtime flag set by the debug adapter when the breakpoint is bound to executable code.
  bool verified = false;
  /// Optional zero-based line actually bound by the debug adapter when adjusted from `line`.
  std::optional<std::uint32_t> verified_line;
  /// Optional status or unverified reason reported by the debug adapter.
  std::string message;

  bool operator==(const DebugBreakpoint&) const = default;
};

/// @brief Single thread reported by the debug adapter via DAP `threads`.
struct DebugThread {
  /// Adapter-assigned numeric thread identifier.
  std::int64_t id = 0;
  /// Human-readable thread name.
  std::string name;
  /// `true` when this thread triggered or owns the active stop event.
  bool stopped = false;

  bool operator==(const DebugThread&) const = default;
};

/// @brief Single call-stack frame reported by DAP `stackTrace`.
struct DebugStackFrame {
  /// Adapter-assigned stack frame identifier used for `scopes` and `evaluate` requests.
  std::int64_t id = 0;
  /// Function or frame display name.
  std::string name;
  /// Canonical `file://` URI of the frame's source file when available locally.
  std::string source_uri;
  /// Short display name for the source file (or module fallback when source is absent).
  std::string source_name;
  /// Zero-based logical line index within `source_uri`.
  std::uint32_t line = 0;
  /// Zero-based column index within `source_uri`.
  std::uint32_t column = 0;
  /// Optional shared library or binary module name.
  std::string module_name;
  /// DAP presentation hint (`"normal"`, `"label"`, or `"subtle"` for runtime/system frames).
  std::string presentation_hint;

  bool operator==(const DebugStackFrame&) const = default;
};

/// @brief Variable scope (such as `Locals`, `Arguments`, `Globals`, `Registers`) for the active frame.
struct DebugScope {
  /// User-facing scope title.
  std::string name;
  /// DAP `variablesReference` handle used to fetch child `DebugVariable`s.
  std::int64_t variables_reference = 0;
  /// `true` when fetching this scope may be slow and should defer until explicitly expanded.
  bool expensive = false;
  /// Optional DAP presentation hint (`"locals"`, `"arguments"`, `"registers"`, etc.).
  std::string presentation_hint;

  bool operator==(const DebugScope&) const = default;
};

/// @brief Single inspected variable or child member returned by DAP `variables`.
struct DebugVariable {
  /// Variable or field name.
  std::string name;
  /// Formatted value summary reported by the debug adapter.
  std::string value;
  /// Optional static or dynamic type string.
  std::string type;
  /// Optional evaluatable expression suitable for Watch or Copy Expression actions.
  std::string evaluate_name;
  /// Non-zero handle when this variable has expandable structured children.
  std::int64_t variables_reference = 0;
  /// Optional count of named child fields.
  std::uint32_t named_variables = 0;
  /// Optional count of indexed child elements.
  std::uint32_t indexed_variables = 0;

  bool operator==(const DebugVariable&) const = default;
};

/// @brief User-defined watch expression automatically re-evaluated on every pause or frame switch.
struct DebugWatchExpression {
  /// Stable host-assigned watch identifier.
  std::uint64_t id = 0;
  /// Source expression to evaluate in the active stack frame.
  std::string expression;
  /// Latest formatted evaluation value (empty when idle or failed).
  std::string value;
  /// Optional evaluated type name.
  std::string type;
  /// Optional non-zero handle allowing lazy tree expansion of structured watch values.
  std::int64_t variables_reference = 0;
  /// Error description when the latest evaluation failed.
  std::string error;
  /// `true` while an evaluation request is currently in flight.
  bool evaluating = false;

  bool operator==(const DebugWatchExpression&) const = default;
};

/// @brief Result of a single DAP `evaluate` request (used by hover evaluation, watches, and REPL).
struct DebugEvaluationResult {
  /// Formatted value string returned by the adapter.
  std::string value;
  /// Optional evaluated type string.
  std::string type;
  /// Non-zero handle if the result contains expandable children.
  std::int64_t variables_reference = 0;

  bool operator==(const DebugEvaluationResult&) const = default;
};

/// @brief Single entry rendered in the Debug Console output list.
struct DebugConsoleEntry {
  /// Monotonic entry sequence identifier.
  std::uint64_t id = 0;
  /// Entry category determining color and prefix formatting.
  DebugConsoleCategory category = DebugConsoleCategory::Console;
  /// UTF-8 log or result text (ANSI escapes stripped).
  std::string text;
  /// Optional canonical `file://` URI attached to this output event for click-to-navigate.
  std::string source_uri;
  /// Optional zero-based source line within `source_uri`.
  std::uint32_t line = 0;

  bool operator==(const DebugConsoleEntry&) const = default;
};

/// @brief Immutable observable snapshot published by `DebugManager`.
struct DebugServiceSnapshot {
  /// Current operational status of the debug session.
  DebugSessionStatus status = DebugSessionStatus::Idle;
  /// User-facing title for the active session (typically the active `RunConfig::name`).
  std::string session_title;
  /// Active adapter identifier (for example `"lldb-dap"`).
  std::string adapter_id;
  /// DAP stop reason when paused (for example `"breakpoint"`, `"step"`, `"pause"`, `"exception"`).
  std::string stop_reason;
  /// Optional human-readable description attached to the latest stop event.
  std::string stop_description;
  /// Currently selected thread identifier (`0` when idle or unavailable).
  std::int64_t active_thread_id = 0;
  /// Currently selected stack frame identifier (`0` when idle or unavailable).
  std::int64_t active_frame_id = 0;
  /// Full metadata for the currently selected stack frame when paused.
  std::optional<DebugStackFrame> active_frame;
  /// Threads reported for the active session.
  std::vector<DebugThread> threads;
  /// Stack frames for `active_thread_id`.
  std::vector<DebugStackFrame> frames;
  /// Scopes for `active_frame_id`.
  std::vector<DebugScope> scopes;
  /// Cached child variables keyed by parent `variables_reference` (scopes and expanded variables).
  std::map<std::int64_t, std::vector<DebugVariable>> variables_by_ref;
  /// User-defined watch expressions and their latest values.
  std::vector<DebugWatchExpression> watches;
  /// Buffered Debug Console output and REPL history entries.
  std::vector<DebugConsoleEntry> console_entries;
  /// Latest session or adapter launch error message (empty when healthy).
  std::string last_error;
  /// Monotonic counter bumped whenever breakpoints or their verification state change.
  std::uint64_t breakpoints_revision = 0;

  bool operator==(const DebugServiceSnapshot&) const = default;
};

// ---------------------------------------------------------------------------
// DebugManager
// ---------------------------------------------------------------------------

/// @brief Coordinates DAP debug adapters, breakpoints, execution stepping, call stacks,
///        lazy variable trees, watches, and Debug Console evaluation across the workbench.
class DebugManager final {
public:
  /// @brief Constructs a `DebugManager` wired to core workspace, document, and project services.
  /// @param workspace Shared `WorkspaceService` supplying the active workspace root for persistence.
  /// @param documents Shared `DocumentManager` used to track document edits for breakpoint shifting.
  /// @param projects Shared `ProjectManager` used for pre-launch builds and `PrepareDebugAsync()`.
  DebugManager(
      std::shared_ptr<WorkspaceService> workspace,
      std::shared_ptr<DocumentManager> documents,
      std::shared_ptr<ProjectManager> projects
  );
  DebugManager(const DebugManager&) = delete;
  DebugManager& operator=(const DebugManager&) = delete;
  ~DebugManager();

  // -- Runtime Binding & Configuration -------------------------------------

  /// @brief Binds the owning application `TaskScope` so background DAP I/O marshals onto the UI thread.
  /// @param scope Active UI-thread `TaskScope`.
  void BindTaskScope(TaskScope scope);

  /// @brief Attaches the persistent `IdeStateStore` used to save/restore workspace breakpoints and watches.
  /// @param store Shared persistent state store.
  void AttachStateStore(std::shared_ptr<IdeStateStore> store);

  /// @brief Registers a callback invoked when the debugger stops on a source frame and requests navigation.
  /// @param callback Callback receiving target canonical `file://` URI and zero-based `TextPosition`.
  void SetSourceNavigator(std::function<void(std::string uri, TextPosition position)> callback);

  /// @brief Registers a callback receiving raw adapter diagnostic logs (stderr / lifecycle diagnostics).
  /// @param callback Log sink receiving subsystem source, message line, and error flag.
  void SetDiagnosticLogger(std::function<void(std::string_view source, std::string message, bool is_error)> callback);

  /// @brief Configures whether `StartActiveProjectAsync()` runs the target's `build_task_id` first.
  /// @param enabled `true` (default) to build before launching DAP, `false` to launch immediately.
  void SetBuildBeforeLaunch(bool enabled);

  /// @brief Reports whether automatic pre-launch build is enabled.
  /// @return `true` when pre-launch build is active.
  bool IsBuildBeforeLaunchEnabled() const noexcept;

  // -- DebugProvider Registration ------------------------------------------

  /// @brief Registers a `sdk::DebugProvider` responsible for resolving one or more DAP adapter IDs.
  /// @param descriptor Provider metadata including supported `adapter_ids` and priority.
  /// @param provider Shared `sdk::DebugProvider` instance (ignored when null).
  /// @param availability_probe Optional synchronous probe indicating host availability.
  void RegisterProvider(
      DebugProviderDescriptor descriptor,
      std::shared_ptr<sdk::DebugProvider> provider,
      std::function<bool()> availability_probe = {}
  );

  /// @brief Unregisters a `DebugProvider` by `provider_id`.
  /// @param provider_id Registered provider identifier.
  /// @return `true` if a provider was removed.
  bool UnregisterProvider(std::string_view provider_id);

  /// @brief Unregisters all `DebugProvider`s owned by `plugin_id`.
  /// @param plugin_id Owning plugin identifier.
  /// @return Number of providers removed.
  std::size_t UnregisterPlugin(std::string_view plugin_id);

  /// @brief Lists metadata for all registered `DebugProvider`s sorted by descending priority.
  /// @return Ordered vector of `DebugProviderDescriptor`.
  std::vector<DebugProviderDescriptor> RegisteredProviders() const;

  // -- Session Launch & Execution Controls ---------------------------------

  /// @brief Reports whether the currently active project run configuration supports debugging on this host.
  /// @return `true` when debugging can be initiated.
  bool CanDebugActiveProject() const;

  /// @brief Starts a debug session for the active project run configuration (optionally building first).
  /// @return Lazy `Task` resolving to success once the DAP handshake completes, or an `IoError`.
  Task<IoResult<void>> StartActiveProjectAsync();

  /// @brief Starts a DAP debug session directly from a `sdk::DapLaunchSpec`.
  ///
  /// When `spec.adapter_executable` is empty or relative, consults registered `sdk::DebugProvider`s
  /// for `spec.adapter_id` to resolve the host adapter path and defaults before spawning.
  ///
  /// @param spec DAP launch specification (adapter ID, executable/endpoint, launch JSON).
  /// @param session_title Optional human-readable session title shown in the workbench.
  /// @return Lazy `Task` resolving to success once the DAP handshake completes, or an `IoError`.
  Task<IoResult<void>> StartSessionAsync(sdk::DapLaunchSpec spec, std::string session_title = {});

  /// @brief Resumes execution of the paused debuggee (`continue`).
  /// @return Lazy `Task` resolving to success or an `IoError`.
  Task<IoResult<void>> ContinueAsync();

  /// @brief Requests the running debuggee to pause (`pause`).
  /// @return Lazy `Task` resolving to success or an `IoError`.
  Task<IoResult<void>> PauseAsync();

  /// @brief Executes a single source-line step over (`next`).
  /// @return Lazy `Task` resolving to success or an `IoError`.
  Task<IoResult<void>> StepOverAsync();

  /// @brief Executes a single step into (`stepIn`).
  /// @return Lazy `Task` resolving to success or an `IoError`.
  Task<IoResult<void>> StepIntoAsync();

  /// @brief Executes a step out of the current function (`stepOut`).
  /// @return Lazy `Task` resolving to success or an `IoError`.
  Task<IoResult<void>> StepOutAsync();

  /// @brief Restarts the current debug session using the last resolved launch specification.
  /// @return Lazy `Task` resolving to success or an `IoError`.
  Task<IoResult<void>> RestartAsync();

  /// @brief Disconnects and terminates the active debug session cleanly.
  /// @return Lazy `Task` completing once the adapter and debuggee process tree have exited.
  Task<void> StopAsync();

  // -- Breakpoint Management -----------------------------------------------

  /// @brief Toggles a breakpoint at `(uri, line)`: removes existing breakpoint on that line or adds a new one.
  /// @param uri Canonical document URI.
  /// @param line Zero-based logical line index.
  /// @return `true` if a breakpoint was added, `false` if an existing one was removed.
  bool ToggleBreakpoint(std::string_view uri, std::uint32_t line);

  /// @brief Adds a new breakpoint or replaces an existing breakpoint sharing `(uri, line)`.
  /// @param breakpoint Breakpoint payload (`id` is assigned automatically when `0`).
  /// @return Stored `DebugBreakpoint` with assigned `id`.
  DebugBreakpoint AddOrUpdateBreakpoint(DebugBreakpoint breakpoint);

  /// @brief Enables or disables a breakpoint by identifier and hot-syncs if a session is active.
  /// @param id Breakpoint identifier.
  /// @param enabled Target enabled state.
  /// @return `true` if the breakpoint existed and changed state.
  bool SetBreakpointEnabled(std::uint64_t id, bool enabled);

  /// @brief Updates optional condition, hit-count, and logpoint message on a breakpoint and hot-syncs.
  /// @param id Breakpoint identifier.
  /// @param condition Optional boolean condition expression.
  /// @param hit_condition Optional hit-count condition expression.
  /// @param log_message Optional logpoint message template.
  /// @return `true` if the breakpoint was found and updated.
  bool SetBreakpointCondition(
      std::uint64_t id,
      std::string condition,
      std::string hit_condition = {},
      std::string log_message = {}
  );

  /// @brief Removes a single breakpoint by identifier.
  /// @param id Breakpoint identifier.
  /// @return `true` if removed.
  bool RemoveBreakpoint(std::uint64_t id);

  /// @brief Enables or disables every breakpoint in the active workspace.
  /// @param enabled Target enabled state for all breakpoints.
  void SetAllBreakpointsEnabled(bool enabled);

  /// @brief Removes all breakpoints in the active workspace.
  void ClearAllBreakpoints();

  /// @brief Returns all breakpoints registered for `uri`, ordered by ascending line number.
  /// @param uri Canonical document URI.
  /// @return Ordered snapshot vector of `DebugBreakpoint`s.
  std::vector<DebugBreakpoint> BreakpointsForUri(std::string_view uri) const;

  /// @brief Returns all breakpoints across the active workspace ordered by URI then line.
  /// @return Ordered snapshot vector of `DebugBreakpoint`s.
  std::vector<DebugBreakpoint> AllBreakpoints() const;

  // -- Stack, Variables, Watches & Debug Console ---------------------------

  /// @brief Switches the inspected thread and refreshes its call stack, scopes, locals, and watches.
  /// @param thread_id Target `DebugThread::id`.
  /// @return Lazy `Task` completing once the thread context is refreshed.
  Task<void> SelectThreadAsync(std::int64_t thread_id);

  /// @brief Switches the inspected stack frame, refreshes scopes/locals/watches, and navigates to its source line.
  /// @param frame_id Target `DebugStackFrame::id`.
  /// @return Lazy `Task` completing once the frame context is refreshed.
  Task<void> SelectFrameAsync(std::int64_t frame_id);

  /// @brief Lazily fetches child variables for an expandable scope or structured `DebugVariable`.
  /// @param variables_reference Positive `variables_reference` handle returned by the adapter.
  /// @return Lazy `Task` resolving to the fetched child variables.
  Task<std::vector<DebugVariable>> ExpandVariableAsync(std::int64_t variables_reference);

  /// @brief Removes cached expanded children for `variables_reference` when collapsed in the UI.
  /// @param variables_reference Handle previously passed to `ExpandVariableAsync()`.
  void CollapseVariable(std::int64_t variables_reference);

  /// @brief Evaluates an arbitrary expression in the active stack frame via DAP `evaluate`.
  /// @param expression Language expression to evaluate.
  /// @param context DAP evaluation context (`"hover"`, `"watch"`, or `"repl"`).
  /// @return Lazy `Task` resolving to `DebugEvaluationResult` or an `IoError`.
  Task<IoResult<DebugEvaluationResult>> EvaluateAsync(std::string expression, std::string context = "repl");

  /// @brief Adds a new watch expression and evaluates it immediately when paused.
  /// @param expression Source expression to watch.
  /// @return Assigned watch identifier (`0` if `expression` is empty).
  std::uint64_t AddWatch(std::string expression);

  /// @brief Updates the expression text of an existing watch entry.
  /// @param id Watch identifier.
  /// @param expression Replacement expression string.
  /// @return `true` if updated.
  bool UpdateWatch(std::uint64_t id, std::string expression);

  /// @brief Removes a watch expression by identifier.
  /// @param id Watch identifier.
  /// @return `true` if removed.
  bool RemoveWatch(std::uint64_t id);

  /// @brief Appends an expression to the Debug Console and evaluates it in `"repl"` context.
  /// @param expression Expression entered in the Debug Console input box.
  /// @return Lazy `Task` completing once the evaluation result or error is logged.
  Task<void> SubmitConsoleExpressionAsync(std::string expression);

  /// @brief Clears all buffered entries in the Debug Console.
  void ClearConsole();

  // -- Workspace & Document Lifecycle Hooks --------------------------------

  /// @brief Adjusts stored breakpoint line numbers in response to incremental `DocumentEventBus` edits.
  /// @param evt Document event emitted by `DocumentManager`.
  void HandleDocumentEvent(const DocumentEvent& evt);

  /// @brief Stops any active debug session and restores persisted breakpoints and watches for the current workspace.
  /// @return Lazy `Task` completing once persistence load finishes.
  Task<void> ResetAndRestoreForWorkspaceAsync();

  // -- Snapshots & Event Subscriptions -------------------------------------

  /// @brief Returns a thread-safe copy of the latest `DebugServiceSnapshot`.
  /// @return Immutable snapshot copy.
  DebugServiceSnapshot Snapshot() const;

  /// @brief Returns the reactive `State<DebugServiceSnapshot>` for HuxerUI composable observation.
  /// @return Observable debug service snapshot.
  State<DebugServiceSnapshot> ObservableSnapshot() const;

  /// @brief Subscribes to breakpoint additions, removals, moves, or verification updates.
  /// @param listener Callback invoked with the affected canonical URI (or empty when global).
  /// @return Move-only RAII `IdeSubscription` cancelling the registration on destruction or `Reset()`.
  IdeSubscription SubscribeBreakpointsChanged(std::function<void(std::string_view uri)> listener);

  /// @brief Subscribes to active stopped-frame changes (fires with `std::nullopt` when running or idle).
  /// @param listener Callback invoked whenever `active_frame` changes.
  /// @return Move-only RAII `IdeSubscription` cancelling the registration on destruction or `Reset()`.
  IdeSubscription SubscribeStoppedFrameChanged(
      std::function<void(const std::optional<DebugStackFrame>&)> listener
  );

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

} // namespace huxerui::ide
