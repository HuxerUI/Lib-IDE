#include "fswatch_internal.h"

#include <windows.h>

#include <atomic>
#include <filesystem>
#include <thread>
#include <utility>
#include <vector>

namespace huxerui::fswatch {
namespace {

std::wstring Utf8ToWide(std::string_view input) {
  if (input.empty()) {
    return {};
  }
  const int needed = ::MultiByteToWideChar(CP_UTF8, 0, input.data(), static_cast<int>(input.size()), nullptr, 0);
  if (needed <= 0) {
    return {};
  }
  std::wstring output(static_cast<std::size_t>(needed), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, input.data(), static_cast<int>(input.size()), output.data(), needed);
  return output;
}

std::string WideToUtf8(std::wstring_view input) {
  if (input.empty()) {
    return {};
  }
  const int needed = ::WideCharToMultiByte(
      CP_UTF8, 0, input.data(), static_cast<int>(input.size()), nullptr, 0, nullptr, nullptr
  );
  if (needed <= 0) {
    return {};
  }
  std::string output(static_cast<std::size_t>(needed), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, input.data(), static_cast<int>(input.size()), output.data(), needed, nullptr,
                        nullptr);
  return output;
}

} // namespace

struct FileWatcher::Impl final {
  WatchOptions options;
  std::string canonical_root;
  std::unique_ptr<detail::DebouncedEventQueue> queue;
  HANDLE dir_handle = INVALID_HANDLE_VALUE;
  HANDLE stop_event = nullptr;
  std::atomic<bool> running{false};
  std::thread reader_thread;

  ~Impl() { Stop(); }

  void Stop() {
    if (!running.exchange(false)) {
      return;
    }
    if (stop_event != nullptr) {
      ::SetEvent(stop_event);
    }
    if (dir_handle != INVALID_HANDLE_VALUE) {
      ::CancelIoEx(dir_handle, nullptr);
    }
    if (reader_thread.joinable()) {
      reader_thread.join();
    }
    if (stop_event != nullptr) {
      ::CloseHandle(stop_event);
      stop_event = nullptr;
    }
    if (dir_handle != INVALID_HANDLE_VALUE) {
      ::CloseHandle(dir_handle);
      dir_handle = INVALID_HANDLE_VALUE;
    }
    if (queue) {
      queue->Stop();
      queue.reset();
    }
  }

  void Run() {
    std::vector<std::byte> buffer(64 * 1024);
    HANDLE io_event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (io_event == nullptr) {
      return;
    }

    constexpr DWORD kFilter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                              FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_CREATION;

    while (running.load()) {
      OVERLAPPED overlapped{};
      overlapped.hEvent = io_event;
      ::ResetEvent(io_event);

      const BOOL started = ::ReadDirectoryChangesW(
          dir_handle, buffer.data(), static_cast<DWORD>(buffer.size()), options.recursive ? TRUE : FALSE, kFilter,
          nullptr, &overlapped, nullptr
      );
      if (!started) {
        const DWORD err = ::GetLastError();
        if (err == ERROR_NOTIFY_ENUM_DIR) {
          queue->Push(WatchEvent{.kind = WatchEventKind::RescanRequired, .path = canonical_root});
          continue;
        }
        break;
      }

      HANDLE waits[2] = {io_event, stop_event};
      const DWORD wait_res = ::WaitForMultipleObjects(2, waits, FALSE, INFINITE);
      if (wait_res != WAIT_OBJECT_0 || !running.load()) {
        ::CancelIoEx(dir_handle, &overlapped);
        break;
      }

      DWORD bytes_transferred = 0;
      if (!::GetOverlappedResult(dir_handle, &overlapped, &bytes_transferred, FALSE)) {
        const DWORD err = ::GetLastError();
        if (err == ERROR_NOTIFY_ENUM_DIR) {
          queue->Push(WatchEvent{.kind = WatchEventKind::RescanRequired, .path = canonical_root});
          continue;
        }
        break;
      }
      if (bytes_transferred == 0) {
        // Zero-byte completion indicates internal kernel buffer overflow.
        queue->Push(WatchEvent{.kind = WatchEventKind::RescanRequired, .path = canonical_root});
        continue;
      }

      std::string pending_rename_old;
      std::size_t offset = 0;
      while (offset < bytes_transferred) {
        const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(buffer.data() + offset);
        const std::wstring_view wide_name(info->FileName, info->FileNameLength / sizeof(WCHAR));
        const std::string rel = detail::NormalizeSlashes(WideToUtf8(wide_name));
        const std::string full = canonical_root + "/" + rel;

        if (info->Action == FILE_ACTION_RENAMED_OLD_NAME) {
          pending_rename_old = full;
        } else if (FileWatcher::ShouldWatchPath(rel, options)) {
          WatchEvent event{.path = full};
          switch (info->Action) {
            case FILE_ACTION_ADDED:
              event.kind = WatchEventKind::Created;
              break;
            case FILE_ACTION_REMOVED:
              event.kind = WatchEventKind::Removed;
              break;
            case FILE_ACTION_RENAMED_NEW_NAME:
              event.kind = WatchEventKind::Renamed;
              if (!pending_rename_old.empty()) {
                event.old_path = std::move(pending_rename_old);
                pending_rename_old.clear();
              }
              break;
            default:
              event.kind = WatchEventKind::Modified;
              break;
          }
          queue->Push(std::move(event));
        }

        if (info->NextEntryOffset == 0) {
          break;
        }
        offset += info->NextEntryOffset;
      }
    }

    ::CloseHandle(io_event);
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

  const std::wstring wide_root = Utf8ToWide(canonical_root);
  HANDLE dir = ::CreateFileW(
      wide_root.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr
  );
  if (dir == INVALID_HANDLE_VALUE) {
    return IoResult<FileWatcher>::Failure({IoErrorCode::Io, "CreateFileW failed for watch directory"});
  }
  HANDLE stop_ev = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (stop_ev == nullptr) {
    ::CloseHandle(dir);
    return IoResult<FileWatcher>::Failure({IoErrorCode::Io, "CreateEventW failed for watch stopper"});
  }

  auto impl = std::make_unique<Impl>();
  impl->options = std::move(options);
  impl->canonical_root = canonical_root;
  impl->dir_handle = dir;
  impl->stop_event = stop_ev;
  impl->queue = std::make_unique<detail::DebouncedEventQueue>(impl->options.debounce_interval, std::move(on_events));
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
