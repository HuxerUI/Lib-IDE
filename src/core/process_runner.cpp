#include <huxerui/ide/project.h>

#include <huxerui/process.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#if !defined(__EMSCRIPTEN__)
#include <thread>
#endif

namespace huxerui::ide {

// ---------------------------------------------------------------------------
// IdeProcessCancelToken
// ---------------------------------------------------------------------------

struct IdeProcessCancelToken::Impl final {
  std::atomic<bool> cancelled{false};
  std::mutex mutex;
  std::uint64_t next_id = 1;
  std::map<std::uint64_t, std::function<void()>> callbacks;
};

IdeProcessCancelToken::IdeProcessCancelToken() : impl_(std::make_shared<Impl>()) {}

IdeProcessCancelToken::~IdeProcessCancelToken() = default;

void IdeProcessCancelToken::Cancel() noexcept {
  if (!impl_ || impl_->cancelled.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  std::vector<std::function<void()>> to_run;
  {
    std::lock_guard lock(impl_->mutex);
    to_run.reserve(impl_->callbacks.size());
    for (auto& [_, cb] : impl_->callbacks) {
      if (cb) {
        to_run.push_back(std::move(cb));
      }
    }
    impl_->callbacks.clear();
  }
  for (auto& cb : to_run) {
    try {
      cb();
    } catch (...) {
    }
  }
}

bool IdeProcessCancelToken::IsCancelled() const noexcept {
  return impl_ && impl_->cancelled.load(std::memory_order_acquire);
}

std::uint64_t IdeProcessCancelToken::AddCallback(std::function<void()> callback) {
  if (!impl_ || !callback) {
    return 0;
  }
  bool already_cancelled = false;
  std::uint64_t token = 0;
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->cancelled.load(std::memory_order_acquire)) {
      already_cancelled = true;
    } else {
      token = impl_->next_id++;
      impl_->callbacks.emplace(token, std::move(callback));
    }
  }
  if (already_cancelled) {
    try {
      callback();
    } catch (...) {
    }
  }
  return token;
}

void IdeProcessCancelToken::RemoveCallback(std::uint64_t token) noexcept {
  if (!impl_ || token == 0) {
    return;
  }
  std::lock_guard lock(impl_->mutex);
  impl_->callbacks.erase(token);
}

// ---------------------------------------------------------------------------
// Streaming & Capture Process Execution
// ---------------------------------------------------------------------------

bool IsSubprocessSupported() noexcept {
  return huxerui::process::Process::IsSupported();
}

namespace {

huxerui::process::ProcessOptions ToProcessOptions(const IdeProcessSpec& spec) {
  huxerui::process::ProcessOptions opts;
  opts.executable = spec.executable;
  opts.arguments = spec.arguments;
  opts.working_directory = spec.working_directory;
  opts.environment = spec.environment;
  opts.clear_environment = spec.clear_environment;
  opts.stdin_mode = huxerui::process::StdioMode::Null;
  opts.stdout_mode = huxerui::process::StdioMode::Pipe;
  opts.stderr_mode = huxerui::process::StdioMode::Pipe;
  opts.create_process_group = true;
  opts.kill_on_destroy = true;
  return opts;
}

#if !defined(__EMSCRIPTEN__)

struct StreamChunk final {
  std::string text;
  bool is_stderr = false;
};

struct StreamQueue final {
  static constexpr std::size_t kMaxQueuedChunks = 512;

  std::mutex mutex;
  std::condition_variable cv;
  std::deque<StreamChunk> chunks;
  int open_streams = 2;
  bool stop_draining = false;

  void Push(std::string text, bool is_stderr) {
    if (text.empty()) {
      return;
    }
    std::lock_guard lock(mutex);
    if (stop_draining) {
      return;
    }
    if (chunks.size() >= kMaxQueuedChunks) {
      // Coalesce onto the back chunk of the same stream under heavy output backpressure.
      if (!chunks.empty() && chunks.back().is_stderr == is_stderr && chunks.back().text.size() < 256 * 1024) {
        chunks.back().text += text;
      }
      return;
    }
    chunks.push_back(StreamChunk{std::move(text), is_stderr});
    cv.notify_one();
  }

