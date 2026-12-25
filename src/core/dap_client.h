#pragma once

/// @file
/// @brief Internal non-blocking Debug Adapter Protocol (DAP) stdio client built on `HuxerUI::DAP`.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <huxerui/stream.h>
#include <huxerui/task.h>
#include <nlohmann/json.hpp>

namespace huxerui::ide::detail {

/// Configuration for launching a local stdio DAP debug adapter process.
struct DapClientConfig {
  std::string adapter_id;
  std::string executable;
  std::vector<std::string> arguments;
  std::optional<std::string> working_directory;
  std::int64_t request_timeout_ms = 12000;
};

/// Opaque handle representing an in-flight DAP request that may resolve concurrently
/// with adapter events (such as `launch` completing after `initialized` + `configurationDone`).
struct PendingDapRequest;

/// Non-blocking stdio DAP client reusing `huxerui::dap::DapFramer` on dedicated I/O threads.
class DapClient final : public std::enable_shared_from_this<DapClient> {
public:
  using EventCallback = std::function<void(std::string event_name, nlohmann::json body)>;
  using LogCallback = std::function<void(std::string line, bool is_error)>;
  using ExitCallback = std::function<void(std::string reason)>;

  DapClient();
  DapClient(const DapClient&) = delete;
  DapClient& operator=(const DapClient&) = delete;
  ~DapClient();

  /// Spawns the adapter executable and starts non-blocking writer/stdout/stderr pump threads.
  IoResult<void> Start(
      DapClientConfig config,
      std::optional<TaskScope> task_scope,
      EventCallback on_event,
      LogCallback on_stderr,
      ExitCallback on_exit
  );

  /// Enqueues a DAP request immediately without waiting for its response.
  std::shared_ptr<PendingDapRequest> StartRequest(std::string command, nlohmann::json arguments = nlohmann::json::object());

  /// Awaits a previously started DAP request off the UI thread with an optional timeout override.
  Task<IoResult<nlohmann::json>> AwaitRequestAsync(
      std::shared_ptr<PendingDapRequest> request,
      std::int64_t timeout_override_ms = 0
  );

  /// Sends a DAP request and awaits its JSON response body asynchronously.
  Task<IoResult<nlohmann::json>> SendRequestAsync(
      std::string command,
      nlohmann::json arguments = nlohmann::json::object(),
      std::int64_t timeout_override_ms = 0
  );

  /// Waits until the adapter emits `initialized`, `early_failure_guard` completes, or `timeout_ms` elapses.
  Task<bool> WaitForInitializedAsync(
      std::shared_ptr<PendingDapRequest> early_failure_guard,
      std::int64_t timeout_ms = 8000
  );

  /// Reports whether the adapter transport is still open.
  bool IsOpen() const noexcept;

  /// Sends graceful shutdown (optional `disconnect` already sent by caller) and terminates the process tree.
  Task<void> CloseAsync(bool graceful);

  /// Synchronous teardown invoked by destructors.
  void CloseSync(bool graceful);

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

} // namespace huxerui::ide::detail
