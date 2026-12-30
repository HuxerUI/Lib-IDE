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
#include <variant>
#include <vector>

#include <huxerui/ide/contracts.h>
#include <huxerui/ide/process.h>
#include <huxerui/ide/storage.h>
#include <huxerui/ide/subscription.h>
#include <huxerui/ide/types.h>
#include <huxerui/ide/workspace.h>
#include <huxerui/state.h>
#include <huxerui/task.h>

namespace huxerui::ide {

// ProjectManager & Observable Project State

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
  /// Human-readable execution title (for example `"Build · MyApp (macos)"`).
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

/// @brief Provenance of a `RunConfiguration` in `ProjectServiceSnapshot::run_configs`.
enum class RunConfigOrigin : std::uint8_t {
  /// Synthesized directly from a detected `sdk::ProjectSystem` target with default parameters.
  AutoDetected = 0,
  /// Auto-detected project target customized in place by the user (preserves ID; resettable to defaults).
  Modified = 1,
  /// Standalone or duplicated configuration created by the user (removable via delete).
  UserCreated = 2,
};

/// @brief Launch payload targeting a discovered `sdk::RunTarget` owned by a `sdk::ProjectSystem`.
struct ProjectTargetLaunch {
  /// Owning project key (`ProjectManager::MakeProjectKey(system_id, root_uri)`).
  std::string project_key;
  /// Underlying `sdk::RunTarget::id` within `project_key`.
  std::string target_id;
  /// Target classification inherited from `sdk::RunTarget::kind` (`"app"`, `"test"`, `"service"`).
  std::string target_kind;
  /// Default pre-launch `ProjectTask::id` reported by the `ProjectSystem` (refreshed on sync).
  std::string default_build_task_id;

  /// Command-line arguments appended to the target's launch arguments (variable-expanded at launch time).
  std::vector<std::string> args;
  /// Optional working directory override (variable-expanded at launch time; empty uses target default).
  std::string cwd;
  /// Environment variable overrides layered onto target/inherited environment (values variable-expanded).
  std::map<std::string, std::string, std::less<>> env;
  /// Pre-launch build task policy:
  /// - `std::nullopt`: inherit `default_build_task_id`.
  /// - `""`: explicitly skip pre-launch build.
  /// - non-empty task ID: execute that `ProjectTask` in `project_key` before launch/debug.
  std::optional<std::string> build_task_id;
  /// When `true` in debug launches, requests DAP `stopOnEntry`.
  bool stop_on_entry = false;

  bool operator==(const ProjectTargetLaunch&) const = default;
};

/// @brief Launch payload for an arbitrary local executable (works with or without a detected `ProjectSystem`).
struct ExecutableLaunch {
  /// Executable path or command name (supports `${workspaceFolder}`, `${workspaceFolderBasename}`, `${env:NAME}`).
  std::string program;
  /// Command-line arguments (variable-expanded at launch time).
  std::vector<std::string> args;
  /// Optional working directory path (variable-expanded at launch time; empty defaults to workspace folder).
  std::string cwd;
  /// Environment variable overrides layered onto inherited environment (values variable-expanded).
  std::map<std::string, std::string, std::less<>> env;
  /// Optional project key supplying `build_task_id`.
  std::string project_key;
  /// Optional `ProjectTask::id` executed before launching (empty skips pre-launch build).
  std::string build_task_id;
  /// When `true` in debug launches, requests DAP `stopOnEntry`.
  bool stop_on_entry = false;

  bool operator==(const ExecutableLaunch&) const = default;
};

/// @brief Launch payload attaching a debug adapter to an already-running local process.
struct AttachLaunch {
  /// Optional numeric target process ID (`0` when unspecified).
  std::int64_t pid = 0;
  /// Optional process name or executable path (variable-expanded at attach time).
  std::string process_name;
  /// When `true`, instructs the debug adapter to wait for a process matching `process_name` to start.
  bool wait_for_process = false;

  bool operator==(const AttachLaunch&) const = default;
};

/// @brief Type-safe discriminated union of all supported run/debug launch payloads.
using RunConfigLaunch = std::variant<ProjectTargetLaunch, ExecutableLaunch, AttachLaunch>;

/// @brief Single unified run/debug configuration materialized and managed by `ProjectManager`.
struct RunConfiguration {
  /// Globally unique stable identifier:
  /// - Auto-detected / in-place modified targets: `ProjectManager::MakeRunConfigId(project_key, target_id)` (never changes on edit).
  /// - User-created or duplicated configurations: host-assigned `"user:<seq>"`.
  std::string id;
  /// User-facing display name shown in pickers, menus, and execution headers.
  std::string name;
  /// Provenance controlling badges and Reset vs Delete actions.
  RunConfigOrigin origin = RunConfigOrigin::UserCreated;
  /// Type-specific launch payload (`ProjectTargetLaunch`, `ExecutableLaunch`, or `AttachLaunch`).
  RunConfigLaunch launch = ExecutableLaunch{};
  /// `true` when this configuration can be launched under a debugger.
  bool supports_debug = true;
  /// Optional explicit DAP adapter family identifier (empty selects target default or highest-priority `DebugProvider`).
  std::string debug_adapter_id;
  /// Optional JSON object string shallow-merged into DAP launch/attach request arguments.
  std::string extra_dap_json;

