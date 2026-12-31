#include <huxerui/ide/language.h>
#include <huxerui/ide/project.h>
#include <huxerui/ide/workbench.h>

#include "core/runtime_internal.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
#include <unistd.h>
#endif

namespace huxerui::ide {
namespace {

bool IsExecutableFile(const std::filesystem::path& path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    return false;
  }
#if defined(_WIN32) || defined(__EMSCRIPTEN__)
  return true;
#else
  return ::access(path.c_str(), X_OK) == 0;
#endif
}

bool HandlesLanguage(const sdk::LanguageDescriptor& desc, std::string_view language_id) {
  for (const auto& lang : desc.language_ids) {
    if (lang == language_id) {
      return true;
    }
  }
  return false;
}

std::vector<std::size_t> ComputeLineStarts(std::string_view text) {
  std::vector<std::size_t> starts;
  starts.push_back(0);
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\n') {
      starts.push_back(i + 1);
    }
  }
  return starts;
}

std::size_t Utf16PositionToByteOffset(std::string_view text, const std::vector<std::size_t>& line_starts,
    TextPosition pos) {
  if (line_starts.empty()) {
    return 0;
  }
  const std::size_t line_idx = std::min<std::size_t>(pos.line, line_starts.size() - 1);
  const std::size_t line_begin = line_starts[line_idx];
  std::size_t line_end = (line_idx + 1 < line_starts.size()) ? line_starts[line_idx + 1] : text.size();
  if (line_end > line_begin && text[line_end - 1] == '\n') {
    --line_end;
  }
  if (line_end > line_begin && text[line_end - 1] == '\r') {
    --line_end;
  }

  std::size_t byte_pos = line_begin;
  std::uint32_t utf16_col = 0;
  while (byte_pos < line_end && utf16_col < pos.column) {
    const unsigned char lead = static_cast<unsigned char>(text[byte_pos]);
    std::size_t char_bytes = 1;
    std::uint32_t char_utf16 = 1;
    if ((lead & 0x80U) == 0) {
      char_bytes = 1;
    } else if ((lead & 0xE0U) == 0xC0U) {
      char_bytes = 2;
    } else if ((lead & 0xF0U) == 0xE0U) {
      char_bytes = 3;
    } else if ((lead & 0xF8U) == 0xF0U) {
      char_bytes = 4;
      char_utf16 = 2;
    }
    if (byte_pos + char_bytes > line_end) {
      break;
    }
    byte_pos += char_bytes;
    utf16_col += char_utf16;
  }
  return byte_pos;
}

std::string ApplyTextEditsToUtf8(std::string_view source, const std::vector<sdk::TextEdit>& edits) {
  if (edits.empty()) {
    return std::string(source);
  }
  const auto line_starts = ComputeLineStarts(source);
  struct ResolvedEdit {
    std::size_t start_byte = 0;
    std::size_t end_byte = 0;
    std::size_t original_index = 0;
    std::string new_text;
  };
  std::vector<ResolvedEdit> resolved;
  resolved.reserve(edits.size());
  for (std::size_t i = 0; i < edits.size(); ++i) {
    const std::size_t start_b = Utf16PositionToByteOffset(source, line_starts, edits[i].range.start);
    const std::size_t end_b = Utf16PositionToByteOffset(source, line_starts, edits[i].range.end);
    resolved.push_back(ResolvedEdit{
        .start_byte = std::min(start_b, end_b),
        .end_byte = std::max(start_b, end_b),
        .original_index = i,
        .new_text = edits[i].new_text,
    });
  }
  std::sort(resolved.begin(), resolved.end(), [](const ResolvedEdit& a, const ResolvedEdit& b) {
    if (a.start_byte != b.start_byte) {
      return a.start_byte > b.start_byte;
    }
    if (a.end_byte != b.end_byte) {
      return a.end_byte > b.end_byte;
    }
    return a.original_index > b.original_index;
  });

  std::string out(source);
  for (const auto& e : resolved) {
    if (e.start_byte <= out.size() && e.end_byte <= out.size() && e.start_byte <= e.end_byte) {
      out.replace(e.start_byte, e.end_byte - e.start_byte, e.new_text);
    }
  }
  return out;
}

enum class PendingSyncKind : std::uint8_t {
  Open = 0,
  Change,
  Save,
  Close,
  PullDiagnostics,
  SyncOpenDocs,
  Reinitialize,
};

struct PendingSyncOp final {
  PendingSyncKind kind = PendingSyncKind::Open;
  std::string uri;
  std::string language_id;
  std::uint64_t version = 0;
  std::string text;
  std::vector<sdk::DocumentChange> changes;
  bool clear_bucket_on_close = false;
};

struct SingleFlightGate final {
  std::mutex mutex;
  std::condition_variable cv;
  bool done = false;
  bool succeeded = false;

  void Complete(bool ok) {
    {
      std::lock_guard lock(mutex);
      succeeded = ok;
      done = true;
    }
    cv.notify_all();
  }
};

struct RegisteredProviderEntry final {
  sdk::LanguageDescriptor descriptor;
  std::shared_ptr<sdk::LanguageProvider> provider;
  std::string plugin_id;
  std::function<bool()> availability_probe;
  bool available = true;

  bool active = false;
  std::uint64_t session_token = 0;
  std::shared_ptr<SingleFlightGate> activation_gate;
  bool indexing = false;
  std::string progress_message;
  std::string last_error;
  sdk::Subscription<> event_subscription;
  sdk::LanguageWorkspaceEnv active_env;
  std::set<std::string, std::less<>> synced_uris;
  std::map<std::string, std::shared_ptr<SingleFlightGate>, std::less<>> opening_gates;
  std::map<std::string, std::string, std::less<>> pull_result_ids;
  std::deque<PendingSyncOp> pending_ops;
  bool pump_running = false;
};

struct DiagnosticBucketKey final {
  std::string uri;
  std::string provider_id;

  bool operator<(const DiagnosticBucketKey& other) const {
    return std::tie(uri, provider_id) < std::tie(other.uri, other.provider_id);
  }
};

bool DiagnosticLess(const sdk::Diagnostic& a, const sdk::Diagnostic& b) {
  if (a.severity != b.severity) {
    return static_cast<std::uint8_t>(a.severity) < static_cast<std::uint8_t>(b.severity);
  }
  if (a.range.start.line != b.range.start.line) {
    return a.range.start.line < b.range.start.line;
  }
  if (a.range.start.column != b.range.start.column) {
    return a.range.start.column < b.range.start.column;
  }
  return a.message < b.message;
}

} // namespace

std::optional<std::string> FindExecutableOnPath(std::string_view executable_or_path) {
  if (executable_or_path.empty() || !IsSubprocessSupported()) {
    return std::nullopt;
  }
  const bool has_sep = (executable_or_path.find('/') != std::string_view::npos) ||
                       (executable_or_path.find('\\') != std::string_view::npos);
  if (has_sep) {
    std::filesystem::path direct(executable_or_path);
    if (IsExecutableFile(direct)) {
      return direct.string();
    }
    return std::nullopt;
  }

  std::vector<std::filesystem::path> search_dirs;
  if (const char* path_env = std::getenv("PATH")) {
    const std::string_view raw(path_env);
#if defined(_WIN32)
    constexpr char kPathSep = ';';
#else
    constexpr char kPathSep = ':';
#endif
    std::size_t pos = 0;
    while (pos <= raw.size()) {
      const std::size_t sep = raw.find(kPathSep, pos);
      const std::string_view part =
          (sep == std::string_view::npos) ? raw.substr(pos) : raw.substr(pos, sep - pos);
      if (!part.empty()) {
        search_dirs.emplace_back(part);
      }
      if (sep == std::string_view::npos) {
        break;
      }
      pos = sep + 1;
    }
  }
#if defined(__APPLE__) || defined(__linux__)
  search_dirs.emplace_back("/opt/homebrew/bin");
  search_dirs.emplace_back("/usr/local/bin");
  search_dirs.emplace_back("/usr/bin");
  if (const char* home = std::getenv("HOME")) {
    search_dirs.push_back(std::filesystem::path(home) / ".local" / "bin");
    search_dirs.push_back(std::filesystem::path(home) / ".cargo" / "bin");
  }
#endif

  std::set<std::string, std::less<>> seen;
  for (const auto& dir : search_dirs) {
    const std::string dir_str = dir.string();
    if (!seen.insert(dir_str).second) {
      continue;
    }
    const std::filesystem::path cand = dir / std::filesystem::path(executable_or_path);
    if (IsExecutableFile(cand)) {
      return cand.string();
    }
#if defined(_WIN32)
    for (const char* ext : {".exe", ".cmd", ".bat"}) {
      const std::filesystem::path with_ext = dir / (std::string(executable_or_path) + ext);
      if (IsExecutableFile(with_ext)) {
        return with_ext.string();
      }
    }
#endif
  }
  return std::nullopt;
}

struct LanguageManager::Impl final : std::enable_shared_from_this<Impl> {
  std::shared_ptr<WorkspaceService> workspace;
  std::shared_ptr<DocumentManager> documents;
  std::shared_ptr<VfsRegistry> vfs;
  std::shared_ptr<PathIndex> path_index;

  mutable std::mutex mutex;
  std::shared_ptr<DocumentViewRegistry> document_views;
  std::optional<TaskScope> task_scope;
  std::function<std::optional<std::string>(std::string_view)> live_text_reader;

  std::map<std::string, std::shared_ptr<RegisteredProviderEntry>, std::less<>> providers;
  std::map<std::string, std::string, std::less<>> primary_overrides;
  std::map<std::string, sdk::LanguageWorkspaceEnv, std::less<>> workspace_envs;
  std::map<DiagnosticBucketKey, std::vector<sdk::Diagnostic>> diagnostic_buckets;

  detail::ReactiveCell<LanguageServiceSnapshot> snapshot_cell{};
  detail::ReactiveCell<std::uint64_t> diagnostics_rev_cell{0};
  detail::ReactiveCell<bool> inlay_hints_enabled_cell{true};
  detail::ReactiveCell<bool> semantic_highlighting_enabled_cell{true};
  detail::ReactiveCell<bool> can_undo_workspace_edit_cell{false};

  struct WorkspaceEditFileUndoRecord {
    std::string uri;
    std::string before_text;
    std::string after_text;
    bool was_open = false;
    bool was_clean = false;
    bool wrote_to_disk = false;
    std::uint64_t saved_version_before = 0;
  };

  struct WorkspaceEditUndoEntry {
    std::string description;
    std::vector<WorkspaceEditFileUndoRecord> files;
  };

  static constexpr std::size_t kMaxWorkspaceEditUndoEntries = 10;
  std::deque<WorkspaceEditUndoEntry> workspace_edit_undo_stack;
  std::function<void(bool)> workspace_edit_undo_changed_cb;

  void NotifyUndoStackChanged(bool can_undo) {
    can_undo_workspace_edit_cell.Set(can_undo);
    std::function<void(bool)> cb;
    {
      std::lock_guard lock(mutex);
      cb = workspace_edit_undo_changed_cb;
    }
    if (cb) {
      cb(can_undo);
    }
  }

  std::uint64_t next_diag_listener_id = 1;
  std::map<std::uint64_t, std::function<void(std::string_view)>> diag_listeners;
  std::uint64_t next_deco_refresh_listener_id = 1;
  std::map<std::uint64_t, std::function<void(detail::LanguageDecorationRefreshKind)>> deco_refresh_listeners;
  std::uint64_t next_override_listener_id = 1;
  std::map<std::uint64_t, std::function<void(std::string_view, std::string_view)>> override_listeners;

  Impl(std::shared_ptr<WorkspaceService> ws, std::shared_ptr<DocumentManager> docs,
      std::shared_ptr<VfsRegistry> vfs_reg, std::shared_ptr<DocumentViewRegistry> views,
      std::shared_ptr<PathIndex> paths, std::optional<TaskScope> scope)
      : workspace(std::move(ws)),
        documents(std::move(docs)),
        vfs(std::move(vfs_reg)),
        path_index(std::move(paths)),
        document_views(std::move(views)),
        task_scope(std::move(scope)) {}

  bool IsSemanticDocumentUri(std::string_view uri) const {
    if (uri.empty()) {
      return false;
    }
    const std::string canonical = NormalizeUri(uri);
    if (canonical.empty()) {
      return false;
    }
    if (documents) {
      if (const auto doc = documents->Find(canonical)) {
        if (doc->is_synthetic || doc->is_large_file || doc->language_id.empty()) {
          return false;
        }
      }
    }
    std::shared_ptr<DocumentViewRegistry> views;
    {
      std::lock_guard lock(mutex);
      views = document_views;
    }
    if (views) {
      const std::string ext = ExtractExtension(canonical);
      if (const auto custom = views->MatchDocument(canonical, ext); custom && !custom->descriptor.supports_split) {
        return false;
      }
    }
    return true;
  }

  void ScheduleLspShutdown(const std::vector<std::shared_ptr<LspLanguageAdapter>>& lsps) const {
#if defined(HUXERUI_IDE_HAS_PLUGINKIT)
    if (lsps.empty()) {
      return;
    }
    std::optional<TaskScope> scope;
    {
      std::lock_guard lock(mutex);
      scope = task_scope;
    }
    if (!scope) {
      return;
    }
    for (const auto& lsp : lsps) {
      if (lsp) {
        try {
          scope->Launch([lsp]() -> Task<void> { co_await lsp->ShutdownAsync(); });
        } catch (const std::logic_error&) {
          // Application TaskScope is already closed during shutdown.
        }
      }
    }
#else
    (void)lsps;
#endif
  }

  bool CheckAvailableLocked(const RegisteredProviderEntry& entry) const {
    return entry.available;
  }

  std::string ResolvePrimaryIdLocked(std::string_view language_id) const {
    if (language_id.empty()) {
      return {};
    }
    if (const auto ov_it = primary_overrides.find(language_id); ov_it != primary_overrides.end()) {
      const std::string& ov = ov_it->second;
      if (ov == "disabled") {
        return {};
      }
      if (!ov.empty() && ov != "auto") {
        if (const auto pit = providers.find(ov); pit != providers.end()) {
          const auto& entry = *pit->second;
          if (entry.descriptor.role == sdk::ProviderRole::Primary &&
              HandlesLanguage(entry.descriptor, language_id) &&
              CheckAvailableLocked(entry)) {
            return entry.descriptor.provider_id;
          }
        }
        return {};
      }
    }

    const RegisteredProviderEntry* best = nullptr;
    for (const auto& [_, ptr] : providers) {
      const auto& entry = *ptr;
      if (entry.descriptor.role != sdk::ProviderRole::Primary ||
          !HandlesLanguage(entry.descriptor, language_id) ||
          !CheckAvailableLocked(entry)) {
        continue;
      }
      if (!best || entry.descriptor.priority > best->descriptor.priority ||
          (entry.descriptor.priority == best->descriptor.priority &&
           entry.descriptor.provider_id < best->descriptor.provider_id)) {
        best = &entry;
      }
    }
    return best ? best->descriptor.provider_id : std::string{};
  }

