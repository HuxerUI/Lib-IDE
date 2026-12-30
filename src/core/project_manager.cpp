#include <huxerui/ide/project.h>
#include <huxerui/ide/vfs.h>

#include "core/run_config_internal.h"
#include "core/runtime_internal.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace huxerui::ide {
namespace {

constexpr std::size_t kMaxBufferedLogLines = 6000;

std::int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::string ExtractFilename(std::string_view uri) {
  const std::size_t slash = uri.find_last_of("/\\");
  return slash == std::string_view::npos ? std::string(uri) : std::string(uri.substr(slash + 1));
}

std::string WorkspaceRunConfigsKey(const std::shared_ptr<WorkspaceService>& workspace) {
  if (!workspace) {
    return "run.configs.global";
  }
  const std::string root = workspace->Snapshot().active_folder_uri;
  return root.empty() ? std::string("run.configs.global")
                      : ("run.configs." + NormalizeUri(root));
}

std::string ResolveWorkspaceDir(const std::shared_ptr<WorkspaceService>& workspace, std::string_view project_root_uri) {
  if (!project_root_uri.empty()) {
    if (auto local = UriToLocalPath(project_root_uri); local && !local->empty()) {
      return *local;
    }
  }
  if (workspace) {
    const std::string ws_uri = workspace->Snapshot().active_folder_uri;
    if (!ws_uri.empty()) {
      if (auto local = UriToLocalPath(ws_uri); local && !local->empty()) {
        return *local;
      }
    }
  }
  return {};
}

bool MatchSimpleGlob(std::string_view text, std::string_view pattern) {
  std::size_t ti = 0;
  std::size_t pi = 0;
  std::size_t star_pi = std::string_view::npos;
  std::size_t star_ti = 0;
  while (ti < text.size()) {
    if (pi < pattern.size() && pattern[pi] == '*') {
      star_pi = pi++;
      star_ti = ti;
    } else if (pi < pattern.size() && pattern[pi] == text[ti]) {
      ++ti;
      ++pi;
    } else if (star_pi != std::string_view::npos) {
      pi = star_pi + 1;
      ti = ++star_ti;
    } else {
      return false;
    }
  }
  while (pi < pattern.size() && pattern[pi] == '*') {
    ++pi;
  }
  return pi == pattern.size();
}

std::optional<std::string_view> RelativeUriPath(std::string_view root_uri, std::string_view file_uri) {
  if (root_uri.empty() || !file_uri.starts_with(root_uri)) {
    return std::nullopt;
  }
  std::string_view rest = file_uri.substr(root_uri.size());
  if (root_uri.back() != '/') {
    if (rest.empty() || rest.front() != '/') {
      return std::nullopt;
    }
    rest.remove_prefix(1);
  }
  if (rest.empty()) {
    return std::nullopt;
  }
  return rest;
}

bool HasIgnoredParentDir(std::string_view rel_path, const WorkspaceService* workspace) {
  const std::size_t last_slash = rel_path.find_last_of('/');
  if (last_slash == std::string_view::npos) {
    return false;
  }
  const std::string_view parent_rel = rel_path.substr(0, last_slash);
  if (workspace) {
    return workspace->IsPathIgnored(parent_rel);
  }
  return false;
}

bool MatchesRelativePattern(std::string_view rel_path, std::string_view pattern) {
  if (pattern.empty()) {
    return false;
  }
  const std::string filename = ExtractFilename(rel_path);
  if (pattern.starts_with("**/")) {
    const std::string_view sub = pattern.substr(3);
    if (sub.find('/') == std::string_view::npos) {
      return MatchSimpleGlob(filename, sub);
    }
    if (MatchSimpleGlob(rel_path, sub)) {
      return true;
    }
    std::size_t pos = 0;
    while ((pos = rel_path.find('/', pos)) != std::string_view::npos) {
      ++pos;
      if (MatchSimpleGlob(rel_path.substr(pos), sub)) {
        return true;
      }
    }
    return false;
  }
  if (pattern.find('/') != std::string_view::npos) {
    return MatchSimpleGlob(rel_path, pattern);
  }
  return MatchSimpleGlob(filename, pattern);
}

struct RegisteredProjectSystem final {
  ProjectSystemDescriptor descriptor;
  std::shared_ptr<sdk::ProjectSystem> system;
};

struct DetectedProjectEntry final {
  std::string project_key;
  std::string system_id;
  std::string root_uri;
  std::int32_t priority = 0;
  std::int32_t confidence = 0;
  std::vector<std::string> marker_uris;
  ProjectSnapshot snapshot;
};

bool MatchesProjectManifest(const DetectedProjectEntry& entry, const std::vector<std::string>& manifest_patterns,
    std::string_view norm_uri, const WorkspaceService* workspace) {
  for (const auto& marker : entry.marker_uris) {
    if (marker == norm_uri) {
      return true;
    }
  }
  const auto rel_path = RelativeUriPath(entry.root_uri, norm_uri);
  if (!rel_path || HasIgnoredParentDir(*rel_path, workspace)) {
    return false;
  }
  for (const auto& pattern : manifest_patterns) {
    if (MatchesRelativePattern(*rel_path, pattern)) {
      return true;
    }
  }
  return false;
}

} // namespace

struct ProjectManager::Impl final : std::enable_shared_from_this<Impl> {
  std::shared_ptr<WorkspaceService> workspace;
  mutable std::mutex mutex;
  std::optional<TaskScope> task_scope;
  std::shared_ptr<IdeStateStore> state_store;
  std::map<std::string, RegisteredProjectSystem, std::less<>> systems;
  std::vector<DetectedProjectEntry> detected;
  std::vector<RunConfiguration> saved_run_configs;
  std::uint64_t next_user_config_seq = 1;
  std::uint64_t config_load_epoch = 0;
  std::string loaded_configs_key;
  std::map<std::string, std::string, std::less<>> pending_config_persists;
  bool config_persist_draining = false;
  std::map<std::string, sdk::Subscription<>, std::less<>> event_subscriptions;
  std::set<std::string, std::less<>> stale_keys;
  std::vector<sdk::TargetDevice> devices;
  std::string devices_project_key;
  std::uint64_t device_refresh_gen = 0;
  std::string active_project_key;
  std::string active_variant_id;
  std::string active_run_config_id;
  std::string active_device_id;
  ProjectActivity activity = ProjectActivity::Idle;
  ProjectExecutionSummary execution;
  std::shared_ptr<IdeProcessCancelToken> active_cancel;
  std::atomic<std::uint64_t> next_exec_id{1};

  // Log buffer + streaming partial line accumulators.
  std::vector<BuildLogLine> log_lines;
  std::string partial_stdout;
  std::string partial_stderr;

  detail::ReactiveCell<ProjectServiceSnapshot> snapshot_cell{};
  detail::ReactiveCell<std::uint64_t> log_revision_cell{0};

  std::uint64_t next_snapshot_listener_id = 1;
  std::map<std::uint64_t, std::function<void(const ProjectServiceSnapshot&)>> snapshot_listeners;

  std::uint64_t next_env_listener_id = 1;
  std::map<std::uint64_t, std::function<void(std::vector<sdk::LanguageWorkspaceEnv>)>> env_listeners;

  std::uint64_t next_log_parser_id = 1;
  std::vector<std::pair<std::uint64_t, BuildLogParser>> log_parsers;

  Impl(std::shared_ptr<WorkspaceService> ws, std::shared_ptr<IdeStateStore> store,
      std::optional<TaskScope> scope)
      : workspace(std::move(ws)), task_scope(std::move(scope)), state_store(std::move(store)) {}

  const sdk::RunTarget* FindTargetLocked(std::string_view project_key, std::string_view target_id) const {
    for (const auto& entry : detected) {
      if (entry.project_key != project_key) {
        continue;
      }
      for (const auto& target : entry.snapshot.run_targets) {
        if (target.id == target_id) {
          return &target;
        }
      }
    }
    return nullptr;
  }

  void NormalizeSavedConfigLocked(RunConfiguration& cfg) {
    if (const auto* t = std::get_if<ProjectTargetLaunch>(&cfg.launch)) {
      if (!t->project_key.empty() && !t->target_id.empty()) {
        const std::string target_cid = ProjectManager::MakeRunConfigId(t->project_key, t->target_id);
        if (cfg.id == target_cid) {
          cfg.origin = RunConfigOrigin::Modified;
          return;
        }
      }
    }
    cfg.origin = RunConfigOrigin::UserCreated;
    if (cfg.id.empty()) {
      cfg.id = "user:" + std::to_string(next_user_config_seq++);
    } else if (const std::uint64_t seq = detail::ParseUserRunConfigSeq(cfg.id); seq >= next_user_config_seq) {
      next_user_config_seq = seq + 1;
    }
  }

