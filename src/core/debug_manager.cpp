#include <huxerui/ide/debug.h>
#include <huxerui/ide/vfs.h>

#include "core/dap_client.h"
#include "core/runtime_internal.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <filesystem>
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

using Json = nlohmann::json;

constexpr std::size_t kMaxConsoleEntries = 2000;

std::string WorkspacePersistenceKey(const std::shared_ptr<WorkspaceService>& workspace) {
  if (!workspace) {
    return "global";
  }
  const std::string root = workspace->Snapshot().active_folder_uri;
  return root.empty() ? std::string("global") : VfsRegistry::NormalizeUri(root);
}

std::string ShortFileName(std::string_view uri_or_path) {
  const std::size_t slash = uri_or_path.find_last_of("/\\");
  return slash == std::string_view::npos ? std::string(uri_or_path) : std::string(uri_or_path.substr(slash + 1));
}

bool HasExecutablePathSeparator(std::string_view exe) {
  return exe.find('/') != std::string_view::npos || exe.find('\\') != std::string_view::npos;
}

std::uint32_t CountNewlines(std::string_view text) {
  std::uint32_t count = 0;
  for (char c : text) {
    if (c == '\n') {
      ++count;
    }
  }
  return count;
}

std::string TrimWhitespace(std::string_view s) {
  std::size_t start = 0;
  while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
    ++start;
  }
  std::size_t end = s.size();
  while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
    --end;
  }
  return std::string(s.substr(start, end - start));
}

std::string NormalizeSourcePathToUri(std::string_view path_str) {
  if (path_str.empty()) {
    return {};
  }
  if (path_str.find("://") != std::string_view::npos) {
    return VfsRegistry::NormalizeUri(path_str);
  }
  return VfsRegistry::LocalPathToUri(std::string(path_str));
}

struct RegisteredDebugProvider final {
  DebugProviderDescriptor descriptor;
  std::shared_ptr<sdk::DebugProvider> provider;
  std::function<bool()> availability_probe;
};

} // namespace

struct DebugManager::Impl final : std::enable_shared_from_this<Impl> {
  std::shared_ptr<WorkspaceService> workspace;
  std::shared_ptr<DocumentManager> documents;
  std::shared_ptr<ProjectManager> projects;

  mutable std::mutex mutex;
  std::optional<TaskScope> task_scope;
  std::shared_ptr<IdeStateStore> state_store;
  std::function<void(std::string, TextPosition)> source_navigator;
  std::function<void(std::string_view, std::string, bool)> diagnostic_logger;
  bool build_before_launch = true;

  std::map<std::string, RegisteredDebugProvider, std::less<>> providers;

  // Breakpoints ordered logically by id; grouped by URI when syncing with DAP.
  std::vector<DebugBreakpoint> breakpoints;
  std::uint64_t next_bp_id = 1;
  std::uint64_t breakpoints_revision = 0;

  // Watch expressions persisted per workspace.
  std::vector<DebugWatchExpression> watches;
  std::uint64_t next_watch_id = 1;

  // Active DAP session state.
  std::shared_ptr<detail::DapClient> client;
  std::uint64_t session_generation = 0;
  std::uint64_t workspace_restore_epoch = 0;
  DebugSessionStatus status = DebugSessionStatus::Idle;
  std::string session_title;
  std::string adapter_id;
  std::optional<sdk::DapLaunchSpec> last_launch_spec;
  std::string last_session_title;
  bool supports_configuration_done = true;
  bool supports_conditional_breakpoints = true;
  bool supports_hit_conditional_breakpoints = true;
  bool supports_log_points = true;

  std::string stop_reason;
  std::string stop_description;
  std::int64_t active_thread_id = 0;
  std::int64_t active_frame_id = 0;
  std::optional<DebugStackFrame> active_frame;
  std::vector<DebugThread> threads;
  std::vector<DebugStackFrame> frames;
  std::vector<DebugScope> scopes;
  std::map<std::int64_t, std::vector<DebugVariable>> variables_by_ref;

  std::vector<DebugConsoleEntry> console_entries;
  std::uint64_t next_console_id = 1;
  std::string last_error;

  detail::ReactiveCell<DebugServiceSnapshot> snapshot_cell{};

  std::uint64_t next_listener_id = 1;
  std::map<std::uint64_t, std::function<void(std::string_view)>> bp_listeners;
  std::map<std::uint64_t, std::function<void(const std::optional<DebugStackFrame>&)>> frame_listeners;

  Impl(
      std::shared_ptr<WorkspaceService> ws,
      std::shared_ptr<DocumentManager> docs,
      std::shared_ptr<ProjectManager> projs
  )
      : workspace(std::move(ws)), documents(std::move(docs)), projects(std::move(projs)) {}

  DebugServiceSnapshot BuildSnapshotLocked() const {
    DebugServiceSnapshot snap;
    snap.status = status;
    snap.session_title = session_title;
    snap.adapter_id = adapter_id;
    snap.stop_reason = stop_reason;
    snap.stop_description = stop_description;
    snap.active_thread_id = active_thread_id;
    snap.active_frame_id = active_frame_id;
    snap.active_frame = active_frame;
    snap.threads = threads;
    snap.frames = frames;
    snap.scopes = scopes;
    snap.variables_by_ref = variables_by_ref;
    snap.watches = watches;
    snap.console_entries = console_entries;
    snap.last_error = last_error;
    snap.breakpoints_revision = breakpoints_revision;
    return snap;
  }

  void PublishSnapshot() {
    DebugServiceSnapshot next;
    {
      std::lock_guard lock(mutex);
      next = BuildSnapshotLocked();
    }
    snapshot_cell.Set(std::move(next));
  }

  void NotifyBreakpointsChanged(std::string uri) {
    std::vector<std::function<void(std::string_view)>> listeners;
    {
      std::lock_guard lock(mutex);
      ++breakpoints_revision;
      listeners.reserve(bp_listeners.size());
      for (const auto& [_, fn] : bp_listeners) {
        if (fn) {
          listeners.push_back(fn);
        }
      }
    }
    PublishSnapshot();
    for (const auto& fn : listeners) {
      fn(uri);
    }
  }

  void NotifyStoppedFrameChanged() {
    std::optional<DebugStackFrame> frame;
    std::vector<std::function<void(const std::optional<DebugStackFrame>&)>> listeners;
    {
      std::lock_guard lock(mutex);
      frame = active_frame;
      listeners.reserve(frame_listeners.size());
      for (const auto& [_, fn] : frame_listeners) {
        if (fn) {
          listeners.push_back(fn);
        }
      }
    }
    for (const auto& fn : listeners) {
      fn(frame);
    }
  }

  void LogDiagnostic(std::string_view source, std::string message, bool is_error) {
    std::function<void(std::string_view, std::string, bool)> logger;
    {
      std::lock_guard lock(mutex);
      logger = diagnostic_logger;
    }
    if (logger) {
      logger(source, std::move(message), is_error);
    }
  }

  void AppendConsoleLocked(
      DebugConsoleCategory category,
      std::string text,
      std::string source_uri = {},
      std::uint32_t line = 0
  ) {
    std::string cleaned = StripAnsiSequences(text);
    while (!cleaned.empty() && (cleaned.back() == '\n' || cleaned.back() == '\r')) {
      cleaned.pop_back();
    }
    if (cleaned.empty()) {
      return;
    }
    console_entries.push_back(DebugConsoleEntry{
        .id = next_console_id++,
        .category = category,
        .text = std::move(cleaned),
        .source_uri = std::move(source_uri),
        .line = line,
    });
    if (console_entries.size() > kMaxConsoleEntries) {
      console_entries.erase(
          console_entries.begin(),
          console_entries.begin() + static_cast<std::ptrdiff_t>(console_entries.size() - kMaxConsoleEntries)
      );
    }
  }

  void AppendConsole(
      DebugConsoleCategory category,
      std::string text,
      std::string source_uri = {},
      std::uint32_t line = 0
  ) {
    {
      std::lock_guard lock(mutex);
      AppendConsoleLocked(category, std::move(text), std::move(source_uri), line);
    }
    PublishSnapshot();
  }

  void SchedulePersistBreakpointsAndWatches() {
    std::shared_ptr<IdeStateStore> store;
    std::optional<TaskScope> scope;
    std::string ws_key;
    std::string bp_json;
    std::string watch_json;
    {
      std::lock_guard lock(mutex);
      store = state_store;
      scope = task_scope;
      ws_key = WorkspacePersistenceKey(workspace);

      Json bp_arr = Json::array();
      for (const auto& bp : breakpoints) {
        bp_arr.push_back(Json{
            {"uri", bp.uri},
            {"line", bp.line},
            {"enabled", bp.enabled},
            {"condition", bp.condition},
            {"hitCondition", bp.hit_condition},
            {"logMessage", bp.log_message},
        });
      }
      bp_json = bp_arr.dump();

      Json w_arr = Json::array();
      for (const auto& w : watches) {
        w_arr.push_back(w.expression);
      }
      watch_json = w_arr.dump();
    }
    if (!store || !scope) {
      return;
    }
    scope->Launch([store, ws_key = std::move(ws_key), bp_json = std::move(bp_json),
                   watch_json = std::move(watch_json)]() -> Task<void> {
      (void)co_await store->SetPreferenceAsync("debug.breakpoints." + ws_key, bp_json);
      (void)co_await store->SetPreferenceAsync("debug.watches." + ws_key, watch_json);
    });
  }

