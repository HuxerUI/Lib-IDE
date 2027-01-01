#pragma once

/// @file
/// @brief Domain-agnostic external plugin host manager (`IdePluginManager`) backed by `Lib-PluginKit` v1.
///
/// Manages plugin package inspection, installation, upgrade, enablement, settings synchronization,
/// and live contribution bridging across all seven `Lib-IDE` extension points (`ProjectSystems`,
/// `LanguageProviders`, `LspServerProviders`, `DebugProviders`, `TestProviders`,
/// `ToolPanelProviders`, `DocumentViewProviders`).
/// Compiles cleanly in both `HUXERUI_IDE_ENABLE_PLUGINKIT=ON` and `OFF` builds (providing a safe
/// `IsSupported() == false` stub on platforms such as WebAssembly or static host builds).
///
/// @see huxerui/ide/contracts.h
/// @see huxerui/ide/ui_contracts.h
/// @see huxerui/ide/app.h

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <huxerui/file.h>
#include <huxerui/ide/types.h>
#include <huxerui/resource.h>
#include <huxerui/state.h>
#include <huxerui/task.h>

namespace huxerui::ide {

namespace detail {
struct PluginInternal;
} // namespace detail

class CommandRegistry;
class DebugManager;
class DocumentViewRegistry;
class LanguageManager;
class PanelRegistry;
class ProjectManager;
class ProjectTemplateManager;
class SettingsRegistry;
class TestManager;
class WorkbenchController;
class WorkspaceService;

/// @brief Execution isolation mode selected when installing a plugin package.
enum class PluginExecutionMode : std::uint8_t {
  /// Runs the plugin in an isolated worker process (`hpk-worker` on desktop, Service on Android, Extension on iOS).
  WorkerProcess = 0,
  /// Loads the plugin directly into the host process (requires exact C++ SDK ABI match).
  InProcess = 1,
};

/// @brief Live runtime lifecycle state of an installed external plugin.
enum class IdePluginRuntimeState : std::uint8_t {
  /// Installed and idle (no worker process or activation currently running).
  Inactive = 0,
  /// Package is being verified, loaded, or activated.
  Activating = 1,
  /// Activation succeeded and extensions are ready to serve calls.
  Active = 2,
  /// Active generation is shutting down.
  Stopping = 3,
  /// The most recent activation or worker run failed or exited unexpectedly.
  Faulted = 4,
};

/// @brief Summary of one extension factory declared by a plugin manifest.
struct IdePluginExtensionSummary {
  /// Target extension point identifier (for example `"huxerui.ide.project-systems"`).
  std::string point_id;
  /// Validated JSON object string supplied in manifest `metadata`, or empty when omitted.
  std::string metadata_json;

  bool operator==(const IdePluginExtensionSummary&) const = default;
};

/// @brief Package inspection result returned before approving installation or upgrade.
struct IdePluginInspection {
  /// Local filesystem path of the inspected package directory or `.hpk` bundle.
  std::string source_path;
  /// Stable plugin identifier from `plugin.json`.
  std::string plugin_id;
  /// Release version string from `plugin.json`.
  std::string version;
  /// User-facing display name derived from manifest metadata or `plugin_id`.
  std::string display_name;
  /// Optional short description extracted from manifest metadata.
  std::string description;
  /// Logical IDE icon identifier extracted from manifest metadata (or derived from contributed extension points).
  std::string icon_id;
  /// Optional packaged icon asset resolved from the plugin's `icon` manifest resource (`ImageAsset` or `VectorAsset`).
  std::optional<ImageVariant> icon;
  /// Selected target ABI string (for example `"windows-x86_64-msvc"`).
  std::string target;
  /// SHA-256 digest of the selected ABI payload snapshot.
  std::string digest;
  /// Optional SHA-256 digest of the outer `.hpk` bundle container when inspecting a bundle.
  std::optional<std::string> bundle_digest;
  /// Execution modes advertised by the package for this host target.
  std::vector<PluginExecutionMode> supported_modes;
  /// Extension factories declared in the manifest in manifest order.
  std::vector<IdePluginExtensionSummary> extensions;
  /// Number of user-configurable settings declared in the manifest.
  std::size_t setting_count = 0;
  /// `true` when a package with `plugin_id` is already installed in this profile.
  bool already_installed = false;
  /// Currently installed version when `already_installed` is `true`.
  std::string installed_version;
  /// Currently installed digest when `already_installed` is `true`.
  std::string installed_digest;
  /// `true` when the package passed validation and can be installed or upgraded.
  bool verified = true;
  /// Optional verification diagnostic or warning message.
  std::string verification_message;

