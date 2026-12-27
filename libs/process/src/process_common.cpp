#include <huxerui/process.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <utility>

namespace huxerui::process {
namespace {

void DrainStreamToBuffer(
    InputStream& stream,
    std::string& output,
    bool& truncated,
    std::size_t max_output_bytes
) {
  std::array<std::byte, 64 * 1024> buffer{};
  for (;;) {
    auto read = stream.Read(buffer);
    if (!read.Succeeded() || read.Value() == 0) {
      break;
    }
    const std::size_t count = read.Value();
    if (output.size() < max_output_bytes) {
      const std::size_t remaining = max_output_bytes - output.size();
      const std::size_t keep = std::min(count, remaining);
      output.append(reinterpret_cast<const char*>(buffer.data()), keep);
      if (keep < count) {
        truncated = true;
      }
    } else {
      truncated = true;
    }
  }
}

} // namespace

Task<IoResult<Process>> Process::SpawnAsync(ProcessOptions options) {
  co_return co_await RunWorker([opts = std::move(options)]() -> IoResult<Process> {
    return Process::Spawn(opts);
  });
}

IoResult<AsyncOutputStream> Process::TakeStdinAsync() {
  auto sync_stream = TakeStdin();
  if (!sync_stream.Succeeded()) {
    return IoResult<AsyncOutputStream>::Failure(sync_stream.Error());
  }
  auto shared_stream = std::make_shared<OutputStream>(std::move(sync_stream).Value());
  auto sequence = std::make_shared<WorkerSequence>();
  return IoResult<AsyncOutputStream>::Success(AsyncOutputStream::FromWriter(
      [shared_stream, sequence](std::stop_token, Bytes data) -> Task<IoResult<void>> {
        co_return co_await sequence->Run(
            [shared_stream, payload = std::move(data)](std::stop_token) -> IoResult<void> {
              return shared_stream->Write(payload);
            }
        );
      },
      [shared_stream, sequence](std::stop_token) -> Task<IoResult<void>> {
        co_return co_await sequence->Run([shared_stream](std::stop_token) -> IoResult<void> {
          return shared_stream->Close();
        });
      },
      [shared_stream]() noexcept {
        try {
          (void)shared_stream->Close();
        } catch (...) {
        }
      }
  ));
}

IoResult<AsyncInputStream> Process::TakeStdoutAsync() {
  auto sync_stream = TakeStdout();
  if (!sync_stream.Succeeded()) {
    return IoResult<AsyncInputStream>::Failure(sync_stream.Error());
  }
  auto shared_stream = std::make_shared<InputStream>(std::move(sync_stream).Value());
  auto sequence = std::make_shared<WorkerSequence>();
  return IoResult<AsyncInputStream>::Success(AsyncInputStream::FromReader(
      [shared_stream, sequence](std::stop_token, std::size_t max_bytes) -> Task<IoResult<Bytes>> {
        co_return co_await sequence->Run([shared_stream, max_bytes](std::stop_token) -> IoResult<Bytes> {
          Bytes buffer(max_bytes);
          auto read = shared_stream->Read(buffer);
          if (!read.Succeeded()) {
            return IoResult<Bytes>::Failure(read.Error());
          }
          buffer.resize(read.Value());
          return IoResult<Bytes>::Success(std::move(buffer));
        });
      }
  ));
}

IoResult<AsyncInputStream> Process::TakeStderrAsync() {
  auto sync_stream = TakeStderr();
  if (!sync_stream.Succeeded()) {
    return IoResult<AsyncInputStream>::Failure(sync_stream.Error());
  }
  auto shared_stream = std::make_shared<InputStream>(std::move(sync_stream).Value());
  auto sequence = std::make_shared<WorkerSequence>();
  return IoResult<AsyncInputStream>::Success(AsyncInputStream::FromReader(
      [shared_stream, sequence](std::stop_token, std::size_t max_bytes) -> Task<IoResult<Bytes>> {
        co_return co_await sequence->Run([shared_stream, max_bytes](std::stop_token) -> IoResult<Bytes> {
          Bytes buffer(max_bytes);
          auto read = shared_stream->Read(buffer);
          if (!read.Succeeded()) {
            return IoResult<Bytes>::Failure(read.Error());
          }
          buffer.resize(read.Value());
          return IoResult<Bytes>::Success(std::move(buffer));
        });
      }
  ));
}

Task<IoResult<ProcessExit>> Process::WaitAsync(std::chrono::milliseconds timeout) {
  auto impl = impl_;
  WorkerSequence sequence;
  co_return co_await sequence.Run([impl, timeout](std::stop_token stop) -> IoResult<ProcessExit> {
    if (!impl) {
      return IoResult<ProcessExit>::Failure({IoErrorCode::Io, "Process handle is empty"});
    }
    Process temp(impl);
    const auto deadline = timeout.count() >= 0
                              ? std::optional<std::chrono::steady_clock::time_point>{
                                    std::chrono::steady_clock::now() + timeout}
                              : std::nullopt;
    for (;;) {
      if (stop.stop_requested()) {
        return IoResult<ProcessExit>::Failure({IoErrorCode::Io, "Wait cancelled"});
      }
      auto slice = std::chrono::milliseconds{25};
      if (deadline) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= *deadline) {
          return IoResult<ProcessExit>::Failure({IoErrorCode::Timeout, "Process wait timed out"});
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(*deadline - now);
        slice = std::min(slice, std::max(remaining, std::chrono::milliseconds{1}));
      }
      auto waited = temp.Wait(slice);
      if (waited.Succeeded() || waited.Error().code != IoErrorCode::Timeout) {
        return waited;
      }
    }
  });
}

