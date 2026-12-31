#include <huxerui/ide/testing.h>
#include <huxerui/ide/debug.h>
#include <huxerui/ide/process.h>
#include <huxerui/ide/uri.h>
#include <huxerui/ide/workspace.h>

#include "core/runtime_internal.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace huxerui::ide {
namespace {

constexpr std::size_t kMaxTestOutputBytes = 256 * 1024;

std::string MakeNodeKey(std::string_view provider_id, std::string_view item_id) {
  std::string key;
  key.reserve(provider_id.size() + 2 + item_id.size());
  key.append(provider_id);
  key.append("::");
  key.append(item_id);
  return key;
}

bool IsFailedStatus(sdk::TestStatus st) noexcept {
  return st == sdk::TestStatus::Failed || st == sdk::TestStatus::Errored;
}

struct RegisteredTestProvider final {
  TestProviderDescriptor descriptor;
  std::shared_ptr<sdk::TestProvider> provider;
};

} // namespace

struct TestManager::Impl final : std::enable_shared_from_this<Impl> {
  std::shared_ptr<WorkspaceService> workspace;
  std::shared_ptr<DebugManager> debug;

  mutable std::mutex mutex;
  std::map<std::string, RegisteredTestProvider, std::less<>> providers;
  std::vector<TestNodeState> nodes;
  bool discovering = false;
  bool running = false;
  std::string status_message;
  std::atomic<std::uint64_t> run_generation{0};
  std::atomic<bool> stop_requested{false};
  std::shared_ptr<IdeProcessCancelToken> active_cancel;

  detail::ReactiveCell<TestManagerSnapshot> snapshot_cell{};

  Impl(std::shared_ptr<WorkspaceService> ws, std::shared_ptr<DebugManager> dm)
      : workspace(std::move(ws)), debug(std::move(dm)) {}

  void RecomputeSuiteRollupsLocked() {
    // Build parent -> child indices map.
    std::map<std::string, std::vector<std::size_t>, std::less<>> children_by_parent;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
      if (!nodes[i].parent_key.empty()) {
        children_by_parent[nodes[i].parent_key].push_back(i);
      }
    }

    // Bottom-up roll-up with simple cycle guard.
    std::vector<bool> visited(nodes.size(), false);
    auto rollup = [&](auto&& self, std::size_t idx) -> sdk::TestStatus {
      auto& node = nodes[idx];
      if (node.item.kind == sdk::TestNodeKind::Case) {
        return node.status;
      }
      if (visited[idx]) {
        return node.status;
      }
      visited[idx] = true;
      const auto it = children_by_parent.find(node.key);
      if (it == children_by_parent.end() || it->second.empty()) {
        return node.status;
      }
      bool any_failed = false;
      bool any_errored = false;
      bool any_running = false;
      bool any_queued = false;
      bool any_passed = false;
      bool any_skipped = false;
      bool any_unknown = false;
      std::int64_t dur = 0;
      for (const std::size_t ch_idx : it->second) {
        const sdk::TestStatus st = self(self, ch_idx);
        dur += nodes[ch_idx].duration_ms;
        switch (st) {
          case sdk::TestStatus::Errored: any_errored = true; break;
          case sdk::TestStatus::Failed: any_failed = true; break;
          case sdk::TestStatus::Running: any_running = true; break;
          case sdk::TestStatus::Queued: any_queued = true; break;
          case sdk::TestStatus::Passed: any_passed = true; break;
          case sdk::TestStatus::Skipped: any_skipped = true; break;
          case sdk::TestStatus::Unknown: any_unknown = true; break;
        }
      }
      node.duration_ms = dur;
      if (any_running) {
        node.status = sdk::TestStatus::Running;
      } else if (any_queued) {
        node.status = sdk::TestStatus::Queued;
      } else if (any_errored) {
        node.status = sdk::TestStatus::Errored;
      } else if (any_failed) {
        node.status = sdk::TestStatus::Failed;
      } else if (any_passed && !any_unknown) {
        node.status = sdk::TestStatus::Passed;
      } else if (any_skipped && !any_passed && !any_unknown) {
        node.status = sdk::TestStatus::Skipped;
      } else if (any_passed) {
        node.status = sdk::TestStatus::Passed;
      } else {
        node.status = sdk::TestStatus::Unknown;
      }
      return node.status;
    };