  std::vector<RunConfiguration> MaterializeRunConfigsLocked() const {
    std::vector<RunConfiguration> out;
    out.reserve(saved_run_configs.size() + detected.size() * 2);

    // User-created standalone and duplicated configurations first.
    for (const auto& saved : saved_run_configs) {
      if (saved.origin != RunConfigOrigin::UserCreated) {
        continue;
      }
      RunConfiguration cfg = saved;
      if (auto* t = std::get_if<ProjectTargetLaunch>(&cfg.launch)) {
        if (const sdk::RunTarget* base = FindTargetLocked(t->project_key, t->target_id)) {
          t->target_kind = base->kind;
          t->default_build_task_id = base->build_task_id;
          cfg.supports_debug = base->supports_debug;
          if (cfg.name.empty()) {
            cfg.name = base->name;
          }
        } else if (cfg.name.empty()) {
          cfg.name = t->target_id;
        }
      } else if (const auto* e = std::get_if<ExecutableLaunch>(&cfg.launch)) {
        cfg.supports_debug = true;
        if (cfg.name.empty()) {
          cfg.name = !e->program.empty() ? ExtractFilename(e->program) : std::string("Executable");
        }
      } else if (std::holds_alternative<AttachLaunch>(cfg.launch)) {
        cfg.supports_debug = true;
        if (cfg.name.empty()) {
          cfg.name = "Attach";
        }
      }
      out.push_back(std::move(cfg));
    }

    // Auto-detected project targets (merged in place with any Modified overlay keeping the same ID).
    for (const auto& entry : detected) {
      for (const auto& target : entry.snapshot.run_targets) {
        const std::string cid = ProjectManager::MakeRunConfigId(entry.project_key, target.id);
        const RunConfiguration* mod = nullptr;
        for (const auto& saved : saved_run_configs) {
          if (saved.origin == RunConfigOrigin::Modified && saved.id == cid) {
            mod = &saved;
            break;
          }
        }
        if (mod && std::holds_alternative<ProjectTargetLaunch>(mod->launch)) {
          RunConfiguration cfg = *mod;
          cfg.id = cid;
          cfg.origin = RunConfigOrigin::Modified;
          cfg.supports_debug = target.supports_debug;
          if (cfg.name.empty()) {
            cfg.name = target.name;
          }
          auto& tl = std::get<ProjectTargetLaunch>(cfg.launch);
          tl.project_key = entry.project_key;
          tl.target_id = target.id;
          tl.target_kind = target.kind;
          tl.default_build_task_id = target.build_task_id;
          out.push_back(std::move(cfg));
        } else {
          out.push_back(RunConfiguration{
              .id = cid,
              .name = target.name,
              .origin = RunConfigOrigin::AutoDetected,
              .launch = ProjectTargetLaunch{
                  .project_key = entry.project_key,
                  .target_id = target.id,
                  .target_kind = target.kind,
                  .default_build_task_id = target.build_task_id,
              },
              .supports_debug = target.supports_debug,
          });
        }
      }
    }
    return out;
  }

  std::optional<RunConfiguration> FindMaterializedConfigLocked(std::string_view config_id) const {
    if (config_id.empty()) {
      return std::nullopt;
    }
    for (auto& cfg : MaterializeRunConfigsLocked()) {
      if (cfg.id == config_id) {
        return cfg;
      }
    }
    return std::nullopt;
  }

  void EnsureValidSelectionsLocked() {
    const auto all_configs = MaterializeRunConfigsLocked();
    const RunConfiguration* active_cfg = nullptr;
    for (const auto& cfg : all_configs) {
      if (cfg.id == active_run_config_id) {
        active_cfg = &cfg;
        break;
      }
    }

    if (detected.empty()) {
      active_project_key.clear();
      active_variant_id.clear();
      if (!active_cfg) {
        active_run_config_id = all_configs.empty() ? std::string{} : all_configs.front().id;
      }
      return;
    }

    auto find_project = [&](std::string_view key) -> const DetectedProjectEntry* {
      for (const auto& entry : detected) {
        if (entry.project_key == key) {
          return &entry;
        }
      }
      return nullptr;
    };

    if (active_cfg && !active_cfg->ProjectKey().empty() && find_project(active_cfg->ProjectKey()) != nullptr) {
      active_project_key = std::string(active_cfg->ProjectKey());
    }

    const DetectedProjectEntry* active = find_project(active_project_key);
    if (!active) {
      active_project_key = detected.front().project_key;
      active = &detected.front();
    }

    bool variant_ok = false;
    for (const auto& v : active->snapshot.variants) {
      if (v.id == active_variant_id) {
        variant_ok = true;
        break;
      }
    }
    if (!variant_ok) {
      if (!active->snapshot.active_variant_id.empty()) {
        active_variant_id = active->snapshot.active_variant_id;
      } else if (!active->snapshot.variants.empty()) {
        active_variant_id = active->snapshot.variants.front().id;
      } else {
        active_variant_id.clear();
      }
    }

    if (!active_cfg) {
      active_run_config_id.clear();
      for (const auto& cfg : all_configs) {
        if (cfg.ProjectKey() == active->project_key && cfg.origin != RunConfigOrigin::UserCreated) {
          active_run_config_id = cfg.id;
          break;
        }
      }
      if (active_run_config_id.empty() && !all_configs.empty()) {
        active_run_config_id = all_configs.front().id;
      }
    }

    if (!devices.empty()) {
      bool dev_ok = false;
      for (const auto& d : devices) {
        if (d.id == active_device_id) {
          dev_ok = true;
          break;
        }
      }
      if (!dev_ok) {
        active_device_id = devices.front().id;
        for (const auto& d : devices) {
          if (d.online) {
            active_device_id = d.id;
            break;
          }
        }
      }
    }
  }

  ProjectServiceSnapshot BuildSnapshotLocked() const {
    ProjectServiceSnapshot snap;
    snap.projects.reserve(detected.size());
    snap.project_keys.reserve(detected.size());
    for (const auto& entry : detected) {
      snap.projects.push_back(entry.snapshot);
      snap.project_keys.push_back(entry.project_key);
    }
    snap.run_configs = MaterializeRunConfigsLocked();
    snap.active_project_key = active_project_key;
    snap.active_variant_id = active_variant_id;
    snap.active_run_config_id = active_run_config_id;
    snap.active_device_id = active_device_id;
    snap.devices = devices;
    snap.stale_project_keys.assign(stale_keys.begin(), stale_keys.end());
    snap.activity = activity;
    snap.execution = execution;
    return snap;
  }

  void SchedulePersistRunConfigs() {
    std::shared_ptr<IdeStateStore> store;
    std::optional<TaskScope> scope;
    bool should_launch = false;
    {
      std::lock_guard lock(mutex);
      store = state_store;
      scope = task_scope;
      if (!store || !scope) {
        return;
      }
      const std::string key = WorkspaceRunConfigsKey(workspace);
      loaded_configs_key = key;
      pending_config_persists[key] = detail::SerializeSavedRunConfigs(saved_run_configs, active_run_config_id);
      if (!config_persist_draining) {
        config_persist_draining = true;
        should_launch = true;
      }
    }
    if (!should_launch) {
      return;
    }
    std::weak_ptr<Impl> weak_self = weak_from_this();
    try {
      scope->Launch([weak_self, store = std::move(store)]() -> Task<void> {
        for (;;) {
          std::string next_key;
          std::string next_payload;
          {
            auto self = weak_self.lock();
            if (!self) {
              co_return;
            }
            std::lock_guard lock(self->mutex);
            if (self->pending_config_persists.empty()) {
              self->config_persist_draining = false;
              co_return;
            }
            auto it = self->pending_config_persists.begin();
            next_key = it->first;
            next_payload = std::move(it->second);
            self->pending_config_persists.erase(it);
          }
          (void)co_await store->SetPreferenceAsync(next_key, next_payload);
        }
      });
    } catch (const std::logic_error&) {
      // Application TaskScope is already closed during shutdown.
      std::lock_guard lock(mutex);
      config_persist_draining = false;
    }
  }

  void PublishSnapshot(bool sync_workspace_projects = false) {
    ProjectServiceSnapshot next;
    std::vector<ProjectSnapshot> ws_projects;
    std::vector<std::function<void(const ProjectServiceSnapshot&)>> listeners;
    {
      std::lock_guard lock(mutex);
      EnsureValidSelectionsLocked();
      next = BuildSnapshotLocked();
      if (sync_workspace_projects) {
        ws_projects = next.projects;
      }
      listeners.reserve(snapshot_listeners.size());
      for (const auto& [_, fn] : snapshot_listeners) {
        if (fn) {
          listeners.push_back(fn);
        }
      }
    }
    snapshot_cell.Set(next);
    if (sync_workspace_projects && workspace) {
      detail::WorkspaceInternal::SetProjects(*workspace, std::move(ws_projects));
    }
    for (auto& fn : listeners) {
      fn(next);
    }
  }

  std::vector<sdk::LanguageWorkspaceEnv> CollectLanguageEnvsLocked() const {
    std::vector<sdk::LanguageWorkspaceEnv> envs;
    for (const auto& entry : detected) {
      if (entry.project_key == active_project_key) {
        envs.insert(envs.end(), entry.snapshot.language_envs.begin(), entry.snapshot.language_envs.end());
      }
    }
    for (const auto& entry : detected) {
      if (entry.project_key != active_project_key) {
        envs.insert(envs.end(), entry.snapshot.language_envs.begin(), entry.snapshot.language_envs.end());
      }
    }
    return envs;
  }

  void NotifyLanguageEnvsChanged() {
    std::vector<sdk::LanguageWorkspaceEnv> envs;
    std::vector<std::function<void(std::vector<sdk::LanguageWorkspaceEnv>)>> listeners;
    {
      std::lock_guard lock(mutex);
      envs = CollectLanguageEnvsLocked();
      listeners.reserve(env_listeners.size());
      for (const auto& [_, fn] : env_listeners) {
        if (fn) {
          listeners.push_back(fn);
        }
      }
    }
    for (auto& fn : listeners) {
      fn(envs);
    }
  }