  static Task<void> SyncBreakpointsForUriImpl(std::weak_ptr<Impl> weak_impl, std::string uri) {
    auto self = weak_impl.lock();
    if (!self) {
      co_return;
    }
    const std::string canonical = VfsRegistry::NormalizeUri(uri);
    const auto local_opt = VfsRegistry::UriToLocalPath(canonical);
    if (!local_opt || local_opt->empty()) {
      co_return;
    }

    std::shared_ptr<detail::DapClient> active_client;
    std::uint64_t gen = 0;
    std::vector<DebugBreakpoint> file_bps;
    bool supports_cond = true;
    bool supports_hit = true;
    bool supports_log = true;
    {
      std::lock_guard lock(self->mutex);
      if (!self->client || !self->client->IsOpen() ||
          (self->status != DebugSessionStatus::Starting && self->status != DebugSessionStatus::Running &&
           self->status != DebugSessionStatus::Paused)) {
        co_return;
      }
      active_client = self->client;
      gen = self->session_generation;
      supports_cond = self->supports_conditional_breakpoints;
      supports_hit = self->supports_hit_conditional_breakpoints;
      supports_log = self->supports_log_points;
      for (const auto& bp : self->breakpoints) {
        if (bp.uri == canonical && bp.enabled) {
          file_bps.push_back(bp);
        }
      }
    }

    Json bp_array = Json::array();
    for (const auto& bp : file_bps) {
      Json item{{"line", bp.line + 1}};
      if (supports_cond && !bp.condition.empty()) {
        item["condition"] = bp.condition;
      }
      if (supports_hit && !bp.hit_condition.empty()) {
        item["hitCondition"] = bp.hit_condition;
      }
      if (supports_log && !bp.log_message.empty()) {
        item["logMessage"] = bp.log_message;
      }
      bp_array.push_back(std::move(item));
    }

    Json args{
        {"source", Json{{"path", *local_opt}, {"name", ShortFileName(*local_opt)}}},
        {"breakpoints", std::move(bp_array)},
    };

    auto res = co_await active_client->SendRequestAsync("setBreakpoints", std::move(args));
    if (!res.Succeeded()) {
      co_return;
    }

    const Json& body = res.Value();
    {
      std::lock_guard lock(self->mutex);
      if (self->session_generation != gen) {
        co_return;
      }
      // Reset runtime status for all breakpoints in this file before applying adapter response.
      for (auto& bp : self->breakpoints) {
        if (bp.uri == canonical) {
          bp.verified = false;
          bp.verified_line.reset();
          bp.message.clear();
        }
      }
      if (body.contains("breakpoints") && body["breakpoints"].is_array()) {
        const auto& resp_bps = body["breakpoints"];
        const std::size_t count = std::min(file_bps.size(), resp_bps.size());
        for (std::size_t i = 0; i < count; ++i) {
          const std::uint64_t target_id = file_bps[i].id;
          const Json& r = resp_bps[i];
          if (!r.is_object()) {
            continue;
          }
          for (auto& stored : self->breakpoints) {
            if (stored.id != target_id) {
              continue;
            }
            stored.verified = r.value("verified", false);
            if (r.contains("line") && r["line"].is_number_integer()) {
              const std::int64_t l1 = r["line"].get<std::int64_t>();
              if (l1 >= 1) {
                stored.verified_line = static_cast<std::uint32_t>(l1 - 1);
              }
            }
            if (r.contains("message") && r["message"].is_string()) {
              stored.message = r["message"].get<std::string>();
            }
            break;
          }
        }
      }
    }
    self->NotifyBreakpointsChanged(canonical);
  }

  void ScheduleLiveBreakpointSync(const std::string& canonical_uri) {
    std::optional<TaskScope> scope;
    bool session_live = false;
    {
      std::lock_guard lock(mutex);
      scope = task_scope;
      session_live = client && client->IsOpen() &&
                     (status == DebugSessionStatus::Running || status == DebugSessionStatus::Paused);
    }
    if (session_live && scope) {
      std::weak_ptr<Impl> weak = shared_from_this();
      scope->Launch([weak, canonical_uri]() -> Task<void> {
        co_await SyncBreakpointsForUriImpl(weak, canonical_uri);
      });
    }
  }

  static std::vector<DebugVariable> ParseVariablesResponse(const Json& body) {
    std::vector<DebugVariable> out;
    if (!body.is_object() || !body.contains("variables") || !body["variables"].is_array()) {
      return out;
    }
    for (const auto& v : body["variables"]) {
      if (!v.is_object()) {
        continue;
      }
      DebugVariable item;
      item.name = v.value("name", std::string{});
      item.value = v.value("value", std::string{});
      item.type = v.value("type", std::string{});
      item.evaluate_name = v.value("evaluateName", std::string{});
      item.variables_reference = v.value("variablesReference", std::int64_t{0});
      item.named_variables = static_cast<std::uint32_t>(std::max<std::int64_t>(0, v.value("namedVariables", std::int64_t{0})));
      item.indexed_variables =
          static_cast<std::uint32_t>(std::max<std::int64_t>(0, v.value("indexedVariables", std::int64_t{0})));
      out.push_back(std::move(item));
    }
    return out;
  }

  static Task<void> EvaluateAllWatchesImpl(std::weak_ptr<Impl> weak_impl) {
    auto self = weak_impl.lock();
    if (!self) {
      co_return;
    }
    std::shared_ptr<detail::DapClient> active_client;
    std::uint64_t gen = 0;
    std::int64_t frame_id = 0;
    std::vector<std::pair<std::uint64_t, std::string>> to_eval;
    {
      std::lock_guard lock(self->mutex);
      if (!self->client || !self->client->IsOpen() || self->status != DebugSessionStatus::Paused) {
        co_return;
      }
      active_client = self->client;
      gen = self->session_generation;
      frame_id = self->active_frame_id;
      for (auto& w : self->watches) {
        w.evaluating = true;
        w.error.clear();
        to_eval.emplace_back(w.id, w.expression);
      }
    }
    if (to_eval.empty()) {
      co_return;
    }
    self->PublishSnapshot();

    for (const auto& [watch_id, expr] : to_eval) {
      Json args{{"expression", expr}, {"context", "watch"}};
      if (frame_id != 0) {
        args["frameId"] = frame_id;
      }
      auto res = co_await active_client->SendRequestAsync("evaluate", std::move(args));
      {
        std::lock_guard lock(self->mutex);
        if (self->session_generation != gen) {
          co_return;
        }
        for (auto& w : self->watches) {
          if (w.id != watch_id) {
            continue;
          }
          w.evaluating = false;
          if (res.Succeeded()) {
            const Json& b = res.Value();
            w.value = b.value("result", std::string{});
            w.type = b.value("type", std::string{});
            w.variables_reference = b.value("variablesReference", std::int64_t{0});
            w.error.clear();
          } else {
            w.value.clear();
            w.type.clear();
            w.variables_reference = 0;
            w.error = res.Error().message;
          }
          break;
        }
      }
    }
    self->PublishSnapshot();
  }

  static Task<void> RefreshFrameScopesAndLocalsImpl(
      std::weak_ptr<Impl> weak_impl,
      std::int64_t frame_id,
      bool navigate_to_source
  ) {
    auto self = weak_impl.lock();
    if (!self) {
      co_return;
    }
    std::shared_ptr<detail::DapClient> active_client;
    std::uint64_t gen = 0;
    std::optional<DebugStackFrame> chosen_frame;
    std::function<void(std::string, TextPosition)> navigator;
    {
      std::lock_guard lock(self->mutex);
      if (!self->client || !self->client->IsOpen() || self->status != DebugSessionStatus::Paused) {
        co_return;
      }
      active_client = self->client;
      gen = self->session_generation;
      self->active_frame_id = frame_id;
      self->active_frame.reset();
      for (const auto& f : self->frames) {
        if (f.id == frame_id) {
          self->active_frame = f;
          chosen_frame = f;
          break;
        }
      }
      self->scopes.clear();
      self->variables_by_ref.clear();
      navigator = self->source_navigator;
    }

    self->PublishSnapshot();
    self->NotifyStoppedFrameChanged();

    if (navigate_to_source && navigator && chosen_frame && !chosen_frame->source_uri.empty()) {
      navigator(chosen_frame->source_uri, TextPosition{chosen_frame->line, chosen_frame->column});
    }

    auto scopes_res = co_await active_client->SendRequestAsync("scopes", Json{{"frameId", frame_id}});
    std::vector<DebugScope> parsed_scopes;
    if (scopes_res.Succeeded() && scopes_res.Value().contains("scopes") && scopes_res.Value()["scopes"].is_array()) {
      for (const auto& sc : scopes_res.Value()["scopes"]) {
        if (!sc.is_object()) {
          continue;
        }
        DebugScope ds;
        ds.name = sc.value("name", std::string("Scope"));
        ds.variables_reference = sc.value("variablesReference", std::int64_t{0});
        ds.expensive = sc.value("expensive", false);
        ds.presentation_hint = sc.value("presentationHint", std::string{});
        parsed_scopes.push_back(std::move(ds));
      }
    }

    {
      std::lock_guard lock(self->mutex);
      if (self->session_generation != gen || self->active_frame_id != frame_id) {
        co_return;
      }
      self->scopes = parsed_scopes;
    }
    self->PublishSnapshot();

    // Automatically populate non-expensive scopes (such as Locals and Arguments).
    for (const auto& sc : parsed_scopes) {
      if (sc.expensive || sc.variables_reference <= 0) {
        continue;
      }
      auto var_res =
          co_await active_client->SendRequestAsync("variables", Json{{"variablesReference", sc.variables_reference}});
      if (!var_res.Succeeded()) {
        continue;
      }
      auto vars = ParseVariablesResponse(var_res.Value());
      std::lock_guard lock(self->mutex);
      if (self->session_generation != gen || self->active_frame_id != frame_id) {
        co_return;
      }
      self->variables_by_ref[sc.variables_reference] = std::move(vars);
    }
    self->PublishSnapshot();
    co_await EvaluateAllWatchesImpl(weak_impl);
  }

