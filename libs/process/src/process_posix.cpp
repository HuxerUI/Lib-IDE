#include <huxerui/process.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

extern char** environ;

namespace huxerui::process {
namespace {

IoError ErrnoError(int err, const std::string& context) {
  IoErrorCode code = IoErrorCode::Io;
  switch (err) {
    case ENOENT:
      code = IoErrorCode::NotFound;
      break;
    case EACCES:
    case EPERM:
      code = IoErrorCode::PermissionDenied;
      break;
    case ENOTDIR:
      code = IoErrorCode::NotDirectory;
      break;
    case EISDIR:
      code = IoErrorCode::IsDirectory;
      break;
    default:
      code = IoErrorCode::Io;
      break;
  }
  return {code, context + ": " + std::strerror(err)};
}

void CloseFd(int& fd) noexcept {
  if (fd >= 0) {
    ::close(fd);
    fd = -1;
  }
}

bool SetCloExec(int fd) noexcept {
  const int flags = ::fcntl(fd, F_GETFD);
  return flags >= 0 && ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == 0;
}

bool CreatePipeCloExec(int fds[2]) noexcept {
  if (::pipe(fds) != 0) {
    fds[0] = -1;
    fds[1] = -1;
    return false;
  }
  if (!SetCloExec(fds[0]) || !SetCloExec(fds[1])) {
    CloseFd(fds[0]);
    CloseFd(fds[1]);
    return false;
  }
  return true;
}

class SharedFd final {
public:
  explicit SharedFd(int fd) noexcept : fd_(fd) {}
  SharedFd(const SharedFd&) = delete;
  SharedFd& operator=(const SharedFd&) = delete;
  ~SharedFd() { Close(); }

  int Get() const noexcept {
    if (cancelled_.load(std::memory_order_acquire)) {
      return -1;
    }
    std::lock_guard lock(mutex_);
    return fd_;
  }

  bool IsCancelled() const noexcept {
    return cancelled_.load(std::memory_order_acquire);
  }

  void CancelRead() noexcept {
    cancelled_.store(true, std::memory_order_release);
  }

