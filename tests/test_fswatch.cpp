#include <huxerui/fswatch.h>

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <vector>

using namespace huxerui;
using namespace huxerui::fswatch;

namespace {

int g_failures = 0;

void Expect(bool condition, const char* expr, int line) {
  if (!condition) {
    std::cerr << "FAIL [test_fswatch.cpp:" << line << "]: " << expr << "\n";
    ++g_failures;
  }
}

#define EXPECT(cond) Expect((cond), #cond, __LINE__)

} // namespace

int main() {
  // 1. Verify ignore-directory and targeted-allowlist matching rules.
  {
    WatchOptions opts;
    EXPECT(FileWatcher::ShouldWatchPath("src/main.cpp", opts));
    EXPECT(!FileWatcher::ShouldWatchPath(".git/objects/ab/1234", opts));
    EXPECT(!FileWatcher::ShouldWatchPath("build/CMakeFiles/foo.o", opts));
    EXPECT(!FileWatcher::ShouldWatchPath("node_modules/lodash/index.js", opts));

    // Explicit allowlist overrides ignored directories.
    EXPECT(FileWatcher::ShouldWatchPath(".git/HEAD", opts));
    EXPECT(FileWatcher::ShouldWatchPath(".git/refs/heads/main", opts));
    EXPECT(FileWatcher::ShouldWatchPath("build/compile_commands.json", opts));

    // Directory descent must enter ignored dirs that host allowlisted subpaths,
    // while skipping ignored dirs without allowlisted subpaths.
    EXPECT(FileWatcher::ShouldDescendDirectory(".git", opts));
    EXPECT(FileWatcher::ShouldDescendDirectory("build", opts));
    EXPECT(!FileWatcher::ShouldDescendDirectory("node_modules", opts));
    EXPECT(!FileWatcher::ShouldDescendDirectory("target", opts));
  }

  // 2. Verify live native FileWatcher receives debounced create/modify/remove events
  //    and filters ignored directories.
  EXPECT(FileWatcher::IsSupported());
  if (FileWatcher::IsSupported()) {
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path temp_dir =
        std::filesystem::temp_directory_path() / ("huxerui_ide_fswatch_test_" + std::to_string(nonce));
    std::filesystem::create_directories(temp_dir / "node_modules");

    std::mutex mutex;
    std::condition_variable cv;
    std::vector<WatchEvent> received;

    WatchOptions opts;
    opts.root_directory = temp_dir.string();
    opts.debounce_interval = std::chrono::milliseconds{60};

    auto started = FileWatcher::Start(opts, [&](std::vector<WatchEvent> batch) {
      {
        std::lock_guard lock(mutex);
        for (auto& ev : batch) {
          received.push_back(std::move(ev));
        }
      }
      cv.notify_all();
    });
    EXPECT(started.Succeeded());

    if (started.Succeeded()) {
      FileWatcher watcher = std::move(started).Value();
      EXPECT(watcher.IsRunning());

      // Ignored write should not trigger an event.
      {
        std::ofstream ignored_out(temp_dir / "node_modules" / "skip.js");
        ignored_out << "ignored";
      }
      // Watched file creation + modification burst.
      const std::filesystem::path watched_file = temp_dir / "hello.cpp";
      {
        std::ofstream out(watched_file);
        out << "int a = 1;\n";
      }
      {
        std::ofstream out(watched_file, std::ios::app);
        out << "int b = 2;\n";
      }

      std::unique_lock lock(mutex);
      const bool got_event = cv.wait_for(lock, std::chrono::seconds{3}, [&] {
        for (const auto& ev : received) {
          if (ev.path.find("hello.cpp") != std::string::npos) {
            return true;
          }
        }
        return false;
      });
      EXPECT(got_event);

      bool saw_ignored = false;
      for (const auto& ev : received) {
        if (ev.path.find("node_modules") != std::string::npos) {
          saw_ignored = true;
        }
      }
      EXPECT(!saw_ignored);

      watcher.Stop();
      EXPECT(!watcher.IsRunning());
    }

    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
  }

  if (g_failures > 0) {
    std::cerr << g_failures << " failure(s) in test_fswatch\n";
    return 1;
  }
  std::cout << "test_fswatch PASSED\n";
  return 0;
}