  bool IsProjectTarget() const noexcept { return std::holds_alternative<ProjectTargetLaunch>(launch); }
  bool IsExecutable() const noexcept { return std::holds_alternative<ExecutableLaunch>(launch); }
  bool IsAttach() const noexcept { return std::holds_alternative<AttachLaunch>(launch); }

  /// @brief Returns `true` when this configuration can be launched via Run (`false` for `AttachLaunch`).
  bool SupportsRun() const noexcept { return !IsAttach(); }

  /// @brief Returns the associated project key, if any.
  std::string_view ProjectKey() const noexcept {
    if (const auto* t = std::get_if<ProjectTargetLaunch>(&launch)) {
      return t->project_key;
    }
    if (const auto* e = std::get_if<ExecutableLaunch>(&launch)) {
      return e->project_key;
    }
    return {};
  }

  /// @brief Returns the effective pre-launch build task ID (empty when skipped or unavailable).
  std::string_view EffectiveBuildTaskId() const noexcept {
    if (const auto* t = std::get_if<ProjectTargetLaunch>(&launch)) {
      return t->build_task_id.has_value() ? std::string_view(*t->build_task_id)
                                          : std::string_view(t->default_build_task_id);
    }
    if (const auto* e = std::get_if<ExecutableLaunch>(&launch)) {
      return e->build_task_id;
    }
    return {};
  }

  /// @brief Returns `true` when pre-launch build is explicitly skipped or not applicable.
  bool SkipsBuild() const noexcept {
    if (const auto* t = std::get_if<ProjectTargetLaunch>(&launch)) {
      return t->build_task_id.has_value() && t->build_task_id->empty();
    }
    return IsAttach();
  }

  bool operator==(const RunConfiguration&) const = default;
};

/// @brief Immutable observable state published by `ProjectManager`.
struct ProjectServiceSnapshot {
  /// Synchronized project models currently active in the workspace (`0..N`).
  std::vector<ProjectSnapshot> projects;
  /// Stable unique keys aligned 1:1 with `projects` (`system_id + "|" + root_uri`).
  std::vector<std::string> project_keys;
  /// Unified materialized run and debug configurations (user-created, modified, and auto-detected targets).
  std::vector<RunConfiguration> run_configs;
  /// Currently selected project key (empty when no projects are detected).
  std::string active_project_key;
  /// Currently selected `BuildVariant::id` within the active project.
  std::string active_variant_id;
  /// Globally unique identifier of the currently selected `RunConfiguration` in `run_configs`.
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
/// Completely build-tool-agnostic: host applications or plugins register concrete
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

  /// @brief Forms the globally unique stable identifier for a project-target `RunConfiguration`
  ///        (`"target|" + project_key + "|" + target_id`).
  /// @param project_key Owning project key (`MakeProjectKey(system_id, root_uri)`).
  /// @param target_id Underlying `sdk::RunTarget::id` within `project_key`.
  /// @return Stable run configuration identifier.
  static std::string MakeRunConfigId(std::string_view project_key, std::string_view target_id);

  /// @brief Binds the owning application `TaskScope` so background notifications marshal onto the UI thread.
  /// @param scope Active UI-thread `TaskScope`.
  void BindTaskScope(TaskScope scope);

  /// @brief Attaches the persistent `IdeStateStore` used to save/restore workspace run/debug configurations.
  /// @param store Shared persistent state store.
  void AttachStateStore(std::shared_ptr<IdeStateStore> store);

  /// @brief Loads persisted run/debug configurations and active selection for the current workspace.
  /// @return Lazy `Task` completing once persistence load finishes.
  Task<void> ReloadRunConfigsAsync();

  /// @brief Immediately writes persisted run/debug configurations and active selection to `IdeStateStore`.
  /// @return Lazy `Task` completing once the write finishes.
  Task<void> SaveRunConfigsAsync();

  /// @brief Returns the unified list of all run/debug configurations (user-created, modified, and auto-detected).
  /// @return Ordered snapshot vector of `RunConfiguration`.
  std::vector<RunConfiguration> RunConfigurations() const;

  /// @brief Looks up a single `RunConfiguration` by its globally unique identifier.
  /// @param config_id Configuration identifier.
  /// @return Matching `RunConfiguration`, or `std::nullopt` when not found.
  std::optional<RunConfiguration> FindRunConfiguration(std::string_view config_id) const;

  /// @brief Returns the currently selected `RunConfiguration`, if any.
  /// @return Active `RunConfiguration`, or `std::nullopt` when neither projects nor user configs exist.
  std::optional<RunConfiguration> ActiveRunConfiguration() const;

  /// @brief Saves a new user configuration, updates an existing user configuration, or customizes an
  ///        auto-detected project target in place (preserving its stable ID and marking it `Modified`).
  /// @param config Configuration payload (ID is assigned automatically when empty).
  /// @return Stored `RunConfiguration` with normalized ID and origin.
  RunConfiguration SaveRunConfiguration(RunConfiguration config);

