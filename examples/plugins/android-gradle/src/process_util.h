#pragma once

/// @file
/// @brief Self-contained cross-platform streaming subprocess utility for the Android Gradle plugin.
///
/// Uses Windows Job Objects (`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`) on Windows and process groups
/// (`setpgid` + `kill(-pid, ...)`) on POSIX so cancelling a Gradle build terminates the entire
/// child process tree cleanly within the PluginKit cancellation grace window.

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace android_gradle {

struct ProcessSpec {
  std::string executable;
  std::vector<std::string> arguments;
  std::string working_directory;
  std::map<std::string, std::string> env_overrides;
};

struct OutputChunk {
  std::string text;
  bool is_stderr = false;
};

struct CaptureResult {
  std::int32_t exit_code = -1;
  std::string stdout_text;
  std::string stderr_text;
  bool cancelled = false;
  std::string spawn_error;
};

inline std::optional<std::string> GetEnvString(const char* name) {
#if defined(_WIN32)
  const int wide_len = MultiByteToWideChar(CP_UTF8, 0, name, -1, nullptr, 0);
  if (wide_len <= 0) return std::nullopt;
  std::wstring wname(static_cast<std::size_t>(wide_len - 1), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, name, -1, wname.data(), wide_len);
  const DWORD needed = GetEnvironmentVariableW(wname.c_str(), nullptr, 0);
  if (needed == 0) return std::nullopt;
  std::wstring wval(needed, L'\0');
  const DWORD written = GetEnvironmentVariableW(wname.c_str(), wval.data(), needed);
  if (written == 0) return std::nullopt;
  wval.resize(written);
  const int utf8_len = WideCharToMultiByte(CP_UTF8, 0, wval.c_str(), static_cast<int>(wval.size()),
                                           nullptr, 0, nullptr, nullptr);
  if (utf8_len <= 0) return std::nullopt;
  std::string out(static_cast<std::size_t>(utf8_len), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wval.c_str(), static_cast<int>(wval.size()),
                      out.data(), utf8_len, nullptr, nullptr);
  return out;
#else
  if (const char* v = std::getenv(name); v && *v != '\0') {
    return std::string(v);
  }
  return std::nullopt;
#endif
}

inline std::optional<std::string> FindOnPath(std::string_view executable) {
  if (executable.empty()) return std::nullopt;
  std::error_code ec;
  const std::filesystem::path direct(executable);
  if (direct.has_parent_path()) {
    if (std::filesystem::is_regular_file(direct, ec)) {
      return direct.string();
    }
    return std::nullopt;
  }

  const auto path_env = GetEnvString("PATH");
  if (!path_env) return std::nullopt;

#if defined(_WIN32)
  constexpr char kSep = ';';
  const std::vector<std::string> exts = {"", ".exe", ".bat", ".cmd"};
#else
  constexpr char kSep = ':';
  const std::vector<std::string> exts = {""};
#endif

  std::size_t pos = 0;
  while (pos <= path_env->size()) {
    const std::size_t sep = path_env->find(kSep, pos);
    std::string_view dir = sep == std::string::npos
                               ? std::string_view(*path_env).substr(pos)
                               : std::string_view(*path_env).substr(pos, sep - pos);
    if (!dir.empty()) {
      for (const auto& ext : exts) {
        std::filesystem::path cand = std::filesystem::path(dir) / (std::string(executable) + ext);
        if (std::filesystem::is_regular_file(cand, ec)) {
#if !defined(_WIN32)
          if (::access(cand.c_str(), X_OK) != 0) continue;
#endif
          return cand.string();
        }
      }
    }
    if (sep == std::string::npos) break;
    pos = sep + 1;
  }
  return std::nullopt;
}

#if defined(_WIN32)

inline std::wstring Utf8ToWide(std::string_view text) {
  if (text.empty()) return {};
  const int len = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  if (len <= 0) return {};
  std::wstring out(static_cast<std::size_t>(len), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), len);
  return out;
}