    for (std::size_t i = 0; i < nodes.size(); ++i) {
      if (nodes[i].item.kind == sdk::TestNodeKind::Suite) {
        (void)rollup(rollup, i);
      }
    }
  }

  TestManagerSnapshot BuildSnapshotLocked() const {
    TestManagerSnapshot snap;
    snap.discovering = discovering;
    snap.running = running;
    snap.status_message = status_message;
    snap.nodes = nodes;
    for (const auto& n : nodes) {
      if (n.item.kind != sdk::TestNodeKind::Case) {
        continue;
      }
      ++snap.total_cases;
      snap.total_duration_ms += n.duration_ms;
      switch (n.status) {
        case sdk::TestStatus::Passed: ++snap.passed_count; break;
        case sdk::TestStatus::Failed:
        case sdk::TestStatus::Errored: ++snap.failed_count; break;
        case sdk::TestStatus::Skipped: ++snap.skipped_count; break;
        case sdk::TestStatus::Running:
        case sdk::TestStatus::Queued: ++snap.running_count; break;
        case sdk::TestStatus::Unknown: break;
      }
    }
    return snap;
  }

  void PublishSnapshot() {
    TestManagerSnapshot snap;
    {
      std::lock_guard lock(mutex);
      RecomputeSuiteRollupsLocked();
      snap = BuildSnapshotLocked();
    }
    snapshot_cell.Set(std::move(snap));
  }

  void ApplyRunUpdate(std::string_view provider_id, const sdk::TestRunUpdate& update) {
    if (update.test_id.empty()) {
      if (!update.message.empty()) {
        std::lock_guard lock(mutex);
        status_message = update.message;
      }
      PublishSnapshot();
      return;
    }
    const std::string key = MakeNodeKey(provider_id, update.test_id);
    {
      std::lock_guard lock(mutex);
      for (auto& n : nodes) {
        if (n.key != key) {
          continue;
        }
        if (update.status == sdk::TestStatus::Running && n.status != sdk::TestStatus::Running) {
          // Fresh run for this test: clear previous run log & error.
          n.output.clear();
          n.message.clear();
          n.failure_location.reset();
          n.duration_ms = 0;
        }
        n.status = update.status;
        if (update.duration_ms > 0) {
          n.duration_ms = update.duration_ms;
        }
        if (!update.message.empty()) {
          n.message = update.message;
        }
        if (update.failure_location) {
          n.failure_location = update.failure_location;
        }
        if (!update.output_chunk.empty() && n.output.size() < kMaxTestOutputBytes) {
          const std::size_t avail = kMaxTestOutputBytes - n.output.size();
          n.output.append(update.output_chunk.data(), std::min(avail, update.output_chunk.size()));
        }
        break;
      }
    }
    PublishSnapshot();
  }

  class TestResultSinkImpl final : public sdk::TestResultSink {
  public:
    TestResultSinkImpl(std::weak_ptr<Impl> owner, std::string provider_id, std::uint64_t expected_gen)
        : owner_(std::move(owner)), provider_id_(std::move(provider_id)), expected_gen_(expected_gen) {}

    Task<void> OnTestUpdateAsync(sdk::TestRunUpdate update) override {
      if (auto self = owner_.lock()) {
        if (self->run_generation.load(std::memory_order_acquire) == expected_gen_) {
          self->ApplyRunUpdate(provider_id_, update);
        }
      }
      co_return;
    }

  private:
    std::weak_ptr<Impl> owner_;
    std::string provider_id_;
    std::uint64_t expected_gen_ = 0;
  };
};

