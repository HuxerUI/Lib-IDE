#pragma once

/// @file
/// @brief Domain-agnostic project manager, streaming subprocess execution helpers, and build log diagnostics.
///
/// Orchestrates `0..N` coexisting `sdk::ProjectSystem` implementations (both built-in host systems
/// such as CMake, HuxerUI CLI, or Makefile and future `Lib-PluginKit` worker plugins such as Gradle),
/// promotes directory workspaces to `WorkspaceMode::L2_Projects`, streams build/run output with clickable
/// compiler error links, manages cooperative process-tree cancellation, and publishes aggregated
/// `LanguageWorkspaceEnv` updates for downstream language servers.
///
/// @see huxerui/ide/contracts.h
/// @see huxerui/ide/workspace.h
/// @see huxerui/ide/app.h

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <huxerui/ide/contracts.h>
#include <huxerui/ide/types.h>
#include <huxerui/ide/workspace.h>
#include <huxerui/state.h>
#include <huxerui/task.h>

namespace huxerui::ide {

// ---------------------------------------------------------------------------
// Cooperative Streaming Subprocess Execution (Public Facade over libs/process)
// ---------------------------------------------------------------------------

/// @brief Specification for launching an external build tool, CLI, or compiled executable.
struct IdeProcessSpec {
  /// Executable basename (searched on `PATH`) or explicit filesystem path.
  std::string executable;
  /// Command-line arguments passed after `argv[0]`.
  std::vector<std::string> arguments;
  /// Optional working directory path (inherits parent CWD when absent).
  std::optional<std::string> working_directory;
  /// Environment variables overlaid onto (or replacing) the inherited process environment.
  std::map<std::string, std::string> environment;
  /// When `true`, starts from an empty environment containing only `environment` entries.
  bool clear_environment = false;
  /// Optional timeout in milliseconds (`0` disables timeout).
  std::int64_t timeout_ms = 0;
};

/// @brief Thread-safe cooperative cancellation handle shared between `ProjectManager::StopActive()`
///        and in-flight `RunProcessStreamingAsync()` invocations.
class IdeProcessCancelToken final {
public:
  IdeProcessCancelToken();
  IdeProcessCancelToken(const IdeProcessCancelToken&) = delete;
  IdeProcessCancelToken& operator=(const IdeProcessCancelToken&) = delete;
  ~IdeProcessCancelToken();

  /// @brief Signals cancellation and immediately invokes all registered process-termination callbacks.
  void Cancel() noexcept;

  /// @brief Reports whether cancellation has been requested.
  /// @return `true` once `Cancel()` has been called.
  bool IsCancelled() const noexcept;

  /// @brief Registers a callback executed immediately on `Cancel()` (or synchronously if already cancelled).
  /// @param callback Termination hook (must not throw).
  /// @return Registration token passed to `RemoveCallback()` on normal completion.
  std::uint64_t AddCallback(std::function<void()> callback);

  /// @brief Unregisters a previously installed cancellation callback.
  /// @param token Token returned by `AddCallback()`.
  void RemoveCallback(std::uint64_t token) noexcept;

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

/// @brief Reports whether the current platform supports spawning local build/run subprocesses.
/// @return `true` on macOS, Windows, Linux, and Android; `false` on iOS and Web.
bool IsSubprocessSupported() noexcept;

/// @brief Spawns a subprocess, streams stdout/stderr live to `output`, and terminates the entire
///        process tree immediately if `cancel` is triggered or `spec.timeout_ms` expires.
/// @param spec Command, arguments, working directory, environment, and optional timeout.
/// @param output Optional receiver receiving UTF-8 output chunks on the owning task thread.
/// @param cancel Optional cooperative cancellation token wired to `ProjectManager::StopActive()`.
/// @return Lazy `Task` resolving to the process exit code (`0` on success), or an `IoError`
///         (`IoErrorCode::Unsupported` on iOS/Web, `IoErrorCode::Timeout` on timeout).
Task<IoResult<std::int32_t>> RunProcessStreamingAsync(
    IdeProcessSpec spec,
    std::shared_ptr<sdk::OutputSink> output = nullptr,
    std::shared_ptr<IdeProcessCancelToken> cancel = nullptr
);

/// @brief Runs a short-lived command (such as `huxerui devices` or `cmake --version`) and captures stdout.
/// @param spec Command specification (`timeout_ms` defaults to 15 seconds when `0`).
/// @param max_output_bytes Per-stream RAM capture cap (default `4 MiB`).
/// @return Lazy `Task` resolving to captured stdout text when exit code is `0`, or an `IoError`.
Task<IoResult<std::string>> RunProcessCaptureAsync(
    IdeProcessSpec spec,
    std::size_t max_output_bytes = 4 * 1024 * 1024
);

// ---------------------------------------------------------------------------
// Build / Run Output Diagnostics & Log Parsing
// ---------------------------------------------------------------------------

/// @brief Classification of one formatted line in the Build & Run output log.
enum class BuildLogSeverity : std::uint8_t {
  /// Standard build or program output line.
  Info = 0,
  /// Command invocation banner (`$ cmake --build ...`).
  Command = 1,
  /// Compiler, linker, or build-system warning line.
  Warning = 2,
  /// Compiler, linker, or build-system error line.
  Error = 3,
};

/// @brief Clickable source location parsed from a compiler, linker, or build-system diagnostic line.
struct BuildDiagnosticLink {
  /// Canonical `file://` URI of the referenced source file.
  std::string uri;
  /// Zero-based logical line index ready for `IdeRuntime::OpenFileAtPositionAsync()`.
  std::uint32_t line = 0;
  /// Zero-based UTF-16 column index.
  std::uint32_t column = 0;
  /// Diagnostic severity extracted from the log line.
  BuildLogSeverity severity = BuildLogSeverity::Error;
  /// Short display label (e.g. `src/main.cpp:42:10`).
  std::string display_location;

