#include <huxerui/huxerui.h>
#include <huxerui/ide.h>
#include <huxerui/testing/ui_test.h>

#include "../src/core/runtime_internal.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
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

#define EXPECT(cond)                                                                           \
  do {                                                                                         \
    if (!(cond)) {                                                                             \
      std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "]: " #cond << "\n";            \
      ++g_failures;                                                                            \
    }                                                                                          \
  } while (false)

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

bool WaitForCondition(testing::UiTest& ui, const std::function<bool()>& pred, int max_iters = 120) {
  for (int i = 0; i < max_iters; ++i) {
    ui.Pump();
    if (pred()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return pred();
}

class CollectorOutputSink final : public sdk::OutputSink {
public:
  Task<void> OnOutputAsync(std::string text, bool is_stderr) override {
    if (is_stderr) {
      stderr_text += text;
    } else {
      stdout_text += text;
    }
    co_return;
  }

  Task<void> OnProgressAsync(sdk::ProgressUpdate) override { co_return; }

  Task<void> OnDiagnosticAsync(sdk::BuildDiagnostic diag) override {
    diagnostics.push_back(std::move(diag));
    co_return;
  }

  std::string stdout_text;
  std::string stderr_text;
  std::vector<sdk::BuildDiagnostic> diagnostics;
};

class MockProjectSystem final : public sdk::ProjectSystem {
public:
  MockProjectSystem(std::string sys_id, std::string marker_name, std::string proj_name, std::int32_t confidence,
      std::string compile_dir, std::size_t extra_targets = 0, std::vector<sdk::TargetDevice> mock_devices = {})
      : sys_id_(std::move(sys_id)),
        marker_name_(std::move(marker_name)),
        proj_name_(std::move(proj_name)),
        confidence_(confidence),
        compile_dir_(std::move(compile_dir)),
        extra_targets_(extra_targets),
        mock_devices_(std::move(mock_devices)) {
    if (mock_devices_.empty()) {
      mock_devices_ = {
          sdk::TargetDevice{.id = "host:local", .name = "Local Machine", .platform = "macos", .online = true},
          sdk::TargetDevice{.id = "android:dev1", .name = "Pixel Test", .platform = "android", .online = true},
      };
    }
  }

  Task<sdk::ProjectProbeResult> ProbeAsync(std::string directory_uri) override {
    const auto local = UriToLocalPath(directory_uri);
    if (!local) {
      co_return sdk::ProjectProbeResult{};
    }
    std::error_code ec;
    const std::filesystem::path marker = std::filesystem::path(*local) / marker_name_;
    if (!std::filesystem::is_regular_file(marker, ec)) {
      co_return sdk::ProjectProbeResult{};
    }
    co_return sdk::ProjectProbeResult{
        .detected = true,
        .project_name = proj_name_,
        .confidence = confidence_,
        .marker_uris = {LocalPathToUri(marker.string())},
    };
  }

  Task<ProjectSnapshot> SyncAsync(std::string directory_uri, std::optional<std::string> requested_variant_id,
      std::shared_ptr<sdk::OutputSink> output) override {
    const std::string variant = requested_variant_id.value_or("Debug");
    if (output) {
      co_await output->OnOutputAsync("Synced " + proj_name_ + " (" + variant + ")\n", false);
    }
    ProjectSnapshot snap;
    snap.system_id = sys_id_;
    snap.root_uri = NormalizeUri(directory_uri);
    snap.name = proj_name_;
    snap.variants = {
        sdk::BuildVariant{.id = "Debug", .name = "Debug", .target_platform = "macos"},
        sdk::BuildVariant{.id = "Release", .name = "Release", .target_platform = "macos"},
    };
    if (extra_targets_ > 0) {
      snap.variants.push_back(
          sdk::BuildVariant{.id = "RelWithDebInfo", .name = "RelWithDebInfo", .target_platform = "macos"});
      snap.variants.push_back(sdk::BuildVariant{.id = "MinSizeRel", .name = "MinSizeRel", .target_platform = "macos"});
    }
    snap.active_variant_id = variant;
    snap.modules = {
        sdk::ProjectModule{
            .id = sys_id_ + ":app",
            .name = proj_name_,
            .root_uri = snap.root_uri,
            .languages = {"cpp"},
        },
    };
    snap.tasks = {
        sdk::ProjectTask{
            .id = sys_id_ + ":build",
            .name = "Build " + proj_name_,
            .module_id = sys_id_ + ":app",
            .category = "build",
        },
        sdk::ProjectTask{
            .id = sys_id_ + ":test",
            .name = "Test " + proj_name_,
            .module_id = sys_id_ + ":app",
            .category = "test",
        },
        sdk::ProjectTask{
            .id = sys_id_ + ":package",
            .name = "Package " + proj_name_,
            .module_id = sys_id_ + ":app",
            .category = "package",
        },
        sdk::ProjectTask{
            .id = sys_id_ + ":clean",
            .name = "Clean " + proj_name_,
            .module_id = sys_id_ + ":app",
            .category = "clean",
        },
    };
    snap.run_targets = {
        sdk::RunTarget{
            .id = sys_id_ + ":run",
            .name = "Run " + proj_name_,
            .module_id = sys_id_ + ":app",
            .build_task_id = sys_id_ + ":build",
            .kind = "app",
            .supports_debug = true,
        },
    };
    if (extra_targets_ > 0) {
      snap.run_targets.push_back(sdk::RunTarget{
          .id = sys_id_ + ":svc",
          .name = "SpringBootApi",
          .module_id = sys_id_ + ":app",
          .build_task_id = sys_id_ + ":build",
          .kind = "service",
          .supports_debug = true,
      });
      snap.run_targets.push_back(sdk::RunTarget{
          .id = sys_id_ + ":suite",
          .name = "UnitSuite",
          .module_id = sys_id_ + ":app",
          .build_task_id = sys_id_ + ":build",
          .kind = "test",
          .supports_debug = true,
      });
    }
    for (std::size_t i = 0; i < extra_targets_; ++i) {
      const std::string suffix = (i < 10 ? "0" : "") + std::to_string(i);
      snap.run_targets.push_back(sdk::RunTarget{
          .id = sys_id_ + ":target_" + suffix,
          .name = "example_target_" + suffix,
          .module_id = sys_id_ + ":app",
          .build_task_id = sys_id_ + ":build",
          .kind = "app",
          .supports_debug = true,
      });
    }
    snap.language_envs = {
        sdk::LanguageWorkspaceEnv{
            .workspace_root_uri = snap.root_uri,
            .language_id = "cpp",
            .properties = {{"cpp.compile_commands_dir", compile_dir_}},
        },
    };
    co_return snap;
  }

  Task<sdk::Subscription<>> SubscribeEventsAsync(std::string directory_uri,
      std::shared_ptr<sdk::ProjectEventSink> sink) override {
    last_event_root_uri = std::move(directory_uri);
    event_sink = std::move(sink);
    ++subscribe_count;
#if !defined(HUXERUI_IDE_HAS_PLUGINKIT)
    co_return sdk::Subscription<>::Create([this] { ++subscription_closed_count; });
#else
    co_return sdk::Subscription<>{};
#endif
  }

  Task<std::int32_t> RunTaskAsync(std::string directory_uri, std::string task_id, std::optional<std::string>,
      std::shared_ptr<sdk::OutputSink> output) override {
    last_task_id = task_id;
    if (task_id.ends_with(":clean")) {
      if (output) {
        co_await output->OnOutputAsync("$ mock-clean " + task_id + "\n", false);
      }
      co_return 0;
    }
    if (!fail_build_task) {
      if (output) {
        co_await output->OnOutputAsync("$ mock-build-ok " + task_id + "\n", false);
      }
      co_return 0;
    }
    if (output) {
      co_await output->OnOutputAsync("$ mock-build " + task_id + "\n", false);
      co_await output->OnOutputAsync("\x1b[33msrc/demo.cpp:1:1: warning: unused value\x1b[0m\n", true);
      co_await output->OnOutputAsync("\x1b[31msrc/demo.cpp:2:5: error: expected ';'\x1b[0m\n", true);
      if (const auto local = UriToLocalPath(directory_uri)) {
        co_await output->OnDiagnosticAsync(sdk::BuildDiagnostic{
            .uri = LocalPathToUri((std::filesystem::path(*local) / "src" / "demo.cpp").string()),
            .line = 0,
            .column = 2,
            .severity = sdk::DiagnosticSeverity::Error,
            .message = "Structured diagnostic from plugin (no regex needed)",
            .display_location = "OrderService.java:1:3",
        });
      }
    }
    co_return 1;
  }

  Task<std::optional<sdk::LaunchPlan>> ResolveLaunchAsync(std::string, std::string,
      std::optional<std::string>) override {
    co_return sdk::LaunchPlan{.mode = sdk::LaunchMode::CustomRunner};
  }

  Task<std::int32_t> RunTargetAsync(std::string, std::string target_id, std::optional<std::string> device_id,
      sdk::RunTargetOptions, std::shared_ptr<sdk::OutputSink> output) override {
    last_run_config_id = target_id;
    last_device_id = device_id.value_or(std::string{});
    if (output) {
      co_await output->OnOutputAsync("$ mock-run " + target_id + "\n", false);
      for (int i = 0; i < 40; ++i) {
        co_await output->OnOutputAsync("run-output-line-" + std::to_string(i) + "\n", false);
      }
    }
    co_return 0;
  }

  Task<std::vector<sdk::TargetDevice>> ListDevicesAsync(std::string) override {
    ++list_devices_count;
    co_return mock_devices_;
  }

  bool fail_build_task = true;

  std::string last_task_id;
  std::string last_run_config_id;
  std::string last_device_id;
  std::string last_event_root_uri;
  std::shared_ptr<sdk::ProjectEventSink> event_sink;
  std::atomic<int> subscribe_count{0};
  std::atomic<int> subscription_closed_count{0};
  std::atomic<int> list_devices_count{0};

private:
  std::string sys_id_;
  std::string marker_name_;
  std::string proj_name_;
  std::int32_t confidence_;
  std::string compile_dir_;
  std::size_t extra_targets_ = 0;
  std::vector<sdk::TargetDevice> mock_devices_;
};

[[huxerui::composable]]
View ProjectTestHostApp() {
  return IdeWorkbench();
}

} // namespace

int main() {
  // Unit tests for ANSI stripping and Clang/GCC/MSVC/CMake diagnostic parsing.
  {
    EXPECT(StripAnsiSequences("\x1b[1;31merror:\x1b[0m boom") == "error: boom");

    const auto clang_line = ParseBuildLogLine(
        "\x1b[31msrc/main.cpp:42:10: error: use of undeclared identifier 'x'\x1b[0m", true, "/tmp/demo_proj");
    EXPECT(clang_line.severity == BuildLogSeverity::Error);
    EXPECT(clang_line.link.has_value());
    EXPECT(clang_line.link->line == 41U);
    EXPECT(clang_line.link->column == 9U);
    EXPECT(clang_line.link->uri.ends_with("/tmp/demo_proj/src/main.cpp"));

    const auto msvc_line = ParseBuildLogLine("src/app.cpp(15,3): warning C4100: unreferenced parameter", true,
        "/tmp/demo_proj");
    EXPECT(msvc_line.severity == BuildLogSeverity::Warning);
    EXPECT(msvc_line.link.has_value());
    EXPECT(msvc_line.link->line == 14U);
    EXPECT(msvc_line.link->column == 2U);

    const auto cmake_line = ParseBuildLogLine("CMake Error at CMakeLists.txt:12 (add_executable):", true,
        "/tmp/demo_proj");
    EXPECT(cmake_line.severity == BuildLogSeverity::Error);
    EXPECT(cmake_line.link.has_value());
    EXPECT(cmake_line.link->line == 11U);
    EXPECT(cmake_line.link->column == 0U);
    EXPECT(cmake_line.link->uri.ends_with("/tmp/demo_proj/CMakeLists.txt"));

    const auto cmd_line = ParseBuildLogLine("$ cmake --build build", false, "/tmp/demo_proj");
    EXPECT(cmd_line.severity == BuildLogSeverity::Command);
    EXPECT(!cmd_line.link.has_value());
  }

  // End-to-end streaming subprocess, cooperative Stop cancellation, and project Workbench UI flow.
  const auto temp_dir = std::filesystem::temp_directory_path() / "huxerui_ide_test_project_system";
  std::error_code ec;
  std::filesystem::remove_all(temp_dir, ec);
  const auto l1_dir = temp_dir / "plain_dir";
  const auto l2_dir = temp_dir / "project_dir";
  const auto store_dir = temp_dir / "store";
  WriteTextFile(l1_dir / "notes.txt", "plain directory without build markers\n");
  WriteTextFile(l2_dir / "HuxerUIProject.cmake", "# marker\n");
  WriteTextFile(l2_dir / "CMakeLists.txt", "project(DemoProj)\n");
  WriteTextFile(l2_dir / "src" / "demo.cpp", "int ok = 1;\nint bad = 2\n");

  std::shared_ptr<IdeRuntime> runtime;
  std::optional<TaskScope> app_scope;
  auto alpha = std::make_shared<MockProjectSystem>(
      "alpha", "HuxerUIProject.cmake", "AlphaApp", 95, "/tmp/cc_alpha", 0,
      std::vector<sdk::TargetDevice>{
          sdk::TargetDevice{.id = "host:local", .name = "Local Machine", .platform = "macos", .online = true},
          sdk::TargetDevice{.id = "android:dev1", .name = "Pixel Test", .platform = "android", .online = true},
      }
  );
  auto beta = std::make_shared<MockProjectSystem>(
      "beta", "CMakeLists.txt", "BetaCmake", 85, "/tmp/cc_beta", 24,
      std::vector<sdk::TargetDevice>{
          sdk::TargetDevice{.id = "host:beta_jvm", .name = "Local JVM", .platform = "macos", .online = true},
      }
  );
  std::atomic<int> env_callback_count{0};
  std::atomic<int> snap_callback_count{0};
  IdeSubscription env_sub;
  IdeSubscription snap_sub;

  const Application app{
      ProjectTestHostApp,
      AppOptions{
          .application_hooks = {
              Install({
                  .app_name = "ProjectTestIDE",
                  .url_scheme = "projtest",
                  .storage_directory_override = File(store_dir.string()),
                  .modules = {[&](IdeRuntime& rt) {
                    runtime = rt.shared_from_this();
                    rt.Projects()->RegisterSystem(
                        ProjectSystemDescriptor{
                            .system_id = "alpha",
                            .display_name = "Alpha",
                            .priority = 95,
                        },
                        alpha
                    );
                    rt.Projects()->RegisterSystem(
                        ProjectSystemDescriptor{
                            .system_id = "beta",
                            .display_name = "Beta",
                            .priority = 85,
                            .plugin_id = "acme.plugin",
                            .manifest_patterns = {"CMakeLists.txt", "cmake/*.cmake", "gradle/libs.versions.toml"},
                        },
                        beta
                    );
                    env_sub = rt.Projects()->SubscribeLanguageEnvsChanged(
                        [&](std::vector<sdk::LanguageWorkspaceEnv>) { ++env_callback_count; }
                    );
                    snap_sub = rt.Projects()->SubscribeSnapshotChanged(
                        [&](const ProjectServiceSnapshot&) { ++snap_callback_count; }
                    );
                  }},
              }),
              [&](ApplicationContext&) { app_scope = UseApplicationTaskScope(); },
          },
      },
  };

  testing::UiTestOptions opts{.viewport = {1280.0F, 820.0F}};
#if defined(HUXERUI_IDE_TEST_BUILTIN_RESOURCES)
  opts.resource_provider = std::make_shared<DirectoryPlatformResources>(HUXERUI_IDE_TEST_BUILTIN_RESOURCES);
#endif
  testing::UiTest ui(app, std::move(opts));
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.PumpAndSettle();

  EXPECT(runtime != nullptr);
  EXPECT(app_scope.has_value());

  // Verify streaming subprocess + instant cancellation via IdeProcessCancelToken.
  if (IsSubprocessSupported()) {
    std::atomic<bool> stream_done{false};
    auto sink = std::make_shared<CollectorOutputSink>();
    std::int32_t exit_code = -1;
    app_scope->Launch([&]() -> Task<void> {
#if defined(_WIN32)
      IdeProcessSpec spec{.executable = "cmd.exe", .arguments = {"/c", "echo stream-ok"}};
#else
      IdeProcessSpec spec{.executable = "/bin/sh", .arguments = {"-c", "echo stream-ok; echo err-line >&2"}};
#endif
      auto res = co_await RunProcessStreamingAsync(std::move(spec), sink);
      EXPECT(res.Succeeded());
      if (res.Succeeded()) {
        exit_code = res.Value();
      }
      stream_done = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return stream_done.load(); }));
    EXPECT(exit_code == 0);
    EXPECT(sink->stdout_text.find("stream-ok") != std::string::npos);

#if !defined(_WIN32)
    auto cancel_tok = std::make_shared<IdeProcessCancelToken>();
    std::atomic<bool> cancel_done{false};
    const auto t0 = std::chrono::steady_clock::now();
    app_scope->Launch([&]() -> Task<void> {
      IdeProcessSpec spec{.executable = "/bin/sh", .arguments = {"-c", "sleep 20"}};
      (void)co_await RunProcessStreamingAsync(std::move(spec), nullptr, cancel_tok);
      cancel_done = true;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    cancel_tok->Cancel();
    EXPECT(WaitForCondition(ui, [&] { return cancel_done.load(); }, 250));
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    EXPECT(elapsed_ms < 4000);
#endif
  }

  // Single-file and plain-directory workspaces keep the project toolbar strictly absent (0 dp).
  EXPECT(!ui.Find(testing::UiSelector::Key("titlebar-project-cluster")).Exists());
  EXPECT(!ui.Find(testing::UiSelector::Key("status-project-badge")).Exists());

  std::atomic<bool> l1_opened{false};
  app_scope->Launch([&]() -> Task<void> {
    auto res = co_await runtime->OpenLocalDirectoryAsync(l1_dir.string());
    EXPECT(res.Succeeded());
    l1_opened = true;
  });
  EXPECT(WaitForCondition(ui, [&] { return l1_opened.load(); }));
  ui.PumpAndSettle();
  EXPECT(runtime->Workspace()->Mode() == WorkspaceMode::Directory);
  EXPECT(!ui.Find(testing::UiSelector::Key("titlebar-project-cluster")).Exists());
  EXPECT(!ui.Find(testing::UiSelector::Key("status-project-badge")).Exists());
  // Without projects, Build menu has no visible items and no dynamic project task commands exist.
  {
    const auto ctx = runtime->Commands()->ContextSnapshot();
    EXPECT(!ctx.IsTruthy("hasProjects"));
    EXPECT(!ctx.IsTruthy("hasProjectCleanTask"));
    bool any_visible_build_item = false;
    for (const auto& item : runtime->Menus()->ItemsInMenu("build")) {
      if (item.when.empty() || ctx.EvaluateWhen(item.when)) {
        any_visible_build_item = true;
      }
    }
    EXPECT(!any_visible_build_item);
    EXPECT(!runtime->Commands()->Find("ide.project.task.alpha:test").has_value());
  }

  // Opening a directory with 2 coexisting project markers promotes the workspace to project mode.
  std::atomic<bool> l2_opened{false};
  app_scope->Launch([&]() -> Task<void> {
    auto res = co_await runtime->OpenLocalDirectoryAsync(l2_dir.string());
    EXPECT(res.Succeeded());
    l2_opened = true;
  });
  EXPECT(WaitForCondition(ui, [&] { return l2_opened.load(); }));
  ui.PumpAndSettle();

  EXPECT(runtime->Workspace()->Mode() == WorkspaceMode::Projects);
  const auto snap = runtime->Projects()->Snapshot();
  EXPECT(snap.projects.size() == 2U);
  EXPECT(snap.projects[0].system_id == "alpha");
  EXPECT(snap.projects[1].system_id == "beta");
  const std::string alpha_run_cid = ProjectManager::MakeRunConfigId(snap.project_keys[0], "alpha:run");
  EXPECT(snap.active_run_config_id == alpha_run_cid);
  EXPECT(snap.devices.size() == 2U);
  EXPECT(runtime->Projects()->AllLanguageEnvs().size() == 2U);
  EXPECT(env_callback_count.load() >= 1);
  EXPECT(snap_callback_count.load() >= 1);

  // Verify dynamic Build menu & Command Palette project task mirroring for active project `alpha`.
  {
    const auto ctx = runtime->Commands()->ContextSnapshot();
    EXPECT(ctx.IsTruthy("hasProjects"));
    EXPECT(ctx.IsTruthy("hasProjectCleanTask"));
    EXPECT(runtime->Commands()->Find("ide.project.task.alpha:build").has_value());
    EXPECT(runtime->Commands()->Find("ide.project.task.alpha:test").has_value());
    EXPECT(runtime->Commands()->Find("ide.project.task.alpha:package").has_value());
    EXPECT(runtime->Commands()->Find("ide.project.task.alpha:clean").has_value());

    const auto build_menu = runtime->Menus()->ItemsInMenu("build");
    auto has_menu_cmd = [&](std::string_view cmd) {
      return std::any_of(build_menu.begin(), build_menu.end(), [&](const MenuItemContribution& m) {
        return m.command_id == cmd && (m.when.empty() || ctx.EvaluateWhen(m.when));
      });
    };
    EXPECT(has_menu_cmd("ide.project.build"));
    EXPECT(has_menu_cmd("ide.project.clean"));
    EXPECT(has_menu_cmd("ide.project.sync"));
    EXPECT(has_menu_cmd("ide.project.task.alpha:test"));
    EXPECT(has_menu_cmd("ide.project.task.alpha:package"));
    // Primary build & clean tasks are not duplicated alongside Build Active Target / Clean Project.
    EXPECT(!has_menu_cmd("ide.project.task.alpha:build"));
    EXPECT(!has_menu_cmd("ide.project.task.alpha:clean"));
  }

  EXPECT(ui.Find(testing::UiSelector::Key("titlebar-project-cluster")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("titlebar-project-config")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("titlebar-project-build")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("titlebar-project-run")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("status-project-badge")).Exists());

  // Trigger Build -> opens ide.build panel, streams error/warning lines, and clicking error line jumps to file.
  ui.Find(testing::UiSelector::Key("titlebar-project-build")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    return runtime->Projects()->Snapshot().execution.status == ProjectExecutionStatus::Failed;
  }));
  ui.PumpAndSettle();
  EXPECT(alpha->last_task_id == "alpha:build");
  EXPECT(ui.Find(testing::UiSelector::Key("ide-build-panel")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("build-panel-tasks")).Exists());
  EXPECT(runtime->Projects()->Snapshot().execution.error_count == 2U);
  EXPECT(runtime->Projects()->Snapshot().execution.warning_count == 1U);
  EXPECT(ui.Find(testing::UiSelector::Text("2 err")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Text("1 warn")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Text("OrderService.java:1:3")).Exists());

  // Click the parsed diagnostic location pill to open `src/demo.cpp` at line 1, col 4 (0-based).
  ui.Find(testing::UiSelector::Text("src/demo.cpp:2:5")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    return runtime->Documents()->ActiveUri().ends_with("/src/demo.cpp");
  }));
  const auto demo_doc = runtime->Documents()->Find(runtime->Documents()->ActiveUri());
  EXPECT(demo_doc != nullptr);
  EXPECT(demo_doc->cursor.line == 1U);
  EXPECT(demo_doc->cursor.column == 4U);

  // Click the structured diagnostic pill emitted via OutputSink::OnDiagnosticAsync -> jumps to line 0, col 2.
  ui.Find(testing::UiSelector::Text("OrderService.java:1:3")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    const auto d = runtime->Documents()->Find(runtime->Documents()->ActiveUri());
    return d != nullptr && d->cursor.line == 0U && d->cursor.column == 2U;
  }));

  // Trigger Run on selected device and verify auto-scroll follows streaming output to the bottom line.
  alpha->fail_build_task = false;
  runtime->Projects()->SetActiveDevice("android:dev1");
  ui.Find(testing::UiSelector::Key("titlebar-project-run")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    return runtime->Projects()->Snapshot().execution.status == ProjectExecutionStatus::Succeeded;
  }));
  ui.PumpAndSettle();
  EXPECT(alpha->last_run_config_id == "alpha:run");
  EXPECT(alpha->last_device_id == "android:dev1");
  EXPECT(ui.Find(testing::UiSelector::Key("build-auto-follow")).Exists());
  EXPECT(WaitForCondition(ui, [&] { return ui.Find(testing::UiSelector::Text("run-output-line-39")).Exists(); }));

  // Custom BuildLogParser registered via RAII IdeSubscription parses custom tool lines into clickable links.
  {
    auto custom_parser = runtime->Projects()->RegisterLogParser(
        [&](std::string_view clean_line, bool, std::string_view) -> std::optional<BuildDiagnosticLink> {
          if (clean_line == "run-output-line-0") {
            return BuildDiagnosticLink{
                .uri = LocalPathToUri((l2_dir / "src" / "demo.cpp").string()),
                .line = 0,
                .column = 1,
                .severity = BuildLogSeverity::Warning,
                .display_location = "custom:demo.cpp:1:2",
            };
          }
          return std::nullopt;
        }
    );
    ui.Find(testing::UiSelector::Key("titlebar-project-run")).Tap();
    EXPECT(WaitForCondition(ui, [&] {
      const auto lines = runtime->Projects()->LogLines();
      for (const auto& ln : lines) {
        if (ln.link && ln.link->display_location == "custom:demo.cpp:1:2") {
          return true;
        }
      }
      return false;
    }));
    custom_parser.Reset();
  }

  // Run Configuration Popover: height-capped scrollable list, auto-search (>8 targets),
  //     inline 2-variant segmented toggle, drill-down Device & multi-variant sub-views, and Targets/Tasks tabs.
  ui.Find(testing::UiSelector::Key("titlebar-project-config")).Tap();
  ui.Pump(std::chrono::milliseconds{350});
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Key("run-config-popover")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("picker-search-field")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("picker-list")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("picker-list")).One().bounds.height <= 300.0F);
  // Active project `alpha` has 2 short variants -> inline segmented switch; Device uses drill-down row.
  EXPECT(ui.Find(testing::UiSelector::Key("run-config-variant-Release")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("run-config-open-devices")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("run-config-sync-btn")).Exists());

  // Drill into Target Device sub-view inside the same popover, select host device, and auto-return.
  ui.Find(testing::UiSelector::Key("run-config-open-devices")).Tap();
  ui.Pump();
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Key("run-config-back")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("run-config-refresh-devices")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("run-config-device-host:local")).Exists());
  ui.Find(testing::UiSelector::Key("run-config-device-host:local")).Tap();
  ui.Pump();
  ui.Pump();
  EXPECT(runtime->Projects()->Snapshot().active_device_id == "host:local");
  EXPECT(ui.Find(testing::UiSelector::Key("run-config-open-devices")).Exists());

  // Verify explicit RunTarget::kind badges ("service" / "test") render without name heuristics.
  const std::string beta_svc_cid = ProjectManager::MakeRunConfigId(snap.project_keys[1], "beta:svc");
  const std::string beta_suite_cid = ProjectManager::MakeRunConfigId(snap.project_keys[1], "beta:suite");
  const std::string beta_t22_cid = ProjectManager::MakeRunConfigId(snap.project_keys[1], "beta:target_22");
  const std::string beta_t19_cid = ProjectManager::MakeRunConfigId(snap.project_keys[1], "beta:target_19");
  EXPECT(ui.Find(testing::UiSelector::Key("rc-item-" + beta_svc_cid)).Exists());
  EXPECT(ui.Find(testing::UiSelector::Text("service")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("rc-item-" + beta_suite_cid)).Exists());
  EXPECT(ui.Find(testing::UiSelector::Text("test")).Exists());

  // Verify real mouse-wheel scrolling reaches targets far down the height-capped VirtualList.
  (void)ui.Find(testing::UiSelector::Key("picker-list"))
      .ScrollUntil(testing::UiSelector::Key("rc-item-" + beta_t22_cid));
  EXPECT(ui.Find(testing::UiSelector::Key("rc-item-" + beta_t22_cid)).Exists());

  // Filter for a target far down the list (`example_target_19`) in `beta` and select it.
  ui.Find(testing::UiSelector::Key("picker-search-field")).EnterText("target_19");
  ui.Pump();
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Key("rc-item-" + beta_t19_cid)).Exists());
  ui.Find(testing::UiSelector::Key("rc-item-" + beta_t19_cid)).Tap();
  ui.Pump(std::chrono::milliseconds{350});
  ui.Pump();
  EXPECT(runtime->Projects()->Snapshot().active_run_config_id == beta_t19_cid);
  EXPECT(!ui.Find(testing::UiSelector::Key("run-config-popover")).Exists());
  // Switching active project to `beta` swaps dynamic task commands and Build menu items cleanly.
  EXPECT(!runtime->Commands()->Find("ide.project.task.alpha:test").has_value());
  EXPECT(runtime->Commands()->Find("ide.project.task.beta:test").has_value());
  EXPECT(runtime->Commands()->Find("ide.project.task.beta:package").has_value());

  // Switching from `alpha` to `beta` automatically refreshed devices to `beta`'s device list (`host:beta_jvm`).
  EXPECT(WaitForCondition(ui, [&] {
    const auto s = runtime->Projects()->Snapshot();
    return s.devices.size() == 1U && s.devices[0].id == "host:beta_jvm" && s.active_device_id == "host:beta_jvm";
  }));

  // Re-open popover for `beta` (4 variants -> automatic drill-down Variant sub-view + Tasks tab).
  ui.Find(testing::UiSelector::Key("titlebar-project-config")).Tap();
  ui.Pump(std::chrono::milliseconds{350});
  ui.Pump();
  ui.Find(testing::UiSelector::Key("run-config-tab-tasks")).Tap();
  ui.Pump();
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Key("task-item-beta:build")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("run-config-open-variants")).Exists());
  ui.Find(testing::UiSelector::Key("run-config-open-variants")).Tap();
  ui.Pump();
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Key("run-config-variant-RelWithDebInfo")).Exists());
  ui.Find(testing::UiSelector::Key("run-config-variant-RelWithDebInfo")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    const auto s = runtime->Projects()->Snapshot();
    return s.active_variant_id == "RelWithDebInfo" && s.activity == ProjectActivity::Idle;
  }));
  // Returned cleanly to main view; Escape now dismisses the popover.
  ui.PressKey(Key::Escape);
  ui.Pump(std::chrono::milliseconds{350});
  ui.Pump();
  EXPECT(!ui.Find(testing::UiSelector::Key("run-config-popover")).Exists());

  // Switching active target back to `alpha` restores `alpha`'s own saved variant ("Debug") and refreshes devices.
  runtime->Projects()->SetActiveRunConfig(alpha_run_cid);
  EXPECT(runtime->Projects()->Snapshot().active_variant_id == "Debug");
  EXPECT(WaitForCondition(ui, [&] {
    const auto s = runtime->Projects()->Snapshot();
    return s.devices.size() == 2U && s.devices[0].id == "host:local";
  }));

  // ProjectEventSink live push (SubscribeEventsAsync) for device hot-plug & async invalidation.
  EXPECT(alpha->subscribe_count.load() == 1);
  EXPECT(beta->subscribe_count.load() == 1);
  EXPECT(alpha->event_sink != nullptr);
  {
    std::atomic<bool> pushed{false};
    app_scope->Launch([&]() -> Task<void> {
      co_await alpha->event_sink->OnDevicesChangedAsync(
          "alpha",
          {sdk::TargetDevice{.id = "android:hotplug", .name = "Pixel Hotplug", .platform = "android", .online = true}}
      );
      co_await alpha->event_sink->OnProjectInvalidatedAsync("alpha", alpha->last_event_root_uri);
      pushed = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return pushed.load(); }));
    const auto after_push = runtime->Projects()->Snapshot();
    EXPECT(after_push.devices.size() == 1U && after_push.devices[0].id == "android:hotplug");
    EXPECT(after_push.stale_project_keys.size() == 1U && after_push.stale_project_keys[0] == snap.project_keys[0]);
  }
  ui.Find(testing::UiSelector::Key("titlebar-project-sync")).Tap();
  EXPECT(WaitForCondition(ui, [&] { return runtime->Projects()->Snapshot().stale_project_keys.empty(); }));

  // Declarative per-project manifest matching (marker_uris + manifest_patterns) without cross-project bleed.
  // Ignored build artifact dir must NOT mark any project stale.
  ide::detail::ProjectInternal::HandleWorkspaceFileChange(
      *runtime->Projects(), LocalPathToUri((l2_dir / "build" / "cmake" / "gen.cmake").string())
  );
  EXPECT(runtime->Projects()->Snapshot().stale_project_keys.empty());

  // Editing beta's declared pattern (`gradle/libs.versions.toml`) marks ONLY beta stale (not alpha!).
  ide::detail::ProjectInternal::HandleWorkspaceFileChange(
      *runtime->Projects(), LocalPathToUri((l2_dir / "gradle" / "libs.versions.toml").string())
  );
  {
    const auto stale = runtime->Projects()->Snapshot().stale_project_keys;
    EXPECT(stale.size() == 1U && stale[0] == snap.project_keys[1]);
  }

  // Editing alpha's probed marker URI (`HuxerUIProject.cmake`) marks alpha stale even with empty manifest_patterns.
  ide::detail::ProjectInternal::HandleWorkspaceFileChange(
      *runtime->Projects(), LocalPathToUri((l2_dir / "HuxerUIProject.cmake").string())
  );
  EXPECT(runtime->Projects()->Snapshot().stale_project_keys.size() == 2U);

  // Sync clears stale markers; plugin unload removes beta and closes beta's event subscription cleanly.
  ui.Find(testing::UiSelector::Key("titlebar-project-sync")).Tap();
  EXPECT(WaitForCondition(ui, [&] { return runtime->Projects()->Snapshot().stale_project_keys.empty(); }));
  EXPECT(runtime->Projects()->UnregisterPlugin("acme.plugin") == 1U);
  EXPECT(runtime->Projects()->Snapshot().projects.size() == 1U);
