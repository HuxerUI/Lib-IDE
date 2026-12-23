#include "fswatch_internal.h"

#include <CoreServices/CoreServices.h>
#include <dispatch/dispatch.h>

#include <atomic>
#include <filesystem>
#include <utility>

namespace huxerui::fswatch {

struct FileWatcher::Impl final {
  WatchOptions options;
  std::string canonical_root;
  std::unique_ptr<detail::DebouncedEventQueue> queue;
  dispatch_queue_t dispatch_queue = nullptr;
  FSEventStreamRef stream = nullptr;
  std::atomic<bool> running{false};

  ~Impl() { Stop(); }

  void Stop() {
    if (!running.exchange(false)) {
      return;
    }
    if (stream != nullptr) {
      FSEventStreamStop(stream);
      FSEventStreamInvalidate(stream);
      FSEventStreamRelease(stream);
      stream = nullptr;
    }
    if (dispatch_queue != nullptr) {
      dispatch_sync(dispatch_queue, ^{});
      dispatch_release(dispatch_queue);
      dispatch_queue = nullptr;
    }
    if (queue) {
      queue->Stop();
      queue.reset();
    }
  }

  static void HandleFsEvents(
      ConstFSEventStreamRef,
      void* client_callback_info,
      size_t num_events,
      void* event_paths,
      const FSEventStreamEventFlags event_flags[],
      const FSEventStreamEventId[]
  ) {
    auto* impl = static_cast<FileWatcher::Impl*>(client_callback_info);
    if (impl == nullptr || !impl->running.load() || !impl->queue) {
      return;
    }

    auto** paths = static_cast<char**>(event_paths);
    for (size_t i = 0; i < num_events; ++i) {
      const FSEventStreamEventFlags flags = event_flags[i];
      if ((flags & kFSEventStreamEventFlagHistoryDone) != 0) {
        continue;
      }
      if ((flags & (kFSEventStreamEventFlagMustScanSubDirs | kFSEventStreamEventFlagUserDropped |
                    kFSEventStreamEventFlagKernelDropped | kFSEventStreamEventFlagRootChanged)) != 0) {
        impl->queue->Push(WatchEvent{
            .kind = WatchEventKind::RescanRequired,
            .path = impl->canonical_root,
        });
        continue;
      }

      const std::string raw_path = detail::NormalizeSlashes(paths[i] != nullptr ? paths[i] : "");
      if (raw_path.empty()) {
        continue;
      }
      const std::string rel = detail::MakeRelativePath(impl->canonical_root, raw_path);
      if (!impl->options.recursive && rel.find('/') != std::string::npos) {
        continue;
      }
      if (!FileWatcher::ShouldWatchPath(rel, impl->options)) {
        continue;
      }

      WatchEventKind kind = WatchEventKind::Modified;
      if ((flags & kFSEventStreamEventFlagItemRenamed) != 0) {
        std::error_code ec;
        kind = std::filesystem::exists(raw_path, ec) ? WatchEventKind::Created : WatchEventKind::Removed;
      } else if ((flags & kFSEventStreamEventFlagItemRemoved) != 0) {
        kind = WatchEventKind::Removed;
      } else if ((flags & kFSEventStreamEventFlagItemCreated) != 0) {
        kind = WatchEventKind::Created;
      } else if ((flags & (kFSEventStreamEventFlagItemModified | kFSEventStreamEventFlagItemInodeMetaMod |
                           kFSEventStreamEventFlagItemChangeOwner | kFSEventStreamEventFlagItemXattrMod)) != 0) {
        kind = WatchEventKind::Modified;
      } else {
        continue;
      }

      impl->queue->Push(WatchEvent{
          .kind = kind,
          .path = raw_path,
      });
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

  auto impl = std::make_unique<Impl>();
  impl->options = std::move(options);
  impl->canonical_root = canonical_root;
  impl->queue = std::make_unique<detail::DebouncedEventQueue>(impl->options.debounce_interval, std::move(on_events));

  CFStringRef path_ref = CFStringCreateWithCString(
      kCFAllocatorDefault, impl->canonical_root.c_str(), kCFStringEncodingUTF8
  );
  if (path_ref == nullptr) {
    return IoResult<FileWatcher>::Failure({IoErrorCode::Io, "Failed to encode watch path as CFString"});
  }
  CFArrayRef paths_to_watch = CFArrayCreate(
      kCFAllocatorDefault, reinterpret_cast<const void**>(&path_ref), 1, &kCFTypeArrayCallBacks
  );
  CFRelease(path_ref);
  if (paths_to_watch == nullptr) {
    return IoResult<FileWatcher>::Failure({IoErrorCode::Io, "Failed to create FSEvents path list"});
  }

  FSEventStreamContext context{};
  context.info = impl.get();

  const CFAbsoluteTime latency =
      std::max(0.02, static_cast<double>(impl->options.debounce_interval.count()) / 2000.0);
  const FSEventStreamCreateFlags flags = kFSEventStreamCreateFlagFileEvents | kFSEventStreamCreateFlagNoDefer;

  impl->stream = FSEventStreamCreate(
      kCFAllocatorDefault,
      &FileWatcher::Impl::HandleFsEvents,
      &context,
      paths_to_watch,
      kFSEventStreamEventIdSinceNow,
      latency,
      flags
  );
  CFRelease(paths_to_watch);

  if (impl->stream == nullptr) {
    return IoResult<FileWatcher>::Failure({IoErrorCode::Io, "FSEventStreamCreate() failed"});
  }

  impl->dispatch_queue = dispatch_queue_create("org.huxerui.ide.fswatch", DISPATCH_QUEUE_SERIAL);
  if (impl->dispatch_queue == nullptr) {
    FSEventStreamRelease(impl->stream);
    impl->stream = nullptr;
    return IoResult<FileWatcher>::Failure({IoErrorCode::Io, "Failed to create FSEvents dispatch queue"});
  }

  impl->running.store(true);
  FSEventStreamSetDispatchQueue(impl->stream, impl->dispatch_queue);
  if (!FSEventStreamStart(impl->stream)) {
    impl->Stop();
    return IoResult<FileWatcher>::Failure({IoErrorCode::Io, "FSEventStreamStart() failed"});
  }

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