TestManager::TestManager(std::shared_ptr<WorkspaceService> workspace, std::shared_ptr<DebugManager> debug)
    : impl_(std::make_shared<Impl>(std::move(workspace), std::move(debug))) {}

TestManager::~TestManager() {
  StopActiveRun();
}

void TestManager::RegisterProvider(TestProviderDescriptor descriptor, std::shared_ptr<sdk::TestProvider> provider) {
  if (descriptor.provider_id.empty() || !provider) {
    return;
  }
  {
    std::lock_guard lock(impl_->mutex);
    std::string id = descriptor.provider_id;
    impl_->providers[std::move(id)] = RegisteredTestProvider{
        .descriptor = std::move(descriptor),
        .provider = std::move(provider),
    };
  }
  impl_->PublishSnapshot();
}

bool TestManager::UnregisterProvider(std::string_view provider_id) {
  bool removed = false;
  {
    std::lock_guard lock(impl_->mutex);
    if (const auto it = impl_->providers.find(provider_id); it != impl_->providers.end()) {
      impl_->providers.erase(it);
      std::erase_if(impl_->nodes, [&](const TestNodeState& n) { return n.provider_id == provider_id; });
      removed = true;
    }
  }
  if (removed) {
    impl_->PublishSnapshot();
  }
  return removed;
}

std::size_t TestManager::UnregisterPlugin(std::string_view plugin_id) {
  if (plugin_id.empty()) {
    return 0;
  }
  std::size_t count = 0;
  {
    std::lock_guard lock(impl_->mutex);
    std::set<std::string, std::less<>> removed_ids;
    for (auto it = impl_->providers.begin(); it != impl_->providers.end();) {
      if (it->second.descriptor.plugin_id == plugin_id) {
        removed_ids.insert(it->first);
        it = impl_->providers.erase(it);
        ++count;
      } else {
        ++it;
      }
    }
    if (!removed_ids.empty()) {
      std::erase_if(impl_->nodes, [&](const TestNodeState& n) { return removed_ids.contains(n.provider_id); });
    }
  }
  if (count > 0) {
    impl_->PublishSnapshot();
  }
  return count;
}

std::vector<TestProviderDescriptor> TestManager::RegisteredProviders() const {
  std::vector<TestProviderDescriptor> out;
  {
    std::lock_guard lock(impl_->mutex);
    out.reserve(impl_->providers.size());
    for (const auto& [_, entry] : impl_->providers) {
      out.push_back(entry.descriptor);
    }
  }
  std::sort(out.begin(), out.end(), [](const TestProviderDescriptor& a, const TestProviderDescriptor& b) {
    if (a.priority != b.priority) {
      return a.priority > b.priority;
    }
    return a.provider_id < b.provider_id;
  });
  return out;
}