  std::vector<std::string> ResolveTargetProviderIdsLocked(std::string_view language_id) const {
    std::vector<std::string> out;
    if (language_id.empty()) {
      return out;
    }
    const std::string primary = ResolvePrimaryIdLocked(language_id);
    if (!primary.empty()) {
      out.push_back(primary);
    }
    for (const auto& [_, ptr] : providers) {
      const auto& entry = *ptr;
      if (entry.descriptor.role == sdk::ProviderRole::Supplement &&
          HandlesLanguage(entry.descriptor, language_id) &&
          CheckAvailableLocked(entry)) {
        out.push_back(entry.descriptor.provider_id);
      }
    }
    return out;
  }

  sdk::LanguageWorkspaceEnv BuildEnvForLanguageLocked(const RegisteredProviderEntry& entry,
      std::string_view language_id) const {
    if (const auto it = workspace_envs.find(language_id); it != workspace_envs.end()) {
      return it->second;
    }
    for (const auto& peer_lang : entry.descriptor.language_ids) {
      if (const auto it = workspace_envs.find(peer_lang); it != workspace_envs.end()) {
        sdk::LanguageWorkspaceEnv env = it->second;
        if (!language_id.empty()) {
          env.language_id = std::string(language_id);
        }
        return env;
      }
    }
    sdk::LanguageWorkspaceEnv env;
    env.language_id = std::string(language_id);
    if (workspace) {
      const auto ws = workspace->Snapshot();
      env.workspace_root_uri = ws.active_folder_uri;
    }
    return env;
  }

  std::string ReadDocumentText(std::string_view uri) const {
    std::function<std::optional<std::string>(std::string_view)> reader;
    {
      std::lock_guard lock(mutex);
      reader = live_text_reader;
    }
    if (reader) {
      if (auto live = reader(uri)) {
        return std::move(*live);
      }
    }
    if (documents) {
      if (auto doc = documents->Find(uri)) {
        return doc->text;
      }
    }
    return {};
  }

  LanguageServiceSnapshot BuildSnapshotLocked() const {
    LanguageServiceSnapshot snap;
    std::vector<const RegisteredProviderEntry*> ordered;
    ordered.reserve(providers.size());
    for (const auto& [_, ptr] : providers) {
      ordered.push_back(ptr.get());
    }
    std::sort(ordered.begin(), ordered.end(),
              [](const RegisteredProviderEntry* a, const RegisteredProviderEntry* b) {
                if (a->descriptor.priority != b->descriptor.priority) {
                  return a->descriptor.priority > b->descriptor.priority;
                }
                return a->descriptor.provider_id < b->descriptor.provider_id;
              });

    snap.servers.reserve(ordered.size());
    for (const auto* entry : ordered) {
      snap.servers.push_back(LanguageServerStatus{
          .provider_id = entry->descriptor.provider_id,
          .display_name = entry->descriptor.display_name.empty() ? entry->descriptor.provider_id
                                                                 : entry->descriptor.display_name,
          .language_ids = entry->descriptor.language_ids,
          .role = entry->descriptor.role,
          .active = entry->active,
          .available = CheckAvailableLocked(*entry),
          .indexing = entry->indexing,
          .progress_message = entry->progress_message,
          .last_error = entry->last_error,
      });
    }

    for (const auto& [_, items] : diagnostic_buckets) {
      for (const auto& d : items) {
        switch (d.severity) {
          case sdk::DiagnosticSeverity::Error:
            ++snap.error_count;
            break;
          case sdk::DiagnosticSeverity::Warning:
            ++snap.warning_count;
            break;
          case sdk::DiagnosticSeverity::Information:
            ++snap.info_count;
            break;
          case sdk::DiagnosticSeverity::Hint:
            ++snap.hint_count;
            break;
        }
      }
    }
    return snap;
  }

  void PublishSnapshot() {
    LanguageServiceSnapshot next;
    {
      std::lock_guard lock(mutex);
      next = BuildSnapshotLocked();
    }
    snapshot_cell.Set(std::move(next));
  }

  void NotifyDiagnosticsChanged(std::string_view uri) {
    diagnostics_rev_cell.Set(diagnostics_rev_cell.Get() + 1);
    PublishSnapshot();
    std::vector<std::function<void(std::string_view)>> listeners;
    {
      std::lock_guard lock(mutex);
      listeners.reserve(diag_listeners.size());
      for (const auto& [_, fn] : diag_listeners) {
        if (fn) {
          listeners.push_back(fn);
        }
      }
    }
    for (auto& fn : listeners) {
      fn(uri);
    }
  }

  void NotifyDecorationsRefresh(detail::LanguageDecorationRefreshKind kind) {
    std::vector<std::function<void(detail::LanguageDecorationRefreshKind)>> listeners;
    {
      std::lock_guard lock(mutex);
      listeners.reserve(deco_refresh_listeners.size());
      for (const auto& [_, fn] : deco_refresh_listeners) {
        if (fn) {
          listeners.push_back(fn);
        }
      }
    }
    for (auto& fn : listeners) {
      fn(kind);
    }
  }

  void ApplyDiagnosticReport(const std::string& provider_id, const sdk::DiagnosticsReport& report) {
    const std::string canonical = NormalizeUri(report.uri);
    if (canonical.empty() || report.unchanged) {
      return;
    }
    {
      std::lock_guard lock(mutex);
      if (const auto pit = providers.find(provider_id); pit != providers.end() && report.result_id) {
        pit->second->pull_result_ids[canonical] = *report.result_id;
      }
      DiagnosticBucketKey key{canonical, provider_id};
      if (report.items.empty()) {
        diagnostic_buckets.erase(key);
      } else {
        diagnostic_buckets[std::move(key)] = report.items;
      }
    }
    NotifyDiagnosticsChanged(canonical);
  }

  void ClearProviderBucketsLocked(std::string_view provider_id) {
    for (auto it = diagnostic_buckets.begin(); it != diagnostic_buckets.end();) {
      if (it->first.provider_id == provider_id) {
        it = diagnostic_buckets.erase(it);
      } else {
        ++it;
      }
    }
  }

  class DiagnosticSinkImpl final : public sdk::DiagnosticSink {
  public:
    explicit DiagnosticSinkImpl(std::weak_ptr<Impl> owner) : owner_(std::move(owner)) {}

    Task<void> OnDiagnosticsUpdatedAsync(std::string provider_id, sdk::DiagnosticsReport report) override {
      if (auto self = owner_.lock()) {
        self->ApplyDiagnosticReport(provider_id, report);
      }
      co_return;
    }

    Task<void> OnDiagnosticsInvalidatedAsync(std::string provider_id, std::vector<std::string> uris) override {
      if (auto self = owner_.lock()) {
        std::vector<std::string> targets = std::move(uris);
        std::optional<TaskScope> scope;
        {
          std::lock_guard lock(self->mutex);
          scope = self->task_scope;
          if (const auto pit = self->providers.find(provider_id); pit != self->providers.end()) {
            auto& entry = *pit->second;
            if (targets.empty()) {
              targets.assign(entry.synced_uris.begin(), entry.synced_uris.end());
            }
            for (const auto& u : targets) {
              entry.pending_ops.push_back(PendingSyncOp{
                  .kind = PendingSyncKind::PullDiagnostics,
                  .uri = NormalizeUri(u),
              });
            }
            if (!entry.pump_running && !entry.pending_ops.empty() && scope) {
              entry.pump_running = true;
              std::weak_ptr<Impl> weak = self;
              scope->Launch([weak, provider_id]() -> Task<void> { co_await PumpProviderQueue(weak, provider_id); });
            }
          }
        }
      }
      co_return;
    }

    Task<void> OnProgressAsync(std::string provider_id, sdk::ProgressUpdate progress) override {
      if (auto self = owner_.lock()) {
        bool changed = false;
        {
          std::lock_guard lock(self->mutex);
          if (const auto pit = self->providers.find(provider_id); pit != self->providers.end()) {
            auto& entry = *pit->second;
            entry.indexing = !progress.done;
            if (progress.done) {
              entry.progress_message.clear();
            } else {
              entry.progress_message = progress.title;
              if (!progress.message.empty()) {
                if (!entry.progress_message.empty()) {
                  entry.progress_message += " · ";
                }
                entry.progress_message += progress.message;
              }
            }
            changed = true;
          }
        }
        if (changed) {
          self->PublishSnapshot();
        }
      }
      co_return;
    }

  private:
    std::weak_ptr<Impl> owner_;
  };

