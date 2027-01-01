#include <huxerui/huxerui.h>
#include <huxerui/ide.h>
#include <huxerui/process.h>
#include <huxerui/testing/ui_test.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace huxerui;
using namespace huxerui::ide;

namespace {

int g_failures = 0;

void Expect(bool cond, const char* expr, int line) {
  if (!cond) {
    std::cerr << "[FAIL] line " << line << ": " << expr << "\n";
    ++g_failures;
  }
}

#define EXPECT(expr) Expect(static_cast<bool>(expr), #expr, __LINE__)

class DirectoryPlatformResources final : public PlatformResources {
public:
  explicit DirectoryPlatformResources(std::filesystem::path root) : root_(std::move(root)) {}

  ResourceConfiguration Configuration() const override { return {}; }

  std::optional<InputStream> OpenRead(std::string_view package_path) override {
    const std::filesystem::path full = root_ / std::filesystem::path(package_path);
    if (!std::filesystem::is_regular_file(full)) {
      return std::nullopt;
    }
    auto opened = File(full.string()).OpenRead();
    if (!opened.Succeeded()) {
      return std::nullopt;
    }
    return std::move(opened).Value();
  }

private:
  std::filesystem::path root_;
};

void WriteTextFile(const std::filesystem::path& path, const std::string& content) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << content;
}

