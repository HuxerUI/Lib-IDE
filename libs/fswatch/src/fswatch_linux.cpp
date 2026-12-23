#include "fswatch_internal.h"

#include <atomic>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <poll.h>
#include <sys/inotify.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <vector>

namespace huxerui::fswatch {

struct FileWatcher::Impl final {
  WatchOptions options;
  std::string canonical_root;
  std::unique_ptr<detail::DebouncedEventQueue> queue;
  int inotify_fd = -1;
  int wake_pipe[2] = {-1, -1};
  std::unordered_map<int, std::string> wd_to_dir;
  std::atomic<bool> running{false};
  std::thread reader_thread;

  ~Impl() { Stop(); }

  void AddDirectoryTree(const std::string& dir_path) {
    constexpr uint32_t kMask = IN_CREATE | IN_DELETE | IN_MODIFY | IN_CLOSE_WRITE | IN_MOVED_FROM | IN_MOVED_TO |
                               IN_DELETE_SELF | IN_MOVE_SELF;
    const int wd = ::inotify_add_watch(inotify_fd, dir_path.c_str(), kMask);
    if (wd < 0) {
      if (errno == ENOSPC) {
        queue->Push(WatchEvent{.kind = WatchEventKind::RescanRequired, .path = canonical_root});
      }
      return;
    }
    wd_to_dir[wd] = dir_path;
    if (!options.recursive) {
      return;
    }

    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(
             dir_path, std::filesystem::directory_options::skip_permission_denied, ec
         )) {
      if (ec || !entry.is_directory(ec) || entry.is_symlink(ec)) {
        continue;
      }
      const std::string child = detail::NormalizeSlashes(entry.path().string());
      const std::string rel = detail::MakeRelativePath(canonical_root, child);
      // Pre-registration filtering prevents ignored directories from exhausting inotify watches.
      if (FileWatcher::ShouldDescendDirectory(rel, options)) {
        AddDirectoryTree(child);
      }
    }
  }

  void Stop() {
    if (!running.exchange(false)) {
      return;
    }
    if (wake_pipe[1] >= 0) {
      const char byte = 1;
      const ssize_t ignored = ::write(wake_pipe[1], &byte, 1);
      (void)ignored;
    }
    if (reader_thread.joinable()) {
      reader_thread.join();
    }
    if (wake_pipe[0] >= 0) {
      ::close(wake_pipe[0]);
      wake_pipe[0] = -1;
    }
    if (wake_pipe[1] >= 0) {
      ::close(wake_pipe[1]);
      wake_pipe[1] = -1;
    }
    if (inotify_fd >= 0) {
      ::close(inotify_fd);
      inotify_fd = -1;
    }
    if (queue) {
      queue->Stop();
      queue.reset();
    }
  }

