#include "core/dap_client.h"

#include <huxerui/dap.h>
#include <huxerui/ide/project.h>
#include <huxerui/process.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <span>
#include <utility>

#if !defined(__EMSCRIPTEN__)
#include <thread>
#endif

namespace huxerui::ide::detail {

using Json = nlohmann::json;

struct PendingDapRequest final {
  std::int64_t seq = 0;
  std::string command;
  std::mutex mutex;
  std::condition_variable cv;
  bool completed = false;
  bool success = false;
  Json body = Json::object();
  std::string error_message;
};

struct DapClient::Impl final : std::enable_shared_from_this<Impl> {
  DapClientConfig config;
  std::optional<TaskScope> task_scope;
  EventCallback on_event;
  LogCallback on_stderr;
  ExitCallback on_exit;

  std::atomic<bool> closed{true};
  std::atomic<bool> shutdown_requested{false};
  std::atomic<std::int64_t> next_seq{1};

  std::mutex init_mutex;
  std::condition_variable init_cv;
  bool initialized_received = false;

  std::mutex pending_mutex;
  std::map<std::int64_t, std::shared_ptr<PendingDapRequest>> pending;

  std::mutex cb_mutex;

#if !defined(__EMSCRIPTEN__)
  std::optional<huxerui::process::Process> proc;
  std::mutex write_mutex;
  std::condition_variable write_cv;
  std::deque<Bytes> write_queue;
  bool writer_stop = false;
  std::thread writer_thread;
  std::thread stdout_thread;
  std::thread stderr_thread;
#endif

  ~Impl() {
    CloseSync(false);
  }

  void EmitLog(std::string line, bool is_error) {
    LogCallback cb;
    std::optional<TaskScope> scope;
    {
      std::lock_guard lock(cb_mutex);
      cb = on_stderr;
      scope = task_scope;
    }
    if (!cb || line.empty()) {
      return;
    }
    if (scope) {
      scope->Post([cb = std::move(cb), line = std::move(line), is_error] { cb(line, is_error); });
    } else {
      cb(std::move(line), is_error);
    }
  }

  void EmitEvent(std::string event_name, Json body) {
    if (event_name == "initialized") {
      {
        std::lock_guard lock(init_mutex);
        initialized_received = true;
      }
      init_cv.notify_all();
    }
    EventCallback cb;
    std::optional<TaskScope> scope;
    {
      std::lock_guard lock(cb_mutex);
      cb = on_event;
      scope = task_scope;
    }
    if (!cb) {
      return;
    }
    if (scope) {
      scope->Post([cb = std::move(cb), event_name = std::move(event_name), body = std::move(body)]() mutable {
        cb(std::move(event_name), std::move(body));
      });
    } else {
      cb(std::move(event_name), std::move(body));
    }
  }

  void FailAllPending(const std::string& reason) {
    std::map<std::int64_t, std::shared_ptr<PendingDapRequest>> copy;
    {
      std::lock_guard lock(pending_mutex);
      copy = std::move(pending);
      pending.clear();
    }
    for (auto& [_, req] : copy) {
      std::lock_guard lock(req->mutex);
      req->success = false;
      req->error_message = reason;
      req->completed = true;
      req->cv.notify_all();
    }
    init_cv.notify_all();
  }

#if !defined(__EMSCRIPTEN__)
  bool EnqueueMessage(const Json& msg) {
    if (closed.load(std::memory_order_acquire)) {
      return false;
    }
    Bytes frame = huxerui::dap::DapFramer::EncodeFrame(msg.dump());
    {
      std::lock_guard lock(write_mutex);
      if (writer_stop || closed.load(std::memory_order_acquire)) {
        return false;
      }
      write_queue.push_back(std::move(frame));
    }
    write_cv.notify_one();
    return true;
  }

