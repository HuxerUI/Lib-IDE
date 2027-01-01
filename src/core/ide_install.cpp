#include <huxerui/ide/app.h>

#include "core/editorconfig.h"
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
#include <set>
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

StringVariant TaskCategoryCommandLabel(std::string_view category) {
  namespace s = ::huxerui_ide::strings;
  if (category == "build") return s::cat_build;
  if (category == "test") return s::cat_test;
  if (category == "package") return s::cat_package;
  if (category == "clean") return s::cat_clean;
  return s::cat_task;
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
  std::shared_ptr<TestManager> testing;
  std::shared_ptr<ProjectTemplateManager> project_templates;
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
  detail::ReactiveCell<std::uint64_t> editorconfig_revision{1};
  detail::ReactiveCell<detail::CallHierarchySessionState> call_hierarchy_session{};
  detail::ReactiveCell<detail::TerminalActionRequest> terminal_action_request{};
  std::map<std::string, IdeIconFactory, std::less<>> custom_icons;
  std::map<std::string, DiffSessionRequest, std::less<>> diff_sessions;
  std::map<std::string, TextPosition, std::less<>> pending_navigation;
  std::vector<detail::ActiveEditorHooks> mounted_editor_hooks;
  std::set<std::string, std::less<>> in_flight_saves;
  std::map<std::string, std::uint64_t, std::less<>> autosave_generations;
  std::string last_active_uri_for_autosave;
  detail::RuntimeInternal::DirtyClosePresenter dirty_close_presenter;
  detail::RuntimeInternal::SaveUntitledPresenter save_untitled_presenter;
  detail::RuntimeInternal::WorkspaceEditPreviewPresenter workspace_edit_preview_presenter;
  detail::RuntimeInternal::WorkspaceEditUndoConflictPresenter workspace_edit_undo_conflict_presenter;
  detail::RuntimeInternal::RunConfigEditorPresenter run_config_editor_presenter;
  detail::RuntimeInternal::NewProjectWizardPresenter new_project_wizard_presenter;
#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
  std::map<std::string, std::shared_ptr<detail::CachedEditorDocument>, std::less<>> editor_cache;
#endif
  std::atomic<std::uint64_t> next_diff_id{1};
};

// Internal UI Bridge (detail::RuntimeInternal)

namespace detail {

std::optional<DiffSessionRequest> RuntimeInternal::FindDiffSession(const IdeRuntime& runtime, std::string_view uri) {
  const std::string canonical = NormalizeUri(uri);
  std::lock_guard lock(runtime.impl_->runtime_mutex);
  if (const auto it = runtime.impl_->diff_sessions.find(canonical); it != runtime.impl_->diff_sessions.end()) {
    return it->second;
  }
  return std::nullopt;
}

std::optional<TextPosition> RuntimeInternal::ConsumePendingNavigation(IdeRuntime& runtime, std::string_view uri) {
  const std::string canonical = NormalizeUri(uri);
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
  hooks.uri = NormalizeUri(hooks.uri);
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
  const std::string canonical = NormalizeUri(pane_id_or_uri);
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
  const std::string canonical = NormalizeUri(uri);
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

std::vector<sdk::TextEdit> RuntimeInternal::ComputeSaveCleanupEdits(std::string_view text, LineEnding eol,
    bool trim_trailing_whitespace, bool insert_final_newline) {
  std::vector<sdk::TextEdit> edits;
  if ((!trim_trailing_whitespace && !insert_final_newline) || text.empty()) {
    return edits;
  }

  auto utf16_len = [](std::string_view slice) -> std::uint32_t {
    std::uint32_t units = 0;
    std::size_t i = 0;
    while (i < slice.size()) {
      const unsigned char lead = static_cast<unsigned char>(slice[i]);
      std::size_t bytes = 1;
      std::uint32_t u16 = 1;
      if ((lead & 0x80U) == 0) {
        bytes = 1;
      } else if ((lead & 0xE0U) == 0xC0U) {
        bytes = 2;
      } else if ((lead & 0xF0U) == 0xE0U) {
        bytes = 3;
      } else if ((lead & 0xF8U) == 0xF0U) {
        bytes = 4;
        u16 = 2;
      }
      if (i + bytes > slice.size()) {
        break;
      }
      i += bytes;
      units += u16;
    }
    return units;
  };

  const std::string eol_str = (eol == LineEnding::Crlf) ? "\r\n" : ((eol == LineEnding::Cr) ? "\r" : "\n");
  const bool needs_final_nl = insert_final_newline && text.back() != '\n' && text.back() != '\r';

  std::size_t pos = 0;
  std::uint32_t line_idx = 0;
  while (pos <= text.size()) {
    const std::size_t nl = text.find('\n', pos);
    const bool is_last = (nl == std::string_view::npos);
    std::size_t content_end = is_last ? text.size() : nl;
    if (content_end > pos && text[content_end - 1] == '\r') {
      --content_end;
    }
    const std::string_view line_view = text.substr(pos, content_end - pos);

    std::size_t trim_end = line_view.size();
    if (trim_trailing_whitespace) {
      while (trim_end > 0 && (line_view[trim_end - 1] == ' ' || line_view[trim_end - 1] == '\t')) {
        --trim_end;
      }
    }

    const bool has_trailing_ws = trim_trailing_whitespace && (trim_end < line_view.size());
    const bool append_nl_here = is_last && needs_final_nl;

    if (has_trailing_ws || append_nl_here) {
      const std::uint32_t start_col = utf16_len(line_view.substr(0, has_trailing_ws ? trim_end : line_view.size()));
      const std::uint32_t end_col = utf16_len(line_view);
      edits.push_back(sdk::TextEdit{
          .range = TextRange{TextPosition{line_idx, start_col}, TextPosition{line_idx, end_col}},
          .new_text = append_nl_here ? eol_str : std::string{},
      });
    }

    if (is_last) {
      break;
    }
    pos = nl + 1;
    ++line_idx;
  }
  return edits;
}

void RuntimeInternal::SetInteractivePresenters(IdeRuntime& runtime, DirtyClosePresenter dirty_close,
    SaveUntitledPresenter save_untitled, WorkspaceEditPreviewPresenter workspace_edit_preview,
    WorkspaceEditUndoConflictPresenter workspace_edit_undo_conflict,
    RunConfigEditorPresenter run_config_editor,
    NewProjectWizardPresenter new_project_wizard) {
  std::lock_guard lock(runtime.impl_->runtime_mutex);
  runtime.impl_->dirty_close_presenter = std::move(dirty_close);
  runtime.impl_->save_untitled_presenter = std::move(save_untitled);
  runtime.impl_->workspace_edit_preview_presenter = std::move(workspace_edit_preview);
  runtime.impl_->workspace_edit_undo_conflict_presenter = std::move(workspace_edit_undo_conflict);
  runtime.impl_->run_config_editor_presenter = std::move(run_config_editor);
  runtime.impl_->new_project_wizard_presenter = std::move(new_project_wizard);
}

void RuntimeInternal::ClearInteractivePresenters(IdeRuntime& runtime) {
  std::lock_guard lock(runtime.impl_->runtime_mutex);
  runtime.impl_->dirty_close_presenter = nullptr;
  runtime.impl_->save_untitled_presenter = nullptr;
  runtime.impl_->workspace_edit_preview_presenter = nullptr;
  runtime.impl_->workspace_edit_undo_conflict_presenter = nullptr;
  runtime.impl_->run_config_editor_presenter = nullptr;
  runtime.impl_->new_project_wizard_presenter = nullptr;
}

void RuntimeInternal::RequestOpenRunConfigEditor(IdeRuntime& runtime, std::string initial_config_id) {
  RunConfigEditorPresenter presenter;
  {
    std::lock_guard lock(runtime.impl_->runtime_mutex);
    presenter = runtime.impl_->run_config_editor_presenter;
  }
  if (presenter) {
    presenter(std::move(initial_config_id));
  }
}

void RuntimeInternal::RequestOpenNewProjectWizard(IdeRuntime& runtime) {
  NewProjectWizardPresenter presenter;
  {
    std::lock_guard lock(runtime.impl_->runtime_mutex);
    presenter = runtime.impl_->new_project_wizard_presenter;
  }
  if (presenter) {
    presenter();
  }
}

void RuntimeInternal::RequestCloseGuard(IdeRuntime& runtime, std::vector<std::string> closing_uris,
    std::function<void()> on_proceed) {
  if (!on_proceed) {
    return;
  }
  std::vector<std::shared_ptr<DocumentModel>> dirty;
  std::set<std::string, std::less<>> seen;
  for (const auto& raw_uri : closing_uris) {
    const std::string canonical = NormalizeUri(raw_uri);
    if (canonical.empty() || !seen.insert(canonical).second) {
      continue;
    }
    if (auto doc = runtime.Documents()->Find(canonical)) {
      if (doc->IsDirty() && !doc->is_read_only && !doc->is_synthetic) {
        dirty.push_back(std::move(doc));
      }
    }
  }
  if (dirty.empty()) {
    on_proceed();
    return;
  }
  DirtyClosePresenter presenter;
  {
    std::lock_guard lock(runtime.impl_->runtime_mutex);
    presenter = runtime.impl_->dirty_close_presenter;
  }
  if (!presenter) {
    on_proceed();
    return;
  }
  presenter(std::move(dirty), std::move(on_proceed));
}

void RuntimeInternal::RequestCloseTab(IdeRuntime& runtime, std::string_view tab_id) {
  const std::string tid = tab_id.empty() ? runtime.Workbench()->ActiveEditorTabId() : std::string(tab_id);
  if (tid.empty()) {
    if (const std::string uri = runtime.Documents()->ActiveUri(); !uri.empty()) {
      auto self = runtime.shared_from_this();
      RequestCloseGuard(runtime, {uri}, [self, uri] { (void)self->Documents()->Close(uri); });
    }
    return;
  }
  auto closing_uris = WorkbenchInternal::CollectClosingUrisForTab(*runtime.Workbench(), tid);
  auto self = runtime.shared_from_this();
  RequestCloseGuard(runtime, std::move(closing_uris), [self, tid] {
    (void)self->Workbench()->CloseEditorTab(tid);
  });
}

void RuntimeInternal::RequestCloseOtherTabs(IdeRuntime& runtime, std::string_view keep_tab_id) {
  const std::string keep = keep_tab_id.empty() ? runtime.Workbench()->ActiveEditorTabId() : std::string(keep_tab_id);
  if (keep.empty()) {
    if (const std::string active = runtime.Documents()->ActiveUri(); !active.empty()) {
      std::vector<std::string> closing;
      for (const auto& doc : runtime.Documents()->OpenDocuments()) {
        if (doc && doc->uri != active && !doc->is_pinned) {
          closing.push_back(doc->uri);
        }
      }
      auto self = runtime.shared_from_this();
      RequestCloseGuard(runtime, std::move(closing), [self, active] { (void)self->Documents()->CloseOthers(active); });
    }
    return;
  }
  auto closing_uris = WorkbenchInternal::CollectClosingUrisForOtherTabs(*runtime.Workbench(), keep);
  auto self = runtime.shared_from_this();
  RequestCloseGuard(runtime, std::move(closing_uris), [self, keep] {
    (void)WorkbenchInternal::CloseOtherTabsInGroup(*self->Workbench(), keep);
  });
}

void RuntimeInternal::RequestCloseTabsToRight(IdeRuntime& runtime, std::string_view anchor_tab_id) {
  const std::string anchor =
      anchor_tab_id.empty() ? runtime.Workbench()->ActiveEditorTabId() : std::string(anchor_tab_id);
  if (anchor.empty()) {
    if (const std::string active = runtime.Documents()->ActiveUri(); !active.empty()) {
      std::vector<std::string> closing;
      bool past = false;
      for (const auto& doc : runtime.Documents()->OpenDocuments()) {
        if (!doc) continue;
        if (past && !doc->is_pinned) {
          closing.push_back(doc->uri);
        } else if (doc->uri == active) {
          past = true;
        }
      }
      auto self = runtime.shared_from_this();
      RequestCloseGuard(runtime, std::move(closing), [self, active] { (void)self->Documents()->CloseToRight(active); });
    }
    return;
  }
  auto closing_uris = WorkbenchInternal::CollectClosingUrisForTabsToRight(*runtime.Workbench(), anchor);
  auto self = runtime.shared_from_this();
  RequestCloseGuard(runtime, std::move(closing_uris), [self, anchor] {
    (void)WorkbenchInternal::CloseTabsToRightInGroup(*self->Workbench(), anchor);
  });
}

void RuntimeInternal::RequestCloseEditorGroup(IdeRuntime& runtime, std::size_t group_index) {
  auto closing_uris = WorkbenchInternal::CollectClosingUrisForGroup(*runtime.Workbench(), group_index);
  auto self = runtime.shared_from_this();
  RequestCloseGuard(runtime, std::move(closing_uris), [self, group_index] {
    (void)self->Workbench()->CloseEditorGroup(group_index);
  });
}

void RuntimeInternal::RequestCloseAllTabs(IdeRuntime& runtime) {
  std::vector<std::string> closing;
  for (const auto& doc : runtime.Documents()->OpenDocuments()) {
    if (doc) {
      closing.push_back(doc->uri);
    }
  }
  auto self = runtime.shared_from_this();
  RequestCloseGuard(runtime, std::move(closing), [self] { (void)self->Documents()->CloseAll(true); });
}

void RuntimeInternal::RequestWorkspaceSwitchGuard(IdeRuntime& runtime, std::function<void()> on_proceed) {
  if (!on_proceed) {
    return;
  }
  std::vector<std::string> closing;
  for (const auto& doc : runtime.Documents()->OpenDocuments()) {
    if (doc) {
      closing.push_back(doc->uri);
    }
  }
  auto self = runtime.shared_from_this();
  RequestCloseGuard(runtime, std::move(closing), [self, cb = std::move(on_proceed)]() {
    (void)self->Documents()->CloseAll(true);
    cb();
  });
}

void RuntimeInternal::RequestSaveDocumentInteractive(IdeRuntime& runtime, std::string uri,
    std::function<void(bool saved)> on_done) {
  namespace s = ::huxerui_ide::strings;
  const std::string canonical = NormalizeUri(uri);
  const auto doc = runtime.Documents()->Find(canonical);
  if (!doc || doc->is_read_only || doc->is_synthetic) {
    if (on_done) on_done(false);
    return;
  }
  if (doc->is_untitled) {
    SaveUntitledPresenter presenter;
    {
      std::lock_guard lock(runtime.impl_->runtime_mutex);
      presenter = runtime.impl_->save_untitled_presenter;
    }
    if (presenter) {
      presenter(canonical, std::move(on_done));
    } else {
      runtime.Workbench()->SetStatusMessage(s::save_untitled_no_workspace_hint, true);
      if (on_done) on_done(false);
    }
    return;
  }
  if (!runtime.impl_->app_task_scope) {
    if (on_done) on_done(false);
    return;
  }
  auto self = runtime.shared_from_this();
  runtime.impl_->app_task_scope->Launch([self, canonical, cb = std::move(on_done)]() -> Task<void> {
    auto res = co_await self->SaveDocumentAsync(canonical, SaveDocumentOptions{
        .is_auto_save = false,
        .run_save_actions = true,
        .refresh_git = true,
    });
    if (res.Succeeded()) {
      self->Workbench()->SetStatusMessage(s::msg_saved, false);
      if (cb) cb(true);
    } else {
      self->Workbench()->SetStatusMessage(StringVariant::Format(s::msg_save_failed_fmt, res.Error().message), true);
      if (cb) cb(false);
    }
  });
}

void RuntimeInternal::RequestSaveAllInteractive(IdeRuntime& runtime, std::function<void(bool all_saved)> on_done) {
  namespace s = ::huxerui_ide::strings;
  if (!runtime.impl_->app_task_scope) {
    if (on_done) on_done(false);
    return;
  }
  auto self = runtime.shared_from_this();
  runtime.impl_->app_task_scope->Launch([self, cb = std::move(on_done)]() -> Task<void> {
    std::vector<std::string> untitled_uris;
    std::size_t saved_count = 0;
    bool all_ok = true;
    for (const auto& doc : self->Documents()->DirtyDocuments()) {
      if (doc->is_untitled) {
        untitled_uris.push_back(doc->uri);
        continue;
      }
      auto res = co_await self->SaveDocumentAsync(doc->uri, SaveDocumentOptions{
          .is_auto_save = false,
          .run_save_actions = true,
          .refresh_git = false,
      });
      if (res.Succeeded()) {
        ++saved_count;
      } else {
        all_ok = false;
        self->Workbench()->SetStatusMessage(StringVariant::Format(s::msg_save_failed_fmt, res.Error().message), true);
      }
    }
    if (saved_count > 0 && IdeGitService::IsSupported()) {
      (void)co_await self->Git()->RefreshStatusAsync();
    }
    if (untitled_uris.empty()) {
      if (saved_count > 0 && all_ok) {
        self->Workbench()->SetStatusMessage(StringVariant::Format(s::msg_saved_count_fmt, saved_count), false);
      }
      if (cb) cb(all_ok);
      co_return;
    }

    auto shared_queue = std::make_shared<std::vector<std::string>>(std::move(untitled_uris));
    auto shared_idx = std::make_shared<std::size_t>(0);
    auto shared_saved = std::make_shared<std::size_t>(saved_count);
    auto shared_all_ok = std::make_shared<bool>(all_ok);
    auto shared_cb = std::make_shared<std::function<void(bool)>>(std::move(cb));
    auto step = std::make_shared<std::function<void()>>();
    *step = [self, shared_queue, shared_idx, shared_saved, shared_all_ok, shared_cb, step]() {
      if (*shared_idx >= shared_queue->size()) {
        *step = nullptr;
        if (*shared_saved > 0 && *shared_all_ok) {
          self->Workbench()->SetStatusMessage(StringVariant::Format(s::msg_saved_count_fmt, *shared_saved), false);
        }
        if (*shared_cb) (*shared_cb)(*shared_all_ok);
        return;
      }
      const std::string target_uri = (*shared_queue)[(*shared_idx)++];
      RequestSaveDocumentInteractive(*self, target_uri, [shared_saved, shared_all_ok, shared_cb, step](bool ok) {
        if (ok) {
          ++(*shared_saved);
          (*step)();
        } else {
          *step = nullptr;
          *shared_all_ok = false;
          if (*shared_cb) (*shared_cb)(false);
        }
      });
    };
    (*step)();
  });
}

void RuntimeInternal::RequestApplyWorkspaceEditsInteractive(IdeRuntime& runtime,
    std::vector<sdk::FileTextEdits> edits, std::string title,
    std::function<void(std::size_t modified_files)> on_applied) {
  namespace s = ::huxerui_ide::strings;
  if (edits.empty() || !runtime.impl_->app_task_scope) {
    return;
  }
  std::set<std::string, std::less<>> unique_uris;
  bool touches_closed_file = false;
  for (const auto& batch : edits) {
    if (batch.uri.empty() || batch.edits.empty()) {
      continue;
    }
    const std::string canonical = NormalizeUri(batch.uri);
    if (unique_uris.insert(canonical).second) {
      if (!runtime.Documents()->Find(canonical)) {
        touches_closed_file = true;
      }
    }
  }
  if (unique_uris.empty()) {
    return;
  }

  const bool needs_preview = (unique_uris.size() > 1U) || touches_closed_file;
  WorkspaceEditPreviewPresenter presenter;
  {
    std::lock_guard lock(runtime.impl_->runtime_mutex);
    presenter = runtime.impl_->workspace_edit_preview_presenter;
  }

  auto self = runtime.shared_from_this();
  if (needs_preview && presenter) {
    runtime.impl_->app_task_scope->Launch(
        [self, edits = std::move(edits), title = std::move(title), presenter,
         on_applied = std::move(on_applied)]() mutable -> Task<void> {
          auto preview = co_await self->Languages()->PreviewWorkspaceEditsAsync(edits, title);
          if (!preview.Succeeded()) {
            self->Workbench()->SetStatusMessage(
                StringVariant::Format(s::msg_rename_failed_fmt, preview.Error().message), true);
            co_return;
          }
          if (preview.Value().total_edits == 0) {
            self->Workbench()->SetStatusMessage(s::msg_rename_no_edits, true);
            co_return;
          }
          presenter(std::move(preview).Value(), std::move(edits), std::move(title), std::move(on_applied));
        });
    return;
  }

  runtime.impl_->app_task_scope->Launch(
      [self, edits = std::move(edits), title = std::move(title), on_applied = std::move(on_applied)]() mutable
      -> Task<void> {
        auto applied = co_await self->Languages()->ApplyWorkspaceEditsAsync(std::move(edits), title);
        if (!applied.Succeeded()) {
          self->Workbench()->SetStatusMessage(
              StringVariant::Format(s::msg_rename_failed_fmt, applied.Error().message), true);
          co_return;
        }
        const std::size_t count = applied.Value();
        if (count > 0 && IdeGitService::IsSupported()) {
          (void)co_await self->Git()->RefreshStatusAsync();
        }
        if (on_applied) {
          on_applied(count);
        } else if (count > 0) {
          if (self->Languages()->CanUndoWorkspaceEdit()) {
            self->Workbench()->SetStatusMessageWithAction(
                StringVariant::Format(s::msg_workspace_edit_applied_fmt, count), s::status_action_undo,
                [self] { RequestUndoWorkspaceEditInteractive(*self); }, false);
          } else {
            self->Workbench()->SetStatusMessage(
                StringVariant::Format(s::msg_workspace_edit_applied_fmt, count), false);
          }
        }
      });
}

void RuntimeInternal::RequestUndoWorkspaceEditInteractive(IdeRuntime& runtime) {
  namespace s = ::huxerui_ide::strings;
  if (!runtime.impl_->app_task_scope) {
    return;
  }
  auto self = runtime.shared_from_this();
  runtime.impl_->app_task_scope->Launch([self]() -> Task<void> {
    auto res = co_await self->Languages()->UndoLastWorkspaceEditAsync(false);
    if (res.Succeeded()) {
      self->Workbench()->SetStatusMessage(StringVariant::Format(s::msg_workspace_edit_undone_fmt, res.Value()), false);
      if (IdeGitService::IsSupported()) {
        (void)co_await self->Git()->RefreshStatusAsync();
      }
      co_return;
    }
    if (res.Error().code == IoErrorCode::NotFound) {
      self->Workbench()->SetStatusMessage(s::msg_workspace_edit_nothing_to_undo, false);
      co_return;
    }
    if (res.Error().code == IoErrorCode::AlreadyExists) {
      WorkspaceEditUndoConflictPresenter conflict_presenter;
      {
        std::lock_guard lock(self->impl_->runtime_mutex);
        conflict_presenter = self->impl_->workspace_edit_undo_conflict_presenter;
      }
      if (conflict_presenter) {
        conflict_presenter(res.Error().message, [self]() {
          if (!self->impl_->app_task_scope) return;
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            auto forced = co_await self->Languages()->UndoLastWorkspaceEditAsync(true);
            if (forced.Succeeded()) {
              self->Workbench()->SetStatusMessage(
                  StringVariant::Format(s::msg_workspace_edit_undone_fmt, forced.Value()), false);
              if (IdeGitService::IsSupported()) {
                (void)co_await self->Git()->RefreshStatusAsync();
              }
            } else {
              self->Workbench()->SetStatusMessage(
                  StringVariant::Format(s::msg_workspace_edit_undo_failed_fmt, forced.Error().message), true);
            }
          });
        });
        co_return;
      }
    }
    self->Workbench()->SetStatusMessage(
        StringVariant::Format(s::msg_workspace_edit_undo_failed_fmt, res.Error().message), true);
  });
}