  static Task<void> RefreshProjectSnapshotSilentlyImpl(std::weak_ptr<Impl> weak_impl, std::string project_key) {
    auto self = weak_impl.lock();
    if (!self) {
      co_return;
    }
    std::shared_ptr<sdk::ProjectSystem> system;
    std::string system_id;
    std::string root_uri;
    std::optional<std::string> variant;
    {
      std::lock_guard lock(self->mutex);
      for (const auto& entry : self->detected) {
        if (entry.project_key == project_key) {
          system_id = entry.system_id;
          root_uri = entry.root_uri;
          if (entry.project_key == self->active_project_key && !self->active_variant_id.empty()) {
            variant = self->active_variant_id;
          } else if (!entry.snapshot.active_variant_id.empty()) {
            variant = entry.snapshot.active_variant_id;
          }
          if (const auto it = self->systems.find(entry.system_id); it != self->systems.end()) {
            system = it->second.system;
          }
          break;
        }
      }
    }
    if (!system || root_uri.empty()) {
      co_return;
    }
    ProjectSnapshot updated;
    try {
      updated = co_await system->SyncAsync(root_uri, variant, nullptr);
    } catch (...) {
      co_return;
    }
    self = weak_impl.lock();
    if (!self) {
      co_return;
    }
    bool snapshot_changed = false;
    bool envs_changed = false;
    {
      std::lock_guard lock(self->mutex);
      if (updated.system_id.empty()) {
        updated.system_id = system_id;
      }
      if (updated.root_uri.empty()) {
        updated.root_uri = root_uri;
      }
      for (auto& entry : self->detected) {
        if (entry.project_key == project_key) {
          envs_changed = (entry.snapshot.language_envs != updated.language_envs);
          snapshot_changed = (entry.snapshot != updated);
          if (snapshot_changed) {
            entry.snapshot = std::move(updated);
          }
          break;
        }
      }
    }
    if (snapshot_changed) {
      self->PublishSnapshot(true);
    }
    if (envs_changed) {
      self->NotifyLanguageEnvsChanged();
    }
  }

  BuildLogLine ParseLineWithCustomParsers(std::string_view raw_line, bool is_stderr, std::string_view base_dir,
      const std::vector<BuildLogParser>& custom_parsers) const {
    if (!custom_parsers.empty()) {
      const std::string clean = StripAnsiSequences(raw_line);
      for (const auto& parser : custom_parsers) {
        if (!parser) {
          continue;
        }
        if (auto link = parser(clean, is_stderr, base_dir)) {
          const BuildLogSeverity sev = link->severity;
          return BuildLogLine{
              .text = clean,
              .is_stderr = is_stderr,
              .severity = sev,
              .link = std::move(link),
          };
        }
      }
    }
    return ParseBuildLogLine(raw_line, is_stderr, base_dir);
  }

  void AppendParsedLinesLocked(std::vector<BuildLogLine> parsed_lines) {
    for (auto& parsed : parsed_lines) {
      if (parsed.severity == BuildLogSeverity::Error) {
        ++execution.error_count;
      } else if (parsed.severity == BuildLogSeverity::Warning) {
        ++execution.warning_count;
      }
      if (log_lines.size() >= kMaxBufferedLogLines) {
        log_lines.erase(log_lines.begin(), log_lines.begin() + 500);
      }
      log_lines.push_back(std::move(parsed));
    }
  }

  void AppendOutputChunk(std::string_view chunk, bool is_stderr, std::string_view base_dir) {
    std::vector<std::string> completed_lines;
    std::vector<BuildLogParser> custom_parsers;
    {
      std::lock_guard lock(mutex);
      std::string& partial = is_stderr ? partial_stderr : partial_stdout;
      std::size_t pos = 0;
      while (pos < chunk.size()) {
        const std::size_t nl = chunk.find('\n', pos);
        if (nl == std::string_view::npos) {
          partial.append(chunk.data() + pos, chunk.size() - pos);
          break;
        }
        partial.append(chunk.data() + pos, nl - pos);
        if (!partial.empty() && partial.back() == '\r') {
          partial.pop_back();
        }
        completed_lines.push_back(std::move(partial));
        partial.clear();
        pos = nl + 1;
      }
      if (!completed_lines.empty() && !log_parsers.empty()) {
        custom_parsers.reserve(log_parsers.size());
        for (const auto& [_, fn] : log_parsers) {
          custom_parsers.push_back(fn);
        }
      }
    }
    if (completed_lines.empty()) {
      return;
    }
    std::vector<BuildLogLine> parsed;
    parsed.reserve(completed_lines.size());
    for (const auto& line : completed_lines) {
      parsed.push_back(ParseLineWithCustomParsers(line, is_stderr, base_dir, custom_parsers));
    }
    {
      std::lock_guard lock(mutex);
      AppendParsedLinesLocked(std::move(parsed));
    }
    log_revision_cell.Set(log_revision_cell.Get() + 1);
    PublishSnapshot(false);
  }

  void FlushPartialOutput(std::string_view base_dir) {
    std::string out_line;
    std::string err_line;
    std::vector<BuildLogParser> custom_parsers;
    {
      std::lock_guard lock(mutex);
      out_line = std::move(partial_stdout);
      partial_stdout.clear();
      err_line = std::move(partial_stderr);
      partial_stderr.clear();
      if ((!out_line.empty() || !err_line.empty()) && !log_parsers.empty()) {
        custom_parsers.reserve(log_parsers.size());
        for (const auto& [_, fn] : log_parsers) {
          custom_parsers.push_back(fn);
        }
      }
    }
    if (out_line.empty() && err_line.empty()) {
      return;
    }
    std::vector<BuildLogLine> parsed;
    if (!out_line.empty()) {
      parsed.push_back(ParseLineWithCustomParsers(out_line, false, base_dir, custom_parsers));
    }
    if (!err_line.empty()) {
      parsed.push_back(ParseLineWithCustomParsers(err_line, true, base_dir, custom_parsers));
    }
    {
      std::lock_guard lock(mutex);
      AppendParsedLinesLocked(std::move(parsed));
    }
    log_revision_cell.Set(log_revision_cell.Get() + 1);
    PublishSnapshot(false);
  }

  void AppendInfoLine(std::string text, BuildLogSeverity severity = BuildLogSeverity::Info) {
    {
      std::lock_guard lock(mutex);
      if (log_lines.size() >= kMaxBufferedLogLines) {
        log_lines.erase(log_lines.begin(), log_lines.begin() + 500);
      }
      log_lines.push_back(BuildLogLine{
          .text = std::move(text),
          .is_stderr = (severity == BuildLogSeverity::Error),
          .severity = severity,
          .link = std::nullopt,
      });
    }
    log_revision_cell.Set(log_revision_cell.Get() + 1);
  }

  class StreamingOutputSink final : public sdk::OutputSink {
  public:
    StreamingOutputSink(std::weak_ptr<Impl> owner, std::string base_dir)
        : owner_(std::move(owner)), base_dir_(std::move(base_dir)) {}

    Task<void> OnOutputAsync(std::string text, bool is_stderr) override {
      if (auto self = owner_.lock()) {
        self->AppendOutputChunk(text, is_stderr, base_dir_);
      }
      co_return;
    }

    Task<void> OnProgressAsync(sdk::ProgressUpdate progress) override {
      if (auto self = owner_.lock()) {
        {
          std::lock_guard lock(self->mutex);
          if (progress.done) {
            self->execution.progress.reset();
          } else {
            self->execution.progress = std::move(progress);
          }
        }
        self->PublishSnapshot(false);
      }
      co_return;
    }

    Task<void> OnDiagnosticAsync(sdk::BuildDiagnostic diagnostic) override {
      if (auto self = owner_.lock()) {
        BuildLogSeverity sev = BuildLogSeverity::Info;
        switch (diagnostic.severity) {
          case sdk::DiagnosticSeverity::Error:
            sev = BuildLogSeverity::Error;
            break;
          case sdk::DiagnosticSeverity::Warning:
            sev = BuildLogSeverity::Warning;
            break;
          case sdk::DiagnosticSeverity::Information:
          case sdk::DiagnosticSeverity::Hint:
            sev = BuildLogSeverity::Info;
            break;
        }
        std::optional<BuildDiagnosticLink> link;
        if (!diagnostic.uri.empty()) {
          const std::string norm_uri = NormalizeUri(diagnostic.uri);
          std::string display = diagnostic.display_location;
          if (display.empty()) {
            display = ExtractFilename(norm_uri) + ":" + std::to_string(diagnostic.line + 1U) + ":" +
                      std::to_string(diagnostic.column + 1U);
          }
          link = BuildDiagnosticLink{
              .uri = norm_uri,
              .line = diagnostic.line,
              .column = diagnostic.column,
              .severity = sev,
              .display_location = std::move(display),
          };
        }
        {
          std::lock_guard lock(self->mutex);
          if (sev == BuildLogSeverity::Error) {
            ++self->execution.error_count;
          } else if (sev == BuildLogSeverity::Warning) {
            ++self->execution.warning_count;
          }
          if (self->log_lines.size() >= kMaxBufferedLogLines) {
            self->log_lines.erase(self->log_lines.begin(), self->log_lines.begin() + 500);
          }
          self->log_lines.push_back(BuildLogLine{
              .text = StripAnsiSequences(diagnostic.message),
              .is_stderr = (sev == BuildLogSeverity::Error || sev == BuildLogSeverity::Warning),
              .severity = sev,
              .link = std::move(link),
          });
        }
        self->log_revision_cell.Set(self->log_revision_cell.Get() + 1);
        self->PublishSnapshot(false);
      }
      co_return;
    }

  private:
    std::weak_ptr<Impl> owner_;
    std::string base_dir_;
  };

  class EventSinkImpl final : public sdk::ProjectEventSink {
  public:
    explicit EventSinkImpl(std::weak_ptr<Impl> owner) : owner_(std::move(owner)) {}

