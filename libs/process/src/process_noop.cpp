#include <huxerui/process.h>

namespace huxerui::process {

struct Process::Impl final {};

Process::Process(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}
Process::Process(Process&& other) noexcept = default;
Process& Process::operator=(Process&& other) noexcept = default;
Process::~Process() = default;

bool Process::IsSupported() noexcept {
  return false;
}

IoResult<Process> Process::Spawn(const ProcessOptions&) {
  return IoResult<Process>::Failure({IoErrorCode::Unsupported, "Local process spawning is unsupported on this platform"});
}

std::uint64_t Process::Pid() const noexcept {
  return 0;
}

bool Process::IsRunning() const noexcept {
  return false;
}

IoResult<OutputStream> Process::TakeStdin() {
  return IoResult<OutputStream>::Failure({IoErrorCode::Unsupported, "Local process pipes are unsupported on this platform"});
}

IoResult<InputStream> Process::TakeStdout() {
  return IoResult<InputStream>::Failure({IoErrorCode::Unsupported, "Local process pipes are unsupported on this platform"});
}

IoResult<InputStream> Process::TakeStderr() {
  return IoResult<InputStream>::Failure({IoErrorCode::Unsupported, "Local process pipes are unsupported on this platform"});
}

void Process::CancelOutputPipes() noexcept {}

IoResult<ProcessExit> Process::Wait(std::chrono::milliseconds) {
  return IoResult<ProcessExit>::Failure({IoErrorCode::Unsupported, "Local process wait is unsupported on this platform"});
}

IoResult<void> Process::Terminate(bool) {
  return IoResult<void>::Failure({IoErrorCode::Unsupported, "Local process termination is unsupported on this platform"});
}

IoResult<void> Process::ForceKill(bool) {
  return IoResult<void>::Failure({IoErrorCode::Unsupported, "Local process kill is unsupported on this platform"});
}

} // namespace huxerui::process
