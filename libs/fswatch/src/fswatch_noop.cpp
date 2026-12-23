#include "fswatch_internal.h"

namespace huxerui::fswatch {

struct FileWatcher::Impl final {};

FileWatcher::FileWatcher(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
FileWatcher::FileWatcher(FileWatcher&& other) noexcept = default;
FileWatcher& FileWatcher::operator=(FileWatcher&& other) noexcept = default;
FileWatcher::~FileWatcher() = default;

bool FileWatcher::IsSupported() noexcept {
  return false;
}

IoResult<FileWatcher> FileWatcher::Start(WatchOptions, WatchCallback) {
  return IoResult<FileWatcher>::Failure(
      {IoErrorCode::Unsupported, "Local filesystem watching is unsupported on this platform"}
  );
}

void FileWatcher::Stop() {}

bool FileWatcher::IsRunning() const noexcept {
  return false;
}

} // namespace huxerui::fswatch