    Task<void> OnDevicesChangedAsync(std::string system_id, std::vector<sdk::TargetDevice> devices) override {
      if (auto self = owner_.lock()) {
        bool updated = false;
        {
          std::lock_guard lock(self->mutex);
          for (const auto& entry : self->detected) {
            if (entry.project_key == self->active_project_key && entry.system_id == system_id) {
              ++self->device_refresh_gen;
              self->devices = std::move(devices);
              self->devices_project_key = entry.project_key;
              self->EnsureValidSelectionsLocked();
              updated = true;
              break;
            }
          }
        }
        if (updated) {
          self->PublishSnapshot(false);
        }
      }
      co_return;
    }

    Task<void> OnProjectInvalidatedAsync(std::string system_id, std::string root_uri) override {
      if (auto self = owner_.lock()) {
        const std::string key = ProjectManager::MakeProjectKey(system_id, root_uri);
        bool marked = false;
        {
          std::lock_guard lock(self->mutex);
          for (const auto& entry : self->detected) {
            if (entry.project_key == key) {
              if (self->stale_keys.insert(key).second) {
                marked = true;
              }
              break;
            }
          }
        }
        if (marked) {
          self->PublishSnapshot(false);
        }
      }
      co_return;
    }

    Task<void> OnProgressAsync(std::string system_id, sdk::ProgressUpdate progress) override {
      if (auto self = owner_.lock()) {
        bool updated = false;
        {
          std::lock_guard lock(self->mutex);
          const std::string& target_key =
              !self->execution.project_key.empty() ? self->execution.project_key : self->active_project_key;
          for (const auto& entry : self->detected) {
            if (entry.project_key == target_key && entry.system_id == system_id) {
              if (progress.done) {
                self->execution.progress.reset();
              } else {
                self->execution.progress = std::move(progress);
              }
              updated = true;
              break;
            }
          }
        }
        if (updated) {
          self->PublishSnapshot(false);
        }
      }
      co_return;
    }

  private:
    std::weak_ptr<Impl> owner_;
  };

  static Task<std::vector<sdk::TargetDevice>> RefreshDevicesForActiveImpl(std::weak_ptr<Impl> weak_impl) {
    auto self = weak_impl.lock();
    if (!self) {
      co_return std::vector<sdk::TargetDevice>{};
    }
    std::shared_ptr<sdk::ProjectSystem> system;
    std::string target_key;
    std::string root_uri;
    std::uint64_t gen = 0;
    {
      std::lock_guard lock(self->mutex);
      target_key = self->active_project_key;
      gen = ++self->device_refresh_gen;
      for (const auto& entry : self->detected) {
        if (entry.project_key == target_key) {
          root_uri = entry.root_uri;
          if (const auto it = self->systems.find(entry.system_id); it != self->systems.end()) {
            system = it->second.system;
          }
          break;
        }
      }
    }
    if (!system) {
      co_return std::vector<sdk::TargetDevice>{};
    }
    std::vector<sdk::TargetDevice> list;
    try {
      list = co_await system->ListDevicesAsync(root_uri);
    } catch (...) {
      co_return std::vector<sdk::TargetDevice>{};
    }
    self = weak_impl.lock();
    if (!self) {
      co_return list;
    }
    bool applied = false;
    {
      std::lock_guard lock(self->mutex);
      if (self->active_project_key == target_key && self->device_refresh_gen == gen) {
        self->devices = list;
        self->devices_project_key = target_key;
        self->EnsureValidSelectionsLocked();
        applied = true;
      }
    }
    if (applied) {
      self->PublishSnapshot(false);
    }
    co_return list;
  }
};

ProjectManager::ProjectManager(std::shared_ptr<WorkspaceService> workspace,
    std::shared_ptr<IdeStateStore> state_store, std::optional<TaskScope> task_scope)
    : impl_(std::make_shared<Impl>(std::move(workspace), std::move(state_store), std::move(task_scope))) {}

ProjectManager::~ProjectManager() {
  StopActive();
  std::map<std::string, sdk::Subscription<>, std::less<>> doomed_subs;
  {
    std::lock_guard lock(impl_->mutex);
    doomed_subs = std::move(impl_->event_subscriptions);
    impl_->event_subscriptions.clear();
  }
}

std::string ProjectManager::MakeProjectKey(std::string_view system_id, std::string_view root_uri) {
  std::string key;
  key.reserve(system_id.size() + 1 + root_uri.size());
  key.append(system_id);
  key.push_back('|');
  key.append(NormalizeUri(root_uri));
  return key;
}

Task<void> ProjectManager::ReloadRunConfigsAsync() {
  std::shared_ptr<IdeStateStore> store;
  std::string key;
  std::uint64_t epoch = 0;
  bool switched_workspace = false;
  {
    std::lock_guard lock(impl_->mutex);
    store = impl_->state_store;
    if (!store) {
      co_return;
    }
    key = WorkspaceRunConfigsKey(impl_->workspace);
    epoch = ++impl_->config_load_epoch;
    if (impl_->loaded_configs_key != key) {
      impl_->saved_run_configs.clear();
      impl_->loaded_configs_key = key;
      switched_workspace = true;
    }
  }

  auto raw = co_await store->GetPreferenceAsync(key);
  bool changed = switched_workspace;
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->config_load_epoch != epoch || WorkspaceRunConfigsKey(impl_->workspace) != key) {
      co_return;
    }
    if (raw.Succeeded() && raw.Value().has_value()) {
      std::vector<RunConfiguration> parsed;
      std::string parsed_active;
      if (detail::ParseSavedRunConfigs(*raw.Value(), parsed, parsed_active)) {
        for (auto& cfg : parsed) {
          impl_->NormalizeSavedConfigLocked(cfg);
        }
        impl_->saved_run_configs = std::move(parsed);
        if (!parsed_active.empty()) {
          impl_->active_run_config_id = std::move(parsed_active);
        }
        changed = true;
      }
    }
    impl_->EnsureValidSelectionsLocked();
  }
  if (changed) {
    impl_->PublishSnapshot(false);
  }
}

Task<void> ProjectManager::SaveRunConfigsAsync() {
  std::shared_ptr<IdeStateStore> store;
  std::string key;
  std::string payload;
  {
    std::lock_guard lock(impl_->mutex);
    store = impl_->state_store;
    if (!store) {
      co_return;
    }
    key = WorkspaceRunConfigsKey(impl_->workspace);
    impl_->loaded_configs_key = key;
    impl_->pending_config_persists.erase(key);
    payload = detail::SerializeSavedRunConfigs(impl_->saved_run_configs, impl_->active_run_config_id);
  }
  (void)co_await store->SetPreferenceAsync(key, payload);
}

std::vector<RunConfiguration> ProjectManager::RunConfigurations() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->MaterializeRunConfigsLocked();
}

std::optional<RunConfiguration> ProjectManager::FindRunConfiguration(std::string_view config_id) const {
  std::lock_guard lock(impl_->mutex);
  return impl_->FindMaterializedConfigLocked(config_id);
}

std::optional<RunConfiguration> ProjectManager::ActiveRunConfiguration() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->FindMaterializedConfigLocked(impl_->active_run_config_id);
}

RunConfiguration ProjectManager::SaveRunConfiguration(RunConfiguration config) {
  RunConfiguration stored;
  {
    std::lock_guard lock(impl_->mutex);
    ++impl_->config_load_epoch;
    impl_->NormalizeSavedConfigLocked(config);
    const std::string id = config.id;
    bool replaced = false;
    for (auto& existing : impl_->saved_run_configs) {
      if (existing.id == id) {
        existing = std::move(config);
        replaced = true;
        break;
      }
    }
    if (!replaced) {
      impl_->saved_run_configs.push_back(std::move(config));
    }
    impl_->EnsureValidSelectionsLocked();
    if (auto materialized = impl_->FindMaterializedConfigLocked(id)) {
      stored = std::move(*materialized);
    }
  }
  impl_->SchedulePersistRunConfigs();
  impl_->PublishSnapshot(false);
  return stored;
}

bool ProjectManager::DeleteOrResetRunConfiguration(std::string_view config_id) {
  bool removed = false;
  {
    std::lock_guard lock(impl_->mutex);
    for (auto it = impl_->saved_run_configs.begin(); it != impl_->saved_run_configs.end(); ++it) {
      if (it->id == config_id) {
        impl_->saved_run_configs.erase(it);
        ++impl_->config_load_epoch;
        impl_->EnsureValidSelectionsLocked();
        removed = true;
        break;
      }
    }
  }
  if (removed) {
    impl_->SchedulePersistRunConfigs();
    impl_->PublishSnapshot(false);
  }
  return removed;
}

void ProjectManager::ReplaceRunConfigurations(
    std::vector<RunConfiguration> configs,
    std::optional<std::string> active_id
) {
  {
    std::lock_guard lock(impl_->mutex);
    ++impl_->config_load_epoch;
    std::set<std::string, std::less<>> seen_ids;
    std::vector<RunConfiguration> next_saved;
    next_saved.reserve(configs.size());
    for (auto& cfg : configs) {
      if (cfg.origin == RunConfigOrigin::AutoDetected) {
        continue;
      }
      impl_->NormalizeSavedConfigLocked(cfg);
      if (!seen_ids.insert(cfg.id).second) {
        cfg.origin = RunConfigOrigin::UserCreated;
        cfg.id = "user:" + std::to_string(impl_->next_user_config_seq++);
        seen_ids.insert(cfg.id);
      }
      next_saved.push_back(std::move(cfg));
    }
    impl_->saved_run_configs = std::move(next_saved);
    if (active_id && !active_id->empty()) {
      impl_->active_run_config_id = *active_id;
    }
    impl_->EnsureValidSelectionsLocked();
  }
  impl_->SchedulePersistRunConfigs();
  impl_->PublishSnapshot(false);
}

