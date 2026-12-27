#include <huxerui/process.h>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <utility>
#include <vector>

namespace huxerui::process {
namespace {

std::wstring Utf8ToWide(std::string_view input) {
  if (input.empty()) {
    return {};
  }
  const int needed = ::MultiByteToWideChar(
      CP_UTF8, 0, input.data(), static_cast<int>(input.size()), nullptr, 0
  );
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

IoError Win32Error(DWORD code, const std::string& context) {
  IoErrorCode io_code = IoErrorCode::Io;
  switch (code) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
      io_code = IoErrorCode::NotFound;
      break;
    case ERROR_ACCESS_DENIED:
      io_code = IoErrorCode::PermissionDenied;
      break;
    default:
      io_code = IoErrorCode::Io;
      break;
  }
  return {io_code, context + " (Win32 error " + std::to_string(code) + ")"};
}

std::wstring QuoteWindowsArg(const std::wstring& arg) {
  if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
    return arg;
  }
  std::wstring out = L"\"";
  for (auto it = arg.begin();; ++it) {
    std::size_t backslashes = 0;
    while (it != arg.end() && *it == L'\\') {
      ++it;
      ++backslashes;
    }
    if (it == arg.end()) {
      out.append(backslashes * 2, L'\\');
      break;
    }
    if (*it == L'"') {
      out.append(backslashes * 2 + 1, L'\\');
      out.push_back(L'"');
    } else {
      out.append(backslashes, L'\\');
      out.push_back(*it);
    }
  }
  out.push_back(L'"');
  return out;
}

void CloseHandleSafe(HANDLE& handle) noexcept {
  if (handle != nullptr && handle != INVALID_HANDLE_VALUE) {
    ::CloseHandle(handle);
    handle = nullptr;
  }
}

class SharedHandle final {
public:
  explicit SharedHandle(HANDLE handle) noexcept : handle_(handle) {}
  SharedHandle(const SharedHandle&) = delete;
  SharedHandle& operator=(const SharedHandle&) = delete;
  ~SharedHandle() { Close(); }

  HANDLE Get() const noexcept {
    if (cancelled_.load(std::memory_order_acquire)) {
      return nullptr;
    }
    std::lock_guard lock(mutex_);
    return handle_;
  }

  void CancelRead() noexcept {
    cancelled_.store(true, std::memory_order_release);
    std::lock_guard lock(mutex_);
    if (handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE) {
      ::CancelIoEx(handle_, nullptr);
    }
  }

  void Close() noexcept {
    std::lock_guard lock(mutex_);
    CloseHandleSafe(handle_);
  }

private:
  mutable std::mutex mutex_;
  std::atomic<bool> cancelled_{false};
  HANDLE handle_ = nullptr;
};

InputStream MakeHandleInputStream(std::shared_ptr<SharedHandle> handle) {
  return InputStream::FromReader([handle = std::move(handle)](std::span<std::byte> buffer) -> IoResult<std::size_t> {
    const HANDLE h = handle->Get();
    if (h == nullptr || h == INVALID_HANDLE_VALUE) {
      return IoResult<std::size_t>::Success(0);
    }
    DWORD bytes_read = 0;
    const DWORD to_read = static_cast<DWORD>(std::min<std::size_t>(buffer.size(), 1024 * 1024));
    if (::ReadFile(h, buffer.data(), to_read, &bytes_read, nullptr)) {
      if (bytes_read == 0) {
        handle->Close();
      }
      return IoResult<std::size_t>::Success(static_cast<std::size_t>(bytes_read));
    }
    const DWORD err = ::GetLastError();
    handle->Close();
    if (err == ERROR_BROKEN_PIPE || err == ERROR_HANDLE_EOF || err == ERROR_OPERATION_ABORTED) {
      return IoResult<std::size_t>::Success(0);
    }
    return IoResult<std::size_t>::Failure(Win32Error(err, "ReadFile on process pipe failed"));
  });
}

OutputStream MakeHandleOutputStream(HANDLE raw) {
  auto handle = std::make_shared<SharedHandle>(raw);
  return OutputStream::FromWriter(
      [handle](std::span<const std::byte> data) -> IoResult<void> {
        const HANDLE h = handle->Get();
        if (h == nullptr || h == INVALID_HANDLE_VALUE) {
          return IoResult<void>::Failure({IoErrorCode::Io, "Process stdin pipe is closed"});
        }
        std::size_t offset = 0;
        while (offset < data.size()) {
          DWORD written = 0;
          const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(data.size() - offset, 1024 * 1024));
          if (!::WriteFile(h, data.data() + offset, chunk, &written, nullptr)) {
            const DWORD err = ::GetLastError();
            handle->Close();
            return IoResult<void>::Failure(Win32Error(err, "WriteFile on process stdin failed"));
          }
          offset += written;
        }
        return IoResult<void>::Success();
      },
      [handle]() -> IoResult<void> {
        handle->Close();
        return IoResult<void>::Success();
      },
      [handle]() noexcept { handle->Close(); }
  );
}

} // namespace