void RuntimeInternal::HandleWindowLifecycleInactive(IdeRuntime& runtime) {
  if (!runtime.impl_->app_task_scope) {
    return;
  }
  const std::string mode = runtime.Settings()->GetString("files.autoSave", "off");
  if (mode != "onWindowChange" && mode != "onFocusChange") {
    return;
  }
  auto self = runtime.shared_from_this();
  runtime.impl_->app_task_scope->Launch([self]() -> Task<void> {
    (void)co_await self->SaveAllDocumentsAsync(SaveDocumentOptions{
        .is_auto_save = true,
        .run_save_actions = false,
        .refresh_git = true,
    });
  });
}

Task<void> RuntimeInternal::ReloadCleanOpenDocumentsAsync(IdeRuntime& runtime) {
  if (!runtime.Documents()) {
    co_return;
  }
  std::vector<std::string> uris;
  for (const auto& doc : runtime.Documents()->OpenDocuments()) {
    if (doc && doc->file && !doc->is_synthetic && !doc->is_untitled && !doc->is_large_file && !doc->IsDirty()) {
      uris.push_back(doc->uri);
    }
  }
  for (const auto& uri : uris) {
    (void)co_await runtime.Documents()->ReloadFromDiskAsync(uri, false);
  }
}

EffectiveEditorFormatPolicy RuntimeInternal::EffectiveFormatPolicyForUri(const IdeRuntime& runtime,
    std::string_view uri) {
  EffectiveEditorFormatPolicy policy;
  const auto& reg = runtime.impl_->settings;
  if (reg) {
    policy.tab_size = std::clamp<std::int64_t>(reg->GetInt("editor.tabSize", 2), 1, 16);
    policy.insert_spaces = reg->GetBool("editor.insertSpaces", true);
    policy.trim_trailing_whitespace = reg->GetBool("files.trimTrailingWhitespace", false);
    policy.insert_final_newline = reg->GetBool("files.insertFinalNewline", false);
  }
  if (!reg || !reg->GetBool("editor.useEditorConfig", true) || uri.empty()) {
    return policy;
  }
  const auto local_path = UriToLocalPath(NormalizeUri(uri));
  if (!local_path || local_path->empty()) {
    return policy;
  }
  std::string stop_dir;
  if (runtime.impl_->workspace) {
    const std::string ws_uri = runtime.impl_->workspace->Snapshot().active_folder_uri;
    if (!ws_uri.empty()) {
      if (auto ws_local = UriToLocalPath(ws_uri)) {
        stop_dir = std::move(*ws_local);
      }
    }
  }
  const EditorConfigProperties ec = ResolveEditorConfigForLocalPath(*local_path, stop_dir);
  if (ec.Empty()) {
    return policy;
  }
  policy.from_editorconfig = true;
  if (ec.insert_spaces) {
    policy.insert_spaces = *ec.insert_spaces;
  }
  if (ec.tab_size) {
    policy.tab_size = std::clamp<std::int64_t>(*ec.tab_size, 1, 16);
  }
  if (ec.trim_trailing_whitespace) {
    policy.trim_trailing_whitespace = *ec.trim_trailing_whitespace;
  }
  if (ec.insert_final_newline) {
    policy.insert_final_newline = *ec.insert_final_newline;
  }
  if (ec.line_ending) {
    policy.line_ending = *ec.line_ending;
  }
  return policy;
}

State<std::uint64_t> RuntimeInternal::ObservableEditorConfigRevision(const IdeRuntime& runtime) {
  return runtime.impl_->editorconfig_revision.Observable();
}

void RuntimeInternal::BumpEditorConfigRevision(IdeRuntime& runtime) {
  runtime.impl_->editorconfig_revision.Set(runtime.impl_->editorconfig_revision.Get() + 1U);
}

void RuntimeInternal::ShowCallHierarchy(IdeRuntime& runtime, std::vector<sdk::CallHierarchyItem> roots,
    CallHierarchyDirection direction) {
  namespace s = ::huxerui_ide::strings;
  auto current = runtime.impl_->call_hierarchy_session.Get();
  current.revision += 1U;
  current.roots = std::move(roots);
  current.direction = direction;
  runtime.impl_->call_hierarchy_session.Set(std::move(current));

  if (runtime.impl_->panels && !runtime.impl_->panels->Find("ide.callHierarchy")) {
    runtime.impl_->panels->RegisterPanel(
        PanelDescriptor{
            .id = "ide.callHierarchy",
            .title = s::panel_call_hierarchy,
            .icon_id = "call_hierarchy",
            .preferred_zone = PanelZone::Right,
            .allowed_zones = {PanelZone::Right, PanelZone::Left, PanelZone::Bottom},
            .default_visible = false,
            .preferred_extent_dp = 300,
            .order = 20,
        },
        [](const std::shared_ptr<IdeRuntime>& rt) { return ui::CallHierarchyPanelView(rt); }
    );
  }
  if (runtime.impl_->workbench) {
    runtime.impl_->workbench->ShowPanel("ide.callHierarchy", false);
  }
}

void RuntimeInternal::SetCallHierarchyDirection(IdeRuntime& runtime, CallHierarchyDirection direction) {
  auto current = runtime.impl_->call_hierarchy_session.Get();
  if (current.direction == direction) {
    return;
  }
  current.direction = direction;
  runtime.impl_->call_hierarchy_session.Set(std::move(current));
}

void RuntimeInternal::ClearCallHierarchy(IdeRuntime& runtime) {
  auto current = runtime.impl_->call_hierarchy_session.Get();
  if (current.roots.empty()) {
    return;
  }
  current.revision += 1U;
  current.roots.clear();
  runtime.impl_->call_hierarchy_session.Set(std::move(current));
}

State<CallHierarchySessionState> RuntimeInternal::ObservableCallHierarchy(const IdeRuntime& runtime) {
  return runtime.impl_->call_hierarchy_session.Observable();
}