void ProjectManager::RegisterSystem(ProjectSystemDescriptor descriptor, std::shared_ptr<sdk::ProjectSystem> system) {
  if (!system || descriptor.system_id.empty()) {
    return;
  }
  std::lock_guard lock(impl_->mutex);
  const std::string id = descriptor.system_id;
  impl_->systems.insert_or_assign(id, RegisteredProjectSystem{std::move(descriptor), std::move(system)});
}

bool ProjectManager::UnregisterSystem(std::string_view system_id) {
  bool removed = false;
  bool projects_changed = false;
  bool active_removed = false;
  std::optional<TaskScope> scope;
  std::vector<sdk::Subscription<>> doomed_subs;
  {
    std::lock_guard lock(impl_->mutex);
    if (const auto it = impl_->systems.find(system_id); it != impl_->systems.end()) {
      impl_->systems.erase(it);
      removed = true;
    }
    const std::size_t before = impl_->detected.size();
    for (const auto& entry : impl_->detected) {
      if (entry.system_id == system_id) {
        if (entry.project_key == impl_->active_project_key) {
          active_removed = true;
        }
        if (const auto sub_it = impl_->event_subscriptions.find(entry.project_key);
            sub_it != impl_->event_subscriptions.end()) {
          doomed_subs.push_back(std::move(sub_it->second));
          impl_->event_subscriptions.erase(sub_it);
        }
        impl_->stale_keys.erase(entry.project_key);
      }
    }
    impl_->detected.erase(
        std::remove_if(impl_->detected.begin(), impl_->detected.end(),
                       [&](const DetectedProjectEntry& e) { return e.system_id == system_id; }),
        impl_->detected.end()
    );
    projects_changed = (impl_->detected.size() != before);
    if (active_removed) {
      ++impl_->device_refresh_gen;
      impl_->devices.clear();
      impl_->devices_project_key.clear();
      impl_->active_device_id.clear();
      scope = impl_->task_scope;
    }
  }
  doomed_subs.clear();
  if (projects_changed) {
    impl_->PublishSnapshot(true);
    impl_->NotifyLanguageEnvsChanged();
    if (active_removed && scope) {
      std::weak_ptr<Impl> weak_impl = impl_;
      try {
        scope->Launch([weak_impl]() -> Task<void> { (void)co_await Impl::RefreshDevicesForActiveImpl(weak_impl); });
      } catch (const std::logic_error&) {
        // Application TaskScope is already closed during shutdown.
      }
    }
  }
  return removed;
}

std::size_t ProjectManager::UnregisterPlugin(std::string_view plugin_id) {
  if (plugin_id.empty()) {
    return 0;
  }
  std::vector<std::string> doomed_ids;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& [id, entry] : impl_->systems) {
      if (entry.descriptor.plugin_id == plugin_id) {
        doomed_ids.push_back(id);
      }
    }
  }
  std::size_t removed = 0;
  for (const auto& id : doomed_ids) {
    if (UnregisterSystem(id)) {
      ++removed;
    }
  }
  return removed;
}

std::vector<ProjectSystemDescriptor> ProjectManager::RegisteredSystems() const {
  std::vector<ProjectSystemDescriptor> out;
  {
    std::lock_guard lock(impl_->mutex);
    out.reserve(impl_->systems.size());
    for (const auto& [_, entry] : impl_->systems) {
      out.push_back(entry.descriptor);
    }
  }
  std::sort(out.begin(), out.end(), [](const ProjectSystemDescriptor& a, const ProjectSystemDescriptor& b) {
    if (a.priority != b.priority) {
      return a.priority > b.priority;
    }
    return a.system_id < b.system_id;
  });
  return out;
}

Task<std::vector<ProjectSnapshot>> ProjectManager::ProbeAndSyncWorkspaceAsync() {
  if (!impl_->workspace) {
    co_return std::vector<ProjectSnapshot>{};
  }
  const WorkspaceSnapshot ws = impl_->workspace->Snapshot();
  if (ws.mode == WorkspaceMode::SingleFile || ws.folders.empty()) {
    detail::ProjectInternal::ResetForWorkspaceChange(*this);
    co_await ReloadRunConfigsAsync();
    co_return std::vector<ProjectSnapshot>{};
  }

  // Restore persisted user/modified configurations before probing so standalone configs
  // work seamlessly even in folders with zero detected build systems.
  co_await ReloadRunConfigsAsync();

  std::vector<RegisteredProjectSystem> registered;
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->systems.empty()) {
      co_return std::vector<ProjectSnapshot>{};
    }
    registered.reserve(impl_->systems.size());
    for (const auto& [_, entry] : impl_->systems) {
      registered.push_back(entry);
    }
    impl_->activity = ProjectActivity::Probing;
  }
  impl_->PublishSnapshot(false);

  std::vector<DetectedProjectEntry> next_detected;
  std::map<std::string, sdk::Subscription<>, std::less<>> next_subscriptions;
  auto event_sink = std::make_shared<Impl::EventSinkImpl>(impl_);
  for (const auto& folder : ws.folders) {
    const std::string root_uri = NormalizeUri(folder.uri);
    const std::string base_dir = UriToLocalPath(root_uri).value_or(std::string{});
    for (const auto& reg : registered) {
      sdk::ProjectProbeResult probe;
      try {
        probe = co_await reg.system->ProbeAsync(root_uri);
      } catch (...) {
        continue;
      }
      if (!probe.detected) {
        continue;
      }

      {
        std::lock_guard lock(impl_->mutex);
        impl_->activity = ProjectActivity::Syncing;
      }
      impl_->PublishSnapshot(false);

      auto sink = std::make_shared<Impl::StreamingOutputSink>(impl_, base_dir);
      try {
        ProjectSnapshot snap = co_await reg.system->SyncAsync(root_uri, std::nullopt, sink);
        if (snap.system_id.empty()) {
          snap.system_id = reg.descriptor.system_id;
        }
        if (snap.root_uri.empty()) {
          snap.root_uri = root_uri;
        }
        if (snap.name.empty()) {
          snap.name = probe.project_name.empty() ? folder.name : probe.project_name;
        }
        std::vector<std::string> normalized_markers;
        normalized_markers.reserve(probe.marker_uris.size());
        for (const auto& m : probe.marker_uris) {
          normalized_markers.push_back(NormalizeUri(m));
        }
        const std::string proj_key = MakeProjectKey(reg.descriptor.system_id, snap.root_uri);
        try {
          auto sub = co_await reg.system->SubscribeEventsAsync(snap.root_uri, event_sink);
          next_subscriptions.emplace(proj_key, std::move(sub));
        } catch (...) {
          // Optional subscription failures must not block project sync.
        }
        next_detected.push_back(DetectedProjectEntry{
            .project_key = proj_key,
            .system_id = reg.descriptor.system_id,
            .root_uri = snap.root_uri,
            .priority = reg.descriptor.priority,
            .confidence = probe.confidence,
            .marker_uris = std::move(normalized_markers),
            .snapshot = std::move(snap),
        });
      } catch (...) {
        // Skip failing project system without blocking coexisting systems.
      }
    }
  }

  std::sort(next_detected.begin(), next_detected.end(),
            [](const DetectedProjectEntry& a, const DetectedProjectEntry& b) {
              if (a.confidence != b.confidence) {
                return a.confidence > b.confidence;
              }
              if (a.priority != b.priority) {
                return a.priority > b.priority;
              }
              return a.project_key < b.project_key;
            });

  std::vector<ProjectSnapshot> result;
  std::map<std::string, sdk::Subscription<>, std::less<>> old_subscriptions;
  {
    std::lock_guard lock(impl_->mutex);
    old_subscriptions = std::move(impl_->event_subscriptions);
    impl_->event_subscriptions = std::move(next_subscriptions);
    impl_->detected = std::move(next_detected);
    impl_->stale_keys.clear();
    impl_->activity = ProjectActivity::Idle;
    impl_->EnsureValidSelectionsLocked();
    result.reserve(impl_->detected.size());
    for (const auto& e : impl_->detected) {
      result.push_back(e.snapshot);
    }
  }
  old_subscriptions.clear();
  impl_->PublishSnapshot(true);
  impl_->NotifyLanguageEnvsChanged();

  if (!result.empty()) {
    (void)co_await RefreshDevicesAsync();
  }
  co_return result;
}