  static Task<void> RefreshThreadStackImpl(
      std::weak_ptr<Impl> weak_impl,
      std::int64_t thread_id,
      bool navigate_to_source
  ) {
    auto self = weak_impl.lock();
    if (!self) {
      co_return;
    }
    std::shared_ptr<detail::DapClient> active_client;
    std::uint64_t gen = 0;
    {
      std::lock_guard lock(self->mutex);
      if (!self->client || !self->client->IsOpen() || self->status != DebugSessionStatus::Paused) {
        co_return;
      }
      active_client = self->client;
      gen = self->session_generation;
      self->active_thread_id = thread_id;
    }

    auto stack_res = co_await active_client->SendRequestAsync(
        "stackTrace", Json{{"threadId", thread_id}, {"startFrame", 0}, {"levels", 25}});

    std::vector<DebugStackFrame> parsed_frames;
    if (stack_res.Succeeded() && stack_res.Value().contains("stackFrames") &&
        stack_res.Value()["stackFrames"].is_array()) {
      for (const auto& fr : stack_res.Value()["stackFrames"]) {
        if (!fr.is_object()) {
          continue;
        }
        DebugStackFrame df;
        df.id = fr.value("id", std::int64_t{0});
        df.name = fr.value("name", std::string("<frame>"));
        const std::int64_t line1 = fr.value("line", std::int64_t{1});
        const std::int64_t col1 = fr.value("column", std::int64_t{1});
        df.line = static_cast<std::uint32_t>(std::max<std::int64_t>(0, line1 - 1));
        df.column = static_cast<std::uint32_t>(std::max<std::int64_t>(0, col1 - 1));
        df.presentation_hint = fr.value("presentationHint", std::string{});
        if (fr.contains("moduleId") && fr["moduleId"].is_string()) {
          df.module_name = fr["moduleId"].get<std::string>();
        }
        if (fr.contains("source") && fr["source"].is_object()) {
          const auto& src = fr["source"];
          const std::string raw_path = src.value("path", std::string{});
          df.source_name = src.value("name", std::string{});
          if (!raw_path.empty()) {
            df.source_uri = NormalizeSourcePathToUri(raw_path);
            if (df.source_name.empty()) {
              df.source_name = ShortFileName(raw_path);
            }
          }
        }
        parsed_frames.push_back(std::move(df));
      }
    }

    std::int64_t top_frame_id = 0;
    {
      std::lock_guard lock(self->mutex);
      if (self->session_generation != gen) {
        co_return;
      }
      self->frames = std::move(parsed_frames);
      if (!self->frames.empty()) {
        top_frame_id = self->frames.front().id;
      } else {
        self->active_frame_id = 0;
        self->active_frame.reset();
        self->scopes.clear();
        self->variables_by_ref.clear();
      }
    }
    self->PublishSnapshot();

    if (top_frame_id != 0) {
      co_await RefreshFrameScopesAndLocalsImpl(weak_impl, top_frame_id, navigate_to_source);
    } else {
      self->NotifyStoppedFrameChanged();
    }
  }

  static Task<void> HandleStoppedEventImpl(
      std::weak_ptr<Impl> weak_impl,
      std::uint64_t gen,
      std::int64_t stopped_thread_id,
      std::string reason,
      std::string description
  ) {
    auto self = weak_impl.lock();
    if (!self) {
      co_return;
    }
    std::shared_ptr<detail::DapClient> active_client;
    {
      std::lock_guard lock(self->mutex);
      if (self->session_generation != gen || !self->client || !self->client->IsOpen()) {
        co_return;
      }
      active_client = self->client;
      self->status = DebugSessionStatus::Paused;
      self->stop_reason = std::move(reason);
      self->stop_description = std::move(description);
      if (stopped_thread_id != 0) {
        self->active_thread_id = stopped_thread_id;
      }
    }
    self->PublishSnapshot();

    auto threads_res = co_await active_client->SendRequestAsync("threads", Json::object());
    std::vector<DebugThread> parsed_threads;
    if (threads_res.Succeeded() && threads_res.Value().contains("threads") &&
        threads_res.Value()["threads"].is_array()) {
      for (const auto& t : threads_res.Value()["threads"]) {
        if (!t.is_object()) {
          continue;
        }
        DebugThread ti;
        ti.id = t.value("id", std::int64_t{0});
        ti.name = t.value("name", std::string("Thread ") + std::to_string(ti.id));
        ti.stopped = (stopped_thread_id != 0 && ti.id == stopped_thread_id);
        parsed_threads.push_back(std::move(ti));
      }
    }

    std::int64_t target_thread = stopped_thread_id;
    {
      std::lock_guard lock(self->mutex);
      if (self->session_generation != gen) {
        co_return;
      }
      self->threads = std::move(parsed_threads);
      if (target_thread == 0 && !self->threads.empty()) {
        target_thread = self->threads.front().id;
        self->threads.front().stopped = true;
      }
      self->active_thread_id = target_thread;
    }
    self->PublishSnapshot();

    if (target_thread != 0) {
      co_await RefreshThreadStackImpl(weak_impl, target_thread, true);
    }
  }

  void HandleIncomingEvent(std::uint64_t gen, std::string event_name, Json body) {
    if (event_name == "stopped") {
      const std::int64_t tid = body.value("threadId", std::int64_t{0});
      const std::string reason = body.value("reason", std::string("stopped"));
      const std::string desc = body.value("description", body.value("text", std::string{}));
      std::optional<TaskScope> scope;
      {
        std::lock_guard lock(mutex);
        if (session_generation != gen) {
          return;
        }
        scope = task_scope;
      }
      if (scope) {
        std::weak_ptr<Impl> weak = shared_from_this();
        scope->Launch([weak, gen, tid, reason, desc]() -> Task<void> {
          co_await HandleStoppedEventImpl(weak, gen, tid, reason, desc);
        });
      }
      return;
    }

    if (event_name == "continued") {
      bool changed = false;
      {
        std::lock_guard lock(mutex);
        if (session_generation != gen) {
          return;
        }
        status = DebugSessionStatus::Running;
        stop_reason.clear();
        stop_description.clear();
        active_frame_id = 0;
        active_frame.reset();
        frames.clear();
        scopes.clear();
        variables_by_ref.clear();
        changed = true;
      }
      if (changed) {
        PublishSnapshot();
        NotifyStoppedFrameChanged();
      }
      return;
    }

    if (event_name == "output") {
      const std::string cat = body.value("category", std::string("console"));
      if (cat == "telemetry") {
        return;
      }
      const std::string out = body.value("output", std::string{});
      DebugConsoleCategory kind = DebugConsoleCategory::Console;
      if (cat == "stdout") {
        kind = DebugConsoleCategory::Stdout;
      } else if (cat == "stderr") {
        kind = DebugConsoleCategory::Stderr;
      }
      std::string src_uri;
      std::uint32_t line = 0;
      if (body.contains("source") && body["source"].is_object()) {
        const std::string raw = body["source"].value("path", std::string{});
        if (!raw.empty()) {
          src_uri = NormalizeSourcePathToUri(raw);
        }
      }
      if (body.contains("line") && body["line"].is_number_integer()) {
        line = static_cast<std::uint32_t>(std::max<std::int64_t>(0, body["line"].get<std::int64_t>() - 1));
      }
      AppendConsole(kind, out, std::move(src_uri), line);
      return;
    }

    if (event_name == "breakpoint") {
      if (!body.contains("breakpoint") || !body["breakpoint"].is_object()) {
        return;
      }
      const Json& b = body["breakpoint"];
      std::string affected_uri;
      if (b.contains("source") && b["source"].is_object()) {
        affected_uri = NormalizeSourcePathToUri(b["source"].value("path", std::string{}));
      }
      if (!affected_uri.empty() && b.contains("line") && b["line"].is_number_integer()) {
        const std::uint32_t line0 =
            static_cast<std::uint32_t>(std::max<std::int64_t>(0, b["line"].get<std::int64_t>() - 1));
        bool updated = false;
        {
          std::lock_guard lock(mutex);
          if (session_generation != gen) {
            return;
          }
          for (auto& bp : breakpoints) {
            if (bp.uri == affected_uri && (bp.line == line0 || (bp.verified_line && *bp.verified_line == line0))) {
              bp.verified = b.value("verified", bp.verified);
              bp.verified_line = line0;
              if (b.contains("message") && b["message"].is_string()) {
                bp.message = b["message"].get<std::string>();
              }
              updated = true;
              break;
            }
          }
        }
        if (updated) {
          NotifyBreakpointsChanged(affected_uri);
        }
      }
      return;
    }

    if (event_name == "exited") {
      const std::int64_t code = body.value("exitCode", std::int64_t{0});
      AppendConsole(DebugConsoleCategory::Console, "Process exited with code " + std::to_string(code));
      return;
    }

    if (event_name == "terminated") {
      std::optional<TaskScope> scope;
      {
        std::lock_guard lock(mutex);
        if (session_generation != gen) {
          return;
        }
        scope = task_scope;
      }
      if (scope) {
        std::weak_ptr<Impl> weak = shared_from_this();
        scope->Launch([weak, gen]() -> Task<void> { co_await FinalizeSessionImpl(weak, gen, std::string{}, true); });
      }
      return;
    }
  }