inline std::string WideToUtf8(std::wstring_view text) {
  if (text.empty()) return {};
  const int len = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                      nullptr, 0, nullptr, nullptr);
  if (len <= 0) return {};
  std::string out(static_cast<std::size_t>(len), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), len, nullptr, nullptr);
  return out;
}

inline std::wstring QuoteWindowsArg(std::wstring_view arg) {
  if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) {
    return std::wstring(arg);
  }
  std::wstring out;
  out.push_back(L'"');
  for (std::size_t i = 0; i < arg.size(); ++i) {
    std::size_t backslashes = 0;
    while (i < arg.size() && arg[i] == L'\\') {
      ++backslashes;
      ++i;
    }
    if (i == arg.size()) {
      out.append(backslashes * 2, L'\\');
      break;
    }
    if (arg[i] == L'"') {
      out.append(backslashes * 2 + 1, L'\\');
      out.push_back(L'"');
    } else {
      out.append(backslashes, L'\\');
      out.push_back(arg[i]);
    }
  }
  out.push_back(L'"');
  return out;
}

inline bool EndsWithIgnoreCase(std::string_view value, std::string_view suffix) {
  if (value.size() < suffix.size()) return false;
  const std::size_t offset = value.size() - suffix.size();
  for (std::size_t i = 0; i < suffix.size(); ++i) {
    const unsigned char a = static_cast<unsigned char>(value[offset + i]);
    const unsigned char b = static_cast<unsigned char>(suffix[i]);
    if (std::tolower(a) != std::tolower(b)) return false;
  }
  return true;
}

inline std::vector<wchar_t> BuildWindowsEnvBlock(const std::map<std::string, std::string>& overrides) {
  struct CaseInsensitiveLess {
    bool operator()(const std::wstring& a, const std::wstring& b) const {
      return _wcsicmp(a.c_str(), b.c_str()) < 0;
    }
  };
  std::map<std::wstring, std::wstring, CaseInsensitiveLess> env;
  if (wchar_t* block = GetEnvironmentStringsW()) {
    for (const wchar_t* p = block; *p != L'\0';) {
      const std::wstring entry(p);
      p += entry.size() + 1;
      const std::size_t eq = entry.find(L'=');
      if (eq != std::wstring::npos && eq > 0) {
        env[entry.substr(0, eq)] = entry.substr(eq + 1);
      }
    }
    FreeEnvironmentStringsW(block);
  }
  for (const auto& [k, v] : overrides) {
    env[Utf8ToWide(k)] = Utf8ToWide(v);
  }
  std::vector<wchar_t> block;
  for (const auto& [k, v] : env) {
    block.insert(block.end(), k.begin(), k.end());
    block.push_back(L'=');
    block.insert(block.end(), v.begin(), v.end());
    block.push_back(L'\0');
  }
  block.push_back(L'\0');
  return block;
}

