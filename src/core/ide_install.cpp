#include <huxerui/ide/app.h>

#include "core/runtime_internal.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/internal_ui.h"

#if defined(HUXERUI_IDE_HAS_CODEEDITOR) && defined(HUXERUI_IDE_HAS_SWEETLINE)
#include "core/sweetline_highlighter.h"
#endif

#include <nlohmann/json.hpp>

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <map>
#include <mutex>
#include <utility>

namespace huxerui::ide {
namespace {

std::string PercentDecode(std::string_view encoded) {
  std::string out;
  out.reserve(encoded.size());
  auto hex_val = [](char c) -> int {
    if (c >= '0' && c <= '9') {
      return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
      return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
      return 10 + (c - 'A');
    }
    return -1;
  };
  for (std::size_t i = 0; i < encoded.size(); ++i) {
    if (encoded[i] == '%' && i + 2 < encoded.size()) {
      const int hi = hex_val(encoded[i + 1]);
      const int lo = hex_val(encoded[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
    } else if (encoded[i] == '+') {
      out.push_back(' ');
      continue;
    }
    out.push_back(encoded[i]);
  }
  return out;
}

std::map<std::string, std::string> ParseQuery(std::string_view query) {
  std::map<std::string, std::string> params;
  std::size_t pos = 0;
  while (pos < query.size()) {
    const std::size_t amp = query.find('&', pos);
    const std::string_view pair = amp == std::string_view::npos ? query.substr(pos) : query.substr(pos, amp - pos);
    const std::size_t eq = pair.find('=');
    if (eq != std::string_view::npos) {
      params[PercentDecode(pair.substr(0, eq))] = PercentDecode(pair.substr(eq + 1));
    } else if (!pair.empty()) {
      params[PercentDecode(pair)] = {};
    }
    if (amp == std::string_view::npos) {
      break;
    }
    pos = amp + 1;
  }
  return params;
}

std::int64_t NowEpochMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::string TaskCategoryCommandLabel(std::string_view category) {
  if (category == "build") return "Build";
  if (category == "test") return "Test";
  if (category == "package") return "Package";
  if (category == "clean") return "Clean";
  return "Task";
}

std::string TaskMenuGroupForCategory(std::string_view category) {
  if (category == "build") return "2_tasks_build";
  if (category == "test") return "3_tasks_test";
  if (category == "package") return "4_tasks_package";
  if (category == "clean") return "5_tasks_clean";
  return "6_tasks_other";
}

std::string SanitizeTaskIdentifier(std::string_view task_id) {
  std::string out;
  out.reserve(task_id.size());
  for (const unsigned char ch : task_id) {
    if (std::isalnum(ch) != 0 || ch == '.' || ch == '_' || ch == '-' || ch == ':') {
      out.push_back(static_cast<char>(ch));
    } else {
      out.push_back('_');
    }
  }
  return out;
}

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
namespace ce = huxerui::codeeditor;

ce::Document CreateEditorDocumentSync(const std::shared_ptr<DocumentModel>& doc) {
  if (!doc) {
    return ce::Document{};
  }
  if (!doc->text.empty() && !detail::IsValidUtf8(doc->text)) {
    return ce::Document(detail::SanitizeUtf8Lossy(doc->text));
  }
  // Normal-sized documents already have their UTF-8 payload loaded into `doc->text` by
  // `DocumentManager::OpenFileAsync()`. Construct the editor buffer in memory rather than
  // calling `ce::Document::FromFile()` so open tabs do not retain OS read-only mmap locks
  // on Windows (which block atomic saves, `mcpp add/remove`, `git`, and external formatters).
  // Large files (`doc->is_large_file`) continue to use zero-copy mmap in `LoadLargeDocumentOnWorker()`.
  return ce::Document(doc->text);
}

std::shared_ptr<ce::DecorationProvider> CreateSyntaxProvider(const IdeRuntime& runtime, const std::string& language_id,
    bool is_large_file) {
#if defined(HUXERUI_IDE_HAS_SWEETLINE)
  if (language_id.empty()) {
    return nullptr;
  }
  auto grammar = runtime.Syntaxes()->GrammarJson(language_id);
  if (!grammar) {
    return nullptr;
  }
  detail::IdeSweetLineDecorationProvider::Options opts;
  opts.enable_rich_decorations = !is_large_file;
  return std::make_shared<detail::IdeSweetLineDecorationProvider>(std::move(*grammar), opts);
#else
  (void)runtime;
  (void)language_id;
  (void)is_large_file;
  return nullptr;
#endif
}
#endif // HUXERUI_IDE_HAS_CODEEDITOR

} // namespace

struct IdeRuntime::Impl final {
  IdeOptions options;
  IdeHostCapabilities capabilities;
  std::shared_ptr<VfsRegistry> vfs;
  std::shared_ptr<WorkspaceService> workspace;
  std::shared_ptr<DocumentManager> documents;
  std::shared_ptr<CommandRegistry> commands;
  std::shared_ptr<PanelRegistry> panels;
  std::shared_ptr<DocumentViewRegistry> document_views;
  std::shared_ptr<MenuRegistry> menus;
  std::shared_ptr<WorkbenchController> workbench;
  std::shared_ptr<PathIndex> paths;
  std::shared_ptr<TextSearchService> search;
  std::shared_ptr<SyntaxRegistry> syntaxes;
  std::shared_ptr<IdeGitService> git;
  std::shared_ptr<SettingsRegistry> settings;
  std::shared_ptr<IdeThemeRegistry> themes;
  std::shared_ptr<Resources> resources;
  std::shared_ptr<ProjectManager> projects;
  std::shared_ptr<LanguageManager> languages;
  std::shared_ptr<DebugManager> debug;
  std::shared_ptr<IdePluginManager> plugins;
  std::shared_ptr<IdeStateStore> state_store;
  std::optional<TaskScope> app_task_scope;
  IdeSubscription doc_bus_subscription;
  IdeSubscription project_watch_subscription;
  IdeSubscription project_snapshot_subscription;
  IdeSubscription project_envs_subscription;
  IdeSubscription settings_subscription;
  IdeSubscription themes_subscription;
  IdeSubscription language_override_subscription;
  std::mutex language_overrides_mutex;
  std::map<std::string, std::string, std::less<>> persisted_language_overrides;
  std::atomic<bool> restoring_language_overrides{false};
  std::vector<std::string> registered_theme_commands;
  std::mutex project_task_sync_mutex;
  std::string last_synced_project_key;
  std::string last_synced_build_task_id;
  std::vector<sdk::ProjectTask> last_synced_project_tasks;
  std::vector<std::string> registered_project_task_commands;
  std::vector<std::string> registered_project_task_menu_items;
  std::atomic<bool> syncing_theme{false};
  std::atomic<bool> syncing_keymap{false};
  std::atomic<bool> restoring_keymap_overrides{false};

  mutable std::mutex runtime_mutex;
  detail::ReactiveCell<detail::SettingsCategoryRequest> settings_category_request{};
  std::map<std::string, IdeIconFactory, std::less<>> custom_icons;
  std::map<std::string, DiffSessionRequest, std::less<>> diff_sessions;
  std::map<std::string, TextPosition, std::less<>> pending_navigation;
  std::vector<detail::ActiveEditorHooks> mounted_editor_hooks;
#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
  std::map<std::string, std::shared_ptr<detail::CachedEditorDocument>, std::less<>> editor_cache;
#endif
  std::atomic<std::uint64_t> next_diff_id{1};
  bool initialized = false;
};

// Internal UI Bridge (detail::RuntimeInternal)

namespace detail {

std::optional<DiffSessionRequest> RuntimeInternal::FindDiffSession(const IdeRuntime& runtime, std::string_view uri) {
  const std::string canonical = VfsRegistry::NormalizeUri(uri);
  std::lock_guard lock(runtime.impl_->runtime_mutex);
  if (const auto it = runtime.impl_->diff_sessions.find(canonical); it != runtime.impl_->diff_sessions.end()) {
    return it->second;
  }
  return std::nullopt;
}

std::optional<TextPosition> RuntimeInternal::ConsumePendingNavigation(IdeRuntime& runtime, std::string_view uri) {
  const std::string canonical = VfsRegistry::NormalizeUri(uri);
  std::lock_guard lock(runtime.impl_->runtime_mutex);
  if (const auto it = runtime.impl_->pending_navigation.find(canonical);
      it != runtime.impl_->pending_navigation.end()) {
    const TextPosition pos = it->second;
    runtime.impl_->pending_navigation.erase(it);
    return pos;
  }
  return std::nullopt;
}

State<SettingsCategoryRequest> RuntimeInternal::ObservableSettingsCategoryRequest(const IdeRuntime& runtime) {
  return runtime.impl_->settings_category_request.Observable();
}

SettingsCategoryRequest RuntimeInternal::GetSettingsCategoryRequest(const IdeRuntime& runtime) {
  return runtime.impl_->settings_category_request.Get();
}

void RuntimeInternal::SetActiveEditorHooks(IdeRuntime& runtime, ActiveEditorHooks hooks) {
  hooks.uri = VfsRegistry::NormalizeUri(hooks.uri);
  std::lock_guard lock(runtime.impl_->runtime_mutex);
  auto& list = runtime.impl_->mounted_editor_hooks;
  if (!hooks.pane_id.empty()) {
    for (auto& existing : list) {
      if (existing.pane_id == hooks.pane_id) {
        existing = std::move(hooks);
        return;
      }
    }
  } else {
    for (auto& existing : list) {
      if (existing.pane_id.empty() && existing.uri == hooks.uri) {
        existing = std::move(hooks);
        return;
      }
    }
  }
  list.push_back(std::move(hooks));
}

void RuntimeInternal::ClearActiveEditorHooks(IdeRuntime& runtime, std::string_view pane_id_or_uri) {
  const std::string canonical = VfsRegistry::NormalizeUri(pane_id_or_uri);
  std::lock_guard lock(runtime.impl_->runtime_mutex);
  std::erase_if(runtime.impl_->mounted_editor_hooks, [&](const ActiveEditorHooks& h) {
    return (!h.pane_id.empty() && h.pane_id == pane_id_or_uri) || h.uri == canonical;
  });
}

std::optional<ActiveEditorHooks> RuntimeInternal::GetActiveEditorHooks(const IdeRuntime& runtime) {
  const std::string active_tab = runtime.impl_->workbench ? runtime.impl_->workbench->ActiveEditorTabId() : std::string{};
  const std::string active_uri = runtime.impl_->documents ? runtime.impl_->documents->ActiveUri() : std::string{};
  std::lock_guard lock(runtime.impl_->runtime_mutex);
  const auto& list = runtime.impl_->mounted_editor_hooks;
  if (list.empty()) {
    return std::nullopt;
  }
  // 1. Exact match on the focused split tab instance.
  if (!active_tab.empty()) {
    for (auto it = list.rbegin(); it != list.rend(); ++it) {
      if (it->tab_id == active_tab) {
        return *it;
      }
    }
  }
  // 2. Fall back to any mounted pane matching the active document URI.
  if (!active_uri.empty()) {
    for (auto it = list.rbegin(); it != list.rend(); ++it) {
      if (it->uri == active_uri) {
        return *it;
      }
    }
  }
  return list.back();
}

std::optional<std::string> RuntimeInternal::ReadLiveEditorText(const IdeRuntime& runtime, std::string_view uri) {
  const std::string canonical = VfsRegistry::NormalizeUri(uri);
#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
  std::shared_ptr<CachedEditorDocument> cached;
  {
    std::lock_guard lock(runtime.impl_->runtime_mutex);
    if (const auto it = runtime.impl_->editor_cache.find(canonical); it != runtime.impl_->editor_cache.end()) {
      cached = it->second;
    }
  }
  if (cached && cached->loaded_from_disk) {
    return cached->document.GetText();
  }
#endif
  std::function<std::optional<std::string>()> fallback_reader;
  {
    std::lock_guard lock(runtime.impl_->runtime_mutex);
    for (auto it = runtime.impl_->mounted_editor_hooks.rbegin(); it != runtime.impl_->mounted_editor_hooks.rend();
         ++it) {
      if (it->uri == canonical && it->read_text) {
        fallback_reader = it->read_text;
        break;
      }
    }
  }
  return fallback_reader ? fallback_reader() : std::nullopt;
}

std::optional<TaskScope> RuntimeInternal::AppTaskScope(const IdeRuntime& runtime) {
  return runtime.impl_->app_task_scope;
}

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
std::shared_ptr<CachedEditorDocument> RuntimeInternal::GetOrCreateEditorEntry(IdeRuntime& runtime,
    const std::shared_ptr<DocumentModel>& doc) {
  if (!doc) {
    return nullptr;
  }
  const std::string canonical = VfsRegistry::NormalizeUri(doc->uri);
  {
    std::lock_guard lock(runtime.impl_->runtime_mutex);
    if (const auto it = runtime.impl_->editor_cache.find(canonical); it != runtime.impl_->editor_cache.end()) {
      return it->second;
    }
  }

  auto entry = std::make_shared<CachedEditorDocument>();
  entry->language_id = doc->language_id;
  entry->language_config = std::make_shared<ce::LanguageConfiguration>(ce::LanguageConfiguration{
      .language_id = doc->language_id,
  });
  entry->syntax_provider = CreateSyntaxProvider(runtime, doc->language_id, doc->is_large_file);
  if (!doc->is_large_file) {
    entry->document = CreateEditorDocumentSync(doc);
    entry->loaded_from_disk = true;
  } else {
    entry->document = ce::Document(std::string{});
    entry->loaded_from_disk = false;
  }

  std::lock_guard lock(runtime.impl_->runtime_mutex);
  auto [it, inserted] = runtime.impl_->editor_cache.emplace(canonical, entry);
  return it->second;
}

huxerui::codeeditor::Document RuntimeInternal::CheckoutEditorDocument(IdeRuntime& runtime,
    const std::shared_ptr<DocumentModel>& doc, std::string_view pane_id, bool& out_is_primary) {
  auto entry = GetOrCreateEditorEntry(runtime, doc);
  if (!entry) {
    out_is_primary = true;
    return ce::Document{};
  }
  std::lock_guard lock(runtime.impl_->runtime_mutex);
  if (entry->primary_pane_id.empty() || entry->primary_pane_id == pane_id) {
    entry->primary_pane_id = std::string(pane_id);
    out_is_primary = true;
    return entry->document;
  }
  // Concurrent split pane on the same URI: check if already checked out for this pane.
  for (const auto& [pid, secondary_doc] : entry->secondary_panes) {
    if (pid == pane_id) {
      out_is_primary = false;
      return secondary_doc;
    }
  }
  // Read-only large files cannot be mutated, so sharing the zero-copy mmap handle is safe.
  if (doc && doc->is_large_file && doc->is_read_only) {
    out_is_primary = false;
    entry->secondary_panes.emplace_back(std::string(pane_id), entry->document);
    return entry->document;
  }
  // Editable documents get an independent CodeEditor buffer kept live-synced via DocumentEventBus.
  ce::Document copy(entry->document.GetText());
  entry->secondary_panes.emplace_back(std::string(pane_id), copy);
  out_is_primary = false;
  return copy;
}

void RuntimeInternal::ReleaseEditorDocument(IdeRuntime& runtime, std::string_view uri, std::string_view pane_id) {
  const std::string canonical = VfsRegistry::NormalizeUri(uri);
  std::lock_guard lock(runtime.impl_->runtime_mutex);
  const auto it = runtime.impl_->editor_cache.find(canonical);
  if (it == runtime.impl_->editor_cache.end() || !it->second) {
    return;
  }
  auto& entry = *it->second;
  if (entry.primary_pane_id == pane_id) {
    if (!entry.secondary_panes.empty()) {
      entry.primary_pane_id = std::move(entry.secondary_panes.front().first);
      entry.document = std::move(entry.secondary_panes.front().second);
      entry.secondary_panes.erase(entry.secondary_panes.begin());
    } else {
      entry.primary_pane_id.clear();
    }
    return;
  }
  std::erase_if(entry.secondary_panes, [&](const auto& pair) { return pair.first == pane_id; });
}

void RuntimeInternal::UpdatePaneEditorDocument(IdeRuntime& runtime, std::string_view uri, std::string_view pane_id,
    huxerui::codeeditor::Document reloaded_doc) {
  const std::string canonical = VfsRegistry::NormalizeUri(uri);
  std::lock_guard lock(runtime.impl_->runtime_mutex);
  const auto it = runtime.impl_->editor_cache.find(canonical);
  if (it == runtime.impl_->editor_cache.end() || !it->second) {
    return;
  }
  auto& entry = *it->second;
  if (entry.primary_pane_id == pane_id) {
    entry.document = std::move(reloaded_doc);
    entry.loaded_from_disk = true;
    return;
  }
  for (auto& [pid, secondary_doc] : entry.secondary_panes) {
    if (pid == pane_id) {
      secondary_doc = std::move(reloaded_doc);
      return;
    }
  }
}

void RuntimeInternal::FinishLargeFileLoad(IdeRuntime& runtime, std::string_view uri,
    huxerui::codeeditor::Document loaded_doc) {
  const std::string canonical = VfsRegistry::NormalizeUri(uri);
  std::lock_guard lock(runtime.impl_->runtime_mutex);
  if (const auto it = runtime.impl_->editor_cache.find(canonical); it != runtime.impl_->editor_cache.end()) {
    it->second->document = std::move(loaded_doc);
    it->second->loaded_from_disk = true;
  }
}
#endif

} // namespace detail

IdeRuntime::IdeRuntime(IdeOptions options) : impl_(std::make_shared<Impl>()) {
  impl_->options = std::move(options);
  impl_->capabilities = DetectHostCapabilities();
  impl_->vfs = std::make_shared<VfsRegistry>();
  impl_->workspace = std::make_shared<WorkspaceService>(impl_->vfs);
  impl_->documents = std::make_shared<DocumentManager>(impl_->vfs, impl_->options.large_file_policy);
  impl_->commands = std::make_shared<CommandRegistry>();
  impl_->panels = std::make_shared<PanelRegistry>();
  impl_->document_views = std::make_shared<DocumentViewRegistry>();
  impl_->menus = std::make_shared<MenuRegistry>();
  impl_->workbench = std::make_shared<WorkbenchController>(impl_->panels);
  impl_->paths = std::make_shared<PathIndex>();
  impl_->search = std::make_shared<TextSearchService>(impl_->vfs);
  impl_->syntaxes = std::make_shared<SyntaxRegistry>();
  impl_->git = std::make_shared<IdeGitService>(impl_->vfs);
  if (impl_->options.ignored_directories) {
    impl_->workspace->SetIgnoredDirectories(*impl_->options.ignored_directories);
  }
  if (!impl_->options.fallback_git_author_name.empty() || !impl_->options.fallback_git_author_email.empty()) {
    impl_->git->SetFallbackIdentity(impl_->options.fallback_git_author_name, impl_->options.fallback_git_author_email);
  }
  impl_->settings = std::make_shared<SettingsRegistry>();
  impl_->themes = std::make_shared<IdeThemeRegistry>();
  impl_->projects = std::make_shared<ProjectManager>(impl_->workspace);
  impl_->languages = std::make_shared<LanguageManager>(impl_->workspace, impl_->documents, impl_->vfs);
  impl_->languages->AttachDocumentViews(impl_->document_views);
  impl_->debug = std::make_shared<DebugManager>(impl_->workspace, impl_->documents, impl_->projects);
  std::weak_ptr<IdeRuntime> weak_self_init;
  (void)weak_self_init;
  impl_->plugins = std::make_shared<IdePluginManager>(PluginHostServices{
      .workspace = impl_->workspace,
      .projects = impl_->projects,
      .languages = impl_->languages,
      .debug = impl_->debug,
      .panels = impl_->panels,
      .document_views = impl_->document_views,
      .settings = impl_->settings,
      .workbench = impl_->workbench,
      .commands = impl_->commands,
      .open_document = {},
  });
}

IdeRuntime::~IdeRuntime() = default;

const IdeOptions& IdeRuntime::Options() const noexcept { return impl_->options; }
const IdeHostCapabilities& IdeRuntime::Capabilities() const noexcept { return impl_->capabilities; }
std::shared_ptr<VfsRegistry> IdeRuntime::Vfs() const noexcept { return impl_->vfs; }
std::shared_ptr<WorkspaceService> IdeRuntime::Workspace() const noexcept { return impl_->workspace; }
std::shared_ptr<DocumentManager> IdeRuntime::Documents() const noexcept { return impl_->documents; }
std::shared_ptr<CommandRegistry> IdeRuntime::Commands() const noexcept { return impl_->commands; }
std::shared_ptr<PanelRegistry> IdeRuntime::Panels() const noexcept { return impl_->panels; }
std::shared_ptr<DocumentViewRegistry> IdeRuntime::DocumentViews() const noexcept { return impl_->document_views; }
std::shared_ptr<MenuRegistry> IdeRuntime::Menus() const noexcept { return impl_->menus; }
std::shared_ptr<WorkbenchController> IdeRuntime::Workbench() const noexcept { return impl_->workbench; }
std::shared_ptr<PathIndex> IdeRuntime::Paths() const noexcept { return impl_->paths; }
std::shared_ptr<TextSearchService> IdeRuntime::Search() const noexcept { return impl_->search; }
std::shared_ptr<IdeStateStore> IdeRuntime::StateStore() const noexcept { return impl_->state_store; }
std::shared_ptr<SyntaxRegistry> IdeRuntime::Syntaxes() const noexcept { return impl_->syntaxes; }
std::shared_ptr<IdeGitService> IdeRuntime::Git() const noexcept { return impl_->git; }
std::shared_ptr<SettingsRegistry> IdeRuntime::Settings() const noexcept { return impl_->settings; }
std::shared_ptr<IdeThemeRegistry> IdeRuntime::Themes() const noexcept { return impl_->themes; }
std::shared_ptr<ProjectManager> IdeRuntime::Projects() const noexcept { return impl_->projects; }
std::shared_ptr<LanguageManager> IdeRuntime::Languages() const noexcept { return impl_->languages; }
std::shared_ptr<DebugManager> IdeRuntime::Debug() const noexcept { return impl_->debug; }
std::shared_ptr<IdePluginManager> IdeRuntime::Plugins() const noexcept { return impl_->plugins; }

void IdeRuntime::RegisterIcon(std::string icon_id, IdeIconFactory factory) {
  if (icon_id.empty() || !factory) {
    return;
  }
  std::lock_guard lock(impl_->runtime_mutex);
  impl_->custom_icons[std::move(icon_id)] = std::move(factory);
}

bool IdeRuntime::UnregisterIcon(std::string_view icon_id) {
  std::lock_guard lock(impl_->runtime_mutex);
  if (const auto it = impl_->custom_icons.find(icon_id); it != impl_->custom_icons.end()) {
    impl_->custom_icons.erase(it);
    return true;
  }
  return false;
}

std::optional<VectorAsset> IdeRuntime::ResolveIcon(std::string_view icon_id, float size_dp) const {
  IdeIconFactory factory;
  {
    std::lock_guard lock(impl_->runtime_mutex);
    if (const auto it = impl_->custom_icons.find(icon_id); it != impl_->custom_icons.end()) {
      factory = it->second;
    }
  }
  if (factory) {
    return factory(size_dp);
  }
  return ui::ResolveIdeIcon(icon_id, size_dp, impl_->resources.get());
}

void IdeRuntime::Initialize(std::optional<File> app_data_directory) {
  if (impl_->initialized) {
    return;
  }
  impl_->initialized = true;
  try {
    impl_->resources = UseService<Resources>();
  } catch (...) {
  }

  std::optional<File> base_storage_dir = impl_->options.storage_directory_override
                                             ? impl_->options.storage_directory_override
                                             : app_data_directory;
  if (base_storage_dir) {
    impl_->state_store = CreateDefaultStateStore(*base_storage_dir);
  }

  std::optional<File> plugin_dir = impl_->options.plugin_directory_override;
  if (!plugin_dir && base_storage_dir) {
    plugin_dir = base_storage_dir->Child("plugins");
  }
  std::weak_ptr<IdeRuntime> weak_rt_for_plugins = weak_from_this();
  impl_->plugins = std::make_shared<IdePluginManager>(PluginHostServices{
      .workspace = impl_->workspace,
      .projects = impl_->projects,
      .languages = impl_->languages,
      .debug = impl_->debug,
      .panels = impl_->panels,
      .document_views = impl_->document_views,
      .settings = impl_->settings,
      .workbench = impl_->workbench,
      .commands = impl_->commands,
      .open_document =
          [weak_rt_for_plugins](std::string uri, TextPosition pos) -> Task<bool> {
            if (auto rt = weak_rt_for_plugins.lock()) {
              co_return co_await rt->OpenFileAtPositionAsync(std::move(uri), pos);
            }
            co_return false;
          },
  });
  impl_->plugins->Initialize(std::move(plugin_dir), impl_->options.plugin_worker_executable_override,
      impl_->options.bundled_plugins_directory_override, impl_->options.bundled_plugin_execution_mode);

  impl_->commands->SetContext("isWeb", impl_->capabilities.is_web);
  impl_->commands->SetContext("isMobile", impl_->capabilities.is_mobile);
  impl_->commands->SetContext("hasLocalShell", impl_->capabilities.local_shell);
  impl_->commands->SetContext("hasLocalGit", impl_->capabilities.local_git);
  impl_->commands->SetContext("hasWorkspace", false);
  impl_->commands->SetContext("hasProjects", false);
  impl_->commands->SetContext("hasActiveDocument", !impl_->documents->ActiveUri().empty());

  // Register built-in JetBrains (default), VS Code, Xcode, and Sublime Text keymap presets.
  detail::CommandInternal::RegisterBuiltinKeymapPresets(*impl_->commands);

  // Apply preferred default theme ID before host modules register their themes.
  if (!impl_->options.default_theme_id.empty()) {
    impl_->themes->SetPreferredThemeId(impl_->options.default_theme_id);
  }

  // Register core categorized & hierarchical built-in settings (plugins append via runtime->Settings()->Register()).
  {
    auto& s = *impl_->settings;
    s.Register(SettingDescriptor{
        .id = "appearance.language",
        .category = "Appearance",
        .subcategory = "Interface",
        .title = "Display Language",
        .description = "Choose the user interface language. System Default follows your operating system locale.",
        .keywords = {"language", "locale", "i18n", "chinese", "english", "语言", "中文"},
        .kind = SettingKind::Enum,
        .default_value = std::string("auto"),
        .enum_options = {
            {.value = "auto", .label = "System Default"},
            {.value = "en", .label = "English"},
            {.value = "zh-Hans", .label = "简体中文"},
        },
        .order = 5,
    });
    {
      std::vector<SettingEnumOption> km_opts;
      for (const auto& preset : impl_->commands->KeymapPresets()) {
        km_opts.push_back(SettingEnumOption{
            .value = preset.id,
            .label = preset.display_name,
            .description = preset.description,
        });
      }
      s.Register(SettingDescriptor{
          .id = "keymap.preset",
          .category = "Keymap",
          .subcategory = "General",
          .title = "Keymap Preset",
          .description = "Select the active keyboard shortcut scheme for workbench commands and editor line operations.",
          .keywords = {"keymap", "shortcut", "hotkey", "jetbrains", "vscode", "xcode", "sublime", "快捷键"},
          .kind = SettingKind::Enum,
          .default_value = std::string("jetbrains"),
          .enum_options = std::move(km_opts),
          .order = 1,
      });
    }
    s.Register(SettingDescriptor{
        .id = "editor.syntaxTheme",
        .category = "Editor",
        .subcategory = "Appearance",
        .title = "Syntax Theme",
        .description = "Select the syntax highlighting palette used in the code editor and diff viewer.",
        .keywords = {"syntax", "highlight", "auto", "geist", "github", "everforest", "color"},
        .kind = SettingKind::Enum,
        .default_value = std::string("auto"),
        .enum_options = {
            {.value = "auto", .label = "Auto (Match Theme)"},
            {.value = "geist", .label = "Geist Studio"},
            {.value = "github", .label = "GitHub Modern"},
            {.value = "everforest", .label = "Everforest"},
        },
        .order = 5,
    });
    s.Register(SettingDescriptor{
        .id = "editor.fontSize",
        .category = "Editor",
        .subcategory = "Typography",
        .title = "Font Size",
        .description = "Base monospace font size used in the code editor and diff viewer.",
        .keywords = {"zoom", "text", "size"},
        .kind = SettingKind::Float,
        .default_value = 13.5,
        .min_value = 9.0,
        .max_value = 28.0,
        .step = 0.5,
        .unit = "px",
        .order = 10,
    });
    s.Register(SettingDescriptor{
        .id = "editor.lineHeight",
        .category = "Editor",
        .subcategory = "Typography",
        .title = "Line Height",
        .description = "Vertical line spacing multiplier applied to editor lines.",
        .keywords = {"spacing", "leading"},
        .kind = SettingKind::Float,
        .default_value = 1.48,
        .min_value = 1.12,
        .max_value = 1.90,
        .step = 0.04,
        .unit = "x",
        .order = 20,
    });
    s.Register(SettingDescriptor{
        .id = "editor.tabSize",
        .category = "Editor",
        .subcategory = "Indentation",
        .title = "Tab Size",
        .description = "Number of visual columns represented by one indentation level.",
        .keywords = {"spaces", "indent", "tab"},
        .kind = SettingKind::Int,
        .default_value = std::int64_t{2},
        .min_value = 1.0,
        .max_value = 8.0,
        .step = 1.0,
        .unit = "cols",
        .order = 10,
    });
    s.Register(SettingDescriptor{
        .id = "editor.insertSpaces",
        .category = "Editor",
        .subcategory = "Indentation",
        .title = "Insert Spaces",
        .description = "Insert space characters instead of literal tab characters when pressing Tab.",
        .keywords = {"soft", "tabs", "indent"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 20,
    });
    s.Register(SettingDescriptor{
        .id = "editor.wordWrap",
        .category = "Editor",
        .subcategory = "Display",
        .title = "Word Wrap",
        .description = "Wrap long lines visually at word boundaries inside the editor viewport.",
        .keywords = {"wrap", "softwrap"},
        .kind = SettingKind::Bool,
        .default_value = false,
        .order = 10,
    });
    s.Register(SettingDescriptor{
        .id = "editor.lineNumbers",
        .category = "Editor",
        .subcategory = "Display",
        .title = "Show Line Numbers",
        .description = "Display line numbers and fold markers in the editor gutter.",
        .keywords = {"gutter", "numbers"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 20,
    });
    s.Register(SettingDescriptor{
        .id = "editor.renderWhitespace",
        .category = "Editor",
        .subcategory = "Display",
        .title = "Render Whitespace",
        .description = "Draw subtle visual markers for spaces and tab characters.",
        .keywords = {"spaces", "tabs", "invisible"},
        .kind = SettingKind::Bool,
        .default_value = false,
        .order = 30,
    });
    s.Register(SettingDescriptor{
        .id = "editor.stickyGutter",
        .category = "Editor",
        .subcategory = "Display",
        .title = "Sticky Gutter",
        .description = "Keep line numbers pinned at the leading edge while scrolling horizontally.",
        .keywords = {"gutter", "scroll"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 40,
    });
    s.Register(SettingDescriptor{
        .id = "editor.rainbowBrackets",
        .category = "Editor",
        .subcategory = "Display",
        .title = "Bracket Pair Colorization",
        .description = "Colorize nested brackets by depth instead of using a calm monochrome punctuation tone.",
        .keywords = {"rainbow", "brackets", "pairs", "delimiters"},
        .kind = SettingKind::Bool,
        .default_value = false,
        .order = 50,
    });
    s.Register(SettingDescriptor{
        .id = "editor.gitGutter",
        .category = "Editor",
        .subcategory = "Display",
        .title = "Git Gutter Indicators",
        .description = "Highlight added, modified, and deleted Git working-tree lines in the editor gutter.",
        .keywords = {"git", "gutter", "diff", "changes", "hunk"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 60,
    });
    s.Register(SettingDescriptor{
        .id = "diff.defaultViewMode",
        .category = "Diff Viewer",
        .subcategory = "Layout",
        .title = "Default Layout",
        .description = "Choose whether newly opened Diff tabs render Side-by-Side or Unified.",
        .keywords = {"side", "unified", "inline"},
        .kind = SettingKind::Enum,
        .default_value = std::string("side-by-side"),
        .enum_options = {
            {.value = "side-by-side", .label = "Side-by-Side"},
            {.value = "unified", .label = "Unified"},
        },
        .order = 10,
    });
    s.Register(SettingDescriptor{
        .id = "diff.alignmentMode",
        .category = "Diff Viewer",
        .subcategory = "Layout",
        .title = "Line Alignment Mode",
        .description = "Insert virtual alignment spacers so matching lines align horizontally, or use compact Bezier ribbons.",
        .keywords = {"align", "spacers", "jetbrains", "bezier"},
        .kind = SettingKind::Enum,
        .default_value = std::string("aligned"),
        .enum_options = {
            {.value = "aligned", .label = "Aligned Spacers"},
            {.value = "bezier", .label = "Compact Bezier"},
        },
        .order = 20,
    });
    s.Register(SettingDescriptor{
        .id = "diff.collapseUnchanged",
        .category = "Diff Viewer",
        .subcategory = "Layout",
        .title = "Collapse Unchanged Regions",
        .description = "Automatically fold large unchanged context regions in Diff views.",
        .keywords = {"fold", "context", "unchanged"},
        .kind = SettingKind::Bool,
        .default_value = false,
        .order = 30,
    });
    s.Register(SettingDescriptor{
        .id = "diff.whitespace",
        .category = "Diff Viewer",
        .subcategory = "Comparison",
        .title = "Whitespace Comparison",
        .description = "Control whether horizontal whitespace differences produce diff hunks.",
        .keywords = {"trim", "spaces", "ignore"},
        .kind = SettingKind::Enum,
        .default_value = std::string("exact"),
        .enum_options = {
            {.value = "exact", .label = "Exact"},
            {.value = "trim", .label = "Ignore Trim"},
            {.value = "ignore-all", .label = "Ignore All"},
        },
        .order = 10,
    });
    s.Register(SettingDescriptor{
        .id = "diff.inlineWordDiff",
        .category = "Diff Viewer",
        .subcategory = "Comparison",
        .title = "Inline Word Highlights",
        .description = "Highlight intra-line changed words within modified diff hunks.",
        .keywords = {"word", "inline", "highlight"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 20,
    });
    s.Register(SettingDescriptor{
        .id = "diff.syncScroll",
        .category = "Diff Viewer",
        .subcategory = "Comparison",
        .title = "Synchronize Scrolling",
        .description = "Keep original and modified diff panes scrolled in lockstep.",
        .keywords = {"scroll", "sync"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 30,
    });
    s.Register(SettingDescriptor{
        .id = "git.defaultTreeView",
        .category = "Source Control",
        .subcategory = "View",
        .title = "Tree View by Default",
        .description = "Group Git working-tree and staged changes into a compacted directory tree.",
        .keywords = {"tree", "list", "folder", "git"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 10,
    });
    s.Register(SettingDescriptor{
        .id = "git.autoStageOnCommit",
        .category = "Source Control",
        .subcategory = "Commit",
        .title = "Auto-Stage When Committing",
        .description = "Automatically stage all unstaged changes when committing with nothing staged.",
        .keywords = {"stage", "commit", "git"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 20,
    });
    s.Register(SettingDescriptor{
        .id = "workbench.showBreadcrumbs",
        .category = "Workbench",
        .subcategory = "Interface",
        .title = "Show Breadcrumbs",
        .description = "Display the interactive file-path breadcrumb bar above open editors.",
        .keywords = {"path", "bar", "navigation"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 10,
    });
    s.Register(SettingDescriptor{
        .id = "workbench.autoRestoreSession",
        .category = "Workbench",
        .subcategory = "Interface",
        .title = "Restore Previous Session",
        .description = "Reopen previously open tabs and panel layout when opening a workspace.",
        .keywords = {"session", "tabs", "startup"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 20,
    });
    s.Register(SettingDescriptor{
        .id = "language.semanticHighlighting.enabled",
        .category = "Language",
        .subcategory = "Editor Intelligence",
        .title = "Semantic Highlighting",
        .description = "Layer language-server semantic token styles on top of lexical syntax highlighting.",
        .keywords = {"semantic", "highlighting", "tokens", "lsp", "syntax"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 5,
    });
    s.Register(SettingDescriptor{
        .id = "language.inlayHints.enabled",
        .category = "Language",
        .subcategory = "Editor Intelligence",
        .title = "Inlay Type & Parameter Hints",
        .description = "Render inline deduced types and parameter names supplied by active language servers.",
        .keywords = {"inlay", "hints", "lsp", "types", "parameters"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 10,
    });
    s.Register(SettingDescriptor{
        .id = "debug.buildBeforeLaunch",
        .category = "Debug",
        .subcategory = "General",
        .title = "Build Before Launching Debugger",
        .description = "Automatically build the active run configuration before starting a DAP debug session.",
        .keywords = {"debug", "build", "launch", "dap"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 10,
    });
    s.Register(SettingDescriptor{
        .id = "debug.openPanelOnStart",
        .category = "Debug",
        .subcategory = "General",
        .title = "Open Debug Panel on Start",
        .description = "Automatically reveal the Debug panel when a debugging session starts.",
        .keywords = {"debug", "panel", "auto", "open"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 20,
    });
    s.Register(SettingDescriptor{
        .id = "debug.hoverEvaluate",
        .category = "Debug",
        .subcategory = "General",
        .title = "Evaluate Variables on Hover",
        .description = "Evaluate symbols under the mouse pointer via DAP while paused in a debug session.",
        .keywords = {"debug", "hover", "evaluate", "variables", "inspect"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 30,
    });
  }

  // Keep WorkbenchController and IdeThemeRegistry live-synced whenever a core setting changes.
  std::weak_ptr<Impl> weak_impl = impl_;
  std::weak_ptr<IdeRuntime> weak_runtime_for_themes = weak_from_this();

  auto sync_themes_to_settings_and_commands = [weak_impl, weak_runtime_for_themes] {
    auto impl = weak_impl.lock();
    if (!impl || !impl->themes || !impl->settings || !impl->commands) {
      return;
    }
    if (impl->syncing_theme.exchange(true)) {
      return;
    }
    struct Guard {
      std::atomic<bool>& flag;
      ~Guard() { flag.store(false); }
    } guard{impl->syncing_theme};

    const auto all = impl->themes->AllThemes();
    const std::string active_id = impl->themes->ActiveThemeId();

    std::vector<std::string> old_cmds;
    {
      std::lock_guard lock(impl->runtime_mutex);
      old_cmds.swap(impl->registered_theme_commands);
    }
    for (const auto& cmd_id : old_cmds) {
      (void)impl->commands->UnregisterCommand(cmd_id);
    }

    if (all.size() >= 2) {
      std::vector<SettingEnumOption> opts;
      opts.reserve(all.size());
      std::vector<std::string> keywords = {"theme", "color", "appearance", "light", "dark"};
      std::string default_id = all.front().id;
      for (const auto& t : all) {
        opts.push_back(SettingEnumOption{
            .value = t.id,
            .label = t.label,
            .description = t.description,
        });
        keywords.push_back(t.label);
        if (!t.family.empty()) {
          keywords.push_back(t.family);
        }
        if (!impl->options.default_theme_id.empty() && t.id == impl->options.default_theme_id) {
          default_id = t.id;
        }
      }

      impl->settings->Register(SettingDescriptor{
          .id = "appearance.theme",
          .category = "Appearance",
          .subcategory = "Theme",
          .title = "Color Theme",
          .description = "Select the design system and color theme for the workbench, editor, diff viewer, and terminal.",
          .keywords = std::move(keywords),
          .kind = SettingKind::Enum,
          .default_value = default_id,
          .enum_options = std::move(opts),
          .order = 10,
      });

      if (!active_id.empty() && impl->settings->GetString("appearance.theme") != active_id) {
        (void)impl->settings->Set("appearance.theme", active_id);
      }

      std::vector<std::string> new_cmds;
      new_cmds.reserve(all.size());
      for (const auto& t : all) {
        const std::string cmd_id = "ide.theme." + t.id;
        const std::string target_id = t.id;
        impl->commands->RegisterCommand(
            CommandDescriptor{
                .id = cmd_id,
                .title = "Color Theme: " + t.label,
                .category = "Appearance",
            },
            [weak_runtime_for_themes, target_id](std::string_view) {
              if (auto self = weak_runtime_for_themes.lock()) {
                if (self->Themes()->SetActiveTheme(target_id)) {
                  (void)self->Settings()->Set("appearance.theme", target_id);
                }
              }
            }
        );
        new_cmds.push_back(cmd_id);
      }
      {
        std::lock_guard lock(impl->runtime_mutex);
        impl->registered_theme_commands = std::move(new_cmds);
      }
    } else {
      (void)impl->settings->Unregister("appearance.theme");
    }
  };

  impl_->themes_subscription = impl_->themes->Subscribe(sync_themes_to_settings_and_commands);

  impl_->settings_subscription =
      impl_->settings->Subscribe("", [weak_impl](const std::string& id, const SettingValue& value) {
        auto impl = weak_impl.lock();
        if (!impl) return;
        if (id == "appearance.theme") {
          if (const auto* s = std::get_if<std::string>(&value)) {
            if (!impl->syncing_theme.load()) {
              (void)impl->themes->SetActiveTheme(*s);
            }
          }
        } else if (id == "language.inlayHints.enabled") {
          if (const auto* b = std::get_if<bool>(&value)) {
            impl->languages->SetInlayHintsEnabled(*b);
          }
        } else if (id == "language.semanticHighlighting.enabled") {
          if (const auto* b = std::get_if<bool>(&value)) {
            impl->languages->SetSemanticHighlightingEnabled(*b);
          }
        } else if (id == "debug.buildBeforeLaunch") {
          if (const auto* b = std::get_if<bool>(&value)) {
            impl->debug->SetBuildBeforeLaunch(*b);
          }
        } else if (id == "keymap.preset") {
          if (const auto* preset_id = std::get_if<std::string>(&value)) {
            if (!impl->syncing_keymap.load()) {
              (void)impl->commands->SetActiveKeymap(*preset_id);
            }
          }
        }
      });

  // Provide live in-memory editor text to LanguageManager when opening/restarting servers or applying edits.
  std::weak_ptr<IdeRuntime> weak_rt_for_lang = weak_from_this();
  impl_->languages->SetLiveTextReader([weak_rt_for_lang](std::string_view uri) -> std::optional<std::string> {
    if (auto rt = weak_rt_for_lang.lock()) {
      return detail::RuntimeInternal::ReadLiveEditorText(*rt, uri);
    }
    return std::nullopt;
  });

  impl_->debug->SetSourceNavigator([weak_rt_for_lang](std::string uri, TextPosition position) {
    auto rt = weak_rt_for_lang.lock();
    if (!rt) {
      return;
    }
    if (auto scope = detail::RuntimeInternal::AppTaskScope(*rt)) {
      scope->Launch([rt, uri = std::move(uri), position]() -> Task<void> {
        (void)co_await rt->OpenFileAtPositionAsync(uri, position);
      });
    }
  });
  impl_->debug->SetDiagnosticLogger([weak_impl](std::string_view source, std::string message, bool is_error) {
    if (auto impl = weak_impl.lock(); impl && impl->workbench) {
      impl->workbench->AppendOutput(std::string(source), std::move(message), is_error);
    }
  });
  if (impl_->state_store) {
    impl_->debug->AttachStateStore(impl_->state_store);
  }

  // Bind DocumentManager into WorkbenchController so split groups stay in lockstep with open documents.
  detail::WorkbenchInternal::BindDocuments(
      *impl_->workbench,
      impl_->documents,
      [weak_impl](std::size_t group_count) {
        if (auto impl = weak_impl.lock(); impl && impl->commands) {
          impl->commands->SetContext("hasMultipleEditorGroups", group_count > 1U);
        }
      }
  );
  detail::DocumentInternal::SetPinnedObserver(
      *impl_->documents,
      [weak_impl](std::string_view, bool) {
        if (auto impl = weak_impl.lock(); impl && impl->workbench) {
          detail::WorkbenchInternal::SyncTabPinnedOrder(*impl->workbench);
        }
      }
  );
  impl_->commands->SetContext("hasMultipleEditorGroups", false);

  // Automatically maintain `hasActiveDocument`, sync multi-group editor layout, clean up caches on DidClose,
  // and forward lifecycle events to LanguageManager and DebugManager.
  impl_->doc_bus_subscription = impl_->documents->EventBus().Subscribe([weak_impl](const DocumentEvent& evt) {
    auto impl = weak_impl.lock();
    if (!impl) {
      return;
    }
    if (evt.kind == DocumentEventKind::DidOpen) {
      if (impl->workbench) {
        detail::WorkbenchInternal::OnDocumentOpened(*impl->workbench, evt.uri);
      }
      impl->commands->SetContext("hasActiveDocument", !impl->documents->ActiveUri().empty());
    } else if (evt.kind == DocumentEventKind::DidActivate) {
      if (impl->workbench) {
        detail::WorkbenchInternal::OnDocumentActivated(*impl->workbench, evt.uri);
      }
      impl->commands->SetContext("hasActiveDocument", !impl->documents->ActiveUri().empty());
    } else if (evt.kind == DocumentEventKind::DidChange && evt.origin_view_id.empty() &&
               evt.changes.size() == 1 && !evt.changes[0].range.has_value()) {
#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
      // Keep cached CodeEditor documents synchronized for unmounted tabs when a file reloads from disk.
      // Mounted panes handle the reload directly in their own DocumentEventBus listener so split panes
      // maintain independent buffer handles.
      const std::string canonical = VfsRegistry::NormalizeUri(evt.uri);
      const std::string& raw = evt.changes[0].text;
      std::lock_guard lock(impl->runtime_mutex);
      if (const auto it = impl->editor_cache.find(canonical);
          it != impl->editor_cache.end() && it->second && it->second->primary_pane_id.empty()) {
        ce::Document reloaded = (!raw.empty() && !detail::IsValidUtf8(raw))
                                    ? ce::Document(detail::SanitizeUtf8Lossy(raw))
                                    : ce::Document(raw);
        it->second->document = std::move(reloaded);
        it->second->loaded_from_disk = true;
      }
#endif
    } else if (evt.kind == DocumentEventKind::DidClose) {
      const std::string canonical = VfsRegistry::NormalizeUri(evt.uri);
      if (impl->workbench) {
        detail::WorkbenchInternal::OnDocumentClosed(*impl->workbench, canonical);
      }
      {
        std::lock_guard lock(impl->runtime_mutex);
        impl->diff_sessions.erase(canonical);
        impl->pending_navigation.erase(canonical);
#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
        impl->editor_cache.erase(canonical);
#endif
        std::erase_if(impl->mounted_editor_hooks, [&](const detail::ActiveEditorHooks& h) {
          return h.uri == canonical;
        });
      }
      impl->commands->SetContext("hasActiveDocument", !impl->documents->ActiveUri().empty());
    }
    if (impl->languages) {
      impl->languages->HandleDocumentEvent(evt);
    }
    if (impl->debug) {
      impl->debug->HandleDocumentEvent(evt);
    }
  });

  // Propagate synchronized project compile/toolchain environments into LanguageManager.
  impl_->project_envs_subscription = impl_->projects->SubscribeLanguageEnvsChanged(
      [weak_impl](std::vector<sdk::LanguageWorkspaceEnv> envs) {
        if (auto impl = weak_impl.lock(); impl && impl->languages) {
          impl->languages->UpdateWorkspaceEnvs(std::move(envs));
        }
      }
  );

  // Dynamically mirror the active project's tasks into CommandRegistry and the top-level Build menu.
  std::weak_ptr<IdeRuntime> weak_rt_for_projects = weak_from_this();
  auto sync_project_tasks = [weak_impl, weak_rt_for_projects](const ProjectServiceSnapshot& snap) {
    auto impl = weak_impl.lock();
    if (!impl || !impl->commands || !impl->menus) {
      return;
    }

    const ProjectSnapshot* active_proj = nullptr;
    for (std::size_t i = 0; i < snap.projects.size() && i < snap.project_keys.size(); ++i) {
      if (snap.project_keys[i] == snap.active_project_key) {
        active_proj = &snap.projects[i];
        break;
      }
    }
    if (!active_proj && !snap.projects.empty()) {
      active_proj = &snap.projects.front();
    }

    const bool has_projects = (active_proj != nullptr);
    std::string active_build_task_id;
    std::string primary_clean_task_id;
    std::vector<sdk::ProjectTask> active_tasks;
    if (active_proj) {
      active_tasks = active_proj->tasks;
      for (const auto& rc : active_proj->run_configs) {
        if (rc.id == snap.active_run_config_id && !rc.build_task_id.empty()) {
          active_build_task_id = rc.build_task_id;
          break;
        }
      }
      for (const auto& t : active_tasks) {
        if (t.category == "clean") {
          primary_clean_task_id = t.id;
          break;
        }
      }
    }

    impl->commands->SetContext("hasProjects", has_projects);
    impl->commands->SetContext("hasProjectCleanTask", !primary_clean_task_id.empty());

    std::lock_guard sync_lock(impl->project_task_sync_mutex);
    if (impl->last_synced_project_key == snap.active_project_key &&
        impl->last_synced_build_task_id == active_build_task_id &&
        impl->last_synced_project_tasks == active_tasks) {
      return;
    }

    impl->last_synced_project_key = snap.active_project_key;
    impl->last_synced_build_task_id = active_build_task_id;
    impl->last_synced_project_tasks = active_tasks;

    for (const auto& old_cmd : impl->registered_project_task_commands) {
      (void)impl->commands->UnregisterCommand(old_cmd);
    }
    impl->registered_project_task_commands.clear();
    for (const auto& old_item : impl->registered_project_task_menu_items) {
      (void)impl->menus->UnregisterItem("build", old_item);
    }
    impl->registered_project_task_menu_items.clear();

    if (!active_proj || active_tasks.empty()) {
      return;
    }

    const std::string project_key =
        !snap.active_project_key.empty() ? snap.active_project_key
                                         : (snap.project_keys.empty() ? std::string{} : snap.project_keys.front());

    std::vector<std::string> cmd_ids;
    cmd_ids.reserve(active_tasks.size());
    std::map<std::string, std::size_t, std::less<>> seen_ids;
    for (const auto& task : active_tasks) {
      std::string base = "ide.project.task." + SanitizeTaskIdentifier(task.id);
      const std::size_t dup = seen_ids[base]++;
      const std::string cmd_id = dup == 0 ? base : (base + "_" + std::to_string(dup));
      const std::string task_id = task.id;
      const std::string task_name = task.name.empty() ? task.id : task.name;
      impl->commands->RegisterCommand(
          CommandDescriptor{
              .id = cmd_id,
              .title = task_name,
              .category = TaskCategoryCommandLabel(task.category),
              .when = "hasProjects",
          },
          [weak_rt_for_projects, project_key, task_id, task_name](std::string_view) {
            if (auto self = weak_rt_for_projects.lock(); self && self->impl_->app_task_scope) {
              if (!self->Capabilities().local_process) {
                self->Workbench()->SetStatusMessage("Local build is unavailable on this platform", true);
                return;
              }
              self->Workbench()->ShowPanel("ide.build", false);
              self->impl_->app_task_scope->Launch([self, project_key, task_id, task_name]() -> Task<void> {
                auto res = co_await self->Projects()->RunTaskAsync(project_key, task_id);
                if (!res.Succeeded()) {
                  self->Workbench()->SetStatusMessage(task_name + " failed: " + res.Error().message, true);
                } else if (res.Value() == 0) {
                  self->Workbench()->SetStatusMessage(task_name + " succeeded", false);
                } else {
                  self->Workbench()->SetStatusMessage(task_name + " failed (exit " + std::to_string(res.Value()) + ")",
                      true);
                }
              });
            }
          }
      );
      cmd_ids.push_back(cmd_id);
      impl->registered_project_task_commands.push_back(cmd_id);
    }

    if (!impl->options.builtin_features.build) {
      return;
    }

    // Collect menu candidates excluding the primary clean task (covered by "Clean Project") and
    // the active run configuration's primary build task when other tasks exist (covered by "Build Active Target").
    std::vector<std::size_t> non_build_indices;
    std::vector<std::size_t> build_indices;
    for (std::size_t i = 0; i < active_tasks.size(); ++i) {
      const auto& t = active_tasks[i];
      if (!primary_clean_task_id.empty() && t.id == primary_clean_task_id) {
        continue;
      }
      if (active_tasks.size() > 1 && !active_build_task_id.empty() && t.id == active_build_task_id) {
        continue;
      }
      if (t.category == "build") {
        build_indices.push_back(i);
      } else {
        non_build_indices.push_back(i);
      }
    }

    constexpr std::size_t kMaxDynamicMenuTasks = 12;
    const std::size_t total_candidates = non_build_indices.size() + build_indices.size();
    std::vector<std::size_t> selected_indices;
    if (total_candidates <= kMaxDynamicMenuTasks) {
      selected_indices.reserve(total_candidates);
      for (std::size_t idx : build_indices) selected_indices.push_back(idx);
      for (std::size_t idx : non_build_indices) selected_indices.push_back(idx);
    } else {
      selected_indices.reserve(kMaxDynamicMenuTasks);
      for (std::size_t idx : non_build_indices) {
        if (selected_indices.size() >= kMaxDynamicMenuTasks) break;
        selected_indices.push_back(idx);
      }
      for (std::size_t idx : build_indices) {
        if (selected_indices.size() >= kMaxDynamicMenuTasks) break;
        selected_indices.push_back(idx);
      }
    }

    for (std::size_t idx : selected_indices) {
      const auto& t = active_tasks[idx];
      const std::string item_id = "ide.menu.build.task." + std::to_string(idx);
      impl->menus->RegisterItem(
          "build",
          MenuItemContribution{
              .id = item_id,
              .label = t.name.empty() ? t.id : t.name,
              .command_id = cmd_ids[idx],
              .group = TaskMenuGroupForCategory(t.category),
              .order = static_cast<std::int32_t>(10 + idx * 10),
              .when = "hasProjects",
          }
      );
      impl->registered_project_task_menu_items.push_back(item_id);
    }

    if (total_candidates > selected_indices.size()) {
      const std::string more_id = "ide.menu.build.task.more";
      impl->menus->RegisterItem(
          "build",
          MenuItemContribution{
              .id = more_id,
              .label = "More Project Tasks...",
              .command_id = "ide.commandPalette",
              .group = "7_more",
              .order = 10,
              .when = "hasProjects",
          }
      );
      impl->registered_project_task_menu_items.push_back(more_id);
    }
  };
  impl_->project_snapshot_subscription = impl_->projects->SubscribeSnapshotChanged(sync_project_tasks);

  // Watch workspace files so external edits flag projects as needing Sync and auto-reload clean open editors.
  impl_->project_watch_subscription = impl_->workspace->SubscribeFileChanges(
      [weak_impl](const std::vector<WorkspaceFileChange>& changes) {
        auto impl = weak_impl.lock();
        if (!impl) {
          return;
        }
        std::vector<std::string> reload_uris;
        std::vector<std::string> dirty_names;
        auto consider_open_doc = [&](const std::shared_ptr<DocumentModel>& doc) {
          if (!doc || !doc->file || doc->is_synthetic || doc->is_untitled || doc->is_large_file) {
            return;
          }
          if (doc->IsDirty()) {
            if (std::find(dirty_names.begin(), dirty_names.end(), doc->display_name) == dirty_names.end()) {
              dirty_names.push_back(doc->display_name);
            }
            return;
          }
          if (std::find(reload_uris.begin(), reload_uris.end(), doc->uri) == reload_uris.end()) {
            reload_uris.push_back(doc->uri);
          }
        };

        for (const auto& ch : changes) {
          if (impl->projects) {
            impl->projects->HandleWorkspaceFileChange(ch.uri);
          }
          if (!impl->documents) {
            continue;
          }
          if (ch.kind == "rescan") {
            for (const auto& doc : impl->documents->OpenDocuments()) {
              consider_open_doc(doc);
            }
          } else if (ch.kind == "modified" || ch.kind == "created" || ch.kind == "renamed") {
            consider_open_doc(impl->documents->Find(ch.uri));
          }
        }

        if (!reload_uris.empty() && impl->app_task_scope && impl->documents) {
          auto docs = impl->documents;
          impl->app_task_scope->Launch([docs, uris = std::move(reload_uris)]() -> Task<void> {
            for (const auto& uri : uris) {
              (void)co_await docs->ReloadFromDiskAsync(uri, false);
            }
          });
        }
        if (!dirty_names.empty() && impl->workbench) {
          impl->workbench->SetStatusMessage(dirty_names.front() + " changed on disk (unsaved edits preserved)", false);
        }
      }
  );

  RegisterCoreCommands();
  ui::RegisterBuiltinM1Modules(*this, impl_->options.builtin_features);

  // Execute consumer-supplied module registration callbacks.
  for (const auto& module_cb : impl_->options.modules) {
    if (module_cb) {
      module_cb(*this);
    }
  }
}

void IdeRuntime::BindApplicationTaskScope(TaskScope scope) {
  impl_->app_task_scope = scope;
  impl_->workspace->BindTaskScope(scope);
  impl_->projects->BindTaskScope(scope);
  impl_->languages->BindTaskScope(scope);
  impl_->debug->BindTaskScope(scope);
  impl_->plugins->BindTaskScope(scope);
  if (impl_->state_store) {
    impl_->settings->AttachStore(impl_->state_store, scope);
    impl_->debug->AttachStateStore(impl_->state_store);
    auto settings = impl_->settings;
    auto debug = impl_->debug;
    auto workspace = impl_->workspace;
    auto plugins = impl_->plugins;
    auto workbench = impl_->workbench;
    auto languages = impl_->languages;
    auto state_store = impl_->state_store;
    std::weak_ptr<Impl> weak_impl = impl_;

    impl_->language_override_subscription = languages->SubscribePrimaryOverrideChanged(
        [weak_impl, state_store, scope](std::string_view lang_id, std::string_view override_val) {
          auto self = weak_impl.lock();
          if (!self || self->restoring_language_overrides.load() || lang_id.empty()) {
            return;
          }
          nlohmann::json obj = nlohmann::json::object();
          {
            std::lock_guard lock(self->language_overrides_mutex);
            if (override_val.empty() || override_val == "auto") {
              self->persisted_language_overrides.erase(std::string(lang_id));
            } else {
              self->persisted_language_overrides[std::string(lang_id)] = std::string(override_val);
            }
            for (const auto& [k, v] : self->persisted_language_overrides) {
              obj[k] = v;
            }
          }
          try {
            scope.Launch([state_store, payload = obj.dump()]() -> Task<void> {
              (void)co_await state_store->SetPreferenceAsync("language.primaryOverrides", payload);
            });
          } catch (const std::logic_error&) {
          }
        }
    );

    auto commands = impl_->commands;
    detail::CommandInternal::SetKeymapChangeCallback(
        *commands,
        [weak_impl, commands, settings, state_store, scope]() {
          auto self = weak_impl.lock();
          if (!self || self->restoring_keymap_overrides.load()) {
            return;
          }
          const std::string active_km = commands->ActiveKeymapId();
          if (!active_km.empty() && settings->GetString("keymap.preset") != active_km) {
            self->syncing_keymap.store(true);
            (void)settings->Set("keymap.preset", active_km);
            self->syncing_keymap.store(false);
          }
          nlohmann::json obj = nlohmann::json::object();
          for (const auto& [cmd_id, list] : commands->UserBindings()) {
            nlohmann::json arr = nlohmann::json::array();
            for (const auto& binding : list) {
              const std::string serialized = CommandRegistry::SerializeBinding(binding);
              if (!serialized.empty()) {
                arr.push_back(serialized);
              }
            }
            obj[cmd_id] = std::move(arr);
          }
          try {
            scope.Launch([state_store, payload = obj.dump()]() -> Task<void> {
              (void)co_await state_store->SetPreferenceAsync("keymap.user_overrides", payload);
            });
          } catch (const std::logic_error&) {
          }
        }
    );

    scope.Launch([weak_impl, settings, commands, debug, workspace, plugins, workbench, languages, state_store]() -> Task<void> {
      co_await settings->LoadFromStoreAsync();
      if (const std::string saved_km = settings->GetString("keymap.preset", "jetbrains"); !saved_km.empty()) {
        (void)commands->SetActiveKeymap(saved_km);
      }
      if (auto km_pref = co_await state_store->GetPreferenceAsync("keymap.user_overrides");
          km_pref.Succeeded() && km_pref.Value().has_value() && !km_pref.Value()->empty()) {
        const auto parsed = nlohmann::json::parse(*km_pref.Value(), nullptr, false);
        if (parsed.is_object()) {
          if (auto self = weak_impl.lock()) {
            self->restoring_keymap_overrides.store(true);
            struct Guard {
              std::atomic<bool>& flag;
              ~Guard() { flag.store(false); }
            } guard{self->restoring_keymap_overrides};
            std::map<std::string, std::vector<KeyBinding>, std::less<>> restored;
            for (const auto& [cmd_id, val] : parsed.items()) {
              if (!val.is_array()) {
                continue;
              }
              std::vector<KeyBinding> list;
              for (const auto& elem : val) {
                if (elem.is_string()) {
                  if (auto b = CommandRegistry::ParseBinding(elem.get_ref<const std::string&>())) {
                    list.push_back(*b);
                  }
                }
              }
              restored[cmd_id] = std::move(list);
            }
            detail::CommandInternal::LoadUserBindings(*commands, std::move(restored));
          }
        }
      }
      if (auto pref = co_await state_store->GetPreferenceAsync("language.primaryOverrides");
          pref.Succeeded() && pref.Value().has_value() && !pref.Value()->empty()) {
        const auto parsed = nlohmann::json::parse(*pref.Value(), nullptr, false);
        if (parsed.is_object()) {
          if (auto self = weak_impl.lock()) {
            self->restoring_language_overrides.store(true);
            struct Guard {
              std::atomic<bool>& flag;
              ~Guard() { flag.store(false); }
            } guard{self->restoring_language_overrides};
            for (const auto& [lang, val] : parsed.items()) {
              if (val.is_string() && !val.get_ref<const std::string&>().empty()) {
                const std::string ov = val.get<std::string>();
                {
                  std::lock_guard lock(self->language_overrides_mutex);
                  self->persisted_language_overrides[lang] = ov;
                }
                languages->SetPrimaryOverride(lang, ov);
              }
            }
          }
        }
      }
      if (plugins && IdePluginManager::IsSupported() && !plugins->ProfileDirectory().empty()) {
        auto started = co_await plugins->StartAsync();
        if (!started.Succeeded() && workbench) {
          workbench->AppendOutput("Plugins", "Plugin host startup warning: " + started.Error().message, true);
        }
      }
      if (workspace->Snapshot().active_folder_uri.empty() &&
          debug->Snapshot().status == DebugSessionStatus::Idle &&
          debug->AllBreakpoints().empty()) {
        co_await debug->ResetAndRestoreForWorkspaceAsync();
      }
    });
  } else if (impl_->plugins && IdePluginManager::IsSupported() && !impl_->plugins->ProfileDirectory().empty()) {
    auto plugins = impl_->plugins;
    auto workbench = impl_->workbench;
    scope.Launch([plugins, workbench]() -> Task<void> {
      auto started = co_await plugins->StartAsync();
      if (!started.Succeeded() && workbench) {
        workbench->AppendOutput("Plugins", "Plugin host startup warning: " + started.Error().message, true);
      }
    });
  }
}

Task<void> IdeRuntime::ShutdownAsync() {
  if (impl_ && impl_->plugins) {
    co_await impl_->plugins->ShutdownAsync();
  }
}

void IdeRuntime::RegisterCoreCommands() {
  std::weak_ptr<IdeRuntime> weak_self = weak_from_this();

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.file.newDraft",
          .title = "New Untitled File",
          .category = "File",
          .default_shortcut = KeyChord{Key::N, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          (void)self->Documents()->CreateDraft();
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.file.save",
          .title = "Save",
          .category = "File",
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::S, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          const std::string uri = self->Documents()->ActiveUri();
          if (uri.empty() || !self->impl_->app_task_scope) {
            return;
          }
          self->impl_->app_task_scope->Launch([self, uri]() -> Task<void> {
            auto live_text = detail::RuntimeInternal::ReadLiveEditorText(*self, uri);
            auto res = co_await self->Documents()->SaveAsync(uri, std::move(live_text));
            if (res.Succeeded()) {
              self->Workbench()->SetStatusMessage(
                  ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_saved, "Saved"), false);
              if (IdeGitService::IsSupported()) {
                (void)co_await self->Git()->RefreshStatusAsync();
              }
            } else {
              self->Workbench()->SetStatusMessage(
                  ui::GetIdeFormat(self.get(),
                      StringVariant::Format(::huxerui_ide::strings::msg_save_failed_fmt, res.Error().message),
                      "Save failed: " + res.Error().message),
                  true);
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.file.close",
          .title = "Close Active Tab",
          .category = "File",
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::W, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          const std::string active_tab = self->Workbench()->ActiveEditorTabId();
          if (!active_tab.empty()) {
            (void)self->Workbench()->CloseEditorTab(active_tab);
          } else if (const std::string uri = self->Documents()->ActiveUri(); !uri.empty()) {
            (void)self->Documents()->Close(uri);
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.quickOpen",
          .title = "Quick Open File...",
          .category = "Navigation",
          .default_shortcut = KeyChord{Key::P, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          self->Workbench()->SetQuickOpenVisible(!self->Workbench()->IsQuickOpenVisible());
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.commandPalette",
          .title = "Show Command Palette",
          .category = "View",
          .default_shortcut = KeyChord{Key::P, CommandRegistry::PrimaryModifier(true)},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          self->Workbench()->SetCommandPaletteVisible(!self->Workbench()->IsCommandPaletteVisible());
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.view.toggleLeftZone",
          .title = "Toggle Left Sidebar",
          .category = "View",
          .default_shortcut = KeyChord{Key::B, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          self->Workbench()->ToggleZone(PanelZone::Left);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.view.toggleRightZone",
          .title = "Toggle Right Sidebar",
          .category = "View",
          .default_shortcut = KeyChord{Key::B, CommandRegistry::PrimaryModifier(false, true)},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          self->Workbench()->ToggleZone(PanelZone::Right);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.view.toggleBottomZone",
          .title = "Toggle Bottom Panel",
          .category = "View",
          .default_shortcut = KeyChord{Key::J, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          self->Workbench()->ToggleZone(PanelZone::Bottom);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.view.toggleTheme",
          .title = "Toggle Light / Dark Theme",
          .category = "View",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (self->Themes()->ToggleBrightness()) {
            const std::string active = self->Themes()->ActiveThemeId();
            if (!active.empty()) {
              (void)self->Settings()->Set("appearance.theme", active);
            }
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.view.toggleWordWrap",
          .title = "Toggle Word Wrap",
          .category = "View",
          .default_shortcut = KeyChord{Key::Z, KeyModifiers{.alt = true}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          const bool next = !self->Settings()->GetBool("editor.wordWrap", false);
          (void)self->Settings()->Set("editor.wordWrap", next);
          self->Workbench()->SetStatusMessage(
              next ? ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_word_wrap_on, "Word Wrap: On")
                   : ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_word_wrap_off, "Word Wrap: Off"),
              false);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.edit.find",
          .title = "Find in File",
          .category = "Edit",
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::F, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          self->Workbench()->SetFindBarVisible(true, false);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.edit.replace",
          .title = "Find and Replace in File",
          .category = "Edit",
          .when = "hasActiveDocument",
#if defined(__APPLE__)
          .default_shortcut = KeyChord{Key::F, CommandRegistry::PrimaryModifier(false, true)},
#else
          .default_shortcut = KeyChord{Key::H, CommandRegistry::PrimaryModifier()},
#endif
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          self->Workbench()->SetFindBarVisible(true, true);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.edit.gotoLine",
          .title = "Go to Line...",
          .category = "Navigation",
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::G, KeyModifiers{.control = true}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          self->Workbench()->SetGotoLineVisible(!self->Workbench()->IsGotoLineVisible());
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.nav.back",
          .title = "Navigate Back",
          .category = "Navigation",
#if defined(__APPLE__)
          .default_shortcut = KeyChord{Key::Minus, KeyModifiers{.control = true}},
#else
          .default_shortcut = KeyChord{Key::ArrowLeft, KeyModifiers{.alt = true}},
#endif
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (auto scope = detail::RuntimeInternal::AppTaskScope(*self)) {
            scope->Launch([self]() -> Task<void> { (void)co_await self->NavigateBackAsync(); });
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.nav.forward",
          .title = "Navigate Forward",
          .category = "Navigation",
#if defined(__APPLE__)
          .default_shortcut = KeyChord{Key::Minus, KeyModifiers{.shift = true, .control = true}},
#else
          .default_shortcut = KeyChord{Key::ArrowRight, KeyModifiers{.alt = true}},
#endif
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (auto scope = detail::RuntimeInternal::AppTaskScope(*self)) {
            scope->Launch([self]() -> Task<void> { (void)co_await self->NavigateForwardAsync(); });
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.nav.gotoSymbol",
          .title = "Go to Symbol in Editor...",
          .category = "Navigation",
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::O, CommandRegistry::PrimaryModifier(true)},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          const auto cur = self->Workbench()->GetSymbolPickerMode();
          self->Workbench()->SetSymbolPickerMode(
              cur == SymbolPickerMode::Document ? SymbolPickerMode::Hidden : SymbolPickerMode::Document);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.nav.workspaceSymbols",
          .title = "Go to Symbol in Workspace...",
          .category = "Navigation",
          .default_shortcut = KeyChord{Key::T, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          const auto cur = self->Workbench()->GetSymbolPickerMode();
          self->Workbench()->SetSymbolPickerMode(
              cur == SymbolPickerMode::Workspace ? SymbolPickerMode::Hidden : SymbolPickerMode::Workspace);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.file.openRecent",
          .title = "Open Recent...",
          .category = "File",
#if defined(__APPLE__)
          .default_shortcut = KeyChord{Key::R, KeyModifiers{.control = true}},
#else
          .default_shortcut = KeyChord{Key::R, KeyModifiers{.control = true, .alt = true}},
#endif
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          self->Workbench()->SetRecentPickerVisible(!self->Workbench()->IsRecentPickerVisible());
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.git.nextChange",
          .title = "Go to Next Git Change",
          .category = "Git",
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::F5, KeyModifiers{.alt = true}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*self);
              hooks && hooks->next_git_hunk && hooks->next_git_hunk()) {
            return;
          }
          self->Workbench()->SetStatusMessage(
              ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_git_no_changes,
                  "No Git changes in active file"),
              false);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.git.prevChange",
          .title = "Go to Previous Git Change",
          .category = "Git",
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::F5, KeyModifiers{.shift = true, .alt = true}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*self);
              hooks && hooks->prev_git_hunk && hooks->prev_git_hunk()) {
            return;
          }
          self->Workbench()->SetStatusMessage(
              ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_git_no_changes,
                  "No Git changes in active file"),
              false);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.git.revertHunk",
          .title = "Revert Git Change at Cursor",
          .category = "Git",
          .when = "hasActiveDocument",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*self);
              hooks && hooks->revert_git_hunk && hooks->revert_git_hunk()) {
            self->Workbench()->SetStatusMessage(
                ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_git_hunk_reverted,
                    "Reverted Git change"),
                false);
            return;
          }
          self->Workbench()->SetStatusMessage(
              ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_git_no_hunk_at_cursor,
                  "No Git change at cursor"),
              false);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.git.toggleInlineDiff",
          .title = "Toggle Inline Git Diff",
          .category = "Git",
          .when = "hasActiveDocument",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*self);
              hooks && hooks->toggle_inline_git_diff && hooks->toggle_inline_git_diff()) {
            return;
          }
          self->Workbench()->SetStatusMessage(
              ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_git_inline_unavailable,
                  "Inline Git diff unavailable for this file"),
              false);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.file.saveAll",
          .title = "Save All Modified Files",
          .category = "File",
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::S, CommandRegistry::PrimaryModifier(false, true)},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (!self->impl_->app_task_scope) {
            return;
          }
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            std::size_t saved_count = 0;
            for (const auto& doc : self->Documents()->OpenDocuments()) {
              if (!doc->IsDirty() || doc->is_read_only) {
                continue;
              }
              auto live = detail::RuntimeInternal::ReadLiveEditorText(*self, doc->uri);
              auto res = co_await self->Documents()->SaveAsync(doc->uri, std::move(live));
              if (res.Succeeded()) {
                ++saved_count;
              }
            }
            if (saved_count > 0) {
              self->Workbench()->SetStatusMessage("Saved " + std::to_string(saved_count) + " file(s)", false);
              if (IdeGitService::IsSupported()) {
                (void)co_await self->Git()->RefreshStatusAsync();
              }
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.file.closeOthers",
          .title = "Close Other Tabs",
          .category = "File",
          .when = "hasActiveDocument",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          const std::string active_tab = self->Workbench()->ActiveEditorTabId();
          if (!active_tab.empty()) {
            (void)detail::WorkbenchInternal::CloseOtherTabsInGroup(*self->Workbench(), active_tab);
          } else if (const std::string active = self->Documents()->ActiveUri(); !active.empty()) {
            (void)self->Documents()->CloseOthers(active);
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.file.closeSaved",
          .title = "Close Saved Tabs",
          .category = "File",
          .when = "hasActiveDocument",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (const auto idx = self->Workbench()->ActiveEditorGroupIndex()) {
            (void)detail::WorkbenchInternal::CloseSavedTabsInGroup(*self->Workbench(), *idx);
          } else {
            (void)self->Documents()->CloseSaved();
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.file.closeAll",
          .title = "Close All Tabs",
          .category = "File",
          .when = "hasActiveDocument",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          (void)self->Documents()->CloseAll(true);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.editor.splitRight",
          .title = "Split Editor Right",
          .category = "View",
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::Backslash, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          (void)self->Workbench()->SplitEditor(EditorSplitDirection::Right);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.editor.splitDown",
          .title = "Split Editor Down",
          .category = "View",
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::Backslash, CommandRegistry::PrimaryModifier(false, true)},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          (void)self->Workbench()->SplitEditor(EditorSplitDirection::Down);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.editor.focusGroup1",
          .title = "Focus First Editor Group",
          .category = "Navigation",
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::Digit1, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          (void)self->Workbench()->FocusEditorGroup(0);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.editor.focusGroup2",
          .title = "Focus Second Editor Group",
          .category = "Navigation",
          .when = "hasMultipleEditorGroups",
          .default_shortcut = KeyChord{Key::Digit2, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          (void)self->Workbench()->FocusEditorGroup(1);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.editor.focusGroup3",
          .title = "Focus Third Editor Group",
          .category = "Navigation",
          .when = "hasMultipleEditorGroups",
          .default_shortcut = KeyChord{Key::Digit3, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          (void)self->Workbench()->FocusEditorGroup(2);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.editor.focusNextGroup",
          .title = "Focus Next Editor Group",
          .category = "Navigation",
          .when = "hasMultipleEditorGroups",
          .default_shortcut = KeyChord{Key::ArrowRight, CommandRegistry::PrimaryModifier(false, true)},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          (void)detail::WorkbenchInternal::FocusAdjacentEditorGroup(
              *self->Workbench(), detail::EditorCycleDirection::Next);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.editor.focusPreviousGroup",
          .title = "Focus Previous Editor Group",
          .category = "Navigation",
          .when = "hasMultipleEditorGroups",
          .default_shortcut = KeyChord{Key::ArrowLeft, CommandRegistry::PrimaryModifier(false, true)},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          (void)detail::WorkbenchInternal::FocusAdjacentEditorGroup(
              *self->Workbench(), detail::EditorCycleDirection::Previous);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.editor.nextTab",
          .title = "Switch to Next Tab",
          .category = "Navigation",
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::PageDown, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          (void)detail::WorkbenchInternal::ActivateAdjacentEditorTab(
              *self->Workbench(), detail::EditorCycleDirection::Next);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.editor.previousTab",
          .title = "Switch to Previous Tab",
          .category = "Navigation",
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::PageUp, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          (void)detail::WorkbenchInternal::ActivateAdjacentEditorTab(
              *self->Workbench(), detail::EditorCycleDirection::Previous);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.editor.moveTabNextGroup",
          .title = "Move Editor to Next Group",
          .category = "View",
          .when = "hasMultipleEditorGroups",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          (void)detail::WorkbenchInternal::MoveEditorTabToAdjacentGroup(
              *self->Workbench(), {}, detail::EditorCycleDirection::Next);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.editor.closeGroup",
          .title = "Close Editor Group",
          .category = "View",
          .when = "hasMultipleEditorGroups",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (const auto idx = self->Workbench()->ActiveEditorGroupIndex()) {
            (void)self->Workbench()->CloseEditorGroup(*idx);
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.editor.joinAllGroups",
          .title = "Join All Editor Groups",
          .category = "View",
          .when = "hasMultipleEditorGroups",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          (void)self->Workbench()->JoinAllEditorGroups();
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.file.reopenClosed",
          .title = "Reopen Closed Tab",
          .category = "File",
          .default_shortcut = KeyChord{Key::T, CommandRegistry::PrimaryModifier(true)},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (!self->impl_->app_task_scope) {
            return;
          }
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            auto res = co_await self->Documents()->ReopenLastClosedAsync();
            if (!res.Succeeded()) {
              self->Workbench()->SetStatusMessage(
                  ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_no_closed_tab,
                      "No recently closed tab to reopen"),
                  false);
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.view.settings",
          .title = "Open Settings",
          .category = "View",
          .default_shortcut = KeyChord{Key::Comma, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          self->OpenSettingsTab();
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.view.keymaps",
          .title = "Keyboard Shortcuts",
          .category = "View",
          .default_shortcut = KeyChord{Key::Comma, CommandRegistry::PrimaryModifier(false, true)},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          self->OpenSettingsTab("Keymap");
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.view.zoomIn",
          .title = "Zoom In Editor Font",
          .category = "View",
          .default_shortcut = KeyChord{Key::Equal, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          const double cur = self->Settings()->GetFloat("editor.fontSize", 13.5);
          const double next = std::clamp(cur + 1.0, 9.0, 28.0);
          (void)self->Settings()->Set("editor.fontSize", next);
          self->Workbench()->SetStatusMessage(
              ui::GetIdeFormat(self.get(),
                  StringVariant::Format(::huxerui_ide::strings::msg_font_size_fmt, static_cast<int>(next)),
                  "Font Size: " + std::to_string(static_cast<int>(next)) + " px"),
              false);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.view.zoomOut",
          .title = "Zoom Out Editor Font",
          .category = "View",
          .default_shortcut = KeyChord{Key::Minus, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          const double cur = self->Settings()->GetFloat("editor.fontSize", 13.5);
          const double next = std::clamp(cur - 1.0, 9.0, 28.0);
          (void)self->Settings()->Set("editor.fontSize", next);
          self->Workbench()->SetStatusMessage(
              ui::GetIdeFormat(self.get(),
                  StringVariant::Format(::huxerui_ide::strings::msg_font_size_fmt, static_cast<int>(next)),
                  "Font Size: " + std::to_string(static_cast<int>(next)) + " px"),
              false);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.view.zoomReset",
          .title = "Reset Editor Font Size",
          .category = "View",
          .default_shortcut = KeyChord{Key::Digit0, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          (void)self->Settings()->Reset("editor.fontSize");
          self->Workbench()->SetStatusMessage(
              ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_font_size_reset, "Font Size: Reset"), false);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.view.toggleWhitespace",
          .title = "Toggle Render Whitespace",
          .category = "View",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          const bool next = !self->Settings()->GetBool("editor.renderWhitespace", false);
          (void)self->Settings()->Set("editor.renderWhitespace", next);
          self->Workbench()->SetStatusMessage(
              next ? ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_whitespace_on, "Render Whitespace: On")
                   : ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_whitespace_off, "Render Whitespace: Off"),
              false);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.view.toggleLineNumbers",
          .title = "Toggle Line Numbers",
          .category = "View",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          const bool next = !self->Settings()->GetBool("editor.lineNumbers", true);
          (void)self->Settings()->Set("editor.lineNumbers", next);
          self->Workbench()->SetStatusMessage(
              next ? ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_line_numbers_on, "Line Numbers: On")
                   : ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_line_numbers_off, "Line Numbers: Off"),
              false);
        }
      }
  );

  // Project System Commands (Sync / Build / Run / Stop / Devices)
  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.project.sync",
          .title = "Sync Projects",
          .category = "Build",
          .when = "hasWorkspace",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          self->Workbench()->ShowPanel("ide.build", false);
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            co_await self->Projects()->SyncAllAsync();
            const auto snap = self->Projects()->Snapshot();
            self->Commands()->SetContext("hasProjects", !snap.projects.empty());
            if (snap.execution.status == ProjectExecutionStatus::Failed) {
              self->Workbench()->SetStatusMessage(
                  ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_sync_failed, "Project sync failed"), true);
            } else if (!snap.projects.empty()) {
              self->Workbench()->SetStatusMessage(
                  ui::GetIdeFormat(self.get(),
                      StringVariant::Format(::huxerui_ide::strings::msg_synced_projects_fmt, snap.projects.size()),
                      "Synced " + std::to_string(snap.projects.size()) + " project(s)"),
                  false);
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.project.build",
          .title = "Build Active Target",
          .category = "Build",
          .when = "hasProjects",
          .default_shortcut = KeyChord{Key::B, CommandRegistry::PrimaryModifier(true)},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          if (!self->Capabilities().local_process) {
            self->Workbench()->SetStatusMessage("Local build is unavailable on this platform", true);
            return;
          }
          self->Workbench()->ShowPanel("ide.build", false);
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            auto res = co_await self->Projects()->BuildActiveAsync();
            if (!res.Succeeded()) {
              self->Workbench()->SetStatusMessage(
                  ui::GetIdeFormat(self.get(),
                      StringVariant::Format(::huxerui_ide::strings::msg_build_failed_fmt, res.Error().message),
                      "Build failed: " + res.Error().message),
                  true);
            } else if (res.Value() == 0) {
              self->Workbench()->SetStatusMessage(
                  ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_build_succeeded, "Build succeeded"), false);
            } else {
              self->Workbench()->SetStatusMessage(
                  ui::GetIdeFormat(self.get(),
                      StringVariant::Format(::huxerui_ide::strings::msg_build_exit_fmt, res.Value()),
                      "Build failed (exit " + std::to_string(res.Value()) + ")"),
                  true);
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.project.clean",
          .title = "Clean Project",
          .category = "Build",
          .when = "hasProjectCleanTask",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          if (!self->Capabilities().local_process) {
            self->Workbench()->SetStatusMessage("Local build is unavailable on this platform", true);
            return;
          }
          self->Workbench()->ShowPanel("ide.build", false);
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            auto res = co_await self->Projects()->CleanActiveAsync();
            if (!res.Succeeded()) {
              self->Workbench()->SetStatusMessage(
                  ui::GetIdeFormat(self.get(),
                      StringVariant::Format(::huxerui_ide::strings::msg_clean_failed_fmt, res.Error().message),
                      "Clean failed: " + res.Error().message),
                  true);
            } else if (res.Value() == 0) {
              self->Workbench()->SetStatusMessage(
                  ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_clean_succeeded, "Clean succeeded"), false);
            } else {
              self->Workbench()->SetStatusMessage(
                  ui::GetIdeFormat(self.get(),
                      StringVariant::Format(::huxerui_ide::strings::msg_clean_exit_fmt, res.Value()),
                      "Clean failed (exit " + std::to_string(res.Value()) + ")"),
                  true);
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.project.run",
          .title = "Run Active Configuration",
          .category = "Run",
          .when = "hasProjects",
          .default_shortcut = KeyChord{Key::R, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          if (!self->Capabilities().local_process) {
            self->Workbench()->SetStatusMessage("Local run is unavailable on this platform", true);
            return;
          }
          self->Workbench()->ShowPanel("ide.build", false);
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            auto res = co_await self->Projects()->RunActiveAsync();
            if (!res.Succeeded()) {
              self->Workbench()->SetStatusMessage(
                  ui::GetIdeFormat(self.get(),
                      StringVariant::Format(::huxerui_ide::strings::msg_run_failed_fmt, res.Error().message),
                      "Run failed: " + res.Error().message),
                  true);
            } else if (res.Value() == 0) {
              self->Workbench()->SetStatusMessage(
                  ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_run_finished, "Run finished (exit 0)"),
                  false);
            } else {
              self->Workbench()->SetStatusMessage(
                  ui::GetIdeFormat(self.get(),
                      StringVariant::Format(::huxerui_ide::strings::msg_run_exit_fmt, res.Value()),
                      "Run exited with code " + std::to_string(res.Value())),
                  true);
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.project.stop",
          .title = "Stop Running Task",
          .category = "Run",
          .when = "hasProjects",
          .default_shortcut = KeyChord{Key::Period, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          self->Projects()->StopActive();
          self->Workbench()->SetStatusMessage(
              ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_stopping_task, "Stopping active process..."),
              false);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.project.refreshDevices",
          .title = "Refresh Target Devices",
          .category = "Run",
          .when = "hasProjects",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            auto devs = co_await self->Projects()->RefreshDevicesAsync();
            self->Workbench()->SetStatusMessage(
                ui::GetIdeFormat(self.get(),
                    StringVariant::Format(::huxerui_ide::strings::msg_devices_detected_fmt, devs.size()),
                    "Detected " + std::to_string(devs.size()) + " target device(s)"),
                false);
          });
        }
      }
  );

  // Language Intelligence Commands (Problems / Outline / Navigation / Refactor)
  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.panel.problems",
          .title = "Toggle Problems Panel",
          .category = "View",
          .default_shortcut = KeyChord{Key::M, CommandRegistry::PrimaryModifier(true)},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          self->Workbench()->ShowPanel("ide.problems", true);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.panel.outline",
          .title = "Toggle Outline Panel",
          .category = "View",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          self->Workbench()->ShowPanel("ide.outline", true);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.language.complete",
          .title = "Trigger Suggest",
          .category = "Language",
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::Space, KeyModifiers{.control = true}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*self); hooks && hooks->trigger_completion) {
            hooks->trigger_completion();
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.language.hover",
          .title = "Show Hover Documentation",
          .category = "Language",
          .when = "hasActiveDocument",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*self); hooks && hooks->show_hover) {
            hooks->show_hover();
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.language.gotoDefinition",
          .title = "Go to Definition",
          .category = "Language",
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::F12, KeyModifiers{}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*self); hooks && hooks->goto_definition) {
            hooks->goto_definition();
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.language.findReferences",
          .title = "Find All References",
          .category = "Language",
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::F12, KeyModifiers{.shift = true}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*self); hooks && hooks->find_references) {
            hooks->find_references();
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.language.rename",
          .title = "Rename Symbol",
          .category = "Language",
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::F2, KeyModifiers{}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*self); hooks && hooks->rename_symbol) {
            hooks->rename_symbol();
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.language.codeActions",
          .title = "Quick Fix / Code Actions",
          .category = "Language",
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::Enter, KeyModifiers{.alt = true}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*self); hooks && hooks->quick_fix) {
            hooks->quick_fix();
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.language.signatureHelp",
          .title = "Trigger Parameter Hints",
          .category = "Language",
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::Space, CommandRegistry::PrimaryModifier(true)},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*self);
              hooks && hooks->show_signature_help) {
            hooks->show_signature_help();
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.language.formatDocument",
          .title = "Format Document",
          .category = "Language",
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::F, KeyModifiers{.shift = true, .alt = true}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*self); hooks && hooks->format_document) {
            hooks->format_document();
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.language.restart",
          .title = "Restart Language Server",
          .category = "Language",
          .when = "hasActiveDocument",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          const auto doc = self->Documents()->Find(self->Documents()->ActiveUri());
          if (!doc || doc->language_id.empty()) {
            return;
          }
          const std::string lang = doc->language_id;
          self->Workbench()->SetStatusMessage(
              ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_lsp_restarting, "Restarting language server..."),
              false);
          self->impl_->app_task_scope->Launch([self, lang]() -> Task<void> {
            co_await self->Languages()->RestartLanguageAsync(lang);
            self->Workbench()->SetStatusMessage(
                ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_lsp_restarted, "Language server restarted"),
                false);
          });
        }
      }
  );

  // Debug Commands (DAP Session, Stepping & Breakpoints)
  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.debug.start",
          .title = "Start Debugging / Continue",
          .category = "Debug",
          .default_shortcut = KeyChord{Key::F5, KeyModifiers{}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          const auto snap = self->Debug()->Snapshot();
          if (snap.status == DebugSessionStatus::Paused) {
            self->impl_->app_task_scope->Launch([self]() -> Task<void> {
              auto res = co_await self->Debug()->ContinueAsync();
              if (!res.Succeeded()) {
                self->Workbench()->SetStatusMessage("Continue failed: " + res.Error().message, true);
              }
            });
            return;
          }
          if (snap.status != DebugSessionStatus::Idle) {
            self->Workbench()->ShowPanel("ide.debug", false);
            return;
          }
          if (self->Settings()->GetBool("debug.openPanelOnStart", true)) {
            self->Workbench()->ShowPanel("ide.debug", false);
          }
          self->Workbench()->SetStatusMessage(
              ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_debug_starting, "Starting debug session..."),
              false);
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            auto res = co_await self->Debug()->StartActiveProjectAsync();
            if (!res.Succeeded()) {
              self->Workbench()->SetStatusMessage(
                  ui::GetIdeFormat(self.get(),
                      StringVariant::Format(::huxerui_ide::strings::msg_debug_failed_fmt, res.Error().message),
                      "Debug failed: " + res.Error().message),
                  true);
            } else {
              self->Workbench()->SetStatusMessage(
                  ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_debug_active, "Debugging active"), false);
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.debug.stop",
          .title = "Stop Debugging",
          .category = "Debug",
          .default_shortcut = KeyChord{Key::F5, KeyModifiers{.shift = true}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          if (self->Debug()->Snapshot().status == DebugSessionStatus::Idle) {
            return;
          }
          self->Workbench()->SetStatusMessage(
              ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_debug_stopping, "Stopping debug session..."),
              false);
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            co_await self->Debug()->StopAsync();
            self->Workbench()->SetStatusMessage(
                ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_debug_stopped, "Debug session stopped"),
                false);
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.debug.restart",
          .title = "Restart Debugging",
          .category = "Debug",
          .default_shortcut = KeyChord{Key::F5, CommandRegistry::PrimaryModifier(true)},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            auto res = co_await self->Debug()->RestartAsync();
            if (!res.Succeeded()) {
              self->Workbench()->SetStatusMessage("Restart debug failed: " + res.Error().message, true);
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.debug.pause",
          .title = "Pause Debugging",
          .category = "Debug",
          .default_shortcut = KeyChord{Key::F6, KeyModifiers{}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          if (self->Debug()->Snapshot().status != DebugSessionStatus::Running) {
            return;
          }
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            auto res = co_await self->Debug()->PauseAsync();
            if (!res.Succeeded()) {
              self->Workbench()->SetStatusMessage("Pause failed: " + res.Error().message, true);
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.debug.stepOver",
          .title = "Step Over",
          .category = "Debug",
          .default_shortcut = KeyChord{Key::F10, KeyModifiers{}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          if (self->Debug()->Snapshot().status != DebugSessionStatus::Paused) {
            return;
          }
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            auto res = co_await self->Debug()->StepOverAsync();
            if (!res.Succeeded()) {
              self->Workbench()->SetStatusMessage("Step over failed: " + res.Error().message, true);
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.debug.stepInto",
          .title = "Step Into",
          .category = "Debug",
          .default_shortcut = KeyChord{Key::F11, KeyModifiers{}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          if (self->Debug()->Snapshot().status != DebugSessionStatus::Paused) {
            return;
          }
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            auto res = co_await self->Debug()->StepIntoAsync();
            if (!res.Succeeded()) {
              self->Workbench()->SetStatusMessage("Step into failed: " + res.Error().message, true);
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.debug.stepOut",
          .title = "Step Out",
          .category = "Debug",
          .default_shortcut = KeyChord{Key::F11, KeyModifiers{.shift = true}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          if (self->Debug()->Snapshot().status != DebugSessionStatus::Paused) {
            return;
          }
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            auto res = co_await self->Debug()->StepOutAsync();
            if (!res.Succeeded()) {
              self->Workbench()->SetStatusMessage("Step out failed: " + res.Error().message, true);
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.debug.toggleBreakpoint",
          .title = "Toggle Breakpoint",
          .category = "Debug",
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::F9, KeyModifiers{}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*self);
              hooks && hooks->toggle_breakpoint) {
            hooks->toggle_breakpoint();
            return;
          }
          const std::string uri = self->Documents()->ActiveUri();
          if (auto doc = self->Documents()->Find(uri); doc && !doc->is_synthetic) {
            (void)self->Debug()->ToggleBreakpoint(uri, doc->cursor.line);
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.debug.clearBreakpoints",
          .title = "Remove All Breakpoints",
          .category = "Debug",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          self->Debug()->ClearAllBreakpoints();
          self->Workbench()->SetStatusMessage(
              ui::GetIdeString(self.get(), ::huxerui_ide::strings::msg_debug_breakpoints_cleared,
                  "All breakpoints removed"),
              false);
        }
      }
  );

  // Register standard desktop top-level menus and core command menu entries.
  // Empty menus (such as "build" when no project is detected, or "run" when both build and debug
  // features are disabled) are hidden automatically by DesktopMenuBar.
  impl_->menus->RegisterMenu(MenuDescriptor{.id = "file", .title = "File", .order = 10});
  impl_->menus->RegisterMenu(MenuDescriptor{.id = "edit", .title = "Edit", .order = 20});
  impl_->menus->RegisterMenu(MenuDescriptor{.id = "view", .title = "View", .order = 30});
  impl_->menus->RegisterMenu(MenuDescriptor{.id = "build", .title = "Build", .order = 35});
  impl_->menus->RegisterMenu(MenuDescriptor{.id = "run", .title = "Run", .order = 40});

  impl_->menus->RegisterItem("file", {.label = "New Untitled File", .command_id = "ide.file.newDraft", .group = "1_file", .order = 10});
  impl_->menus->RegisterItem("file", {.label = "Save", .command_id = "ide.file.save", .group = "1_file", .order = 20});
  impl_->menus->RegisterItem("file", {.label = "Save All", .command_id = "ide.file.saveAll", .group = "1_file", .order = 30});
  impl_->menus->RegisterItem("file", {.label = "Close Tab", .command_id = "ide.file.close", .group = "2_tabs", .order = 10});
  impl_->menus->RegisterItem("file", {.label = "Reopen Closed Tab", .command_id = "ide.file.reopenClosed", .group = "2_tabs", .order = 20});
  impl_->menus->RegisterItem("file", {.label = "Close Other Tabs", .command_id = "ide.file.closeOthers", .group = "2_tabs", .order = 30});
  impl_->menus->RegisterItem("file", {.label = "Close Saved Tabs", .command_id = "ide.file.closeSaved", .group = "2_tabs", .order = 40});
  impl_->menus->RegisterItem("file", {.label = "Close All Tabs", .command_id = "ide.file.closeAll", .group = "2_tabs", .order = 50});
  impl_->menus->RegisterItem("file", {.label = "Quick Open...", .command_id = "ide.quickOpen", .group = "3_prefs", .order = 10});
  impl_->menus->RegisterItem("file", {.label = "Open Recent...", .command_id = "ide.file.openRecent", .group = "3_prefs", .order = 15});
  impl_->menus->RegisterItem("file", {.label = "Settings...", .command_id = "ide.view.settings", .group = "3_prefs", .order = 20});
  impl_->menus->RegisterItem("file", {.label = "Keyboard Shortcuts...", .command_id = "ide.view.keymaps", .group = "3_prefs", .order = 25});

  impl_->menus->RegisterItem("edit", {.id = "ide.edit.undo", .label = "Undo", .action = [weak_self] {
                                        if (auto self = weak_self.lock()) (void)self->UndoActiveEditor();
                                      }, .group = "1_history", .order = 10});
  impl_->menus->RegisterItem("edit", {.id = "ide.edit.redo", .label = "Redo", .action = [weak_self] {
                                        if (auto self = weak_self.lock()) (void)self->RedoActiveEditor();
                                      }, .group = "1_history", .order = 20});
  impl_->menus->RegisterItem("edit", {.label = "Find in File...", .command_id = "ide.edit.find", .group = "2_find", .order = 10});
  impl_->menus->RegisterItem("edit", {.label = "Find and Replace...", .command_id = "ide.edit.replace", .group = "2_find", .order = 20});
  impl_->menus->RegisterItem("edit", {.label = "Navigate Back", .command_id = "ide.nav.back", .group = "3_nav", .order = 5});
  impl_->menus->RegisterItem("edit", {.label = "Navigate Forward", .command_id = "ide.nav.forward", .group = "3_nav", .order = 7});
  impl_->menus->RegisterItem("edit", {.label = "Go to Line...", .command_id = "ide.edit.gotoLine", .group = "3_nav", .order = 10});
  impl_->menus->RegisterItem("edit", {.label = "Go to Symbol in Editor...", .command_id = "ide.nav.gotoSymbol", .group = "3_nav", .order = 20});
  impl_->menus->RegisterItem("edit", {.label = "Go to Symbol in Workspace...", .command_id = "ide.nav.workspaceSymbols", .group = "3_nav", .order = 30});
  impl_->menus->RegisterItem("edit", {.label = "Toggle Inline Git Diff", .command_id = "ide.git.toggleInlineDiff", .group = "4_git", .order = 10, .when = "hasActiveDocument"});

  impl_->menus->RegisterItem("view", {.label = "Command Palette...", .command_id = "ide.commandPalette", .group = "1_palette", .order = 10});
  impl_->menus->RegisterItem("view", {.label = "Zoom In", .command_id = "ide.view.zoomIn", .group = "3_zoom", .order = 10});
  impl_->menus->RegisterItem("view", {.label = "Zoom Out", .command_id = "ide.view.zoomOut", .group = "3_zoom", .order = 20});
  impl_->menus->RegisterItem("view", {.label = "Reset Font Size", .command_id = "ide.view.zoomReset", .group = "3_zoom", .order = 30});
  impl_->menus->RegisterItem("view", {.label = "Toggle Word Wrap", .command_id = "ide.view.toggleWordWrap", .group = "4_editor", .order = 10});
  impl_->menus->RegisterItem("view", {.label = "Toggle Whitespace", .command_id = "ide.view.toggleWhitespace", .group = "4_editor", .order = 20});
  impl_->menus->RegisterItem("view", {.label = "Toggle Line Numbers", .command_id = "ide.view.toggleLineNumbers", .group = "4_editor", .order = 30});
  impl_->menus->RegisterItem("view", {.label = "Split Editor Right", .command_id = "ide.editor.splitRight", .group = "4b_split", .order = 10, .when = "hasActiveDocument"});
  impl_->menus->RegisterItem("view", {.label = "Split Editor Down", .command_id = "ide.editor.splitDown", .group = "4b_split", .order = 20, .when = "hasActiveDocument"});
  impl_->menus->RegisterItem("view", {.label = "Join All Editor Groups", .command_id = "ide.editor.joinAllGroups", .group = "4b_split", .order = 30, .when = "hasMultipleEditorGroups"});
  impl_->menus->RegisterItem("view", {.label = "Toggle Left Sidebar", .command_id = "ide.view.toggleLeftZone", .group = "5_layout", .order = 10});
  impl_->menus->RegisterItem("view", {.label = "Toggle Right Sidebar", .command_id = "ide.view.toggleRightZone", .group = "5_layout", .order = 20});
  impl_->menus->RegisterItem("view", {.label = "Toggle Bottom Panel", .command_id = "ide.view.toggleBottomZone", .group = "5_layout", .order = 30});
  impl_->menus->RegisterItem("view", {.label = "Toggle Light / Dark Theme", .command_id = "ide.view.toggleTheme", .group = "6_theme", .order = 10});
}

Task<IoResult<WorkspaceSnapshot>> IdeRuntime::OpenWorkspaceFolderAsync(std::shared_ptr<VirtualFile> folder,
    std::optional<std::string> remember_key) {
  auto opened = co_await impl_->workspace->OpenFolderAsync(folder, remember_key);
  if (!opened.Succeeded()) {
    co_return opened;
  }

  impl_->commands->SetContext("hasWorkspace", true);
  // Reveal the docked Explorer automatically on desktop/web when a folder or project opens,
  // while leaving single-file L0 sessions and mobile narrow viewports unobstructed.
  if (!impl_->capabilities.is_mobile) {
    impl_->workbench->ShowPanel("ide.explorer", false);
  }
  impl_->projects->ResetForWorkspaceChange();
  impl_->languages->ResetForWorkspaceChange();
  impl_->workbench->ClearNavigationHistory();
  co_await impl_->debug->ResetAndRestoreForWorkspaceAsync();
  impl_->commands->SetContext("hasProjects", false);

  // Start Git discovery and status scan immediately before persistence or full directory indexing
  // so Source Control and the Status Bar enter their indeterminate busy state with zero gap and
  // never flash "Not a Git Repository" while a newly opened folder is still being indexed.
  if (IdeGitService::IsSupported()) {
    (void)co_await impl_->git->AttachWorkspaceAsync(folder);
  }
  auto detected_projects = co_await impl_->projects->ProbeAndSyncWorkspaceAsync();
  impl_->commands->SetContext("hasProjects", !detected_projects.empty());
  if (impl_->state_store) {
    (void)co_await impl_->state_store->RecordRecentAsync(RecentEntry{
        .uri = opened->active_folder_uri,
        .display_name = std::string(folder->Name()),
        .is_directory = true,
        .remember_key = std::move(remember_key),
        .last_opened_epoch_ms = NowEpochMs(),
    });
  }
  (void)co_await impl_->paths->IndexDirectoryAsync(folder, impl_->workspace->IgnoredDirectories());
  co_return IoResult<WorkspaceSnapshot>::Success(impl_->workspace->Snapshot());
}

Task<IoResult<WorkspaceSnapshot>> IdeRuntime::OpenLocalDirectoryAsync(std::string directory_path) {
  auto folder = impl_->vfs->FromLocalFile(File(directory_path), VirtualFileKind::Directory);
  co_return co_await OpenWorkspaceFolderAsync(std::move(folder));
}

Task<bool> IdeRuntime::OpenFileAtPositionAsync(std::string uri, TextPosition position) {
  const std::string canonical = VfsRegistry::NormalizeUri(uri);
  if (const std::string prev_uri = impl_->documents->ActiveUri(); !prev_uri.empty()) {
    impl_->workbench->RecordNavigationLocation(
        NavigationLocation{.uri = prev_uri, .position = impl_->workbench->ActiveCursor()}, true);
  }
  auto opened = co_await impl_->documents->OpenUriAsync(canonical);
  if (!opened.Succeeded()) {
    co_return false;
  }
  impl_->documents->UpdateCursor(canonical, position);
  impl_->workbench->SetActiveCursor(position);
  impl_->workbench->RecordNavigationLocation(NavigationLocation{.uri = canonical, .position = position}, true);

  std::function<bool(TextPosition)> goto_fn;
  if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*this); hooks && hooks->uri == canonical) {
    goto_fn = hooks->goto_position;
  } else {
    std::lock_guard lock(impl_->runtime_mutex);
    impl_->pending_navigation[canonical] = position;
  }
  if (goto_fn) {
    (void)goto_fn(position);
  }
  co_return true;
}

Task<bool> IdeRuntime::NavigateBackAsync() {
  std::optional<NavigationLocation> current;
  if (const std::string active = impl_->documents->ActiveUri(); !active.empty()) {
    current = NavigationLocation{.uri = active, .position = impl_->workbench->ActiveCursor()};
  }
  auto target = detail::WorkbenchInternal::StepNavigateBack(*impl_->workbench, std::move(current));
  if (!target) {
    co_return false;
  }
  struct NavGuard {
    std::shared_ptr<WorkbenchController> wb;
    ~NavGuard() { detail::WorkbenchInternal::SetNavigationSuppress(*wb, false); }
  };
  detail::WorkbenchInternal::SetNavigationSuppress(*impl_->workbench, true);
  NavGuard guard{impl_->workbench};
  co_return co_await OpenFileAtPositionAsync(target->uri, target->position);
}

Task<bool> IdeRuntime::NavigateForwardAsync() {
  std::optional<NavigationLocation> current;
  if (const std::string active = impl_->documents->ActiveUri(); !active.empty()) {
    current = NavigationLocation{.uri = active, .position = impl_->workbench->ActiveCursor()};
  }
  auto target = detail::WorkbenchInternal::StepNavigateForward(*impl_->workbench, std::move(current));
  if (!target) {
    co_return false;
  }
  struct NavGuard {
    std::shared_ptr<WorkbenchController> wb;
    ~NavGuard() { detail::WorkbenchInternal::SetNavigationSuppress(*wb, false); }
  };
  detail::WorkbenchInternal::SetNavigationSuppress(*impl_->workbench, true);
  NavGuard guard{impl_->workbench};
  co_return co_await OpenFileAtPositionAsync(target->uri, target->position);
}

std::string IdeRuntime::OpenDiffView(DiffSessionRequest request) {
  if (request.uri.empty()) {
    request.uri = "diff://session/" + std::to_string(impl_->next_diff_id.fetch_add(1, std::memory_order_relaxed));
  }
  const std::string canonical = VfsRegistry::NormalizeUri(request.uri);
  request.uri = canonical;
  const std::string title = request.title.empty() ? std::string("Diff") : request.title;
  const std::string lang = request.language_id;
  {
    std::lock_guard lock(impl_->runtime_mutex);
    impl_->diff_sessions[canonical] = std::move(request);
  }
  (void)impl_->documents->OpenSyntheticDocument(canonical, title, lang, true);
  return canonical;
}

void IdeRuntime::OpenSettingsTab(std::string_view initial_category) {
  constexpr std::string_view kSettingsUri = "settings://preferences";
  const bool already_open = impl_->documents->Find(kSettingsUri) != nullptr;
  if (!initial_category.empty()) {
    const auto cur = impl_->settings_category_request.Get();
    impl_->settings_category_request.Set(detail::SettingsCategoryRequest{
        .seq = cur.seq + 1,
        .category = std::string(initial_category),
    });
  } else if (!already_open) {
    const auto cur = impl_->settings_category_request.Get();
    impl_->settings_category_request.Set(detail::SettingsCategoryRequest{
        .seq = cur.seq + 1,
        .category = {},
    });
  }
  if (already_open) {
    (void)impl_->documents->SetActive(kSettingsUri);
    return;
  }
  (void)impl_->documents->OpenSyntheticDocument(std::string(kSettingsUri), "Settings", "plaintext", true);
}

void IdeRuntime::OpenExtensionTab(std::string_view plugin_id) {
  if (plugin_id.empty()) {
    return;
  }
  const std::string uri = "extension://" + std::string(plugin_id);
  if (impl_->documents->Find(uri)) {
    (void)impl_->documents->SetActive(uri);
    return;
  }
  std::string title(plugin_id);
  if (impl_->plugins) {
    const auto snap = impl_->plugins->Snapshot();
    for (const auto& rec : snap.plugins) {
      if (rec.id == plugin_id && !rec.display_name.empty()) {
        title = rec.display_name;
        break;
      }
    }
  }
  (void)impl_->documents->OpenSyntheticDocument(uri, std::move(title), "plaintext", true);
}

bool IdeRuntime::InsertTextIntoActiveEditor(std::string_view text) {
  auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*this);
  return (hooks && hooks->insert_text) ? hooks->insert_text(text) : false;
}

bool IdeRuntime::UndoActiveEditor() {
  auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*this);
  return (hooks && hooks->undo) ? hooks->undo() : false;
}

