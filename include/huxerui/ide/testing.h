#pragma once

/// @file
/// @brief Domain-agnostic Test Explorer and Test Runner host service (`TestManager`).
///
/// Orchestrates `sdk::TestProvider` implementations (built-in or contributed by external
/// `Lib-PluginKit` plugins such as CMake/CTest, Gradle, or mcpp), aggregates multi-provider
/// test trees, streams live status and output logs into the Testing panel, supports running
/// individual cases/suites or rerunning failed tests, and bridges `ResolveDebugLaunchAsync()`
/// directly onto `DebugManager` for single-test breakpoint debugging.
///
/// @see huxerui/ide/contracts.h
/// @see huxerui/ide/debug.h
/// @see huxerui/ide/project.h

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <huxerui/file.h>
#include <huxerui/ide/contracts.h>
#include <huxerui/ide/types.h>
#include <huxerui/state.h>
#include <huxerui/task.h>

namespace huxerui::ide {

class DebugManager;
class WorkspaceService;

namespace detail {
struct TestInternal;
}

/// @brief Static metadata describing a registered `sdk::TestProvider`.
struct TestProviderDescriptor {
  /// Stable unique provider identifier (for example `"ctest"`, `"gradle.test"`).
  std::string provider_id;
  /// User-facing display name shown in status messages and suite headings.
  std::string display_name;
  /// Priority ordering for deterministic display and discovery ordering (higher appears first).
  std::int32_t priority = 50;
  /// Optional owning plugin identifier enabling bulk cleanup via `UnregisterPlugin()`.
  std::string plugin_id;

  bool operator==(const TestProviderDescriptor&) const = default;
};

/// @brief Live host-side state for one discovered test suite or test case.
struct TestNodeState {
  /// Provider-qualified unique node key (`"<provider_id>::<item.id>"`).
  std::string key;
  /// Originating `TestProviderDescriptor::provider_id`.
  std::string provider_id;
  /// Provider-reported suite/case descriptor.
  sdk::TestItem item;
  /// Provider-qualified parent suite key (`""` for top-level roots).
  std::string parent_key;
  /// Latest execution status (automatically rolled up for suites from descendant cases).
  sdk::TestStatus status = sdk::TestStatus::Unknown;
  /// Last measured duration in milliseconds.
  std::int64_t duration_ms = 0;
  /// Concise failure or status summary.
  std::string message;
  /// Captured stdout/stderr output log from the most recent run.
  std::string output;
  /// Optional failure assertion source location.
  std::optional<sdk::Location> failure_location;

  bool operator==(const TestNodeState&) const = default;
};

/// @brief Immutable observable snapshot published by `TestManager` for the Testing panel UI.
struct TestManagerSnapshot {
  /// `true` while `DiscoverAllAsync()` is actively scanning providers.
  bool discovering = false;
  /// `true` while a test run is actively executing.
  bool running = false;
  /// Total number of discovered leaf `TestNodeKind::Case` items.
  std::size_t total_cases = 0;
  /// Number of leaf cases whose latest status is `TestStatus::Passed`.
  std::size_t passed_count = 0;
  /// Number of leaf cases whose latest status is `TestStatus::Failed` or `TestStatus::Errored`.
  std::size_t failed_count = 0;
  /// Number of leaf cases whose latest status is `TestStatus::Skipped`.
  std::size_t skipped_count = 0;
  /// Number of leaf cases currently `TestStatus::Running` or `TestStatus::Queued`.
  std::size_t running_count = 0;
  /// Aggregate duration across executed leaf cases in milliseconds.
  std::int64_t total_duration_ms = 0;
  /// Flat ordered list of all discovered suites and cases across all registered providers.
  std::vector<TestNodeState> nodes;
  /// Concise latest status or diagnostic summary.
  std::string status_message;