void RuntimeInternal::RequestOpenTerminalInDirectory(IdeRuntime& runtime, std::string directory_path) {
  auto req = runtime.impl_->terminal_action_request.Get();
  req.revision += 1U;
  req.kind = TerminalActionKind::NewInDirectory;
  req.directory_path = std::move(directory_path);
  req.text.clear();
  req.execute = false;
  runtime.impl_->terminal_action_request.Set(std::move(req));
  if (runtime.impl_->workbench) {
    runtime.impl_->workbench->ShowPanel("ide.terminal", false);
  }
}

void RuntimeInternal::RequestSendTextToTerminal(IdeRuntime& runtime, std::string text, bool execute) {
  if (text.empty()) {
    return;
  }
  auto req = runtime.impl_->terminal_action_request.Get();
  req.revision += 1U;
  req.kind = TerminalActionKind::SendText;
  req.directory_path.clear();
  req.text = std::move(text);
  req.execute = execute;
  runtime.impl_->terminal_action_request.Set(std::move(req));
  if (runtime.impl_->workbench) {
    runtime.impl_->workbench->ShowPanel("ide.terminal", false);
  }
}

State<TerminalActionRequest> RuntimeInternal::ObservableTerminalActionRequest(const IdeRuntime& runtime) {
  return runtime.impl_->terminal_action_request.Observable();
}

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
std::shared_ptr<CachedEditorDocument> RuntimeInternal::GetOrCreateEditorEntry(IdeRuntime& runtime,
    const std::shared_ptr<DocumentModel>& doc) {
  if (!doc) {
    return nullptr;
  }
  const std::string canonical = NormalizeUri(doc->uri);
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
  const std::string canonical = NormalizeUri(uri);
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
  const std::string canonical = NormalizeUri(uri);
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
  const std::string canonical = NormalizeUri(uri);
  std::lock_guard lock(runtime.impl_->runtime_mutex);
  if (const auto it = runtime.impl_->editor_cache.find(canonical); it != runtime.impl_->editor_cache.end()) {
    it->second->document = std::move(loaded_doc);
    it->second->loaded_from_disk = true;
  }
}
#endif

} // namespace detail

IdeRuntime::IdeRuntime() : impl_(std::make_shared<Impl>()) {}

IdeRuntime::~IdeRuntime() = default;

std::shared_ptr<IdeRuntime> IdeRuntime::Create(IdeOptions options, std::optional<File> app_data_directory,
    std::optional<TaskScope> task_scope) {
  std::shared_ptr<IdeRuntime> runtime(new IdeRuntime());
  runtime->Initialize(std::move(options), std::move(app_data_directory), std::move(task_scope));
  return runtime;
}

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
std::shared_ptr<TestManager> IdeRuntime::Testing() const noexcept { return impl_->testing; }
std::shared_ptr<ProjectTemplateManager> IdeRuntime::ProjectTemplates() const noexcept { return impl_->project_templates; }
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