  static Task<bool> EnsureProviderActiveAsync(std::weak_ptr<Impl> weak_impl, const std::string& provider_id,
      const std::string& language_id) {
    auto self = weak_impl.lock();
    if (!self) {
      co_return false;
    }
    std::shared_ptr<sdk::LanguageProvider> provider;
    sdk::LanguageWorkspaceEnv env;
    std::shared_ptr<SingleFlightGate> wait_gate;
    std::shared_ptr<SingleFlightGate> owned_gate;
    {
      std::lock_guard lock(self->mutex);
      const auto pit = self->providers.find(provider_id);
      if (pit == self->providers.end()) {
        co_return false;
      }
      auto& entry = *pit->second;
      if (entry.active) {
        co_return true;
      }
      if (entry.activation_gate) {
        wait_gate = entry.activation_gate;
      } else {
        if (!self->CheckAvailableLocked(entry)) {
          co_return false;
        }
        owned_gate = std::make_shared<SingleFlightGate>();
        entry.activation_gate = owned_gate;
        provider = entry.provider;
        env = self->BuildEnvForLanguageLocked(
            entry,
            language_id.empty() && !entry.descriptor.language_ids.empty()
                ? entry.descriptor.language_ids.front()
                : language_id
        );
      }
    }
    if (wait_gate) {
      const bool ok = co_await RunWorker([wait_gate]() -> bool {
        std::unique_lock lk(wait_gate->mutex);
        wait_gate->cv.wait(lk, [&] { return wait_gate->done; });
        return wait_gate->succeeded;
      });
      co_return ok;
    }
    if (!provider) {
      if (owned_gate) {
        owned_gate->Complete(false);
      }
      co_return false;
    }

    auto sink = std::make_shared<DiagnosticSinkImpl>(weak_impl);
    sdk::Subscription<> sub;
    std::string err;
    try {
      sub = co_await provider->SubscribeEventsAsync(env, std::move(sink));
    } catch (const std::exception& ex) {
      err = ex.what();
    } catch (...) {
      err = "Failed to initialize language provider";
    }

    self = weak_impl.lock();
    if (!self) {
      if (owned_gate) {
        owned_gate->Complete(false);
      }
      co_return false;
    }
    sdk::Subscription<> old_sub;
    const bool ok = err.empty();
    {
      std::lock_guard lock(self->mutex);
      const auto pit = self->providers.find(provider_id);
      if (pit != self->providers.end()) {
        auto& entry = *pit->second;
        if (entry.activation_gate == owned_gate) {
          entry.activation_gate.reset();
        }
        if (ok) {
          const std::uint64_t token = ++entry.session_token;
          if (sub.IsOpen()) {
#if defined(HUXERUI_IDE_HAS_PLUGINKIT)
            sub.OnClosed([weak_impl, provider_id, token](std::optional<huxerui::pluginkit::Error> error) {
              if (!error.has_value()) {
                return;
              }
              const std::string reason = error->what();
#else
            sub.OnClosed([weak_impl, provider_id, token](std::optional<std::string> reason_opt) {
              if (!reason_opt.has_value()) {
                return;
              }
              const std::string& reason = *reason_opt;
#endif
              auto alive = weak_impl.lock();
              if (!alive) {
                return;
              }
              bool updated = false;
              {
                std::lock_guard lock(alive->mutex);
                if (const auto it = alive->providers.find(provider_id); it != alive->providers.end()) {
                  auto& e = *it->second;
                  if (e.session_token == token) {
                    e.active = false;
                    e.indexing = false;
                    e.progress_message.clear();
                    e.synced_uris.clear();
                    e.pull_result_ids.clear();
                    e.last_error = reason;
                    updated = true;
                  }
                }
              }
              if (updated) {
                alive->PublishSnapshot();
              }
            });
          }
          old_sub = std::move(entry.event_subscription);
          entry.event_subscription = std::move(sub);
          entry.active = true;
          entry.active_env = std::move(env);
          entry.last_error.clear();
        } else {
          entry.active = false;
          entry.last_error = std::move(err);
        }
      }
    }
    if (owned_gate) {
      owned_gate->Complete(ok);
    }
    self->PublishSnapshot();
    co_return ok;
  }

  static Task<void> PullDiagnosticsForUriAsync(std::weak_ptr<Impl> weak_impl, const std::string& provider_id,
      const std::string& canonical_uri) {
    auto self = weak_impl.lock();
    if (!self) {
      co_return;
    }
    std::shared_ptr<sdk::LanguageProvider> provider;
    std::optional<std::string> prev_result_id;
    std::uint64_t doc_version = 0;
    {
      std::lock_guard lock(self->mutex);
      const auto pit = self->providers.find(provider_id);
      if (pit == self->providers.end() || !pit->second->active) {
        co_return;
      }
      auto& entry = *pit->second;
      if ((entry.descriptor.capabilities & sdk::LanguageCapabilities::kPullDiagnostics) == 0) {
        co_return;
      }
      provider = entry.provider;
      if (const auto rit = entry.pull_result_ids.find(canonical_uri); rit != entry.pull_result_ids.end()) {
        prev_result_id = rit->second;
      }
    }
    if (self->documents) {
      if (auto doc = self->documents->Find(canonical_uri)) {
        doc_version = doc->version;
      }
    }
    try {
      auto report = co_await provider->PullDiagnosticsAsync(sdk::DiagnosticsRequest{
          .uri = canonical_uri,
          .document_version = doc_version,
          .previous_result_id = std::move(prev_result_id),
      });
      if (auto alive = weak_impl.lock()) {
        if (report.uri.empty()) {
          report.uri = canonical_uri;
        }
        alive->ApplyDiagnosticReport(provider_id, report);
      }
    } catch (...) {
    }
  }

  static Task<bool> EnsureDocumentSyncedAsync(std::weak_ptr<Impl> weak_impl, const std::string& provider_id,
      const std::string& canonical_uri, const std::string& language_id,
      std::optional<std::uint64_t> explicit_version = std::nullopt,
      std::optional<std::string> explicit_text = std::nullopt) {
    if (!co_await EnsureProviderActiveAsync(weak_impl, provider_id, language_id)) {
      co_return false;
    }
    auto self = weak_impl.lock();
    if (!self) {
      co_return false;
    }
    std::shared_ptr<sdk::LanguageProvider> provider;
    std::shared_ptr<SingleFlightGate> wait_gate;
    std::shared_ptr<SingleFlightGate> owned_gate;
    {
      std::lock_guard lock(self->mutex);
      const auto pit = self->providers.find(provider_id);
      if (pit == self->providers.end()) {
        co_return false;
      }
      auto& entry = *pit->second;
      if (entry.synced_uris.contains(canonical_uri)) {
        co_return true;
      }
      if (const auto git = entry.opening_gates.find(canonical_uri); git != entry.opening_gates.end()) {
        wait_gate = git->second;
      } else {
        owned_gate = std::make_shared<SingleFlightGate>();
        entry.opening_gates[canonical_uri] = owned_gate;
        provider = entry.provider;
      }
    }
    if (wait_gate) {
      const bool ok = co_await RunWorker([wait_gate]() -> bool {
        std::unique_lock lk(wait_gate->mutex);
        wait_gate->cv.wait(lk, [&] { return wait_gate->done; });
        return wait_gate->succeeded;
      });
      co_return ok;
    }

    std::uint64_t version = explicit_version.value_or(1U);
    if (self->documents) {
      if (auto doc = self->documents->Find(canonical_uri)) {
        if (doc->is_large_file) {
          {
            std::lock_guard lock(self->mutex);
            if (const auto pit = self->providers.find(provider_id); pit != self->providers.end()) {
              pit->second->opening_gates.erase(canonical_uri);
            }
          }
          owned_gate->Complete(false);
          co_return false;
        }
        if (!explicit_version) {
          version = doc->version;
        }
      }
    }
    std::string text = (explicit_text && !explicit_text->empty()) ? std::move(*explicit_text)
                                                                  : self->ReadDocumentText(canonical_uri);
    bool ok = false;
    bool has_diag_update = false;
    try {
      auto res = co_await provider->DidOpenAsync(canonical_uri, language_id, version, std::move(text));
      ok = true;
      has_diag_update = res.has_diagnostics_update;
    } catch (...) {
      ok = false;
    }
    if (auto alive = weak_impl.lock()) {
      {
        std::lock_guard lock(alive->mutex);
        if (const auto pit = alive->providers.find(provider_id); pit != alive->providers.end()) {
          if (ok) {
            pit->second->synced_uris.insert(canonical_uri);
          }
          pit->second->opening_gates.erase(canonical_uri);
        }
      }
      owned_gate->Complete(ok);
      if (ok && has_diag_update) {
        co_await PullDiagnosticsForUriAsync(weak_impl, provider_id, canonical_uri);
      }
    } else {
      owned_gate->Complete(false);
    }
    co_return ok;
  }

  static Task<void> FlushPendingChangesForUriAsync(std::weak_ptr<Impl> weak_impl, const std::string& provider_id,
      const std::string& canonical_uri) {
    auto self = weak_impl.lock();
    if (!self) {
      co_return;
    }
    std::shared_ptr<sdk::LanguageProvider> provider;
    std::vector<PendingSyncOp> change_ops;
    {
      std::lock_guard lock(self->mutex);
      const auto pit = self->providers.find(provider_id);
      if (pit == self->providers.end()) {
        co_return;
      }
      auto& entry = *pit->second;
      if (!entry.active || !entry.synced_uris.contains(canonical_uri)) {
        co_return;
      }
      provider = entry.provider;
      for (auto it = entry.pending_ops.begin(); it != entry.pending_ops.end();) {
        if (it->kind == PendingSyncKind::Change && it->uri == canonical_uri) {
          change_ops.push_back(std::move(*it));
          it = entry.pending_ops.erase(it);
        } else {
          ++it;
        }
      }
    }
    if (!provider || change_ops.empty()) {
      co_return;
    }
    for (auto& op : change_ops) {
      try {
        (void)co_await provider->DidChangeAsync(op.uri, op.version, std::move(op.changes));
      } catch (...) {
      }
    }
  }

  static Task<void> PumpProviderQueue(std::weak_ptr<Impl> weak_impl, std::string provider_id) {
    for (;;) {
      auto self = weak_impl.lock();
      if (!self) {
        co_return;
      }
      PendingSyncOp op;
      std::shared_ptr<sdk::LanguageProvider> provider;
      bool was_active = false;
      bool already_synced = false;
      std::vector<std::string> supported_langs;
      {
        std::lock_guard lock(self->mutex);
        const auto pit = self->providers.find(provider_id);
        if (pit == self->providers.end()) {
          co_return;
        }
        auto& entry = *pit->second;
        if (entry.pending_ops.empty()) {
          entry.pump_running = false;
          co_return;
        }
        op = std::move(entry.pending_ops.front());
        entry.pending_ops.pop_front();
        provider = entry.provider;
        was_active = entry.active;
        already_synced = entry.synced_uris.contains(op.uri);
        supported_langs = entry.descriptor.language_ids;
      }

      if (op.kind == PendingSyncKind::Reinitialize || op.kind == PendingSyncKind::SyncOpenDocs) {
        if (op.kind == PendingSyncKind::Reinitialize) {
          sdk::Subscription<> old_sub;
          std::vector<std::shared_ptr<LspLanguageAdapter>> doomed_lsps;
          {
            std::lock_guard lock(self->mutex);
            if (const auto pit = self->providers.find(provider_id); pit != self->providers.end()) {
              auto& entry = *pit->second;
              old_sub = std::move(entry.event_subscription);
              if (auto lsp = std::dynamic_pointer_cast<LspLanguageAdapter>(entry.provider)) {
                doomed_lsps.push_back(std::move(lsp));
              }
              entry.active = false;
              entry.indexing = false;
              entry.progress_message.clear();
              entry.synced_uris.clear();
              entry.pull_result_ids.clear();
              self->ClearProviderBucketsLocked(provider_id);
            }
          }
          old_sub = {};
          self->ScheduleLspShutdown(doomed_lsps);
          self->NotifyDiagnosticsChanged(std::string_view{});
        }

        // Open all currently open semantic documents matching this provider if it is still selected.
        if (self->documents) {
          const auto open_docs = self->documents->OpenDocuments();
          for (const auto& doc : open_docs) {
            if (!doc || !self->IsSemanticDocumentUri(doc->uri)) {
              continue;
            }
            bool selected = false;
            {
              std::lock_guard lock(self->mutex);
              const auto targets = self->ResolveTargetProviderIdsLocked(doc->language_id);
              selected = std::find(targets.begin(), targets.end(), provider_id) != targets.end();
            }
            if (selected) {
              (void)co_await EnsureDocumentSyncedAsync(weak_impl, provider_id, doc->uri, doc->language_id);
            }
          }
        }
        continue;
      }

      if (op.kind == PendingSyncKind::Close) {
        if (was_active && already_synced && provider) {
          try {
            co_await provider->DidCloseAsync(op.uri);
          } catch (...) {
          }
        }
        bool cleared = false;
        {
          std::lock_guard lock(self->mutex);
          if (const auto pit = self->providers.find(provider_id); pit != self->providers.end()) {
            pit->second->synced_uris.erase(op.uri);
            pit->second->pull_result_ids.erase(op.uri);
          }
          if (op.clear_bucket_on_close) {
            cleared = self->diagnostic_buckets.erase(DiagnosticBucketKey{op.uri, provider_id}) > 0;
          }
        }
        if (cleared) {
          self->NotifyDiagnosticsChanged(op.uri);
        }
        continue;
      }

      if (op.kind == PendingSyncKind::PullDiagnostics) {
        if (was_active) {
          co_await PullDiagnosticsForUriAsync(weak_impl, provider_id, op.uri);
        }
        continue;
      }

      // Open / Change / Save require an active subscribed provider.
      if (!co_await EnsureProviderActiveAsync(weak_impl, provider_id, op.language_id)) {
        continue;
      }

      // Re-check sync state after activation.
      {
        std::lock_guard lock(self->mutex);
        const auto pit = self->providers.find(provider_id);
        if (pit == self->providers.end()) {
          co_return;
        }
        already_synced = pit->second->synced_uris.contains(op.uri);
      }

      try {
        if (op.kind == PendingSyncKind::Open || !already_synced) {
          (void)co_await EnsureDocumentSyncedAsync(weak_impl, provider_id, op.uri, op.language_id, op.version,
              std::move(op.text));
        } else {
          sdk::DocumentSyncResult sync_res;
          if (op.kind == PendingSyncKind::Change) {
            sync_res = co_await provider->DidChangeAsync(op.uri, op.version, std::move(op.changes));
          } else if (op.kind == PendingSyncKind::Save) {
            sync_res = co_await provider->DidSaveAsync(op.uri, op.version);
          }
          if (sync_res.has_diagnostics_update) {
            co_await PullDiagnosticsForUriAsync(weak_impl, provider_id, op.uri);
          }
        }
      } catch (const std::exception& ex) {
        {
          std::lock_guard lock(self->mutex);
          if (const auto pit = self->providers.find(provider_id); pit != self->providers.end()) {
            pit->second->last_error = ex.what();
          }
        }
        self->PublishSnapshot();
      } catch (...) {
      }
    }
  }

  void EnqueueOpLocked(const std::string& provider_id, PendingSyncOp op) {
    const auto pit = providers.find(provider_id);
    if (pit == providers.end()) {
      return;
    }
    auto& entry = *pit->second;
    entry.pending_ops.push_back(std::move(op));
    if (!entry.pump_running && task_scope) {
      entry.pump_running = true;
      std::weak_ptr<Impl> weak = shared_from_this();
      task_scope->Launch([weak, provider_id]() -> Task<void> { co_await PumpProviderQueue(weak, provider_id); });
    }
  }

  void DeactivateProvidersForLanguageLocked(std::string_view language_id, const std::string& keep_primary_id,
      std::vector<sdk::Subscription<>>& doomed_subs, std::vector<std::shared_ptr<LspLanguageAdapter>>& doomed_lsps,
      bool& cleared_any_bucket) {
    for (auto& [pid, ptr] : providers) {
      auto& entry = *ptr;
      if (entry.descriptor.role != sdk::ProviderRole::Primary ||
          !HandlesLanguage(entry.descriptor, language_id) ||
          pid == keep_primary_id ||
          !entry.active) {
        continue;
      }
      // Keep provider active if it is still the selected primary for another language it serves.
      bool still_needed = false;
      for (const auto& other_lang : entry.descriptor.language_ids) {
        if (other_lang != language_id && ResolvePrimaryIdLocked(other_lang) == pid) {
          still_needed = true;
          break;
        }
      }
      if (still_needed) {
        continue;
      }
      doomed_subs.push_back(std::move(entry.event_subscription));
      if (auto lsp = std::dynamic_pointer_cast<LspLanguageAdapter>(entry.provider)) {
        doomed_lsps.push_back(std::move(lsp));
      }
      entry.active = false;
      entry.indexing = false;
      entry.progress_message.clear();
      entry.synced_uris.clear();
      entry.pull_result_ids.clear();
      entry.pending_ops.clear();
      ClearProviderBucketsLocked(pid);
      cleared_any_bucket = true;
    }
  }
};

LanguageManager::LanguageManager(std::shared_ptr<WorkspaceService> workspace,
    std::shared_ptr<DocumentManager> documents, std::shared_ptr<VfsRegistry> vfs,
    std::shared_ptr<DocumentViewRegistry> document_views, std::shared_ptr<PathIndex> path_index,
    std::optional<TaskScope> task_scope)
    : impl_(std::make_shared<Impl>(std::move(workspace), std::move(documents), std::move(vfs),
          std::move(document_views), std::move(path_index), std::move(task_scope))) {}

LanguageManager::~LanguageManager() {
  std::vector<sdk::Subscription<>> doomed_subs;
  std::vector<std::shared_ptr<SingleFlightGate>> doomed_gates;
  {
    std::lock_guard lock(impl_->mutex);
    for (auto& [_, ptr] : impl_->providers) {
      doomed_subs.push_back(std::move(ptr->event_subscription));
      if (ptr->activation_gate) {
        doomed_gates.push_back(std::move(ptr->activation_gate));
      }
      for (auto& [__, g] : ptr->opening_gates) {
        if (g) {
          doomed_gates.push_back(std::move(g));
        }
      }
      ptr->opening_gates.clear();
      ptr->active = false;
      ptr->synced_uris.clear();
      ptr->pending_ops.clear();
    }
    impl_->diagnostic_buckets.clear();
  }
  for (auto& g : doomed_gates) {
    g->Complete(false);
  }
  doomed_subs.clear();
}

void detail::LanguageInternal::SetLiveTextReader(LanguageManager& manager,
    std::function<std::optional<std::string>(std::string_view uri)> reader) {
  std::lock_guard lock(manager.impl_->mutex);
  manager.impl_->live_text_reader = std::move(reader);
}

bool LanguageManager::IsSemanticDocument(std::string_view uri) const {
  return impl_->IsSemanticDocumentUri(uri);
}

void LanguageManager::RefreshAvailability() {
  std::vector<std::pair<std::string, std::function<bool()>>> probes;
  {
    std::lock_guard lock(impl_->mutex);
    probes.reserve(impl_->providers.size());
    for (const auto& [pid, ptr] : impl_->providers) {
      probes.emplace_back(pid, ptr->availability_probe);
    }
  }

  std::map<std::string, bool, std::less<>> fresh;
  for (const auto& [pid, probe] : probes) {
    fresh[pid] = probe ? probe() : true;
  }

  bool any_changed = false;
  bool cleared = false;
  std::vector<sdk::Subscription<>> doomed_subs;
  std::vector<std::shared_ptr<LspLanguageAdapter>> doomed_lsps;
  {
    std::lock_guard lock(impl_->mutex);
    std::set<std::string, std::less<>> affected_langs;
    for (const auto& [pid, avail] : fresh) {
      if (const auto it = impl_->providers.find(pid); it != impl_->providers.end()) {
        if (it->second->available != avail) {
          it->second->available = avail;
          any_changed = true;
          for (const auto& lang : it->second->descriptor.language_ids) {
            affected_langs.insert(lang);
          }
        }
      }
    }
    for (const auto& lang : affected_langs) {
      const std::string next_primary = impl_->ResolvePrimaryIdLocked(lang);
      impl_->DeactivateProvidersForLanguageLocked(lang, next_primary, doomed_subs, doomed_lsps, cleared);
      if (!next_primary.empty()) {
        impl_->EnqueueOpLocked(next_primary, PendingSyncOp{.kind = PendingSyncKind::SyncOpenDocs});
      }
    }
  }
  doomed_subs.clear();
  impl_->ScheduleLspShutdown(doomed_lsps);
  if (cleared) {
    impl_->NotifyDiagnosticsChanged(std::string_view{});
  } else if (any_changed) {
    impl_->PublishSnapshot();
  }
}

IdeSubscription LanguageManager::SubscribePrimaryOverrideChanged(
    std::function<void(std::string_view language_id, std::string_view override_value)> listener) {
  if (!listener) {
    return {};
  }
  std::uint64_t id = 0;
  {
    std::lock_guard lock(impl_->mutex);
    id = impl_->next_override_listener_id++;
    impl_->override_listeners.emplace(id, std::move(listener));
  }
  std::weak_ptr<Impl> weak = impl_;
  return IdeSubscription([weak, id] {
    if (auto self = weak.lock()) {
      std::lock_guard lock(self->mutex);
      self->override_listeners.erase(id);
    }
  });
}

void LanguageManager::RegisterProvider(sdk::LanguageDescriptor descriptor,
    std::shared_ptr<sdk::LanguageProvider> provider, std::string plugin_id, std::function<bool()> availability_probe) {
  if (!provider || descriptor.provider_id.empty()) {
    return;
  }
  const bool initial_available = availability_probe ? availability_probe() : true;
  const std::string pid = descriptor.provider_id;
  const sdk::ProviderRole role = descriptor.role;
  const std::vector<std::string> lang_ids = descriptor.language_ids;
  std::vector<sdk::Subscription<>> doomed_subs;
  std::vector<std::shared_ptr<LspLanguageAdapter>> doomed_lsps;
  bool cleared = false;
  {
    std::lock_guard lock(impl_->mutex);
    if (const auto it = impl_->providers.find(pid); it != impl_->providers.end()) {
      doomed_subs.push_back(std::move(it->second->event_subscription));
      if (auto lsp = std::dynamic_pointer_cast<LspLanguageAdapter>(it->second->provider)) {
        doomed_lsps.push_back(std::move(lsp));
      }
      impl_->ClearProviderBucketsLocked(pid);
      cleared = true;
    }
    auto entry = std::make_shared<RegisteredProviderEntry>();
    entry->descriptor = std::move(descriptor);
    entry->provider = std::move(provider);
    entry->plugin_id = std::move(plugin_id);
    entry->availability_probe = std::move(availability_probe);
    entry->available = initial_available;
    if (auto* lsp = dynamic_cast<LspLanguageAdapter*>(entry->provider.get())) {
      if (impl_->task_scope) {
        detail::LanguageInternal::BindAdapterTaskScope(*lsp, *impl_->task_scope);
      }
      std::weak_ptr<Impl> weak = impl_;
      detail::LanguageInternal::SetAdapterDecorationsRefreshCallback(
          *lsp,
          [weak](detail::LanguageDecorationRefreshKind kind) {
            if (auto self = weak.lock()) {
              self->NotifyDecorationsRefresh(kind);
            }
          }
      );
    }
    impl_->providers.insert_or_assign(pid, std::move(entry));

    if (initial_available) {
      bool should_sync_open_docs = (role == sdk::ProviderRole::Supplement);
      if (role == sdk::ProviderRole::Primary) {
        for (const auto& lang : lang_ids) {
          if (impl_->ResolvePrimaryIdLocked(lang) == pid) {
            impl_->DeactivateProvidersForLanguageLocked(lang, pid, doomed_subs, doomed_lsps, cleared);
            should_sync_open_docs = true;
          }
        }
      }
      if (should_sync_open_docs) {
        impl_->EnqueueOpLocked(pid, PendingSyncOp{.kind = PendingSyncKind::SyncOpenDocs});
      }
    }
  }
  doomed_subs.clear();
  impl_->ScheduleLspShutdown(doomed_lsps);
  if (cleared) {
    impl_->NotifyDiagnosticsChanged(std::string_view{});
  } else {
    impl_->PublishSnapshot();
  }
}

bool LanguageManager::UnregisterProvider(std::string_view provider_id) {
  bool removed = false;
  sdk::Subscription<> doomed_sub;
  std::vector<std::shared_ptr<LspLanguageAdapter>> doomed_lsps;
  {
    std::lock_guard lock(impl_->mutex);
    if (const auto it = impl_->providers.find(provider_id); it != impl_->providers.end()) {
      doomed_sub = std::move(it->second->event_subscription);
      if (auto lsp = std::dynamic_pointer_cast<LspLanguageAdapter>(it->second->provider)) {
        doomed_lsps.push_back(std::move(lsp));
      }
      impl_->ClearProviderBucketsLocked(provider_id);
      impl_->providers.erase(it);
      removed = true;
    }
  }
  doomed_sub = {};
  impl_->ScheduleLspShutdown(doomed_lsps);
  if (removed) {
    impl_->NotifyDiagnosticsChanged(std::string_view{});
  }
  return removed;
}

std::size_t LanguageManager::UnregisterPlugin(std::string_view plugin_id) {
  if (plugin_id.empty()) {
    return 0;
  }
  std::vector<std::string> doomed_ids;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& [pid, ptr] : impl_->providers) {
      if (ptr->plugin_id == plugin_id) {
        doomed_ids.push_back(pid);
      }
    }
  }
  std::size_t removed = 0;
  for (const auto& pid : doomed_ids) {
    if (UnregisterProvider(pid)) {
      ++removed;
    }
  }
  return removed;
}