  static Task<void> FinalizeSessionImpl(
      std::weak_ptr<Impl> weak_impl,
      std::uint64_t gen,
      std::string error_msg,
      bool graceful_close
  ) {
    auto self = weak_impl.lock();
    if (!self) {
      co_return;
    }
    std::shared_ptr<detail::DapClient> old_client;
    {
      std::lock_guard lock(self->mutex);
      if (self->session_generation != gen) {
        co_return;
      }
      old_client = std::move(self->client);
      self->status = DebugSessionStatus::Idle;
      self->stop_reason.clear();
      self->stop_description.clear();
      self->active_thread_id = 0;
      self->active_frame_id = 0;
      self->active_frame.reset();
      self->threads.clear();
      self->frames.clear();
      self->scopes.clear();
      self->variables_by_ref.clear();
      for (auto& bp : self->breakpoints) {
        bp.verified = false;
        bp.verified_line.reset();
        bp.message.clear();
      }
      for (auto& w : self->watches) {
        w.evaluating = false;
        w.value.clear();
        w.type.clear();
        w.variables_reference = 0;
        w.error.clear();
      }
      if (!error_msg.empty()) {
        self->last_error = error_msg;
        self->AppendConsoleLocked(DebugConsoleCategory::Error, error_msg);
      } else {
        self->AppendConsoleLocked(DebugConsoleCategory::Console, "Debug session ended.");
      }
    }
    self->NotifyBreakpointsChanged({});
    self->NotifyStoppedFrameChanged();
    if (old_client) {
      co_await old_client->CloseAsync(graceful_close);
    }
  }

  void HandleUnexpectedAdapterExit(std::uint64_t gen, std::string reason) {
    std::optional<TaskScope> scope;
    {
      std::lock_guard lock(mutex);
      if (session_generation != gen) {
        return;
      }
      scope = task_scope;
    }
    if (scope) {
      std::weak_ptr<Impl> weak = shared_from_this();
      scope->Launch([weak, gen, reason = std::move(reason)]() -> Task<void> {
        co_await FinalizeSessionImpl(weak, gen, reason, false);
      });
    } else {
      std::shared_ptr<detail::DapClient> old_client;
      {
        std::lock_guard lock(mutex);
        if (session_generation != gen) {
          return;
        }
        old_client = std::move(client);
        status = DebugSessionStatus::Idle;
        last_error = reason;
        active_frame.reset();
        active_frame_id = 0;
        active_thread_id = 0;
        threads.clear();
        frames.clear();
        scopes.clear();
        variables_by_ref.clear();
        AppendConsoleLocked(DebugConsoleCategory::Error, reason);
      }
      NotifyBreakpointsChanged({});
      NotifyStoppedFrameChanged();
      if (old_client) {
        old_client->CloseSync(false);
      }
    }
  }
};

// ---------------------------------------------------------------------------
// DebugManager Public Implementation
// ---------------------------------------------------------------------------

DebugManager::DebugManager(
    std::shared_ptr<WorkspaceService> workspace,
    std::shared_ptr<DocumentManager> documents,
    std::shared_ptr<ProjectManager> projects
)
    : impl_(std::make_shared<Impl>(std::move(workspace), std::move(documents), std::move(projects))) {}

DebugManager::~DebugManager() {
  if (impl_) {
    std::shared_ptr<detail::DapClient> active;
    {
      std::lock_guard lock(impl_->mutex);
      active = std::move(impl_->client);
    }
    if (active) {
      active->CloseSync(false);
    }
  }
}

void DebugManager::BindTaskScope(TaskScope scope) {
  std::lock_guard lock(impl_->mutex);
  impl_->task_scope = scope;
}

void DebugManager::AttachStateStore(std::shared_ptr<IdeStateStore> store) {
  std::lock_guard lock(impl_->mutex);
  impl_->state_store = std::move(store);
}

void DebugManager::SetSourceNavigator(std::function<void(std::string uri, TextPosition position)> callback) {
  std::lock_guard lock(impl_->mutex);
  impl_->source_navigator = std::move(callback);
}

void DebugManager::SetDiagnosticLogger(
    std::function<void(std::string_view source, std::string message, bool is_error)> callback
) {
  std::lock_guard lock(impl_->mutex);
  impl_->diagnostic_logger = std::move(callback);
}

void DebugManager::SetBuildBeforeLaunch(bool enabled) {
  std::lock_guard lock(impl_->mutex);
  impl_->build_before_launch = enabled;
}

bool DebugManager::IsBuildBeforeLaunchEnabled() const noexcept {
  std::lock_guard lock(impl_->mutex);
  return impl_->build_before_launch;
}

void DebugManager::RegisterProvider(
    DebugProviderDescriptor descriptor,
    std::shared_ptr<sdk::DebugProvider> provider,
    std::function<bool()> availability_probe
) {
  if (!provider || descriptor.provider_id.empty()) {
    return;
  }
  std::lock_guard lock(impl_->mutex);
  impl_->providers[descriptor.provider_id] = RegisteredDebugProvider{
      .descriptor = std::move(descriptor),
      .provider = std::move(provider),
      .availability_probe = std::move(availability_probe),
  };
}

bool DebugManager::UnregisterProvider(std::string_view provider_id) {
  std::lock_guard lock(impl_->mutex);
  const auto it = impl_->providers.find(provider_id);
  if (it == impl_->providers.end()) {
    return false;
  }
  impl_->providers.erase(it);
  return true;
}

std::size_t DebugManager::UnregisterPlugin(std::string_view plugin_id) {
  if (plugin_id.empty()) {
    return 0;
  }
  std::lock_guard lock(impl_->mutex);
  std::size_t removed = 0;
  for (auto it = impl_->providers.begin(); it != impl_->providers.end();) {
    if (it->second.descriptor.plugin_id == plugin_id) {
      it = impl_->providers.erase(it);
      ++removed;
    } else {
      ++it;
    }
  }
  return removed;
}

std::vector<DebugProviderDescriptor> DebugManager::RegisteredProviders() const {
  std::vector<DebugProviderDescriptor> out;
  {
    std::lock_guard lock(impl_->mutex);
    out.reserve(impl_->providers.size());
    for (const auto& [_, entry] : impl_->providers) {
      out.push_back(entry.descriptor);
    }
  }
  std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
    if (a.priority != b.priority) {
      return a.priority > b.priority;
    }
    return a.provider_id < b.provider_id;
  });
  return out;
}

bool DebugManager::CanDebugActiveProject() const {
  if (!IsSubprocessSupported() || !impl_->projects) {
    return false;
  }
  const ProjectServiceSnapshot ps = impl_->projects->Snapshot();
  if (ps.projects.empty()) {
    return false;
  }
  for (std::size_t i = 0; i < ps.projects.size() && i < ps.project_keys.size(); ++i) {
    if (ps.project_keys[i] != ps.active_project_key) {
      continue;
    }
    for (const auto& rc : ps.projects[i].run_configs) {
      if (rc.id == ps.active_run_config_id) {
        return rc.supports_debug;
      }
    }
  }
  return false;
}