struct Process::Impl final {
  std::mutex mutex;
  HANDLE process_handle = nullptr;
  HANDLE job_handle = nullptr;
  DWORD pid = 0;
  bool kill_on_destroy = false;
  bool exited = false;
  bool terminated_by_caller = false;
  ProcessExit exit_status;
  HANDLE stdin_handle = nullptr;
  HANDLE stdout_handle = nullptr;
  HANDLE stderr_handle = nullptr;
  std::weak_ptr<SharedHandle> stdout_pipe;
  std::weak_ptr<SharedHandle> stderr_pipe;

  ~Impl() {
    CloseHandleSafe(stdin_handle);
    CloseHandleSafe(stdout_handle);
    CloseHandleSafe(stderr_handle);
    if (kill_on_destroy && !exited) {
      if (job_handle != nullptr) {
        ::TerminateJobObject(job_handle, 1);
      } else if (process_handle != nullptr) {
        ::TerminateProcess(process_handle, 1);
      }
    }
    CloseHandleSafe(job_handle);
    CloseHandleSafe(process_handle);
  }
};

Process::Process(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}
Process::Process(Process&& other) noexcept = default;
Process& Process::operator=(Process&& other) noexcept = default;
Process::~Process() = default;

bool Process::IsSupported() noexcept {
  return true;
}