Task<TestManagerSnapshot> TestManager::DiscoverAllAsync() {
  const std::string dir_uri =
      impl_->workspace ? NormalizeUri(impl_->workspace->Snapshot().active_folder_uri) : std::string{};
  if (dir_uri.empty()) {
    {
      std::lock_guard lock(impl_->mutex);
      impl_->nodes.clear();
      impl_->discovering = false;
      impl_->status_message.clear();
    }
    impl_->PublishSnapshot();
    co_return Snapshot();
  }

  std::vector<RegisteredTestProvider> ordered;
  std::map<std::string, TestNodeState, std::less<>> previous_by_key;
  {
    std::lock_guard lock(impl_->mutex);
    impl_->discovering = true;
    impl_->status_message = "Discovering tests...";
    for (const auto& n : impl_->nodes) {
      previous_by_key[n.key] = n;
    }
    ordered.reserve(impl_->providers.size());
    for (const auto& [_, entry] : impl_->providers) {
      ordered.push_back(entry);
    }
  }
  impl_->PublishSnapshot();

  std::sort(ordered.begin(), ordered.end(), [](const RegisteredTestProvider& a, const RegisteredTestProvider& b) {
    if (a.descriptor.priority != b.descriptor.priority) {
      return a.descriptor.priority > b.descriptor.priority;
    }
    return a.descriptor.provider_id < b.descriptor.provider_id;
  });

  std::vector<TestNodeState> discovered;
  for (const auto& entry : ordered) {
    if (!entry.provider) {
      continue;
    }
    try {
      auto items = co_await entry.provider->DiscoverTestsAsync(dir_uri);
      for (auto& item : items) {
        if (item.id.empty()) {
          continue;
        }
        const std::string key = MakeNodeKey(entry.descriptor.provider_id, item.id);
        const std::string parent_key =
            item.parent_id.empty() ? std::string{} : MakeNodeKey(entry.descriptor.provider_id, item.parent_id);
        TestNodeState state;
        state.key = key;
        state.provider_id = entry.descriptor.provider_id;
        state.item = std::move(item);
        state.parent_key = parent_key;
        if (const auto prev = previous_by_key.find(key); prev != previous_by_key.end()) {
          state.status = prev->second.status;
          state.duration_ms = prev->second.duration_ms;
          state.message = prev->second.message;
          state.output = prev->second.output;
          state.failure_location = prev->second.failure_location;
        }
        discovered.push_back(std::move(state));
      }
    } catch (...) {
    }
  }

  {
    std::lock_guard lock(impl_->mutex);
    impl_->nodes = std::move(discovered);
    impl_->discovering = false;
    impl_->status_message.clear();
  }
  impl_->PublishSnapshot();
  co_return Snapshot();
}

Task<std::int32_t> TestManager::RunAllAsync() {
  co_return co_await RunTestsAsync({});
}