std::vector<sdk::LanguageDescriptor> LanguageManager::RegisteredProviders() const {
  std::vector<sdk::LanguageDescriptor> out;
  {
    std::lock_guard lock(impl_->mutex);
    out.reserve(impl_->providers.size());
    for (const auto& [_, ptr] : impl_->providers) {
      out.push_back(ptr->descriptor);
    }
  }
  std::sort(out.begin(), out.end(), [](const sdk::LanguageDescriptor& a, const sdk::LanguageDescriptor& b) {
    if (a.priority != b.priority) {
      return a.priority > b.priority;
    }
    return a.provider_id < b.provider_id;
  });
  return out;
}

std::optional<sdk::LanguageDescriptor> LanguageManager::ActivePrimaryForLanguage(std::string_view language_id) const {
  std::lock_guard lock(impl_->mutex);
  const std::string pid = impl_->ResolvePrimaryIdLocked(language_id);
  if (pid.empty()) {
    return std::nullopt;
  }
  if (const auto it = impl_->providers.find(pid); it != impl_->providers.end()) {
    return it->second->descriptor;
  }
  return std::nullopt;
}

void LanguageManager::SetPrimaryOverride(std::string language_id, std::string provider_id_or_auto) {
  if (language_id.empty()) {
    return;
  }
  std::vector<std::pair<std::string, std::function<bool()>>> probes;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& [pid, ptr] : impl_->providers) {
      if (HandlesLanguage(ptr->descriptor, language_id)) {
        probes.emplace_back(pid, ptr->availability_probe);
      }
    }
  }
  std::map<std::string, bool, std::less<>> fresh;
  for (const auto& [pid, probe] : probes) {
    fresh[pid] = probe ? probe() : true;
  }

  const std::string effective =
      (provider_id_or_auto.empty() || provider_id_or_auto == "auto") ? std::string("auto") : provider_id_or_auto;
  std::vector<sdk::Subscription<>> doomed_subs;
  std::vector<std::shared_ptr<LspLanguageAdapter>> doomed_lsps;
  std::vector<std::function<void(std::string_view, std::string_view)>> listeners;
  bool cleared = false;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& [pid, avail] : fresh) {
      if (const auto it = impl_->providers.find(pid); it != impl_->providers.end()) {
        it->second->available = avail;
      }
    }
    if (effective == "auto") {
      impl_->primary_overrides.erase(language_id);
    } else {
      impl_->primary_overrides[language_id] = effective;
    }
    const std::string next_primary = impl_->ResolvePrimaryIdLocked(language_id);
    impl_->DeactivateProvidersForLanguageLocked(language_id, next_primary, doomed_subs, doomed_lsps, cleared);
    if (!next_primary.empty()) {
      impl_->EnqueueOpLocked(next_primary, PendingSyncOp{.kind = PendingSyncKind::SyncOpenDocs});
    }
    listeners.reserve(impl_->override_listeners.size());
    for (const auto& [_, fn] : impl_->override_listeners) {
      if (fn) {
        listeners.push_back(fn);
      }
    }
  }
  doomed_subs.clear();
  impl_->ScheduleLspShutdown(doomed_lsps);
  if (cleared) {
    impl_->NotifyDiagnosticsChanged(std::string_view{});
  } else {
    impl_->PublishSnapshot();
  }
  for (auto& fn : listeners) {
    fn(language_id, effective);
  }
}

std::string LanguageManager::PrimaryOverrideForLanguage(std::string_view language_id) const {
  std::lock_guard lock(impl_->mutex);
  if (const auto it = impl_->primary_overrides.find(language_id); it != impl_->primary_overrides.end()) {
    return it->second;
  }
  return "auto";
}

void LanguageManager::SetInlayHintsEnabled(bool enabled) {
  impl_->inlay_hints_enabled_cell.Set(enabled);
}

bool LanguageManager::IsInlayHintsEnabled() const noexcept {
  return impl_->inlay_hints_enabled_cell.Get();
}

State<bool> LanguageManager::ObservableInlayHintsEnabled() const {
  return impl_->inlay_hints_enabled_cell.Observable();
}

void LanguageManager::SetSemanticHighlightingEnabled(bool enabled) {
  impl_->semantic_highlighting_enabled_cell.Set(enabled);
}

bool LanguageManager::IsSemanticHighlightingEnabled() const noexcept {
  return impl_->semantic_highlighting_enabled_cell.Get();
}

State<bool> LanguageManager::ObservableSemanticHighlightingEnabled() const {
  return impl_->semantic_highlighting_enabled_cell.Observable();
}

void detail::LanguageInternal::UpdateWorkspaceEnvs(LanguageManager& manager,
    std::vector<sdk::LanguageWorkspaceEnv> envs) {
  auto& impl_ = manager.impl_;
  std::set<std::string, std::less<>> changed_providers;
  {
    std::lock_guard lock(impl_->mutex);
    // Keep the first (active / highest-priority project) environment reported for each language.
    std::map<std::string, sdk::LanguageWorkspaceEnv, std::less<>> merged;
    for (auto& env : envs) {
      if (env.language_id.empty()) {
        continue;
      }
      merged.try_emplace(env.language_id, std::move(env));
    }
    for (auto& [lang, env] : merged) {
      const auto prev = impl_->workspace_envs.find(lang);
      const bool env_changed = (prev == impl_->workspace_envs.end() || prev->second != env);
      impl_->workspace_envs.insert_or_assign(lang, std::move(env));
      if (env_changed) {
        for (const auto& [pid, ptr] : impl_->providers) {
          if (ptr->active && HandlesLanguage(ptr->descriptor, lang)) {
            changed_providers.insert(pid);
          }
        }
      }
    }
    for (const auto& pid : changed_providers) {
      impl_->EnqueueOpLocked(pid, PendingSyncOp{.kind = PendingSyncKind::Reinitialize});
    }
  }
}

void detail::LanguageInternal::HandleDocumentEvent(LanguageManager& manager, const DocumentEvent& event) {
  auto& impl_ = manager.impl_;
  if (event.is_synthetic || event.is_large_file || event.language_id.empty() ||
      !impl_->IsSemanticDocumentUri(event.uri)) {
    return;
  }
  if (event.kind == DocumentEventKind::DidActivate) {
    return;
  }
  const std::string canonical = NormalizeUri(event.uri);
  bool clear_on_close = false;
  if (event.kind == DocumentEventKind::DidClose) {
    clear_on_close = canonical.starts_with("memory://") || !impl_->workspace ||
                     impl_->workspace->Snapshot().folders.empty();
  }
  std::string initial_text;
  if (event.kind == DocumentEventKind::DidOpen) {
    initial_text = impl_->ReadDocumentText(canonical);
  }

  std::lock_guard lock(impl_->mutex);
  const auto targets = impl_->ResolveTargetProviderIdsLocked(event.language_id);
  for (const auto& pid : targets) {
    PendingSyncOp op;
    op.uri = canonical;
    op.language_id = event.language_id;
    op.version = event.version;
    switch (event.kind) {
      case DocumentEventKind::DidOpen:
        op.kind = PendingSyncKind::Open;
        op.text = initial_text;
        break;
      case DocumentEventKind::DidChange:
        op.kind = PendingSyncKind::Change;
        op.changes = event.changes;
        break;
      case DocumentEventKind::DidSave:
        op.kind = PendingSyncKind::Save;
        break;
      case DocumentEventKind::DidClose:
        op.kind = PendingSyncKind::Close;
        op.clear_bucket_on_close = clear_on_close;
        break;
      case DocumentEventKind::DidActivate:
        continue;
    }
    impl_->EnqueueOpLocked(pid, std::move(op));
  }
}

void detail::LanguageInternal::ResetForWorkspaceChange(LanguageManager& manager) {
  auto& impl_ = manager.impl_;
  std::vector<sdk::Subscription<>> doomed_subs;
  std::vector<std::shared_ptr<LspLanguageAdapter>> doomed_lsps;
  {
    std::lock_guard lock(impl_->mutex);
    for (auto& [_, ptr] : impl_->providers) {
      doomed_subs.push_back(std::move(ptr->event_subscription));
      if (auto lsp = std::dynamic_pointer_cast<LspLanguageAdapter>(ptr->provider)) {
        doomed_lsps.push_back(std::move(lsp));
      }
      ptr->active = false;
      ptr->indexing = false;
      ptr->progress_message.clear();
      ptr->last_error.clear();
      ptr->synced_uris.clear();
      ptr->pull_result_ids.clear();
      ptr->pending_ops.clear();
    }
    impl_->workspace_envs.clear();
    impl_->diagnostic_buckets.clear();
    impl_->workspace_edit_undo_stack.clear();
  }
  doomed_subs.clear();
  impl_->ScheduleLspShutdown(doomed_lsps);
  impl_->NotifyDiagnosticsChanged(std::string_view{});
  impl_->NotifyUndoStackChanged(false);
}

Task<void> LanguageManager::RestartLanguageAsync(std::string language_id) {
  std::string primary_id;
  {
    std::lock_guard lock(impl_->mutex);
    primary_id = impl_->ResolvePrimaryIdLocked(language_id);
    if (!primary_id.empty()) {
      impl_->EnqueueOpLocked(primary_id, PendingSyncOp{.kind = PendingSyncKind::Reinitialize});
    }
  }
  if (primary_id.empty()) {
    co_return;
  }
  // If no task scope is bound (headless direct calls), pump inline.
  bool run_inline = false;
  {
    std::lock_guard lock(impl_->mutex);
    if (!impl_->task_scope) {
      if (const auto pit = impl_->providers.find(primary_id); pit != impl_->providers.end() && !pit->second->pump_running) {
        pit->second->pump_running = true;
        run_inline = true;
      }
    }
  }
  if (run_inline) {
    co_await Impl::PumpProviderQueue(impl_, primary_id);
  }
}