Task<IoResult<void>> DebugManager::StartActiveProjectAsync() {
  if (!impl_->projects) {
    co_return IoResult<void>::Failure({IoErrorCode::Unsupported, "Project service unavailable"});
  }
  const ProjectServiceSnapshot ps = impl_->projects->Snapshot();
  std::string run_name;
  std::string build_task_id;
  bool supports_debug = false;
  for (std::size_t i = 0; i < ps.projects.size() && i < ps.project_keys.size(); ++i) {
    if (ps.project_keys[i] != ps.active_project_key) {
      continue;
    }
    for (const auto& rc : ps.projects[i].run_configs) {
      if (rc.id == ps.active_run_config_id) {
        run_name = rc.name;
        build_task_id = rc.build_task_id;
        supports_debug = rc.supports_debug;
        break;
      }
    }
  }
  if (!supports_debug) {
    co_return IoResult<void>::Failure(
        {IoErrorCode::Unsupported, "Active run configuration does not support debugging"});
  }

  bool do_build = true;
  {
    std::lock_guard lock(impl_->mutex);
    do_build = impl_->build_before_launch;
  }

  if (do_build && !build_task_id.empty()) {
    {
      std::lock_guard lock(impl_->mutex);
      impl_->status = DebugSessionStatus::Building;
      impl_->session_title = run_name;
      impl_->last_error.clear();
      impl_->AppendConsoleLocked(DebugConsoleCategory::Console, "Building '" + run_name + "' before debugging...");
    }
    impl_->PublishSnapshot();

    auto build_res = co_await impl_->projects->RunTaskAsync(
        ps.active_project_key,
        build_task_id,
        ps.active_device_id.empty() ? std::nullopt : std::optional<std::string>(ps.active_device_id)
    );
    if (!build_res.Succeeded() || build_res.Value() != 0) {
      const std::string err = build_res.Succeeded()
                                  ? ("Pre-launch build failed with exit code " + std::to_string(build_res.Value()))
                                  : ("Pre-launch build failed: " + build_res.Error().message);
      {
        std::lock_guard lock(impl_->mutex);
        impl_->status = DebugSessionStatus::Idle;
        impl_->last_error = err;
        impl_->AppendConsoleLocked(DebugConsoleCategory::Error, err);
      }
      impl_->PublishSnapshot();
      co_return IoResult<void>::Failure({IoErrorCode::Io, err});
    }
  }

  auto prepared = co_await impl_->projects->PrepareDebugAsync(
      ps.active_project_key,
      ps.active_run_config_id,
      ps.active_device_id.empty() ? std::nullopt : std::optional<std::string>(ps.active_device_id)
  );
  if (!prepared.Succeeded()) {
    {
      std::lock_guard lock(impl_->mutex);
      impl_->status = DebugSessionStatus::Idle;
      impl_->last_error = prepared.Error().message;
      impl_->AppendConsoleLocked(DebugConsoleCategory::Error, prepared.Error().message);
    }
    impl_->PublishSnapshot();
    co_return IoResult<void>::Failure(prepared.Error());
  }

  co_return co_await StartSessionAsync(std::move(prepared).Value(), std::move(run_name));
}

Task<IoResult<void>> DebugManager::StartSessionAsync(sdk::DapLaunchSpec spec, std::string session_title) {
  if (!IsSubprocessSupported() && !spec.remote_endpoint.has_value()) {
    const std::string err = "Local debugging is not supported on this platform";
    {
      std::lock_guard lock(impl_->mutex);
      impl_->last_error = err;
      impl_->AppendConsoleLocked(DebugConsoleCategory::Error, err);
    }
    impl_->PublishSnapshot();
    co_return IoResult<void>::Failure({IoErrorCode::Unsupported, err});
  }

  // Stop any existing session before starting a fresh one.
  co_await StopAsync();

  // Resolve adapter executable / defaults via registered DebugProviders when not already pinned to an existing path.
  bool needs_provider_resolve = spec.adapter_executable.empty();
  if (!needs_provider_resolve && HasExecutablePathSeparator(spec.adapter_executable)) {
    std::error_code ec;
    needs_provider_resolve = !std::filesystem::exists(spec.adapter_executable, ec);
  } else if (!needs_provider_resolve) {
    needs_provider_resolve = true;
  }

  if (needs_provider_resolve && !spec.adapter_id.empty()) {
    std::vector<RegisteredDebugProvider> matching;
    {
      std::lock_guard lock(impl_->mutex);
      for (const auto& [_, entry] : impl_->providers) {
        const auto& ids = entry.descriptor.adapter_ids;
        if (ids.empty() || std::find(ids.begin(), ids.end(), spec.adapter_id) != ids.end()) {
          matching.push_back(entry);
        }
      }
    }
    std::sort(matching.begin(), matching.end(), [](const auto& a, const auto& b) {
      if (a.descriptor.priority != b.descriptor.priority) {
        return a.descriptor.priority > b.descriptor.priority;
      }
      return a.descriptor.provider_id < b.descriptor.provider_id;
    });

    const std::string ws_root = impl_->workspace ? impl_->workspace->Snapshot().active_folder_uri : std::string{};
    for (const auto& cand : matching) {
      if (!cand.provider) {
        continue;
      }
      auto resolved = co_await cand.provider->ResolveLaunchSpecAsync(spec.adapter_id, ws_root, std::nullopt);
      if (resolved && !resolved->adapter_executable.empty()) {
        spec.adapter_executable = resolved->adapter_executable;
        if (spec.adapter_arguments.empty()) {
          spec.adapter_arguments = resolved->adapter_arguments;
        }
        if (spec.launch_arguments_json.empty()) {
          spec.launch_arguments_json = resolved->launch_arguments_json;
        }
        break;
      }
    }
  }

  if (spec.adapter_executable.empty()) {
    const std::string err = "Debug adapter '" + (spec.adapter_id.empty() ? std::string("dap") : spec.adapter_id) +
                            "' was not found. Configure its path in Settings -> Debug.";
    {
      std::lock_guard lock(impl_->mutex);
      impl_->status = DebugSessionStatus::Idle;
      impl_->last_error = err;
      impl_->AppendConsoleLocked(DebugConsoleCategory::Error, err);
    }
    impl_->PublishSnapshot();
    co_return IoResult<void>::Failure({IoErrorCode::NotFound, err});
  }

  auto client = std::make_shared<detail::DapClient>();
  std::uint64_t gen = 0;
  std::optional<TaskScope> scope;
  std::optional<std::string> cwd;
  if (impl_->workspace) {
    cwd = VfsRegistry::UriToLocalPath(impl_->workspace->Snapshot().active_folder_uri);
  }
  {
    std::lock_guard lock(impl_->mutex);
    gen = ++impl_->session_generation;
    impl_->client = client;
    impl_->status = DebugSessionStatus::Starting;
    impl_->adapter_id = spec.adapter_id.empty() ? std::string("dap") : spec.adapter_id;
    impl_->session_title = session_title.empty() ? impl_->adapter_id : session_title;
    impl_->last_launch_spec = spec;
    impl_->last_session_title = impl_->session_title;
    impl_->last_error.clear();
    impl_->stop_reason.clear();
    impl_->stop_description.clear();
    impl_->active_thread_id = 0;
    impl_->active_frame_id = 0;
    impl_->active_frame.reset();
    impl_->threads.clear();
    impl_->frames.clear();
    impl_->scopes.clear();
    impl_->variables_by_ref.clear();
    scope = impl_->task_scope;
    impl_->AppendConsoleLocked(
        DebugConsoleCategory::Console,
        "Starting debug session (" + impl_->adapter_id + "): " + impl_->session_title
    );
  }
  impl_->PublishSnapshot();

  std::weak_ptr<Impl> weak_impl = impl_;
  const std::string adapter_label = spec.adapter_id.empty() ? std::string("dap") : spec.adapter_id;
  auto started = client->Start(
      detail::DapClientConfig{
          .adapter_id = adapter_label,
          .executable = spec.adapter_executable,
          .arguments = spec.adapter_arguments,
          .working_directory = cwd,
          .request_timeout_ms = 12000,
      },
      scope,
      [weak_impl, gen](std::string event_name, Json body) {
        if (auto self = weak_impl.lock()) {
          self->HandleIncomingEvent(gen, std::move(event_name), std::move(body));
        }
      },
      [weak_impl, adapter_label](std::string line, bool is_error) {
        if (auto self = weak_impl.lock()) {
          self->LogDiagnostic(adapter_label, std::move(line), is_error);
        }
      },
      [weak_impl, gen](std::string reason) {
        if (auto self = weak_impl.lock()) {
          self->HandleUnexpectedAdapterExit(gen, std::move(reason));
        }
      }
  );
  if (!started.Succeeded()) {
    co_await Impl::FinalizeSessionImpl(weak_impl, gen, "Failed to start debug adapter: " + started.Error().message,
                                       false);
    co_return IoResult<void>::Failure(started.Error());
  }

  // Send DAP `initialize` handshake.
  Json init_args{
      {"clientID", "huxerui-ide"},
      {"clientName", "HuxerUI IDE"},
      {"adapterID", adapter_label},
      {"pathFormat", "path"},
      {"linesStartAt1", true},
      {"columnsStartAt1", true},
      {"supportsVariableType", true},
      {"supportsVariablePaging", false},
      {"supportsRunInTerminalRequest", false},
      {"supportsProgressReporting", false},
  };
  auto init_res = co_await client->SendRequestAsync("initialize", std::move(init_args));
  if (!init_res.Succeeded()) {
    co_await Impl::FinalizeSessionImpl(weak_impl, gen, "DAP initialize failed: " + init_res.Error().message, false);
    co_return IoResult<void>::Failure(init_res.Error());
  }
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->session_generation != gen) {
      co_return IoResult<void>::Failure({IoErrorCode::Io, "Debug session superseded"});
    }
    const Json& caps = init_res.Value();
    impl_->supports_configuration_done = caps.value("supportsConfigurationDoneRequest", true);
    impl_->supports_conditional_breakpoints = caps.value("supportsConditionalBreakpoints", true);
    impl_->supports_hit_conditional_breakpoints = caps.value("supportsHitConditionalBreakpoints", true);
    impl_->supports_log_points = caps.value("supportsLogPoints", true);
  }

  // Parse launch/attach JSON arguments.
  Json launch_args = Json::object();
  if (!spec.launch_arguments_json.empty()) {
    Json parsed = Json::parse(spec.launch_arguments_json, nullptr, false);
    if (parsed.is_object()) {
      launch_args = std::move(parsed);
    }
  }
  const std::string request_cmd = (launch_args.value("request", std::string("launch")) == "attach")
                                      ? std::string("attach")
                                      : std::string("launch");
  if (!launch_args.contains("noDebug")) {
    launch_args["noDebug"] = false;
  }

  // Dispatch launch/attach without blocking `initialized` event reception, as required by lldb-dap and standard DAP.
  auto launch_req = client->StartRequest(request_cmd, std::move(launch_args));
  (void)co_await client->WaitForInitializedAsync(launch_req, 8000);

  // Sync every file currently carrying breakpoints before sending configurationDone.
  std::set<std::string> bp_uris;
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->session_generation != gen) {
      co_return IoResult<void>::Failure({IoErrorCode::Io, "Debug session cancelled"});
    }
    for (const auto& bp : impl_->breakpoints) {
      if (bp.enabled) {
        bp_uris.insert(bp.uri);
      }
    }
  }
  for (const auto& u : bp_uris) {
    co_await Impl::SyncBreakpointsForUriImpl(weak_impl, u);
  }

  bool send_config_done = true;
  {
    std::lock_guard lock(impl_->mutex);
    send_config_done = impl_->supports_configuration_done;
  }
  if (send_config_done) {
    auto cfg_res = co_await client->SendRequestAsync("configurationDone", Json::object());
    if (!cfg_res.Succeeded()) {
      impl_->LogDiagnostic(adapter_label, "configurationDone warning: " + cfg_res.Error().message, false);
    }
  }

  auto launch_res = co_await client->AwaitRequestAsync(launch_req, 12000);
  if (!launch_res.Succeeded()) {
    co_await Impl::FinalizeSessionImpl(weak_impl, gen, "DAP " + request_cmd + " failed: " + launch_res.Error().message,
                                       false);
    co_return IoResult<void>::Failure(launch_res.Error());
  }

  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->session_generation == gen && impl_->status == DebugSessionStatus::Starting) {
      impl_->status = DebugSessionStatus::Running;
    }
  }
  impl_->PublishSnapshot();
  co_return IoResult<void>::Success();
}

