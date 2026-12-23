#include "fswatch_internal.h"

#include <algorithm>
#include <unordered_map>
#include <utility>

namespace huxerui::fswatch {
namespace detail {

std::string NormalizeSlashes(std::string_view path) {
  std::string out(path);
  std::replace(out.begin(), out.end(), '\\', '/');
  while (out.size() > 1 && out.back() == '/') {
    out.pop_back();
  }
  return out;
}

std::string MakeRelativePath(std::string_view root, std::string_view full_path) {
  const std::string norm_root = NormalizeSlashes(root);
  const std::string norm_full = NormalizeSlashes(full_path);
  if (norm_full == norm_root) {
    return {};
  }
  if (norm_full.size() > norm_root.size() && norm_full.compare(0, norm_root.size(), norm_root) == 0 &&
      norm_full[norm_root.size()] == '/') {
    return norm_full.substr(norm_root.size() + 1);
  }
  return norm_full;
}

namespace {

std::string TrimRelative(std::string_view path) {
  std::string norm = NormalizeSlashes(path);
  while (!norm.empty() && norm.front() == '/') {
    norm.erase(norm.begin());
  }
  if (norm == ".") {
    return {};
  }
  if (norm.starts_with("./")) {
    norm.erase(0, 2);
  }
  return norm;
}

bool MatchesAllowlist(std::string_view rel, const std::vector<std::string>& allowlist) {
  for (const std::string& raw_allowed : allowlist) {
    const std::string allowed = TrimRelative(raw_allowed);
    if (allowed.empty()) {
      continue;
    }
    if (rel == allowed) {
      return true;
    }
    if (rel.size() > allowed.size() && rel.compare(0, allowed.size(), allowed) == 0 && rel[allowed.size()] == '/') {
      return true;
    }
  }
  return false;
}

bool IsAncestorOfAllowlist(std::string_view rel_dir, const std::vector<std::string>& allowlist) {
  if (rel_dir.empty()) {
    return true;
  }
  for (const std::string& raw_allowed : allowlist) {
    const std::string allowed = TrimRelative(raw_allowed);
    if (allowed.size() > rel_dir.size() && allowed.compare(0, rel_dir.size(), rel_dir) == 0 &&
        allowed[rel_dir.size()] == '/') {
      return true;
    }
  }
  return false;
}

bool HasIgnoredSegment(std::string_view rel, const std::vector<std::string>& ignored) {
  std::size_t start = 0;
  while (start < rel.size()) {
    const std::size_t slash = rel.find('/', start);
    const std::string_view segment =
        slash == std::string_view::npos ? rel.substr(start) : rel.substr(start, slash - start);
    for (const std::string& pattern : ignored) {
      if (segment == pattern) {
        return true;
      }
    }
    if (slash == std::string_view::npos) {
      break;
    }
    start = slash + 1;
  }
  return false;
}

} // namespace

DebouncedEventQueue::DebouncedEventQueue(std::chrono::milliseconds debounce_interval, WatchCallback callback)
    : debounce_interval_(std::max(debounce_interval, std::chrono::milliseconds{10})),
      callback_(std::move(callback)),
      worker_([this] { Run(); }) {}

DebouncedEventQueue::~DebouncedEventQueue() {
  Stop();
}

void DebouncedEventQueue::Push(WatchEvent event) {
  std::lock_guard lock(mutex_);
  if (stopping_) {
    return;
  }
  pending_.push_back(std::move(event));
  flush_at_ = std::chrono::steady_clock::now() + debounce_interval_;
  has_pending_ = true;
  cv_.notify_one();
}

void DebouncedEventQueue::Stop() {
  {
    std::lock_guard lock(mutex_);
    if (stopping_) {
      return;
    }
    stopping_ = true;
    pending_.clear();
    has_pending_ = false;
  }
  cv_.notify_all();
  if (worker_.joinable()) {
    worker_.join();
  }
}

void DebouncedEventQueue::Run() {
  for (;;) {
    std::vector<WatchEvent> batch;
    {
      std::unique_lock lock(mutex_);
      cv_.wait(lock, [this] { return stopping_ || has_pending_; });
      if (stopping_) {
        return;
      }
      while (!stopping_ && has_pending_) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= flush_at_) {
          break;
        }
        cv_.wait_until(lock, flush_at_);
      }
      if (stopping_) {
        return;
      }
      batch.swap(pending_);
      has_pending_ = false;
    }

    batch = Coalesce(std::move(batch));
    if (!batch.empty() && callback_) {
      callback_(std::move(batch));
    }
  }
}

std::vector<WatchEvent> DebouncedEventQueue::Coalesce(std::vector<WatchEvent> raw) {
  if (raw.empty()) {
    return raw;
  }

  for (const WatchEvent& event : raw) {
    if (event.kind == WatchEventKind::RescanRequired) {
      return {event};
    }
  }

  std::vector<WatchEvent> coalesced;
  std::unordered_map<std::string, std::size_t> index_by_path;
  coalesced.reserve(raw.size());

  for (WatchEvent& event : raw) {
    auto found = index_by_path.find(event.path);
    if (found == index_by_path.end()) {
      index_by_path.emplace(event.path, coalesced.size());
      coalesced.push_back(std::move(event));
      continue;
    }
    WatchEvent& existing = coalesced[found->second];
    if (existing.kind == WatchEventKind::Created && event.kind == WatchEventKind::Modified) {
      // Created followed immediately by Modified remains Created.
      continue;
    }
    if (event.kind == WatchEventKind::Removed || event.kind == WatchEventKind::Renamed ||
        event.kind == WatchEventKind::Created) {
      existing = std::move(event);
    }
  }
  return coalesced;
}

} // namespace detail

bool FileWatcher::ShouldWatchPath(std::string_view relative_path, const WatchOptions& options) {
  const std::string rel = detail::TrimRelative(relative_path);
  if (rel.empty()) {
    return true;
  }
  if (detail::MatchesAllowlist(rel, options.allowed_subpaths)) {
    return true;
  }
  return !detail::HasIgnoredSegment(rel, options.ignored_directories);
}

bool FileWatcher::ShouldDescendDirectory(std::string_view relative_dir, const WatchOptions& options) {
  const std::string rel = detail::TrimRelative(relative_dir);
  if (rel.empty()) {
    return true;
  }
  if (detail::MatchesAllowlist(rel, options.allowed_subpaths) ||
      detail::IsAncestorOfAllowlist(rel, options.allowed_subpaths)) {
    return true;
  }
  return !detail::HasIgnoredSegment(rel, options.ignored_directories);
}

} // namespace huxerui::fswatch