bool IdeRuntime::RedoActiveEditor() {
  auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*this);
  return (hooks && hooks->redo) ? hooks->redo() : false;
}

Task<void> IdeRuntime::HandleActivationAsync(const ApplicationActivation& activation) {
  if (const auto* url_act = std::get_if<UrlActivation>(&activation)) {
    (void)co_await HandleDeepLinkAsync(url_act->url);
    co_return;
  }
  if (const auto* file_act = std::get_if<FileActivation>(&activation)) {
    co_await OpenFileReferencesAsync(file_act->files);
    co_return;
  }
  co_return;
}

Task<bool> IdeRuntime::HandleDeepLinkAsync(const Uri& uri) {
  if (!impl_->options.url_scheme.empty() && uri.Scheme() != impl_->options.url_scheme) {
    co_return false;
  }
  const auto query_opt = uri.Query();
  if (!query_opt) {
    co_return false;
  }
  const auto params = ParseQuery(*query_opt);
  const auto folder_it = params.find("folder");
  if (folder_it != params.end() && !folder_it->second.empty()) {
    (void)co_await OpenLocalDirectoryAsync(folder_it->second);
  }
  const auto file_it = params.find("file");
  if (file_it != params.end() && !file_it->second.empty()) {
    std::uint32_t line = 0;
    std::uint32_t col = 0;
    if (const auto line_it = params.find("line"); line_it != params.end()) {
      const long parsed = std::strtol(line_it->second.c_str(), nullptr, 10);
      if (parsed > 0) {
        line = static_cast<std::uint32_t>(parsed - 1);
      }
    }
    if (const auto col_it = params.find("col"); col_it != params.end()) {
      const long parsed = std::strtol(col_it->second.c_str(), nullptr, 10);
      if (parsed > 0) {
        col = static_cast<std::uint32_t>(parsed - 1);
      }
    }
    co_return co_await OpenFileAtPositionAsync(VfsRegistry::LocalPathToUri(file_it->second), TextPosition{line, col});
  }
  co_return folder_it != params.end();
}