Task<IoResult<ProjectSnapshot>> ProjectManager::SyncProjectAsync(std::string project_key,
    std::optional<std::string> requested_variant_id) {
  std::shared_ptr<sdk::ProjectSystem> system;
  std::string system_id;
  std::string root_uri;
  std::string display_name;
  std::optional<std::string> effective_variant = requested_variant_id;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& entry : impl_->detected) {
      if (entry.project_key == project_key) {
        system_id = entry.system_id;
        root_uri = entry.root_uri;
        display_name = entry.snapshot.name;
        if (!effective_variant && entry.project_key == impl_->active_project_key && !impl_->active_variant_id.empty()) {
          effective_variant = impl_->active_variant_id;
        }
        break;
      }
    }
    if (!system_id.empty()) {
      if (const auto it = impl_->systems.find(system_id); it != impl_->systems.end()) {
        system = it->second.system;
      }
    }
  }
  if (!system) {
    co_return IoResult<ProjectSnapshot>::Failure({IoErrorCode::NotFound, "Project not found: " + project_key});
  }

  const std::string base_dir = UriToLocalPath(root_uri).value_or(std::string{});
  auto cancel = std::make_shared<IdeProcessCancelToken>();
  const std::uint64_t exec_id = impl_->next_exec_id.fetch_add(1, std::memory_order_relaxed);
  {
    std::lock_guard lock(impl_->mutex);
    impl_->active_cancel = cancel;
    impl_->activity = ProjectActivity::Syncing;
    impl_->log_lines.clear();
    impl_->partial_stdout.clear();
    impl_->partial_stderr.clear();
    impl_->execution = ProjectExecutionSummary{
        .id = exec_id,
        .project_key = project_key,
        .title = "Sync · " + display_name,
        .kind = ProjectExecutionKind::Sync,
        .status = ProjectExecutionStatus::Running,
        .exit_code = 0,
        .started_at_ms = NowMs(),
        .finished_at_ms = 0,
    };
  }
  impl_->log_revision_cell.Set(impl_->log_revision_cell.Get() + 1);
  impl_->PublishSnapshot(false);

  auto sink = std::make_shared<Impl::StreamingOutputSink>(impl_, base_dir);
  ProjectSnapshot updated;
  bool ok = true;
  std::string err_msg;
  try {
    updated = co_await system->SyncAsync(root_uri, effective_variant, sink);
  } catch (const std::exception& ex) {
    ok = false;
    err_msg = ex.what();
  } catch (...) {
    ok = false;
    err_msg = "Project synchronization failed";
  }

  impl_->FlushPartialOutput(base_dir);
  const bool was_stopped = cancel->IsCancelled();
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->active_cancel == cancel) {
      impl_->active_cancel.reset();
    }
    impl_->activity = ProjectActivity::Idle;
    impl_->execution.finished_at_ms = NowMs();
    impl_->execution.progress.reset();
    if (was_stopped) {
      impl_->execution.status = ProjectExecutionStatus::Stopped;
      impl_->execution.exit_code = -1;
    } else if (!ok) {
      impl_->execution.status = ProjectExecutionStatus::Failed;
      impl_->execution.exit_code = 1;
    } else {
      impl_->execution.status = ProjectExecutionStatus::Succeeded;
      impl_->execution.exit_code = 0;
      if (updated.system_id.empty()) {
        updated.system_id = system_id;
      }
      if (updated.root_uri.empty()) {
        updated.root_uri = root_uri;
      }
      for (auto& entry : impl_->detected) {
        if (entry.project_key == project_key) {
          entry.snapshot = updated;
          break;
        }
      }
      impl_->stale_keys.erase(project_key);
      if (project_key == impl_->active_project_key && !updated.active_variant_id.empty()) {
        impl_->active_variant_id = updated.active_variant_id;
      }
    }
  }
  if (!ok && !err_msg.empty()) {
    impl_->AppendInfoLine("Sync failed: " + err_msg, BuildLogSeverity::Error);
  }
  impl_->PublishSnapshot(ok);
  if (ok) {
    impl_->NotifyLanguageEnvsChanged();
    co_return IoResult<ProjectSnapshot>::Success(std::move(updated));
  }
  co_return IoResult<ProjectSnapshot>::Failure({IoErrorCode::Io, err_msg.empty() ? "Project sync failed" : err_msg});
}

Task<void> ProjectManager::SyncAllAsync() {
  std::vector<std::string> keys;
  {
    std::lock_guard lock(impl_->mutex);
    keys.reserve(impl_->detected.size());
    for (const auto& entry : impl_->detected) {
      keys.push_back(entry.project_key);
    }
  }
  if (keys.empty()) {
    (void)co_await ProbeAndSyncWorkspaceAsync();
    co_return;
  }
  for (const auto& key : keys) {
    (void)co_await SyncProjectAsync(key);
  }
  (void)co_await RefreshDevicesAsync();
}

Task<std::vector<sdk::TargetDevice>> ProjectManager::RefreshDevicesAsync() {
  co_return co_await Impl::RefreshDevicesForActiveImpl(impl_);
}

void ProjectManager::SetActiveProject(std::string project_key) {
  bool changed = false;
  bool should_refresh_devices = false;
  std::optional<TaskScope> scope;
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->active_project_key != project_key) {
      std::string prev_system_id;
      for (const auto& entry : impl_->detected) {
        if (entry.project_key == impl_->active_project_key) {
          prev_system_id = entry.system_id;
          break;
        }
      }
      for (const auto& entry : impl_->detected) {
        if (entry.project_key == project_key) {
          const bool system_switched = (!prev_system_id.empty() && prev_system_id != entry.system_id);
          impl_->active_project_key = std::move(project_key);
          impl_->active_variant_id = entry.snapshot.active_variant_id;
          impl_->active_run_config_id.clear();
          if (system_switched) {
            ++impl_->device_refresh_gen;
            impl_->devices.clear();
            impl_->devices_project_key.clear();
            impl_->active_device_id.clear();
          }
          impl_->EnsureValidSelectionsLocked();
          changed = true;
          should_refresh_devices = (impl_->devices_project_key != impl_->active_project_key);
          scope = impl_->task_scope;
          break;
        }
      }
    }
  }
  if (changed) {
    impl_->PublishSnapshot(false);
    impl_->NotifyLanguageEnvsChanged();
    if (should_refresh_devices && scope) {
      std::weak_ptr<Impl> weak_impl = impl_;
      scope->Launch([weak_impl]() -> Task<void> { (void)co_await Impl::RefreshDevicesForActiveImpl(weak_impl); });
    }
  }
}

void ProjectManager::SetActiveVariant(std::string variant_id) {
  bool changed = false;
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->active_variant_id != variant_id) {
      impl_->active_variant_id = std::move(variant_id);
      for (auto& entry : impl_->detected) {
        if (entry.project_key == impl_->active_project_key) {
          entry.snapshot.active_variant_id = impl_->active_variant_id;
          break;
        }
      }
      changed = true;
    }
  }
  if (changed) {
    impl_->PublishSnapshot(true);
  }
}

void ProjectManager::SetActiveRunConfig(std::string config_id) {
  bool changed = false;
  bool active_project_changed = false;
  bool should_refresh_devices = false;
  std::optional<TaskScope> scope;
  {
    std::lock_guard lock(impl_->mutex);
    const auto cfg = impl_->FindMaterializedConfigLocked(config_id);
    if (!cfg) {
      return;
    }
    const std::string target_project(cfg->ProjectKey());
    if (!target_project.empty() && target_project != impl_->active_project_key) {
      std::string prev_system_id;
      for (const auto& entry : impl_->detected) {
        if (entry.project_key == impl_->active_project_key) {
          prev_system_id = entry.system_id;
          break;
        }
      }
      for (const auto& entry : impl_->detected) {
        if (entry.project_key == target_project) {
          const bool system_switched = (!prev_system_id.empty() && prev_system_id != entry.system_id);
          impl_->active_project_key = target_project;
          impl_->active_variant_id = entry.snapshot.active_variant_id;
          if (system_switched) {
            ++impl_->device_refresh_gen;
            impl_->devices.clear();
            impl_->devices_project_key.clear();
            impl_->active_device_id.clear();
          }
          should_refresh_devices = (impl_->devices_project_key != impl_->active_project_key);
          scope = impl_->task_scope;
          changed = true;
          active_project_changed = true;
          break;
        }
      }
    }
    if (impl_->active_run_config_id != config_id) {
      impl_->active_run_config_id = std::move(config_id);
      changed = true;
    }
    if (changed) {
      ++impl_->config_load_epoch;
    }
    impl_->EnsureValidSelectionsLocked();
  }
  if (changed) {
    impl_->SchedulePersistRunConfigs();
    impl_->PublishSnapshot(false);
    if (active_project_changed) {
      impl_->NotifyLanguageEnvsChanged();
    }
    if (should_refresh_devices && scope) {
      std::weak_ptr<Impl> weak_impl = impl_;
      scope->Launch([weak_impl]() -> Task<void> { (void)co_await Impl::RefreshDevicesForActiveImpl(weak_impl); });
    }
  }
}

void ProjectManager::SetActiveDevice(std::string device_id) {
  bool changed = false;
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->active_device_id != device_id) {
      impl_->active_device_id = std::move(device_id);
      changed = true;
    }
  }
  if (changed) {
    impl_->PublishSnapshot(false);
  }
}

Task<IoResult<std::int32_t>> ProjectManager::BuildActiveAsync() {
  std::string project_key;
  std::string task_id;
  std::optional<std::string> device_id;
  {
    std::lock_guard lock(impl_->mutex);
    project_key = impl_->active_project_key;
    if (!impl_->active_device_id.empty()) {
      device_id = impl_->active_device_id;
    }
    if (const auto active = impl_->FindMaterializedConfigLocked(impl_->active_run_config_id)) {
      if (!active->ProjectKey().empty()) {
        project_key = std::string(active->ProjectKey());
      }
      if (!active->EffectiveBuildTaskId().empty()) {
        task_id = std::string(active->EffectiveBuildTaskId());
      }
    }
    for (const auto& entry : impl_->detected) {
      if (entry.project_key != project_key) {
        continue;
      }
      if (task_id.empty()) {
        for (const auto& t : entry.snapshot.tasks) {
          if (t.category == "build") {
            task_id = t.id;
            break;
          }
        }
      }
      if (task_id.empty() && !entry.snapshot.tasks.empty()) {
        task_id = entry.snapshot.tasks.front().id;
      }
      break;
    }
  }
  if (project_key.empty() || task_id.empty()) {
    co_return IoResult<std::int32_t>::Failure({IoErrorCode::NotFound, "No active build task available"});
  }
  co_return co_await RunTaskAsync(std::move(project_key), std::move(task_id), std::move(device_id));
}