  void Close() noexcept {
    std::lock_guard lock(mutex_);
    CloseFd(fd_);
  }

private:
  mutable std::mutex mutex_;
  std::atomic<bool> cancelled_{false};
  int fd_ = -1;
};

InputStream MakeFdInputStream(std::shared_ptr<SharedFd> fd) {
  return InputStream::FromReader([fd = std::move(fd)](std::span<std::byte> buffer) -> IoResult<std::size_t> {
    for (;;) {
      const int handle = fd->Get();
      if (handle < 0) {
        return IoResult<std::size_t>::Success(0);
      }
      struct pollfd pfd{};
      pfd.fd = handle;
      pfd.events = POLLIN;
      const int ready = ::poll(&pfd, 1, 50);
      if (ready == 0) {
        if (fd->IsCancelled()) {
          fd->Close();
          return IoResult<std::size_t>::Success(0);
        }
        continue;
      }
      if (ready < 0) {
        if (errno == EINTR) {
          continue;
        }
        const int err = errno;
        fd->Close();
        return IoResult<std::size_t>::Failure(ErrnoError(err, "Failed to poll process pipe"));
      }
      const ssize_t n = ::read(handle, buffer.data(), buffer.size());
      if (n > 0) {
        return IoResult<std::size_t>::Success(static_cast<std::size_t>(n));
      }
      if (n == 0) {
        fd->Close();
        return IoResult<std::size_t>::Success(0);
      }
      if (errno == EINTR) {
        continue;
      }
      const int err = errno;
      fd->Close();
      return IoResult<std::size_t>::Failure(ErrnoError(err, "Failed to read process pipe"));
    }
  });
}

OutputStream MakeFdOutputStream(int raw_fd) {
  auto fd = std::make_shared<SharedFd>(raw_fd);
  return OutputStream::FromWriter(
      [fd](std::span<const std::byte> data) -> IoResult<void> {
        const int handle = fd->Get();
        if (handle < 0) {
          return IoResult<void>::Failure({IoErrorCode::Io, "Process stdin pipe is closed"});
        }
        std::size_t written = 0;
        while (written < data.size()) {
          const ssize_t n = ::write(handle, data.data() + written, data.size() - written);
          if (n > 0) {
            written += static_cast<std::size_t>(n);
            continue;
          }
          if (n < 0 && errno == EINTR) {
            continue;
          }
          const int err = errno;
          fd->Close();
          return IoResult<void>::Failure(ErrnoError(err, "Failed to write process stdin"));
        }
        return IoResult<void>::Success();
      },
      [fd]() -> IoResult<void> {
        fd->Close();
        return IoResult<void>::Success();
      },
      [fd]() noexcept { fd->Close(); }
  );
}

ProcessExit DecodeWaitStatus(int status, bool force_terminated) noexcept {
  ProcessExit exit;
  if (WIFEXITED(status)) {
    exit.exit_code = WEXITSTATUS(status);
    exit.terminated = force_terminated;
  } else if (WIFSIGNALED(status)) {
    const int sig = WTERMSIG(status);
    exit.signal = sig;
    exit.exit_code = 128 + sig;
    exit.terminated = true;
  }
  return exit;
}

} // namespace

struct Process::Impl final {
  std::mutex mutex;
  pid_t pid = -1;
  bool process_group = false;
  bool kill_on_destroy = false;
  bool exited = false;
  bool terminated_by_caller = false;
  ProcessExit exit_status;
  int stdin_fd = -1;
  int stdout_fd = -1;
  int stderr_fd = -1;
  std::weak_ptr<SharedFd> stdout_pipe;
  std::weak_ptr<SharedFd> stderr_pipe;