Task<void> IdeRuntime::OpenFileReferencesAsync(std::vector<FileReference> references) {
  for (FileReference& ref : references) {
    auto vf = impl_->vfs->FromFileReference(ref);
    if (ref.Type() == FileType::Directory) {
      (void)co_await OpenWorkspaceFolderAsync(std::move(vf));
    } else {
      auto opened = co_await impl_->documents->OpenFileAsync(std::move(vf));
      if (opened.Succeeded() && impl_->state_store) {
        (void)co_await impl_->state_store->RecordRecentAsync(RecentEntry{
            .uri = opened.Value()->uri,
            .display_name = opened.Value()->display_name,
            .is_directory = false,
            .last_opened_epoch_ms = NowEpochMs(),
        });
      }
    }
  }
}

Task<void> IdeRuntime::SaveSessionAsync() {
  if (!impl_->state_store) {
    co_return;
  }
  WorkspaceSessionRecord session;
  session.workspace_uri = impl_->workspace->Snapshot().active_folder_uri;
  session.active_tab_uri = impl_->documents->ActiveUri();
  for (const auto& doc : impl_->documents->OpenDocuments()) {
    const std::string scheme = VfsRegistry::ExtractScheme(doc->uri);
    if (doc->is_untitled || doc->is_synthetic || scheme == "memory") {
      continue;
    }
    session.open_tabs.push_back(TabSessionEntry{
        .uri = doc->uri,
        .cursor_line = doc->cursor.line,
        .cursor_column = doc->cursor.column,
        .scroll_y = doc->scroll_y,
        .pinned = doc->is_pinned,
    });
  }
  session.layout.left_visible = impl_->workbench->IsZoneVisible(PanelZone::Left);
  session.layout.right_visible = impl_->workbench->IsZoneVisible(PanelZone::Right);
  session.layout.bottom_visible = impl_->workbench->IsZoneVisible(PanelZone::Bottom);
  session.layout.active_left_panel = impl_->workbench->ActivePanelInZone(PanelZone::Left);
  session.layout.active_right_panel = impl_->workbench->ActivePanelInZone(PanelZone::Right);
  session.layout.active_bottom_panel = impl_->workbench->ActivePanelInZone(PanelZone::Bottom);
  session.layout.left_width_dp = impl_->workbench->ZoneExtentDp(PanelZone::Left);
  session.layout.right_width_dp = impl_->workbench->ZoneExtentDp(PanelZone::Right);
  session.layout.bottom_height_dp = impl_->workbench->ZoneExtentDp(PanelZone::Bottom);
  session.editor_layout =
      detail::WorkbenchInternal::ExportEditorLayoutSession(*impl_->workbench, *impl_->documents);

  (void)co_await impl_->state_store->SaveSessionAsync(std::move(session));
}