  void MarkStreamClosed() {
    std::lock_guard lock(mutex);
    if (open_streams > 0) {
      --open_streams;
    }
    cv.notify_all();
  }

  void Wake() {
    std::lock_guard lock(mutex);
    cv.notify_all();
  }
};

void PumpPipeToQueue(InputStream stream, bool is_stderr, std::shared_ptr<StreamQueue> queue) {
  std::array<std::byte, 8192> buffer{};
  for (;;) {
    auto res = stream.Read(buffer);
    if (!res.Succeeded() || res.Value() == 0) {
      break;
    }
    std::string chunk(reinterpret_cast<const char*>(buffer.data()), res.Value());
    queue->Push(std::move(chunk), is_stderr);
  }
  queue->MarkStreamClosed();
}

#endif // !defined(__EMSCRIPTEN__)

} // namespace

Task<IoResult<std::int32_t>> RunProcessStreamingAsync(
    IdeProcessSpec spec,
    std::shared_ptr<sdk::OutputSink> output,
    std::shared_ptr<IdeProcessCancelToken> cancel
) {
  if (!huxerui::process::Process::IsSupported()) {
    co_return IoResult<std::int32_t>::Failure(
        {IoErrorCode::Unsupported, "Subprocess execution is unavailable on this platform"}
    );
  }
#if defined(__EMSCRIPTEN__)
  (void)spec;
  (void)output;
  (void)cancel;
  co_return IoResult<std::int32_t>::Failure(
      {IoErrorCode::Unsupported, "Subprocess execution is unavailable on Web"}
  );
#else
  if (cancel && cancel->IsCancelled()) {
    co_return IoResult<std::int32_t>::Failure({IoErrorCode::Io, "Execution cancelled before start"});
  }

  auto spawned = co_await huxerui::process::Process::SpawnAsync(ToProcessOptions(spec));
  if (!spawned.Succeeded()) {
    co_return IoResult<std::int32_t>::Failure(spawned.Error());
  }

  auto proc = std::make_shared<huxerui::process::Process>(std::move(spawned).Value());
  auto out_res = proc->TakeStdout();
  auto err_res = proc->TakeStderr();
  if (!out_res.Succeeded() || !err_res.Succeeded()) {
    (void)proc->ForceKill(true);
    co_return IoResult<std::int32_t>::Failure({IoErrorCode::Io, "Failed to acquire process stdio pipes"});
  }

  auto queue = std::make_shared<StreamQueue>();
  std::atomic<bool> timed_out{false};
  std::uint64_t cancel_cb_token = 0;
  if (cancel) {
    cancel_cb_token = cancel->AddCallback([proc, queue] {
      (void)proc->Terminate(true);
      queue->Wake();
    });
  }

  std::thread stdout_thread(PumpPipeToQueue, std::move(out_res).Value(), false, queue);
  std::thread stderr_thread(PumpPipeToQueue, std::move(err_res).Value(), true, queue);

  const bool has_timeout = spec.timeout_ms > 0;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max<std::int64_t>(0, spec.timeout_ms));

  for (;;) {
    auto batch = co_await RunWorker([queue, proc, cancel, has_timeout, deadline, &timed_out]() -> std::pair<std::vector<StreamChunk>, bool> {
      std::unique_lock lock(queue->mutex);
      const auto wait_slice = std::chrono::milliseconds(50);
      while (queue->chunks.empty() && queue->open_streams > 0) {
        if (has_timeout && std::chrono::steady_clock::now() >= deadline) {
          timed_out.store(true, std::memory_order_release);
          lock.unlock();
          (void)proc->ForceKill(true);
          lock.lock();
          break;
        }
        if (cancel && cancel->IsCancelled()) {
          lock.unlock();
          (void)proc->Terminate(true);
          lock.lock();
          (void)queue->cv.wait_for(lock, wait_slice);
          if (queue->chunks.empty() && queue->open_streams > 0) {
            // Give terminating descendants a brief grace window, then force-kill if pipes remain held.
            lock.unlock();
            (void)proc->ForceKill(true);
            lock.lock();
            break;
          }
          continue;
        }
        (void)queue->cv.wait_for(lock, wait_slice);
      }
      std::vector<StreamChunk> drained;
      drained.reserve(queue->chunks.size());
      while (!queue->chunks.empty()) {
        drained.push_back(std::move(queue->chunks.front()));
        queue->chunks.pop_front();
      }
      const bool done = (queue->open_streams == 0 && drained.empty()) ||
                        timed_out.load(std::memory_order_acquire) ||
                        (cancel && cancel->IsCancelled() && drained.empty());
      return {std::move(drained), done};
    });

    if (output) {
      for (auto& chunk : batch.first) {
        co_await output->OnOutputAsync(std::move(chunk.text), chunk.is_stderr);
      }
    }
    if (batch.second) {
      break;
    }
  }

  // Ensure process exits and reader threads join cleanly on a worker thread.
  auto exit_res = co_await RunWorker([proc, queue, cancel, &stdout_thread, &stderr_thread, &timed_out]() -> IoResult<huxerui::process::ProcessExit> {
    if (timed_out.load(std::memory_order_acquire) || (cancel && cancel->IsCancelled())) {
      (void)proc->ForceKill(true);
    }
    auto waited = proc->Wait(std::chrono::milliseconds{5000});
    if (!waited.Succeeded() && waited.Error().code == IoErrorCode::Timeout) {
      (void)proc->ForceKill(true);
      waited = proc->Wait(std::chrono::milliseconds{2000});
    }
    {
      std::lock_guard lock(queue->mutex);
      queue->stop_draining = true;
      queue->cv.notify_all();
    }
    if (stdout_thread.joinable()) {
      stdout_thread.join();
    }
    if (stderr_thread.joinable()) {
      stderr_thread.join();
    }
    return waited;
  });

  if (cancel && cancel_cb_token != 0) {
    cancel->RemoveCallback(cancel_cb_token);
  }

  if (timed_out.load(std::memory_order_acquire)) {
    co_return IoResult<std::int32_t>::Failure({IoErrorCode::Timeout, "Process timed out"});
  }
  if (!exit_res.Succeeded()) {
    co_return IoResult<std::int32_t>::Failure(exit_res.Error());
  }
  co_return IoResult<std::int32_t>::Success(exit_res->exit_code);
#endif
}

Task<IoResult<std::string>> RunProcessCaptureAsync(IdeProcessSpec spec, std::size_t max_output_bytes) {
  if (!huxerui::process::Process::IsSupported()) {
    co_return IoResult<std::string>::Failure(
        {IoErrorCode::Unsupported, "Subprocess execution is unavailable on this platform"}
    );
  }
  const auto timeout = std::chrono::milliseconds(spec.timeout_ms > 0 ? spec.timeout_ms : 15000);
  auto res = co_await huxerui::process::Process::RunToCompletionAsync(
      ToProcessOptions(spec),
      timeout,
      max_output_bytes
  );
  if (!res.Succeeded()) {
    co_return IoResult<std::string>::Failure(res.Error());
  }
  if (res->exit.exit_code != 0) {
    std::string detail = StripAnsiSequences(res->stderr_text.empty() ? res->stdout_text : res->stderr_text);
    if (detail.size() > 240) {
      detail.resize(240);
    }
    co_return IoResult<std::string>::Failure(
        {IoErrorCode::Io, detail.empty() ? ("Exit code " + std::to_string(res->exit.exit_code)) : detail}
    );
  }
  co_return IoResult<std::string>::Success(std::move(res->stdout_text));
}

} // namespace huxerui::ide