inline std::int32_t RunProcessBlocking(
    const ProcessSpec& spec,
    std::stop_token stop,
    const std::function<void(std::string_view, bool)>& on_chunk,
    std::string& spawn_error
) {
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;

  HANDLE out_read = nullptr, out_write = nullptr;
  HANDLE err_read = nullptr, err_write = nullptr;
  if (!CreatePipe(&out_read, &out_write, &sa, 0)) {
    spawn_error = "Failed to create stdout pipe";
    return -1;
  }
  if (!CreatePipe(&err_read, &err_write, &sa, 0)) {
    CloseHandle(out_read);
    CloseHandle(out_write);
    spawn_error = "Failed to create stderr pipe";
    return -1;
  }
  SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(err_read, HANDLE_FLAG_INHERIT, 0);

  std::wstring cmdline;
  const bool is_batch = EndsWithIgnoreCase(spec.executable, ".bat") || EndsWithIgnoreCase(spec.executable, ".cmd");
  if (is_batch) {
    cmdline = L"cmd.exe /d /c \"";
    cmdline += QuoteWindowsArg(Utf8ToWide(spec.executable));
    for (const auto& arg : spec.arguments) {
      cmdline.push_back(L' ');
      cmdline += QuoteWindowsArg(Utf8ToWide(arg));
    }
    cmdline.push_back(L'"');
  } else {
    cmdline = QuoteWindowsArg(Utf8ToWide(spec.executable));
    for (const auto& arg : spec.arguments) {
      cmdline.push_back(L' ');
      cmdline += QuoteWindowsArg(Utf8ToWide(arg));
    }
  }

  std::vector<wchar_t> env_block;
  void* env_ptr = nullptr;
  DWORD creation_flags = CREATE_NO_WINDOW;
  if (!spec.env_overrides.empty()) {
    env_block = BuildWindowsEnvBlock(spec.env_overrides);
    env_ptr = env_block.data();
    creation_flags |= CREATE_UNICODE_ENVIRONMENT;
  }

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  si.hStdOutput = out_write;
  si.hStdError = err_write;

  PROCESS_INFORMATION pi{};
  const std::wstring cwd = Utf8ToWide(spec.working_directory);
  const BOOL ok = CreateProcessW(
      nullptr,
      cmdline.data(),
      nullptr,
      nullptr,
      TRUE,
      creation_flags | CREATE_SUSPENDED,
      env_ptr,
      cwd.empty() ? nullptr : cwd.c_str(),
      &si,
      &pi
  );

  CloseHandle(out_write);
  CloseHandle(err_write);

  if (!ok) {
    const DWORD err = GetLastError();
    CloseHandle(out_read);
    CloseHandle(err_read);
    spawn_error = "CreateProcessW failed for '" + spec.executable + "' (Win32 error " + std::to_string(err) + ")";
    return -1;
  }

  // Bind process tree to a Job Object so cancelling terminates gradlew + java children cleanly.
  HANDLE job = CreateJobObjectW(nullptr, nullptr);
  if (job) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
    jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
    AssignProcessToJobObject(job, pi.hProcess);
  }
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);

  std::atomic<bool> stop_triggered{false};
  std::stop_callback stop_cb(stop, [&] {
    stop_triggered.store(true);
    if (job) {
      TerminateJobObject(job, 130);
    } else {
      TerminateProcess(pi.hProcess, 130);
    }
  });

  auto drain_pipe = [&](HANDLE pipe, bool is_err) {
    char buf[4096];
    DWORD bytes = 0;
    while (ReadFile(pipe, buf, sizeof(buf), &bytes, nullptr) && bytes > 0) {
      if (on_chunk) {
        on_chunk(std::string_view(buf, bytes), is_err);
      }
    }
  };

  std::thread t_out([&] { drain_pipe(out_read, false); });
  std::thread t_err([&] { drain_pipe(err_read, true); });

  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);

  if (job) {
    CloseHandle(job);
    job = nullptr;
  }
  CloseHandle(pi.hProcess);
  if (t_out.joinable()) t_out.join();
  if (t_err.joinable()) t_err.join();
  CloseHandle(out_read);
  CloseHandle(err_read);

  return stop_triggered.load() ? 130 : static_cast<std::int32_t>(code);
}

#else // POSIX

