#include <huxerui/ide/app.h>

#include "core/runtime_internal.h"
#include "ui/internal_ui.h"

#if defined(HUXERUI_IDE_HAS_CODEEDITOR) && defined(HUXERUI_IDE_HAS_SWEETLINE)
#include "core/sweetline_highlighter.h"
#endif

#include <atomic>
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

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
namespace ce = huxerui::codeeditor;

ce::Document CreateEditorDocumentSync(const std::shared_ptr<DocumentModel>& doc) {
  if (!doc) {
    return ce::Document{};
  }
  if (!doc->text.empty() && !detail::IsValidUtf8(doc->text)) {
    return ce::Document(detail::SanitizeUtf8Lossy(doc->text));
  }
  if (doc->file) {
    if (const auto local = doc->file->TryLocalFile()) {
      try {
        return ce::Document::FromFile(*local);
      } catch (...) {
        // Fall back to in-memory UTF-8 buffer when direct file mapping fails.
      }
    } else if (const auto ref = doc->file->TryFileReference()) {
      auto mapped = ce::Document::FromFileReference(*ref);
      if (mapped.Succeeded()) {
        return std::move(mapped).Value();
      }
    }
  }
  return ce::Document(doc->text);
}

std::shared_ptr<ce::DecorationProvider> CreateSyntaxProvider(
    const IdeRuntime& runtime,
    const std::string& language_id,
    bool is_large_file
) {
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
  std::shared_ptr<WorkbenchController> workbench;
  std::shared_ptr<PathIndex> paths;
  std::shared_ptr<TextSearchService> search;
  std::shared_ptr<SyntaxRegistry> syntaxes;
  std::shared_ptr<IdeGitService> git;
  std::shared_ptr<SettingsRegistry> settings;
  std::shared_ptr<IdeThemeRegistry> themes;
  std::shared_ptr<ProjectManager> projects;
  std::shared_ptr<LanguageManager> languages;
  std::shared_ptr<DebugManager> debug;
  std::shared_ptr<IdeStateStore> state_store;
  std::optional<TaskScope> app_task_scope;
  DocumentEventBus::Subscription doc_bus_subscription;
  WorkspaceService::WatchSubscription project_watch_subscription;
  std::function<void()> project_envs_unsubscribe;
  SettingsRegistry::Subscription settings_subscription;
  std::function<void()> themes_unsubscribe;
  std::vector<std::string> registered_theme_commands;
  std::atomic<bool> syncing_theme{false};

  mutable std::mutex runtime_mutex;
  std::map<std::string, DiffSessionRequest, std::less<>> diff_sessions;
  std::map<std::string, TextPosition, std::less<>> pending_navigation;
  std::optional<detail::ActiveEditorHooks> active_editor_hooks;
#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
  std::map<std::string, std::shared_ptr<detail::CachedEditorDocument>, std::less<>> editor_cache;
#endif
  std::atomic<std::uint64_t> next_diff_id{1};
  bool initialized = false;
};

// ---------------------------------------------------------------------------
// Internal UI Bridge (detail::RuntimeInternal)
// ---------------------------------------------------------------------------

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

void RuntimeInternal::SetActiveEditorHooks(IdeRuntime& runtime, ActiveEditorHooks hooks) {
  hooks.uri = VfsRegistry::NormalizeUri(hooks.uri);
  std::lock_guard lock(runtime.impl_->runtime_mutex);
  runtime.impl_->active_editor_hooks = std::move(hooks);
}

void RuntimeInternal::ClearActiveEditorHooks(IdeRuntime& runtime, std::string_view uri) {
  const std::string canonical = VfsRegistry::NormalizeUri(uri);
  std::lock_guard lock(runtime.impl_->runtime_mutex);
  if (runtime.impl_->active_editor_hooks && runtime.impl_->active_editor_hooks->uri == canonical) {
    runtime.impl_->active_editor_hooks.reset();
  }
}