  void RunWriterLoop(OutputStream stream) {
    for (;;) {
      Bytes frame;
      {
        std::unique_lock lock(write_mutex);
        write_cv.wait(lock, [&] { return !write_queue.empty() || writer_stop; });
        if (write_queue.empty()) {
          break;
        }
        frame = std::move(write_queue.front());
        write_queue.pop_front();
      }
      auto res = stream.Write(std::span<const std::byte>(frame.data(), frame.size()));
      if (!res.Succeeded()) {
        std::lock_guard lock(write_mutex);
        writer_stop = true;
        write_queue.clear();
        break;
      }
    }
    (void)stream.Close();
  }

  void DispatchMessage(const Json& msg) {
    if (!msg.is_object()) {
      return;
    }
    const std::string type = msg.value("type", std::string{});
    if (type == "response") {
      if (!msg.contains("request_seq") || !msg["request_seq"].is_number_integer()) {
        return;
      }
      const std::int64_t req_seq = msg["request_seq"].get<std::int64_t>();
      std::shared_ptr<PendingDapRequest> req;
      {
        std::lock_guard lock(pending_mutex);
        if (const auto it = pending.find(req_seq); it != pending.end()) {
          req = std::move(it->second);
          pending.erase(it);
        }
      }
      if (!req) {
        return;
      }
      {
        std::lock_guard lock(req->mutex);
        req->success = msg.value("success", false);
        if (msg.contains("body") && msg["body"].is_object()) {
          req->body = msg["body"];
        } else {
          req->body = Json::object();
        }
        if (!req->success) {
          std::string err = msg.value("message", std::string("DAP request failed"));
          if (req->body.contains("error") && req->body["error"].is_object()) {
            const auto& eo = req->body["error"];
            if (eo.contains("format") && eo["format"].is_string()) {
              err = eo["format"].get<std::string>();
            }
          }
          req->error_message = std::move(err);
        }
        req->completed = true;
      }
      req->cv.notify_all();
      init_cv.notify_all();
      return;
    }

    if (type == "event") {
      const std::string event_name = msg.value("event", std::string{});
      Json body = (msg.contains("body") && msg["body"].is_object()) ? msg["body"] : Json::object();
      if (!event_name.empty()) {
        EmitEvent(event_name, std::move(body));
      }
      return;
    }

    if (type == "request") {
      // Reply cleanly to reverse requests (such as runInTerminal) so adapters never stall.
      const std::int64_t req_seq = msg.value("seq", std::int64_t{0});
      const std::string cmd = msg.value("command", std::string{});
      Json reply{
          {"seq", next_seq.fetch_add(1, std::memory_order_relaxed)},
          {"type", "response"},
          {"request_seq", req_seq},
          {"command", cmd},
          {"success", false},
          {"message", "Reverse request '" + cmd + "' is not supported"},
      };
      (void)EnqueueMessage(reply);
    }
  }

  void RunStdoutLoop(InputStream stream) {
    huxerui::dap::DapFramer framer;
    std::array<std::byte, 4096> chunk{};
    while (!closed.load(std::memory_order_acquire)) {
      auto read = stream.Read(chunk);
      if (!read.Succeeded() || read.Value() == 0) {
        break;
      }
      framer.Feed(std::span<const std::byte>(chunk.data(), read.Value()));
      for (;;) {
        auto extracted = framer.TryExtractMessage();
        if (!extracted.Succeeded()) {
          EmitLog("DAP framing error: " + extracted.Error().message, true);
          framer.Reset();
          break;
        }
        if (!extracted.Value().has_value()) {
          break;
        }
        Json parsed = Json::parse(*extracted.Value(), nullptr, false);
        if (!parsed.is_discarded()) {
          DispatchMessage(parsed);
        }
      }
    }
    const bool unexpected = !shutdown_requested.load(std::memory_order_acquire) &&
                            !closed.exchange(true, std::memory_order_acq_rel);
    {
      std::lock_guard lock(write_mutex);
      writer_stop = true;
    }
    write_cv.notify_all();
    FailAllPending(unexpected ? "Debug adapter exited unexpectedly" : "Debug adapter disconnected");
    if (unexpected) {
      ExitCallback cb;
      std::optional<TaskScope> scope;
      {
        std::lock_guard lock(cb_mutex);
        cb = std::exchange(on_exit, {});
        scope = task_scope;
      }
      if (cb) {
        if (scope) {
          scope->Post([cb = std::move(cb)] { cb("Debug adapter exited unexpectedly"); });
        } else {
          cb("Debug adapter exited unexpectedly");
        }
      }
    }
  }

