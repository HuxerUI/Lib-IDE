#pragma once

/// @file
/// @brief Runtime host capabilities, `IdeRuntime` service container, and HuxerUI application/window hooks.
///
/// Exposes the single entry point for embedding `HuxerUI::IDE` in a HuxerUI application:
/// register `huxerui::ide::Install(options)` in `AppOptions::application_hooks`, register
/// `huxerui::ide::InstallWindow()` in `AppOptions::window_hooks`, and return
/// `huxerui::ide::IdeWorkbench()` from `App()`.
///
/// @see huxerui/ide.h
/// @see huxerui/ide/workbench.h
/// @see huxerui/ide/workspace.h

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <huxerui/app.h>
#include <huxerui/file.h>
#include <huxerui/resource.h>
#include <huxerui/vector.h>
#include <huxerui/ide/command.h>
#include <huxerui/ide/debug.h>
#include <huxerui/ide/document.h>
#include <huxerui/ide/git.h>
#include <huxerui/ide/language.h>
#include <huxerui/ide/plugin.h>
#include <huxerui/ide/project.h>
#include <huxerui/ide/settings.h>
#include <huxerui/ide/storage.h>
#include <huxerui/ide/theme.h>
#include <huxerui/ide/vfs.h>
#include <huxerui/ide/workbench.h>
#include <huxerui/ide/workspace.h>

namespace huxerui::ide {

namespace detail {
struct RuntimeInternal;
}

class IdeRuntime;

// Runtime Host Capabilities

/// @brief Runtime capability matrix probed for the active host platform and build configuration.
///
/// Shared IDE code branches on `IdeHostCapabilities` instead of scattering closed `#ifdef` blocks,
/// enabling uniform graceful degradation across desktop, mobile, and WebAssembly hosts as well
/// as optional promotion via a remote companion daemon.
struct IdeHostCapabilities {
  /// Stable lowercase platform label (`"macos"`, `"windows"`, `"linux"`, `"android"`, `"ios"`, `"web"`).
  std::string platform_name;
  /// `true` on phone and tablet mobile hosts (`android`, `ios`).
  bool is_mobile = false;
  /// `true` on WebAssembly (`web`).
  bool is_web = false;
  /// `true` when spawning local child processes (compilers, LSP servers, tools) is supported.
  bool local_process = false;
  /// `true` when interactive local shell PTY sessions (`HuxerUI::Terminal` `OpenShellAsync`) are supported.
  bool local_shell = false;
  /// `true` when native recursive directory watching (FSEvents / ReadDirectoryChangesW / inotify) is available.
  bool local_fswatch = false;
  /// `true` when local `HuxerUI::Git` (`libgit2`) operations are compiled in and supported at runtime.
  bool local_git = false;
  /// `true` when local `HuxerUI::SQLite` state persistence is compiled in and supported at runtime.
  bool local_sqlite = false;
  /// `true` when external `HuxerUI::PluginKit` worker plugins are enabled in this build.
  bool plugin_host = false;
  /// `true` when the host windowing system supports multiple independent IDE windows.
  bool multi_window = false;
  /// `true` when native OS drag-and-drop delivers directory grants directly.
  bool directory_drop = false;
  /// `true` when connecting to a remote companion daemon (via WebSocket / LocalNetwork) is available.
  bool remote_companion = true;

  bool operator==(const IdeHostCapabilities&) const = default;
};

/// @brief Detects the effective runtime capabilities for the active platform and build configuration.
/// @return Immutable `IdeHostCapabilities` snapshot for UI adaptation and service initialization.
IdeHostCapabilities DetectHostCapabilities();

// IdeRuntime & Application Installation

/// @brief Module registration hook invoked once during `IdeRuntime::Initialize()`.
///
/// Host applications use module callbacks to register built-in panels, document views, commands,
/// custom menus, icons, syntax grammar packages, or language/project adapters purely via public APIs.
using IdeModuleCallback = std::function<void(IdeRuntime&)>;

/// @brief Factory callback synthesizing a `VectorAsset` icon for the requested logical size in dp.
using IdeIconFactory = std::function<VectorAsset(float size_dp)>;

/// @brief Granular feature toggles controlling which built-in workbench panels and document viewers are registered.
///
/// Defaults to `All()` for a full IDE workbench. Domain-specific host applications (such as a
/// Markdown studio, shader workbench, or lightweight editor) can start from `MinimalEditor()` or
/// `None()` and enable only the subsystems they need.
struct IdeBuiltinFeatures {
  bool explorer = true;
  bool search = true;
  bool git = true;
  bool outline = true;
  bool extensions = true;
  bool terminal = true;
  bool problems = true;
  bool build = true;
  bool debug = true;
  bool output = true;
  bool markdown_preview = true;
  bool diff_viewer = true;