Task<IoResult<std::int32_t>> ProjectManager::CleanActiveAsync() {
  std::string project_key;
  std::string task_id;
  std::optional<std::string> device_id;
  {
    std::lock_guard lock(impl_->mutex);
    project_key = impl_->active_project_key;
    if (!impl_->active_device_id.empty()) {
      device_id = impl_->active_device_id;
    }
    for (const auto& entry : impl_->detected) {
      if (entry.project_key != project_key) {
        continue;
      }
      for (const auto& t : entry.snapshot.tasks) {
        if (t.category == "clean") {
          task_id = t.id;
          break;
        }
      }
      break;
    }
  }
  if (project_key.empty() || task_id.empty()) {
    co_return IoResult<std::int32_t>::Failure({IoErrorCode::NotFound, "No clean task available for active project"});
  }
  co_return co_await RunTaskAsync(std::move(project_key), std::move(task_id), std::move(device_id));
}

Task<IoResult<std::int32_t>> ProjectManager::RunActiveAsync() {
  std::string config_id;
  std::optional<std::string> device_id;
  {
    std::lock_guard lock(impl_->mutex);
    config_id = impl_->active_run_config_id;
    if (!impl_->active_device_id.empty()) {
      device_id = impl_->active_device_id;
    }
  }
  if (config_id.empty()) {
    co_return IoResult<std::int32_t>::Failure({IoErrorCode::NotFound, "No active run configuration available"});
  }
  co_return co_await RunConfigurationAsync(std::move(config_id), std::move(device_id));
}

Task<IoResult<std::int32_t>> ProjectManager::RunTaskAsync(std::string project_key, std::string task_id,
    std::optional<std::string> device_id) {
  std::shared_ptr<sdk::ProjectSystem> system;
  std::string root_uri;
  std::string task_name = task_id;
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->active_cancel) {
      impl_->active_cancel->Cancel();
    }
    for (const auto& entry : impl_->detected) {
      if (entry.project_key == project_key) {
        root_uri = entry.root_uri;
        if (const auto it = impl_->systems.find(entry.system_id); it != impl_->systems.end()) {
          system = it->second.system;
        }
        for (const auto& t : entry.snapshot.tasks) {
          if (t.id == task_id) {
            task_name = t.name;
            break;
          }
        }
        if (!device_id && !impl_->active_device_id.empty()) {
          device_id = impl_->active_device_id;
        }
        break;
      }
    }
  }
  if (!system) {
    co_return IoResult<std::int32_t>::Failure({IoErrorCode::NotFound, "Project system unavailable"});
  }

  const std::string base_dir = UriToLocalPath(root_uri).value_or(std::string{});
  auto cancel = std::make_shared<IdeProcessCancelToken>();
  const std::uint64_t exec_id = impl_->next_exec_id.fetch_add(1, std::memory_order_relaxed);
  {
    std::lock_guard lock(impl_->mutex);
    impl_->active_cancel = cancel;
    impl_->activity = ProjectActivity::Building;
    impl_->log_lines.clear();
    impl_->partial_stdout.clear();
    impl_->partial_stderr.clear();
    impl_->execution = ProjectExecutionSummary{
        .id = exec_id,
        .project_key = project_key,
        .title = task_name,
        .kind = ProjectExecutionKind::Build,
        .status = ProjectExecutionStatus::Running,
        .exit_code = 0,
        .started_at_ms = NowMs(),
        .finished_at_ms = 0,
    };
  }
  impl_->log_revision_cell.Set(impl_->log_revision_cell.Get() + 1);
  impl_->PublishSnapshot(false);

  auto sink = std::make_shared<Impl::StreamingOutputSink>(impl_, base_dir);
  std::int32_t exit_code = 1;
  bool threw = false;
  std::string err_msg;
  try {
    exit_code = co_await system->RunTaskAsync(root_uri, task_id, device_id, sink);
  } catch (const std::exception& ex) {
    threw = true;
    err_msg = ex.what();
  } catch (...) {
    threw = true;
    err_msg = "Task execution failed";
  }

  impl_->FlushPartialOutput(base_dir);
  const bool stopped = cancel->IsCancelled();
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->active_cancel == cancel) {
      impl_->active_cancel.reset();
    }
    impl_->activity = ProjectActivity::Idle;
    impl_->execution.finished_at_ms = NowMs();
    impl_->execution.progress.reset();
    impl_->execution.exit_code = exit_code;
    if (stopped) {
      impl_->execution.status = ProjectExecutionStatus::Stopped;
    } else if (threw || exit_code != 0) {
      impl_->execution.status = ProjectExecutionStatus::Failed;
    } else {
      impl_->execution.status = ProjectExecutionStatus::Succeeded;
    }
  }
  if (threw && !err_msg.empty()) {
    impl_->AppendInfoLine(err_msg, BuildLogSeverity::Error);
  } else if (stopped) {
    impl_->AppendInfoLine("Stopped by user.", BuildLogSeverity::Warning);
  }
  impl_->PublishSnapshot(false);
  if (!threw && !stopped && exit_code == 0) {
    co_await Impl::RefreshProjectSnapshotSilentlyImpl(impl_, project_key);
  }
  if (threw) {
    co_return IoResult<std::int32_t>::Failure({IoErrorCode::Io, err_msg});
  }
  co_return IoResult<std::int32_t>::Success(exit_code);
}

Task<IoResult<std::int32_t>> ProjectManager::RunConfigurationAsync(std::string config_id,
    std::optional<std::string> device_id) {
  std::optional<RunConfiguration> config;
  std::shared_ptr<sdk::ProjectSystem> system;
  std::string project_key;
  std::string root_uri;
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->active_cancel) {
      impl_->active_cancel->Cancel();
    }
    config = impl_->FindMaterializedConfigLocked(config_id);
    if (!config) {
      co_return IoResult<std::int32_t>::Failure({IoErrorCode::NotFound, "Run configuration not found: " + config_id});
    }
    project_key = std::string(config->ProjectKey());
    if (!device_id && !impl_->active_device_id.empty()) {
      device_id = impl_->active_device_id;
    }
    if (!project_key.empty()) {
      for (const auto& entry : impl_->detected) {
        if (entry.project_key == project_key) {
          root_uri = entry.root_uri;
          if (const auto it = impl_->systems.find(entry.system_id); it != impl_->systems.end()) {
            system = it->second.system;
          }
          break;
        }
      }
    }
  }

  if (!config->SupportsRun()) {
    co_return IoResult<std::int32_t>::Failure(
        {IoErrorCode::Unsupported, "Attach configuration only supports debugging"});
  }

  // Uniform host-orchestrated pre-launch build for both ProjectTarget and Executable configs.
  const std::string build_task(config->EffectiveBuildTaskId());
  if (!config->SkipsBuild() && !build_task.empty() && !project_key.empty()) {
    auto build_res = co_await RunTaskAsync(project_key, build_task, device_id);
    if (!build_res.Succeeded() || build_res.Value() != 0) {
      co_return build_res;
    }
  }

  const std::string workspace_dir = ResolveWorkspaceDir(impl_->workspace, root_uri);
  std::optional<sdk::LaunchPlan> target_plan;
  const auto* target_launch = std::get_if<ProjectTargetLaunch>(&config->launch);
  if (target_launch) {
    if (!system || root_uri.empty()) {
      co_return IoResult<std::int32_t>::Failure({IoErrorCode::NotFound, "Project system unavailable"});
    }
    try {
      target_plan = co_await system->ResolveLaunchAsync(root_uri, target_launch->target_id, device_id);
    } catch (const std::exception& ex) {
      co_return IoResult<std::int32_t>::Failure({IoErrorCode::Io, ex.what()});
    } catch (...) {
      co_return IoResult<std::int32_t>::Failure({IoErrorCode::Io, "Failed to resolve launch plan"});
    }
  }

  const bool use_custom_runner = target_launch && (!target_plan || target_plan->mode == sdk::LaunchMode::CustomRunner);
  IdeProcessSpec local_spec;
  if (!use_custom_runner) {
    auto built = detail::BuildLocalRunProcessSpec(*config, target_plan, workspace_dir);
    if (!built.Succeeded()) {
      co_return IoResult<std::int32_t>::Failure(built.Error());
    }
    local_spec = std::move(built).Value();
  }

  const std::string base_dir =
      (!use_custom_runner && local_spec.working_directory) ? *local_spec.working_directory : workspace_dir;
  auto cancel = std::make_shared<IdeProcessCancelToken>();
  const std::uint64_t exec_id = impl_->next_exec_id.fetch_add(1, std::memory_order_relaxed);
  {
    std::lock_guard lock(impl_->mutex);
    impl_->active_cancel = cancel;
    impl_->activity = ProjectActivity::Running;
    impl_->log_lines.clear();
    impl_->partial_stdout.clear();
    impl_->partial_stderr.clear();
    impl_->execution = ProjectExecutionSummary{
        .id = exec_id,
        .project_key = project_key,
        .title = "Run · " + config->name,
        .kind = ProjectExecutionKind::Run,
        .status = ProjectExecutionStatus::Running,
        .exit_code = 0,
        .started_at_ms = NowMs(),
        .finished_at_ms = 0,
    };
  }
  impl_->log_revision_cell.Set(impl_->log_revision_cell.Get() + 1);
  impl_->PublishSnapshot(false);

  auto sink = std::make_shared<Impl::StreamingOutputSink>(impl_, base_dir);
  IoResult<std::int32_t> final_res = IoResult<std::int32_t>::Success(0);
  if (use_custom_runner) {
    const auto opts = detail::BuildCustomRunTargetOptions(*target_launch, workspace_dir);
    try {
      const std::int32_t rc =
          co_await system->RunTargetAsync(root_uri, target_launch->target_id, device_id, opts, sink);
      final_res = IoResult<std::int32_t>::Success(rc);
    } catch (const std::exception& ex) {
      final_res = IoResult<std::int32_t>::Failure({IoErrorCode::Io, ex.what()});
    } catch (...) {
      final_res = IoResult<std::int32_t>::Failure({IoErrorCode::Io, "Run target failed"});
    }
  } else {
    std::string banner = "$ " + local_spec.executable;
    if (!local_spec.arguments.empty()) {
      banner += " " + detail::JoinShellArguments(local_spec.arguments);
    }
    impl_->AppendInfoLine(std::move(banner), BuildLogSeverity::Command);
    final_res = co_await RunProcessStreamingAsync(std::move(local_spec), sink, cancel);
  }

  impl_->FlushPartialOutput(base_dir);
  const bool stopped = cancel->IsCancelled();
  const std::int32_t exit_code = final_res.Succeeded() ? final_res.Value() : 1;
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->active_cancel == cancel) {
      impl_->active_cancel.reset();
    }
    impl_->activity = ProjectActivity::Idle;
    impl_->execution.finished_at_ms = NowMs();
    impl_->execution.progress.reset();
    impl_->execution.exit_code = exit_code;
    if (stopped) {
      impl_->execution.status = ProjectExecutionStatus::Stopped;
    } else if (!final_res.Succeeded() || exit_code != 0) {
      impl_->execution.status = ProjectExecutionStatus::Failed;
    } else {
      impl_->execution.status = ProjectExecutionStatus::Succeeded;
    }
  }
  if (!final_res.Succeeded() && !final_res.Error().message.empty()) {
    impl_->AppendInfoLine(final_res.Error().message, BuildLogSeverity::Error);
  } else if (stopped) {
    impl_->AppendInfoLine("Stopped by user.", BuildLogSeverity::Warning);
  }
  impl_->PublishSnapshot(false);
  if (final_res.Succeeded() && !stopped && exit_code == 0 && !project_key.empty()) {
    co_await Impl::RefreshProjectSnapshotSilentlyImpl(impl_, project_key);
  }
  co_return final_res;
}