  void RunStderrLoop(InputStream stream) {
    std::string partial;
    std::array<std::byte, 2048> chunk{};
    while (!closed.load(std::memory_order_acquire)) {
      auto read = stream.Read(chunk);
      if (!read.Succeeded() || read.Value() == 0) {
        break;
      }
      partial.append(reinterpret_cast<const char*>(chunk.data()), read.Value());
      std::size_t pos = 0;
      while (pos < partial.size()) {
        const std::size_t nl = partial.find('\n', pos);
        if (nl == std::string::npos) {
          partial.erase(0, pos);
          break;
        }
        std::string line = partial.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') {
          line.pop_back();
        }
        if (!line.empty()) {
          EmitLog(std::move(line), false);
        }
        pos = nl + 1;
        if (pos >= partial.size()) {
          partial.clear();
        }
      }
    }
  }
#endif

  void CloseSync(bool graceful) {
    shutdown_requested.store(true, std::memory_order_release);
    closed.store(true, std::memory_order_release);
    {
      std::lock_guard lock(cb_mutex);
      on_exit = nullptr;
      on_event = nullptr;
    }
#if !defined(__EMSCRIPTEN__)
    {
      std::lock_guard lock(write_mutex);
      writer_stop = true;
      if (!graceful) {
        write_queue.clear();
      }
    }
    write_cv.notify_all();
    if (writer_thread.joinable()) {
      if (writer_thread.get_id() == std::this_thread::get_id()) {
        writer_thread.detach();
      } else {
        writer_thread.join();
      }
    }
    FailAllPending("Debug session stopped");
    if (proc) {
      if (graceful) {
        auto waited = proc->Wait(std::chrono::milliseconds{400});
        if (!waited.Succeeded()) {
          (void)proc->Terminate(true);
          (void)proc->Wait(std::chrono::milliseconds{400});
        }
      } else {
        (void)proc->Terminate(true);
        (void)proc->Wait(std::chrono::milliseconds{250});
      }
      if (proc->IsRunning()) {
        (void)proc->ForceKill(true);
        (void)proc->Wait(std::chrono::milliseconds{250});
      }
      proc.reset();
    }
    if (stdout_thread.joinable()) {
      if (stdout_thread.get_id() == std::this_thread::get_id()) {
        stdout_thread.detach();
      } else {
        stdout_thread.join();
      }
    }
    if (stderr_thread.joinable()) {
      if (stderr_thread.get_id() == std::this_thread::get_id()) {
        stderr_thread.detach();
      } else {
        stderr_thread.join();
      }
    }
#else
    (void)graceful;
    FailAllPending("Debug session stopped");
#endif
  }
};

DapClient::DapClient() : impl_(std::make_shared<Impl>()) {}

DapClient::~DapClient() {
  if (impl_) {
    impl_->CloseSync(false);
  }
}