  bool operator==(const IdePluginInspection&) const = default;
};

/// @brief Installed plugin metadata, live runtime diagnostics, and contribution summary.
struct IdePluginRecord {
  /// Stable unique plugin identifier.
  std::string id;
  /// Installed release version string.
  std::string version;
  /// SHA-256 digest of the installed snapshot.
  std::string digest;
  /// User-facing display name derived from extension metadata or `id`.
  std::string display_name;
  /// Optional short description derived from extension metadata.
  std::string description;
  /// Logical IDE icon identifier derived from extension metadata (or contributed extension points).
  std::string icon_id;
  /// Optional packaged icon asset resolved from the plugin's `icon` manifest resource (`ImageAsset` or `VectorAsset`).
  std::optional<ImageVariant> icon;
  /// `true` when this extension is shipped in the host's bundled plugins directory (cannot be uninstalled;
  /// automatically updated alongside the host while preserving user enable/disable and settings).
  bool bundled = false;
  /// Persisted enablement toggle.
  bool enabled = true;
  /// Execution mode approved when installed.
  PluginExecutionMode mode = PluginExecutionMode::WorkerProcess;
  /// Live runtime activation status.
  IdePluginRuntimeState runtime_state = IdePluginRuntimeState::Inactive;
  /// Active worker process ID when running in `WorkerProcess` mode.
  std::optional<std::uint32_t> worker_pid;
  /// `true` when an in-process upgrade or change requires restarting the host application.
  bool restart_required = false;
  /// `true` when a replacement version is staged pending host restart.
  bool has_pending_upgrade = false;
  /// Most recent runtime or management error message (empty when healthy).
  std::string last_error;
  /// Extension factories declared by this plugin.
  std::vector<IdePluginExtensionSummary> extensions;
  /// Number of settings contributed by this plugin to `SettingsRegistry`.
  std::size_t setting_count = 0;

  bool operator==(const IdePluginRecord&) const = default;
};

/// @brief Immutable observable snapshot published by `IdePluginManager` for the Extensions panel.
struct PluginManagerSnapshot {
  /// `true` when `HUXERUI_IDE_ENABLE_PLUGINKIT` is enabled in this build.
  bool supported = false;
  /// `true` once the plugin profile has been opened and initialized.
  bool ready = false;
  /// `true` while an inspect, install, upgrade, enable/disable, or uninstall transaction is running.
  bool busy = false;
  /// `true` when worker-process execution is available on this host.
  bool worker_available = false;
  /// Absolute filesystem path of the active plugin profile directory.
  std::string profile_directory;
  /// Concise latest operation or error status text.
  std::string status_message;
  /// Installed plugins ordered by plugin identifier.
  std::vector<IdePluginRecord> plugins;
  /// Monotonic snapshot revision counter.
  std::uint64_t revision = 0;

  bool operator==(const PluginManagerSnapshot&) const = default;
};

/// @brief Host-side service references and configuration wired into `IdePluginManager` by `IdeRuntime`.
struct PluginHostServices {
  std::weak_ptr<WorkspaceService> workspace;
  std::weak_ptr<ProjectManager> projects;
  std::weak_ptr<LanguageManager> languages;
  std::weak_ptr<DebugManager> debug;
  std::weak_ptr<TestManager> testing;
  std::weak_ptr<ProjectTemplateManager> project_templates;
  std::weak_ptr<PanelRegistry> panels;
  std::weak_ptr<DocumentViewRegistry> document_views;
  std::weak_ptr<SettingsRegistry> settings;
  std::weak_ptr<WorkbenchController> workbench;
  std::weak_ptr<CommandRegistry> commands;
  std::function<Task<bool>(std::string uri, TextPosition pos)> open_document;
  /// Writable directory storing installed plugins and catalog state.
  std::optional<File> profile_directory;
  /// Optional explicit path to `hpk-worker` (auto-discovered beside host executable when absent).
  std::optional<File> worker_executable;
  /// Optional explicit directory of host-bundled plugins (auto-discovered beside host executable when absent).
  std::optional<File> bundled_plugins_directory;
  /// Preferred execution mode when synchronizing bundled plugins (`InProcess` by default).
  PluginExecutionMode bundled_default_mode = PluginExecutionMode::InProcess;
  /// Namespace prefix for registered extension point IDs (default `"huxerui.ide"`).
  std::string extension_point_namespace = "huxerui.ide";
  /// Optional UI-thread `TaskScope` required by `Lib-PluginKit` callbacks and IPC.
  std::optional<TaskScope> task_scope;
};

/// @brief Coordinates external `Lib-PluginKit` v1 plugins and bridges their extensions and settings into `IdeRuntime`.
///
/// Completely domain-agnostic: `IdePluginManager` discovers extension factories purely via the
/// five registered `Lib-IDE` extension points (`ProjectSystems`, `LanguageProviders`,
/// `DebugProviders`, `ToolPanelProviders`, `DocumentViewProviders`) and manifest metadata JSON.
class IdePluginManager final {
public:
  /// @brief Constructs a plugin host manager bound to core IDE service references and profile configuration.
  /// @param services Core IDE service references, profile paths, and optional `TaskScope`.
  explicit IdePluginManager(PluginHostServices services);
  IdePluginManager(const IdePluginManager&) = delete;
  IdePluginManager& operator=(const IdePluginManager&) = delete;
  ~IdePluginManager();