  bool operator==(const BuildDiagnosticLink&) const = default;
};

/// @brief Single ANSI-cleaned line stored in the Build & Run console buffer.
struct BuildLogLine {
  /// Clean UTF-8 text with ANSI escape codes stripped.
  std::string text;
  /// `true` when emitted on standard error.
  bool is_stderr = false;
  /// Classified log severity used for visual styling and error filtering.
  BuildLogSeverity severity = BuildLogSeverity::Info;
  /// Optional clickable source location when a compiler/CMake diagnostic path was matched.
  std::optional<BuildDiagnosticLink> link;

  bool operator==(const BuildLogLine&) const = default;
};

/// @brief Strips ANSI SGR/CSI/OSC escape sequences from terminal/compiler output.
/// @param input Raw output chunk or line.
/// @return Clean plain UTF-8 string.
std::string StripAnsiSequences(std::string_view input);

/// @brief Parses one compiler/build output line, stripping ANSI codes and detecting clickable locations.
///
/// Recognizes Clang/GCC/Swift/Rust (`file:line:col: error|warning:`), MSVC (`file(line,col): error|warning`),
/// and CMake (`CMake Error at file:line`) formats. Relative paths are resolved against `base_directory_path`.
///
/// @param raw_line Raw output line (without trailing newline).
/// @param is_stderr Whether the line came from standard error.
/// @param base_directory_path Optional local base directory used to resolve relative diagnostic paths.
/// @return Structured `BuildLogLine` with optional `BuildDiagnosticLink`.
BuildLogLine ParseBuildLogLine(
    std::string_view raw_line,
    bool is_stderr,
    std::string_view base_directory_path = {}
);

// ---------------------------------------------------------------------------
// ProjectManager & Observable Project State
// ---------------------------------------------------------------------------

/// @brief Metadata describing a registered `sdk::ProjectSystem` provider.
struct ProjectSystemDescriptor {
  /// Stable unique identifier (for example `"huxerui"`, `"cmake"`, `"makefile"`, `"gradle"`).
  std::string system_id;
  /// User-facing display name (for example `"HuxerUI"`, `"CMake"`, `"Makefile"`).
  std::string display_name;
  /// Logical icon identifier resolved by the workbench icon registry.
  std::string icon_id = "layers";
  /// Priority ordering when multiple systems detect the same workspace (higher wins default selection).
  std::int32_t priority = 50;
  /// Optional owning plugin identifier for clean unloading via `UnregisterPlugin()`.
  std::string plugin_id;
  /// Declarative file-name or project-relative path patterns (supporting `*` and leading `**/`)
  /// whose modifications mark projects of this system stale (for example `{"CMakeLists.txt", "*.cmake"}`
  /// or `{"pom.xml", "gradle/libs.versions.toml"}`). Matched generically alongside
  /// `sdk::ProjectProbeResult::marker_uris` by the host `WorkspaceService` watcher.
  std::vector<std::string> manifest_patterns;