Task<IoResult<sdk::DapLaunchSpec>> ProjectManager::PrepareDebugAsync(std::string config_id,
    std::optional<std::string> device_id) {
  std::optional<RunConfiguration> config;
  std::shared_ptr<sdk::ProjectSystem> system;
  std::string root_uri;
  {
    std::lock_guard lock(impl_->mutex);
    if (config_id.empty()) {
      config_id = impl_->active_run_config_id;
    }
    if (!device_id && !impl_->active_device_id.empty()) {
      device_id = impl_->active_device_id;
    }
    config = impl_->FindMaterializedConfigLocked(config_id);
    if (!config) {
      co_return IoResult<sdk::DapLaunchSpec>::Failure(
          {IoErrorCode::NotFound, "No active run configuration available for debugging"});
    }
    const std::string_view proj_key = config->ProjectKey();
    if (!proj_key.empty()) {
      for (const auto& entry : impl_->detected) {
        if (entry.project_key == proj_key) {
          root_uri = entry.root_uri;
          if (const auto it = impl_->systems.find(entry.system_id); it != impl_->systems.end()) {
            system = it->second.system;
          }
          break;
        }
      }
    }
  }

  const std::string workspace_dir = ResolveWorkspaceDir(impl_->workspace, root_uri);
  std::optional<sdk::LaunchPlan> target_plan;
  if (const auto* target = std::get_if<ProjectTargetLaunch>(&config->launch)) {
    if (!system || root_uri.empty()) {
      co_return IoResult<sdk::DapLaunchSpec>::Failure(
          {IoErrorCode::NotFound, "Owning project system is unavailable for debugging"});
    }
    try {
      target_plan = co_await system->ResolveLaunchAsync(root_uri, target->target_id, device_id);
    } catch (const std::exception& ex) {
      co_return IoResult<sdk::DapLaunchSpec>::Failure({IoErrorCode::Io, ex.what()});
    } catch (...) {
      co_return IoResult<sdk::DapLaunchSpec>::Failure({IoErrorCode::Io, "Failed to resolve debug launch plan"});
    }
  }

  co_return detail::BuildDapLaunchSpec(*config, target_plan, workspace_dir);
}

void ProjectManager::StopActive() {
  std::shared_ptr<IdeProcessCancelToken> cancel;
  {
    std::lock_guard lock(impl_->mutex);
    cancel = impl_->active_cancel;
  }
  if (cancel) {
    cancel->Cancel();
  }
}

void ProjectManager::ClearLogs() {
  {
    std::lock_guard lock(impl_->mutex);
    impl_->log_lines.clear();
    impl_->partial_stdout.clear();
    impl_->partial_stderr.clear();
    impl_->execution.error_count = 0;
    impl_->execution.warning_count = 0;
  }
  impl_->log_revision_cell.Set(impl_->log_revision_cell.Get() + 1);
  impl_->PublishSnapshot(false);
}

std::shared_ptr<IdeProcessCancelToken> ProjectManager::ActiveCancelToken() const noexcept {
  std::lock_guard lock(impl_->mutex);
  return impl_->active_cancel;
}

void detail::ProjectInternal::HandleWorkspaceFileChange(ProjectManager& projects, std::string_view changed_uri) {
  auto& impl_ = projects.impl_;
  const std::string norm = NormalizeUri(changed_uri);
  bool marked = false;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& entry : impl_->detected) {
      const auto sys_it = impl_->systems.find(entry.system_id);
      static const std::vector<std::string> kEmptyPatterns;
      const auto& patterns = (sys_it != impl_->systems.end()) ? sys_it->second.descriptor.manifest_patterns
                                                              : kEmptyPatterns;
      if (MatchesProjectManifest(entry, patterns, norm, impl_->workspace.get())) {
        if (impl_->stale_keys.insert(entry.project_key).second) {
          marked = true;
        }
      }
    }
  }
  if (marked) {
    impl_->PublishSnapshot(false);
  }
}

void detail::ProjectInternal::ResetForWorkspaceChange(ProjectManager& projects) {
  auto& impl_ = projects.impl_;
  projects.StopActive();
  std::map<std::string, sdk::Subscription<>, std::less<>> doomed_subs;
  {
    std::lock_guard lock(impl_->mutex);
    doomed_subs = std::move(impl_->event_subscriptions);
    impl_->event_subscriptions.clear();
    impl_->detected.clear();
    impl_->saved_run_configs.clear();
    impl_->loaded_configs_key.clear();
    ++impl_->config_load_epoch;
    impl_->stale_keys.clear();
    impl_->devices.clear();
    impl_->devices_project_key.clear();
    ++impl_->device_refresh_gen;
    impl_->active_project_key.clear();
    impl_->active_variant_id.clear();
    impl_->active_run_config_id.clear();
    impl_->active_device_id.clear();
    impl_->activity = ProjectActivity::Idle;
    impl_->execution = {};
    impl_->log_lines.clear();
    impl_->partial_stdout.clear();
    impl_->partial_stderr.clear();
  }
  doomed_subs.clear();
  impl_->log_revision_cell.Set(impl_->log_revision_cell.Get() + 1);
  impl_->PublishSnapshot(false);
  impl_->NotifyLanguageEnvsChanged();
}

ProjectServiceSnapshot ProjectManager::Snapshot() const {
  return impl_->snapshot_cell.Get();
}

State<ProjectServiceSnapshot> ProjectManager::ObservableSnapshot() const {
  return impl_->snapshot_cell.Observable();
}

std::vector<BuildLogLine> ProjectManager::LogLines() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->log_lines;
}

State<std::uint64_t> ProjectManager::ObservableLogRevision() const {
  return impl_->log_revision_cell.Observable();
}

std::vector<sdk::LanguageWorkspaceEnv> ProjectManager::AllLanguageEnvs() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->CollectLanguageEnvsLocked();
}

IdeSubscription ProjectManager::SubscribeSnapshotChanged(std::function<void(const ProjectServiceSnapshot&)> listener) {
  if (!listener) {
    return {};
  }
  std::uint64_t id = 0;
  {
    std::lock_guard lock(impl_->mutex);
    id = impl_->next_snapshot_listener_id++;
    impl_->snapshot_listeners.emplace(id, std::move(listener));
  }
  std::weak_ptr<Impl> weak = impl_;
  return IdeSubscription([weak, id] {
    if (auto self = weak.lock()) {
      std::lock_guard lock(self->mutex);
      self->snapshot_listeners.erase(id);
    }
  });
}

IdeSubscription ProjectManager::SubscribeLanguageEnvsChanged(
    std::function<void(std::vector<sdk::LanguageWorkspaceEnv>)> listener) {
  if (!listener) {
    return {};
  }
  std::uint64_t id = 0;
  {
    std::lock_guard lock(impl_->mutex);
    id = impl_->next_env_listener_id++;
    impl_->env_listeners.emplace(id, std::move(listener));
  }
  std::weak_ptr<Impl> weak = impl_;
  return IdeSubscription([weak, id] {
    if (auto self = weak.lock()) {
      std::lock_guard lock(self->mutex);
      self->env_listeners.erase(id);
    }
  });
}

IdeSubscription ProjectManager::RegisterLogParser(BuildLogParser parser) {
  if (!parser) {
    return {};
  }
  std::uint64_t id = 0;
  {
    std::lock_guard lock(impl_->mutex);
    id = impl_->next_log_parser_id++;
    impl_->log_parsers.emplace_back(id, std::move(parser));
  }
  std::weak_ptr<Impl> weak = impl_;
  return IdeSubscription([weak, id] {
    if (auto self = weak.lock()) {
      std::lock_guard lock(self->mutex);
      std::erase_if(self->log_parsers, [id](const auto& pair) { return pair.first == id; });
    }
  });
}

} // namespace huxerui::ide
