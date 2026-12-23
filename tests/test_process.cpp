#include <huxerui/process.h>

#include <array>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>

using namespace huxerui;
using namespace huxerui::process;

namespace {

int g_failures = 0;

void Expect(bool condition, const char* expr, int line) {
  if (!condition) {
    std::cerr << "FAIL [test_process.cpp:" << line << "]: " << expr << "\n";
    ++g_failures;
  }
}

#define EXPECT(cond) Expect((cond), #cond, __LINE__)

std::string ReadAll(InputStream& stream) {
  std::string out;
  std::array<std::byte, 4096> buf{};
  for (;;) {
    auto r = stream.Read(buf);
    if (!r.Succeeded() || r.Value() == 0) {
      break;
    }
    out.append(reinterpret_cast<const char*>(buf.data()), r.Value());
  }
  return out;
}

} // namespace

int main() {
  EXPECT(Process::IsSupported());

#if !defined(_WIN32)
  // 1. Spawn process with separated stdout & stderr and verify exit code.
  {
    auto spawned = Process::Spawn({
        .executable = "/bin/sh",
        .arguments = {"-c", "printf 'out_ok'; printf 'err_ok' >&2; exit 7"},
        .stdin_mode = StdioMode::Null,
        .stdout_mode = StdioMode::Pipe,
        .stderr_mode = StdioMode::Pipe,
    });
    EXPECT(spawned.Succeeded());
    if (spawned.Succeeded()) {
      Process proc = std::move(spawned).Value();
      EXPECT(proc.Pid() > 0);
      auto out_stream = proc.TakeStdout();
      auto err_stream = proc.TakeStderr();
      EXPECT(out_stream.Succeeded());
      EXPECT(err_stream.Succeeded());
      const std::string out_text = ReadAll(out_stream.Value());
      const std::string err_text = ReadAll(err_stream.Value());
      auto exit = proc.Wait(std::chrono::seconds{5});
      EXPECT(exit.Succeeded());
      EXPECT(out_text == "out_ok");
      EXPECT(err_text == "err_ok");
      if (exit.Succeeded()) {
        EXPECT(exit->exit_code == 7);
        EXPECT(!exit->terminated);
      }
    }
  }

  // 2. Verify stdin pipe round-trip (cat).
  {
    auto spawned = Process::Spawn({
        .executable = "/bin/cat",
        .stdin_mode = StdioMode::Pipe,
        .stdout_mode = StdioMode::Pipe,
        .stderr_mode = StdioMode::Null,
    });
    EXPECT(spawned.Succeeded());
    if (spawned.Succeeded()) {
      Process proc = std::move(spawned).Value();
      auto in_res = proc.TakeStdin();
      auto out_res = proc.TakeStdout();
      EXPECT(in_res.Succeeded() && out_res.Succeeded());
      const std::string msg = "hello-huxerui-process";
      auto wrote = in_res->Write(std::as_bytes(std::span<const char>(msg.data(), msg.size())));
      EXPECT(wrote.Succeeded());
      EXPECT(in_res->Close().Succeeded());
      const std::string echoed = ReadAll(out_res.Value());
      EXPECT(echoed == msg);
      auto exit = proc.Wait(std::chrono::seconds{5});
      EXPECT(exit.Succeeded() && exit->exit_code == 0);
    }
  }

  // 3. Verify timeout detection and process-group cascade kill.
  {
    auto spawned = Process::Spawn({
        .executable = "/bin/sh",
        .arguments = {"-c", "sleep 30 & wait"},
        .stdin_mode = StdioMode::Null,
        .stdout_mode = StdioMode::Null,
        .stderr_mode = StdioMode::Null,
        .create_process_group = true,
        .kill_on_destroy = true,
    });
    EXPECT(spawned.Succeeded());
    if (spawned.Succeeded()) {
      Process proc = std::move(spawned).Value();
      auto quick_wait = proc.Wait(std::chrono::milliseconds{40});
      EXPECT(!quick_wait.Succeeded() && quick_wait.Error().code == IoErrorCode::Timeout);
      EXPECT(proc.ForceKill(true).Succeeded());
      auto final_wait = proc.Wait(std::chrono::seconds{5});
      EXPECT(final_wait.Succeeded());
      if (final_wait.Succeeded()) {
        EXPECT(final_wait->terminated);
      }
    }
  }

  // 4. Verify non-existent executable returns NotFound error cleanly.
  {
    auto missing = Process::Spawn({.executable = "/nonexistent/huxerui_ide_missing_bin"});
    EXPECT(!missing.Succeeded());
    EXPECT(missing.Error().code == IoErrorCode::NotFound);
  }
#endif

  if (g_failures > 0) {
    std::cerr << g_failures << " failure(s) in test_process\n";
    return 1;
  }
  std::cout << "test_process PASSED\n";
  return 0;
}