Task<IoResult<void>> DebugManager::ContinueAsync() {
  std::shared_ptr<detail::DapClient> active_client;
  std::int64_t tid = 0;
  {
    std::lock_guard lock(impl_->mutex);
    if (!impl_->client || !impl_->client->IsOpen() || impl_->status != DebugSessionStatus::Paused) {
      co_return IoResult<void>::Failure({IoErrorCode::Io, "Debug session is not paused"});
    }
    active_client = impl_->client;
    tid = impl_->active_thread_id != 0 ? impl_->active_thread_id
                                       : (impl_->threads.empty() ? std::int64_t{1} : impl_->threads.front().id);
  }
  auto res = co_await active_client->SendRequestAsync("continue", Json{{"threadId", tid}});
  if (!res.Succeeded()) {
    co_return IoResult<void>::Failure(res.Error());
  }
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->client == active_client && impl_->status == DebugSessionStatus::Paused) {
      impl_->status = DebugSessionStatus::Running;
      impl_->stop_reason.clear();
      impl_->stop_description.clear();
      impl_->active_frame_id = 0;
      impl_->active_frame.reset();
      impl_->frames.clear();
      impl_->scopes.clear();
      impl_->variables_by_ref.clear();
    }
  }
  impl_->PublishSnapshot();
  impl_->NotifyStoppedFrameChanged();
  co_return IoResult<void>::Success();
}

Task<IoResult<void>> DebugManager::PauseAsync() {
  std::shared_ptr<detail::DapClient> active_client;
  std::int64_t tid = 1;
  {
    std::lock_guard lock(impl_->mutex);
    if (!impl_->client || !impl_->client->IsOpen() || impl_->status != DebugSessionStatus::Running) {
      co_return IoResult<void>::Failure({IoErrorCode::Io, "Debug session is not running"});
    }
    active_client = impl_->client;
    if (impl_->active_thread_id != 0) {
      tid = impl_->active_thread_id;
    } else if (!impl_->threads.empty()) {
      tid = impl_->threads.front().id;
    }
  }
  auto res = co_await active_client->SendRequestAsync("pause", Json{{"threadId", tid}});
  if (!res.Succeeded()) {
    co_return IoResult<void>::Failure(res.Error());
  }
  co_return IoResult<void>::Success();
}

Task<IoResult<void>> DebugManager::StepOverAsync() {
  std::shared_ptr<detail::DapClient> active_client;
  std::int64_t tid = 1;
  {
    std::lock_guard lock(impl_->mutex);
    if (!impl_->client || !impl_->client->IsOpen() || impl_->status != DebugSessionStatus::Paused) {
      co_return IoResult<void>::Failure({IoErrorCode::Io, "Debug session is not paused"});
    }
    active_client = impl_->client;
    tid = impl_->active_thread_id != 0 ? impl_->active_thread_id : std::int64_t{1};
  }
  auto res = co_await active_client->SendRequestAsync("next", Json{{"threadId", tid}});
  if (!res.Succeeded()) {
    co_return IoResult<void>::Failure(res.Error());
  }
  co_return IoResult<void>::Success();
}

Task<IoResult<void>> DebugManager::StepIntoAsync() {
  std::shared_ptr<detail::DapClient> active_client;
  std::int64_t tid = 1;
  {
    std::lock_guard lock(impl_->mutex);
    if (!impl_->client || !impl_->client->IsOpen() || impl_->status != DebugSessionStatus::Paused) {
      co_return IoResult<void>::Failure({IoErrorCode::Io, "Debug session is not paused"});
    }
    active_client = impl_->client;
    tid = impl_->active_thread_id != 0 ? impl_->active_thread_id : std::int64_t{1};
  }
  auto res = co_await active_client->SendRequestAsync("stepIn", Json{{"threadId", tid}});
  if (!res.Succeeded()) {
    co_return IoResult<void>::Failure(res.Error());
  }
  co_return IoResult<void>::Success();
}

Task<IoResult<void>> DebugManager::StepOutAsync() {
  std::shared_ptr<detail::DapClient> active_client;
  std::int64_t tid = 1;
  {
    std::lock_guard lock(impl_->mutex);
    if (!impl_->client || !impl_->client->IsOpen() || impl_->status != DebugSessionStatus::Paused) {
      co_return IoResult<void>::Failure({IoErrorCode::Io, "Debug session is not paused"});
    }
    active_client = impl_->client;
    tid = impl_->active_thread_id != 0 ? impl_->active_thread_id : std::int64_t{1};
  }
  auto res = co_await active_client->SendRequestAsync("stepOut", Json{{"threadId", tid}});
  if (!res.Succeeded()) {
    co_return IoResult<void>::Failure(res.Error());
  }
  co_return IoResult<void>::Success();
}

Task<IoResult<void>> DebugManager::RestartAsync() {
  std::optional<sdk::DapLaunchSpec> spec;
  std::string title;
  {
    std::lock_guard lock(impl_->mutex);
    spec = impl_->last_launch_spec;
    title = impl_->last_session_title;
  }
  if (!spec) {
    co_return co_await StartActiveProjectAsync();
  }
  co_return co_await StartSessionAsync(std::move(*spec), std::move(title));
}

Task<void> DebugManager::StopAsync() {
  std::shared_ptr<detail::DapClient> active_client;
  std::uint64_t gen = 0;
  {
    std::lock_guard lock(impl_->mutex);
    if (!impl_->client && impl_->status == DebugSessionStatus::Idle) {
      co_return;
    }
    active_client = impl_->client;
    gen = impl_->session_generation;
    impl_->status = DebugSessionStatus::Terminating;
  }
  impl_->PublishSnapshot();

  if (active_client && active_client->IsOpen()) {
    (void)co_await active_client->SendRequestAsync(
        "disconnect", Json{{"restart", false}, {"terminateDebuggee", true}}, 1500);
  }
  co_await Impl::FinalizeSessionImpl(std::weak_ptr<Impl>(impl_), gen, std::string{}, true);
}

bool DebugManager::ToggleBreakpoint(std::string_view uri, std::uint32_t line) {
  const std::string canonical = VfsRegistry::NormalizeUri(uri);
  if (canonical.empty()) {
    return false;
  }
  bool added = false;
  {
    std::lock_guard lock(impl_->mutex);
    auto it = std::find_if(impl_->breakpoints.begin(), impl_->breakpoints.end(), [&](const DebugBreakpoint& bp) {
      return bp.uri == canonical && bp.line == line;
    });
    if (it != impl_->breakpoints.end()) {
      impl_->breakpoints.erase(it);
      added = false;
    } else {
      impl_->breakpoints.push_back(DebugBreakpoint{
          .id = impl_->next_bp_id++,
          .uri = canonical,
          .line = line,
          .enabled = true,
      });
      added = true;
    }
  }
  impl_->NotifyBreakpointsChanged(canonical);
  impl_->SchedulePersistBreakpointsAndWatches();
  impl_->ScheduleLiveBreakpointSync(canonical);
  return added;
}