  /// @brief Enables every built-in panel and document viewer.
  static constexpr IdeBuiltinFeatures All() noexcept { return IdeBuiltinFeatures{}; }

  /// @brief Disables every built-in panel and optional document viewer (keeps Settings tab).
  static constexpr IdeBuiltinFeatures None() noexcept {
    return IdeBuiltinFeatures{
        .explorer = false,
        .search = false,
        .git = false,
        .outline = false,
        .extensions = false,
        .terminal = false,
        .problems = false,
        .build = false,
        .debug = false,
        .output = false,
        .markdown_preview = false,
        .diff_viewer = false,
    };
  }

  /// @brief Lightweight editor preset: Explorer, Search, Markdown preview, and Diff viewer only.
  static constexpr IdeBuiltinFeatures MinimalEditor() noexcept {
    IdeBuiltinFeatures f = None();
    f.explorer = true;
    f.search = true;
    f.markdown_preview = true;
    f.diff_viewer = true;
    return f;
  }

  bool operator==(const IdeBuiltinFeatures&) const = default;
};

/// @brief Configuration options passed to `huxerui::ide::Install()` or `IdeRuntime`'s constructor.
struct IdeOptions {
  /// Application brand name shown in welcome screens, default titles, and status hints (default `"IDE"`).
  std::string app_name = "IDE";
  /// Custom deep-link URL scheme handled by `HandleDeepLinkAsync()` (for example `"myide"` for `myide://`).
  std::string url_scheme;
  /// Preferred theme identifier activated once registered in `IdeRuntime::Themes()` (empty = first registered theme).
  std::string default_theme_id;
  /// Optional host brand icon asset rendered in the title bar and welcome surface (vector, raster, or resource key).
  std::optional<ImageVariant> app_icon;
  /// Optional fallback brand icon factory when programmatic synthesis is preferred over `app_icon`.
  IdeIconFactory app_icon_factory;
  /// Byte and line thresholds activating automatic large-file mode.
  LargeFilePolicy large_file_policy{};
  /// Granular selection of built-in panels and document viewers registered during `Initialize()`.
  IdeBuiltinFeatures builtin_features = IdeBuiltinFeatures::All();
  /// Optional custom ignored directory patterns overriding `WorkspaceService::DefaultIgnoredDirectories()`.
  std::optional<std::vector<std::string>> ignored_directories;
  /// Optional fallback Git commit author name used when local/global Git config has no `user.name`.
  std::string fallback_git_author_name;
  /// Optional fallback Git commit author email used when local/global Git config has no `user.email`.
  std::string fallback_git_author_email;
  /// Optional explicit storage directory overriding `AppDirectories::Data()` (useful for isolated tests).
  std::optional<File> storage_directory_override;
  /// Optional explicit plugin profile directory overriding `<storage_dir>/plugins`.
  std::optional<File> plugin_directory_override;
  /// Optional explicit `hpk-worker` executable path overriding auto-discovery beside the host executable.
  std::optional<File> plugin_worker_executable_override;
  /// Optional explicit directory of host-bundled plugin packages (each subdirectory containing `plugin.json`,
  /// or `.hpk` bundles) overriding auto-discovery beside the host executable (`<exe_dir>/plugins` on
  /// Windows/Linux, `<bundle>/Contents/PlugIns` on macOS).
  std::optional<File> bundled_plugins_directory_override;
  /// Preferred execution isolation mode when installing host-bundled plugins (`InProcess` by default for
  /// first-party plugins compiled alongside the host; automatically falls back to a package-supported mode).
  PluginExecutionMode bundled_plugin_execution_mode = PluginExecutionMode::InProcess;
  /// Optional module setup callbacks executed in order after built-in core services initialize.
  std::vector<IdeModuleCallback> modules;
};

/// @brief Options controlling `IdeRuntime::SaveDocumentAsync()` and `SaveAllDocumentsAsync()`.
struct SaveDocumentOptions {
  /// `true` when triggered by the automatic save engine (silently skips untitled drafts and save actions).
  bool is_auto_save = false;
  /// When `true` and `!is_auto_save`, applies configured save actions (`editor.formatOnSave`,
  /// `files.trimTrailingWhitespace`, `files.insertFinalNewline`).
  bool run_save_actions = true;
  /// When `true`, refreshes Git working-tree status after saving (`SaveAllDocumentsAsync` refreshes once at the end).
  bool refresh_git = true;