Task<void> IdeRuntime::RestoreSessionAsync() {
  if (!impl_->state_store) {
    co_return;
  }
  const std::string ws_uri = impl_->workspace->Snapshot().active_folder_uri;
  auto loaded = co_await impl_->state_store->LoadSessionAsync(ws_uri);
  if (!loaded.Succeeded() || !loaded->has_value()) {
    co_return;
  }
  const WorkspaceSessionRecord& session = *loaded.Value();
  for (const auto& tab : session.open_tabs) {
    auto opened = co_await impl_->documents->OpenUriAsync(tab.uri);
    if (opened.Succeeded()) {
      impl_->documents->UpdateCursor(opened.Value()->uri, TextPosition{tab.cursor_line, tab.cursor_column},
          tab.scroll_y);
      if (tab.pinned) {
        (void)impl_->documents->SetPinned(opened.Value()->uri, true);
      }
    }
  }
  if (session.editor_layout) {
    detail::WorkbenchInternal::RestoreEditorLayoutSession(*impl_->workbench, *impl_->documents,
        *session.editor_layout);
  } else if (!session.active_tab_uri.empty()) {
    (void)impl_->documents->SetActive(session.active_tab_uri);
  }
  if (session.layout.left_visible && !session.layout.active_left_panel.empty()) {
    impl_->workbench->ShowPanel(session.layout.active_left_panel, false);
  } else if (!session.layout.left_visible) {
    impl_->workbench->HideZone(PanelZone::Left);
  }
  if (session.layout.right_visible && !session.layout.active_right_panel.empty()) {
    impl_->workbench->ShowPanel(session.layout.active_right_panel, false);
  } else if (!session.layout.right_visible) {
    impl_->workbench->HideZone(PanelZone::Right);
  }
  if (session.layout.bottom_visible && !session.layout.active_bottom_panel.empty()) {
    impl_->workbench->ShowPanel(session.layout.active_bottom_panel, false);
  } else if (!session.layout.bottom_visible) {
    impl_->workbench->HideZone(PanelZone::Bottom);
  }
}