DebugBreakpoint DebugManager::AddOrUpdateBreakpoint(DebugBreakpoint breakpoint) {
  breakpoint.uri = VfsRegistry::NormalizeUri(breakpoint.uri);
  if (breakpoint.uri.empty()) {
    return breakpoint;
  }
  DebugBreakpoint result;
  {
    std::lock_guard lock(impl_->mutex);
    auto it = std::find_if(impl_->breakpoints.begin(), impl_->breakpoints.end(), [&](const DebugBreakpoint& bp) {
      return (breakpoint.id != 0 && bp.id == breakpoint.id) ||
             (bp.uri == breakpoint.uri && bp.line == breakpoint.line);
    });
    if (it != impl_->breakpoints.end()) {
      breakpoint.id = it->id;
      *it = breakpoint;
      result = *it;
    } else {
      if (breakpoint.id == 0) {
        breakpoint.id = impl_->next_bp_id++;
      } else {
        impl_->next_bp_id = std::max(impl_->next_bp_id, breakpoint.id + 1);
      }
      impl_->breakpoints.push_back(breakpoint);
      result = impl_->breakpoints.back();
    }
  }
  impl_->NotifyBreakpointsChanged(result.uri);
  impl_->SchedulePersistBreakpointsAndWatches();
  impl_->ScheduleLiveBreakpointSync(result.uri);
  return result;
}

bool DebugManager::SetBreakpointEnabled(std::uint64_t id, bool enabled) {
  std::string affected_uri;
  {
    std::lock_guard lock(impl_->mutex);
    for (auto& bp : impl_->breakpoints) {
      if (bp.id == id) {
        if (bp.enabled == enabled) {
          return false;
        }
        bp.enabled = enabled;
        if (!enabled) {
          bp.verified = false;
          bp.verified_line.reset();
        }
        affected_uri = bp.uri;
        break;
      }
    }
  }
  if (affected_uri.empty()) {
    return false;
  }
  impl_->NotifyBreakpointsChanged(affected_uri);
  impl_->SchedulePersistBreakpointsAndWatches();
  impl_->ScheduleLiveBreakpointSync(affected_uri);
  return true;
}

bool DebugManager::SetBreakpointCondition(
    std::uint64_t id,
    std::string condition,
    std::string hit_condition,
    std::string log_message
) {
  std::string affected_uri;
  {
    std::lock_guard lock(impl_->mutex);
    for (auto& bp : impl_->breakpoints) {
      if (bp.id == id) {
        bp.condition = TrimWhitespace(condition);
        bp.hit_condition = TrimWhitespace(hit_condition);
        bp.log_message = TrimWhitespace(log_message);
        affected_uri = bp.uri;
        break;
      }
    }
  }
  if (affected_uri.empty()) {
    return false;
  }
  impl_->NotifyBreakpointsChanged(affected_uri);
  impl_->SchedulePersistBreakpointsAndWatches();
  impl_->ScheduleLiveBreakpointSync(affected_uri);
  return true;
}

bool DebugManager::RemoveBreakpoint(std::uint64_t id) {
  std::string affected_uri;
  {
    std::lock_guard lock(impl_->mutex);
    for (auto it = impl_->breakpoints.begin(); it != impl_->breakpoints.end(); ++it) {
      if (it->id == id) {
        affected_uri = it->uri;
        impl_->breakpoints.erase(it);
        break;
      }
    }
  }
  if (affected_uri.empty()) {
    return false;
  }
  impl_->NotifyBreakpointsChanged(affected_uri);
  impl_->SchedulePersistBreakpointsAndWatches();
  impl_->ScheduleLiveBreakpointSync(affected_uri);
  return true;
}

void DebugManager::SetAllBreakpointsEnabled(bool enabled) {
  std::set<std::string> uris;
  {
    std::lock_guard lock(impl_->mutex);
    for (auto& bp : impl_->breakpoints) {
      if (bp.enabled != enabled) {
        bp.enabled = enabled;
        if (!enabled) {
          bp.verified = false;
          bp.verified_line.reset();
        }
        uris.insert(bp.uri);
      }
    }
  }
  if (uris.empty()) {
    return;
  }
  impl_->NotifyBreakpointsChanged({});
  impl_->SchedulePersistBreakpointsAndWatches();
  for (const auto& u : uris) {
    impl_->ScheduleLiveBreakpointSync(u);
  }
}

void DebugManager::ClearAllBreakpoints() {
  std::set<std::string> uris;
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->breakpoints.empty()) {
      return;
    }
    for (const auto& bp : impl_->breakpoints) {
      uris.insert(bp.uri);
    }
    impl_->breakpoints.clear();
  }
  impl_->NotifyBreakpointsChanged({});
  impl_->SchedulePersistBreakpointsAndWatches();
  for (const auto& u : uris) {
    impl_->ScheduleLiveBreakpointSync(u);
  }
}

std::vector<DebugBreakpoint> DebugManager::BreakpointsForUri(std::string_view uri) const {
  const std::string canonical = VfsRegistry::NormalizeUri(uri);
  std::vector<DebugBreakpoint> out;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& bp : impl_->breakpoints) {
      if (bp.uri == canonical) {
        out.push_back(bp);
      }
    }
  }
  std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.line < b.line; });
  return out;
}

std::vector<DebugBreakpoint> DebugManager::AllBreakpoints() const {
  std::vector<DebugBreakpoint> out;
  {
    std::lock_guard lock(impl_->mutex);
    out = impl_->breakpoints;
  }
  std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
    if (a.uri != b.uri) {
      return a.uri < b.uri;
    }
    return a.line < b.line;
  });
  return out;
}

Task<void> DebugManager::SelectThreadAsync(std::int64_t thread_id) {
  co_await Impl::RefreshThreadStackImpl(std::weak_ptr<Impl>(impl_), thread_id, true);
}

Task<void> DebugManager::SelectFrameAsync(std::int64_t frame_id) {
  co_await Impl::RefreshFrameScopesAndLocalsImpl(std::weak_ptr<Impl>(impl_), frame_id, true);
}

Task<std::vector<DebugVariable>> DebugManager::ExpandVariableAsync(std::int64_t variables_reference) {
  if (variables_reference <= 0) {
    co_return std::vector<DebugVariable>{};
  }
  std::shared_ptr<detail::DapClient> active_client;
  std::uint64_t gen = 0;
  {
    std::lock_guard lock(impl_->mutex);
    if (const auto it = impl_->variables_by_ref.find(variables_reference); it != impl_->variables_by_ref.end()) {
      co_return it->second;
    }
    if (!impl_->client || !impl_->client->IsOpen()) {
      co_return std::vector<DebugVariable>{};
    }
    active_client = impl_->client;
    gen = impl_->session_generation;
  }
  auto res =
      co_await active_client->SendRequestAsync("variables", Json{{"variablesReference", variables_reference}});
  if (!res.Succeeded()) {
    co_return std::vector<DebugVariable>{};
  }
  auto vars = Impl::ParseVariablesResponse(res.Value());
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->session_generation == gen) {
      impl_->variables_by_ref[variables_reference] = vars;
    }
  }
  impl_->PublishSnapshot();
  co_return vars;
}

void DebugManager::CollapseVariable(std::int64_t variables_reference) {
  bool erased = false;
  {
    std::lock_guard lock(impl_->mutex);
    erased = impl_->variables_by_ref.erase(variables_reference) > 0;
  }
  if (erased) {
    impl_->PublishSnapshot();
  }
}

Task<IoResult<DebugEvaluationResult>> DebugManager::EvaluateAsync(std::string expression, std::string context) {
  const std::string trimmed = TrimWhitespace(expression);
  if (trimmed.empty()) {
    co_return IoResult<DebugEvaluationResult>::Failure({IoErrorCode::Io, "Expression is empty"});
  }
  std::shared_ptr<detail::DapClient> active_client;
  std::int64_t frame_id = 0;
  {
    std::lock_guard lock(impl_->mutex);
    if (!impl_->client || !impl_->client->IsOpen()) {
      co_return IoResult<DebugEvaluationResult>::Failure({IoErrorCode::NotFound, "No active debug session"});
    }
    active_client = impl_->client;
    frame_id = impl_->active_frame_id;
  }
  Json args{
      {"expression", trimmed},
      {"context", context.empty() ? std::string("repl") : std::move(context)},
  };
  if (frame_id != 0) {
    args["frameId"] = frame_id;
  }
  auto res = co_await active_client->SendRequestAsync("evaluate", std::move(args), 5000);
  if (!res.Succeeded()) {
    co_return IoResult<DebugEvaluationResult>::Failure(res.Error());
  }
  const Json& b = res.Value();
  co_return IoResult<DebugEvaluationResult>::Success(DebugEvaluationResult{
      .value = b.value("result", std::string{}),
      .type = b.value("type", std::string{}),
      .variables_reference = b.value("variablesReference", std::int64_t{0}),
  });
}

std::uint64_t DebugManager::AddWatch(std::string expression) {
  const std::string trimmed = TrimWhitespace(expression);
  if (trimmed.empty()) {
    return 0;
  }
  std::uint64_t id = 0;
  std::optional<TaskScope> scope;
  bool paused = false;
  {
    std::lock_guard lock(impl_->mutex);
    id = impl_->next_watch_id++;
    impl_->watches.push_back(DebugWatchExpression{
        .id = id,
        .expression = trimmed,
    });
    scope = impl_->task_scope;
    paused = (impl_->status == DebugSessionStatus::Paused);
  }
  impl_->PublishSnapshot();
  impl_->SchedulePersistBreakpointsAndWatches();
  if (paused && scope) {
    std::weak_ptr<Impl> weak = impl_;
    scope->Launch([weak]() -> Task<void> { co_await Impl::EvaluateAllWatchesImpl(weak); });
  }
  return id;
}