std::vector<std::string> LanguageManager::TriggerCharactersForLanguage(std::string_view language_id) const {
  std::shared_ptr<sdk::LanguageProvider> provider;
  std::vector<std::string> descriptor_triggers;
  {
    std::lock_guard lock(impl_->mutex);
    const std::string pid = impl_->ResolvePrimaryIdLocked(language_id);
    if (const auto it = impl_->providers.find(pid); it != impl_->providers.end()) {
      provider = it->second->provider;
      descriptor_triggers = it->second->descriptor.trigger_characters;
    }
  }
  std::set<std::string, std::less<>> merged;
  for (const auto& ch : descriptor_triggers) {
    if (!ch.empty()) {
      merged.insert(ch);
    }
  }
  if (const auto* lsp = dynamic_cast<const LspLanguageAdapter*>(provider.get())) {
    for (const auto& ch : lsp->TriggerCharacters()) {
      if (!ch.empty()) {
        merged.insert(ch);
      }
    }
  }
  if (merged.empty()) {
    return {"."};
  }
  return std::vector<std::string>(merged.begin(), merged.end());
}

std::vector<std::string> LanguageManager::SignatureTriggerCharactersForLanguage(std::string_view language_id) const {
  std::shared_ptr<sdk::LanguageProvider> provider;
  {
    std::lock_guard lock(impl_->mutex);
    const std::string pid = impl_->ResolvePrimaryIdLocked(language_id);
    if (const auto it = impl_->providers.find(pid); it != impl_->providers.end()) {
      provider = it->second->provider;
    }
  }
  if (const auto* lsp = dynamic_cast<const LspLanguageAdapter*>(provider.get())) {
    auto trigs = lsp->SignatureTriggerCharacters();
    if (!trigs.empty()) {
      return trigs;
    }
  }
  return {"(", ","};
}

// Semantic Query Facade

Task<detail::DetailedCompletionResult> detail::LanguageInternal::CompleteDetailedAsync(LanguageManager& manager,
    std::string uri, TextPosition position, int trigger_kind, std::optional<std::string> trigger_character) {
  detail::DetailedCompletionResult empty;
  const std::string canonical = NormalizeUri(uri);
  const auto doc = manager.impl_->documents ? manager.impl_->documents->Find(canonical) : nullptr;
  if (!doc || !manager.impl_->IsSemanticDocumentUri(canonical)) {
    co_return empty;
  }
  std::string primary_id;
  std::shared_ptr<sdk::LanguageProvider> provider;
  {
    std::lock_guard lock(manager.impl_->mutex);
    primary_id = manager.impl_->ResolvePrimaryIdLocked(doc->language_id);
    if (const auto it = manager.impl_->providers.find(primary_id); it != manager.impl_->providers.end()) {
      provider = it->second->provider;
    }
  }
  if (!provider || !co_await LanguageManager::Impl::EnsureDocumentSyncedAsync(manager.impl_, primary_id, canonical,
      doc->language_id)) {
    co_return empty;
  }
  co_await LanguageManager::Impl::FlushPendingChangesForUriAsync(manager.impl_, primary_id, canonical);
  try {
    if (auto* lsp = dynamic_cast<LspLanguageAdapter*>(provider.get())) {
      co_return co_await TryAdapterCompleteDetailedAsync(*lsp, canonical, position, trigger_kind,
          std::move(trigger_character));
    }
    auto items = co_await provider->CompleteAsync(canonical, position, std::move(trigger_character));
    detail::DetailedCompletionResult res;
    res.provider_id = primary_id;
    res.items.reserve(items.size());
    for (auto& it : items) {
      res.items.push_back(detail::DetailedCompletionItem{.item = std::move(it)});
    }
    co_return res;
  } catch (...) {
    co_return empty;
  }
}

Task<std::optional<detail::ResolvedCompletionDetails>> detail::LanguageInternal::ResolveCompletionItemAsync(
    LanguageManager& manager, std::string provider_id, std::string raw_item_json) {
  std::shared_ptr<sdk::LanguageProvider> provider;
  {
    std::lock_guard lock(manager.impl_->mutex);
    if (const auto it = manager.impl_->providers.find(provider_id); it != manager.impl_->providers.end()) {
      provider = it->second->provider;
    }
  }
  if (auto* lsp = dynamic_cast<LspLanguageAdapter*>(provider.get())) {
    try {
      co_return co_await ResolveAdapterCompletionItemAsync(*lsp, std::move(raw_item_json));
    } catch (...) {
    }
  }
  co_return std::nullopt;
}

Task<std::vector<sdk::CompletionItem>> LanguageManager::CompleteAsync(std::string uri, TextPosition position,
    std::optional<std::string> trigger_character) {
  const int kind = (trigger_character && !trigger_character->empty()) ? 2 : 1;
  auto detailed = co_await detail::LanguageInternal::CompleteDetailedAsync(*this, std::move(uri), position, kind,
      std::move(trigger_character));
  std::vector<sdk::CompletionItem> out;
  out.reserve(detailed.items.size());
  for (auto& entry : detailed.items) {
    out.push_back(std::move(entry.item));
  }
  co_return out;
}

Task<std::optional<sdk::HoverInfo>> LanguageManager::HoverAsync(std::string uri, TextPosition position) {
  const std::string canonical = NormalizeUri(uri);
  const auto doc = impl_->documents ? impl_->documents->Find(canonical) : nullptr;
  if (!doc || !impl_->IsSemanticDocumentUri(canonical)) {
    co_return std::nullopt;
  }
  std::string primary_id;
  std::shared_ptr<sdk::LanguageProvider> provider;
  {
    std::lock_guard lock(impl_->mutex);
    primary_id = impl_->ResolvePrimaryIdLocked(doc->language_id);
    if (const auto it = impl_->providers.find(primary_id); it != impl_->providers.end()) {
      provider = it->second->provider;
    }
  }
  if (!provider || !co_await Impl::EnsureDocumentSyncedAsync(impl_, primary_id, canonical, doc->language_id)) {
    co_return std::nullopt;
  }
  try {
    co_return co_await provider->HoverAsync(canonical, position);
  } catch (...) {
    co_return std::nullopt;
  }
}

Task<std::vector<sdk::Location>> LanguageManager::DefinitionAsync(std::string uri, TextPosition position) {
  const std::string canonical = NormalizeUri(uri);
  const auto doc = impl_->documents ? impl_->documents->Find(canonical) : nullptr;
  if (!doc || !impl_->IsSemanticDocumentUri(canonical)) {
    co_return std::vector<sdk::Location>{};
  }
  std::string primary_id;
  std::shared_ptr<sdk::LanguageProvider> provider;
  {
    std::lock_guard lock(impl_->mutex);
    primary_id = impl_->ResolvePrimaryIdLocked(doc->language_id);
    if (const auto it = impl_->providers.find(primary_id); it != impl_->providers.end()) {
      provider = it->second->provider;
    }
  }
  if (!provider || !co_await Impl::EnsureDocumentSyncedAsync(impl_, primary_id, canonical, doc->language_id)) {
    co_return std::vector<sdk::Location>{};
  }
  try {
    co_return co_await provider->DefinitionAsync(canonical, position);
  } catch (...) {
    co_return std::vector<sdk::Location>{};
  }
}

Task<std::vector<sdk::Location>> LanguageManager::ImplementationAsync(std::string uri, TextPosition position) {
  const std::string canonical = NormalizeUri(uri);
  const auto doc = impl_->documents ? impl_->documents->Find(canonical) : nullptr;
  if (!doc || !impl_->IsSemanticDocumentUri(canonical)) {
    co_return std::vector<sdk::Location>{};
  }
  std::string primary_id;
  std::shared_ptr<sdk::LanguageProvider> provider;
  {
    std::lock_guard lock(impl_->mutex);
    primary_id = impl_->ResolvePrimaryIdLocked(doc->language_id);
    if (const auto it = impl_->providers.find(primary_id); it != impl_->providers.end()) {
      provider = it->second->provider;
    }
  }
  if (!provider || !co_await Impl::EnsureDocumentSyncedAsync(impl_, primary_id, canonical, doc->language_id)) {
    co_return std::vector<sdk::Location>{};
  }
  try {
    co_return co_await provider->ImplementationAsync(canonical, position);
  } catch (...) {
    co_return std::vector<sdk::Location>{};
  }
}

Task<std::vector<sdk::Location>> LanguageManager::TypeDefinitionAsync(std::string uri, TextPosition position) {
  const std::string canonical = NormalizeUri(uri);
  const auto doc = impl_->documents ? impl_->documents->Find(canonical) : nullptr;
  if (!doc || !impl_->IsSemanticDocumentUri(canonical)) {
    co_return std::vector<sdk::Location>{};
  }
  std::string primary_id;
  std::shared_ptr<sdk::LanguageProvider> provider;
  {
    std::lock_guard lock(impl_->mutex);
    primary_id = impl_->ResolvePrimaryIdLocked(doc->language_id);
    if (const auto it = impl_->providers.find(primary_id); it != impl_->providers.end()) {
      provider = it->second->provider;
    }
  }
  if (!provider || !co_await Impl::EnsureDocumentSyncedAsync(impl_, primary_id, canonical, doc->language_id)) {
    co_return std::vector<sdk::Location>{};
  }
  try {
    co_return co_await provider->TypeDefinitionAsync(canonical, position);
  } catch (...) {
    co_return std::vector<sdk::Location>{};
  }
}

Task<std::optional<std::string>> LanguageManager::SwitchSourceHeaderAsync(std::string uri) {
  const std::string canonical = NormalizeUri(uri);
  if (canonical.empty()) {
    co_return std::nullopt;
  }

  // First ask the active language server (e.g. clangd/clice textDocument/switchSourceHeader).
  if (const auto doc = impl_->documents ? impl_->documents->Find(canonical) : nullptr;
      doc && impl_->IsSemanticDocumentUri(canonical)) {
    std::string primary_id;
    std::shared_ptr<sdk::LanguageProvider> provider;
    {
      std::lock_guard lock(impl_->mutex);
      primary_id = impl_->ResolvePrimaryIdLocked(doc->language_id);
      if (const auto it = impl_->providers.find(primary_id); it != impl_->providers.end()) {
        provider = it->second->provider;
      }
    }
    if (provider && co_await Impl::EnsureDocumentSyncedAsync(impl_, primary_id, canonical, doc->language_id)) {
      try {
        if (auto switched = co_await provider->SwitchSourceHeaderAsync(canonical); switched && !switched->empty()) {
          const std::string norm = NormalizeUri(*switched);
          if (!norm.empty() && norm != canonical) {
            co_return norm;
          }
        }
      } catch (...) {
      }
    }
  }

  // Heuristic sibling/mirror fallback for C/C++/Objective-C files when LSP is inactive or unavailable.
  auto lower_ascii = [](std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char ch : s) {
      out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
  };
  auto split_segments = [](std::string_view rel) {
    std::vector<std::string> segs;
    std::size_t pos = 0;
    while (pos < rel.size()) {
      const std::size_t sep = rel.find_first_of("/\\", pos);
      const std::string_view part =
          (sep == std::string_view::npos) ? rel.substr(pos) : rel.substr(pos, sep - pos);
      if (!part.empty()) {
        segs.emplace_back(part);
      }
      if (sep == std::string_view::npos) {
        break;
      }
      pos = sep + 1;
    }
    return segs;
  };

  constexpr std::array<std::string_view, 6> kHeaderExts{"h", "hpp", "hh", "hxx", "inl", "tpp"};
  constexpr std::array<std::string_view, 6> kSourceExts{"cpp", "cc", "cxx", "c", "mm", "m"};

  const std::string cur_ext = ExtractExtension(canonical);
  const bool is_header = std::find(kHeaderExts.begin(), kHeaderExts.end(), cur_ext) != kHeaderExts.end();
  const bool is_source = !is_header && (std::find(kSourceExts.begin(), kSourceExts.end(), cur_ext) != kSourceExts.end());
  if (!is_header && !is_source) {
    co_return std::nullopt;
  }

  const std::vector<std::string_view> target_exts =
      is_header ? std::vector<std::string_view>{"cpp", "cc", "cxx", "c", "mm", "m"}
                : std::vector<std::string_view>{"h", "hpp", "hh", "hxx", "inl"};

  const std::size_t last_slash = canonical.find_last_of('/');
  if (last_slash == std::string::npos || last_slash + 1 >= canonical.size()) {
    co_return std::nullopt;
  }
  const std::string parent_uri = canonical.substr(0, last_slash);
  const std::string filename = canonical.substr(last_slash + 1);
  const std::size_t dot_pos = filename.rfind('.');
  if (dot_pos == std::string::npos || dot_pos == 0) {
    co_return std::nullopt;
  }
  const std::string stem = filename.substr(0, dot_pos);
  const std::string stem_lower = lower_ascii(stem);

  auto try_local_exists = [](const std::filesystem::path& p) -> std::optional<std::string> {
    std::error_code ec;
    if (std::filesystem::is_regular_file(p, ec)) {
      return LocalPathToUri(p.lexically_normal().string());
    }
    return std::nullopt;
  };

  // Priority 1: Same-directory sibling file.
  const auto local_opt = UriToLocalPath(canonical);
  if (local_opt) {
    const std::filesystem::path dir = std::filesystem::path(*local_opt).parent_path();
    for (std::string_view ext : target_exts) {
      if (auto found = try_local_exists(dir / (stem + "." + std::string(ext))); found && *found != canonical) {
        co_return found;
      }
    }
  } else if (impl_->vfs) {
    for (std::string_view ext : target_exts) {
      const std::string cand_uri = NormalizeUri(parent_uri + "/" + stem + "." + std::string(ext));
      if (cand_uri == canonical) {
        continue;
      }
      auto resolved = co_await impl_->vfs->ResolveAsync(cand_uri);
      if (resolved.Succeeded() && resolved.Value()) {
        auto st = co_await resolved.Value()->StatAsync();
        if (st.Succeeded() && st.Value().kind == VirtualFileKind::File) {
          co_return cand_uri;
        }
      }
    }
  }

  // Priority 2: Workspace PathIndex search (handles include/<pkg>/foo.h <-> src/core/foo.cpp).
  if (impl_->path_index) {
    const auto all_files = impl_->path_index->AllFiles();
    std::string cur_rel;
    for (const auto& entry : all_files) {
      if (NormalizeUri(entry.uri) == canonical) {
        cur_rel = entry.relative_path;
        break;
      }
    }
    const auto cur_segs = split_segments(cur_rel);
    std::vector<std::string> cur_dirs;
    if (cur_segs.size() > 1) {
      cur_dirs.assign(cur_segs.begin(), cur_segs.end() - 1);
    }

    int best_score = -1;
    std::string best_uri;
    for (const auto& entry : all_files) {
      const std::string cand_uri = NormalizeUri(entry.uri);
      if (cand_uri == canonical) {
        continue;
      }
      const std::string cand_ext = ExtractExtension(entry.file_name);
      const auto ext_it = std::find(target_exts.begin(), target_exts.end(), cand_ext);
      if (ext_it == target_exts.end()) {
        continue;
      }
      const std::size_t cand_dot = entry.file_name.rfind('.');
      if (cand_dot == std::string::npos || cand_dot == 0) {
        continue;
      }
      const std::string cand_stem = entry.file_name.substr(0, cand_dot);
      if (lower_ascii(cand_stem) != stem_lower) {
        continue;
      }

      int score = 100 - static_cast<int>(ext_it - target_exts.begin()) * 4;
      if (cand_stem == stem) {
        score += 40;
      }
      const auto cand_segs = split_segments(entry.relative_path);
      std::vector<std::string> cand_dirs;
      if (cand_segs.size() > 1) {
        cand_dirs.assign(cand_segs.begin(), cand_segs.end() - 1);
      }
      if (!cur_dirs.empty() && cand_dirs == cur_dirs) {
        score += 1000;
      } else if (!cur_dirs.empty() && !cand_dirs.empty()) {
        // Count shared trailing directory components (e.g. include/a/b/foo.h <-> src/a/b/foo.cpp).
        std::size_t shared_tail = 0;
        while (shared_tail < cur_dirs.size() && shared_tail < cand_dirs.size() &&
               lower_ascii(cur_dirs[cur_dirs.size() - 1 - shared_tail]) ==
                   lower_ascii(cand_dirs[cand_dirs.size() - 1 - shared_tail])) {
          ++shared_tail;
        }
        score += static_cast<int>(shared_tail) * 200;
        const std::string cur_top = lower_ascii(cur_dirs.front());
        const std::string cand_top = lower_ascii(cand_dirs.front());
        const bool mirror_top =
            ((cur_top == "include" || cur_top == "inc") && (cand_top == "src" || cand_top == "source" || cand_top == "lib")) ||
            ((cand_top == "include" || cand_top == "inc") && (cur_top == "src" || cur_top == "source" || cur_top == "lib"));
        if (mirror_top) {
          score += 120;
        }
      }
      if (score > best_score) {
        best_score = score;
        best_uri = cand_uri;
      }
    }
    if (!best_uri.empty()) {
      co_return best_uri;
    }
  }

  // Priority 3: Direct local include/ <-> src/ path substitution (works in SingleFile mode too).
  if (local_opt) {
    std::string normalized_local = *local_opt;
    std::replace(normalized_local.begin(), normalized_local.end(), '\\', '/');
    const std::filesystem::path dir = std::filesystem::path(*local_opt).parent_path();
    std::vector<std::filesystem::path> candidate_dirs;
    const std::array<std::pair<std::string_view, std::string_view>, 4> swaps{{
        {"/include/", "/src/"},
        {"/inc/", "/src/"},
        {"/src/", "/include/"},
        {"/src/", "/inc/"},
    }};
    for (const auto& [from, to] : swaps) {
      if (const std::size_t idx = normalized_local.rfind(from); idx != std::string::npos) {
        std::string swapped = normalized_local.substr(0, idx) + std::string(to) +
                              normalized_local.substr(idx + from.size());
        candidate_dirs.push_back(std::filesystem::path(swapped).parent_path());
      }
    }
    candidate_dirs.push_back(dir.parent_path() / (is_header ? "src" : "include"));
    for (const auto& cand_dir : candidate_dirs) {
      for (std::string_view ext : target_exts) {
        if (auto found = try_local_exists(cand_dir / (stem + "." + std::string(ext))); found && *found != canonical) {
          co_return found;
        }
      }
    }
  }

  co_return std::nullopt;
}