IoResult<Process> Process::Spawn(const ProcessOptions& options) {
  if (options.executable.empty()) {
    return IoResult<Process>::Failure({IoErrorCode::NotFound, "Executable path must not be empty"});
  }

  SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
  HANDLE stdin_read = nullptr;
  HANDLE stdin_write = nullptr;
  HANDLE stdout_read = nullptr;
  HANDLE stdout_write = nullptr;
  HANDLE stderr_read = nullptr;
  HANDLE stderr_write = nullptr;
  HANDLE nul_handle = nullptr;

  auto cleanup = [&] {
    CloseHandleSafe(stdin_read);
    CloseHandleSafe(stdin_write);
    CloseHandleSafe(stdout_read);
    CloseHandleSafe(stdout_write);
    CloseHandleSafe(stderr_read);
    CloseHandleSafe(stderr_write);
    CloseHandleSafe(nul_handle);
  };

  if (options.stdin_mode == StdioMode::Pipe) {
    if (!::CreatePipe(&stdin_read, &stdin_write, &inheritable, 0) ||
        !::SetHandleInformation(stdin_write, HANDLE_FLAG_INHERIT, 0)) {
      const DWORD err = ::GetLastError();
      cleanup();
      return IoResult<Process>::Failure(Win32Error(err, "CreatePipe(stdin) failed"));
    }
  }
  if (options.stdout_mode == StdioMode::Pipe) {
    if (!::CreatePipe(&stdout_read, &stdout_write, &inheritable, 0) ||
        !::SetHandleInformation(stdout_read, HANDLE_FLAG_INHERIT, 0)) {
      const DWORD err = ::GetLastError();
      cleanup();
      return IoResult<Process>::Failure(Win32Error(err, "CreatePipe(stdout) failed"));
    }
  }
  if (options.stderr_mode == StdioMode::Pipe) {
    if (!::CreatePipe(&stderr_read, &stderr_write, &inheritable, 0) ||
        !::SetHandleInformation(stderr_read, HANDLE_FLAG_INHERIT, 0)) {
      const DWORD err = ::GetLastError();
      cleanup();
      return IoResult<Process>::Failure(Win32Error(err, "CreatePipe(stderr) failed"));
    }
  }
  if (options.stdin_mode == StdioMode::Null || options.stdout_mode == StdioMode::Null ||
      options.stderr_mode == StdioMode::Null) {
    nul_handle = ::CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               &inheritable, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (nul_handle == INVALID_HANDLE_VALUE) {
      nul_handle = nullptr;
      const DWORD err = ::GetLastError();
      cleanup();
      return IoResult<Process>::Failure(Win32Error(err, "CreateFileW(NUL) failed"));
    }
  }

  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof(STARTUPINFOEXW);
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  si.StartupInfo.hStdInput = options.stdin_mode == StdioMode::Pipe
                                 ? stdin_read
                                 : (options.stdin_mode == StdioMode::Null ? nul_handle : ::GetStdHandle(STD_INPUT_HANDLE));
  si.StartupInfo.hStdOutput = options.stdout_mode == StdioMode::Pipe
                                  ? stdout_write
                                  : (options.stdout_mode == StdioMode::Null ? nul_handle : ::GetStdHandle(STD_OUTPUT_HANDLE));
  si.StartupInfo.hStdError = options.stderr_mode == StdioMode::Pipe
                                 ? stderr_write
                                 : (options.stderr_mode == StdioMode::Null ? nul_handle : ::GetStdHandle(STD_ERROR_HANDLE));

  // Restrict inherited handles strictly to the stdio allowlist so child processes
  // cannot leak host pipes or lock unrelated files.
  std::vector<HANDLE> allowed_handles;
  auto push_unique = [&](HANDLE h) {
    if (h != nullptr && h != INVALID_HANDLE_VALUE &&
        std::find(allowed_handles.begin(), allowed_handles.end(), h) == allowed_handles.end()) {
      allowed_handles.push_back(h);
    }
  };
  push_unique(si.StartupInfo.hStdInput);
  push_unique(si.StartupInfo.hStdOutput);
  push_unique(si.StartupInfo.hStdError);

  std::vector<std::byte> attr_buffer;
  bool attr_initialized = false;
  if (!allowed_handles.empty()) {
    SIZE_T attr_size = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
    attr_buffer.resize(attr_size);
    si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buffer.data());
    if (::InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &attr_size) &&
        ::UpdateProcThreadAttribute(
            si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, allowed_handles.data(),
            allowed_handles.size() * sizeof(HANDLE), nullptr, nullptr
        )) {
      attr_initialized = true;
    }
  }

  std::wstring cmdline = QuoteWindowsArg(Utf8ToWide(options.executable));
  for (const std::string& arg : options.arguments) {
    cmdline.push_back(L' ');
    cmdline += QuoteWindowsArg(Utf8ToWide(arg));
  }

  std::wstring cwd_wide;
  const wchar_t* cwd_ptr = nullptr;
  if (options.working_directory) {
    cwd_wide = Utf8ToWide(*options.working_directory);
    cwd_ptr = cwd_wide.c_str();
  }

  std::wstring env_block;
  void* env_ptr = nullptr;
  if (options.clear_environment || !options.environment.empty()) {
    std::map<std::wstring, std::wstring> env_map;
    if (!options.clear_environment) {
      if (wchar_t* raw_env = ::GetEnvironmentStringsW()) {
        for (const wchar_t* p = raw_env; *p != L'\0'; p += std::wcslen(p) + 1) {
          const wchar_t* eq = std::wcschr(p, L'=');
          if (eq != nullptr && eq != p) {
            env_map[std::wstring(p, static_cast<std::size_t>(eq - p))] = std::wstring(eq + 1);
          }
        }
        ::FreeEnvironmentStringsW(raw_env);
      }
    }
    for (const auto& [k, v] : options.environment) {
      env_map[Utf8ToWide(k)] = Utf8ToWide(v);
    }
    for (const auto& [k, v] : env_map) {
      env_block += k;
      env_block.push_back(L'=');
      env_block += v;
      env_block.push_back(L'\0');
    }
    env_block.push_back(L'\0');
    env_ptr = env_block.data();
  }

  DWORD flags = CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT;
  if (attr_initialized) {
    flags |= EXTENDED_STARTUPINFO_PRESENT;
  }
  if (options.create_process_group) {
    flags |= CREATE_SUSPENDED;
  }

  PROCESS_INFORMATION pi{};
  const BOOL ok = ::CreateProcessW(
      nullptr, cmdline.data(), nullptr, nullptr, TRUE, flags, env_ptr, cwd_ptr, &si.StartupInfo, &pi
  );
  const DWORD create_err = ok ? ERROR_SUCCESS : ::GetLastError();

  if (attr_initialized) {
    ::DeleteProcThreadAttributeList(si.lpAttributeList);
  }
  CloseHandleSafe(stdin_read);
  CloseHandleSafe(stdout_write);
  CloseHandleSafe(stderr_write);
  CloseHandleSafe(nul_handle);

  if (!ok) {
    CloseHandleSafe(stdin_write);
    CloseHandleSafe(stdout_read);
    CloseHandleSafe(stderr_read);
    return IoResult<Process>::Failure(Win32Error(create_err, "CreateProcessW failed"));
  }

  HANDLE job = nullptr;
  if (options.create_process_group) {
    job = ::CreateJobObjectW(nullptr, nullptr);
    if (job != nullptr) {
      JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
      info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
      ::SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof(info));
      if (!::AssignProcessToJobObject(job, pi.hProcess)) {
        CloseHandleSafe(job);
      }
    }
    ::ResumeThread(pi.hThread);
  }
  ::CloseHandle(pi.hThread);

  auto impl = std::make_shared<Impl>();
  impl->process_handle = pi.hProcess;
  impl->job_handle = job;
  impl->pid = pi.dwProcessId;
  impl->kill_on_destroy = options.kill_on_destroy;
  impl->stdin_handle = stdin_write;
  impl->stdout_handle = stdout_read;
  impl->stderr_handle = stderr_read;
  return IoResult<Process>::Success(Process(std::move(impl)));
}