  bool operator==(const SaveDocumentOptions&) const = default;
};

/// @brief Central IDE application runtime exposed as a frozen HuxerUI app service (`UseService<IdeRuntime>()`).
///
/// Owns and coordinates all core IDE services: `VfsRegistry`, `WorkspaceService`, `DocumentManager`,
/// `CommandRegistry`, `PanelRegistry`, `DocumentViewRegistry`, `WorkbenchController`, `PathIndex`,
/// `TextSearchService`, `SyntaxRegistry`, `IdeGitService`, and `IdeStateStore`.
///
/// Service accessor pointers are immutable for the lifetime of `IdeRuntime`. UI mutations and
/// activation helpers should be invoked on the application UI thread; async tasks offload disk,
/// search, Git, and SQLite I/O onto worker threads automatically.
class IdeRuntime final : public std::enable_shared_from_this<IdeRuntime> {
public:
  /// @brief Constructs an uninitialized `IdeRuntime` with the given options.
  ///
  /// Call `Initialize()` before using commands, panels, or persistence (called automatically by `Install()`).
  ///
  /// @param options Runtime branding, theme, large-file policy, storage, and module hooks.
  explicit IdeRuntime(IdeOptions options = {});
  IdeRuntime(const IdeRuntime&) = delete;
  IdeRuntime& operator=(const IdeRuntime&) = delete;
  ~IdeRuntime();

  // Configuration & Service Accessors

  /// @brief Returns the effective `IdeOptions` used to configure this runtime.
  /// @return Immutable reference to `IdeOptions`.
  const IdeOptions& Options() const noexcept;

  /// @brief Returns the runtime host capabilities detected for this platform.
  /// @return Immutable reference to `IdeHostCapabilities`.
  const IdeHostCapabilities& Capabilities() const noexcept;

  /// @brief Returns the scheme-extensible Virtual File System registry (`file://`, `ref://`, `memory://`, `git://`).
  /// @return Non-null shared pointer to `VfsRegistry`.
  std::shared_ptr<VfsRegistry> Vfs() const noexcept;

  /// @brief Returns the progressive L0/L1/L2 workspace service.
  /// @return Non-null shared pointer to `WorkspaceService`.
  std::shared_ptr<WorkspaceService> Workspace() const noexcept;

  /// @brief Returns the open document manager and `DocumentEventBus` owner.
  /// @return Non-null shared pointer to `DocumentManager`.
  std::shared_ptr<DocumentManager> Documents() const noexcept;

  /// @brief Returns the workbench command, shortcut, and `when`-context registry.
  /// @return Non-null shared pointer to `CommandRegistry`.
  std::shared_ptr<CommandRegistry> Commands() const noexcept;

  /// @brief Returns the dockable tool panel registry.
  /// @return Non-null shared pointer to `PanelRegistry`.
  std::shared_ptr<PanelRegistry> Panels() const noexcept;

  /// @brief Returns the custom document viewer registry (Markdown preview, Diff, etc.).
  /// @return Non-null shared pointer to `DocumentViewRegistry`.
  std::shared_ptr<DocumentViewRegistry> DocumentViews() const noexcept;

  /// @brief Returns the extensible desktop top-level menu bar registry.
  /// @return Non-null shared pointer to `MenuRegistry`.
  std::shared_ptr<MenuRegistry> Menus() const noexcept;

  /// @brief Returns the fine-grained reactive workbench UI state controller.
  /// @return Non-null shared pointer to `WorkbenchController`.
  std::shared_ptr<WorkbenchController> Workbench() const noexcept;

  /// @brief Returns the thread-safe Quick Open fuzzy path index.
  /// @return Non-null shared pointer to `PathIndex`.
  std::shared_ptr<PathIndex> Paths() const noexcept;

  /// @brief Returns the asynchronous multi-file workspace text search service.
  /// @return Non-null shared pointer to `TextSearchService`.
  std::shared_ptr<TextSearchService> Search() const noexcept;