Task<std::vector<sdk::CallHierarchyItem>> LanguageManager::PrepareCallHierarchyAsync(std::string uri,
    TextPosition position) {
  const std::string canonical = NormalizeUri(uri);
  const auto doc = impl_->documents ? impl_->documents->Find(canonical) : nullptr;
  if (!doc || !impl_->IsSemanticDocumentUri(canonical)) {
    co_return std::vector<sdk::CallHierarchyItem>{};
  }
  std::string primary_id;
  std::shared_ptr<sdk::LanguageProvider> provider;
  {
    std::lock_guard lock(impl_->mutex);
    primary_id = impl_->ResolvePrimaryIdLocked(doc->language_id);
    if (const auto it = impl_->providers.find(primary_id); it != impl_->providers.end()) {
      provider = it->second->provider;
    }
  }
  if (!provider || !co_await Impl::EnsureDocumentSyncedAsync(impl_, primary_id, canonical, doc->language_id)) {
    co_return std::vector<sdk::CallHierarchyItem>{};
  }
  try {
    co_return co_await provider->PrepareCallHierarchyAsync(canonical, position);
  } catch (...) {
    co_return std::vector<sdk::CallHierarchyItem>{};
  }
}

Task<std::vector<sdk::CallHierarchyCall>> LanguageManager::IncomingCallsAsync(sdk::CallHierarchyItem item) {
  const std::string canonical = NormalizeUri(item.uri);
  if (canonical.empty()) {
    co_return std::vector<sdk::CallHierarchyCall>{};
  }
  item.uri = canonical;
  const auto doc = impl_->documents ? impl_->documents->Find(canonical) : nullptr;
  const std::string lang_id = doc
                                  ? doc->language_id
                                  : (impl_->documents ? impl_->documents->DetectLanguageForPath(canonical)
                                                      : DocumentManager::DetectLanguageId(canonical));
  std::string primary_id;
  std::shared_ptr<sdk::LanguageProvider> provider;
  {
    std::lock_guard lock(impl_->mutex);
    primary_id = impl_->ResolvePrimaryIdLocked(lang_id);
    if (const auto it = impl_->providers.find(primary_id); it != impl_->providers.end()) {
      provider = it->second->provider;
    }
  }
  if (!provider) {
    co_return std::vector<sdk::CallHierarchyCall>{};
  }
  const bool ready = doc ? co_await Impl::EnsureDocumentSyncedAsync(impl_, primary_id, canonical, lang_id)
                         : co_await Impl::EnsureProviderActiveAsync(impl_, primary_id, lang_id);
  if (!ready) {
    co_return std::vector<sdk::CallHierarchyCall>{};
  }
  try {
    co_return co_await provider->IncomingCallsAsync(std::move(item));
  } catch (...) {
    co_return std::vector<sdk::CallHierarchyCall>{};
  }
}

Task<std::vector<sdk::CallHierarchyCall>> LanguageManager::OutgoingCallsAsync(sdk::CallHierarchyItem item) {
  const std::string canonical = NormalizeUri(item.uri);
  if (canonical.empty()) {
    co_return std::vector<sdk::CallHierarchyCall>{};
  }
  item.uri = canonical;
  const auto doc = impl_->documents ? impl_->documents->Find(canonical) : nullptr;
  const std::string lang_id = doc
                                  ? doc->language_id
                                  : (impl_->documents ? impl_->documents->DetectLanguageForPath(canonical)
                                                      : DocumentManager::DetectLanguageId(canonical));
  std::string primary_id;
  std::shared_ptr<sdk::LanguageProvider> provider;
  {
    std::lock_guard lock(impl_->mutex);
    primary_id = impl_->ResolvePrimaryIdLocked(lang_id);
    if (const auto it = impl_->providers.find(primary_id); it != impl_->providers.end()) {
      provider = it->second->provider;
    }
  }
  if (!provider) {
    co_return std::vector<sdk::CallHierarchyCall>{};
  }
  const bool ready = doc ? co_await Impl::EnsureDocumentSyncedAsync(impl_, primary_id, canonical, lang_id)
                         : co_await Impl::EnsureProviderActiveAsync(impl_, primary_id, lang_id);
  if (!ready) {
    co_return std::vector<sdk::CallHierarchyCall>{};
  }
  try {
    co_return co_await provider->OutgoingCallsAsync(std::move(item));
  } catch (...) {
    co_return std::vector<sdk::CallHierarchyCall>{};
  }
}

Task<std::vector<sdk::Location>> LanguageManager::ReferencesAsync(std::string uri, TextPosition position,
    bool include_declaration) {
  const std::string canonical = NormalizeUri(uri);
  const auto doc = impl_->documents ? impl_->documents->Find(canonical) : nullptr;
  if (!doc || !impl_->IsSemanticDocumentUri(canonical)) {
    co_return std::vector<sdk::Location>{};
  }
  std::string primary_id;
  std::shared_ptr<sdk::LanguageProvider> provider;
  {
    std::lock_guard lock(impl_->mutex);
    primary_id = impl_->ResolvePrimaryIdLocked(doc->language_id);
    if (const auto it = impl_->providers.find(primary_id); it != impl_->providers.end()) {
      provider = it->second->provider;
    }
  }
  if (!provider || !co_await Impl::EnsureDocumentSyncedAsync(impl_, primary_id, canonical, doc->language_id)) {
    co_return std::vector<sdk::Location>{};
  }
  try {
    co_return co_await provider->ReferencesAsync(canonical, position, include_declaration);
  } catch (...) {
    co_return std::vector<sdk::Location>{};
  }
}

Task<std::vector<sdk::FileTextEdits>> LanguageManager::RenameAsync(std::string uri, TextPosition position,
    std::string new_name) {
  const std::string canonical = NormalizeUri(uri);
  const auto doc = impl_->documents ? impl_->documents->Find(canonical) : nullptr;
  if (!doc || !impl_->IsSemanticDocumentUri(canonical) || new_name.empty()) {
    co_return std::vector<sdk::FileTextEdits>{};
  }
  std::string primary_id;
  std::shared_ptr<sdk::LanguageProvider> provider;
  {
    std::lock_guard lock(impl_->mutex);
    primary_id = impl_->ResolvePrimaryIdLocked(doc->language_id);
    if (const auto it = impl_->providers.find(primary_id); it != impl_->providers.end()) {
      provider = it->second->provider;
    }
  }
  if (!provider || !co_await Impl::EnsureDocumentSyncedAsync(impl_, primary_id, canonical, doc->language_id)) {
    co_return std::vector<sdk::FileTextEdits>{};
  }
  try {
    co_return co_await provider->RenameAsync(canonical, position, std::move(new_name));
  } catch (...) {
    co_return std::vector<sdk::FileTextEdits>{};
  }
}

Task<std::vector<sdk::DocumentSymbolEntry>> LanguageManager::DocumentSymbolsAsync(std::string uri) {
  const std::string canonical = NormalizeUri(uri);
  const auto doc = impl_->documents ? impl_->documents->Find(canonical) : nullptr;
  if (!doc || !impl_->IsSemanticDocumentUri(canonical)) {
    co_return std::vector<sdk::DocumentSymbolEntry>{};
  }
  std::string primary_id;
  std::shared_ptr<sdk::LanguageProvider> provider;
  {
    std::lock_guard lock(impl_->mutex);
    primary_id = impl_->ResolvePrimaryIdLocked(doc->language_id);
    if (const auto it = impl_->providers.find(primary_id); it != impl_->providers.end()) {
      provider = it->second->provider;
    }
  }
  if (!provider || !co_await Impl::EnsureDocumentSyncedAsync(impl_, primary_id, canonical, doc->language_id)) {
    co_return std::vector<sdk::DocumentSymbolEntry>{};
  }
  try {
    co_return co_await provider->DocumentSymbolsAsync(canonical);
  } catch (...) {
    co_return std::vector<sdk::DocumentSymbolEntry>{};
  }
}

Task<std::vector<sdk::WorkspaceSymbolEntry>> LanguageManager::WorkspaceSymbolsAsync(std::string query) {
  std::vector<std::shared_ptr<sdk::LanguageProvider>> active_providers;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& [pid, entry] : impl_->providers) {
      (void)pid;
      if (entry && entry->active && entry->provider) {
        active_providers.push_back(entry->provider);
      }
    }
  }

  std::vector<sdk::WorkspaceSymbolEntry> results;
  for (const auto& provider : active_providers) {
    if (auto* lsp = dynamic_cast<LspLanguageAdapter*>(provider.get())) {
      try {
        auto batch = co_await detail::LanguageInternal::TryAdapterWorkspaceSymbolsAsync(*lsp, query);
        results.insert(results.end(), std::make_move_iterator(batch.begin()), std::make_move_iterator(batch.end()));
      } catch (...) {
      }
    }
  }

  // Fallback: when no active LSP returned workspace symbols, search open documents' outlines.
  if (results.empty() && impl_->documents) {
    auto lower_ascii = [](std::string_view s) {
      std::string out(s);
      for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
      }
      return out;
    };
    const std::string needle = lower_ascii(query);
    const auto open_docs = impl_->documents->OpenDocuments();
    for (const auto& doc : open_docs) {
      if (!doc || !impl_->IsSemanticDocumentUri(doc->uri)) {
        continue;
      }
      auto syms = co_await DocumentSymbolsAsync(doc->uri);
      for (const auto& sym : syms) {
        if (!needle.empty() && lower_ascii(sym.name).find(needle) == std::string::npos) {
          continue;
        }
        std::string container;
        if (sym.parent_index >= 0 && static_cast<std::size_t>(sym.parent_index) < syms.size()) {
          container = syms[static_cast<std::size_t>(sym.parent_index)].name;
        }
        results.push_back(sdk::WorkspaceSymbolEntry{
            .name = sym.name,
            .container_name = std::move(container),
            .kind = sym.kind,
            .location = sdk::Location{.uri = doc->uri, .range = sym.selection_range},
        });
        if (results.size() >= 120U) {
          co_return results;
        }
      }
    }
  }
  co_return results;
}

Task<std::vector<sdk::CodeAction>> LanguageManager::CodeActionsAsync(std::string uri, TextRange range,
    std::vector<sdk::Diagnostic> context_diagnostics) {
  const std::string canonical = NormalizeUri(uri);
  const auto doc = impl_->documents ? impl_->documents->Find(canonical) : nullptr;
  if (!doc || !impl_->IsSemanticDocumentUri(canonical)) {
    co_return std::vector<sdk::CodeAction>{};
  }
  if (context_diagnostics.empty()) {
    for (const auto& diag : DiagnosticsForUri(canonical)) {
      if (diag.range.end.line >= range.start.line && diag.range.start.line <= range.end.line) {
        context_diagnostics.push_back(diag);
      }
    }
  }
  std::string primary_id;
  std::shared_ptr<sdk::LanguageProvider> provider;
  {
    std::lock_guard lock(impl_->mutex);
    primary_id = impl_->ResolvePrimaryIdLocked(doc->language_id);
    if (const auto it = impl_->providers.find(primary_id); it != impl_->providers.end()) {
      provider = it->second->provider;
    }
  }
  if (!provider || !co_await Impl::EnsureDocumentSyncedAsync(impl_, primary_id, canonical, doc->language_id)) {
    co_return std::vector<sdk::CodeAction>{};
  }
  try {
    co_return co_await provider->CodeActionsAsync(canonical, range, std::move(context_diagnostics));
  } catch (...) {
    co_return std::vector<sdk::CodeAction>{};
  }
}