#if !defined(HUXERUI_IDE_HAS_PLUGINKIT)
  EXPECT(beta->subscription_closed_count.load() == 1);
  EXPECT(alpha->subscription_closed_count.load() == 0);
#endif

  // With only 1 target remaining (<= 8), the search field stays compactly hidden.
  ui.Find(testing::UiSelector::Key("titlebar-project-config")).Tap();
  ui.Pump(std::chrono::milliseconds{350});
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Key("run-config-popover")).Exists());
  EXPECT(!ui.Find(testing::UiSelector::Key("picker-search-field")).Exists());
  ui.PressKey(Key::Escape);
  ui.Pump(std::chrono::milliseconds{350});
  ui.Pump();
  EXPECT(!ui.Find(testing::UiSelector::Key("run-config-popover")).Exists());

  // Execute generic `ide.project.clean` command -> runs active project's clean task cleanly.
  EXPECT(runtime->Commands()->Execute("ide.project.clean"));
  EXPECT(WaitForCondition(ui, [&] {
    const auto s = runtime->Projects()->Snapshot();
    return s.activity == ProjectActivity::Idle && s.execution.status == ProjectExecutionStatus::Succeeded &&
           alpha->last_task_id == "alpha:clean";
  }));

  // Resetting workspace clears dynamic task commands, resets contexts, and hides Build menu items.
  ide::detail::ProjectInternal::ResetForWorkspaceChange(*runtime->Projects());
  EXPECT(!runtime->Commands()->ContextSnapshot().IsTruthy("hasProjects"));
  EXPECT(!runtime->Commands()->ContextSnapshot().IsTruthy("hasProjectCleanTask"));
  EXPECT(!runtime->Commands()->Find("ide.project.task.alpha:test").has_value());
  snap_sub.Reset();
  const int snap_count_after_reset = snap_callback_count.load();
  ide::detail::ProjectInternal::ResetForWorkspaceChange(*runtime->Projects());
  EXPECT(snap_callback_count.load() == snap_count_after_reset);

  std::filesystem::remove_all(temp_dir, ec);

  if (g_failures > 0) {
    std::cerr << g_failures << " failure(s) in test_project_system\n";
    return 1;
  }
  std::cout << "test_project_system PASSED\n";
  return 0;
}