  bool operator==(const ProjectSystemDescriptor&) const = default;
};

/// @brief High-level operational activity of `ProjectManager`.
enum class ProjectActivity : std::uint8_t {
  /// No probe, sync, build, or run operation is active.
  Idle = 0,
  /// Probing workspace folders for matching `ProjectSystem`s.
  Probing = 1,
  /// Synchronizing one or more detected project models.
  Syncing = 2,
  /// Executing a build, test, clean, or packaging task.
  Building = 3,
  /// Executing a launched run configuration.
  Running = 4,
};

/// @brief Classification of the current or most recent project execution in the Build/Run panel.
enum class ProjectExecutionKind : std::uint8_t {
  /// No execution recorded yet.
  None = 0,
  /// Project model synchronization (`SyncAsync`).
  Sync = 1,
  /// Build, test, clean, or packaging task (`RunTaskAsync`).
  Build = 2,
  /// Run configuration launch (`RunConfigurationAsync`).
  Run = 3,
};

/// @brief Terminal or active status of a project execution.
enum class ProjectExecutionStatus : std::uint8_t {
  /// No execution has run.
  Idle = 0,
  /// Execution is currently in flight.
  Running = 1,
  /// Execution finished with exit code `0`.
  Succeeded = 2,
  /// Execution finished with a non-zero exit code or spawn error.
  Failed = 3,
  /// Execution was cancelled by the user via `StopActive()`.
  Stopped = 4,
};

/// @brief Summary metadata for the active or most recent Build/Run/Sync execution.
struct ProjectExecutionSummary {
  /// Monotonic execution identifier.
  std::uint64_t id = 0;
  /// Project key (`system_id|root_uri`) owning this execution.
  std::string project_key;
  /// Human-readable execution title (for example `"Build · Nib (macos)"`).
  std::string title;
  /// Execution category.
  ProjectExecutionKind kind = ProjectExecutionKind::None;
  /// Current or terminal execution status.
  ProjectExecutionStatus status = ProjectExecutionStatus::Idle;
  /// Final exit code once finished (`0` while running or succeeded).
  std::int32_t exit_code = 0;
  /// Start timestamp in epoch milliseconds.
  std::int64_t started_at_ms = 0;
  /// Completion timestamp in epoch milliseconds (`0` while running).
  std::int64_t finished_at_ms = 0;
  /// Count of parsed error lines emitted during this execution.
  std::uint32_t error_count = 0;
  /// Count of parsed warning lines emitted during this execution.
  std::uint32_t warning_count = 0;
  /// Latest structured progress update reported by the project system.
  std::optional<sdk::ProgressUpdate> progress;

  bool operator==(const ProjectExecutionSummary&) const = default;
};

/// @brief Immutable observable state published by `ProjectManager`.
struct ProjectServiceSnapshot {
  /// Synchronized project models currently active in the workspace (`0..N`).
  std::vector<ProjectSnapshot> projects;
  /// Stable unique keys aligned 1:1 with `projects` (`system_id + "|" + root_uri`).
  std::vector<std::string> project_keys;
  /// Currently selected project key (empty when no projects are detected).
  std::string active_project_key;
  /// Currently selected `BuildVariant::id` within the active project.
  std::string active_variant_id;
  /// Currently selected `RunConfig::id` within the active project.
  std::string active_run_config_id;
  /// Currently selected `TargetDevice::id` (empty for default local host).
  std::string active_device_id;
  /// Target devices available for the active project system.
  std::vector<sdk::TargetDevice> devices;
  /// Keys of projects whose build files changed externally and should be re-synced.
  std::vector<std::string> stale_project_keys;
  /// High-level manager operational activity.
  ProjectActivity activity = ProjectActivity::Idle;
  /// Active or most recent execution summary.
  ProjectExecutionSummary execution;

  bool operator==(const ProjectServiceSnapshot&) const = default;
};

/// @brief Coordinates `0..N` coexisting `sdk::ProjectSystem` providers, project workspace promotion,
///        device selection, streaming Build/Run execution, and `LanguageWorkspaceEnv` publication.
///
/// Completely build-tool-agnostic: host apps (such as `Nib`) or plugins register concrete
/// `sdk::ProjectSystem` implementations via `RegisterSystem()`. In `WorkspaceMode::L0_SingleFile`
/// the manager remains completely dormant with zero background work.
class ProjectManager final {
public:
  /// @brief Constructs a `ProjectManager` coupled to `workspace` for project discovery and promotion.
  /// @param workspace Shared `WorkspaceService` updated via `SetProjects()` on sync.
  explicit ProjectManager(std::shared_ptr<WorkspaceService> workspace);
  ProjectManager(const ProjectManager&) = delete;
  ProjectManager& operator=(const ProjectManager&) = delete;
  ~ProjectManager();