  /// @brief Returns the persistent state store (SQLite on native platforms, JSON file on Web).
  /// @return Shared pointer to `IdeStateStore` (initialized during `Initialize()`).
  std::shared_ptr<IdeStateStore> StateStore() const noexcept;

  /// @brief Returns the syntax grammar registry supplying SweetLine JSON rules to `CodeEditor`.
  /// @return Non-null shared pointer to `SyntaxRegistry`.
  std::shared_ptr<SyntaxRegistry> Syntaxes() const noexcept;

  /// @brief Returns the cross-platform Git service (`HuxerUI::Git` on native platforms, Unsupported stub on Web).
  /// @return Non-null shared pointer to `IdeGitService`.
  std::shared_ptr<IdeGitService> Git() const noexcept;

  /// @brief Returns the extensible, hierarchical Settings registry shared by core subsystems and plugins.
  /// @return Non-null shared pointer to `SettingsRegistry`.
  std::shared_ptr<SettingsRegistry> Settings() const noexcept;

  /// @brief Returns the multi-design-system theme registry driving dynamic theme selection.
  /// @return Non-null shared pointer to `IdeThemeRegistry`.
  std::shared_ptr<IdeThemeRegistry> Themes() const noexcept;

  /// @brief Returns the project system manager coordinating multi-project sync, build, run, and devices.
  /// @return Non-null shared pointer to `ProjectManager`.
  std::shared_ptr<ProjectManager> Projects() const noexcept;

  /// @brief Returns the language intelligence manager coordinating LSP and plugin language providers.
  /// @return Non-null shared pointer to `LanguageManager`.
  std::shared_ptr<LanguageManager> Languages() const noexcept;

  /// @brief Returns the DAP debug manager coordinating breakpoints, adapters, call stacks, variables, and console.
  /// @return Non-null shared pointer to `DebugManager`.
  std::shared_ptr<DebugManager> Debug() const noexcept;

  /// @brief Returns the external `Lib-PluginKit` plugin host manager.
  /// @return Non-null shared pointer to `IdePluginManager`.
  std::shared_ptr<IdePluginManager> Plugins() const noexcept;

  // Extensible Custom Icon Registry

  /// @brief Registers or overrides a custom vector icon factory for a logical `icon_id`.
  ///
  /// Checked before `Lib-IDE`'s built-in icon library when resolving panel, tab, device, and menu icons.
  ///
  /// @param icon_id Logical icon identifier (for example `"android"`, `"docker"`, or a built-in override).
  /// @param factory Callable synthesizing a `VectorAsset` at the requested logical size in dp.
  void RegisterIcon(std::string icon_id, IdeIconFactory factory);

  /// @brief Removes a previously registered custom icon factory.
  /// @param icon_id Logical icon identifier to remove.
  /// @return `true` if a custom factory existed and was removed.
  bool UnregisterIcon(std::string_view icon_id);

  /// @brief Resolves a vector icon for `icon_id`, checking custom icons before built-in IDE icons.
  /// @param icon_id Logical icon identifier.
  /// @param size_dp Desired logical icon size in dp.
  /// @return Resolved `VectorAsset`, or `std::nullopt` when unknown.
  std::optional<VectorAsset> ResolveIcon(std::string_view icon_id, float size_dp = 15.0F) const;

  // High-Level Workspace, Document & Editor Actions

  /// @brief Opens a folder as an L1 workspace in one authoritative coordinated flow.
  ///
  /// Updates `WorkspaceService`, sets `hasWorkspace` command context, records the folder in
  /// `StateStore()`, triggers asynchronous Quick Open path indexing, attaches `IdeGitService`,
  /// and reveals the Explorer panel on desktop when registered.
  ///
  /// @param folder Resolved `VirtualFile` directory handle.
  /// @param remember_key Optional persistent `FileReference` key for restoring scoped grants across restarts.
  /// @return Lazy `Task` resolving to the updated `WorkspaceSnapshot`, or an `IoError`.
  Task<IoResult<WorkspaceSnapshot>> OpenWorkspaceFolderAsync(std::shared_ptr<VirtualFile> folder,
      std::optional<std::string> remember_key = std::nullopt);

  /// @brief Convenience wrapper resolving a native local directory path and opening it via `OpenWorkspaceFolderAsync()`.
  /// @param directory_path Local filesystem directory path.
  /// @return Lazy `Task` resolving to the updated `WorkspaceSnapshot`, or an `IoError`.
  Task<IoResult<WorkspaceSnapshot>> OpenLocalDirectoryAsync(std::string directory_path);

