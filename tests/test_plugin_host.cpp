#include <huxerui/huxerui.h>
#include <huxerui/ide.h>
#include <huxerui/testing/ui_test.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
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

bool WaitForCondition(testing::UiTest& ui, const std::function<bool()>& pred, int max_iters = 400) {
  for (int i = 0; i < max_iters; ++i) {
    ui.Pump();
    if (pred()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
  }
  return pred();
}

std::optional<std::string> ReadEnvVar(const char* name) {
  if (const char* v = std::getenv(name); v && *v != '\0') {
    return std::string(v);
  }
  return std::nullopt;
}

/// Minimal mock CMake system to verify L2 multi-project coexistence alongside an external Android Gradle plugin.
class MockCoexistingSystem final : public sdk::ProjectSystem {
public:
  Task<sdk::ProjectProbeResult> ProbeAsync(std::string directory_uri) override {
    const auto local = VfsRegistry::UriToLocalPath(directory_uri);
    if (!local || !std::filesystem::is_regular_file(std::filesystem::path(*local) / "CMakeLists.txt")) {
      co_return sdk::ProjectProbeResult{};
    }
    co_return sdk::ProjectProbeResult{
        .detected = true,
        .project_name = "CoexistNative",
        .confidence = 85,
        .marker_uris = {VfsRegistry::LocalPathToUri((std::filesystem::path(*local) / "CMakeLists.txt").string())},
    };
  }

  Task<ProjectSnapshot> SyncAsync(
      std::string directory_uri,
      std::optional<std::string>,
      std::shared_ptr<sdk::OutputSink>
  ) override {
    co_return ProjectSnapshot{
        .system_id = "mock-cmake",
        .root_uri = directory_uri,
        .name = "CoexistNative",
        .variants = {sdk::BuildVariant{.id = "Debug", .name = "Debug"}},
        .active_variant_id = "Debug",
        .tasks = {sdk::ProjectTask{.id = "cmake:build", .name = "Build Native", .category = "build"}},
    };
  }

  Task<sdk::Subscription<>> SubscribeEventsAsync(std::string, std::shared_ptr<sdk::ProjectEventSink>) override {
    co_return sdk::Subscription<>{};
  }

  Task<std::int32_t> RunTaskAsync(
      std::string, std::string, std::optional<std::string>, std::shared_ptr<sdk::OutputSink>
  ) override {
    co_return 0;
  }

  Task<std::int32_t> RunConfigurationAsync(
      std::string, std::string, std::optional<std::string>, std::shared_ptr<sdk::OutputSink>
  ) override {
    co_return 0;
  }

  Task<std::vector<sdk::TargetDevice>> ListDevicesAsync(std::string) override {
    co_return std::vector<sdk::TargetDevice>{};
  }

  Task<std::optional<sdk::DapLaunchSpec>> PrepareDebugAsync(
      std::string, std::string, std::optional<std::string>
  ) override {
    co_return std::nullopt;
  }
};

} // namespace