  /// @brief Forms the canonical unique key identifying one project instance (`system_id + "|" + root_uri`).
  /// @param system_id Registered `ProjectSystemDescriptor::system_id`.
  /// @param root_uri Canonical `VirtualFile` URI of the project root directory.
  /// @return Stable key string.
  static std::string MakeProjectKey(std::string_view system_id, std::string_view root_uri);

  /// @brief Binds the owning application `TaskScope` so background notifications marshal onto the UI thread.
  /// @param scope Active UI-thread `TaskScope`.
  void BindTaskScope(TaskScope scope);

  /// @brief Registers a `sdk::ProjectSystem` implementation. Replacing an existing `system_id` updates it in place.
  /// @param descriptor Static metadata (identifier, display name, icon, priority, optional plugin id).
  /// @param system Shared `sdk::ProjectSystem` instance (ignored when null).
  void RegisterSystem(ProjectSystemDescriptor descriptor, std::shared_ptr<sdk::ProjectSystem> system);

  /// @brief Unregisters a single `ProjectSystem` by `system_id`.
  /// @param system_id Registered system identifier.
  /// @return `true` if a system with that identifier was removed.
  bool UnregisterSystem(std::string_view system_id);

  /// @brief Unregisters every `ProjectSystem` contributed by `plugin_id`.
  /// @param plugin_id Owning plugin identifier.
  /// @return Number of removed project systems.
  std::size_t UnregisterPlugin(std::string_view plugin_id);

  /// @brief Returns metadata for all registered project systems sorted by descending priority.
  /// @return Ordered vector of `ProjectSystemDescriptor`.
  std::vector<ProjectSystemDescriptor> RegisteredSystems() const;

  /// @brief Probes all mounted workspace folders and performs initial lightweight sync for detected systems.
  ///
  /// Does nothing and returns an empty vector when the workspace is in `L0_SingleFile` or no
  /// `ProjectSystem`s are registered. Updates `WorkspaceService::SetProjects()` automatically.
  ///
  /// @return Lazy `Task` resolving to all synchronized `ProjectSnapshot`s.
  Task<std::vector<ProjectSnapshot>> ProbeAndSyncWorkspaceAsync();

  /// @brief Synchronizes one detected project (optionally activating a new build variant).
  /// @param project_key Target key from `ProjectServiceSnapshot::project_keys`.
  /// @param requested_variant_id Optional variant identifier to activate during sync.
  /// @return Lazy `Task` resolving to the refreshed `ProjectSnapshot` or an `IoError`.
  Task<IoResult<ProjectSnapshot>> SyncProjectAsync(
      std::string project_key,
      std::optional<std::string> requested_variant_id = std::nullopt
  );

  /// @brief Re-synchronizes every currently detected project in the workspace.
  /// @return Lazy `Task` completing once all projects finish syncing.
  Task<void> SyncAllAsync();

  /// @brief Queries the active project system for its up-to-date list of target execution devices.
  /// @return Lazy `Task` resolving to the refreshed `TargetDevice` list.
  Task<std::vector<sdk::TargetDevice>> RefreshDevicesAsync();

  /// @brief Selects the active project key and aligns active variant/run configuration defaults.
  /// @param project_key Key present in `ProjectServiceSnapshot::project_keys`.
  void SetActiveProject(std::string project_key);

  /// @brief Selects the active build variant for the current project.
  /// @param variant_id Variant identifier within the active project.
  void SetActiveVariant(std::string variant_id);

  /// @brief Selects the active run configuration (automatically switching `active_project_key` if needed).
  /// @param project_key Project key owning `run_config_id` (empty uses current active project).
  /// @param run_config_id Run configuration identifier.
  void SetActiveRunConfig(std::string project_key, std::string run_config_id);

  /// @brief Selects the active target execution device.
  /// @param device_id Device identifier from `ProjectServiceSnapshot::devices`.
  void SetActiveDevice(std::string device_id);

  /// @brief Executes the primary build task for the active run configuration (or active project).
  /// @return Lazy `Task` resolving to the build process exit code or an `IoError`.
  Task<IoResult<std::int32_t>> BuildActiveAsync();

  /// @brief Launches the active run configuration on the selected target device.
  /// @return Lazy `Task` resolving to the launched process exit code or an `IoError`.
  Task<IoResult<std::int32_t>> RunActiveAsync();

