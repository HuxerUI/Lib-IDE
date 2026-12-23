#pragma once

#include <huxerui/fswatch.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace huxerui::fswatch::detail {

std::string NormalizeSlashes(std::string_view path);

std::string MakeRelativePath(std::string_view root, std::string_view full_path);

/// Coalesces rapid filesystem events over a configurable debounce window and invokes
/// the user callback on a dedicated background thread.
class DebouncedEventQueue final {
public:
  DebouncedEventQueue(std::chrono::milliseconds debounce_interval, WatchCallback callback);
  DebouncedEventQueue(const DebouncedEventQueue&) = delete;
  DebouncedEventQueue& operator=(const DebouncedEventQueue&) = delete;
  ~DebouncedEventQueue();

  void Push(WatchEvent event);
  void Stop();

private:
  void Run();
  static std::vector<WatchEvent> Coalesce(std::vector<WatchEvent> raw);

  std::chrono::milliseconds debounce_interval_;
  WatchCallback callback_;
  std::mutex mutex_;
  std::condition_variable cv_;
  std::vector<WatchEvent> pending_;
  std::chrono::steady_clock::time_point flush_at_{};
  bool has_pending_ = false;
  bool stopping_ = false;
  std::thread worker_;
};

} // namespace huxerui::fswatch::detail