  void Run() {
    alignas(struct inotify_event) char buffer[64 * 1024];
    struct pollfd pfds[2] = {
        {.fd = inotify_fd, .events = POLLIN, .revents = 0},
        {.fd = wake_pipe[0], .events = POLLIN, .revents = 0},
    };

    while (running.load()) {
      const int ready = ::poll(pfds, 2, -1);
      if (ready < 0) {
        if (errno == EINTR) {
          continue;
        }
        break;
      }
      if ((pfds[1].revents & POLLIN) != 0 || !running.load()) {
        break;
      }
      if ((pfds[0].revents & POLLIN) == 0) {
        continue;
      }

      const ssize_t bytes = ::read(inotify_fd, buffer, sizeof(buffer));
      if (bytes <= 0) {
        continue;
      }

      ssize_t offset = 0;
      while (offset < bytes) {
        const auto* ev = reinterpret_cast<const struct inotify_event*>(buffer + offset);
        offset += static_cast<ssize_t>(sizeof(struct inotify_event) + ev->len);

        if ((ev->mask & IN_Q_OVERFLOW) != 0) {
          queue->Push(WatchEvent{.kind = WatchEventKind::RescanRequired, .path = canonical_root});
          continue;
        }
        if ((ev->mask & IN_IGNORED) != 0) {
          wd_to_dir.erase(ev->wd);
          continue;
        }

        const auto dir_it = wd_to_dir.find(ev->wd);
        if (dir_it == wd_to_dir.end()) {
          continue;
        }
        std::string full_path = dir_it->second;
        if (ev->len > 0 && ev->name[0] != '\0') {
          full_path += "/";
          full_path += ev->name;
        }
        const std::string rel = detail::MakeRelativePath(canonical_root, full_path);

        if ((ev->mask & IN_ISDIR) != 0 && (ev->mask & (IN_CREATE | IN_MOVED_TO)) != 0) {
          if (options.recursive && FileWatcher::ShouldDescendDirectory(rel, options)) {
            AddDirectoryTree(full_path);
          }
        }

        if (!FileWatcher::ShouldWatchPath(rel, options)) {
          continue;
        }

        WatchEventKind kind = WatchEventKind::Modified;
        if ((ev->mask & (IN_CREATE | IN_MOVED_TO)) != 0) {
          kind = WatchEventKind::Created;
        } else if ((ev->mask & (IN_DELETE | IN_MOVED_FROM | IN_DELETE_SELF)) != 0) {
          kind = WatchEventKind::Removed;
        } else {
          kind = WatchEventKind::Modified;
        }

        queue->Push(WatchEvent{.kind = kind, .path = std::move(full_path)});
      }
    }
  }
};

FileWatcher::FileWatcher(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
FileWatcher::FileWatcher(FileWatcher&& other) noexcept = default;
FileWatcher& FileWatcher::operator=(FileWatcher&& other) noexcept = default;
FileWatcher::~FileWatcher() = default;

bool FileWatcher::IsSupported() noexcept {
  return true;
}

IoResult<FileWatcher> FileWatcher::Start(WatchOptions options, WatchCallback on_events) {
  if (options.root_directory.empty() || !on_events) {
    return IoResult<FileWatcher>::Failure({IoErrorCode::Io, "WatchOptions.root_directory and callback are required"});
  }
  std::error_code ec;
  if (!std::filesystem::is_directory(options.root_directory, ec)) {
    return IoResult<FileWatcher>::Failure({IoErrorCode::NotDirectory, "Watch root is not an existing directory"});
  }
  const std::filesystem::path canonical = std::filesystem::weakly_canonical(options.root_directory, ec);
  const std::string canonical_root =
      detail::NormalizeSlashes((ec || canonical.empty()) ? options.root_directory : canonical.string());

  const int fd = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  if (fd < 0) {
    return IoResult<FileWatcher>::Failure({IoErrorCode::Io, "inotify_init1() failed"});
  }
  int wake[2] = {-1, -1};
  if (::pipe(wake) != 0) {
    ::close(fd);
    return IoResult<FileWatcher>::Failure({IoErrorCode::Io, "pipe() failed for inotify wakeup"});
  }

  auto impl = std::make_unique<Impl>();
  impl->options = std::move(options);
  impl->canonical_root = canonical_root;
  impl->inotify_fd = fd;
  impl->wake_pipe[0] = wake[0];
  impl->wake_pipe[1] = wake[1];
  impl->queue = std::make_unique<detail::DebouncedEventQueue>(impl->options.debounce_interval, std::move(on_events));
  impl->AddDirectoryTree(impl->canonical_root);
  impl->running.store(true);
  impl->reader_thread = std::thread([raw = impl.get()] { raw->Run(); });

  return IoResult<FileWatcher>::Success(FileWatcher(std::move(impl)));
}

void FileWatcher::Stop() {
  if (impl_) {
    impl_->Stop();
  }
}

bool FileWatcher::IsRunning() const noexcept {
  return impl_ && impl_->running.load();
}

} // namespace huxerui::fswatch