  /// @brief Executes a specific `ProjectTask` on a specific project and streams logs to the Build/Run panel.
  /// @param project_key Target project key.
  /// @param task_id Identifier from `ProjectSnapshot::tasks`.
  /// @param device_id Optional override device identifier (defaults to `active_device_id`).
  /// @return Lazy `Task` resolving to the process exit code or an `IoError`.
  Task<IoResult<std::int32_t>> RunTaskAsync(
      std::string project_key,
      std::string task_id,
      std::optional<std::string> device_id = std::nullopt
  );

  /// @brief Launches a specific `RunConfig` on a specific project and streams logs to the Build/Run panel.
  /// @param project_key Target project key.
  /// @param run_config_id Identifier from `ProjectSnapshot::run_configs`.
  /// @param device_id Optional override device identifier (defaults to `active_device_id`).
  /// @return Lazy `Task` resolving to the process exit code or an `IoError`.
  Task<IoResult<std::int32_t>> RunConfigurationAsync(
      std::string project_key,
      std::string run_config_id,
      std::optional<std::string> device_id = std::nullopt
  );

  /// @brief Synthesizes a `sdk::DapLaunchSpec` for the specified run configuration via its owning `ProjectSystem`.
  /// @param project_key Target project key (empty uses `active_project_key`).
  /// @param run_config_id Identifier from `ProjectSnapshot::run_configs` (empty uses `active_run_config_id`).
  /// @param device_id Optional target `TargetDevice::id` (omitted uses `active_device_id`).
  /// @return Lazy `Task` resolving to the synthesized `DapLaunchSpec`, or an `IoError` when unsupported.
  Task<IoResult<sdk::DapLaunchSpec>> PrepareDebugAsync(
      std::string project_key = {},
      std::string run_config_id = {},
      std::optional<std::string> device_id = std::nullopt
  );

  /// @brief Immediately requests cooperative cancellation of the currently running sync/build/run process tree.
  void StopActive();

  /// @brief Clears buffered lines in the Build & Run log console.
  void ClearLogs();

  /// @brief Returns the active cancellation token for the currently running project execution, if any.
  ///
  /// Built-in in-process `sdk::ProjectSystem` implementations may pass this token directly into
  /// `RunProcessStreamingAsync()` so clicking Stop immediately terminates their child process tree.
  ///
  /// @return Shared cancellation token for the in-flight execution, or `nullptr` when idle.
  std::shared_ptr<IdeProcessCancelToken> ActiveCancelToken() const noexcept;

  /// @brief Marks matching projects stale when an external build file changes (called from `WorkspaceService` watcher).
  ///
  /// Evaluates each detected project independently against its `sdk::ProjectProbeResult::marker_uris`
  /// and its registered `ProjectSystemDescriptor::manifest_patterns`.
  ///
  /// @param changed_uri Canonical URI of a modified/created/deleted file in the workspace.
  void HandleWorkspaceFileChange(std::string_view changed_uri);

  /// @brief Clears detected projects, devices, stale markers, and active execution state when closing a workspace.
  void ResetForWorkspaceChange();

  /// @brief Returns a thread-safe copy of the latest `ProjectServiceSnapshot`.
  /// @return Immutable snapshot copy.
  ProjectServiceSnapshot Snapshot() const;

  /// @brief Returns the reactive `State<ProjectServiceSnapshot>` for HuxerUI composable observation.
  /// @return Observable project service state.
  State<ProjectServiceSnapshot> ObservableSnapshot() const;

  /// @brief Returns a thread-safe copy of all buffered Build & Run log lines.
  /// @return Vector of parsed `BuildLogLine` records.
  std::vector<BuildLogLine> LogLines() const;

  /// @brief Returns a monotonic revision counter incremented whenever Build & Run logs change.
  /// @return Observable log revision state.
  State<std::uint64_t> ObservableLogRevision() const;

  /// @brief Collects all `LanguageWorkspaceEnv` records published by currently synchronized projects.
  /// @return Aggregated language environment descriptors for downstream `LanguageProvider`s.
  std::vector<sdk::LanguageWorkspaceEnv> AllLanguageEnvs() const;

  /// @brief Subscribes to updates whenever aggregated `LanguageWorkspaceEnv` records change after a sync.
  /// @param listener Callback invoked with the updated aggregated language environments.
  /// @return Unsubscribe closure.
  std::function<void()> SubscribeLanguageEnvsChanged(
      std::function<void(std::vector<sdk::LanguageWorkspaceEnv>)> listener
  );

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

} // namespace huxerui::ide