Task<std::optional<std::vector<sdk::InlayHint>>> detail::LanguageInternal::TryInlayHintsAsync(LanguageManager& manager,
    std::string uri, TextRange range) {
  if (!manager.IsInlayHintsEnabled()) {
    co_return std::vector<sdk::InlayHint>{};
  }
  const std::string canonical = NormalizeUri(uri);
  const auto doc = manager.impl_->documents ? manager.impl_->documents->Find(canonical) : nullptr;
  if (!doc || !manager.impl_->IsSemanticDocumentUri(canonical)) {
    co_return std::vector<sdk::InlayHint>{};
  }
  std::string primary_id;
  std::shared_ptr<sdk::LanguageProvider> provider;
  {
    std::lock_guard lock(manager.impl_->mutex);
    primary_id = manager.impl_->ResolvePrimaryIdLocked(doc->language_id);
    if (const auto it = manager.impl_->providers.find(primary_id); it != manager.impl_->providers.end()) {
      provider = it->second->provider;
    }
  }
  if (!provider) {
    co_return std::vector<sdk::InlayHint>{};
  }
  if (!co_await LanguageManager::Impl::EnsureDocumentSyncedAsync(manager.impl_, primary_id, canonical, doc->language_id)) {
    co_return std::nullopt;
  }
  try {
    if (auto* lsp = dynamic_cast<LspLanguageAdapter*>(provider.get())) {
      co_return co_await TryAdapterInlayHintsAsync(*lsp, canonical, range);
    }
    co_return co_await provider->InlayHintsAsync(canonical, range);
  } catch (...) {
    co_return std::nullopt;
  }
}

Task<std::vector<sdk::InlayHint>> LanguageManager::InlayHintsAsync(std::string uri, TextRange range) {
  auto res = co_await detail::LanguageInternal::TryInlayHintsAsync(*this, std::move(uri), range);
  co_return res.value_or(std::vector<sdk::InlayHint>{});
}

Task<std::optional<std::vector<sdk::SemanticToken>>> detail::LanguageInternal::TrySemanticTokensAsync(
    LanguageManager& manager, std::string uri, std::optional<TextRange> range) {
  if (!manager.IsSemanticHighlightingEnabled()) {
    co_return std::vector<sdk::SemanticToken>{};
  }
  const std::string canonical = NormalizeUri(uri);
  const auto doc = manager.impl_->documents ? manager.impl_->documents->Find(canonical) : nullptr;
  if (!doc || !manager.impl_->IsSemanticDocumentUri(canonical)) {
    co_return std::vector<sdk::SemanticToken>{};
  }
  std::string primary_id;
  std::shared_ptr<sdk::LanguageProvider> provider;
  {
    std::lock_guard lock(manager.impl_->mutex);
    primary_id = manager.impl_->ResolvePrimaryIdLocked(doc->language_id);
    if (const auto it = manager.impl_->providers.find(primary_id); it != manager.impl_->providers.end()) {
      provider = it->second->provider;
    }
  }
  if (!provider) {
    co_return std::vector<sdk::SemanticToken>{};
  }
  if (!co_await LanguageManager::Impl::EnsureDocumentSyncedAsync(manager.impl_, primary_id, canonical, doc->language_id)) {
    co_return std::nullopt;
  }
  try {
    if (auto* lsp = dynamic_cast<LspLanguageAdapter*>(provider.get())) {
      co_return co_await TryAdapterSemanticTokensAsync(*lsp, canonical, range);
    }
    co_return co_await provider->SemanticTokensAsync(canonical, range);
  } catch (...) {
    co_return std::nullopt;
  }
}

Task<std::vector<sdk::SemanticToken>> LanguageManager::SemanticTokensAsync(std::string uri,
    std::optional<TextRange> range) {
  auto res = co_await detail::LanguageInternal::TrySemanticTokensAsync(*this, std::move(uri), range);
  co_return res.value_or(std::vector<sdk::SemanticToken>{});
}

bool detail::LanguageInternal::HasActivePrimaryForUri(const LanguageManager& manager, std::string_view uri) {
  const std::string canonical = NormalizeUri(uri);
  const auto doc = manager.impl_->documents ? manager.impl_->documents->Find(canonical) : nullptr;
  if (!doc || !manager.impl_->IsSemanticDocumentUri(canonical)) {
    return false;
  }
  std::lock_guard lock(manager.impl_->mutex);
  return !manager.impl_->ResolvePrimaryIdLocked(doc->language_id).empty();
}

IdeSubscription detail::LanguageInternal::SubscribeDecorationsRefresh(LanguageManager& manager,
    std::function<void(detail::LanguageDecorationRefreshKind)> listener) {
  if (!listener) {
    return {};
  }
  std::uint64_t id = 0;
  {
    std::lock_guard lock(manager.impl_->mutex);
    id = manager.impl_->next_deco_refresh_listener_id++;
    manager.impl_->deco_refresh_listeners.emplace(id, std::move(listener));
  }
  std::weak_ptr<LanguageManager::Impl> weak = manager.impl_;
  return IdeSubscription([weak, id] {
    if (auto self = weak.lock()) {
      std::lock_guard lock(self->mutex);
      self->deco_refresh_listeners.erase(id);
    }
  });
}

Task<std::vector<sdk::DocumentHighlight>> LanguageManager::DocumentHighlightsAsync(std::string uri,
    TextPosition position) {
  const std::string canonical = NormalizeUri(uri);
  const auto doc = impl_->documents ? impl_->documents->Find(canonical) : nullptr;
  if (!doc || !impl_->IsSemanticDocumentUri(canonical)) {
    co_return std::vector<sdk::DocumentHighlight>{};
  }
  std::string primary_id;
  std::shared_ptr<sdk::LanguageProvider> provider;
  {
    std::lock_guard lock(impl_->mutex);
    primary_id = impl_->ResolvePrimaryIdLocked(doc->language_id);
    if (const auto it = impl_->providers.find(primary_id); it != impl_->providers.end()) {
      provider = it->second->provider;
    }
  }
  if (!provider || !co_await Impl::EnsureDocumentSyncedAsync(impl_, primary_id, canonical, doc->language_id)) {
    co_return std::vector<sdk::DocumentHighlight>{};
  }
  try {
    co_return co_await provider->DocumentHighlightsAsync(canonical, position);
  } catch (...) {
    co_return std::vector<sdk::DocumentHighlight>{};
  }
}

Task<std::optional<sdk::SignatureHelp>> LanguageManager::SignatureHelpAsync(std::string uri, TextPosition position,
    std::optional<std::string> trigger_character) {
  const std::string canonical = NormalizeUri(uri);
  const auto doc = impl_->documents ? impl_->documents->Find(canonical) : nullptr;
  if (!doc || !impl_->IsSemanticDocumentUri(canonical)) {
    co_return std::nullopt;
  }
  std::string primary_id;
  std::shared_ptr<sdk::LanguageProvider> provider;
  {
    std::lock_guard lock(impl_->mutex);
    primary_id = impl_->ResolvePrimaryIdLocked(doc->language_id);
    if (const auto it = impl_->providers.find(primary_id); it != impl_->providers.end()) {
      provider = it->second->provider;
    }
  }
  if (!provider || !co_await Impl::EnsureDocumentSyncedAsync(impl_, primary_id, canonical, doc->language_id)) {
    co_return std::nullopt;
  }
  try {
    co_return co_await provider->SignatureHelpAsync(canonical, position, std::move(trigger_character));
  } catch (...) {
    co_return std::nullopt;
  }
}

Task<std::vector<sdk::TextEdit>> detail::LanguageInternal::FormatDocumentWithTimeoutAsync(LanguageManager& manager,
    std::string uri, std::optional<TextRange> range, sdk::FormattingOptions options, std::int64_t timeout_ms) {
  const std::string canonical = NormalizeUri(uri);
  const auto doc = manager.impl_->documents ? manager.impl_->documents->Find(canonical) : nullptr;
  if (!doc || doc->is_read_only || !manager.impl_->IsSemanticDocumentUri(canonical)) {
    co_return std::vector<sdk::TextEdit>{};
  }
  std::string primary_id;
  std::shared_ptr<sdk::LanguageProvider> provider;
  {
    std::lock_guard lock(manager.impl_->mutex);
    primary_id = manager.impl_->ResolvePrimaryIdLocked(doc->language_id);
    if (const auto it = manager.impl_->providers.find(primary_id); it != manager.impl_->providers.end()) {
      provider = it->second->provider;
    }
  }
  if (!provider ||
      !co_await LanguageManager::Impl::EnsureDocumentSyncedAsync(manager.impl_, primary_id, canonical, doc->language_id)) {
    co_return std::vector<sdk::TextEdit>{};
  }
  try {
    if (auto lsp = std::dynamic_pointer_cast<LspLanguageAdapter>(provider)) {
      co_return co_await TryAdapterFormatDocumentAsync(*lsp, canonical, range, options, timeout_ms);
    }
    co_return co_await provider->FormatDocumentAsync(canonical, range, options);
  } catch (...) {
    co_return std::vector<sdk::TextEdit>{};
  }
}

void detail::LanguageInternal::SetWorkspaceEditUndoChangedCallback(LanguageManager& manager,
    std::function<void(bool can_undo)> callback) {
  bool can_undo = false;
  {
    std::lock_guard lock(manager.impl_->mutex);
    manager.impl_->workspace_edit_undo_changed_cb = std::move(callback);
    can_undo = !manager.impl_->workspace_edit_undo_stack.empty();
  }
  manager.impl_->NotifyUndoStackChanged(can_undo);
}

std::string detail::RuntimeInternal::ApplyTextEditsToUtf8(std::string_view source,
    const std::vector<sdk::TextEdit>& edits) {
  return ::huxerui::ide::ApplyTextEditsToUtf8(source, edits);
}

Task<std::vector<sdk::TextEdit>> LanguageManager::FormatDocumentAsync(std::string uri, std::optional<TextRange> range,
    sdk::FormattingOptions options) {
  co_return co_await detail::LanguageInternal::FormatDocumentWithTimeoutAsync(
      *this, std::move(uri), std::move(range), options, 0);
}

namespace {

std::string DisplayPathForUri(const std::shared_ptr<WorkspaceService>& workspace, std::string_view canonical_uri) {
  if (workspace) {
    const WorkspaceSnapshot ws = workspace->Snapshot();
    if (!ws.active_folder_uri.empty() && canonical_uri.starts_with(ws.active_folder_uri)) {
      std::string_view rel = canonical_uri.substr(ws.active_folder_uri.size());
      while (!rel.empty() && rel.front() == '/') {
        rel.remove_prefix(1);
      }
      if (!rel.empty()) {
        return std::string(rel);
      }
    }
  }
  if (const std::size_t slash = canonical_uri.find_last_of('/');
      slash != std::string_view::npos && slash + 1 < canonical_uri.size()) {
    return std::string(canonical_uri.substr(slash + 1));
  }
  return std::string(canonical_uri);
}

std::string TrimTrailingCrLf(std::string_view line) {
  while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
    line.remove_suffix(1);
  }
  return std::string(line);
}

std::string TruncatePreviewLine(std::string text, std::size_t max_bytes = 180) {
  if (text.size() <= max_bytes) {
    return text;
  }
  std::size_t cut = max_bytes;
  while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0U) == 0x80U) {
    --cut;
  }
  text.resize(cut);
  text.append("…");
  return text;
}

std::vector<sdk::FileTextEdits> MergeFileTextEditBatches(const std::vector<sdk::FileTextEdits>& file_edits) {
  std::vector<sdk::FileTextEdits> merged;
  std::map<std::string, std::size_t, std::less<>> index_by_uri;
  for (const auto& batch : file_edits) {
    if (batch.uri.empty() || batch.edits.empty()) {
      continue;
    }
    const std::string canonical = NormalizeUri(batch.uri);
    auto [it, inserted] = index_by_uri.emplace(canonical, merged.size());
    if (inserted) {
      merged.push_back(sdk::FileTextEdits{.uri = canonical, .edits = batch.edits});
    } else {
      auto& dest = merged[it->second].edits;
      dest.insert(dest.end(), batch.edits.begin(), batch.edits.end());
    }
  }
  return merged;
}

std::vector<WorkspaceEditLinePreview> BuildLinePreviews(std::string_view source,
    const std::vector<sdk::TextEdit>& edits, std::size_t max_hunks = 20) {
  std::vector<WorkspaceEditLinePreview> out;
  if (edits.empty()) {
    return out;
  }
  const auto line_starts = ComputeLineStarts(source);
  auto line_slice = [&](std::size_t line_idx) -> std::string_view {
    if (line_starts.empty()) {
      return {};
    }
    const std::size_t clamped = std::min<std::size_t>(line_idx, line_starts.size() - 1);
    const std::size_t begin = line_starts[clamped];
    const std::size_t end = (clamped + 1 < line_starts.size()) ? line_starts[clamped + 1] : source.size();
    return source.substr(begin, end - begin);
  };

  std::vector<sdk::TextEdit> sorted = edits;
  std::sort(sorted.begin(), sorted.end(), [](const sdk::TextEdit& a, const sdk::TextEdit& b) {
    if (a.range.start.line != b.range.start.line) {
      return a.range.start.line < b.range.start.line;
    }
    return a.range.start.column < b.range.start.column;
  });

  std::size_t idx = 0;
  while (idx < sorted.size() && out.size() < max_hunks) {
    const std::uint32_t group_start_line = sorted[idx].range.start.line;
    std::uint32_t group_end_line = std::max(sorted[idx].range.start.line, sorted[idx].range.end.line);
    std::size_t group_end_idx = idx + 1;
    while (group_end_idx < sorted.size() && sorted[group_end_idx].range.start.line <= group_end_line) {
      group_end_line = std::max(group_end_line,
          std::max(sorted[group_end_idx].range.start.line, sorted[group_end_idx].range.end.line));
      ++group_end_idx;
    }

    const std::size_t clamped_start =
        line_starts.empty() ? 0 : std::min<std::size_t>(group_start_line, line_starts.size() - 1);
    const std::size_t clamped_end =
        line_starts.empty() ? 0 : std::min<std::size_t>(group_end_line, line_starts.size() - 1);
    const std::size_t slice_begin = line_starts.empty() ? 0 : line_starts[clamped_start];
    const std::size_t slice_end =
        (clamped_end + 1 < line_starts.size()) ? line_starts[clamped_end + 1] : source.size();
    const std::string_view region_before = source.substr(slice_begin, slice_end - slice_begin);

    std::vector<sdk::TextEdit> relative_edits;
    relative_edits.reserve(group_end_idx - idx);
    for (std::size_t k = idx; k < group_end_idx; ++k) {
      sdk::TextEdit rel = sorted[k];
      rel.range.start.line =
          rel.range.start.line >= clamped_start ? static_cast<std::uint32_t>(rel.range.start.line - clamped_start) : 0;
      rel.range.end.line =
          rel.range.end.line >= clamped_start ? static_cast<std::uint32_t>(rel.range.end.line - clamped_start) : 0;
      relative_edits.push_back(std::move(rel));
    }

    const std::string region_after = ApplyTextEditsToUtf8(region_before, relative_edits);
    std::string_view after_view(region_after);
    if (!after_view.empty() && after_view.back() == '\n') {
      after_view.remove_suffix(1);
    }
    if (!after_view.empty() && after_view.back() == '\r') {
      after_view.remove_suffix(1);
    }
    const std::size_t first_nl = after_view.find('\n');
    const std::string_view after_first =
        first_nl == std::string_view::npos ? after_view : after_view.substr(0, first_nl);
    std::uint32_t after_extra = 0;
    if (first_nl != std::string_view::npos) {
      for (std::size_t p = first_nl; p < after_view.size(); ++p) {
        if (after_view[p] == '\n') {
          ++after_extra;
        }
      }
    }

    out.push_back(WorkspaceEditLinePreview{
        .line = static_cast<std::uint32_t>(clamped_start),
        .before_text = TruncatePreviewLine(TrimTrailingCrLf(line_slice(clamped_start))),
        .after_text = TruncatePreviewLine(TrimTrailingCrLf(after_first)),
        .before_extra_lines =
            clamped_end > clamped_start ? static_cast<std::uint32_t>(clamped_end - clamped_start) : 0U,
        .after_extra_lines = after_extra,
    });
    idx = group_end_idx;
  }
  return out;
}

} // namespace

