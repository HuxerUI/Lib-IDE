#include <huxerui/ide/project.h>
#include <huxerui/ide/vfs.h>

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
  const std::size_t slash = uri.find_last_of('/');
  return slash == std::string_view::npos ? std::string(uri) : std::string(uri.substr(slash + 1));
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

bool MatchesProjectManifest(
    const DetectedProjectEntry& entry,
    const std::vector<std::string>& manifest_patterns,
    std::string_view norm_uri,
    const WorkspaceService* workspace
) {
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
  std::map<std::string, RegisteredProjectSystem, std::less<>> systems;
  std::vector<DetectedProjectEntry> detected;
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

  explicit Impl(std::shared_ptr<WorkspaceService> ws) : workspace(std::move(ws)) {}

  void EnsureValidSelectionsLocked() {
    if (detected.empty()) {
      active_project_key.clear();
      active_variant_id.clear();
      active_run_config_id.clear();
      return;
    }

    auto find_active = [&]() -> const DetectedProjectEntry* {
      for (const auto& entry : detected) {
        if (entry.project_key == active_project_key) {
          return &entry;
        }
      }
      return nullptr;
    };

    const DetectedProjectEntry* active = find_active();
    if (!active) {
      active_project_key = detected.front().project_key;
      active = &detected.front();
    }

    // Align active_variant_id.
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

    // Align active_run_config_id.
    bool rc_ok = false;
    for (const auto& rc : active->snapshot.run_configs) {
      if (rc.id == active_run_config_id) {
        rc_ok = true;
        break;
      }
    }
    if (!rc_ok) {
      active_run_config_id = active->snapshot.run_configs.empty()
                                 ? std::string{}
                                 : active->snapshot.run_configs.front().id;
    }

    // Align active_device_id.
    if (!devices.empty()) {
      bool dev_ok = false;
      for (const auto& d : devices) {
        if (d.id == active_device_id) {
          dev_ok = true;
          break;
        }
      }
      if (!dev_ok) {
        // Prefer first online device.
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
      workspace->SetProjects(std::move(ws_projects));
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

  BuildLogLine ParseLineWithCustomParsers(
      std::string_view raw_line,
      bool is_stderr,
      std::string_view base_dir,
      const std::vector<BuildLogParser>& custom_parsers
  ) const {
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
          const std::string norm_uri = VfsRegistry::NormalizeUri(diagnostic.uri);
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

// ---------------------------------------------------------------------------
// ProjectManager Public API
// ---------------------------------------------------------------------------

ProjectManager::ProjectManager(std::shared_ptr<WorkspaceService> workspace)
    : impl_(std::make_shared<Impl>(std::move(workspace))) {}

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
  key.append(VfsRegistry::NormalizeUri(root_uri));
  return key;
}

void ProjectManager::BindTaskScope(TaskScope scope) {
  std::lock_guard lock(impl_->mutex);
  impl_->task_scope = std::move(scope);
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
  if (ws.mode == WorkspaceMode::L0_SingleFile || ws.folders.empty()) {
    ResetForWorkspaceChange();
    co_return std::vector<ProjectSnapshot>{};
  }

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
    const std::string root_uri = VfsRegistry::NormalizeUri(folder.uri);
    const std::string base_dir = VfsRegistry::UriToLocalPath(root_uri).value_or(std::string{});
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
          normalized_markers.push_back(VfsRegistry::NormalizeUri(m));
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

Task<IoResult<ProjectSnapshot>> ProjectManager::SyncProjectAsync(
    std::string project_key,
    std::optional<std::string> requested_variant_id
) {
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

  const std::string base_dir = VfsRegistry::UriToLocalPath(root_uri).value_or(std::string{});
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

void ProjectManager::SetActiveRunConfig(std::string project_key, std::string run_config_id) {
  bool changed = false;
  bool active_project_changed = false;
  bool should_refresh_devices = false;
  std::optional<TaskScope> scope;
  {
    std::lock_guard lock(impl_->mutex);
    if (!project_key.empty() && project_key != impl_->active_project_key) {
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
    if (impl_->active_run_config_id != run_config_id) {
      impl_->active_run_config_id = std::move(run_config_id);
      changed = true;
    }
    impl_->EnsureValidSelectionsLocked();
  }
  if (changed) {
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
    for (const auto& entry : impl_->detected) {
      if (entry.project_key != project_key) {
        continue;
      }
      for (const auto& rc : entry.snapshot.run_configs) {
        if (rc.id == impl_->active_run_config_id && !rc.build_task_id.empty()) {
          task_id = rc.build_task_id;
          break;
        }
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
  std::string project_key;
  std::string run_config_id;
  std::optional<std::string> device_id;
  {
    std::lock_guard lock(impl_->mutex);
    project_key = impl_->active_project_key;
    run_config_id = impl_->active_run_config_id;
    if (!impl_->active_device_id.empty()) {
      device_id = impl_->active_device_id;
    }
  }
  if (project_key.empty() || run_config_id.empty()) {
    co_return IoResult<std::int32_t>::Failure({IoErrorCode::NotFound, "No active run configuration available"});
  }
  co_return co_await RunConfigurationAsync(std::move(project_key), std::move(run_config_id), std::move(device_id));
}

Task<IoResult<std::int32_t>> ProjectManager::RunTaskAsync(
    std::string project_key,
    std::string task_id,
    std::optional<std::string> device_id
) {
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

  const std::string base_dir = VfsRegistry::UriToLocalPath(root_uri).value_or(std::string{});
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

Task<IoResult<std::int32_t>> ProjectManager::RunConfigurationAsync(
    std::string project_key,
    std::string run_config_id,
    std::optional<std::string> device_id
) {
  std::shared_ptr<sdk::ProjectSystem> system;
  std::string root_uri;
  std::string run_name = run_config_id;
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
        for (const auto& rc : entry.snapshot.run_configs) {
          if (rc.id == run_config_id) {
            run_name = rc.name;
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

  const std::string base_dir = VfsRegistry::UriToLocalPath(root_uri).value_or(std::string{});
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
        .title = "Run · " + run_name,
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
  std::int32_t exit_code = 1;
  bool threw = false;
  std::string err_msg;
  try {
    exit_code = co_await system->RunConfigurationAsync(root_uri, run_config_id, device_id, sink);
  } catch (const std::exception& ex) {
    threw = true;
    err_msg = ex.what();
  } catch (...) {
    threw = true;
    err_msg = "Run configuration failed";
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

Task<IoResult<sdk::DapLaunchSpec>> ProjectManager::PrepareDebugAsync(
    std::string project_key,
    std::string run_config_id,
    std::optional<std::string> device_id
) {
  std::shared_ptr<sdk::ProjectSystem> system;
  std::string root_uri;
  {
    std::lock_guard lock(impl_->mutex);
    if (project_key.empty()) {
      project_key = impl_->active_project_key;
    }
    if (run_config_id.empty()) {
      run_config_id = impl_->active_run_config_id;
    }
    if (!device_id && !impl_->active_device_id.empty()) {
      device_id = impl_->active_device_id;
    }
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
  if (!system || root_uri.empty() || run_config_id.empty()) {
    co_return IoResult<sdk::DapLaunchSpec>::Failure(
        {IoErrorCode::NotFound, "No active project run configuration available for debugging"});
  }
  try {
    auto spec = co_await system->PrepareDebugAsync(root_uri, run_config_id, device_id);
    if (!spec) {
      co_return IoResult<sdk::DapLaunchSpec>::Failure(
          {IoErrorCode::Unsupported, "Selected run configuration does not support debugging on this target"});
    }
    co_return IoResult<sdk::DapLaunchSpec>::Success(std::move(*spec));
  } catch (const std::exception& ex) {
    co_return IoResult<sdk::DapLaunchSpec>::Failure({IoErrorCode::Io, ex.what()});
  } catch (...) {
    co_return IoResult<sdk::DapLaunchSpec>::Failure({IoErrorCode::Io, "Failed to prepare debug launch specification"});
  }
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

void ProjectManager::HandleWorkspaceFileChange(std::string_view changed_uri) {
  const std::string norm = VfsRegistry::NormalizeUri(changed_uri);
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

void ProjectManager::ResetForWorkspaceChange() {
  StopActive();
  std::map<std::string, sdk::Subscription<>, std::less<>> doomed_subs;
  {
    std::lock_guard lock(impl_->mutex);
    doomed_subs = std::move(impl_->event_subscriptions);
    impl_->event_subscriptions.clear();
    impl_->detected.clear();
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

IdeSubscription ProjectManager::SubscribeSnapshotChanged(
    std::function<void(const ProjectServiceSnapshot&)> listener
) {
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
    std::function<void(std::vector<sdk::LanguageWorkspaceEnv>)> listener
) {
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