  /// @brief Opens a document by canonical URI and positions/scrolls the caret to `position`.
  ///
  /// Safe even when the target editor mounts lazily after tab activation; the pending navigation
  /// is applied once the editor surface binds.
  ///
  /// @param uri Canonical `VirtualFile` URI to open.
  /// @param position Target zero-based logical line and UTF-16 column coordinate.
  /// @return Lazy `Task` resolving to `true` when the document opened successfully.
  Task<bool> OpenFileAtPositionAsync(std::string uri, TextPosition position);

  /// @brief Steps one entry backward in cross-tab navigation history and opens/positions the target file.
  ///
  /// Automatically suppresses duplicate history recording while replaying the jump so the forward
  /// stack remains intact. Re-opens the target document via VFS if its tab was previously closed.
  ///
  /// @return Lazy `Task` resolving to `true` when a back entry existed and opened successfully.
  Task<bool> NavigateBackAsync();

  /// @brief Steps one entry forward in cross-tab navigation history and opens/positions the target file.
  ///
  /// Automatically suppresses duplicate history recording while replaying the jump so the back
  /// stack remains intact. Re-opens the target document via VFS if its tab was previously closed.
  ///
  /// @return Lazy `Task` resolving to `true` when a forward entry existed and opened successfully.
  Task<bool> NavigateForwardAsync();

  /// @brief Opens (or updates and activates) a synthetic `diff://` tab comparing two text snapshots.
  /// @param request Diff payload specifying original text, modified text, title, and language.
  /// @return Canonical `diff://` URI opened in `DocumentManager`.
  std::string OpenDiffView(DiffSessionRequest request);

  /// @brief Opens or activates the categorized, searchable Settings editor tab (`settings://preferences`).
  /// @param initial_category Optional category name to focus when opening.
  void OpenSettingsTab(std::string_view initial_category = {});

  /// @brief Opens or activates the detail & inline settings editor tab for an installed plugin (`extension://<plugin_id>`).
  /// @param plugin_id Stable plugin identifier (for example `"org.huxerui.ide.android-gradle"`).
  void OpenExtensionTab(std::string_view plugin_id);

  /// @brief Opens an array of picked or drag-and-dropped platform `FileReference`s.
  ///
  /// Regular files open as editor tabs; directories open as the active L1 workspace via
  /// `OpenWorkspaceFolderAsync()`.
  ///
  /// @param references Platform file/directory references delivered by `FilePicker` or drop events.
  /// @return Lazy `Task` completing once all references have been processed.
  Task<void> OpenFileReferencesAsync(std::vector<FileReference> references);

  /// @brief Inserts UTF-8 text at the active editor's current selection (used by menus and mobile symbol bar).
  /// @param text UTF-8 text snippet to insert.
  /// @return `true` if an active editable code editor handled the insertion, `false` otherwise.
  bool InsertTextIntoActiveEditor(std::string_view text);

  /// @brief Executes one Undo step on the currently active code editor surface.
  /// @return `true` if an active editor handled Undo, `false` otherwise.
  bool UndoActiveEditor();

  /// @brief Executes one Redo step on the currently active code editor surface.
  /// @return `true` if an active editor handled Redo, `false` otherwise.
  bool RedoActiveEditor();

  /// @brief Reports whether any open editable non-synthetic document has unsaved edits.
  /// @return `true` if at least one dirty document is open.
  bool HasDirtyDocuments() const;

  /// @brief Returns all open editable non-synthetic documents that currently have unsaved edits.
  /// @return Ordered snapshot of dirty `DocumentModel` handles.
  std::vector<std::shared_ptr<DocumentModel>> DirtyDocuments() const;

  /// @brief Saves one open document through the unified save pipeline (live buffer read, optional save actions,
  ///        atomic write, and optional Git status refresh).
  ///
  /// Pure core service API with no UI dialogs: returns `IoErrorCode::Unsupported` for untitled
  /// (`memory://`) drafts unless `options.is_auto_save` is `true` (which succeeds as a silent no-op).
  ///
  /// @param uri Canonical document URI to save.
  /// @param options Save pipeline flags controlling auto-save semantics, save actions, and Git refresh.
  /// @return Lazy `Task` resolving to success or an `IoError`.
  Task<IoResult<void>> SaveDocumentAsync(std::string uri, SaveDocumentOptions options = {});