std::uint64_t Process::Pid() const noexcept {
  if (!impl_) {
    return 0;
  }
  std::lock_guard lock(impl_->mutex);
  return impl_->pid;
}

bool Process::IsRunning() const noexcept {
  if (!impl_) {
    return false;
  }
  std::lock_guard lock(impl_->mutex);
  if (impl_->exited || impl_->process_handle == nullptr) {
    return false;
  }
  return ::WaitForSingleObject(impl_->process_handle, 0) == WAIT_TIMEOUT;
}

IoResult<OutputStream> Process::TakeStdin() {
  if (!impl_) {
    return IoResult<OutputStream>::Failure({IoErrorCode::NotFound, "Process handle is empty"});
  }
  std::lock_guard lock(impl_->mutex);
  if (impl_->stdin_handle == nullptr) {
    return IoResult<OutputStream>::Failure({IoErrorCode::NotFound, "Process stdin pipe is unavailable"});
  }
  const HANDLE h = std::exchange(impl_->stdin_handle, nullptr);
  return IoResult<OutputStream>::Success(MakeHandleOutputStream(h));
}

IoResult<InputStream> Process::TakeStdout() {
  if (!impl_) {
    return IoResult<InputStream>::Failure({IoErrorCode::NotFound, "Process handle is empty"});
  }
  std::lock_guard lock(impl_->mutex);
  if (impl_->stdout_handle == nullptr) {
    return IoResult<InputStream>::Failure({IoErrorCode::NotFound, "Process stdout pipe is unavailable"});
  }
  const HANDLE h = std::exchange(impl_->stdout_handle, nullptr);
  auto shared = std::make_shared<SharedHandle>(h);
  impl_->stdout_pipe = shared;
  return IoResult<InputStream>::Success(MakeHandleInputStream(std::move(shared)));
}