IoResult<void> DapClient::Start(
    DapClientConfig config,
    std::optional<TaskScope> task_scope,
    EventCallback on_event,
    LogCallback on_stderr,
    ExitCallback on_exit
) {
#if defined(__EMSCRIPTEN__)
  (void)config;
  (void)task_scope;
  (void)on_event;
  (void)on_stderr;
  (void)on_exit;
  return IoResult<void>::Failure({IoErrorCode::Unsupported, "Local debug adapters are not supported on Web"});
#else
  if (!IsSubprocessSupported()) {
    return IoResult<void>::Failure({IoErrorCode::Unsupported, "Local debug adapters are unavailable on this platform"});
  }
  if (config.executable.empty()) {
    return IoResult<void>::Failure({IoErrorCode::Io, "Debug adapter executable path is empty"});
  }

  impl_->CloseSync(false);
  impl_->config = std::move(config);
  {
    std::lock_guard lock(impl_->cb_mutex);
    impl_->task_scope = std::move(task_scope);
    impl_->on_event = std::move(on_event);
    impl_->on_stderr = std::move(on_stderr);
    impl_->on_exit = std::move(on_exit);
  }
  {
    std::lock_guard lock(impl_->init_mutex);
    impl_->initialized_received = false;
  }
  impl_->shutdown_requested.store(false, std::memory_order_release);

  huxerui::process::ProcessOptions opts;
  opts.executable = impl_->config.executable;
  opts.arguments = impl_->config.arguments;
  if (impl_->config.working_directory && !impl_->config.working_directory->empty()) {
    opts.working_directory = *impl_->config.working_directory;
  }
  opts.stdin_mode = huxerui::process::StdioMode::Pipe;
  opts.stdout_mode = huxerui::process::StdioMode::Pipe;
  opts.stderr_mode = huxerui::process::StdioMode::Pipe;
  opts.create_process_group = true;

  auto spawned = huxerui::process::Process::Spawn(opts);
  if (!spawned.Succeeded()) {
    return IoResult<void>::Failure(spawned.Error());
  }

  impl_->proc.emplace(std::move(spawned).Value());
  auto stdin_stream = impl_->proc->TakeStdin();
  auto stdout_stream = impl_->proc->TakeStdout();
  auto stderr_stream = impl_->proc->TakeStderr();
  if (!stdin_stream.Succeeded() || !stdout_stream.Succeeded()) {
    impl_->CloseSync(false);
    return IoResult<void>::Failure({IoErrorCode::Io, "Failed to bind stdio pipes for debug adapter"});
  }

  {
    std::lock_guard lock(impl_->write_mutex);
    impl_->writer_stop = false;
    impl_->write_queue.clear();
  }
  impl_->closed.store(false, std::memory_order_release);

  auto weak_impl = std::weak_ptr<Impl>(impl_);
  impl_->writer_thread = std::thread([weak_impl, s = std::move(stdin_stream).Value()]() mutable {
    if (auto self = weak_impl.lock()) {
      self->RunWriterLoop(std::move(s));
    }
  });
  impl_->stdout_thread = std::thread([weak_impl, s = std::move(stdout_stream).Value()]() mutable {
    if (auto self = weak_impl.lock()) {
      self->RunStdoutLoop(std::move(s));
    }
  });
  if (stderr_stream.Succeeded()) {
    impl_->stderr_thread = std::thread([weak_impl, s = std::move(stderr_stream).Value()]() mutable {
      if (auto self = weak_impl.lock()) {
        self->RunStderrLoop(std::move(s));
      }
    });
  }
  return IoResult<void>::Success();
#endif
}

std::shared_ptr<PendingDapRequest> DapClient::StartRequest(std::string command, Json arguments) {
  auto req = std::make_shared<PendingDapRequest>();
  req->seq = impl_->next_seq.fetch_add(1, std::memory_order_relaxed);
  req->command = std::move(command);

#if defined(__EMSCRIPTEN__)
  (void)arguments;
  req->completed = true;
  req->success = false;
  req->error_message = "Local debug adapters are not supported on Web";
  return req;
#else
  if (impl_->closed.load(std::memory_order_acquire)) {
    req->completed = true;
    req->success = false;
    req->error_message = "Debug adapter connection is closed";
    return req;
  }

  {
    std::lock_guard lock(impl_->pending_mutex);
    impl_->pending[req->seq] = req;
  }

  Json msg{
      {"seq", req->seq},
      {"type", "request"},
      {"command", req->command},
  };
  if (!arguments.is_null() && (!arguments.is_object() || !arguments.empty())) {
    msg["arguments"] = std::move(arguments);
  }
  if (!impl_->EnqueueMessage(msg)) {
    {
      std::lock_guard plock(impl_->pending_mutex);
      impl_->pending.erase(req->seq);
    }
    std::lock_guard lock(req->mutex);
    req->completed = true;
    req->success = false;
    req->error_message = "Failed to write DAP request";
  }
  return req;
#endif
}