  /// @brief Saves all eligible dirty open documents through the unified save pipeline and refreshes Git once.
  /// @param options Save pipeline flags applied to each document.
  /// @return Lazy `Task` resolving to the number of documents persisted.
  Task<std::size_t> SaveAllDocumentsAsync(SaveDocumentOptions options = {});

  // Activation & Session Persistence

  /// @brief Processes a HuxerUI cold-start or single-instance runtime `ApplicationActivation`.
  ///
  /// Routes `FileActivation` entries through `OpenFileReferencesAsync()`, `UrlActivation` URIs
  /// through `HandleDeepLinkAsync()`, and CLI arguments (`--file`, paths, or `file:line:col`)
  /// into workspace folders or editor tabs.
  ///
  /// @param activation HuxerUI activation payload.
  /// @return Lazy `Task` completing once activation routing finishes.
  Task<void> HandleActivationAsync(const ApplicationActivation& activation);

  /// @brief Parses and routes an IDE deep-link URI such as `myide://open?file=/path/a.cpp&line=42&col=1`.
  /// @param uri Incoming parsed `Uri` matching `IdeOptions::url_scheme`.
  /// @return Lazy `Task` resolving to `true` if the URI was recognized and handled.
  Task<bool> HandleDeepLinkAsync(const Uri& uri);

  /// @brief Persists the active workspace session (open tabs, cursors, and dock layout) to `StateStore()`.
  /// @return Lazy `Task` completing once persistence finishes.
  Task<void> SaveSessionAsync();

  /// @brief Restores the persisted session for the active workspace (or L0 global session) from `StateStore()`.
  /// @return Lazy `Task` completing once tabs, cursors, and layout have been restored.
  Task<void> RestoreSessionAsync();

  // Lifecycle Setup

  /// @brief Initializes persistence, core commands, built-in panels/views, event listeners, and user modules.
  ///
  /// Invoked automatically by `huxerui::ide::Install()`. Safe to call directly in headless tests;
  /// subsequent calls after the first initialization are idempotent no-ops.
  ///
  /// @param app_data_directory Optional application data root used when `IdeOptions::storage_directory_override` is unset.
  void Initialize(std::optional<File> app_data_directory = std::nullopt);

  /// @brief Binds the owning application `TaskScope` for background watcher, activation, and persistence tasks.
  /// @param scope Active UI-thread `TaskScope` bound to the application lifecycle.
  void BindApplicationTaskScope(TaskScope scope);

  /// @brief Cleanly shuts down active plugins and background workers before retiring the application `TaskScope`.
  /// @return Lazy `Task` completing once plugin teardown finishes.
  Task<void> ShutdownAsync();

private:
  friend struct detail::RuntimeInternal;
  struct Impl;

  void RegisterCoreCommands();

  std::shared_ptr<Impl> impl_;
};

/// @brief Creates a HuxerUI `ApplicationHook` that installs and initializes `IdeRuntime`.
///
/// Registers `IdeRuntime` as a frozen application service (`UseService<IdeRuntime>()`), initializes
/// persistent storage, wires cold-start and single-instance file/URL activations, and exposes
/// `SaveSessionAsync()` / `RestoreSessionAsync()` for workspace session persistence.
///
/// @param options IDE branding, URL scheme, default theme, large-file policy, and custom module callbacks.
/// @return `ApplicationHook` ready for `AppOptions::application_hooks`.
///
/// @code{.cpp}
/// const Application app{
///     App,
///     AppOptions{
///         .window = {
///             .title = "MyIDE",
///             .initial_size = {1280.0F, 800.0F},
///             .chrome_mode = WindowChromeMode::Custom,
///             .content_mode = WindowContentMode::EdgeToEdge,
///             .title_bar_height = 36.0F,
///         },
///         .single_instance = true,
///         .application_hooks = {huxerui::ide::Install({.app_name = "MyIDE", .url_scheme = "myide"})},
///         .window_hooks = {huxerui::ide::InstallWindow()},
///     },
/// };
/// @endcode
ApplicationHook Install(IdeOptions options = {});

/// @brief Creates a HuxerUI `WindowHook` binding registered workbench keyboard shortcuts to each host window.
/// @return `WindowHook` ready for `AppOptions::window_hooks`.
WindowHook InstallWindow();

} // namespace huxerui::ide