void IdeRuntime::Initialize(IdeOptions options, std::optional<File> app_data_directory,
    std::optional<TaskScope> task_scope) {
  impl_->options = std::move(options);
  impl_->capabilities = DetectHostCapabilities();
  impl_->app_task_scope = task_scope;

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

  impl_->vfs = std::make_shared<VfsRegistry>();
  impl_->workspace = std::make_shared<WorkspaceService>(impl_->vfs, task_scope);
  impl_->documents = std::make_shared<DocumentManager>(impl_->vfs, impl_->options.large_file_policy);
  impl_->commands = std::make_shared<CommandRegistry>();
  impl_->panels = std::make_shared<PanelRegistry>();
  impl_->document_views = std::make_shared<DocumentViewRegistry>();
  impl_->menus = std::make_shared<MenuRegistry>();
  impl_->workbench = std::make_shared<WorkbenchController>(impl_->panels);
  impl_->paths = std::make_shared<PathIndex>();
  impl_->search = std::make_shared<TextSearchService>(impl_->vfs);
  impl_->syntaxes = std::make_shared<SyntaxRegistry>();
  impl_->git = std::make_shared<IdeGitService>(impl_->vfs, task_scope);
  if (impl_->options.ignored_directories) {
    impl_->workspace->SetIgnoredDirectories(*impl_->options.ignored_directories);
  }
  if (!impl_->options.fallback_git_author_name.empty() || !impl_->options.fallback_git_author_email.empty()) {
    impl_->git->SetFallbackIdentity(impl_->options.fallback_git_author_name, impl_->options.fallback_git_author_email);
  }
  impl_->settings = std::make_shared<SettingsRegistry>(impl_->state_store, task_scope);
  if (impl_->resources) {
    detail::SettingsInternal::AttachResources(*impl_->settings, impl_->resources);
  }
  impl_->themes = std::make_shared<IdeThemeRegistry>(impl_->options.default_theme_id);
  impl_->projects = std::make_shared<ProjectManager>(impl_->workspace, impl_->state_store, task_scope);
  impl_->languages = std::make_shared<LanguageManager>(impl_->workspace, impl_->documents, impl_->vfs,
      impl_->document_views, impl_->paths, task_scope);
  impl_->debug =
      std::make_shared<DebugManager>(impl_->workspace, impl_->documents, impl_->projects, impl_->state_store, task_scope);
  impl_->testing = std::make_shared<TestManager>(impl_->workspace, impl_->debug);
  impl_->project_templates = std::make_shared<ProjectTemplateManager>();

  std::weak_ptr<IdeRuntime> weak_rt = weak_from_this();
  detail::ProjectTemplateInternal::SetProvidersChangedCallback(
      *impl_->project_templates,
      [weak_cmds = std::weak_ptr<CommandRegistry>(impl_->commands)](bool has_providers) {
        if (auto cmds = weak_cmds.lock()) {
          cmds->SetContext("hasProjectTemplates", has_providers);
        }
      });

  impl_->plugins = std::make_shared<IdePluginManager>(PluginHostServices{
      .workspace = impl_->workspace,
      .projects = impl_->projects,
      .languages = impl_->languages,
      .debug = impl_->debug,
      .testing = impl_->testing,
      .project_templates = impl_->project_templates,
      .panels = impl_->panels,
      .document_views = impl_->document_views,
      .settings = impl_->settings,
      .workbench = impl_->workbench,
      .commands = impl_->commands,
      .open_document =
          [weak_rt](std::string uri, TextPosition pos) -> Task<bool> {
            if (auto rt = weak_rt.lock()) {
              co_return co_await rt->OpenFileAtPositionAsync(std::move(uri), pos);
            }
            co_return false;
          },
      .profile_directory = std::move(plugin_dir),
      .worker_executable = impl_->options.plugin_worker_executable_override,
      .bundled_plugins_directory = impl_->options.bundled_plugins_directory_override,
      .bundled_default_mode = impl_->options.bundled_plugin_execution_mode,
      .extension_point_namespace = impl_->options.plugin_extension_namespace,
      .task_scope = task_scope,
  });

  if (impl_->workbench) {
    detail::WorkbenchInternal::SetStatusTextResolver(
        *impl_->workbench,
        [weak_rt, resources = impl_->resources](const StringVariant& value) -> std::string {
          if (value == StringVariant{}) {
            return {};
          }
          try {
            const auto res = resources ? resources : UseService<Resources>();
            if (res) {
              if (auto rt = weak_rt.lock()) {
                if (const auto loc = ui::ResolveConfiguredLocale(rt.get())) {
                  ResourceConfiguration cfg = res->Configuration();
                  cfg.locale = *loc;
                  return res->GetString(value, cfg);
                }
              }
              return res->GetString(value);
            }
          } catch (...) {
          }
          return {};
        }
    );
  }

  impl_->commands->SetContext("isWeb", impl_->capabilities.is_web);
  impl_->commands->SetContext("isMobile", impl_->capabilities.is_mobile);
  impl_->commands->SetContext("hasLocalShell", impl_->capabilities.local_shell);
  impl_->commands->SetContext("hasLocalGit", impl_->capabilities.local_git);
  impl_->commands->SetContext("hasWorkspace", false);
  impl_->commands->SetContext("hasProjects", false);
  impl_->commands->SetContext("hasProjectTemplates", false);
  impl_->commands->SetContext("hasRunConfigs", false);
  impl_->commands->SetContext("hasActiveDocument", !impl_->documents->ActiveUri().empty());

  // Register built-in JetBrains (default), VS Code, Xcode, and Sublime Text keymap presets.
  detail::CommandInternal::RegisterBuiltinKeymapPresets(*impl_->commands);

  // Register core categorized & hierarchical built-in settings (plugins append via runtime->Settings()->Register()).
  {
    namespace sr = ::huxerui_ide::strings;
    auto& s = *impl_->settings;
    s.RegisterCategory({.id = "Appearance", .title = sr::setting_cat_appearance, .icon_id = "sun", .order = 10});
    s.RegisterCategory({.id = "Keymap", .title = sr::setting_cat_keymap, .icon_id = "keyboard", .order = 15});
    s.RegisterCategory({.id = "Editor", .title = sr::setting_cat_editor, .icon_id = "code", .order = 20});
    s.RegisterCategory({.id = "Diff Viewer", .title = sr::setting_cat_diff_viewer, .icon_id = "diff", .order = 30});
    s.RegisterCategory({.id = "Source Control", .title = sr::setting_cat_source_control, .icon_id = "git_branch", .order = 40});
    s.RegisterCategory({.id = "Workbench", .title = sr::setting_cat_workbench, .icon_id = "panel_left", .order = 50});
    s.RegisterCategory({.id = "Terminal", .title = sr::setting_cat_terminal, .icon_id = "terminal", .order = 60});
    s.RegisterCategory({.id = "Language", .title = sr::setting_cat_language, .icon_id = "sparkles", .order = 70});
    s.RegisterCategory({.id = "Debug", .title = sr::setting_cat_debug, .icon_id = "bug", .order = 80});
    s.RegisterCategory({.id = "Extensions", .title = sr::setting_cat_extensions, .icon_id = "extensions", .order = 900});

    s.Register(SettingDescriptor{
        .id = "appearance.language",
        .category = "Appearance",
        .subcategory = sr::setting_sub_interface,
        .title = sr::setting_appearance_language_title,
        .description = sr::setting_appearance_language_desc,
        .keywords = {"language", "locale", "i18n", "chinese", "english", "语言", "中文"},
        .kind = SettingKind::Enum,
        .default_value = std::string("auto"),
        .enum_options = {
            {.value = "auto", .label = sr::setting_appearance_language_auto},
            {.value = "en", .label = sr::setting_appearance_language_en},
            {.value = "zh-Hans", .label = sr::setting_appearance_language_zh},
        },
        .scope = SettingScope::Application,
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
          .title = sr::setting_keymap_preset_title,
          .description = sr::setting_keymap_preset_desc,
          .keywords = {"keymap", "shortcut", "hotkey", "jetbrains", "vscode", "xcode", "sublime", "快捷键"},
          .kind = SettingKind::Enum,
          .default_value = std::string("jetbrains"),
          .enum_options = std::move(km_opts),
          .scope = SettingScope::Application,
          .order = 1,
      });
    }
    s.Register(SettingDescriptor{
        .id = "editor.syntaxTheme",
        .category = "Editor",
        .subcategory = sr::setting_cat_appearance,
        .title = sr::setting_appearance_syntax_palette_title,
        .description = sr::setting_appearance_syntax_palette_desc,
        .keywords = {"syntax", "highlight", "auto", "geist", "github", "everforest", "color"},
        .kind = SettingKind::Enum,
        .default_value = std::string("auto"),
        .enum_options = {
            {.value = "auto", .label = sr::setting_appearance_syntax_palette_auto},
            {.value = "geist", .label = "Geist Studio"},
            {.value = "github", .label = "GitHub Modern"},
            {.value = "everforest", .label = "Everforest"},
        },
        .order = 5,
    });
    s.Register(SettingDescriptor{
        .id = "editor.fontSize",
        .category = "Editor",
        .subcategory = sr::setting_sub_typography,
        .title = sr::setting_editor_font_size_title,
        .description = sr::setting_editor_font_size_desc,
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
        .subcategory = sr::setting_sub_typography,
        .title = sr::setting_editor_line_height_title,
        .description = sr::setting_editor_line_height_desc,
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
        .subcategory = sr::setting_sub_indentation,
        .title = sr::setting_editor_tab_size_title,
        .description = sr::setting_editor_tab_size_desc,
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
        .subcategory = sr::setting_sub_indentation,
        .title = sr::setting_editor_insert_spaces_title,
        .description = sr::setting_editor_insert_spaces_desc,
        .keywords = {"soft", "tabs", "indent"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 20,
    });
    s.Register(SettingDescriptor{
        .id = "editor.useEditorConfig",
        .category = "Editor",
        .subcategory = sr::setting_sub_indentation,
        .title = sr::setting_editor_use_editorconfig_title,
        .description = sr::setting_editor_use_editorconfig_desc,
        .keywords = {"editorconfig", "indent", "tab", "spaces", "newline", "whitespace", "缩进"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .scope = SettingScope::Resource,
        .order = 30,
    });
    s.Register(SettingDescriptor{
        .id = "editor.wordWrap",
        .category = "Editor",
        .subcategory = sr::setting_sub_display,
        .title = sr::setting_editor_word_wrap_title,
        .description = sr::setting_editor_word_wrap_desc,
        .keywords = {"wrap", "softwrap"},
        .kind = SettingKind::Bool,
        .default_value = false,
        .order = 10,
    });
    s.Register(SettingDescriptor{
        .id = "editor.lineNumbers",
        .category = "Editor",
        .subcategory = sr::setting_sub_display,
        .title = sr::setting_editor_line_numbers_title,
        .description = sr::setting_editor_line_numbers_desc,
        .keywords = {"gutter", "numbers"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 20,
    });
    s.Register(SettingDescriptor{
        .id = "editor.renderWhitespace",
        .category = "Editor",
        .subcategory = sr::setting_sub_display,
        .title = sr::setting_editor_render_whitespace_title,
        .description = sr::setting_editor_render_whitespace_desc,
        .keywords = {"spaces", "tabs", "invisible"},
        .kind = SettingKind::Bool,
        .default_value = false,
        .order = 30,
    });
    s.Register(SettingDescriptor{
        .id = "editor.stickyGutter",
        .category = "Editor",
        .subcategory = sr::setting_sub_display,
        .title = sr::setting_editor_sticky_gutter_title,
        .description = sr::setting_editor_sticky_gutter_desc,
        .keywords = {"gutter", "scroll"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 40,
    });
    s.Register(SettingDescriptor{
        .id = "editor.rainbowBrackets",
        .category = "Editor",
        .subcategory = sr::setting_sub_display,
        .title = sr::setting_editor_rainbow_brackets_title,
        .description = sr::setting_editor_rainbow_brackets_desc,
        .keywords = {"rainbow", "brackets", "pairs", "delimiters"},
        .kind = SettingKind::Bool,
        .default_value = false,
        .order = 50,
    });
    s.Register(SettingDescriptor{
        .id = "editor.gitGutter",
        .category = "Editor",
        .subcategory = sr::setting_sub_display,
        .title = sr::setting_editor_git_gutter_title,
        .description = sr::setting_editor_git_gutter_desc,
        .keywords = {"git", "gutter", "diff", "changes", "hunk"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 60,
    });
    s.Register(SettingDescriptor{
        .id = "files.autoSave",
        .category = "Editor",
        .subcategory = sr::setting_sub_saving,
        .title = sr::setting_files_auto_save_title,
        .description = sr::setting_files_auto_save_desc,
        .keywords = {"autosave", "save", "files", "delay", "focus", "window", "自动保存", "保存"},
        .kind = SettingKind::Enum,
        .default_value = std::string("off"),
        .enum_options = {
            {.value = "off", .label = sr::setting_files_auto_save_off},
            {.value = "afterDelay", .label = sr::setting_files_auto_save_after_delay},
            {.value = "onFocusChange", .label = sr::setting_files_auto_save_on_focus_change},
            {.value = "onWindowChange", .label = sr::setting_files_auto_save_on_window_change},
        },
        .order = 10,
    });
    s.Register(SettingDescriptor{
        .id = "files.autoSaveDelay",
        .category = "Editor",
        .subcategory = sr::setting_sub_saving,
        .title = sr::setting_files_auto_save_delay_title,
        .description = sr::setting_files_auto_save_delay_desc,
        .keywords = {"autosave", "delay", "debounce", "save", "延迟", "自动保存"},
        .kind = SettingKind::Int,
        .default_value = std::int64_t{1000},
        .min_value = 200.0,
        .max_value = 30000.0,
        .step = 100.0,
        .unit = "ms",
        .order = 20,
    });
    s.Register(SettingDescriptor{
        .id = "editor.formatOnSave",
        .category = "Editor",
        .subcategory = sr::setting_sub_saving,
        .title = sr::setting_editor_format_on_save_title,
        .description = sr::setting_editor_format_on_save_desc,
        .keywords = {"format", "save", "lsp", "formatter", "格式化", "保存"},
        .kind = SettingKind::Bool,
        .default_value = false,
        .order = 30,
    });
    s.Register(SettingDescriptor{
        .id = "files.trimTrailingWhitespace",
        .category = "Editor",
        .subcategory = sr::setting_sub_saving,
        .title = sr::setting_files_trim_trailing_ws_title,
        .description = sr::setting_files_trim_trailing_ws_desc,
        .keywords = {"trim", "whitespace", "spaces", "save", "空白", "行尾"},
        .kind = SettingKind::Bool,
        .default_value = false,
        .order = 40,
    });
    s.Register(SettingDescriptor{
        .id = "files.insertFinalNewline",
        .category = "Editor",
        .subcategory = sr::setting_sub_saving,
        .title = sr::setting_files_insert_final_newline_title,
        .description = sr::setting_files_insert_final_newline_desc,
        .keywords = {"newline", "eof", "eol", "save", "换行"},
        .kind = SettingKind::Bool,
        .default_value = false,
        .order = 50,
    });
    s.Register(SettingDescriptor{
        .id = "diff.defaultViewMode",
        .category = "Diff Viewer",
        .subcategory = sr::setting_sub_layout,
        .title = sr::setting_diff_default_view_mode_title,
        .description = sr::setting_diff_default_view_mode_desc,
        .keywords = {"side", "unified", "inline"},
        .kind = SettingKind::Enum,
        .default_value = std::string("side-by-side"),
        .enum_options = {
            {.value = "side-by-side", .label = sr::setting_diff_default_view_mode_sbs},
            {.value = "unified", .label = sr::setting_diff_default_view_mode_unified},
        },
        .order = 10,
    });
    s.Register(SettingDescriptor{
        .id = "diff.alignmentMode",
        .category = "Diff Viewer",
        .subcategory = sr::setting_sub_layout,
        .title = sr::setting_diff_alignment_mode_title,
        .description = sr::setting_diff_alignment_mode_desc,
        .keywords = {"align", "spacers", "jetbrains", "bezier"},
        .kind = SettingKind::Enum,
        .default_value = std::string("aligned"),
        .enum_options = {
            {.value = "aligned", .label = sr::setting_diff_alignment_mode_aligned},
            {.value = "bezier", .label = sr::setting_diff_alignment_mode_bezier},
        },
        .order = 20,
    });
    s.Register(SettingDescriptor{
        .id = "diff.collapseUnchanged",
        .category = "Diff Viewer",
        .subcategory = sr::setting_sub_layout,
        .title = sr::setting_diff_collapse_unchanged_title,
        .description = sr::setting_diff_collapse_unchanged_desc,
        .keywords = {"fold", "context", "unchanged"},
        .kind = SettingKind::Bool,
        .default_value = false,
        .order = 30,
    });
    s.Register(SettingDescriptor{
        .id = "diff.whitespace",
        .category = "Diff Viewer",
        .subcategory = sr::setting_sub_comparison,
        .title = sr::setting_diff_whitespace_title,
        .description = sr::setting_diff_whitespace_desc,
        .keywords = {"trim", "spaces", "ignore"},
        .kind = SettingKind::Enum,
        .default_value = std::string("exact"),
        .enum_options = {
            {.value = "exact", .label = sr::setting_diff_whitespace_exact},
            {.value = "trim", .label = sr::setting_diff_whitespace_trim},
            {.value = "ignore-all", .label = sr::setting_diff_whitespace_ignore_all},
        },
        .order = 10,
    });
    s.Register(SettingDescriptor{
        .id = "diff.inlineWordDiff",
        .category = "Diff Viewer",
        .subcategory = sr::setting_sub_comparison,
        .title = sr::setting_diff_inline_word_diff_title,
        .description = sr::setting_diff_inline_word_diff_desc,
        .keywords = {"word", "inline", "highlight"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 20,
    });
    s.Register(SettingDescriptor{
        .id = "diff.syncScroll",
        .category = "Diff Viewer",
        .subcategory = sr::setting_sub_comparison,
        .title = sr::setting_diff_sync_scroll_title,
        .description = sr::setting_diff_sync_scroll_desc,
        .keywords = {"scroll", "sync"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 30,
    });
    s.Register(SettingDescriptor{
        .id = "git.defaultTreeView",
        .category = "Source Control",
        .subcategory = sr::setting_sub_view,
        .title = sr::setting_git_default_tree_view_title,
        .description = sr::setting_git_default_tree_view_desc,
        .keywords = {"tree", "list", "folder", "git"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 10,
    });
    s.Register(SettingDescriptor{
        .id = "git.autoStageOnCommit",
        .category = "Source Control",
        .subcategory = sr::setting_sub_commit,
        .title = sr::setting_git_auto_stage_title,
        .description = sr::setting_git_auto_stage_desc,
        .keywords = {"stage", "commit", "git"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 20,
    });
    s.Register(SettingDescriptor{
        .id = "git.pullMode",
        .category = "Source Control",
        .subcategory = sr::setting_sub_sync,
        .title = sr::setting_git_pull_mode_title,
        .description = sr::setting_git_pull_mode_desc,
        .keywords = {"git", "pull", "merge", "rebase", "ff", "fast-forward", "sync", "拉取", "变基"},
        .kind = SettingKind::Enum,
        .default_value = std::string("merge"),
        .enum_options = {
            {.value = "merge", .label = sr::setting_git_pull_mode_merge},
            {.value = "rebase", .label = sr::setting_git_pull_mode_rebase},
            {.value = "ffOnly", .label = sr::setting_git_pull_mode_ff_only},
        },
        .order = 30,
    });
    s.Register(SettingDescriptor{
        .id = "workbench.showBreadcrumbs",
        .category = "Workbench",
        .subcategory = sr::setting_sub_interface,
        .title = sr::setting_workbench_breadcrumbs_title,
        .description = sr::setting_workbench_breadcrumbs_desc,
        .keywords = {"path", "bar", "navigation"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 10,
    });
    s.Register(SettingDescriptor{
        .id = "explorer.dimIgnoredFiles",
        .category = "Workbench",
        .subcategory = sr::panel_explorer,
        .title = sr::setting_explorer_dim_ignored_title,
        .description = sr::setting_explorer_dim_ignored_desc,
        .keywords = {"explorer", "git", "gitignore", "ignored", "dim", "fade", "忽略"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 15,
    });
    s.Register(SettingDescriptor{
        .id = "terminal.fontSize",
        .category = "Terminal",
        .subcategory = sr::setting_sub_typography,
        .title = sr::setting_terminal_font_size_title,
        .description = sr::setting_terminal_font_size_desc,
        .keywords = {"terminal", "font", "size", "monospace", "终端", "字体"},
        .kind = SettingKind::Float,
        .default_value = 12.5,
        .min_value = 9.0,
        .max_value = 24.0,
        .step = 0.5,
        .unit = "px",
        .order = 10,
    });
    s.Register(SettingDescriptor{
        .id = "terminal.defaultShell",
        .category = "Terminal",
        .subcategory = sr::setting_sub_general,
        .title = sr::setting_terminal_default_shell_title,
        .description = sr::setting_terminal_default_shell_desc,
        .keywords = {"terminal", "shell", "zsh", "bash", "fish", "pwsh", "cmd", "终端"},
        .kind = SettingKind::String,
        .default_value = std::string{},
        .scope = SettingScope::Application,
        .order = 20,
    });
    s.Register(SettingDescriptor{
        .id = "terminal.scrollbackLines",
        .category = "Terminal",
        .subcategory = sr::setting_sub_general,
        .title = sr::setting_terminal_scrollback_title,
        .description = sr::setting_terminal_scrollback_desc,
        .keywords = {"terminal", "scrollback", "history", "buffer", "lines", "终端", "历史"},
        .kind = SettingKind::Int,
        .default_value = std::int64_t{10000},
        .min_value = 500.0,
        .max_value = 100000.0,
        .step = 1000.0,
        .order = 30,
    });
    s.Register(SettingDescriptor{
        .id = "workbench.autoRestoreSession",
        .category = "Workbench",
        .subcategory = sr::setting_sub_interface,
        .title = sr::setting_workbench_restore_session_title,
        .description = sr::setting_workbench_restore_session_desc,
        .keywords = {"session", "tabs", "startup"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 20,
    });
    s.Register(SettingDescriptor{
        .id = "language.semanticHighlighting.enabled",
        .category = "Language",
        .subcategory = sr::setting_sub_editor_intelligence,
        .title = sr::setting_language_semantic_hl_title,
        .description = sr::setting_language_semantic_hl_desc,
        .keywords = {"semantic", "highlighting", "tokens", "lsp", "syntax"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 5,
    });
    s.Register(SettingDescriptor{
        .id = "language.inlayHints.enabled",
        .category = "Language",
        .subcategory = sr::setting_sub_editor_intelligence,
        .title = sr::setting_language_inlay_hints_title,
        .description = sr::setting_language_inlay_hints_desc,
        .keywords = {"inlay", "hints", "lsp", "types", "parameters"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 10,
    });
    s.Register(SettingDescriptor{
        .id = "debug.buildBeforeLaunch",
        .category = "Debug",
        .title = sr::setting_debug_build_before_launch_title,
        .description = sr::setting_debug_build_before_launch_desc,
        .keywords = {"debug", "build", "launch", "dap"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 10,
    });
    s.Register(SettingDescriptor{
        .id = "debug.openPanelOnStart",
        .category = "Debug",
        .title = sr::setting_debug_open_panel_title,
        .description = sr::setting_debug_open_panel_desc,
        .keywords = {"debug", "panel", "auto", "open"},
        .kind = SettingKind::Bool,
        .default_value = true,
        .order = 20,
    });
    s.Register(SettingDescriptor{
        .id = "debug.hoverEvaluate",
        .category = "Debug",
        .title = sr::setting_debug_hover_evaluate_title,
        .description = sr::setting_debug_hover_evaluate_desc,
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
          .subcategory = ::huxerui_ide::strings::setting_sub_theme,
          .title = ::huxerui_ide::strings::setting_appearance_theme_title,
          .description = ::huxerui_ide::strings::setting_appearance_theme_desc,
          .keywords = std::move(keywords),
          .kind = SettingKind::Enum,
          .default_value = default_id,
          .enum_options = std::move(opts),
          .scope = SettingScope::Application,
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
                .title = StringVariant::Format(::huxerui_ide::strings::cmd_color_theme_fmt, t.label),
                .category = ::huxerui_ide::strings::cat_appearance,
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
        } else if (id == "files.autoSave") {
          if (const auto* mode = std::get_if<std::string>(&value); mode && *mode == "off") {
            std::lock_guard lock(impl->runtime_mutex);
            impl->autosave_generations.clear();
          }
        }
      });

  // Provide live in-memory editor text to LanguageManager when opening/restarting servers or applying edits.
  std::weak_ptr<IdeRuntime> weak_rt_for_lang = weak_from_this();
  detail::LanguageInternal::SetLiveTextReader(
      *impl_->languages,
      [weak_rt_for_lang](std::string_view uri) -> std::optional<std::string> {
        if (auto rt = weak_rt_for_lang.lock()) {
          return detail::RuntimeInternal::ReadLiveEditorText(*rt, uri);
        }
        return std::nullopt;
      }
  );
  impl_->commands->SetContext("canUndoWorkspaceEdit", false);
  detail::LanguageInternal::SetWorkspaceEditUndoChangedCallback(
      *impl_->languages,
      [weak_impl](bool can_undo) {
        if (auto impl = weak_impl.lock(); impl && impl->commands) {
          impl->commands->SetContext("canUndoWorkspaceEdit", can_undo);
        }
      }
  );

  detail::DebugInternal::SetSourceNavigator(*impl_->debug, [weak_rt_for_lang](std::string uri, TextPosition position) {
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
  detail::DebugInternal::SetDiagnosticLogger(
      *impl_->debug,
      [weak_impl](std::string_view source, std::string message, bool is_error) {
        if (auto impl = weak_impl.lock(); impl && impl->workbench) {
          impl->workbench->AppendOutput(std::string(source), std::move(message), is_error);
        }
      }
  );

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
  detail::DocumentInternal::SetUriChangedObserver(
      *impl_->documents,
      [weak_impl](std::string_view old_uri, std::string_view new_uri) {
        if (auto impl = weak_impl.lock(); impl && impl->workbench) {
          detail::WorkbenchInternal::OnDocumentUriChanged(*impl->workbench, old_uri, new_uri);
        }
      }
  );
  impl_->commands->SetContext("hasMultipleEditorGroups", false);

  // Automatically maintain `hasActiveDocument`, sync multi-group editor layout, clean up caches on DidClose,
  // drive debounced/focus auto-save, and forward lifecycle events to LanguageManager and DebugManager.
  std::weak_ptr<IdeRuntime> weak_rt_for_bus = weak_from_this();
  impl_->doc_bus_subscription = impl_->documents->EventBus().Subscribe([weak_impl, weak_rt_for_bus](const DocumentEvent& evt) {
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
      const std::string canonical = NormalizeUri(evt.uri);
      std::string prev_uri;
      {
        std::lock_guard lock(impl->runtime_mutex);
        prev_uri = std::move(impl->last_active_uri_for_autosave);
        impl->last_active_uri_for_autosave = canonical;
      }
      if (impl->workbench) {
        detail::WorkbenchInternal::OnDocumentActivated(*impl->workbench, evt.uri);
      }
      impl->commands->SetContext("hasActiveDocument", !impl->documents->ActiveUri().empty());
      if (!prev_uri.empty() && prev_uri != canonical && impl->app_task_scope &&
          impl->settings->GetString("files.autoSave", "off") == "onFocusChange") {
        if (const auto prev_doc = impl->documents->Find(prev_uri);
            prev_doc && prev_doc->IsDirty() && !prev_doc->is_read_only && !prev_doc->is_synthetic &&
            !prev_doc->is_untitled && !prev_doc->is_large_file) {
          if (auto rt = weak_rt_for_bus.lock()) {
            impl->app_task_scope->Launch([rt, prev_uri]() -> Task<void> {
              (void)co_await rt->SaveDocumentAsync(prev_uri, SaveDocumentOptions{
                  .is_auto_save = true,
                  .run_save_actions = false,
                  .refresh_git = true,
              });
            });
          }
        }
      }
    } else if (evt.kind == DocumentEventKind::DidChange) {
      const std::string canonical = NormalizeUri(evt.uri);
      if (evt.origin_view_id.empty()) {
#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
        // Keep cached CodeEditor documents synchronized for unmounted background tabs when a file
        // reloads from disk or receives external range edits (WorkspaceEdit, SaveAll cleanup, Undo).
        std::optional<std::string> latest_text;
        if (evt.changes.size() == 1 && !evt.changes[0].range.has_value()) {
          latest_text = evt.changes[0].text;
        } else if (auto doc_now = impl->documents ? impl->documents->Find(canonical) : nullptr;
                   doc_now && !doc_now->is_large_file) {
          latest_text = doc_now->text;
        }
        if (latest_text) {
          const std::string& raw = *latest_text;
          std::lock_guard lock(impl->runtime_mutex);
          if (const auto it = impl->editor_cache.find(canonical);
              it != impl->editor_cache.end() && it->second && it->second->primary_pane_id.empty()) {
            ce::Document reloaded = (!raw.empty() && !detail::IsValidUtf8(raw))
                                        ? ce::Document(detail::SanitizeUtf8Lossy(raw))
                                        : ce::Document(raw);
            it->second->document = std::move(reloaded);
            it->second->loaded_from_disk = true;
          }
        }
#endif
      }
      if (impl->app_task_scope && impl->settings->GetString("files.autoSave", "off") == "afterDelay") {
        const auto doc_now = impl->documents ? impl->documents->Find(canonical) : nullptr;
        bool in_flight = false;
        std::uint64_t gen = 0;
        {
          std::lock_guard lock(impl->runtime_mutex);
          in_flight = impl->in_flight_saves.contains(canonical);
          if (!in_flight && doc_now && doc_now->IsDirty() && !doc_now->is_read_only && !doc_now->is_synthetic &&
              !doc_now->is_untitled && !doc_now->is_large_file) {
            gen = ++impl->autosave_generations[canonical];
          }
        }
        if (gen > 0) {
          const std::int64_t delay_ms =
              std::clamp<std::int64_t>(impl->settings->GetInt("files.autoSaveDelay", 1000), 200, 30000);
          impl->app_task_scope->Launch([weak_rt_for_bus, canonical, gen, delay_ms]() -> Task<void> {
            co_await Delay(std::chrono::milliseconds{delay_ms});
            auto rt = weak_rt_for_bus.lock();
            if (!rt) {
              co_return;
            }
            {
              std::lock_guard lock(rt->impl_->runtime_mutex);
              const auto it = rt->impl_->autosave_generations.find(canonical);
              if (it == rt->impl_->autosave_generations.end() || it->second != gen) {
                co_return;
              }
            }
            if (rt->Settings()->GetString("files.autoSave", "off") != "afterDelay") {
              co_return;
            }
            const auto d = rt->Documents()->Find(canonical);
            if (!d || !d->IsDirty() || d->is_read_only || d->is_synthetic || d->is_untitled || d->is_large_file) {
              co_return;
            }
            auto res = co_await rt->SaveDocumentAsync(canonical, SaveDocumentOptions{
                .is_auto_save = true,
                .run_save_actions = false,
                .refresh_git = true,
            });
            if (!res.Succeeded()) {
              rt->Workbench()->AppendOutput(
                  "AutoSave", "Auto-save failed for " + d->display_name + ": " + res.Error().message, true);
            }
          });
        }
      }
    } else if (evt.kind == DocumentEventKind::DidSave) {
      const std::string canonical = NormalizeUri(evt.uri);
      std::lock_guard lock(impl->runtime_mutex);
      impl->autosave_generations.erase(canonical);
    } else if (evt.kind == DocumentEventKind::DidClose) {
      const std::string canonical = NormalizeUri(evt.uri);
      if (impl->workbench) {
        detail::WorkbenchInternal::OnDocumentClosed(*impl->workbench, canonical);
      }
      {
        std::lock_guard lock(impl->runtime_mutex);
        impl->diff_sessions.erase(canonical);
        impl->pending_navigation.erase(canonical);
        impl->autosave_generations.erase(canonical);
        if (impl->last_active_uri_for_autosave == canonical) {
          impl->last_active_uri_for_autosave.clear();
        }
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
      detail::LanguageInternal::HandleDocumentEvent(*impl->languages, evt);
    }
    if (impl->debug) {
      detail::DebugInternal::HandleDocumentEvent(*impl->debug, evt);
    }
  });

  // Propagate synchronized project compile/toolchain environments into LanguageManager.
  impl_->project_envs_subscription = impl_->projects->SubscribeLanguageEnvsChanged(
      [weak_impl](std::vector<sdk::LanguageWorkspaceEnv> envs) {
        if (auto impl = weak_impl.lock(); impl && impl->languages) {
          detail::LanguageInternal::UpdateWorkspaceEnvs(*impl->languages, std::move(envs));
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
    const bool has_run_configs = has_projects || !snap.run_configs.empty();
    std::string active_build_task_id;
    std::string primary_clean_task_id;
    std::vector<sdk::ProjectTask> active_tasks;
    if (active_proj) {
      active_tasks = active_proj->tasks;
      for (const auto& rc : snap.run_configs) {
        if (rc.id == snap.active_run_config_id && rc.ProjectKey() == snap.active_project_key) {
          active_build_task_id = std::string(rc.EffectiveBuildTaskId());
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
    impl->commands->SetContext("hasRunConfigs", has_run_configs);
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
                self->Workbench()->SetStatusMessage(::huxerui_ide::strings::msg_local_build_unavailable, true);
                return;
              }
              self->Workbench()->ShowPanel("ide.build", false);
              self->impl_->app_task_scope->Launch([self, project_key, task_id, task_name]() -> Task<void> {
                auto res = co_await self->Projects()->RunTaskAsync(project_key, task_id);
                if (!res.Succeeded()) {
                  self->Workbench()->SetStatusMessage(
                      StringVariant::Format(::huxerui_ide::strings::msg_task_failed_fmt, task_name, res.Error().message),
                      true);
                } else if (res.Value() == 0) {
                  self->Workbench()->SetStatusMessage(
                      StringVariant::Format(::huxerui_ide::strings::msg_task_succeeded_fmt, task_name), false);
                } else {
                  self->Workbench()->SetStatusMessage(
                      StringVariant::Format(::huxerui_ide::strings::msg_task_exit_fmt, task_name, res.Value()), true);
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
              .label = ::huxerui_ide::strings::cmd_more_project_tasks,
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

  // Watch workspace files so external edits flag projects as needing Sync, reload workspace settings
  // and .editorconfig, auto-reload clean open editors, and detect external conflicts on dirty/deleted tabs.
  impl_->project_watch_subscription = impl_->workspace->SubscribeFileChanges(
      [weak_impl, weak_rt_for_projects](const std::vector<WorkspaceFileChange>& changes) {
        auto impl = weak_impl.lock();
        if (!impl) {
          return;
        }
        const std::string ws_settings_uri =
            impl->settings ? detail::SettingsInternal::WorkspaceSettingsUri(*impl->settings) : std::string{};
        bool reload_ws_settings = false;
        bool bump_editorconfig = false;
        std::vector<std::string> reload_uris;
        std::vector<std::string> check_ext_uris;

        auto push_unique = [](std::vector<std::string>& list, const std::string& uri) {
          if (std::find(list.begin(), list.end(), uri) == list.end()) {
            list.push_back(uri);
          }
        };
        auto is_in_flight_save = [&](const std::string& uri) {
          std::lock_guard lock(impl->runtime_mutex);
          return impl->in_flight_saves.contains(uri);
        };
        auto is_editorconfig_uri = [](std::string_view norm_uri) {
          const std::size_t slash = norm_uri.rfind('/');
          const std::string_view base =
              slash == std::string_view::npos ? norm_uri : norm_uri.substr(slash + 1U);
          return base == ".editorconfig";
        };
        auto consider_open_doc = [&](const std::shared_ptr<DocumentModel>& doc, bool deleted_hint) {
          if (!doc || !doc->file || doc->is_synthetic || doc->is_untitled || doc->is_large_file) {
            return;
          }
          if (is_in_flight_save(doc->uri)) {
            return;
          }
          if (deleted_hint || doc->IsDirty()) {
            push_unique(check_ext_uris, doc->uri);
          } else {
            push_unique(reload_uris, doc->uri);
          }
        };

        for (const auto& ch : changes) {
          if (impl->projects) {
            detail::ProjectInternal::HandleWorkspaceFileChange(*impl->projects, ch.uri);
          }
          const std::string norm_ch = NormalizeUri(ch.uri);
          if (!ws_settings_uri.empty() && (ch.kind == "rescan" || norm_ch == ws_settings_uri)) {
            reload_ws_settings = true;
          }
          if (ch.kind == "rescan" || is_editorconfig_uri(norm_ch)) {
            bump_editorconfig = true;
          }
          if (!impl->documents) {
            continue;
          }
          if (ch.kind == "rescan") {
            for (const auto& doc : impl->documents->OpenDocuments()) {
              consider_open_doc(doc, false);
            }
          } else if (ch.kind == "removed" || ch.kind == "deleted") {
            consider_open_doc(impl->documents->Find(norm_ch), true);
          } else if (ch.kind == "modified" || ch.kind == "created" || ch.kind == "renamed") {
            consider_open_doc(impl->documents->Find(norm_ch), false);
          }
        }

        if (bump_editorconfig) {
          impl->editorconfig_revision.Set(impl->editorconfig_revision.Get() + 1U);
        }
        if (reload_ws_settings && impl->app_task_scope && impl->settings) {
          auto settings = impl->settings;
          impl->app_task_scope->Launch([settings]() -> Task<void> {
            co_await detail::SettingsInternal::ReloadWorkspaceSettingsAsync(*settings);
          });
        }
        if (!reload_uris.empty() && impl->app_task_scope && impl->documents) {
          auto docs = impl->documents;
          impl->app_task_scope->Launch([docs, uris = std::move(reload_uris)]() -> Task<void> {
            for (const auto& uri : uris) {
              auto res = co_await docs->ReloadFromDiskAsync(uri, false);
              if (!res.Succeeded() && res.Error().code == IoErrorCode::NotFound) {
                detail::DocumentInternal::SetExternalChangeState(*docs, uri, true, true);
              } else if (res.Succeeded()) {
                detail::DocumentInternal::SetExternalChangeState(*docs, uri, false, false);
              }
            }
          });
        }
        if (!check_ext_uris.empty() && impl->app_task_scope) {
          impl->app_task_scope->Launch(
              [weak_rt = weak_rt_for_projects, uris = std::move(check_ext_uris)]() -> Task<void> {
                auto rt = weak_rt.lock();
                if (!rt || !rt->Documents()) {
                  co_return;
                }
                for (const auto& uri : uris) {
                  auto doc = rt->Documents()->Find(uri);
                  if (!doc || !doc->file || doc->is_synthetic || doc->is_untitled || doc->is_large_file) {
                    continue;
                  }
                  {
                    std::lock_guard lock(rt->impl_->runtime_mutex);
                    if (rt->impl_->in_flight_saves.contains(uri)) {
                      continue;
                    }
                  }
                  auto stat = co_await doc->file->StatAsync();
                  if (!stat.Succeeded()) {
                    if (stat.Error().code == IoErrorCode::NotFound) {
                      detail::DocumentInternal::SetExternalChangeState(*rt->Documents(), uri, true, true);
                    }
                    continue;
                  }
                  doc = rt->Documents()->Find(uri);
                  if (!doc || !doc->file) {
                    continue;
                  }
                  if (!doc->IsDirty()) {
                    if (doc->external_deleted || doc->has_external_change) {
                      detail::DocumentInternal::SetExternalChangeState(*rt->Documents(), uri, false, false);
                    }
                    continue;
                  }
                  auto read = co_await doc->file->ReadTextAsync();
                  if (!read.Succeeded()) {
                    if (read.Error().code == IoErrorCode::NotFound) {
                      detail::DocumentInternal::SetExternalChangeState(*rt->Documents(), uri, true, true);
                    }
                    continue;
                  }
                  doc = rt->Documents()->Find(uri);
                  if (!doc || !doc->IsDirty()) {
                    continue;
                  }
                  {
                    std::lock_guard lock(rt->impl_->runtime_mutex);
                    if (rt->impl_->in_flight_saves.contains(uri)) {
                      continue;
                    }
                  }
                  if (detail::DocumentInternal::MatchesLastKnownDiskText(*rt->Documents(), uri, read.Value())) {
                    continue;
                  }
                  const auto live = detail::RuntimeInternal::ReadLiveEditorText(*rt, uri);
                  const std::string& current_text = live ? *live : doc->text;
                  if (read.Value() != current_text) {
                    detail::DocumentInternal::SetExternalChangeState(*rt->Documents(), uri, true, false);
                  } else {
                    detail::DocumentInternal::SetExternalChangeState(*rt->Documents(), uri, false, false);
                  }
                }
              }
          );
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

  if (!task_scope) {
    return;
  }

  TaskScope scope = *task_scope;
  if (impl_->state_store) {
    auto settings = impl_->settings;
    auto debug = impl_->debug;
    auto projects = impl_->projects;
    auto workspace = impl_->workspace;
    auto plugins = impl_->plugins;
    auto workbench = impl_->workbench;
    auto languages = impl_->languages;
    auto state_store = impl_->state_store;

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

    scope.Launch([weak_impl, settings, commands, debug, projects, workspace, plugins, workbench, languages, state_store]() -> Task<void> {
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
      if (workspace->Snapshot().active_folder_uri.empty()) {
        if (debug->Snapshot().status == DebugSessionStatus::Idle && debug->AllBreakpoints().empty()) {
          co_await detail::DebugInternal::ResetAndRestoreForWorkspaceAsync(*debug);
        }
        if (projects->RunConfigurations().empty()) {
          co_await projects->ReloadRunConfigsAsync();
        }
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
  namespace s = ::huxerui_ide::strings;
  std::weak_ptr<IdeRuntime> weak_self = weak_from_this();

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.file.newProject",
          .title = s::cmd_new_project,
          .category = s::cat_file,
          .when = "hasProjectTemplates",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          detail::RuntimeInternal::RequestOpenNewProjectWizard(*self);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.file.newDraft",
          .title = s::cmd_new_draft,
          .category = s::cat_file,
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
          .title = s::cmd_save,
          .category = s::cat_file,
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::S, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (const std::string uri = self->Documents()->ActiveUri(); !uri.empty()) {
            detail::RuntimeInternal::RequestSaveDocumentInteractive(*self, uri);
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.file.close",
          .title = s::cmd_close_active_tab,
          .category = s::cat_file,
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::W, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          detail::RuntimeInternal::RequestCloseTab(*self, self->Workbench()->ActiveEditorTabId());
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.quickOpen",
          .title = s::cmd_quick_open_file,
          .category = s::cat_navigation,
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
          .title = s::cmd_show_command_palette,
          .category = s::cat_view,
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
          .title = s::cmd_toggle_left_zone,
          .category = s::cat_view,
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
          .title = s::cmd_toggle_right_zone,
          .category = s::cat_view,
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
          .title = s::cmd_toggle_bottom_zone,
          .category = s::cat_view,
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
          .title = s::cmd_toggle_theme,
          .category = s::cat_view,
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
          .title = s::cmd_toggle_word_wrap,
          .category = s::cat_view,
          .default_shortcut = KeyChord{Key::Z, KeyModifiers{.alt = true}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          const bool next = !self->Settings()->GetBool("editor.wordWrap", false);
          (void)self->Settings()->Set("editor.wordWrap", next);
          self->Workbench()->SetStatusMessage(next ? s::msg_word_wrap_on : s::msg_word_wrap_off, false);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.edit.find",
          .title = s::cmd_find_in_file,
          .category = s::cat_edit,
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
          .title = s::cmd_replace_in_file,
          .category = s::cat_edit,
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
          .id = "ide.edit.findNext",
          .title = s::cmd_find_next,
          .category = s::cat_edit,
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::F3, {}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (const auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*self); hooks && hooks->find_next) {
            hooks->find_next();
          } else {
            self->Workbench()->SetFindBarVisible(true, false);
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.edit.findPrevious",
          .title = s::cmd_find_previous,
          .category = s::cat_edit,
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::F3, KeyModifiers{.shift = true}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (const auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*self); hooks && hooks->find_previous) {
            hooks->find_previous();
          } else {
            self->Workbench()->SetFindBarVisible(true, false);
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.edit.gotoLine",
          .title = s::cmd_goto_line,
          .category = s::cat_navigation,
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
          .title = s::cmd_nav_back,
          .category = s::cat_navigation,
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
          .title = s::cmd_nav_forward,
          .category = s::cat_navigation,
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
          .title = s::cmd_goto_symbol,
          .category = s::cat_navigation,
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::O, CommandRegistry::PrimaryModifier(true)},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          const auto cur = self->Workbench()->ActiveSymbolPickerMode();
          self->Workbench()->SetSymbolPickerMode(
              cur == SymbolPickerMode::Document ? SymbolPickerMode::Hidden : SymbolPickerMode::Document);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.nav.workspaceSymbols",
          .title = s::cmd_workspace_symbols,
          .category = s::cat_navigation,
          .default_shortcut = KeyChord{Key::T, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          const auto cur = self->Workbench()->ActiveSymbolPickerMode();
          self->Workbench()->SetSymbolPickerMode(
              cur == SymbolPickerMode::Workspace ? SymbolPickerMode::Hidden : SymbolPickerMode::Workspace);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.file.openRecent",
          .title = s::cmd_open_recent,
          .category = s::cat_file,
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
          .title = s::cmd_git_next_change,
          .category = s::cat_git,
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::F5, KeyModifiers{.alt = true}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*self);
              hooks && hooks->next_git_hunk && hooks->next_git_hunk()) {
            return;
          }
          self->Workbench()->SetStatusMessage(s::msg_git_no_changes, false);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.git.prevChange",
          .title = s::cmd_git_prev_change,
          .category = s::cat_git,
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::F5, KeyModifiers{.shift = true, .alt = true}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*self);
              hooks && hooks->prev_git_hunk && hooks->prev_git_hunk()) {
            return;
          }
          self->Workbench()->SetStatusMessage(s::msg_git_no_changes, false);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.git.revertHunk",
          .title = s::cmd_git_revert_hunk,
          .category = s::cat_git,
          .when = "hasActiveDocument",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*self);
              hooks && hooks->revert_git_hunk && hooks->revert_git_hunk()) {
            self->Workbench()->SetStatusMessage(s::msg_git_hunk_reverted, false);
            return;
          }
          self->Workbench()->SetStatusMessage(s::msg_git_no_hunk_at_cursor, false);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.git.toggleInlineDiff",
          .title = s::cmd_git_toggle_inline_diff,
          .category = s::cat_git,
          .when = "hasActiveDocument",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*self);
              hooks && hooks->toggle_inline_git_diff && hooks->toggle_inline_git_diff()) {
            return;
          }
          self->Workbench()->SetStatusMessage(s::msg_git_inline_unavailable, false);
        }
      }
  );

  auto run_pull = [weak_self](std::optional<GitPullMode> override_mode) {
    if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
      GitPullMode mode = GitPullMode::Merge;
      if (override_mode) {
        mode = *override_mode;
      } else {
        const std::string cfg = self->Settings()->GetString("git.pullMode", "merge");
        if (cfg == "rebase") {
          mode = GitPullMode::Rebase;
        } else if (cfg == "ffOnly") {
          mode = GitPullMode::FastForwardOnly;
        }
      }
      self->Workbench()->SetStatusMessage(s::msg_git_pulling, false);
      self->impl_->app_task_scope->Launch([self, mode]() -> Task<void> {
        auto res = co_await self->Git()->PullAsync(mode);
        if (!res.Succeeded()) {
          self->Workbench()->SetStatusMessage(
              StringVariant::Format(s::msg_git_pull_failed_fmt, res.Error().message), true);
          co_return;
        }
        co_await detail::RuntimeInternal::ReloadCleanOpenDocumentsAsync(*self);
        if (res->has_conflicts) {
          self->Workbench()->SetStatusMessage(
              StringVariant::Format(s::msg_git_pull_conflicts_fmt, res->summary.conflict_count), true);
          self->Workbench()->ShowPanel("ide.git", false);
        } else if (res->message == "Already up to date") {
          self->Workbench()->SetStatusMessage(s::msg_git_up_to_date, false);
        } else {
          self->Workbench()->SetStatusMessage(s::msg_git_pulled, false);
        }
      });
    }
  };

  auto run_push = [weak_self]() {
    if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
      const bool had_upstream = !self->Git()->Snapshot().upstream_name.empty();
      self->Workbench()->SetStatusMessage(s::msg_git_pushing, false);
      self->impl_->app_task_scope->Launch([self, had_upstream]() -> Task<void> {
        auto res = co_await self->Git()->PushAsync({}, true);
        if (!res.Succeeded()) {
          self->Workbench()->SetStatusMessage(
              StringVariant::Format(s::msg_git_push_failed_fmt, res.Error().message), true);
          co_return;
        }
        if (had_upstream) {
          self->Workbench()->SetStatusMessage(s::msg_git_pushed, false);
        } else {
          self->Workbench()->SetStatusMessage(
              StringVariant::Format(s::msg_git_published_fmt, res->branch_name), false);
        }
      });
    }
  };

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.git.fetch",
          .title = s::cmd_git_fetch,
          .category = s::cat_git,
          .when = "hasLocalGit",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          self->Workbench()->SetStatusMessage(s::msg_git_fetching, false);
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            auto res = co_await self->Git()->FetchAsync();
            if (res.Succeeded()) {
              self->Workbench()->SetStatusMessage(s::msg_git_fetched, false);
            } else {
              self->Workbench()->SetStatusMessage(
                  StringVariant::Format(s::msg_git_fetch_failed_fmt, res.Error().message), true);
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.git.pull",
          .title = s::cmd_git_pull,
          .category = s::cat_git,
          .when = "hasLocalGit",
      },
      [run_pull](std::string_view) { run_pull(std::nullopt); }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.git.pullRebase",
          .title = s::cmd_git_pull_rebase,
          .category = s::cat_git,
          .when = "hasLocalGit",
      },
      [run_pull](std::string_view) { run_pull(GitPullMode::Rebase); }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.git.push",
          .title = s::cmd_git_push,
          .category = s::cat_git,
          .when = "hasLocalGit",
      },
      [run_push](std::string_view) { run_push(); }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.git.publishBranch",
          .title = s::cmd_git_publish_branch,
          .category = s::cat_git,
          .when = "hasLocalGit",
      },
      [run_push](std::string_view) { run_push(); }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.git.continueOperation",
          .title = s::cmd_git_continue_operation,
          .category = s::cat_git,
          .when = "hasLocalGit",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            auto res = co_await self->Git()->ContinueOperationAsync();
            if (!res.Succeeded()) {
              self->Workbench()->SetStatusMessage(
                  StringVariant::Format(s::msg_git_op_continue_failed_fmt, res.Error().message), true);
              co_return;
            }
            co_await detail::RuntimeInternal::ReloadCleanOpenDocumentsAsync(*self);
            if (res->has_conflicts) {
              self->Workbench()->SetStatusMessage(
                  StringVariant::Format(s::msg_git_op_continue_conflicts_fmt, res->summary.conflict_count), true);
            } else {
              self->Workbench()->SetStatusMessage(s::msg_git_op_continued, false);
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.git.abortOperation",
          .title = s::cmd_git_abort_operation,
          .category = s::cat_git,
          .when = "hasLocalGit",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            auto res = co_await self->Git()->AbortOperationAsync();
            if (!res.Succeeded()) {
              self->Workbench()->SetStatusMessage(
                  StringVariant::Format(s::msg_git_op_abort_failed_fmt, res.Error().message), true);
              co_return;
            }
            co_await detail::RuntimeInternal::ReloadCleanOpenDocumentsAsync(*self);
            self->Workbench()->SetStatusMessage(s::msg_git_op_aborted, false);
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.file.saveAll",
          .title = s::cmd_save_all,
          .category = s::cat_file,
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::S, CommandRegistry::PrimaryModifier(false, true)},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          detail::RuntimeInternal::RequestSaveAllInteractive(*self);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.file.closeOthers",
          .title = s::cmd_close_others,
          .category = s::cat_file,
          .when = "hasActiveDocument",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          detail::RuntimeInternal::RequestCloseOtherTabs(*self, self->Workbench()->ActiveEditorTabId());
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.file.closeSaved",
          .title = s::cmd_close_saved,
          .category = s::cat_file,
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
          .title = s::cmd_close_all,
          .category = s::cat_file,
          .when = "hasActiveDocument",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          detail::RuntimeInternal::RequestCloseAllTabs(*self);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.language.undoWorkspaceEdit",
          .title = s::cmd_undo_workspace_edit,
          .category = s::cat_edit,
          .when = "canUndoWorkspaceEdit",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          detail::RuntimeInternal::RequestUndoWorkspaceEditInteractive(*self);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.editor.splitRight",
          .title = s::cmd_split_right,
          .category = s::cat_view,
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
          .title = s::cmd_split_down,
          .category = s::cat_view,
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
          .title = s::cmd_focus_group_1,
          .category = s::cat_navigation,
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
          .title = s::cmd_focus_group_2,
          .category = s::cat_navigation,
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
          .title = s::cmd_focus_group_3,
          .category = s::cat_navigation,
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
          .title = s::cmd_focus_next_group,
          .category = s::cat_navigation,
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
          .title = s::cmd_focus_prev_group,
          .category = s::cat_navigation,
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
          .title = s::cmd_next_tab,
          .category = s::cat_navigation,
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
          .title = s::cmd_prev_tab,
          .category = s::cat_navigation,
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
          .title = s::cmd_move_tab_next_group,
          .category = s::cat_view,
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
          .title = s::cmd_close_group,
          .category = s::cat_view,
          .when = "hasMultipleEditorGroups",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (const auto idx = self->Workbench()->ActiveEditorGroupIndex()) {
            detail::RuntimeInternal::RequestCloseEditorGroup(*self, *idx);
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.editor.joinAllGroups",
          .title = s::cmd_join_all_groups,
          .category = s::cat_view,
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
          .title = s::cmd_reopen_closed,
          .category = s::cat_file,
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
              self->Workbench()->SetStatusMessage(s::msg_no_closed_tab, false);
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.view.settings",
          .title = s::cmd_open_settings,
          .category = s::cat_view,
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
          .title = s::cmd_keymaps,
          .category = s::cat_view,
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
          .title = s::cmd_zoom_in_font,
          .category = s::cat_view,
          .default_shortcut = KeyChord{Key::Equal, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          const double cur = self->Settings()->GetFloat("editor.fontSize", 13.5);
          const double next = std::clamp(cur + 1.0, 9.0, 28.0);
          (void)self->Settings()->Set("editor.fontSize", next);
          self->Workbench()->SetStatusMessage(
              StringVariant::Format(s::msg_font_size_fmt, static_cast<int>(next)), false);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.view.zoomOut",
          .title = s::cmd_zoom_out_font,
          .category = s::cat_view,
          .default_shortcut = KeyChord{Key::Minus, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          const double cur = self->Settings()->GetFloat("editor.fontSize", 13.5);
          const double next = std::clamp(cur - 1.0, 9.0, 28.0);
          (void)self->Settings()->Set("editor.fontSize", next);
          self->Workbench()->SetStatusMessage(
              StringVariant::Format(s::msg_font_size_fmt, static_cast<int>(next)), false);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.view.zoomReset",
          .title = s::cmd_zoom_reset_font,
          .category = s::cat_view,
          .default_shortcut = KeyChord{Key::Digit0, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          (void)self->Settings()->Reset("editor.fontSize");
          self->Workbench()->SetStatusMessage(s::msg_font_size_reset, false);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.view.toggleWhitespace",
          .title = s::cmd_toggle_whitespace,
          .category = s::cat_view,
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          const bool next = !self->Settings()->GetBool("editor.renderWhitespace", false);
          (void)self->Settings()->Set("editor.renderWhitespace", next);
          self->Workbench()->SetStatusMessage(next ? s::msg_whitespace_on : s::msg_whitespace_off, false);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.view.toggleLineNumbers",
          .title = s::cmd_toggle_line_numbers,
          .category = s::cat_view,
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          const bool next = !self->Settings()->GetBool("editor.lineNumbers", true);
          (void)self->Settings()->Set("editor.lineNumbers", next);
          self->Workbench()->SetStatusMessage(next ? s::msg_line_numbers_on : s::msg_line_numbers_off, false);
        }
      }
  );

  // Project System Commands (Sync / Build / Run / Stop / Devices)
  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.project.sync",
          .title = s::cmd_sync_projects,
          .category = s::cat_build,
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
              self->Workbench()->SetStatusMessage(s::msg_sync_failed, true);
            } else if (!snap.projects.empty()) {
              self->Workbench()->SetStatusMessage(
                  StringVariant::Format(s::msg_synced_projects_fmt, snap.projects.size()), false);
            }
            if (self->Testing() && !self->Testing()->RegisteredProviders().empty()) {
              (void)co_await self->Testing()->DiscoverAllAsync();
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.project.build",
          .title = s::cmd_build_active,
          .category = s::cat_build,
          .when = "hasProjects",
          .default_shortcut = KeyChord{Key::B, CommandRegistry::PrimaryModifier(true)},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          if (!self->Capabilities().local_process) {
            self->Workbench()->SetStatusMessage(s::msg_local_build_unavailable, true);
            return;
          }
          self->Workbench()->ShowPanel("ide.build", false);
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            auto res = co_await self->Projects()->BuildActiveAsync();
            if (!res.Succeeded()) {
              self->Workbench()->SetStatusMessage(
                  StringVariant::Format(s::msg_build_failed_fmt, res.Error().message), true);
            } else if (res.Value() == 0) {
              self->Workbench()->SetStatusMessage(s::msg_build_succeeded, false);
              if (self->Testing() && !self->Testing()->RegisteredProviders().empty()) {
                (void)co_await self->Testing()->DiscoverAllAsync();
              }
            } else {
              self->Workbench()->SetStatusMessage(
                  StringVariant::Format(s::msg_build_exit_fmt, res.Value()), true);
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.project.clean",
          .title = s::cmd_clean_project,
          .category = s::cat_build,
          .when = "hasProjectCleanTask",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          if (!self->Capabilities().local_process) {
            self->Workbench()->SetStatusMessage(s::msg_local_build_unavailable, true);
            return;
          }
          self->Workbench()->ShowPanel("ide.build", false);
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            auto res = co_await self->Projects()->CleanActiveAsync();
            if (!res.Succeeded()) {
              self->Workbench()->SetStatusMessage(
                  StringVariant::Format(s::msg_clean_failed_fmt, res.Error().message), true);
            } else if (res.Value() == 0) {
              self->Workbench()->SetStatusMessage(s::msg_clean_succeeded, false);
            } else {
              self->Workbench()->SetStatusMessage(
                  StringVariant::Format(s::msg_clean_exit_fmt, res.Value()), true);
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.project.run",
          .title = s::cmd_run_active,
          .category = s::cat_run,
          .when = "hasRunConfigs",
          .default_shortcut = KeyChord{Key::R, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          if (!self->Capabilities().local_process) {
            self->Workbench()->SetStatusMessage(s::msg_local_run_unavailable, true);
            return;
          }
          self->Workbench()->ShowPanel("ide.build", false);
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            auto res = co_await self->Projects()->RunActiveAsync();
            if (!res.Succeeded()) {
              self->Workbench()->SetStatusMessage(
                  StringVariant::Format(s::msg_run_failed_fmt, res.Error().message), true);
            } else if (res.Value() == 0) {
              self->Workbench()->SetStatusMessage(s::msg_run_finished, false);
            } else {
              self->Workbench()->SetStatusMessage(
                  StringVariant::Format(s::msg_run_exit_fmt, res.Value()), true);
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.project.stop",
          .title = s::cmd_stop_task,
          .category = s::cat_run,
          .when = "hasRunConfigs",
          .default_shortcut = KeyChord{Key::Period, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          self->Projects()->StopActive();
          self->Workbench()->SetStatusMessage(s::msg_stopping_task, false);
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.run.editConfigurations",
          .title = s::cmd_edit_run_configs,
          .category = s::cat_run,
      },
      [weak_self](std::string_view args) {
        if (auto self = weak_self.lock()) {
          detail::RuntimeInternal::RequestOpenRunConfigEditor(*self, std::string(args));
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.project.refreshDevices",
          .title = s::cmd_refresh_devices,
          .category = s::cat_run,
          .when = "hasProjects",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            auto devs = co_await self->Projects()->RefreshDevicesAsync();
            self->Workbench()->SetStatusMessage(
                StringVariant::Format(s::msg_devices_detected_fmt, devs.size()), false);
          });
        }
      }
  );

  // Language Intelligence Commands (Problems / Outline / Navigation / Refactor)
  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.panel.problems",
          .title = s::cmd_toggle_problems,
          .category = s::cat_view,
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
          .title = s::cmd_toggle_outline,
          .category = s::cat_view,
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
          .title = s::cmd_lang_complete,
          .category = s::cat_language,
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
          .title = s::cmd_lang_hover,
          .category = s::cat_language,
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
          .title = s::cmd_lang_definition,
          .category = s::cat_language,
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
          .id = "ide.language.gotoImplementation",
          .title = s::cmd_lang_implementation,
          .category = s::cat_language,
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::F12, CommandRegistry::PrimaryModifier()},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*self); hooks && hooks->goto_implementation) {
            hooks->goto_implementation();
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.language.gotoTypeDefinition",
          .title = s::cmd_lang_type_definition,
          .category = s::cat_language,
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::F12, CommandRegistry::PrimaryModifier(true)},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*self); hooks && hooks->goto_type_definition) {
            hooks->goto_type_definition();
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.language.switchSourceHeader",
          .title = s::cmd_lang_switch_source_header,
          .category = s::cat_language,
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::O, KeyModifiers{.alt = true}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          const std::string active_uri = self->Documents()->ActiveUri();
          if (active_uri.empty()) {
            return;
          }
          self->impl_->app_task_scope->Launch([self, active_uri]() -> Task<void> {
            auto paired = co_await self->Languages()->SwitchSourceHeaderAsync(active_uri);
            if (!paired || paired->empty()) {
              self->Workbench()->SetStatusMessage(s::msg_switch_source_header_unavailable, false);
              co_return;
            }
            (void)co_await self->OpenFileAtPositionAsync(*paired, TextPosition{0, 0});
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.language.callHierarchy",
          .title = s::cmd_lang_call_hierarchy,
          .category = s::cat_language,
          .when = "hasActiveDocument",
          .default_shortcut = KeyChord{Key::H, KeyModifiers{.shift = true, .alt = true}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*self); hooks && hooks->show_call_hierarchy) {
            hooks->show_call_hierarchy();
          }
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.language.findReferences",
          .title = s::cmd_lang_references,
          .category = s::cat_language,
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
          .title = s::cmd_lang_rename,
          .category = s::cat_language,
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
          .title = s::cmd_lang_code_actions,
          .category = s::cat_language,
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
          .title = s::cmd_lang_signature,
          .category = s::cat_language,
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
          .title = s::cmd_lang_format,
          .category = s::cat_language,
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
          .title = s::cmd_lang_restart,
          .category = s::cat_language,
          .when = "hasActiveDocument",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          const auto doc = self->Documents()->Find(self->Documents()->ActiveUri());
          if (!doc || doc->language_id.empty()) {
            return;
          }
          const std::string lang = doc->language_id;
          self->Workbench()->SetStatusMessage(s::msg_lsp_restarting, false);
          self->impl_->app_task_scope->Launch([self, lang]() -> Task<void> {
            co_await self->Languages()->RestartLanguageAsync(lang);
            self->Workbench()->SetStatusMessage(s::msg_lsp_restarted, false);
          });
        }
      }
  );

  // Debug Commands (DAP Session, Stepping & Breakpoints)
  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.debug.start",
          .title = s::cmd_debug_start,
          .category = s::cat_debug,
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
          self->Workbench()->SetStatusMessage(s::msg_debug_starting, false);
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            auto res = co_await self->Debug()->StartActiveAsync();
            if (!res.Succeeded()) {
              self->Workbench()->SetStatusMessage(
                  StringVariant::Format(s::msg_debug_failed_fmt, res.Error().message), true);
            } else {
              self->Workbench()->SetStatusMessage(s::msg_debug_active, false);
            }
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.debug.stop",
          .title = s::cmd_debug_stop,
          .category = s::cat_debug,
          .default_shortcut = KeyChord{Key::F5, KeyModifiers{.shift = true}},
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          if (self->Debug()->Snapshot().status == DebugSessionStatus::Idle) {
            return;
          }
          self->Workbench()->SetStatusMessage(s::msg_debug_stopping, false);
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            co_await self->Debug()->StopAsync();
            self->Workbench()->SetStatusMessage(s::msg_debug_stopped, false);
          });
        }
      }
  );

  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.debug.restart",
          .title = s::cmd_debug_restart,
          .category = s::cat_debug,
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
          .title = s::cmd_debug_pause,
          .category = s::cat_debug,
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
          .title = s::cmd_debug_step_over,
          .category = s::cat_debug,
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
          .title = s::cmd_debug_step_into,
          .category = s::cat_debug,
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
          .title = s::cmd_debug_step_out,
          .category = s::cat_debug,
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
          .title = s::cmd_debug_toggle_bp,
          .category = s::cat_debug,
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
          .title = s::cmd_debug_clear_bp,
          .category = s::cat_debug,
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          self->Debug()->ClearAllBreakpoints();
          self->Workbench()->SetStatusMessage(s::msg_debug_breakpoints_cleared, false);
        }
      }
  );

  // Test Runner Commands (Discover / Run All / Rerun Failed / Stop)
  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.testing.discover",
          .title = s::cmd_test_refresh,
          .category = s::cat_test,
          .when = "hasWorkspace",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            (void)co_await self->Testing()->DiscoverAllAsync();
          });
        }
      }
  );
  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.testing.runAll",
          .title = s::cmd_test_run_all,
          .category = s::cat_test,
          .when = "hasWorkspace",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          if (self->Panels()->Find("ide.testing").has_value()) {
            self->Workbench()->ShowPanel("ide.testing", false);
          }
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            (void)co_await self->Testing()->RunAllAsync();
          });
        }
      }
  );
  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.testing.rerunFailed",
          .title = s::cmd_test_rerun_failed,
          .category = s::cat_test,
          .when = "hasWorkspace",
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock(); self && self->impl_->app_task_scope) {
          if (self->Panels()->Find("ide.testing").has_value()) {
            self->Workbench()->ShowPanel("ide.testing", false);
          }
          self->impl_->app_task_scope->Launch([self]() -> Task<void> {
            (void)co_await self->Testing()->RerunFailedAsync();
          });
        }
      }
  );
  impl_->commands->RegisterCommand(
      CommandDescriptor{
          .id = "ide.testing.stop",
          .title = s::cmd_test_stop,
          .category = s::cat_test,
      },
      [weak_self](std::string_view) {
        if (auto self = weak_self.lock()) {
          self->Testing()->StopActiveRun();
        }
      }
  );

  // Register standard desktop top-level menus and core command menu entries.
  // Empty menus (such as "build" when no project is detected, or "run" when both build and debug
  // features are disabled) are hidden automatically by DesktopMenuBar.
  impl_->menus->RegisterMenu(MenuDescriptor{.id = "file", .title = s::menu_file, .order = 10});
  impl_->menus->RegisterMenu(MenuDescriptor{.id = "edit", .title = s::menu_edit, .order = 20});
  impl_->menus->RegisterMenu(MenuDescriptor{.id = "view", .title = s::menu_view, .order = 30});
  impl_->menus->RegisterMenu(MenuDescriptor{.id = "build", .title = s::menu_build, .order = 35});
  impl_->menus->RegisterMenu(MenuDescriptor{.id = "run", .title = s::menu_run, .order = 40});

  impl_->menus->RegisterItem("file", {.label = s::cmd_new_project_ellipsis, .command_id = "ide.file.newProject", .group = "1_file", .order = 5, .when = "hasProjectTemplates"});
  impl_->menus->RegisterItem("file", {.label = s::cmd_new_draft, .command_id = "ide.file.newDraft", .group = "1_file", .order = 10});
  impl_->menus->RegisterItem("file", {.label = s::cmd_save, .command_id = "ide.file.save", .group = "1_file", .order = 20});
  impl_->menus->RegisterItem("file", {.label = s::cmd_save_all, .command_id = "ide.file.saveAll", .group = "1_file", .order = 30});
  impl_->menus->RegisterItem("file", {.label = s::cmd_close_tab, .command_id = "ide.file.close", .group = "2_tabs", .order = 10});
  impl_->menus->RegisterItem("file", {.label = s::cmd_reopen_closed, .command_id = "ide.file.reopenClosed", .group = "2_tabs", .order = 20});
  impl_->menus->RegisterItem("file", {.label = s::cmd_close_others, .command_id = "ide.file.closeOthers", .group = "2_tabs", .order = 30});
  impl_->menus->RegisterItem("file", {.label = s::cmd_close_saved, .command_id = "ide.file.closeSaved", .group = "2_tabs", .order = 40});
  impl_->menus->RegisterItem("file", {.label = s::cmd_close_all, .command_id = "ide.file.closeAll", .group = "2_tabs", .order = 50});
  impl_->menus->RegisterItem("file", {.label = s::cmd_quick_open, .command_id = "ide.quickOpen", .group = "3_prefs", .order = 10});
  impl_->menus->RegisterItem("file", {.label = s::cmd_open_recent, .command_id = "ide.file.openRecent", .group = "3_prefs", .order = 15});
  impl_->menus->RegisterItem("file", {.label = s::cmd_settings_ellipsis, .command_id = "ide.view.settings", .group = "3_prefs", .order = 20});
  impl_->menus->RegisterItem("file", {.label = s::cmd_keymaps_ellipsis, .command_id = "ide.view.keymaps", .group = "3_prefs", .order = 25});

  impl_->menus->RegisterItem("edit", {.id = "ide.edit.undo", .label = s::cmd_undo, .action = [weak_self] {
                                        if (auto self = weak_self.lock()) (void)detail::RuntimeInternal::UndoActiveEditor(*self);
                                      }, .group = "1_history", .order = 10});
  impl_->menus->RegisterItem("edit", {.id = "ide.edit.redo", .label = s::cmd_redo, .action = [weak_self] {
                                        if (auto self = weak_self.lock()) (void)detail::RuntimeInternal::RedoActiveEditor(*self);
                                      }, .group = "1_history", .order = 20});
  impl_->menus->RegisterItem("edit", {.label = s::cmd_undo_workspace_edit, .command_id = "ide.language.undoWorkspaceEdit", .group = "1_history", .order = 30, .when = "canUndoWorkspaceEdit"});
  impl_->menus->RegisterItem("edit", {.label = s::cmd_find_in_file_ellipsis, .command_id = "ide.edit.find", .group = "2_find", .order = 10});
  impl_->menus->RegisterItem("edit", {.label = s::cmd_replace_in_file_ellipsis, .command_id = "ide.edit.replace", .group = "2_find", .order = 20});
  impl_->menus->RegisterItem("edit", {.label = s::cmd_find_next, .command_id = "ide.edit.findNext", .group = "2_find", .order = 22});
  impl_->menus->RegisterItem("edit", {.label = s::cmd_find_previous, .command_id = "ide.edit.findPrevious", .group = "2_find", .order = 24});
  impl_->menus->RegisterItem("edit", {.label = s::cmd_nav_back, .command_id = "ide.nav.back", .group = "3_nav", .order = 5});
  impl_->menus->RegisterItem("edit", {.label = s::cmd_nav_forward, .command_id = "ide.nav.forward", .group = "3_nav", .order = 7});
  impl_->menus->RegisterItem("edit", {.label = s::cmd_goto_line_ellipsis, .command_id = "ide.edit.gotoLine", .group = "3_nav", .order = 10});
  impl_->menus->RegisterItem("edit", {.label = s::cmd_goto_symbol, .command_id = "ide.nav.gotoSymbol", .group = "3_nav", .order = 20});
  impl_->menus->RegisterItem("edit", {.label = s::cmd_workspace_symbols, .command_id = "ide.nav.workspaceSymbols", .group = "3_nav", .order = 30});
  impl_->menus->RegisterItem("edit", {.label = s::cmd_lang_switch_source_header, .command_id = "ide.language.switchSourceHeader", .group = "3_nav", .order = 40, .when = "hasActiveDocument"});
  impl_->menus->RegisterItem("edit", {.label = s::cmd_lang_call_hierarchy, .command_id = "ide.language.callHierarchy", .group = "3_nav", .order = 50, .when = "hasActiveDocument"});
  impl_->menus->RegisterItem("edit", {.label = s::cmd_git_toggle_inline_diff, .command_id = "ide.git.toggleInlineDiff", .group = "4_git", .order = 10, .when = "hasActiveDocument"});

  impl_->menus->RegisterItem("view", {.label = s::cmd_command_palette, .command_id = "ide.commandPalette", .group = "1_palette", .order = 10});
  impl_->menus->RegisterItem("view", {.label = s::cmd_zoom_in, .command_id = "ide.view.zoomIn", .group = "3_zoom", .order = 10});
  impl_->menus->RegisterItem("view", {.label = s::cmd_zoom_out, .command_id = "ide.view.zoomOut", .group = "3_zoom", .order = 20});
  impl_->menus->RegisterItem("view", {.label = s::cmd_zoom_reset, .command_id = "ide.view.zoomReset", .group = "3_zoom", .order = 30});
  impl_->menus->RegisterItem("view", {.label = s::cmd_toggle_word_wrap, .command_id = "ide.view.toggleWordWrap", .group = "4_editor", .order = 10});
  impl_->menus->RegisterItem("view", {.label = s::cmd_toggle_whitespace, .command_id = "ide.view.toggleWhitespace", .group = "4_editor", .order = 20});
  impl_->menus->RegisterItem("view", {.label = s::cmd_toggle_line_numbers, .command_id = "ide.view.toggleLineNumbers", .group = "4_editor", .order = 30});
  impl_->menus->RegisterItem("view", {.label = s::cmd_split_right, .command_id = "ide.editor.splitRight", .group = "4b_split", .order = 10, .when = "hasActiveDocument"});
  impl_->menus->RegisterItem("view", {.label = s::cmd_split_down, .command_id = "ide.editor.splitDown", .group = "4b_split", .order = 20, .when = "hasActiveDocument"});
  impl_->menus->RegisterItem("view", {.label = s::cmd_join_all_groups, .command_id = "ide.editor.joinAllGroups", .group = "4b_split", .order = 30, .when = "hasMultipleEditorGroups"});
  impl_->menus->RegisterItem("view", {.label = s::cmd_toggle_left_zone, .command_id = "ide.view.toggleLeftZone", .group = "5_layout", .order = 10});
  impl_->menus->RegisterItem("view", {.label = s::cmd_toggle_right_zone, .command_id = "ide.view.toggleRightZone", .group = "5_layout", .order = 20});
  impl_->menus->RegisterItem("view", {.label = s::cmd_toggle_bottom_zone, .command_id = "ide.view.toggleBottomZone", .group = "5_layout", .order = 30});
  impl_->menus->RegisterItem("view", {.label = s::cmd_toggle_theme, .command_id = "ide.view.toggleTheme", .group = "6_theme", .order = 10});
}