std::optional<ActiveEditorHooks> RuntimeInternal::GetActiveEditorHooks(const IdeRuntime& runtime) {
  std::lock_guard lock(runtime.impl_->runtime_mutex);
  return runtime.impl_->active_editor_hooks;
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
    if (runtime.impl_->active_editor_hooks && runtime.impl_->active_editor_hooks->uri == canonical) {
      fallback_reader = runtime.impl_->active_editor_hooks->read_text;
    }
  }
  return fallback_reader ? fallback_reader() : std::nullopt;
}

std::optional<TaskScope> RuntimeInternal::AppTaskScope(const IdeRuntime& runtime) {
  return runtime.impl_->app_task_scope;
}

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
std::shared_ptr<CachedEditorDocument> RuntimeInternal::GetOrCreateEditorEntry(
    IdeRuntime& runtime,
    const std::shared_ptr<DocumentModel>& doc
) {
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

void RuntimeInternal::FinishLargeFileLoad(
    IdeRuntime& runtime,
    std::string_view uri,
    huxerui::codeeditor::Document loaded_doc
) {
  const std::string canonical = VfsRegistry::NormalizeUri(uri);
  std::lock_guard lock(runtime.impl_->runtime_mutex);
  if (const auto it = runtime.impl_->editor_cache.find(canonical); it != runtime.impl_->editor_cache.end()) {
    it->second->document = std::move(loaded_doc);
    it->second->loaded_from_disk = true;
  }
}

std::shared_ptr<const huxerui::codeeditor::EditorKeyMap> RuntimeInternal::SharedKeyMap() {
  static const auto kVsCodeKeyMap = std::make_shared<const ce::EditorKeyMap>(ce::EditorKeyMap::VSCode());
  return kVsCodeKeyMap;
}
#endif

} // namespace detail

// ---------------------------------------------------------------------------
// IdeRuntime
// ---------------------------------------------------------------------------

IdeRuntime::IdeRuntime(IdeOptions options) : impl_(std::make_shared<Impl>()) {
  impl_->options = std::move(options);
  impl_->capabilities = DetectHostCapabilities();
  impl_->vfs = std::make_shared<VfsRegistry>();
  impl_->workspace = std::make_shared<WorkspaceService>(impl_->vfs);
  impl_->documents = std::make_shared<DocumentManager>(impl_->vfs, impl_->options.large_file_policy);
  impl_->commands = std::make_shared<CommandRegistry>();
  impl_->panels = std::make_shared<PanelRegistry>();
  impl_->document_views = std::make_shared<DocumentViewRegistry>();
  impl_->workbench = std::make_shared<WorkbenchController>(impl_->panels);
  impl_->paths = std::make_shared<PathIndex>();
  impl_->search = std::make_shared<TextSearchService>(impl_->vfs);
  impl_->syntaxes = std::make_shared<SyntaxRegistry>();
  impl_->git = std::make_shared<IdeGitService>(impl_->vfs);
  impl_->settings = std::make_shared<SettingsRegistry>();
  impl_->themes = std::make_shared<IdeThemeRegistry>();
  impl_->projects = std::make_shared<ProjectManager>(impl_->workspace);
  impl_->languages = std::make_shared<LanguageManager>(impl_->workspace, impl_->documents, impl_->vfs);
  impl_->languages->AttachDocumentViews(impl_->document_views);
  impl_->debug = std::make_shared<DebugManager>(impl_->workspace, impl_->documents, impl_->projects);
}

IdeRuntime::~IdeRuntime() {
  if (impl_) {
    if (impl_->project_envs_unsubscribe) {
      impl_->project_envs_unsubscribe();
    }
    if (impl_->themes_unsubscribe) {
      impl_->themes_unsubscribe();
    }
  }
}