  ~Impl() {
    CloseFd(stdin_fd);
    CloseFd(stdout_fd);
    CloseFd(stderr_fd);
    if (kill_on_destroy && pid > 0 && !exited) {
      const pid_t target = process_group ? -pid : pid;
      ::kill(target, SIGKILL);
      int status = 0;
      (void)::waitpid(pid, &status, 0);
      exited = true;
    }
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

  int stdin_pipe[2] = {-1, -1};
  int stdout_pipe[2] = {-1, -1};
  int stderr_pipe[2] = {-1, -1};
  int exec_err_pipe[2] = {-1, -1};

  auto cleanup_pipes = [&] {
    CloseFd(stdin_pipe[0]);
    CloseFd(stdin_pipe[1]);
    CloseFd(stdout_pipe[0]);
    CloseFd(stdout_pipe[1]);
    CloseFd(stderr_pipe[0]);
    CloseFd(stderr_pipe[1]);
    CloseFd(exec_err_pipe[0]);
    CloseFd(exec_err_pipe[1]);
  };

  if (!CreatePipeCloExec(exec_err_pipe)) {
    const int err = errno;
    cleanup_pipes();
    return IoResult<Process>::Failure(ErrnoError(err, "Failed to create exec status pipe"));
  }
  if (options.stdin_mode == StdioMode::Pipe && !CreatePipeCloExec(stdin_pipe)) {
    const int err = errno;
    cleanup_pipes();
    return IoResult<Process>::Failure(ErrnoError(err, "Failed to create stdin pipe"));
  }
  if (options.stdout_mode == StdioMode::Pipe && !CreatePipeCloExec(stdout_pipe)) {
    const int err = errno;
    cleanup_pipes();
    return IoResult<Process>::Failure(ErrnoError(err, "Failed to create stdout pipe"));
  }
  if (options.stderr_mode == StdioMode::Pipe && !CreatePipeCloExec(stderr_pipe)) {
    const int err = errno;
    cleanup_pipes();
    return IoResult<Process>::Failure(ErrnoError(err, "Failed to create stderr pipe"));
  }

  // Build argv and envp before fork() to keep child strictly async-signal-safe.
  std::vector<std::string> argv_storage;
  argv_storage.reserve(options.arguments.size() + 1);
  argv_storage.push_back(options.executable);
  for (const std::string& arg : options.arguments) {
    argv_storage.push_back(arg);
  }
  std::vector<char*> argv;
  argv.reserve(argv_storage.size() + 1);
  for (std::string& arg : argv_storage) {
    argv.push_back(arg.data());
  }
  argv.push_back(nullptr);

  std::map<std::string, std::string> merged_env;
  if (!options.clear_environment && environ != nullptr) {
    for (char** entry = environ; *entry != nullptr; ++entry) {
      const char* eq = std::strchr(*entry, '=');
      if (eq != nullptr) {
        merged_env[std::string(*entry, static_cast<std::size_t>(eq - *entry))] = std::string(eq + 1);
      }
    }
  }
  for (const auto& [key, value] : options.environment) {
    merged_env[key] = value;
  }
  std::vector<std::string> env_storage;
  env_storage.reserve(merged_env.size());
  for (const auto& [key, value] : merged_env) {
    env_storage.push_back(key + "=" + value);
  }
  std::vector<char*> envp;
  envp.reserve(env_storage.size() + 1);
  for (std::string& entry : env_storage) {
    envp.push_back(entry.data());
  }
  envp.push_back(nullptr);

  const char* cwd_cstr = options.working_directory ? options.working_directory->c_str() : nullptr;

#if defined(__APPLE__)
  // Prevent SIGPIPE from killing the host process on broken pipes.
  std::signal(SIGPIPE, SIG_IGN);
#endif

  const pid_t child = ::fork();
  if (child < 0) {
    const int err = errno;
    cleanup_pipes();
    return IoResult<Process>::Failure(ErrnoError(err, "fork() failed"));
  }

  if (child == 0) {
    // Child process: only async-signal-safe operations below.
    auto report_err_and_exit = [&](int err_code) {
      const ssize_t ignored = ::write(exec_err_pipe[1], &err_code, sizeof(err_code));
      (void)ignored;
      ::_exit(127);
    };

    if (options.create_process_group) {
      (void)::setpgid(0, 0);
    }

    int dev_null = -1;
    if (options.stdin_mode == StdioMode::Null || options.stdout_mode == StdioMode::Null ||
        options.stderr_mode == StdioMode::Null) {
      dev_null = ::open("/dev/null", O_RDWR);
      if (dev_null < 0) {
        report_err_and_exit(errno);
      }
    }

    if (options.stdin_mode == StdioMode::Pipe) {
      if (::dup2(stdin_pipe[0], STDIN_FILENO) < 0) {
        report_err_and_exit(errno);
      }
    } else if (options.stdin_mode == StdioMode::Null) {
      if (::dup2(dev_null, STDIN_FILENO) < 0) {
        report_err_and_exit(errno);
      }
    }

    if (options.stdout_mode == StdioMode::Pipe) {
      if (::dup2(stdout_pipe[1], STDOUT_FILENO) < 0) {
        report_err_and_exit(errno);
      }
    } else if (options.stdout_mode == StdioMode::Null) {
      if (::dup2(dev_null, STDOUT_FILENO) < 0) {
        report_err_and_exit(errno);
      }
    }

    if (options.stderr_mode == StdioMode::Pipe) {
      if (::dup2(stderr_pipe[1], STDERR_FILENO) < 0) {
        report_err_and_exit(errno);
      }
    } else if (options.stderr_mode == StdioMode::Null) {
      if (::dup2(dev_null, STDERR_FILENO) < 0) {
        report_err_and_exit(errno);
      }
    }

    if (dev_null >= 0 && dev_null > STDERR_FILENO) {
      ::close(dev_null);
    }

    if (cwd_cstr != nullptr && ::chdir(cwd_cstr) != 0) {
      report_err_and_exit(errno);
    }

    // Apply requested environment before execvp (execvpe is unavailable on macOS).
    environ = envp.data();
    ::execvp(argv[0], argv.data());
    report_err_and_exit(errno);
  }

  // Parent process.
  CloseFd(exec_err_pipe[1]);
  CloseFd(stdin_pipe[0]);
  CloseFd(stdout_pipe[1]);
  CloseFd(stderr_pipe[1]);

  if (options.create_process_group) {
    // Also setpgid in parent to avoid race before child execs.
    (void)::setpgid(child, child);
  }

  // Check if child reported an exec error before FD_CLOEXEC closed exec_err_pipe[1].
  int child_errno = 0;
  ssize_t read_bytes = 0;
  do {
    read_bytes = ::read(exec_err_pipe[0], &child_errno, sizeof(child_errno));
  } while (read_bytes < 0 && errno == EINTR);
  CloseFd(exec_err_pipe[0]);

  if (read_bytes == static_cast<ssize_t>(sizeof(child_errno)) && child_errno != 0) {
    int status = 0;
    (void)::waitpid(child, &status, 0);
    CloseFd(stdin_pipe[1]);
    CloseFd(stdout_pipe[0]);
    CloseFd(stderr_pipe[0]);
    return IoResult<Process>::Failure(ErrnoError(child_errno, "Failed to spawn '" + options.executable + "'"));
  }

  auto impl = std::make_shared<Impl>();
  impl->pid = child;
  impl->process_group = options.create_process_group;
  impl->kill_on_destroy = options.kill_on_destroy;
  impl->stdin_fd = stdin_pipe[1];
  impl->stdout_fd = stdout_pipe[0];
  impl->stderr_fd = stderr_pipe[0];
  return IoResult<Process>::Success(Process(std::move(impl)));
}

std::uint64_t Process::Pid() const noexcept {
  if (!impl_) {
    return 0;
  }
  std::lock_guard lock(impl_->mutex);
  return impl_->pid > 0 ? static_cast<std::uint64_t>(impl_->pid) : 0;
}

bool Process::IsRunning() const noexcept {
  if (!impl_) {
    return false;
  }
  std::lock_guard lock(impl_->mutex);
  if (impl_->exited || impl_->pid <= 0) {
    return false;
  }
  int status = 0;
  const pid_t res = ::waitpid(impl_->pid, &status, WNOHANG);
  if (res == impl_->pid) {
    impl_->exited = true;
    impl_->exit_status = DecodeWaitStatus(status, impl_->terminated_by_caller);
    return false;
  }
  return res == 0;
}

IoResult<OutputStream> Process::TakeStdin() {
  if (!impl_) {
    return IoResult<OutputStream>::Failure({IoErrorCode::NotFound, "Process handle is empty"});
  }
  std::lock_guard lock(impl_->mutex);
  if (impl_->stdin_fd < 0) {
    return IoResult<OutputStream>::Failure({IoErrorCode::NotFound, "Process stdin pipe is unavailable"});
  }
  const int fd = std::exchange(impl_->stdin_fd, -1);
  return IoResult<OutputStream>::Success(MakeFdOutputStream(fd));
}

IoResult<InputStream> Process::TakeStdout() {
  if (!impl_) {
    return IoResult<InputStream>::Failure({IoErrorCode::NotFound, "Process handle is empty"});
  }
  std::lock_guard lock(impl_->mutex);
  if (impl_->stdout_fd < 0) {
    return IoResult<InputStream>::Failure({IoErrorCode::NotFound, "Process stdout pipe is unavailable"});
  }
  const int fd = std::exchange(impl_->stdout_fd, -1);
  auto shared = std::make_shared<SharedFd>(fd);
  impl_->stdout_pipe = shared;
  return IoResult<InputStream>::Success(MakeFdInputStream(std::move(shared)));
}

IoResult<InputStream> Process::TakeStderr() {
  if (!impl_) {
    return IoResult<InputStream>::Failure({IoErrorCode::NotFound, "Process handle is empty"});
  }
  std::lock_guard lock(impl_->mutex);
  if (impl_->stderr_fd < 0) {
    return IoResult<InputStream>::Failure({IoErrorCode::NotFound, "Process stderr pipe is unavailable"});
  }
  const int fd = std::exchange(impl_->stderr_fd, -1);
  auto shared = std::make_shared<SharedFd>(fd);
  impl_->stderr_pipe = shared;
  return IoResult<InputStream>::Success(MakeFdInputStream(std::move(shared)));
}

void Process::CancelOutputPipes() noexcept {
  if (!impl_) {
    return;
  }
  std::shared_ptr<SharedFd> out_pipe;
  std::shared_ptr<SharedFd> err_pipe;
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
  const auto deadline = timeout.count() >= 0
                            ? std::optional<std::chrono::steady_clock::time_point>{
                                  std::chrono::steady_clock::now() + timeout}
                            : std::nullopt;
  for (;;) {
    pid_t pid = -1;
    {
      std::lock_guard lock(impl_->mutex);
      if (impl_->exited) {
        return IoResult<ProcessExit>::Success(impl_->exit_status);
      }
      pid = impl_->pid;
    }
    if (pid <= 0) {
      return IoResult<ProcessExit>::Failure({IoErrorCode::Io, "Invalid process PID"});
    }

    int status = 0;
    const int wait_flags = deadline ? WNOHANG : 0;
    const pid_t res = ::waitpid(pid, &status, wait_flags);
    if (res == pid) {
      std::lock_guard lock(impl_->mutex);
      impl_->exited = true;
      impl_->exit_status = DecodeWaitStatus(status, impl_->terminated_by_caller);
      return IoResult<ProcessExit>::Success(impl_->exit_status);
    }
    if (res < 0) {
      if (errno == EINTR) {
        continue;
      }
      return IoResult<ProcessExit>::Failure(ErrnoError(errno, "waitpid() failed"));
    }
    if (deadline) {
      const auto now = std::chrono::steady_clock::now();
      if (now >= *deadline) {
        return IoResult<ProcessExit>::Failure({IoErrorCode::Timeout, "Process wait timed out"});
      }
      const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(*deadline - now);
      std::this_thread::sleep_for(std::min(remaining, std::chrono::milliseconds{5}));
    }
  }
}

IoResult<void> Process::Terminate(bool kill_tree) {
  if (!impl_) {
    return IoResult<void>::Failure({IoErrorCode::Io, "Process handle is empty"});
  }
  std::lock_guard lock(impl_->mutex);
  if (impl_->exited || impl_->pid <= 0) {
    return IoResult<void>::Success();
  }
  impl_->terminated_by_caller = true;
  const pid_t target = (kill_tree && impl_->process_group) ? -impl_->pid : impl_->pid;
  if (::kill(target, SIGTERM) != 0 && errno != ESRCH) {
    return IoResult<void>::Failure(ErrnoError(errno, "Failed to send SIGTERM"));
  }
  return IoResult<void>::Success();
}

IoResult<void> Process::ForceKill(bool kill_tree) {
  if (!impl_) {
    return IoResult<void>::Failure({IoErrorCode::Io, "Process handle is empty"});
  }
  std::lock_guard lock(impl_->mutex);
  if (impl_->exited || impl_->pid <= 0) {
    return IoResult<void>::Success();
  }
  impl_->terminated_by_caller = true;
  const pid_t target = (kill_tree && impl_->process_group) ? -impl_->pid : impl_->pid;
  if (::kill(target, SIGKILL) != 0 && errno != ESRCH) {
    return IoResult<void>::Failure(ErrnoError(errno, "Failed to send SIGKILL"));
  }
  return IoResult<void>::Success();
}

} // namespace huxerui::process