inline std::int32_t RunProcessBlocking(
    const ProcessSpec& spec,
    std::stop_token stop,
    const std::function<void(std::string_view, bool)>& on_chunk,
    std::string& spawn_error
) {
  int out_pipe[2]{-1, -1};
  int err_pipe[2]{-1, -1};
  if (::pipe(out_pipe) != 0 || ::pipe(err_pipe) != 0) {
    if (out_pipe[0] >= 0) { ::close(out_pipe[0]); ::close(out_pipe[1]); }
    if (err_pipe[0] >= 0) { ::close(err_pipe[0]); ::close(err_pipe[1]); }
    spawn_error = "Failed to create pipes";
    return -1;
  }

  std::vector<std::string> argv_storage;
  argv_storage.reserve(spec.arguments.size() + 1);
  argv_storage.push_back(spec.executable);
  for (const auto& a : spec.arguments) argv_storage.push_back(a);
  std::vector<char*> argv;
  argv.reserve(argv_storage.size() + 1);
  for (auto& a : argv_storage) argv.push_back(a.data());
  argv.push_back(nullptr);

  std::vector<std::string> env_storage;
  std::vector<char*> envp;
  if (!spec.env_overrides.empty()) {
    std::map<std::string, std::string> merged;
    if (environ) {
      for (char** p = environ; *p; ++p) {
        std::string_view entry(*p);
        const std::size_t eq = entry.find('=');
        if (eq != std::string_view::npos) {
          merged[std::string(entry.substr(0, eq))] = std::string(entry.substr(eq + 1));
        }
      }
    }
    for (const auto& [k, v] : spec.env_overrides) {
      merged[k] = v;
    }
    env_storage.reserve(merged.size());
    for (const auto& [k, v] : merged) {
      env_storage.push_back(k + "=" + v);
    }
    envp.reserve(env_storage.size() + 1);
    for (auto& s : env_storage) envp.push_back(s.data());
    envp.push_back(nullptr);
  }

  const pid_t pid = ::fork();
  if (pid < 0) {
    ::close(out_pipe[0]); ::close(out_pipe[1]);
    ::close(err_pipe[0]); ::close(err_pipe[1]);
    spawn_error = "fork() failed: " + std::string(std::strerror(errno));
    return -1;
  }
  if (pid == 0) {
    ::setpgid(0, 0);
    ::dup2(out_pipe[1], STDOUT_FILENO);
    ::dup2(err_pipe[1], STDERR_FILENO);
    ::close(out_pipe[0]); ::close(out_pipe[1]);
    ::close(err_pipe[0]); ::close(err_pipe[1]);
    if (!spec.working_directory.empty()) {
      (void)::chdir(spec.working_directory.c_str());
    }
    if (!envp.empty()) {
      for (const auto& [k, v] : spec.env_overrides) {
        ::setenv(k.c_str(), v.c_str(), 1);
      }
    }
    ::execvp(argv[0], argv.data());
    _exit(127);
  }

  ::close(out_pipe[1]);
  ::close(err_pipe[1]);

  std::atomic<bool> stop_triggered{false};
  std::stop_callback stop_cb(stop, [&] {
    stop_triggered.store(true);
    ::kill(-pid, SIGTERM);
  });

  auto drain_fd = [&](int fd, bool is_err) {
    char buf[4096];
    for (;;) {
      const ssize_t n = ::read(fd, buf, sizeof(buf));
      if (n > 0) {
        if (on_chunk) {
          on_chunk(std::string_view(buf, static_cast<std::size_t>(n)), is_err);
        }
      } else if (n < 0 && errno == EINTR) {
        continue;
      } else {
        break;
      }
    }
  };

  std::thread t_out([&] { drain_fd(out_pipe[0], false); });
  std::thread t_err([&] { drain_fd(err_pipe[0], true); });

  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  if (t_out.joinable()) t_out.join();
  if (t_err.joinable()) t_err.join();
  ::close(out_pipe[0]);
  ::close(err_pipe[0]);

  if (stop_triggered.load()) return 130;
  if (WIFEXITED(status)) return WEXITSTATUS(status);
  if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
  return 1;
}

#endif

inline CaptureResult RunProcessCapture(const ProcessSpec& spec, std::stop_token stop = {}) {
  CaptureResult res;
  std::mutex mu;
  res.exit_code = RunProcessBlocking(
      spec,
      stop,
      [&](std::string_view chunk, bool is_err) {
        std::lock_guard lock(mu);
        if (is_err) {
          res.stderr_text.append(chunk);
        } else {
          res.stdout_text.append(chunk);
        }
      },
      res.spawn_error
  );
  res.cancelled = stop.stop_requested();
  return res;
}

} // namespace android_gradle