Task<IoResult<ProcessOutput>> Process::RunToCompletionAsync(
    ProcessOptions options,
    std::chrono::milliseconds timeout,
    std::size_t max_output_bytes
) {
  WorkerSequence sequence;
  co_return co_await sequence.Run(
      [opts = std::move(options), timeout, max_output_bytes](std::stop_token stop) mutable -> IoResult<ProcessOutput> {
        opts.stdin_mode = StdioMode::Null;
        opts.stdout_mode = StdioMode::Pipe;
        opts.stderr_mode = StdioMode::Pipe;
        opts.kill_on_destroy = true;

        auto spawned = Process::Spawn(opts);
        if (!spawned.Succeeded()) {
          return IoResult<ProcessOutput>::Failure(spawned.Error());
        }
        Process proc = std::move(spawned).Value();

        auto stdout_res = proc.TakeStdout();
        auto stderr_res = proc.TakeStderr();
        if (!stdout_res.Succeeded() || !stderr_res.Succeeded()) {
          (void)proc.ForceKill(true);
          return IoResult<ProcessOutput>::Failure({IoErrorCode::Io, "Failed to acquire process output pipes"});
        }

        InputStream stdout_stream = std::move(stdout_res).Value();
        InputStream stderr_stream = std::move(stderr_res).Value();

        ProcessOutput result;
        std::atomic<int> active_readers{2};
        std::mutex readers_mutex;
        std::condition_variable readers_cv;
        auto finish_reader = [&] {
          if (active_readers.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            std::lock_guard lk(readers_mutex);
            readers_cv.notify_all();
          }
        };

        std::thread stdout_reader([&] {
          struct Guard {
            decltype(finish_reader)& fn;
            ~Guard() { fn(); }
          } g{finish_reader};
          DrainStreamToBuffer(stdout_stream, result.stdout_text, result.stdout_truncated, max_output_bytes);
        });
        std::thread stderr_reader([&] {
          struct Guard {
            decltype(finish_reader)& fn;
            ~Guard() { fn(); }
          } g{finish_reader};
          DrainStreamToBuffer(stderr_stream, result.stderr_text, result.stderr_truncated, max_output_bytes);
        });

        const bool has_timeout = timeout.count() > 0;
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        bool timed_out = false;
        IoResult<ProcessExit> wait_result = IoResult<ProcessExit>::Failure({IoErrorCode::Io, "Not waited"});

        for (;;) {
          if (stop.stop_requested()) {
            (void)proc.ForceKill(true);
            wait_result = proc.Wait(std::chrono::milliseconds{2000});
            break;
          }
          auto slice = std::chrono::milliseconds{20};
          if (has_timeout) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
              timed_out = true;
              (void)proc.ForceKill(true);
              wait_result = proc.Wait(std::chrono::milliseconds{2000});
              break;
            }
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
            slice = std::min(slice, std::max(remaining, std::chrono::milliseconds{1}));
          }
          wait_result = proc.Wait(slice);
          if (wait_result.Succeeded() || wait_result.Error().code != IoErrorCode::Timeout) {
            break;
          }
        }

        // Allow OS pipe buffers to flush any final bytes after child exit, then cancel stuck reads if a
        // detached grandchild daemon (such as `adb fork-server` or `hdc`) inherited the pipe write handles.
        {
          std::unique_lock lk(readers_mutex);
          if (!readers_cv.wait_for(lk, std::chrono::milliseconds{150},
                                   [&] { return active_readers.load(std::memory_order_acquire) == 0; })) {
            while (active_readers.load(std::memory_order_acquire) > 0) {
              lk.unlock();
              proc.CancelOutputPipes();
              lk.lock();
              readers_cv.wait_for(lk, std::chrono::milliseconds{15},
                                  [&] { return active_readers.load(std::memory_order_acquire) == 0; });
            }
          }
        }

        if (stdout_reader.joinable()) {
          stdout_reader.join();
        }
        if (stderr_reader.joinable()) {
          stderr_reader.join();
        }

        if (timed_out) {
          return IoResult<ProcessOutput>::Failure({IoErrorCode::Timeout, "Process execution timed out"});
        }
        if (!wait_result.Succeeded()) {
          return IoResult<ProcessOutput>::Failure(wait_result.Error());
        }
        result.exit = wait_result.Value();
        return IoResult<ProcessOutput>::Success(std::move(result));
      }
  );
}

} // namespace huxerui::process