  /// @brief Deletes a `UserCreated` configuration or resets a `Modified` project target back to `AutoDetected`.
  /// @param config_id Globally unique configuration identifier.
  /// @return `true` if a saved user/modified entry was removed.
  bool DeleteOrResetRunConfiguration(std::string_view config_id);

  /// @brief Atomically replaces all saved (`Modified` / `UserCreated`) configurations for the current workspace.
  /// @param configs Replacement configurations (entries with `RunConfigOrigin::AutoDetected` are ignored).
  /// @param active_id Optional configuration identifier to activate after replacement.
  void ReplaceRunConfigurations(
      std::vector<RunConfiguration> configs,
      std::optional<std::string> active_id = std::nullopt
  );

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
  Task<IoResult<ProjectSnapshot>> SyncProjectAsync(std::string project_key,
      std::optional<std::string> requested_variant_id = std::nullopt);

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

  /// @brief Selects the active run configuration by its globally unique identifier
  ///        (automatically aligning `active_project_key` when tied to a detected project).
  /// @param config_id Globally unique `RunConfiguration::id`.
  void SetActiveRunConfig(std::string config_id);

  /// @brief Selects the active target execution device.
  /// @param device_id Device identifier from `ProjectServiceSnapshot::devices`.
  void SetActiveDevice(std::string device_id);

  /// @brief Executes the primary build task for the active run configuration (or active project).
  /// @return Lazy `Task` resolving to the build process exit code or an `IoError`.
  Task<IoResult<std::int32_t>> BuildActiveAsync();

  /// @brief Executes the primary clean task (`category == "clean"`) for the active project, if any.
  /// @return Lazy `Task` resolving to the clean process exit code or `IoErrorCode::NotFound`.
  Task<IoResult<std::int32_t>> CleanActiveAsync();

  /// @brief Launches the active run configuration on the selected target device.
  /// @return Lazy `Task` resolving to the launched process exit code or an `IoError`.
  Task<IoResult<std::int32_t>> RunActiveAsync();

  /// @brief Executes a specific `ProjectTask` on a specific project and streams logs to the Build/Run panel.
  /// @param project_key Target project key.
  /// @param task_id Identifier from `ProjectSnapshot::tasks`.
  /// @param device_id Optional override device identifier (defaults to `active_device_id`).
  /// @return Lazy `Task` resolving to the process exit code or an `IoError`.
  Task<IoResult<std::int32_t>> RunTaskAsync(std::string project_key, std::string task_id,
      std::optional<std::string> device_id = std::nullopt);

  /// @brief Launches a specific `RunConfiguration` by its globally unique identifier and streams logs to the Build/Run panel.
  /// @param config_id Globally unique `RunConfiguration::id`.
  /// @param device_id Optional override device identifier (defaults to `active_device_id`).
  /// @return Lazy `Task` resolving to the process exit code or an `IoError`.
  Task<IoResult<std::int32_t>> RunConfigurationAsync(std::string config_id,
      std::optional<std::string> device_id = std::nullopt);

  /// @brief Synthesizes a `sdk::DapLaunchSpec` for the specified run configuration.
  /// @param config_id Globally unique `RunConfiguration::id` (empty uses `active_run_config_id`).
  /// @param device_id Optional target `TargetDevice::id` (omitted uses `active_device_id`).
  /// @return Lazy `Task` resolving to the synthesized `DapLaunchSpec`, or an `IoError` when unsupported.
  Task<IoResult<sdk::DapLaunchSpec>> PrepareDebugAsync(std::string config_id = {},
      std::optional<std::string> device_id = std::nullopt);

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

  /// @brief Subscribes to updates whenever `ProjectServiceSnapshot` changes (project sync, switch, tasks, devices).
  /// @param listener Callback invoked with the updated `ProjectServiceSnapshot` outside internal locks.
  /// @return Move-only RAII `IdeSubscription` cancelling the registration on destruction or `Reset()`.
  IdeSubscription SubscribeSnapshotChanged(std::function<void(const ProjectServiceSnapshot&)> listener);

  /// @brief Subscribes to updates whenever aggregated `LanguageWorkspaceEnv` records change after a sync.
  /// @param listener Callback invoked with the updated aggregated language environments.
  /// @return Move-only RAII `IdeSubscription` cancelling the registration on destruction or `Reset()`.
  IdeSubscription SubscribeLanguageEnvsChanged(std::function<void(std::vector<sdk::LanguageWorkspaceEnv>)> listener);

  /// @brief Registers a custom build-log diagnostic parser consulted before `ParseBuildLogLine()`.
  ///
  /// Returning a populated `BuildDiagnosticLink` claims the line and uses its severity; returning
  /// `std::nullopt` falls through to subsequent parsers and the built-in compiler parser.
  ///
  /// @param parser Thread-safe line matcher callback.
  /// @return Move-only RAII `IdeSubscription` unregistering the parser on destruction or `Reset()`.
  IdeSubscription RegisterLogParser(BuildLogParser parser);

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

} // namespace huxerui::ide