Task<IoResult<Json>> DapClient::AwaitRequestAsync(
    std::shared_ptr<PendingDapRequest> request,
    std::int64_t timeout_override_ms
) {
  if (!request) {
    co_return IoResult<Json>::Failure({IoErrorCode::Io, "Null DAP request"});
  }
  const std::int64_t timeout_ms =
      timeout_override_ms > 0 ? timeout_override_ms : impl_->config.request_timeout_ms;
  auto self_impl = impl_;
  co_return co_await RunWorker([self_impl, request = std::move(request), timeout_ms]() -> IoResult<Json> {
    std::unique_lock lock(request->mutex);
    if (!request->completed) {
      if (timeout_ms > 0) {
        request->cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] { return request->completed; });
      } else {
        request->cv.wait(lock, [&] { return request->completed; });
      }
    }
    if (!request->completed) {
      lock.unlock();
      {
        std::lock_guard plock(self_impl->pending_mutex);
        self_impl->pending.erase(request->seq);
      }
      return IoResult<Json>::Failure(
          {IoErrorCode::Timeout, "DAP request '" + request->command + "' timed out"});
    }
    if (!request->success) {
      return IoResult<Json>::Failure(
          {IoErrorCode::Io, request->error_message.empty() ? "DAP request failed" : request->error_message});
    }
    return IoResult<Json>::Success(request->body);
  });
}

Task<IoResult<Json>> DapClient::SendRequestAsync(
    std::string command,
    Json arguments,
    std::int64_t timeout_override_ms
) {
  auto req = StartRequest(std::move(command), std::move(arguments));
  co_return co_await AwaitRequestAsync(std::move(req), timeout_override_ms);
}

Task<bool> DapClient::WaitForInitializedAsync(
    std::shared_ptr<PendingDapRequest> early_failure_guard,
    std::int64_t timeout_ms
) {
  auto self_impl = impl_;
  co_return co_await RunWorker([self_impl, early_failure_guard = std::move(early_failure_guard), timeout_ms]() -> bool {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max<std::int64_t>(100, timeout_ms));
    std::unique_lock lock(self_impl->init_mutex);
    while (!self_impl->initialized_received && !self_impl->closed.load(std::memory_order_acquire)) {
      if (early_failure_guard) {
        std::lock_guard rlock(early_failure_guard->mutex);
        if (early_failure_guard->completed) {
          if (!early_failure_guard->success) {
            return false;
          }
          // Adapter answered launch early without emitting initialized yet; allow a short grace window.
          const auto grace = std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(150));
          self_impl->init_cv.wait_until(lock, grace, [&] {
            return self_impl->initialized_received || self_impl->closed.load(std::memory_order_acquire);
          });
          return self_impl->initialized_received;
        }
      }
      if (self_impl->init_cv.wait_until(lock, deadline) == std::cv_status::timeout) {
        break;
      }
    }
    return self_impl->initialized_received;
  });
}

bool DapClient::IsOpen() const noexcept {
  return impl_ && !impl_->closed.load(std::memory_order_acquire);
}

Task<void> DapClient::CloseAsync(bool graceful) {
  auto self_impl = impl_;
  co_await RunWorker([self_impl, graceful]() { self_impl->CloseSync(graceful); });
}

void DapClient::CloseSync(bool graceful) {
  if (impl_) {
    impl_->CloseSync(graceful);
  }
}

} // namespace huxerui::ide::detail