  bool operator==(const TestManagerSnapshot&) const = default;
};

/// @brief Coordinates `sdk::TestProvider` discovery, execution, log capture, and single-test debugging.
class TestManager final {
public:
  /// @brief Constructs a `TestManager` bound to workspace and optional debug services.
  /// @param workspace Shared `WorkspaceService` supplying the active workspace root directory.
  /// @param debug Optional `DebugManager` used to debug individual test cases via `DebugTestAsync()`.
  explicit TestManager(std::shared_ptr<WorkspaceService> workspace,
      std::shared_ptr<DebugManager> debug = nullptr);
  TestManager(const TestManager&) = delete;
  TestManager& operator=(const TestManager&) = delete;
  ~TestManager();

  // TestProvider Registration

  /// @brief Registers or replaces a `sdk::TestProvider` keyed by `descriptor.provider_id`.
  /// @param descriptor Provider metadata and optional owning `plugin_id`.
  /// @param provider Shared `sdk::TestProvider` implementation (ignored when null).
  void RegisterProvider(TestProviderDescriptor descriptor, std::shared_ptr<sdk::TestProvider> provider);

  /// @brief Unregisters a `TestProvider` by `provider_id` and removes its discovered test nodes.
  /// @param provider_id Stable provider identifier.
  /// @return `true` if a provider was removed.
  bool UnregisterProvider(std::string_view provider_id);

  /// @brief Unregisters all `TestProvider`s owned by `plugin_id`.
  /// @param plugin_id Owning plugin identifier.
  /// @return Number of providers removed.
  std::size_t UnregisterPlugin(std::string_view plugin_id);

  /// @brief Returns metadata for all registered `TestProvider`s sorted by descending priority.
  /// @return Ordered list of `TestProviderDescriptor`.
  std::vector<TestProviderDescriptor> RegisteredProviders() const;

  // Discovery, Execution & Debugging

  /// @brief Queries all registered `TestProvider`s to discover tests in the active workspace folder.
  /// @return Lazy `Task` resolving to the updated `TestManagerSnapshot`.
  Task<TestManagerSnapshot> DiscoverAllAsync();

  /// @brief Executes all discovered leaf tests across all registered providers.
  /// @return Lazy `Task` resolving to `0` when all executed tests passed, or non-zero on failure.
  Task<std::int32_t> RunAllAsync();

  /// @brief Executes the specified test case or suite keys (expanding suites to their descendant cases).
  /// @param node_keys Provider-qualified `TestNodeState::key` values (empty runs all discovered tests).
  /// @return Lazy `Task` resolving to `0` when all executed tests passed, or non-zero on failure.
  Task<std::int32_t> RunTestsAsync(std::vector<std::string> node_keys);

  /// @brief Re-runs all leaf test cases whose latest status is `Failed` or `Errored`.
  /// @return Lazy `Task` resolving to `0` when all re-run tests passed (or none failed), or non-zero on failure.
  Task<std::int32_t> RerunFailedAsync();

  /// @brief Requests cooperative cancellation of the currently running test execution, if any.
  void StopActiveRun();

  /// @brief Launches a DAP debug session for one test case via `TestProvider::ResolveDebugLaunchAsync()`.
  /// @param node_key Provider-qualified `TestNodeState::key` of the target test case.
  /// @return Lazy `Task` resolving to success once debugging starts, or an `IoError`.
  Task<IoResult<void>> DebugTestAsync(std::string node_key);

  /// @brief Resets all discovered test statuses, durations, and captured logs back to `TestStatus::Unknown`.
  void ClearResults();

  // Reactive Snapshot Queries

  /// @brief Returns a thread-safe copy of the latest `TestManagerSnapshot`.
  TestManagerSnapshot Snapshot() const;

  /// @brief Returns the reactive `State<TestManagerSnapshot>` observed by the Testing panel.
  State<TestManagerSnapshot> ObservableSnapshot() const;

private:
  friend struct detail::TestInternal;
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

} // namespace huxerui::ide