Task<std::int32_t> TestManager::RunTestsAsync(std::vector<std::string> node_keys) {
  const std::string dir_uri =
      impl_->workspace ? NormalizeUri(impl_->workspace->Snapshot().active_folder_uri) : std::string{};
  if (dir_uri.empty()) {
    co_return 1;
  }

  const std::uint64_t gen = impl_->run_generation.fetch_add(1, std::memory_order_acq_rel) + 1U;
  impl_->stop_requested.store(false, std::memory_order_release);

  // Expand requested keys (including Suite keys) into per-provider leaf Case ID lists.
  std::map<std::string, std::vector<std::string>, std::less<>> ids_by_provider;
  std::map<std::string, std::shared_ptr<sdk::TestProvider>, std::less<>> providers_to_run;
  std::set<std::string, std::less<>> target_keys;
  {
    std::lock_guard lock(impl_->mutex);
    std::map<std::string, std::vector<std::string>, std::less<>> children_map;
    std::map<std::string, const TestNodeState*, std::less<>> node_map;
    for (const auto& n : impl_->nodes) {
      node_map[n.key] = &n;
      if (!n.parent_key.empty()) {
        children_map[n.parent_key].push_back(n.key);
      }
    }

    auto collect_leaves = [&](auto&& self, const std::string& key) -> void {
      const auto it = node_map.find(key);
      if (it == node_map.end()) {
        return;
      }
      if (it->second->item.kind == sdk::TestNodeKind::Case) {
        target_keys.insert(key);
        return;
      }
      if (const auto cit = children_map.find(key); cit != children_map.end()) {
        for (const auto& ch : cit->second) {
          self(self, ch);
        }
      }
    };

    if (node_keys.empty()) {
      for (const auto& n : impl_->nodes) {
        if (n.item.kind == sdk::TestNodeKind::Case) {
          target_keys.insert(n.key);
        }
      }
    } else {
      for (const auto& k : node_keys) {
        collect_leaves(collect_leaves, k);
      }
    }

    for (auto& n : impl_->nodes) {
      if (target_keys.contains(n.key)) {
        n.status = sdk::TestStatus::Queued;
        n.duration_ms = 0;
        n.message.clear();
        n.output.clear();
        n.failure_location.reset();
        ids_by_provider[n.provider_id].push_back(n.item.id);
        if (const auto pit = impl_->providers.find(n.provider_id); pit != impl_->providers.end()) {
          providers_to_run[n.provider_id] = pit->second.provider;
        }
      }
    }

    if (providers_to_run.empty()) {
      co_return 0;
    }
    impl_->running = true;
    impl_->active_cancel = std::make_shared<IdeProcessCancelToken>();
    impl_->status_message = "Running tests...";
  }
  impl_->PublishSnapshot();

  std::int32_t aggregate_exit = 0;
  for (const auto& [provider_id, test_ids] : ids_by_provider) {
    if (impl_->stop_requested.load(std::memory_order_acquire) ||
        impl_->run_generation.load(std::memory_order_acquire) != gen) {
      aggregate_exit = 1;
      break;
    }
    const auto pit = providers_to_run.find(provider_id);
    if (pit == providers_to_run.end() || !pit->second) {
      continue;
    }
    auto sink = std::make_shared<Impl::TestResultSinkImpl>(impl_, provider_id, gen);
    try {
      const std::int32_t code = co_await pit->second->RunTestsAsync(dir_uri, test_ids, sink);
      if (code != 0) {
        aggregate_exit = code;
      }
    } catch (const std::exception& ex) {
      aggregate_exit = 1;
      if (!impl_->stop_requested.load(std::memory_order_acquire) &&
          impl_->run_generation.load(std::memory_order_acquire) == gen) {
        std::lock_guard lock(impl_->mutex);
        for (auto& n : impl_->nodes) {
          if (n.provider_id == provider_id && target_keys.contains(n.key) &&
              (n.status == sdk::TestStatus::Queued || n.status == sdk::TestStatus::Running)) {
            n.status = sdk::TestStatus::Errored;
            n.message = ex.what();
          }
        }
      }
    } catch (...) {
      aggregate_exit = 1;
    }
  }

  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->run_generation.load(std::memory_order_acquire) == gen) {
      for (auto& n : impl_->nodes) {
        if (target_keys.contains(n.key) &&
            (n.status == sdk::TestStatus::Queued || n.status == sdk::TestStatus::Running)) {
          n.status = impl_->stop_requested.load(std::memory_order_acquire) ? sdk::TestStatus::Skipped
                                                                           : sdk::TestStatus::Errored;
        }
      }
      impl_->running = false;
      impl_->active_cancel.reset();
      impl_->status_message.clear();
    }
  }
  impl_->PublishSnapshot();
  co_return aggregate_exit;
}

Task<std::int32_t> TestManager::RerunFailedAsync() {
  std::vector<std::string> failed_keys;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& n : impl_->nodes) {
      if (n.item.kind == sdk::TestNodeKind::Case && IsFailedStatus(n.status)) {
        failed_keys.push_back(n.key);
      }
    }
  }
  if (failed_keys.empty()) {
    co_return 0;
  }
  co_return co_await RunTestsAsync(std::move(failed_keys));
}

void TestManager::StopActiveRun() {
  impl_->stop_requested.store(true, std::memory_order_release);
  impl_->run_generation.fetch_add(1, std::memory_order_acq_rel);
  std::shared_ptr<IdeProcessCancelToken> cancel_to_trigger;
  bool was_running = false;
  {
    std::lock_guard lock(impl_->mutex);
    was_running = impl_->running;
    cancel_to_trigger = std::exchange(impl_->active_cancel, nullptr);
    impl_->running = false;
    for (auto& n : impl_->nodes) {
      if (n.status == sdk::TestStatus::Running || n.status == sdk::TestStatus::Queued) {
        n.status = sdk::TestStatus::Skipped;
      }
    }
  }
  if (cancel_to_trigger) {
    cancel_to_trigger->Cancel();
  }
  if (was_running) {
    impl_->PublishSnapshot();
  }
}