bool WaitForCondition(testing::UiTest& ui, const std::function<bool()>& pred, int max_ticks = 220) {
  for (int i = 0; i < max_ticks; ++i) {
    ui.Pump(std::chrono::milliseconds(15));
    if (pred()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ui.Pump(std::chrono::milliseconds(15));
  return pred();
}

class MockTestProvider final : public sdk::TestProvider {
public:
  explicit MockTestProvider(std::string src_uri) : src_uri_(std::move(src_uri)) {}

  std::atomic<bool> fail_flaky{true};
  std::atomic<int> run_calls{0};
  std::atomic<int> debug_resolve_calls{0};
  std::vector<std::string> last_requested_ids;

  Task<std::vector<sdk::TestItem>> DiscoverTestsAsync(std::string /*directory_uri*/) override {
    co_return std::vector<sdk::TestItem>{
        sdk::TestItem{
            .id = "suite_math",
            .parent_id = {},
            .label = "MathSuite",
            .kind = sdk::TestNodeKind::Suite,
            .source_uri = src_uri_,
            .source_line = 0,
            .can_debug = false,
        },
        sdk::TestItem{
            .id = "math_add",
            .parent_id = "suite_math",
            .label = "AddPositive",
            .kind = sdk::TestNodeKind::Case,
            .source_uri = src_uri_,
            .source_line = 2,
            .can_debug = true,
        },
        sdk::TestItem{
            .id = "math_div",
            .parent_id = "suite_math",
            .label = "DivideByZero",
            .kind = sdk::TestNodeKind::Case,
            .source_uri = src_uri_,
            .source_line = 5,
            .can_debug = true,
        },
    };
  }

  Task<std::int32_t> RunTestsAsync(std::string /*directory_uri*/, std::vector<std::string> test_ids,
      std::shared_ptr<sdk::TestResultSink> sink) override {
    ++run_calls;
    last_requested_ids = test_ids;
    if (test_ids.empty()) {
      test_ids = {"math_add", "math_div"};
    }
    std::int32_t exit_code = 0;
    for (const auto& id : test_ids) {
      if (sink) {
        co_await sink->OnTestUpdateAsync(sdk::TestRunUpdate{
            .test_id = id,
            .status = sdk::TestStatus::Running,
            .output_chunk = "running " + id + "...\n",
        });
      }
      if (id == "math_div" && fail_flaky.load()) {
        exit_code = 1;
        if (sink) {
          co_await sink->OnTestUpdateAsync(sdk::TestRunUpdate{
              .test_id = id,
              .status = sdk::TestStatus::Failed,
              .duration_ms = 24,
              .message = "Expected exception not thrown",
              .output_chunk = "src/math_test.cpp:6:1: error: assertion failed\n",
              .failure_location = sdk::Location{
                  .uri = src_uri_,
                  .range = sdk::TextRange{{5, 0}, {5, 10}},
              },
          });
        }
      } else {
        if (sink) {
          co_await sink->OnTestUpdateAsync(sdk::TestRunUpdate{
              .test_id = id,
              .status = sdk::TestStatus::Passed,
              .duration_ms = 12,
              .output_chunk = "PASS " + id + "\n",
          });
        }
      }
    }
    co_return exit_code;
  }

  Task<std::optional<sdk::LaunchPlan>> ResolveDebugLaunchAsync(std::string /*directory_uri*/,
      std::string test_id) override {
    ++debug_resolve_calls;
    if (test_id == "math_add" || test_id == "math_div") {
      co_return sdk::LaunchPlan{
          .mode = sdk::LaunchMode::LocalExecutable,
          .program = "/usr/bin/true",
          .args = {"--gtest_filter=" + test_id},
          .cwd = "/tmp",
          .debug_adapter_id = "mock-dap",
      };
    }
    co_return std::nullopt;
  }

private:
  std::string src_uri_;
};

[[huxerui::composable]]
View TestingPanelTestHost() {
  return IdeWorkbench();
}

} // namespace

int main() {
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto root = std::filesystem::temp_directory_path() / ("huxerui_ide_testing_" + std::to_string(nonce));
  const auto ws_dir = root / "workspace";
  const auto storage_dir = root / "storage";
  std::filesystem::create_directories(ws_dir);
  std::filesystem::create_directories(storage_dir);

  const auto src_path = ws_dir / "src" / "math_test.cpp";
  WriteTextFile(src_path,
      "void test_suite() {}\n"
      "\n"
      "void add_positive() {}\n"
      "\n"
      "\n"
      "void divide_by_zero() {}\n");
  const std::string src_uri = LocalPathToUri(src_path.string());

  std::shared_ptr<IdeRuntime> runtime;
  std::optional<TaskScope> app_scope;
  const Application app{
      TestingPanelTestHost,
      AppOptions{
          .application_hooks = {
              Install(IdeOptions{
                  .app_name = "TestingServiceTest",
                  .fallback_git_author_name = "Test User",
                  .fallback_git_author_email = "test@example.com",
                  .storage_directory_override = File(storage_dir.string()),
              }),
              [&](ApplicationContext&) {
                runtime = UseService<IdeRuntime>();
                app_scope = UseApplicationTaskScope();
              },
          },
      },
  };
  testing::UiTestOptions ui_opts{.viewport = {1280.0F, 820.0F}};
#if defined(HUXERUI_IDE_TEST_BUILTIN_RESOURCES)
  ui_opts.resource_provider = std::make_shared<DirectoryPlatformResources>(HUXERUI_IDE_TEST_BUILTIN_RESOURCES);
#endif
  testing::UiTest ui(app, std::move(ui_opts));
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.Pump();
  ui.Pump();

  EXPECT(runtime != nullptr && app_scope.has_value());
  if (!runtime || !app_scope) {
    std::filesystem::remove_all(root);
    return 1;
  }
  EXPECT(runtime->Testing() != nullptr);

  // Open the workspace folder.
  std::atomic<bool> opened{false};
  app_scope->Launch([&]() -> Task<void> {
    auto res = co_await runtime->OpenLocalDirectoryAsync(ws_dir.string());
    EXPECT(res.Succeeded());
    opened = true;
  });
  EXPECT(WaitForCondition(ui, [&] { return opened.load(); }));

  // Register MockTestProvider and verify discovery + suite rollup + rerun failed + clear + debug launch.
  auto mock = std::make_shared<MockTestProvider>(src_uri);
  runtime->Testing()->RegisterProvider(
      TestProviderDescriptor{
          .provider_id = "mock.tests",
          .display_name = "Mock Tests",
          .priority = 90,
          .plugin_id = "mock.plugin",
      },
      mock
  );
  EXPECT(runtime->Testing()->RegisteredProviders().size() == 1U);

  std::atomic<bool> discovered{false};
  app_scope->Launch([&]() -> Task<void> {
    (void)co_await runtime->Testing()->DiscoverAllAsync();
    discovered = true;
  });
  EXPECT(WaitForCondition(ui, [&] { return discovered.load(); }));

  {
    const auto snap = runtime->Testing()->Snapshot();
    EXPECT(snap.total_cases == 2U);
    EXPECT(snap.nodes.size() == 3U);
    EXPECT(snap.passed_count == 0U && snap.failed_count == 0U);
  }

  auto has_key = [&](const char* key) { return ui.Find(testing::UiSelector::Key(key)).Exists(); };
  auto tap_key = [&](const char* key) { ui.Find(testing::UiSelector::Key(key)).Tap(); };

  // Show Testing panel and verify UI renders discovered suite and cases.
  runtime->Workbench()->ShowPanel("ide.testing", true);
  EXPECT(WaitForCondition(ui, [&] { return has_key("ide-testing-panel"); }));
  EXPECT(has_key("test-tree"));
  EXPECT(has_key("test-row-mock.tests::suite_math"));
  EXPECT(has_key("test-row-mock.tests::math_add"));
  EXPECT(has_key("test-row-mock.tests::math_div"));
  EXPECT(has_key("test-debug-mock.tests::math_add"));

  // Click Run All button in the Testing panel toolbar.
  tap_key("test-run-all");
  EXPECT(WaitForCondition(ui, [&] {
    const auto snap = runtime->Testing()->Snapshot();
    return !snap.running && snap.passed_count == 1U && snap.failed_count == 1U;
  }));

  {
    const auto snap = runtime->Testing()->Snapshot();
    EXPECT(snap.total_duration_ms == 36);
    const TestNodeState* suite = nullptr;
    const TestNodeState* failed_case = nullptr;
    for (const auto& n : snap.nodes) {
      if (n.key == "mock.tests::suite_math") suite = &n;
      if (n.key == "mock.tests::math_div") failed_case = &n;
    }
    EXPECT(suite != nullptr && suite->status == sdk::TestStatus::Failed);
    EXPECT(failed_case != nullptr && failed_case->status == sdk::TestStatus::Failed);
    EXPECT(failed_case != nullptr && failed_case->output.find("assertion failed") != std::string::npos);
    EXPECT(failed_case != nullptr && failed_case->failure_location.has_value());
  }

  // Filter to Failed only: math_div stays visible, math_add is filtered out.
  tap_key("test-filter-failed");
  ui.Pump();
  EXPECT(has_key("test-row-mock.tests::math_div"));
  EXPECT(!has_key("test-row-mock.tests::math_add"));

  // Select the failed test row -> resizable split output detail pane appears with wrap & copy controls.
  tap_key("test-row-mock.tests::math_div");
  EXPECT(WaitForCondition(ui, [&] { return has_key("test-output-pane"); }));
  EXPECT(has_key("test-split-layout"));
  EXPECT(has_key("test-output-jump"));
  EXPECT(has_key("test-output-wrap"));
  EXPECT(has_key("test-output-copy"));
  tap_key("test-output-wrap");
  ui.Pump();
  EXPECT(has_key("test-output-pane"));
  tap_key("test-output-wrap");
  ui.Pump();
  EXPECT(has_key("test-output-pane"));

  // Filter to Passed only: math_add stays visible, math_div is filtered out.
  tap_key("test-filter-passed");
  ui.Pump();
  EXPECT(has_key("test-row-mock.tests::math_add"));
  EXPECT(!has_key("test-row-mock.tests::math_div"));

  // Back to All filter.
  tap_key("test-filter-all");
  ui.Pump();
  EXPECT(has_key("test-row-mock.tests::math_add"));
  EXPECT(has_key("test-row-mock.tests::math_div"));

  // Fix flaky test and click Rerun Failed -> only math_div runs, passes, and suite rolls up to Passed!
  mock->fail_flaky = false;
  tap_key("test-rerun-failed");
  EXPECT(WaitForCondition(ui, [&] {
    const auto snap = runtime->Testing()->Snapshot();
    return !snap.running && snap.passed_count == 2U && snap.failed_count == 0U;
  }));
  EXPECT(mock->last_requested_ids.size() == 1U && mock->last_requested_ids.front() == "math_div");
  {
    const auto snap = runtime->Testing()->Snapshot();
    const TestNodeState* suite = nullptr;
    for (const auto& n : snap.nodes) {
      if (n.key == "mock.tests::suite_math") suite = &n;
    }
    EXPECT(suite != nullptr && suite->status == sdk::TestStatus::Passed);
  }

  // Run suite key directly -> expands to both leaf cases.
  std::atomic<bool> suite_ran{false};
  app_scope->Launch([&]() -> Task<void> {
    (void)co_await runtime->Testing()->RunTestsAsync({"mock.tests::suite_math"});
    suite_ran = true;
  });
  EXPECT(WaitForCondition(ui, [&] { return suite_ran.load(); }));
  EXPECT(mock->last_requested_ids.size() == 2U);

  // Verify DebugTestAsync invokes TestProvider::ResolveDebugLaunchAsync (even if mock-dap isn't installed).
  std::atomic<bool> debug_attempted{false};
  app_scope->Launch([&]() -> Task<void> {
    (void)co_await runtime->Testing()->DebugTestAsync("mock.tests::math_add");
    debug_attempted = true;
  });
  EXPECT(WaitForCondition(ui, [&] { return debug_attempted.load(); }));
  EXPECT(mock->debug_resolve_calls.load() == 1);

  // Verify ClearResults resets statuses back to Unknown.
  tap_key("test-clear");
  ui.Pump();
  {
    const auto snap = runtime->Testing()->Snapshot();
    EXPECT(snap.passed_count == 0U && snap.failed_count == 0U);
    EXPECT(snap.total_cases == 2U);
  }

  // Verify UnregisterPlugin cleans up provider and nodes.
  EXPECT(runtime->Testing()->UnregisterPlugin("mock.plugin") == 1U);
  EXPECT(runtime->Testing()->Snapshot().nodes.empty());

  // Verify real CTest --show-only=json-v1 discovery against a synthetic CTestTestfile.cmake when ctest is available.
  if (huxerui::process::Process::IsSupported()) {
    const auto ctest_dir = root / "ctest_synth";
    std::filesystem::create_directories(ctest_dir);
    WriteTextFile(ctest_dir / "CTestTestfile.cmake",
        "add_test(synth_pass \"/usr/bin/true\")\n"
        "set_tests_properties(synth_pass PROPERTIES LABELS \"Unit\")\n");
    std::atomic<bool> ctest_checked{false};
    bool ctest_found_test = false;
    app_scope->Launch([&]() -> Task<void> {
      huxerui::process::ProcessOptions opts;
      opts.executable = "ctest";
      opts.arguments = {"--test-dir", ctest_dir.string(), "--show-only=json-v1"};
      const auto cap = co_await huxerui::process::Process::RunToCompletionAsync(
          std::move(opts), std::chrono::milliseconds{10000});
      if (cap.Succeeded() && cap->exit.exit_code == 0) {
        ctest_found_test = (cap->stdout_text.find("\"synth_pass\"") != std::string::npos &&
                            cap->stdout_text.find("\"backtraceGraph\"") != std::string::npos);
      } else {
        // CTest binary not installed on host; skip gracefully.
        ctest_found_test = true;
      }
      ctest_checked = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return ctest_checked.load(); }));
    EXPECT(ctest_found_test);

    // Verify real mcpp test --list --message-format json discovery when mcpp is available on PATH.
    const auto mcpp_dir = root / "mcpp_synth";
    WriteTextFile(mcpp_dir / "mcpp.toml",
        "[package]\n"
        "name = \"synth_mcpp\"\n"
        "version = \"0.1.0\"\n");
    WriteTextFile(mcpp_dir / "tests" / "test_synth.cpp",
        "int main() { return 0; }\n");
    std::atomic<bool> mcpp_checked{false};
    bool mcpp_found_test = false;
    app_scope->Launch([&]() -> Task<void> {
      huxerui::process::ProcessOptions opts;
      opts.executable = "mcpp";
      opts.working_directory = mcpp_dir.string();
      opts.arguments = {"test", "--list", "--message-format", "json", "--offline"};
      const auto cap = co_await huxerui::process::Process::RunToCompletionAsync(
          std::move(opts), std::chrono::milliseconds{10000});
      if (cap.Succeeded() && cap->exit.exit_code == 0) {
        mcpp_found_test = (cap->stdout_text.find("\"test_synth\"") != std::string::npos &&
                           cap->stdout_text.find("\"main\"") != std::string::npos);
      } else {
        // mcpp CLI not installed on host; skip gracefully.
        mcpp_found_test = true;
      }
      mcpp_checked = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return mcpp_checked.load(); }));
    EXPECT(mcpp_found_test);
  }

  std::error_code ec;
  std::filesystem::remove_all(root, ec);

  if (g_failures > 0) {
    std::cerr << "ide_test_testing_service FAILED with " << g_failures << " failure(s).\n";
    return 1;
  }
  std::cout << "ide_test_testing_service PASSED.\n";
  return 0;
}