bool DebugManager::UpdateWatch(std::uint64_t id, std::string expression) {
  const std::string trimmed = TrimWhitespace(expression);
  if (trimmed.empty()) {
    return RemoveWatch(id);
  }
  bool updated = false;
  std::optional<TaskScope> scope;
  bool paused = false;
  {
    std::lock_guard lock(impl_->mutex);
    for (auto& w : impl_->watches) {
      if (w.id == id) {
        w.expression = trimmed;
        w.value.clear();
        w.type.clear();
        w.error.clear();
        w.variables_reference = 0;
        updated = true;
        break;
      }
    }
    scope = impl_->task_scope;
    paused = (impl_->status == DebugSessionStatus::Paused);
  }
  if (!updated) {
    return false;
  }
  impl_->PublishSnapshot();
  impl_->SchedulePersistBreakpointsAndWatches();
  if (paused && scope) {
    std::weak_ptr<Impl> weak = impl_;
    scope->Launch([weak]() -> Task<void> { co_await Impl::EvaluateAllWatchesImpl(weak); });
  }
  return true;
}

bool DebugManager::RemoveWatch(std::uint64_t id) {
  bool removed = false;
  {
    std::lock_guard lock(impl_->mutex);
    for (auto it = impl_->watches.begin(); it != impl_->watches.end(); ++it) {
      if (it->id == id) {
        impl_->watches.erase(it);
        removed = true;
        break;
      }
    }
  }
  if (!removed) {
    return false;
  }
  impl_->PublishSnapshot();
  impl_->SchedulePersistBreakpointsAndWatches();
  return true;
}

Task<void> DebugManager::SubmitConsoleExpressionAsync(std::string expression) {
  const std::string trimmed = TrimWhitespace(expression);
  if (trimmed.empty()) {
    co_return;
  }
  impl_->AppendConsole(DebugConsoleCategory::Input, "> " + trimmed);
  auto res = co_await EvaluateAsync(trimmed, "repl");
  if (res.Succeeded()) {
    std::string line = res.Value().value;
    if (!res.Value().type.empty()) {
      line += "  (" + res.Value().type + ")";
    }
    impl_->AppendConsole(DebugConsoleCategory::Result, std::move(line));
  } else {
    impl_->AppendConsole(DebugConsoleCategory::Error, res.Error().message);
  }
}

void DebugManager::ClearConsole() {
  {
    std::lock_guard lock(impl_->mutex);
    impl_->console_entries.clear();
  }
  impl_->PublishSnapshot();
}

void DebugManager::HandleDocumentEvent(const DocumentEvent& evt) {
  if (evt.kind != DocumentEventKind::DidChange || evt.changes.empty()) {
    return;
  }
  const std::string canonical = VfsRegistry::NormalizeUri(evt.uri);
  bool moved = false;
  {
    std::lock_guard lock(impl_->mutex);
    bool has_any = false;
    for (const auto& bp : impl_->breakpoints) {
      if (bp.uri == canonical) {
        has_any = true;
        break;
      }
    }
    if (!has_any) {
      return;
    }
    for (const auto& ch : evt.changes) {
      if (!ch.range) {
        continue;
      }
      const std::uint32_t old_start = ch.range->start.line;
      const std::uint32_t old_end = ch.range->end.line;
      const std::uint32_t added_lines = CountNewlines(ch.text);
      const std::int64_t delta =
          static_cast<std::int64_t>(added_lines) - static_cast<std::int64_t>(old_end - old_start);
      if (delta == 0) {
        continue;
      }
      for (auto& bp : impl_->breakpoints) {
        if (bp.uri != canonical) {
          continue;
        }
        if (bp.line > old_end) {
          bp.line = static_cast<std::uint32_t>(std::max<std::int64_t>(0, static_cast<std::int64_t>(bp.line) + delta));
          bp.verified_line.reset();
          moved = true;
        } else if (bp.line > old_start && bp.line <= old_end) {
          bp.line = old_start;
          bp.verified_line.reset();
          moved = true;
        } else if (bp.line == old_start && ch.range->start.column == 0 && added_lines > 0 && old_start == old_end) {
          bp.line += added_lines;
          bp.verified_line.reset();
          moved = true;
        }
      }
    }
    if (moved) {
      // Deduplicate breakpoints that collapsed onto the same line after multi-line deletions.
      std::set<std::pair<std::string, std::uint32_t>> seen;
      impl_->breakpoints.erase(
          std::remove_if(impl_->breakpoints.begin(), impl_->breakpoints.end(),
                         [&](const DebugBreakpoint& bp) { return !seen.emplace(bp.uri, bp.line).second; }),
          impl_->breakpoints.end()
      );
    }
  }
  if (moved) {
    impl_->NotifyBreakpointsChanged(canonical);
    impl_->SchedulePersistBreakpointsAndWatches();
    impl_->ScheduleLiveBreakpointSync(canonical);
  }
}

Task<void> DebugManager::ResetAndRestoreForWorkspaceAsync() {
  co_await StopAsync();

  std::shared_ptr<IdeStateStore> store;
  std::string ws_key;
  std::uint64_t epoch = 0;
  {
    std::lock_guard lock(impl_->mutex);
    epoch = ++impl_->workspace_restore_epoch;
    store = impl_->state_store;
    ws_key = WorkspacePersistenceKey(impl_->workspace);
    impl_->breakpoints.clear();
    impl_->watches.clear();
    impl_->console_entries.clear();
    impl_->last_error.clear();
  }

  if (store) {
    auto bp_raw = co_await store->GetPreferenceAsync("debug.breakpoints." + ws_key);
    auto w_raw = co_await store->GetPreferenceAsync("debug.watches." + ws_key);
    std::lock_guard lock(impl_->mutex);
    if (impl_->workspace_restore_epoch != epoch ||
        WorkspacePersistenceKey(impl_->workspace) != ws_key) {
      co_return;
    }
    if (bp_raw.Succeeded() && bp_raw.Value().has_value()) {
      Json arr = Json::parse(*bp_raw.Value(), nullptr, false);
      if (arr.is_array()) {
        for (const auto& item : arr) {
          if (!item.is_object() || !item.contains("uri") || !item["uri"].is_string()) {
            continue;
          }
          DebugBreakpoint bp;
          bp.id = impl_->next_bp_id++;
          bp.uri = VfsRegistry::NormalizeUri(item["uri"].get<std::string>());
          bp.line = item.value("line", std::uint32_t{0});
          bp.enabled = item.value("enabled", true);
          bp.condition = item.value("condition", std::string{});
          bp.hit_condition = item.value("hitCondition", std::string{});
          bp.log_message = item.value("logMessage", std::string{});
          if (!bp.uri.empty()) {
            impl_->breakpoints.push_back(std::move(bp));
          }
        }
      }
    }
    if (w_raw.Succeeded() && w_raw.Value().has_value()) {
      Json arr = Json::parse(*w_raw.Value(), nullptr, false);
      if (arr.is_array()) {
        for (const auto& item : arr) {
          if (!item.is_string()) {
            continue;
          }
          const std::string expr = TrimWhitespace(item.get<std::string>());
          if (!expr.empty()) {
            impl_->watches.push_back(DebugWatchExpression{
                .id = impl_->next_watch_id++,
                .expression = expr,
            });
          }
        }
      }
    }
  }

  impl_->NotifyBreakpointsChanged({});
}

DebugServiceSnapshot DebugManager::Snapshot() const {
  return impl_->snapshot_cell.Get();
}

State<DebugServiceSnapshot> DebugManager::ObservableSnapshot() const {
  return impl_->snapshot_cell.Observable();
}

IdeSubscription DebugManager::SubscribeBreakpointsChanged(
    std::function<void(std::string_view uri)> listener
) {
  if (!listener) {
    return {};
  }
  std::uint64_t id = 0;
  {
    std::lock_guard lock(impl_->mutex);
    id = impl_->next_listener_id++;
    impl_->bp_listeners.emplace(id, std::move(listener));
  }
  std::weak_ptr<Impl> weak = impl_;
  return IdeSubscription([weak, id] {
    if (auto self = weak.lock()) {
      std::lock_guard lock(self->mutex);
      self->bp_listeners.erase(id);
    }
  });
}

IdeSubscription DebugManager::SubscribeStoppedFrameChanged(
    std::function<void(const std::optional<DebugStackFrame>&)> listener
) {
  if (!listener) {
    return {};
  }
  std::uint64_t id = 0;
  {
    std::lock_guard lock(impl_->mutex);
    id = impl_->next_listener_id++;
    impl_->frame_listeners.emplace(id, std::move(listener));
  }
  std::weak_ptr<Impl> weak = impl_;
  return IdeSubscription([weak, id] {
    if (auto self = weak.lock()) {
      std::lock_guard lock(self->mutex);
      self->frame_listeners.erase(id);
    }
  });
}

} // namespace huxerui::ide