ApplicationHook Install(IdeOptions options) {
  return [opts = std::move(options)](ApplicationContext& context) {
    auto runtime = std::make_shared<IdeRuntime>(opts);
    const auto app = UseApplication();
    std::optional<File> data_dir;
    try {
      data_dir = app.Directories().data_directory;
    } catch (...) {
      // Windowless test runtimes may not expose platform storage directories.
    }
    runtime->Initialize(data_dir);

    auto app_scope = UseApplicationTaskScope();
    runtime->BindApplicationTaskScope(app_scope);
    context.Provide(runtime);

    // Handle cold-start activation if present.
    if (const auto startup = app.StartupActivation()) {
      app_scope.Launch([runtime, act = *startup]() -> Task<void> { co_await runtime->HandleActivationAsync(act); });
    }

    // Handle subsequent activations (single-instance secondary launch / deep links / file open).
    context.OnActivation([runtime, app_scope](ApplicationActivation activation) {
      app_scope.Launch(
          [runtime, act = std::move(activation)]() -> Task<void> { co_await runtime->HandleActivationAsync(act); }
      );
    });
  };
}

WindowHook InstallWindow() {
  // Workbench keyboard shortcuts are dispatched dynamically inside IdeWorkbench() via
  // root ViewEvents::KeyIntercept and native DesktopMenuBar shortcuts; keep this hook
  // as a forward-compatible window attachment point.
  return [](WindowContext&) {};
}

} // namespace huxerui::ide