int main() {
  const auto unique_suffix =
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  const std::filesystem::path temp_root =
      std::filesystem::temp_directory_path() / ("huxerui_ide_plugin_test_" + unique_suffix);
  const std::filesystem::path storage_dir = temp_root / "storage";
  const std::filesystem::path plugin_profile_dir = temp_root / "plugins";
  std::filesystem::create_directories(storage_dir);
  std::filesystem::create_directories(plugin_profile_dir);

  std::optional<File> worker_override;
  if (auto env_worker = ReadEnvVar("HUXERUI_IDE_TEST_WORKER_EXE")) {
    worker_override = File(*env_worker);
  }
#if defined(HUXERUI_IDE_TEST_WORKER_PATH)
  if (!worker_override && std::filesystem::is_regular_file(HUXERUI_IDE_TEST_WORKER_PATH)) {
    worker_override = File(HUXERUI_IDE_TEST_WORKER_PATH);
  }
#endif

  std::shared_ptr<IdeRuntime> runtime;
  std::optional<TaskScope> app_scope;

  const Application app{
      []() -> View { return IdeWorkbench(); },
      AppOptions{
          .window = {.title = "PluginHostTest", .initial_size = {1280.0F, 820.0F}},
          .show_debug_overlay = false,
          .application_hooks = {
              Install(IdeOptions{
                  .app_name = "Nib",
                  .storage_directory_override = File(storage_dir.string()),
                  .plugin_directory_override = File(plugin_profile_dir.string()),
                  .plugin_worker_executable_override = worker_override,
                  .modules = {[&](IdeRuntime& rt) {
                    runtime = rt.shared_from_this();
                    rt.Projects()->RegisterSystem(
                        ProjectSystemDescriptor{
                            .system_id = "mock-cmake",
                            .display_name = "Mock CMake",
                            .priority = 70,
                        },
                        std::make_shared<MockCoexistingSystem>()
                    );
                  }},
              }),
              [&](ApplicationContext&) { app_scope = UseApplicationTaskScope(); },
          },
          .window_hooks = {InstallWindow()},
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
  EXPECT(runtime->Plugins() != nullptr);

  // Opening the Extensions panel must render cleanly in both PluginKit=ON and OFF builds.
  runtime->Workbench()->ShowPanel("ide.extensions", false);
  ui.PumpAndSettle();

#if !defined(HUXERUI_IDE_HAS_PLUGINKIT)
  EXPECT(!IdePluginManager::IsSupported());
  EXPECT(!runtime->Plugins()->Snapshot().supported);
  std::atomic<bool> inspect_done{false};
  std::optional<IoErrorCode> inspect_code;
  app_scope->Launch([&]() -> Task<void> {
    auto res = co_await runtime->Plugins()->InspectPackageAsync(temp_root.string());
    EXPECT(!res.Succeeded());
    if (!res.Succeeded()) {
      inspect_code = res.Error().code;
    }
    inspect_done = true;
  });
  EXPECT(WaitForCondition(ui, [&] { return inspect_done.load(); }));
  EXPECT(inspect_code.has_value() && *inspect_code == IoErrorCode::Unsupported);
#else
  EXPECT(IdePluginManager::IsSupported());
  EXPECT(WaitForCondition(ui, [&] { return runtime->Plugins()->Snapshot().ready; }));

  // If the Android Gradle plugin package path is supplied via env var, run full end-to-end verification
  // in both WorkerProcess (when hpk-worker is present) and InProcess modes.
  if (auto plugin_pkg_dir = ReadEnvVar("HUXERUI_IDE_TEST_ANDROID_PLUGIN_DIR")) {
    std::cout << "Running full PluginKit end-to-end test with package: " << *plugin_pkg_dir << "\n";

    // Create a realistic hybrid Android Gradle + CMake workspace to test L2 coexistence and streaming tasks.
    const std::filesystem::path ws_dir = temp_root / "hybrid_android_project";
    WriteTextFile(ws_dir / "CMakeLists.txt", "cmake_minimum_required(VERSION 3.24)\nproject(DemoNative)\n");
    WriteTextFile(ws_dir / "settings.gradle", "rootProject.name = \"DemoAndroidApp\"\ninclude(\":app\")\n");
    WriteTextFile(ws_dir / "build.gradle",
                  "plugins { id 'com.android.application' version '8.5.0' apply false }\n");
    WriteTextFile(ws_dir / "app" / "build.gradle",
                  "plugins { id 'com.android.application' }\n"
                  "android {\n"
                  "  namespace = 'com.example.demo'\n"
                  "  compileSdk = 35\n"
                  "  defaultConfig { applicationId = 'com.example.demo' }\n"
                  "}\n");
    WriteTextFile(ws_dir / "app" / "src" / "main" / "AndroidManifest.xml",
                  "<manifest xmlns:android=\"http://schemas.android.com/apk/res/android\">\n"
                  "  <application>\n"
                  "    <activity android:name=\".MainActivity\" android:exported=\"true\">\n"
                  "      <intent-filter>\n"
                  "        <action android:name=\"android.intent.action.MAIN\" />\n"
                  "        <category android:name=\"android.intent.category.LAUNCHER\" />\n"
                  "      </intent-filter>\n"
                  "    </activity>\n"
                  "  </application>\n"
                  "</manifest>\n");
    const std::filesystem::path main_java = ws_dir / "app" / "src" / "main" / "java" / "com" / "example" / "demo" / "MainActivity.java";
    WriteTextFile(main_java, "package com.example.demo;\npublic class MainActivity {}\n");
#if defined(_WIN32)
    WriteTextFile(ws_dir / "gradlew.bat",
                  "@echo off\r\n"
                  "echo Task %1 running\r\n"
                  "echo " + main_java.string() + ":2: warning: synthetic gradle warning\r\n"
                  "echo BUILD SUCCESSFUL in 1s\r\n"
                  "exit /b 0\r\n");
#else
    const auto gradlew = ws_dir / "gradlew";
    WriteTextFile(gradlew,
                  "#!/bin/sh\n"
                  "echo \"Task $1 running\"\n"
                  "echo \"" + main_java.string() + ":2: warning: synthetic gradle warning\"\n"
                  "echo \"BUILD SUCCESSFUL in 1s\"\n"
                  "exit 0\n");
    std::filesystem::permissions(gradlew, std::filesystem::perms::owner_all);
#endif

    auto run_mode_scenario = [&](PluginExecutionMode mode, const char* label) {
      std::cout << "  Testing mode: " << label << "\n";
      std::atomic<bool> done{false};
      app_scope->Launch([&]() -> Task<void> {
        auto inspected = co_await runtime->Plugins()->InspectPackageAsync(*plugin_pkg_dir);
        EXPECT(inspected.Succeeded());
        if (!inspected.Succeeded()) {
          std::cerr << "Inspect failed: " << inspected.Error().message << "\n";
          done = true;
          co_return;
        }
        EXPECT(inspected->plugin_id == "org.huxerui.ide.android-gradle");
        EXPECT(inspected->version == "0.1.0");
        EXPECT(inspected->icon_id == "smartphone");
        EXPECT(inspected->extensions.size() == 1U);
        EXPECT(inspected->setting_count == 4U);
        EXPECT(inspected->verified);

        auto installed = co_await runtime->Plugins()->InstallPackageAsync(inspected.Value(), mode);
        EXPECT(installed.Succeeded());
        if (!installed.Succeeded()) {
          std::cerr << "Install failed: " << installed.Error().message << "\n";
          done = true;
          co_return;
        }

        // Verify metadata icon_id and center extension:// detail tab + inline settings mount cleanly.
        const auto after_install = runtime->Plugins()->Snapshot();
        EXPECT(after_install.plugins.size() == 1U);
        if (!after_install.plugins.empty()) {
          EXPECT(after_install.plugins[0].icon_id == "smartphone");
        }
        runtime->OpenExtensionTab("org.huxerui.ide.android-gradle");
        EXPECT(runtime->Documents()->ActiveUri() == "extension://org.huxerui.ide.android-gradle");

        // Verify project system & settings were bridged automatically.
        const auto systems = runtime->Projects()->RegisteredSystems();
        bool found_gradle_sys = false;
        for (const auto& s : systems) {
          if (s.system_id == "android-gradle" && s.plugin_id == "org.huxerui.ide.android-gradle") {
            found_gradle_sys = true;
          }
        }
        EXPECT(found_gradle_sys);
        EXPECT(runtime->Settings()->FindDescriptor("plugin.org.huxerui.ide.android-gradle.gradle_args").has_value());
        EXPECT(runtime->Settings()->FindDescriptor("plugin.org.huxerui.ide.android-gradle.auto_poll_adb").has_value());

        // Disable ADB polling in this synthetic test so worker teardown stays instant and deterministic.
        EXPECT(runtime->Settings()->Set("plugin.org.huxerui.ide.android-gradle.auto_poll_adb", SettingValue{false}));

        // Open the hybrid Android + CMake directory and verify L2 coexistence!
        auto opened = co_await runtime->OpenLocalDirectoryAsync(ws_dir.string());
        EXPECT(opened.Succeeded());

        const auto proj_snap = runtime->Projects()->Snapshot();
        EXPECT(proj_snap.projects.size() == 2U);
        std::string gradle_key;
        const ProjectSnapshot* gradle_proj = nullptr;
        for (std::size_t i = 0; i < proj_snap.projects.size(); ++i) {
          if (proj_snap.projects[i].system_id == "android-gradle") {
            gradle_key = proj_snap.project_keys[i];
            gradle_proj = &proj_snap.projects[i];
          }
        }
        EXPECT(!gradle_key.empty());
        EXPECT(gradle_proj != nullptr);
        if (gradle_proj) {
          EXPECT(gradle_proj->name == "DemoAndroidApp");
          EXPECT(gradle_proj->modules.size() == 1U);
          EXPECT(gradle_proj->modules[0].id == ":app");
          EXPECT(gradle_proj->variants.size() == 2U);
          EXPECT(!gradle_proj->run_configs.empty());
          EXPECT(gradle_proj->run_configs[0].id == "android:run::app");
          EXPECT(!gradle_proj->language_envs.empty());
        }

        // Run a real Gradle task through PluginKit IPC and verify streaming output + structured diagnostic!
        auto task_res = co_await runtime->Projects()->RunTaskAsync(gradle_key, "gradle::app:assembleDebug");
        EXPECT(task_res.Succeeded());
        if (task_res.Succeeded()) {
          EXPECT(task_res.Value() == 0);
        }
        const auto logs = runtime->Projects()->LogLines();
        bool saw_stdout = false;
        bool saw_clickable_diag = false;
        for (const auto& ln : logs) {
          if (ln.text.find("BUILD SUCCESSFUL") != std::string::npos) saw_stdout = true;
          if (ln.link.has_value() && ln.link->uri.find("MainActivity.java") != std::string::npos && ln.link->line == 1U) {
            saw_clickable_diag = true;
          }
        }
        EXPECT(saw_stdout);
        EXPECT(saw_clickable_diag);

        // Disable plugin live -> project system removed immediately while CMake stays intact.
        auto disabled = co_await runtime->Plugins()->SetPluginEnabledAsync("org.huxerui.ide.android-gradle", false);
        EXPECT(disabled.Succeeded());
        EXPECT(runtime->Projects()->Snapshot().projects.size() == 1U);

        // Re-enable -> re-registered.
        auto reenabled = co_await runtime->Plugins()->SetPluginEnabledAsync("org.huxerui.ide.android-gradle", true);
        EXPECT(reenabled.Succeeded());

        // Uninstall cleanly -> zero plugins left and settings removed.
        auto uninstalled = co_await runtime->Plugins()->UninstallPackageAsync("org.huxerui.ide.android-gradle", true);
        EXPECT(uninstalled.Succeeded());
        (void)runtime->Documents()->Close("extension://org.huxerui.ide.android-gradle");
        EXPECT(runtime->Plugins()->Snapshot().plugins.empty());
        EXPECT(!runtime->Settings()->FindDescriptor("plugin.org.huxerui.ide.android-gradle.gradle_args").has_value());

        done = true;
      });
      EXPECT(WaitForCondition(ui, [&] { return done.load(); }, 1000));
    };

    if (runtime->Plugins()->Snapshot().worker_available) {
      run_mode_scenario(PluginExecutionMode::WorkerProcess, "WorkerProcess");
    }
    run_mode_scenario(PluginExecutionMode::InProcess, "InProcess");
  }

  // Always verify clean async shutdown before retiring UiTest TaskScope.
  std::atomic<bool> shutdown_done{false};
  app_scope->Launch([&]() -> Task<void> {
    co_await runtime->ShutdownAsync();
    shutdown_done = true;
  });
  EXPECT(WaitForCondition(ui, [&] { return shutdown_done.load(); }));
#endif

  std::error_code ec;
  std::filesystem::remove_all(temp_root, ec);

  if (g_failures > 0) {
    std::cerr << g_failures << " failure(s) in test_plugin_host\n";
    return 1;
  }
  std::cout << "test_plugin_host PASSED\n";
  return 0;
}