Task<IoResult<void>> TestManager::DebugTestAsync(std::string node_key) {
  if (!impl_->debug) {
    co_return IoResult<void>::Failure({IoErrorCode::Unsupported, "DebugManager is unavailable"});
  }
  const std::string dir_uri =
      impl_->workspace ? NormalizeUri(impl_->workspace->Snapshot().active_folder_uri) : std::string{};
  if (dir_uri.empty()) {
    co_return IoResult<void>::Failure({IoErrorCode::NotFound, "No active workspace folder"});
  }

  std::shared_ptr<sdk::TestProvider> provider;
  sdk::TestItem item;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& n : impl_->nodes) {
      if (n.key == node_key) {
        item = n.item;
        if (const auto pit = impl_->providers.find(n.provider_id); pit != impl_->providers.end()) {
          provider = pit->second.provider;
        }
        break;
      }
    }
  }
  if (!provider || item.id.empty()) {
    co_return IoResult<void>::Failure({IoErrorCode::NotFound, "Test item not found"});
  }

  std::optional<sdk::LaunchPlan> plan;
  try {
    plan = co_await provider->ResolveDebugLaunchAsync(dir_uri, item.id);
  } catch (const std::exception& ex) {
    co_return IoResult<void>::Failure({IoErrorCode::Io, ex.what()});
  } catch (...) {
    co_return IoResult<void>::Failure({IoErrorCode::Io, "Failed to resolve test debug launch plan"});
  }
  if (!plan) {
    co_return IoResult<void>::Failure({IoErrorCode::Unsupported, "Debugging is unsupported for this test"});
  }

  sdk::DapLaunchSpec spec;
  if (plan->custom_debug_spec) {
    spec = *plan->custom_debug_spec;
  } else {
    if (plan->mode != sdk::LaunchMode::LocalExecutable || plan->program.empty()) {
      co_return IoResult<void>::Failure(
          {IoErrorCode::Unsupported, "Test launch plan does not resolve a local debuggable binary"});
    }
    spec.adapter_id = plan->debug_adapter_id.empty() ? std::string("lldb-dap") : plan->debug_adapter_id;
    nlohmann::json launch = nlohmann::json::object();
    launch["program"] = plan->program;
    if (!plan->args.empty()) {
      launch["args"] = plan->args;
    }
    if (!plan->cwd.empty()) {
      launch["cwd"] = plan->cwd;
    }
    if (!plan->env.empty()) {
      nlohmann::json env_obj = nlohmann::json::object();
      for (const auto& [k, v] : plan->env) {
        env_obj[k] = v;
      }
      launch["env"] = std::move(env_obj);
    }
    spec.launch_arguments_json = launch.dump();
  }

  co_return co_await impl_->debug->StartSessionAsync(std::move(spec), "Test: " + item.label);
}

void TestManager::ClearResults() {
  {
    std::lock_guard lock(impl_->mutex);
    for (auto& n : impl_->nodes) {
      n.status = sdk::TestStatus::Unknown;
      n.duration_ms = 0;
      n.message.clear();
      n.output.clear();
      n.failure_location.reset();
    }
  }
  impl_->PublishSnapshot();
}

TestManagerSnapshot TestManager::Snapshot() const {
  return impl_->snapshot_cell.Get();
}

State<TestManagerSnapshot> TestManager::ObservableSnapshot() const {
  return impl_->snapshot_cell.Observable();
}

std::shared_ptr<IdeProcessCancelToken> detail::TestInternal::ActiveCancelToken(const TestManager& manager) {
  std::lock_guard lock(manager.impl_->mutex);
  return manager.impl_->active_cancel;
}

void detail::TestInternal::ResetForWorkspaceChange(TestManager& manager) {
  manager.StopActiveRun();
  {
    std::lock_guard lock(manager.impl_->mutex);
    manager.impl_->nodes.clear();
    manager.impl_->discovering = false;
    manager.impl_->running = false;
    manager.impl_->status_message.clear();
  }
  manager.impl_->PublishSnapshot();
}

} // namespace huxerui::ide