Task<IoResult<WorkspaceSnapshot>> IdeRuntime::OpenWorkspaceFolderAsync(std::shared_ptr<VirtualFile> folder,
    std::optional<std::string> remember_key) {
  auto opened = co_await impl_->workspace->OpenFolderAsync(folder, remember_key);
  if (!opened.Succeeded()) {
    co_return opened;
  }

  impl_->commands->SetContext("hasWorkspace", true);
  co_await detail::SettingsInternal::BindWorkspaceFolderAsync(
      *impl_->settings, impl_->vfs, folder, impl_->options.workspace_config_dir);
  detail::RuntimeInternal::BumpEditorConfigRevision(*this);
  // Reveal the docked Explorer automatically on desktop/web when a folder or project opens,
  // while leaving single-file L0 sessions and mobile narrow viewports unobstructed.
  if (!impl_->capabilities.is_mobile) {
    impl_->workbench->ShowPanel("ide.explorer", false);
  }
  detail::ProjectInternal::ResetForWorkspaceChange(*impl_->projects);
  detail::LanguageInternal::ResetForWorkspaceChange(*impl_->languages);
  detail::TestInternal::ResetForWorkspaceChange(*impl_->testing);
  detail::RuntimeInternal::ClearCallHierarchy(*this);
  impl_->workbench->ClearNavigationHistory();
  co_await detail::DebugInternal::ResetAndRestoreForWorkspaceAsync(*impl_->debug);
  impl_->commands->SetContext("hasProjects", false);

  // Start Git discovery and status scan immediately before persistence or full directory indexing
  // so Source Control and the Status Bar enter their indeterminate busy state with zero gap and
  // never flash "Not a Git Repository" while a newly opened folder is still being indexed.
  if (IdeGitService::IsSupported()) {
    (void)co_await impl_->git->OpenRepositoryAsync(folder);
  }
  auto detected_projects = co_await impl_->projects->ProbeAndSyncWorkspaceAsync();
  impl_->commands->SetContext("hasProjects", !detected_projects.empty());
  impl_->commands->SetContext("hasRunConfigs",
      !detected_projects.empty() || !impl_->projects->RunConfigurations().empty());
  if (impl_->testing && !impl_->testing->RegisteredProviders().empty()) {
    (void)co_await impl_->testing->DiscoverAllAsync();
  }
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
  const std::string canonical = NormalizeUri(uri);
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
  const std::string canonical = NormalizeUri(request.uri);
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
  (void)impl_->documents->OpenSyntheticDocument(std::string(kSettingsUri), {}, "plaintext", true);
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

bool detail::RuntimeInternal::InsertTextIntoActiveEditor(IdeRuntime& runtime, std::string_view text) {
  auto hooks = GetActiveEditorHooks(runtime);
  return (hooks && hooks->insert_text) ? hooks->insert_text(text) : false;
}

bool detail::RuntimeInternal::UndoActiveEditor(IdeRuntime& runtime) {
  auto hooks = GetActiveEditorHooks(runtime);
  return (hooks && hooks->undo) ? hooks->undo() : false;
}

bool detail::RuntimeInternal::RedoActiveEditor(IdeRuntime& runtime) {
  auto hooks = GetActiveEditorHooks(runtime);
  return (hooks && hooks->redo) ? hooks->redo() : false;
}

Task<IoResult<void>> IdeRuntime::SaveDocumentAsync(std::string uri, SaveDocumentOptions options) {
  const std::string canonical = NormalizeUri(uri);
  auto doc = impl_->documents ? impl_->documents->Find(canonical) : nullptr;
  if (!doc) {
    co_return IoResult<void>::Failure({IoErrorCode::NotFound, "Document is not open"});
  }
  if (doc->is_read_only || doc->is_synthetic) {
    co_return options.is_auto_save
        ? IoResult<void>::Success()
        : IoResult<void>::Failure({IoErrorCode::PermissionDenied, "Document is read-only"});
  }
  if (doc->is_untitled) {
    co_return options.is_auto_save
        ? IoResult<void>::Success()
        : IoResult<void>::Failure({IoErrorCode::Unsupported, "Untitled document requires Save As"});
  }

  {
    std::lock_guard lock(impl_->runtime_mutex);
    if (!impl_->in_flight_saves.insert(canonical).second) {
      co_return options.is_auto_save
          ? IoResult<void>::Success()
          : IoResult<void>::Failure({IoErrorCode::Io, "Save already in progress"});
    }
  }
  struct InFlightGuard {
    std::shared_ptr<Impl> impl;
    std::string key;
    ~InFlightGuard() {
      std::lock_guard lock(impl->runtime_mutex);
      impl->in_flight_saves.erase(key);
    }
  } save_guard{impl_, canonical};

  const bool run_actions = !options.is_auto_save && options.run_save_actions && !doc->is_large_file;
  const detail::EffectiveEditorFormatPolicy fmt_policy =
      detail::RuntimeInternal::EffectiveFormatPolicyForUri(*this, canonical);

  if (run_actions && impl_->settings->GetBool("editor.formatOnSave", false) && impl_->languages &&
      detail::LanguageInternal::HasActivePrimaryForUri(*impl_->languages, canonical)) {
    const std::uint64_t version_before = doc->version;
    const sdk::FormattingOptions fmt_opts{
        .tab_size = static_cast<std::uint32_t>(std::clamp<std::int64_t>(fmt_policy.tab_size, 1, 16)),
        .insert_spaces = fmt_policy.insert_spaces,
        .trim_trailing_whitespace = fmt_policy.trim_trailing_whitespace,
        .insert_final_newline = fmt_policy.insert_final_newline,
    };
    auto fmt_edits = co_await detail::LanguageInternal::FormatDocumentWithTimeoutAsync(
        *impl_->languages, canonical, std::nullopt, fmt_opts, 2000);
    doc = impl_->documents->Find(canonical);
    if (!doc) {
      co_return IoResult<void>::Failure({IoErrorCode::NotFound, "Document closed while saving"});
    }
    if (!fmt_edits.empty()) {
      if (doc->version == version_before) {
        const auto live = detail::RuntimeInternal::ReadLiveEditorText(*this, canonical);
        const std::string cur_text = live ? *live : doc->text;
        std::string formatted = detail::RuntimeInternal::ApplyTextEditsToUtf8(cur_text, fmt_edits);
        if (formatted != cur_text) {
          std::vector<DocumentChange> changes;
          changes.reserve(fmt_edits.size());
          for (const auto& ed : fmt_edits) {
            changes.push_back(DocumentChange{.range = ed.range, .text = ed.new_text});
          }
          (void)impl_->documents->UpdateDocumentText(canonical, std::move(formatted), std::move(changes), {});
        }
      } else if (impl_->workbench) {
        impl_->workbench->AppendOutput(
            "Save", "Skipped stale format-on-save result for " + doc->display_name + " (edited while formatting)",
            false);
      }
    }
  }

  if (run_actions) {
    const bool trim_ws = fmt_policy.trim_trailing_whitespace;
    const bool final_nl = fmt_policy.insert_final_newline;
    const LineEnding effective_eol = fmt_policy.line_ending.value_or(doc->line_ending);
    if (trim_ws || final_nl) {
      const auto live = detail::RuntimeInternal::ReadLiveEditorText(*this, canonical);
      const std::string cur_text = live ? *live : doc->text;
      auto cleanup_edits =
          detail::RuntimeInternal::ComputeSaveCleanupEdits(cur_text, effective_eol, trim_ws, final_nl);
      if (!cleanup_edits.empty()) {
        std::string cleaned = detail::RuntimeInternal::ApplyTextEditsToUtf8(cur_text, cleanup_edits);
        if (cleaned != cur_text) {
          std::vector<DocumentChange> changes;
          changes.reserve(cleanup_edits.size());
          for (const auto& ed : cleanup_edits) {
            changes.push_back(DocumentChange{.range = ed.range, .text = ed.new_text});
          }
          (void)impl_->documents->UpdateDocumentText(canonical, std::move(cleaned), std::move(changes), {});
        }
      }
    }
  }

  auto live_text = detail::RuntimeInternal::ReadLiveEditorText(*this, canonical);
  auto res = co_await impl_->documents->SaveAsync(canonical, std::move(live_text));
  if (!res.Succeeded()) {
    co_return res;
  }
  if (options.refresh_git && IdeGitService::IsSupported()) {
    (void)co_await impl_->git->RefreshStatusAsync();
  }
  co_return IoResult<void>::Success();
}

Task<std::size_t> IdeRuntime::SaveAllDocumentsAsync(SaveDocumentOptions options) {
  std::size_t saved_count = 0;
  SaveDocumentOptions per_file = options;
  per_file.refresh_git = false;
  for (const auto& doc : impl_->documents->DirtyDocuments()) {
    if (doc->is_untitled) {
      continue;
    }
    auto res = co_await SaveDocumentAsync(doc->uri, per_file);
    if (res.Succeeded()) {
      ++saved_count;
    }
  }
  if (saved_count > 0 && options.refresh_git && IdeGitService::IsSupported()) {
    (void)co_await impl_->git->RefreshStatusAsync();
  }
  co_return saved_count;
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
    co_return co_await OpenFileAtPositionAsync(LocalPathToUri(file_it->second), TextPosition{line, col});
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
    const std::string scheme = ExtractScheme(doc->uri);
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
    const auto app = UseApplication();
    std::optional<File> data_dir;
    try {
      data_dir = app.Directories().data_directory;
    } catch (...) {
      // Windowless test runtimes may not expose platform storage directories.
    }
    auto app_scope = UseApplicationTaskScope();
    auto runtime = IdeRuntime::Create(opts, std::move(data_dir), app_scope);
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

} // namespace huxerui::ide