IoResult<InputStream> Process::TakeStderr() {
  if (!impl_) {
    return IoResult<InputStream>::Failure({IoErrorCode::NotFound, "Process handle is empty"});
  }
  std::lock_guard lock(impl_->mutex);
  if (impl_->stderr_handle == nullptr) {
    return IoResult<InputStream>::Failure({IoErrorCode::NotFound, "Process stderr pipe is unavailable"});
  }
  const HANDLE h = std::exchange(impl_->stderr_handle, nullptr);
  auto shared = std::make_shared<SharedHandle>(h);
  impl_->stderr_pipe = shared;
  return IoResult<InputStream>::Success(MakeHandleInputStream(std::move(shared)));
}

void Process::CancelOutputPipes() noexcept {
  if (!impl_) {
    return;
  }
  std::shared_ptr<SharedHandle> out_pipe;
  std::shared_ptr<SharedHandle> err_pipe;
  {
    std::lock_guard lock(impl_->mutex);
    out_pipe = impl_->stdout_pipe.lock();
    err_pipe = impl_->stderr_pipe.lock();
  }
  if (out_pipe) {
    out_pipe->CancelRead();
  }
  if (err_pipe) {
    err_pipe->CancelRead();
  }
}

IoResult<ProcessExit> Process::Wait(std::chrono::milliseconds timeout) {
  if (!impl_) {
    return IoResult<ProcessExit>::Failure({IoErrorCode::Io, "Process handle is empty"});
  }
  HANDLE handle = nullptr;
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->exited) {
      return IoResult<ProcessExit>::Success(impl_->exit_status);
    }
    handle = impl_->process_handle;
  }
  if (handle == nullptr) {
    return IoResult<ProcessExit>::Failure({IoErrorCode::Io, "Invalid process handle"});
  }

  const DWORD wait_ms = timeout.count() < 0 ? INFINITE : static_cast<DWORD>(timeout.count());
  const DWORD res = ::WaitForSingleObject(handle, wait_ms);
  if (res == WAIT_TIMEOUT) {
    return IoResult<ProcessExit>::Failure({IoErrorCode::Timeout, "Process wait timed out"});
  }
  if (res != WAIT_OBJECT_0) {
    return IoResult<ProcessExit>::Failure(Win32Error(::GetLastError(), "WaitForSingleObject failed"));
  }
  DWORD code = 0;
  ::GetExitCodeProcess(handle, &code);
  std::lock_guard lock(impl_->mutex);
  impl_->exited = true;
  impl_->exit_status = ProcessExit{
      .exit_code = static_cast<std::int32_t>(code),
      .signal = std::nullopt,
      .terminated = impl_->terminated_by_caller,
  };
  return IoResult<ProcessExit>::Success(impl_->exit_status);
}

IoResult<void> Process::Terminate(bool kill_tree) {
  return ForceKill(kill_tree);
}

IoResult<void> Process::ForceKill(bool kill_tree) {
  if (!impl_) {
    return IoResult<void>::Failure({IoErrorCode::Io, "Process handle is empty"});
  }
  std::lock_guard lock(impl_->mutex);
  if (impl_->exited) {
    return IoResult<void>::Success();
  }
  impl_->terminated_by_caller = true;
  if (kill_tree && impl_->job_handle != nullptr) {
    if (!::TerminateJobObject(impl_->job_handle, 1)) {
      return IoResult<void>::Failure(Win32Error(::GetLastError(), "TerminateJobObject failed"));
    }
    return IoResult<void>::Success();
  }
  if (impl_->process_handle != nullptr && !::TerminateProcess(impl_->process_handle, 1)) {
    return IoResult<void>::Failure(Win32Error(::GetLastError(), "TerminateProcess failed"));
  }
  return IoResult<void>::Success();
}

} // namespace huxerui::process