Task<IoResult<WorkspaceEditPreview>> LanguageManager::PreviewWorkspaceEditsAsync(
    const std::vector<sdk::FileTextEdits>& file_edits, std::string title) {
  WorkspaceEditPreview preview;
  preview.title = std::move(title);
  const auto merged = MergeFileTextEditBatches(file_edits);
  for (const auto& batch : merged) {
    const std::string& canonical = batch.uri;
    WorkspaceEditFilePreview file_prev;
    file_prev.uri = canonical;
    file_prev.display_path = DisplayPathForUri(impl_->workspace, canonical);
    file_prev.edit_count = batch.edits.size();

    std::string source_text;
    if (impl_->documents) {
      if (auto open_doc = impl_->documents->Find(canonical)) {
        file_prev.is_open = true;
        file_prev.is_read_only = open_doc->is_read_only || open_doc->is_large_file;
        if (!file_prev.is_read_only) {
          source_text = impl_->ReadDocumentText(canonical);
        }
      }
    }
    if (!file_prev.is_open && impl_->vfs) {
      auto resolved = co_await impl_->vfs->ResolveAsync(canonical);
      if (!resolved.Succeeded() || !resolved.Value()) {
        co_return IoResult<WorkspaceEditPreview>::Failure(resolved.Error());
      }
      file_prev.is_read_only = !resolved.Value()->Capabilities().can_write;
      if (!file_prev.is_read_only) {
        auto read_res = co_await resolved.Value()->ReadTextAsync();
        if (!read_res.Succeeded()) {
          co_return IoResult<WorkspaceEditPreview>::Failure(read_res.Error());
        }
        source_text = std::move(read_res).Value();
      }
    }

    if (!file_prev.is_read_only) {
      file_prev.hunks = BuildLinePreviews(source_text, batch.edits);
      preview.total_edits += file_prev.edit_count;
      if (!file_prev.is_open) {
        ++preview.closed_file_count;
      }
    }
    preview.files.push_back(std::move(file_prev));
  }
  co_return IoResult<WorkspaceEditPreview>::Success(std::move(preview));
}

Task<IoResult<std::size_t>> LanguageManager::ApplyWorkspaceEditsAsync(std::vector<sdk::FileTextEdits> file_edits,
    std::string description) {
  const auto merged = MergeFileTextEditBatches(file_edits);
  std::size_t modified_files = 0;
  bool any_wrote_to_disk = false;
  Impl::WorkspaceEditUndoEntry undo_entry;
  undo_entry.description = std::move(description);

  auto commit_undo_entry = [&]() {
    if (undo_entry.files.size() > 1U || any_wrote_to_disk) {
      bool can_undo = false;
      {
        std::lock_guard lock(impl_->mutex);
        impl_->workspace_edit_undo_stack.push_back(std::move(undo_entry));
        while (impl_->workspace_edit_undo_stack.size() > Impl::kMaxWorkspaceEditUndoEntries) {
          impl_->workspace_edit_undo_stack.pop_front();
        }
        can_undo = !impl_->workspace_edit_undo_stack.empty();
      }
      impl_->NotifyUndoStackChanged(can_undo);
    }
  };

  for (const auto& batch : merged) {
    const std::string& canonical = batch.uri;
    if (impl_->documents) {
      if (auto open_doc = impl_->documents->Find(canonical)) {
        if (open_doc->is_read_only || open_doc->is_large_file) {
          continue;
        }
        const bool was_clean = !open_doc->IsDirty();
        const std::uint64_t saved_ver = open_doc->saved_version;
        const std::string current_text = impl_->ReadDocumentText(canonical);
        std::string updated_text = ApplyTextEditsToUtf8(current_text, batch.edits);
        if (updated_text == current_text) {
          continue;
        }
        std::vector<DocumentChange> changes;
        changes.reserve(batch.edits.size());
        for (const auto& ed : batch.edits) {
          changes.push_back(DocumentChange{.range = ed.range, .text = ed.new_text});
        }
        if (impl_->documents->UpdateDocumentText(canonical, updated_text, std::move(changes), {})) {
          undo_entry.files.push_back(Impl::WorkspaceEditFileUndoRecord{
              .uri = canonical,
              .before_text = current_text,
              .after_text = std::move(updated_text),
              .was_open = true,
              .was_clean = was_clean,
              .wrote_to_disk = false,
              .saved_version_before = saved_ver,
          });
          ++modified_files;
        }
        continue;
      }
    }
    if (impl_->vfs) {
      auto resolved = co_await impl_->vfs->ResolveAsync(canonical);
      if (!resolved.Succeeded() || !resolved.Value()) {
        commit_undo_entry();
        co_return IoResult<std::size_t>::Failure(resolved.Error());
      }
      if (!resolved.Value()->Capabilities().can_write) {
        continue;
      }
      auto read_res = co_await resolved.Value()->ReadTextAsync();
      if (!read_res.Succeeded()) {
        commit_undo_entry();
        co_return IoResult<std::size_t>::Failure(read_res.Error());
      }
      const std::string before_text = std::move(read_res).Value();
      std::string updated = ApplyTextEditsToUtf8(before_text, batch.edits);
      if (updated == before_text) {
        continue;
      }
      auto write_res = co_await resolved.Value()->WriteTextAsync(updated);
      if (!write_res.Succeeded()) {
        commit_undo_entry();
        co_return IoResult<std::size_t>::Failure(write_res.Error());
      }
      any_wrote_to_disk = true;
      undo_entry.files.push_back(Impl::WorkspaceEditFileUndoRecord{
          .uri = canonical,
          .before_text = before_text,
          .after_text = std::move(updated),
          .was_open = false,
          .was_clean = true,
          .wrote_to_disk = true,
          .saved_version_before = 0,
      });
      ++modified_files;
    }
  }

  commit_undo_entry();

  co_return IoResult<std::size_t>::Success(modified_files);
}

bool LanguageManager::CanUndoWorkspaceEdit() const {
  std::lock_guard lock(impl_->mutex);
  return !impl_->workspace_edit_undo_stack.empty();
}

std::string LanguageManager::LastWorkspaceEditDescription() const {
  std::lock_guard lock(impl_->mutex);
  if (impl_->workspace_edit_undo_stack.empty()) {
    return {};
  }
  return impl_->workspace_edit_undo_stack.back().description;
}

State<bool> LanguageManager::ObservableCanUndoWorkspaceEdit() const {
  return impl_->can_undo_workspace_edit_cell.Observable();
}

Task<IoResult<std::size_t>> LanguageManager::UndoLastWorkspaceEditAsync(bool force) {
  Impl::WorkspaceEditUndoEntry entry;
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->workspace_edit_undo_stack.empty()) {
      co_return IoResult<std::size_t>::Failure({IoErrorCode::NotFound, "No multi-file edit to undo"});
    }
    entry = impl_->workspace_edit_undo_stack.back();
  }

  std::vector<bool> should_revert(entry.files.size(), false);
  std::vector<std::string> conflicts;
  for (std::size_t i = 0; i < entry.files.size(); ++i) {
    const auto& rec = entry.files[i];
    std::string current_text;
    if (impl_->documents && impl_->documents->Find(rec.uri)) {
      current_text = impl_->ReadDocumentText(rec.uri);
    } else if (impl_->vfs) {
      auto resolved = co_await impl_->vfs->ResolveAsync(rec.uri);
      if (!resolved.Succeeded() || !resolved.Value()) {
        co_return IoResult<std::size_t>::Failure(resolved.Error());
      }
      auto read_res = co_await resolved.Value()->ReadTextAsync();
      if (!read_res.Succeeded()) {
        co_return IoResult<std::size_t>::Failure(read_res.Error());
      }
      current_text = std::move(read_res).Value();
    }

    if (current_text == rec.before_text) {
      should_revert[i] = false;
    } else if (current_text == rec.after_text) {
      should_revert[i] = true;
    } else {
      should_revert[i] = force;
      conflicts.push_back(DisplayPathForUri(impl_->workspace, rec.uri));
    }
  }

  if (!conflicts.empty() && !force) {
    std::string summary;
    const std::size_t limit = std::min<std::size_t>(conflicts.size(), 4U);
    for (std::size_t i = 0; i < limit; ++i) {
      if (i > 0) {
        summary.append(", ");
      }
      summary.append(conflicts[i]);
    }
    if (conflicts.size() > limit) {
      summary.append(" +");
      summary.append(std::to_string(conflicts.size() - limit));
    }
    co_return IoResult<std::size_t>::Failure({IoErrorCode::AlreadyExists, std::move(summary)});
  }

  bool can_undo_after = false;
  {
    std::lock_guard lock(impl_->mutex);
    if (!impl_->workspace_edit_undo_stack.empty()) {
      impl_->workspace_edit_undo_stack.pop_back();
    }
    can_undo_after = !impl_->workspace_edit_undo_stack.empty();
  }
  impl_->NotifyUndoStackChanged(can_undo_after);

  std::size_t reverted = 0;
  for (std::size_t i = 0; i < entry.files.size(); ++i) {
    if (!should_revert[i]) {
      continue;
    }
    const auto& rec = entry.files[i];
    if (impl_->documents) {
      if (auto open_doc = impl_->documents->Find(rec.uri)) {
        if (open_doc->is_read_only || open_doc->is_large_file) {
          continue;
        }
        const bool cur_clean = !open_doc->IsDirty();
        const bool saved_unchanged = (open_doc->saved_version == rec.saved_version_before);
        std::vector<DocumentChange> full_replace{DocumentChange{.range = std::nullopt, .text = rec.before_text}};
        if (impl_->documents->UpdateDocumentText(rec.uri, rec.before_text, std::move(full_replace), {})) {
          if (rec.wrote_to_disk && cur_clean) {
            (void)co_await impl_->documents->SaveAsync(rec.uri, rec.before_text);
          } else if (rec.was_open && rec.was_clean && saved_unchanged) {
            impl_->documents->MarkClean(rec.uri);
          }
          ++reverted;
        }
        continue;
      }
    }
    if (impl_->vfs) {
      auto resolved = co_await impl_->vfs->ResolveAsync(rec.uri);
      if (!resolved.Succeeded() || !resolved.Value()) {
        co_return IoResult<std::size_t>::Failure(resolved.Error());
      }
      auto write_res = co_await resolved.Value()->WriteTextAsync(rec.before_text);
      if (!write_res.Succeeded()) {
        co_return IoResult<std::size_t>::Failure(write_res.Error());
      }
      ++reverted;
    }
  }
  co_return IoResult<std::size_t>::Success(reverted);
}

// Diagnostics & Reactive State

std::vector<sdk::Diagnostic> LanguageManager::DiagnosticsForUri(std::string_view uri) const {
  const std::string canonical = NormalizeUri(uri);
  std::vector<sdk::Diagnostic> merged;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& [key, items] : impl_->diagnostic_buckets) {
      if (key.uri == canonical) {
        merged.insert(merged.end(), items.begin(), items.end());
      }
    }
  }
  std::sort(merged.begin(), merged.end(), DiagnosticLess);
  return merged;
}

std::vector<LanguageDiagnosticItem> LanguageManager::AllDiagnostics() const {
  std::vector<LanguageDiagnosticItem> out;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& [key, items] : impl_->diagnostic_buckets) {
      for (const auto& d : items) {
        out.push_back(LanguageDiagnosticItem{
            .uri = key.uri,
            .provider_id = key.provider_id,
            .diagnostic = d,
        });
      }
    }
  }
  std::sort(out.begin(), out.end(), [](const LanguageDiagnosticItem& a, const LanguageDiagnosticItem& b) {
    if (a.uri != b.uri) {
      return a.uri < b.uri;
    }
    return DiagnosticLess(a.diagnostic, b.diagnostic);
  });
  return out;
}

LanguageServiceSnapshot LanguageManager::Snapshot() const {
  return impl_->snapshot_cell.Get();
}

State<LanguageServiceSnapshot> LanguageManager::ObservableSnapshot() const {
  return impl_->snapshot_cell.Observable();
}

State<std::uint64_t> LanguageManager::ObservableDiagnosticsRevision() const {
  return impl_->diagnostics_rev_cell.Observable();
}

IdeSubscription LanguageManager::SubscribeDiagnosticsChanged(std::function<void(std::string_view uri)> listener) {
  if (!listener) {
    return {};
  }
  std::uint64_t id = 0;
  {
    std::lock_guard lock(impl_->mutex);
    id = impl_->next_diag_listener_id++;
    impl_->diag_listeners.emplace(id, std::move(listener));
  }
  std::weak_ptr<Impl> weak = impl_;
  return IdeSubscription([weak, id] {
    if (auto self = weak.lock()) {
      std::lock_guard lock(self->mutex);
      self->diag_listeners.erase(id);
    }
  });
}

} // namespace huxerui::ide