const IdeOptions& IdeRuntime::Options() const noexcept { return impl_->options; }
const IdeHostCapabilities& IdeRuntime::Capabilities() const noexcept { return impl_->capabilities; }
std::shared_ptr<VfsRegistry> IdeRuntime::Vfs() const noexcept { return impl_->vfs; }
std::shared_ptr<WorkspaceService> IdeRuntime::Workspace() const noexcept { return impl_->workspace; }
std::shared_ptr<DocumentManager> IdeRuntime::Documents() const noexcept { return impl_->documents; }
std::shared_ptr<CommandRegistry> IdeRuntime::Commands() const noexcept { return impl_->commands; }
std::shared_ptr<PanelRegistry> IdeRuntime::Panels() const noexcept { return impl_->panels; }
std::shared_ptr<DocumentViewRegistry> IdeRuntime::DocumentViews() const noexcept { return impl_->document_views; }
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

void IdeRuntime::Initialize(std::optional<File> app_data_directory) {
  if (impl_->initialized) {
    return;
  }
  impl_->initialized = true;

  if (impl_->options.storage_directory_override) {
    impl_->state_store = CreateDefaultStateStore(*impl_->options.storage_directory_override);
  } else if (app_data_directory) {
    impl_->state_store = CreateDefaultStateStore(*app_data_directory);
  }

  impl_->commands->SetContext("isWeb", impl_->capabilities.is_web);
  impl_->commands->SetContext("isMobile", impl_->capabilities.is_mobile);
  impl_->commands->SetContext("hasLocalShell", impl_->capabilities.local_shell);
  impl_->commands->SetContext("hasLocalGit", impl_->capabilities.local_git);
  impl_->commands->SetContext("hasWorkspace", false);
  impl_->commands->SetContext("hasProjects", false);
  impl_->commands->SetContext("hasActiveDocument", !impl_->documents->ActiveUri().empty());

  // Apply preferred default theme ID before host modules register their themes.
  if (!impl_->options.default_theme_id.empty()) {
    impl_->themes->SetPreferredThemeId(impl_->options.default_theme_id);
  }

  // Register core categorized & hierarchical built-in settings (plugins append via runtime->Settings()->Register()).
  {
    auto& s = *impl_->settings;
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

  impl_->themes_unsubscribe = impl_->themes->Subscribe(sync_themes_to_settings_and_commands);

  impl_->settings_subscription =
      impl_->settings->Subscribe("", [weak_impl](const std::string& id, const SettingValue& value) {
        auto impl = weak_impl.lock();
        if (!impl || !impl->workbench) return;
        if (id == "appearance.theme") {
          if (const auto* s = std::get_if<std::string>(&value)) {
            if (!impl->syncing_theme.load()) {
              (void)impl->themes->SetActiveTheme(*s);
            }
          }
        } else if (id == "editor.fontSize") {
          if (const auto* d = std::get_if<double>(&value)) {
            impl->workbench->SetEditorFontSize(static_cast<float>(*d));
          }
        } else if (id == "editor.tabSize") {
          if (const auto* i = std::get_if<std::int64_t>(&value)) {
            impl->workbench->SetTabSize(static_cast<std::uint32_t>(*i));
          }
        } else if (id == "editor.insertSpaces") {
          if (const auto* b = std::get_if<bool>(&value)) {
            impl->workbench->SetInsertSpaces(*b);
          }
        } else if (id == "editor.wordWrap") {
          if (const auto* b = std::get_if<bool>(&value)) {
            impl->workbench->SetWordWrapEnabled(*b);
          }
        } else if (id == "editor.lineNumbers") {
          if (const auto* b = std::get_if<bool>(&value)) {
            impl->workbench->SetShowLineNumbers(*b);
          }
        } else if (id == "editor.renderWhitespace") {
          if (const auto* b = std::get_if<bool>(&value)) {
            impl->workbench->SetShowWhitespace(*b);
          }
        } else if (id == "diff.alignmentMode") {
          if (const auto* s = std::get_if<std::string>(&value)) {
            impl->workbench->SetDiffAlignedByDefault(*s != "bezier");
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

  // Automatically maintain `hasActiveDocument`, clean up caches on DidClose, and sync LanguageManager.
  impl_->doc_bus_subscription = impl_->documents->EventBus().Subscribe([weak_impl](const DocumentEvent& evt) {
    auto impl = weak_impl.lock();
    if (!impl) {
      return;
    }
    if (evt.kind == DocumentEventKind::DidOpen || evt.kind == DocumentEventKind::DidActivate) {
      impl->commands->SetContext("hasActiveDocument", !impl->documents->ActiveUri().empty());
    } else if (evt.kind == DocumentEventKind::DidClose) {
      const std::string canonical = VfsRegistry::NormalizeUri(evt.uri);
      {
        std::lock_guard lock(impl->runtime_mutex);
        impl->diff_sessions.erase(canonical);
        impl->pending_navigation.erase(canonical);
#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
        impl->editor_cache.erase(canonical);
#endif
        if (impl->active_editor_hooks && impl->active_editor_hooks->uri == canonical) {
          impl->active_editor_hooks.reset();
        }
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
  impl_->project_envs_unsubscribe = impl_->projects->SubscribeLanguageEnvsChanged(
      [weak_impl](std::vector<sdk::LanguageWorkspaceEnv> envs) {
        if (auto impl = weak_impl.lock(); impl && impl->languages) {
          impl->languages->UpdateWorkspaceEnvs(std::move(envs));
        }
      }
  );

  // Watch build manifests in open workspaces so external edits flag projects as needing Sync.
  impl_->project_watch_subscription = impl_->workspace->SubscribeFileChanges(
      [weak_impl](const std::vector<WorkspaceFileChange>& changes) {
        auto impl = weak_impl.lock();
        if (!impl || !impl->projects) {
          return;
        }
        for (const auto& ch : changes) {
          impl->projects->HandleWorkspaceFileChange(ch.uri);
        }
      }
  );

  RegisterCoreCommands();
  if (impl_->options.enable_builtin_panels) {
    ui::RegisterBuiltinM1Modules(*this);
  }

  // Execute consumer-supplied module registration callbacks (e.g., Nib built-ins).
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
  if (impl_->state_store) {
    impl_->settings->AttachStore(impl_->state_store, scope);
    impl_->debug->AttachStateStore(impl_->state_store);
    auto settings = impl_->settings;
    auto debug = impl_->debug;
    auto workspace = impl_->workspace;
    scope.Launch([settings, debug, workspace]() -> Task<void> {
      co_await settings->LoadFromStoreAsync();
      if (workspace->Snapshot().active_folder_uri.empty() &&
          debug->Snapshot().status == DebugSessionStatus::Idle &&
          debug->AllBreakpoints().empty()) {
        co_await debug->ResetAndRestoreForWorkspaceAsync();
      }
    });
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
              self->Workbench()->SetStatusMessage("Saved", false);
              if (IdeGitService::IsSupported()) {
                (void)co_await self->Git()->RefreshStatusAsync();
              }
            } else {
              self->Workbench()->SetStatusMessage("Save failed: " + res.Error().message, true);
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
          const std::string uri = self->Documents()->ActiveUri();
          if (!uri.empty()) {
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
          const bool next = !self->Workbench()->IsWordWrapEnabled();
          (void)self->Settings()->Set("editor.wordWrap", next);
          self->Workbench()->SetWordWrapEnabled(next);
          self->Workbench()->SetStatusMessage(next ? "Word Wrap: On" : "Word Wrap: Off", false);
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
          const std::string active = self->Documents()->ActiveUri();
          if (!active.empty()) {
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
          (void)self->Documents()->CloseSaved();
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
              self->Workbench()->SetStatusMessage("No recently closed tab to reopen", false);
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
          .id = "ide.view.zoomIn",
          .title = "Zoom In Editor Font",
          .category = "View",
          .default_shortcut = KeyChord{Key::Equal, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          const float next = std::clamp(self->Workbench()->EditorFontSize() + 1.0F, 9.0F, 28.0F);
          (void)self->Settings()->Set("editor.fontSize", static_cast<double>(next));
          self->Workbench()->SetEditorFontSize(next);
          self->Workbench()->SetStatusMessage(
              "Font Size: " + std::to_string(static_cast<int>(self->Workbench()->EditorFontSize())) + " px", false);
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
          const float next = std::clamp(self->Workbench()->EditorFontSize() - 1.0F, 9.0F, 28.0F);
          (void)self->Settings()->Set("editor.fontSize", static_cast<double>(next));
          self->Workbench()->SetEditorFontSize(next);
          self->Workbench()->SetStatusMessage(
              "Font Size: " + std::to_string(static_cast<int>(self->Workbench()->EditorFontSize())) + " px", false);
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
          self->Workbench()->SetEditorFontSize(13.5F);
          self->Workbench()->SetStatusMessage("Font Size: Reset (13.5 px)", false);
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
          const bool next = !self->Workbench()->ShowWhitespace();
          (void)self->Settings()->Set("editor.renderWhitespace", next);
          self->Workbench()->SetShowWhitespace(next);
          self->Workbench()->SetStatusMessage(next ? "Render Whitespace: On" : "Render Whitespace: Off", false);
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
          const bool next = !self->Workbench()->ShowLineNumbers();
          (void)self->Settings()->Set("editor.lineNumbers", next);
          self->Workbench()->SetShowLineNumbers(next);
          self->Workbench()->SetStatusMessage(next ? "Line Numbers: On" : "Line Numbers: Off", false);
        }
      }
  );

  // -- Project System Commands (Sync / Build / Run / Stop / Devices) -------
  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.project.sync",
          .title = "Sync Projects",
          .category = "Project",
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
              self->Workbench()->SetStatusMessage("Project sync failed", true);
            } else if (!snap.projects.empty()) {
              self->Workbench()->SetStatusMessage(
                  "Synced " + std::to_string(snap.projects.size()) + " project(s)", false);
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.project.build",
          .title = "Build Active Target",
          .category = "Project",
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
              self->Workbench()->SetStatusMessage("Build failed: " + res.Error().message, true);
            } else if (res.Value() == 0) {
              self->Workbench()->SetStatusMessage("Build succeeded", false);
            } else {
              self->Workbench()->SetStatusMessage(
                  "Build failed (exit " + std::to_string(res.Value()) + ")", true);
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.project.run",
          .title = "Run Active Configuration",
          .category = "Project",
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
              self->Workbench()->SetStatusMessage("Run failed: " + res.Error().message, true);
            } else if (res.Value() == 0) {
              self->Workbench()->SetStatusMessage("Run finished (exit 0)", false);
            } else {
              self->Workbench()->SetStatusMessage(
                  "Run exited with code " + std::to_string(res.Value()), true);
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.project.stop",
          .title = "Stop Running Task",
          .category = "Project",
          .when = "hasProjects",
          .default_shortcut = KeyChord{Key::Period, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          self->Projects()->StopActive();
          self->Workbench()->SetStatusMessage("Stopping active process...", false);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.project.refreshDevices",
          .title = "Refresh Target Devices",
          .category = "Project",
          .when = "hasProjects",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            auto devs = co_await self->Projects()->RefreshDevicesAsync();
            self->Workbench()->SetStatusMessage(
                "Detected " + std::to_string(devs.size()) + " target device(s)", false);
          });
        }
      }
  );

  // -- Language Intelligence Commands (Problems / Outline / Navigation / Refactor) --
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
          self->Workbench()->SetStatusMessage("Restarting language server...", false);
          self->impl_->app_task_scope->Launch([self, lang]() -> Task<void> {
            co_await self->Languages()->RestartLanguageAsync(lang);
            self->Workbench()->SetStatusMessage("Language server restarted", false);
          });
        }
      }
  );

  // -- Debug Commands (DAP Session, Stepping & Breakpoints) --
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
          self->Workbench()->SetStatusMessage("Starting debug session...", false);
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            auto res = co_await self->Debug()->StartActiveProjectAsync();
            if (!res.Succeeded()) {
              self->Workbench()->SetStatusMessage("Debug failed: " + res.Error().message, true);
            } else {
              self->Workbench()->SetStatusMessage("Debugging active", false);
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
          self->Workbench()->SetStatusMessage("Stopping debug session...", false);
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            co_await self->Debug()->StopAsync();
            self->Workbench()->SetStatusMessage("Debug session stopped", false);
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
          self->Workbench()->SetStatusMessage("All breakpoints removed", false);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.panel.debug",
          .title = "Toggle Debug Panel",
          .category = "View",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          self->Workbench()->ShowPanel("ide.debug", true);
        }
      }
  );
}

Task<IoResult<WorkspaceSnapshot>> IdeRuntime::OpenWorkspaceFolderAsync(
    std::shared_ptr<VirtualFile> folder,
    std::optional<std::string> remember_key
) {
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
  (void)co_await impl_->paths->IndexDirectoryAsync(folder);
  co_return IoResult<WorkspaceSnapshot>::Success(impl_->workspace->Snapshot());
}

Task<IoResult<WorkspaceSnapshot>> IdeRuntime::OpenLocalDirectoryAsync(std::string directory_path) {
  auto folder = impl_->vfs->FromLocalFile(File(directory_path), VirtualFileKind::Directory);
  co_return co_await OpenWorkspaceFolderAsync(std::move(folder));
}

Task<bool> IdeRuntime::OpenFileAtPositionAsync(std::string uri, TextPosition position) {
  const std::string canonical = VfsRegistry::NormalizeUri(uri);
  auto opened = co_await impl_->documents->OpenUriAsync(canonical);
  if (!opened.Succeeded()) {
    co_return false;
  }
  impl_->documents->UpdateCursor(canonical, position);
  impl_->workbench->SetActiveCursor(position);

  std::function<bool(TextPosition)> goto_fn;
  {
    std::lock_guard lock(impl_->runtime_mutex);
    if (impl_->active_editor_hooks && impl_->active_editor_hooks->uri == canonical) {
      goto_fn = impl_->active_editor_hooks->goto_position;
    } else {
      impl_->pending_navigation[canonical] = position;
    }
  }
  if (goto_fn) {
    (void)goto_fn(position);
  }
  co_return true;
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
  (void)initial_category;
  constexpr std::string_view kSettingsUri = "settings://preferences";
  if (impl_->documents->Find(kSettingsUri)) {
    (void)impl_->documents->SetActive(kSettingsUri);
    return;
  }
  (void)impl_->documents->OpenSyntheticDocument(std::string(kSettingsUri), "Settings", "plaintext", true);
}

bool IdeRuntime::InsertTextIntoActiveEditor(std::string_view text) {
  std::function<bool(std::string_view)> fn;
  {
    std::lock_guard lock(impl_->runtime_mutex);
    if (impl_->active_editor_hooks) {
      fn = impl_->active_editor_hooks->insert_text;
    }
  }
  return fn ? fn(text) : false;
}

bool IdeRuntime::UndoActiveEditor() {
  std::function<bool()> fn;
  {
    std::lock_guard lock(impl_->runtime_mutex);
    if (impl_->active_editor_hooks) {
      fn = impl_->active_editor_hooks->undo;
    }
  }
  return fn ? fn() : false;
}

bool IdeRuntime::RedoActiveEditor() {
  std::function<bool()> fn;
  {
    std::lock_guard lock(impl_->runtime_mutex);
    if (impl_->active_editor_hooks) {
      fn = impl_->active_editor_hooks->redo;
    }
  }
  return fn ? fn() : false;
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
  if (!session.active_tab_uri.empty()) {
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