  /// @brief Reports whether `Lib-PluginKit` external plugins are compiled into this build.
  /// @return `true` when built with `HUXERUI_IDE_ENABLE_PLUGINKIT=ON`, `false` otherwise.
  static bool IsSupported() noexcept;

  /// @brief Opens the plugin profile, registers all extension points, applies pending upgrades,
  ///        and mounts all installed enabled plugin contributions into IDE registries.
  /// @return Lazy `Task` resolving to success or an `IoError`.
  Task<IoResult<void>> StartAsync();

  /// @brief Cleanly unregisters plugin contributions, releases all extension handles, and shuts down workers.
  /// @return Lazy `Task` to await before retiring the application `TaskScope`.
  Task<void> ShutdownAsync();

  /// @brief Inspects a local plugin package directory or `.hpk` bundle without activating plugin code.
  /// @param source_path Local path to a package folder (containing `plugin.json`) or `.hpk` bundle.
  /// @return Lazy `Task` resolving to an `IdePluginInspection` payload or an `IoError`.
  Task<IoResult<IdePluginInspection>> InspectPackageAsync(std::string source_path);

  /// @brief Stages and inspects a platform `FileReference` (selected from `FilePicker`) for installation.
  /// @param reference Directory or `.hpk` file reference returned by `FilePicker`.
  /// @return Lazy `Task` resolving to an `IdePluginInspection` payload or an `IoError`.
  Task<IoResult<IdePluginInspection>> InspectFileReferenceAsync(FileReference reference);

  /// @brief Installs an inspected package snapshot in the chosen execution mode and activates its contributions.
  /// @param inspection Inspection result returned by `InspectPackageAsync()` or `InspectFileReferenceAsync()`.
  /// @param mode Approved execution mode (`WorkerProcess` recommended on desktop/mobile).
  /// @return Lazy `Task` resolving to success or an `IoError`.
  Task<IoResult<void>> InstallPackageAsync(const IdePluginInspection& inspection,
      PluginExecutionMode mode = PluginExecutionMode::WorkerProcess);

  /// @brief Upgrades an already-installed plugin to an inspected replacement package snapshot.
  /// @param inspection Inspection result for the replacement version (`already_installed == true`).
  /// @return Lazy `Task` resolving to `true` if applied live, `false` if host restart is required, or an `IoError`.
  Task<IoResult<bool>> UpgradePackageAsync(const IdePluginInspection& inspection);

  /// @brief Enables or disables an installed plugin and immediately mounts or unmounts its contributions.
  /// @param plugin_id Installed plugin identifier.
  /// @param enabled `true` to enable, `false` to disable and retire any running worker.
  /// @return Lazy `Task` resolving to success or an `IoError`.
  Task<IoResult<void>> SetPluginEnabledAsync(std::string plugin_id, bool enabled);

  /// @brief Cycles an enabled plugin (disable + re-enable) so saved setting overrides take effect immediately.
  /// @param plugin_id Installed plugin identifier.
  /// @return Lazy `Task` resolving to success or an `IoError`.
  Task<IoResult<void>> ReloadPluginAsync(std::string plugin_id);

  /// @brief Unregisters contributions, releases handles, and uninstalls the specified plugin from the profile.
  /// @param plugin_id Installed plugin identifier.
  /// @param delete_data When `true`, also removes the plugin's private data directory and saved settings.
  /// @return Lazy `Task` resolving to success or an `IoError`.
  Task<IoResult<void>> UninstallPackageAsync(std::string plugin_id, bool delete_data = false);

  /// @brief Returns the active plugin profile directory path (empty if uninitialized).
  std::string ProfileDirectory() const;

  /// @brief Returns the active extension point namespace prefix (for example `"huxerui.ide"` or `"nib"`).
  std::string ExtensionPointNamespace() const;

  /// @brief Returns a thread-safe snapshot of plugin host state and installed plugins.
  PluginManagerSnapshot Snapshot() const;

  /// @brief Returns the reactive `State<PluginManagerSnapshot>` for HuxerUI composable observation.
  State<PluginManagerSnapshot> ObservableSnapshot() const;

private:
  friend struct detail::PluginInternal;
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

} // namespace huxerui::ide
