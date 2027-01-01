#include <huxerui/huxerui.h>
#include <huxerui/ide.h>
#include <huxerui/testing/ui_test.h>

#include <atomic>
#include <chrono>
#include <cmath>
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
    const auto local = UriToLocalPath(directory_uri);
    if (!local || !std::filesystem::is_regular_file(std::filesystem::path(*local) / "CMakeLists.txt")) {
      co_return sdk::ProjectProbeResult{};
    }
    co_return sdk::ProjectProbeResult{
        .detected = true,
        .project_name = "CoexistNative",
        .confidence = 85,
        .marker_uris = {LocalPathToUri((std::filesystem::path(*local) / "CMakeLists.txt").string())},
    };
  }

  Task<ProjectSnapshot> SyncAsync(std::string directory_uri, std::optional<std::string>,
      std::shared_ptr<sdk::OutputSink>) override {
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

  Task<std::int32_t> RunTaskAsync(std::string, std::string, std::optional<std::string>,
      std::shared_ptr<sdk::OutputSink>) override {
    co_return 0;
  }

  Task<std::optional<sdk::LaunchPlan>> ResolveLaunchAsync(std::string, std::string,
      std::optional<std::string>) override {
    co_return std::nullopt;
  }

  Task<std::int32_t> RunTargetAsync(std::string, std::string, std::optional<std::string>,
      sdk::RunTargetOptions, std::shared_ptr<sdk::OutputSink>) override {
    co_return 0;
  }

  Task<std::vector<sdk::TargetDevice>> ListDevicesAsync(std::string) override {
    co_return std::vector<sdk::TargetDevice>{};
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
  const std::filesystem::path empty_bundled_dir = temp_root / "no_bundled_plugins";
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
                  .bundled_plugins_directory_override = File(empty_bundled_dir.string()),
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
  EXPECT(runtime->Plugins()->ExtensionPointNamespace() == "huxerui.ide");

  // Compile-time verification of unified sdk::ExtensionPointsFor<Prefix> static storage and formatting.
  using NibPts = sdk::ExtensionPointsFor<"nib">;
  using TrailingDotPts = sdk::ExtensionPointsFor<"acme.studio.">;
  static_assert(NibPts::ProjectSystems.id == "nib.project-systems");
  static_assert(NibPts::LanguageProviders.id == "nib.language-providers");
  static_assert(NibPts::LspServerProviders.id == "nib.lsp-server-providers");
  static_assert(NibPts::DebugProviders.id == "nib.debug-providers");
  static_assert(NibPts::TestProviders.id == "nib.test-providers");
  static_assert(NibPts::DocumentViewProviders.id == "nib.document-view-providers");
  static_assert(NibPts::ToolPanelProviders.id == "nib.tool-panel-providers");
  static_assert(NibPts::ProjectTemplateProviders.id == "nib.project-template-providers");
  static_assert(TrailingDotPts::ProjectSystems.id == "acme.studio.project-systems");
  static_assert(TrailingDotPts::ProjectTemplateProviders.id == "acme.studio.project-template-providers");
  static_assert(sdk::ProjectSystems.id == "huxerui.ide.project-systems");
  static_assert(sdk::ToolPanelProviders.id == "huxerui.ide.tool-panel-providers");
  static_assert(sdk::ProjectTemplateProviders.id == "huxerui.ide.project-template-providers");
  EXPECT(NibPts::ProjectSystems.id.data()[NibPts::ProjectSystems.id.size()] == '\0');

  // Opening the Extensions panel must render cleanly in both PluginKit=ON and OFF builds.
  runtime->Workbench()->ShowPanel("ide.extensions", false);
  ui.PumpAndSettle();

  // Regression: opening a normal-sized local file in the editor must not hold an OS write lock on Windows,
  // and external edits on disk must reload clean open documents while preserving dirty unsaved edits.
  {
    const std::filesystem::path lock_dir = temp_root / "lock_check";
    const std::filesystem::path open_manifest = lock_dir / "mcpp.toml";
    WriteTextFile(open_manifest, "[package]\nname = \"lock-check\"\nversion = \"0.1.0\"\n");
    const std::string open_uri = LocalPathToUri(open_manifest.string());
    std::atomic<bool> open_done{false};
    app_scope->Launch([&]() -> Task<void> {
      auto dir_res = co_await runtime->OpenLocalDirectoryAsync(lock_dir.string());
      EXPECT(dir_res.Succeeded());
      auto res = co_await runtime->Documents()->OpenUriAsync(open_uri);
      EXPECT(res.Succeeded());
      open_done = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return open_done.load(); }));
    ui.PumpAndSettle();

    // 1) External truncate + write must succeed while the file is open and mounted in CodeEditor.
    const std::string updated_v1 = "[package]\nname = \"lock-check\"\nversion = \"0.1.1\"\n";
    {
      std::ofstream ext_write(open_manifest, std::ios::binary | std::ios::trunc);
      EXPECT(ext_write.is_open());
      ext_write << updated_v1;
      ext_write.flush();
      EXPECT(ext_write.good());
    }

    // 2) Clean open document reloads cleanly (via workspace watcher or explicit ReloadFromDiskAsync)
    //    and stays non-dirty.
    std::atomic<bool> reload_done{false};
    app_scope->Launch([&]() -> Task<void> {
      auto r = co_await runtime->Documents()->ReloadFromDiskAsync(open_uri, false);
      EXPECT(r.Succeeded());
      reload_done = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return reload_done.load(); }));
    ui.PumpAndSettle();
    {
      const auto doc = runtime->Documents()->Find(open_uri);
      EXPECT(doc != nullptr);
      if (doc) {
        EXPECT(doc->text == updated_v1);
        EXPECT(!doc->IsDirty());
      }
    }

    // 3) Dirty open document must NOT be overwritten by external disk changes when force == false.
    const std::string unsaved_draft = "[package]\nname = \"unsaved-draft\"\nversion = \"0.1.1\"\n";
    EXPECT(runtime->Documents()->UpdateDocumentText(open_uri, unsaved_draft));
    WriteTextFile(open_manifest, "[package]\nname = \"external-v2\"\nversion = \"0.1.2\"\n");
    std::atomic<bool> dirty_check_done{false};
    app_scope->Launch([&]() -> Task<void> {
      auto r = co_await runtime->Documents()->ReloadFromDiskAsync(open_uri, false);
      EXPECT(r.Succeeded() && !r.Value());
      dirty_check_done = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return dirty_check_done.load(); }));
    ui.PumpAndSettle();
    {
      const auto doc = runtime->Documents()->Find(open_uri);
      EXPECT(doc != nullptr && doc->IsDirty() && doc->text == unsaved_draft);
    }

    (void)runtime->Documents()->Close(open_uri);
    ui.PumpAndSettle();
  }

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
    WriteTextFile(ws_dir / "build.gradle", "plugins { id 'com.android.application' version '8.5.0' apply false }\n");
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
          EXPECT(!gradle_proj->run_targets.empty());
          EXPECT(gradle_proj->run_targets[0].id == "android:run::app");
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

  // Optional mounted ToolPanelProvider verification (e.g. `nib.mcpp` panel with Lifecycle + 4 tabs).
  if (auto mcpp_pkg_dir = ReadEnvVar("HUXERUI_IDE_TEST_MCPP_PLUGIN_DIR")) {
    std::cout << "Running ToolPanelProvider UI test with package: " << *mcpp_pkg_dir << "\n";
    std::atomic<bool> installed_done{false};
    app_scope->Launch([&]() -> Task<void> {
      auto inspected = co_await runtime->Plugins()->InspectPackageAsync(*mcpp_pkg_dir);
      EXPECT(inspected.Succeeded());
      if (inspected.Succeeded()) {
        EXPECT(inspected->plugin_id == "nib.mcpp");
        EXPECT(inspected->icon.has_value());
        auto inst = co_await runtime->Plugins()->InstallPackageAsync(inspected.Value(), PluginExecutionMode::InProcess);
        EXPECT(inst.Succeeded());
      }
      installed_done = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return installed_done.load(); }, 1000));

    runtime->Workbench()->ShowPanel("nib.mcpp.panel", false);
    {
      const auto mcpp_panel = runtime->Panels()->Find("nib.mcpp.panel");
      EXPECT(mcpp_panel.has_value());
      if (mcpp_panel) {
        EXPECT(mcpp_panel->descriptor.icon.has_value());
        EXPECT(mcpp_panel->descriptor.title == "mcpp");
      }
      bool found_mcppls = false;
      for (const auto& sv : runtime->Languages()->Snapshot().servers) {
        if (sv.provider_id == "nib.lsp.mcppls") {
          found_mcppls = true;
          EXPECT(sv.available == FindExecutableOnPath("mcppls").has_value());
        }
      }
      EXPECT(found_mcppls);
    }
    EXPECT(WaitForCondition(ui, [&] {
      return ui.Find(testing::UiSelector::Key("mcpp-tab-0")).Exists() &&
             ui.Find(testing::UiSelector::Key("mcpp-tab-1")).Exists() &&
             ui.Find(testing::UiSelector::Key("mcpp-tab-2")).Exists();
    }));

    // Verify all 3 underline tabs sit on a single horizontal row without stacking or overflowing.
    {
      const auto t0 = ui.Find(testing::UiSelector::Key("mcpp-tab-0")).One().bounds;
      const auto t1 = ui.Find(testing::UiSelector::Key("mcpp-tab-1")).One().bounds;
      const auto t2 = ui.Find(testing::UiSelector::Key("mcpp-tab-2")).One().bounds;
      EXPECT(std::abs(t0.y - t1.y) < 1.0F);
      EXPECT(std::abs(t0.y - t2.y) < 1.0F);
      EXPECT(t0.x < t1.x && t1.x < t2.x);
      EXPECT(t0.width > 30.0F && t2.width > 30.0F);
    }

    // Wait for initial Lifecycle snapshot load to finish and switch across all 3 tabs.
    EXPECT(WaitForCondition(ui, [&] {
      return ui.Find(testing::UiSelector::Key("mcpp-tc-install-field")).Exists();
    }, 600));

    ui.Find(testing::UiSelector::Key("mcpp-tab-1")).Tap();
    EXPECT(WaitForCondition(ui, [&] {
      return ui.Find(testing::UiSelector::Key("mcpp-pkg-search")).Exists();
    }));

    ui.Find(testing::UiSelector::Key("mcpp-tab-2")).Tap();
    EXPECT(WaitForCondition(ui, [&] {
      return ui.Find(testing::UiSelector::Key("mcpp-keep-days")).Exists();
    }));

    ui.Find(testing::UiSelector::Key("mcpp-tab-0")).Tap();
    ui.PumpAndSettle();

    // If `mcpp` is available and a sample mcpp project dir is supplied, verify PrepareDebugAsync (`--print-launch`).
    if (const auto mcpp_proj_env = ReadEnvVar("HUXERUI_IDE_TEST_MCPP_PROJECT_DIR");
        mcpp_proj_env && FindExecutableOnPath("mcpp").has_value()) {
      std::atomic<bool> mcpp_dbg_done{false};
      app_scope->Launch([&]() -> Task<void> {
        auto opened = co_await runtime->OpenLocalDirectoryAsync(*mcpp_proj_env);
        EXPECT(opened.Succeeded());
        const auto ps = runtime->Projects()->Snapshot();
        std::string mcpp_cfg_id;
        for (const auto& rc : ps.run_configs) {
          if (const auto* tl = std::get_if<ProjectTargetLaunch>(&rc.launch);
              tl && tl->project_key.starts_with("mcpp|") && rc.supports_debug) {
            mcpp_cfg_id = rc.id;
            break;
          }
        }
        EXPECT(!mcpp_cfg_id.empty());
        if (!mcpp_cfg_id.empty()) {
          auto prep = co_await runtime->Projects()->PrepareDebugAsync(mcpp_cfg_id, std::nullopt);
          EXPECT(prep.Succeeded());
          if (prep.Succeeded()) {
            EXPECT(prep.Value().adapter_id == "lldb-dap");
            EXPECT(prep.Value().launch_arguments_json.find("\"program\"") != std::string::npos);
          }
        }
        mcpp_dbg_done = true;
      });
      EXPECT(WaitForCondition(ui, [&] { return mcpp_dbg_done.load(); }, 1200));
    }

    std::atomic<bool> cleanup_done{false};
    app_scope->Launch([&]() -> Task<void> {
      auto uninst = co_await runtime->Plugins()->UninstallPackageAsync("nib.mcpp", true);
      EXPECT(uninst.Succeeded());
      cleanup_done = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return cleanup_done.load(); }, 600));
  }

  // Optional nib.cpp plugin test: verify LspServerProvider (`clice`, `clangd`), zero-activation probe,
  // live clangd LSP activation via LspServerProvider, and lldb-dap DebugProvider resolution.
  if (const auto cpp_pkg_dir = ReadEnvVar("HUXERUI_IDE_TEST_CPP_PLUGIN_DIR")) {
    std::atomic<bool> cpp_install_done{false};
    app_scope->Launch([&]() -> Task<void> {
      auto inspected = co_await runtime->Plugins()->InspectPackageAsync(*cpp_pkg_dir);
      EXPECT(inspected.Succeeded());
      if (inspected.Succeeded()) {
        EXPECT(inspected->plugin_id == "nib.cpp");
        EXPECT(inspected->icon.has_value());
        auto inst = co_await runtime->Plugins()->InstallPackageAsync(inspected.Value(), PluginExecutionMode::InProcess);
        EXPECT(inst.Succeeded());
      }
      cpp_install_done = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return cpp_install_done.load(); }, 1000));

    bool found_clice = false;
    bool found_clangd = false;
    for (const auto& sv : runtime->Languages()->Snapshot().servers) {
      if (sv.provider_id == "nib.lsp.clice") {
        found_clice = true;
        EXPECT(sv.available == FindExecutableOnPath("clice").has_value());
      } else if (sv.provider_id == "nib.lsp.clangd") {
        found_clangd = true;
        EXPECT(sv.available == FindExecutableOnPath("clangd").has_value());
      }
    }
    EXPECT(found_clice && found_clangd);

    // If clangd is installed on this host, verify live end-to-end LSP launch via `LspServerProvider`!
    if (FindExecutableOnPath("clangd").has_value()) {
      const std::filesystem::path lsp_ws = temp_root / "cpp_lsp_ws";
      std::filesystem::create_directories(lsp_ws);
      const std::filesystem::path sample_cpp = lsp_ws / "sample.cpp";
      WriteTextFile(sample_cpp, "int add_numbers(int a, int b) { return a + b; }\n");

      runtime->Languages()->SetPrimaryOverride("cpp", "nib.lsp.clangd");
      std::atomic<bool> lsp_done{false};
      app_scope->Launch([&]() -> Task<void> {
        auto opened_ws = co_await runtime->OpenLocalDirectoryAsync(lsp_ws.string());
        EXPECT(opened_ws.Succeeded());
        const std::string file_uri = LocalPathToUri(sample_cpp.string());
        auto opened_doc = co_await runtime->Documents()->OpenUriAsync(file_uri);
        EXPECT(opened_doc.Succeeded());
        auto symbols = co_await runtime->Languages()->DocumentSymbolsAsync(file_uri);
        bool saw_add = false;
        for (const auto& sym : symbols) {
          if (sym.name.find("add_numbers") != std::string::npos) {
            saw_add = true;
            break;
          }
        }
        EXPECT(saw_add);
        (void)runtime->Documents()->Close(file_uri);
        lsp_done = true;
      });
      EXPECT(WaitForCondition(ui, [&] { return lsp_done.load(); }, 1200));
      runtime->Languages()->SetPrimaryOverride("cpp", "auto");
    }

    std::atomic<bool> cpp_cleanup_done{false};
    app_scope->Launch([&]() -> Task<void> {
      auto uninst = co_await runtime->Plugins()->UninstallPackageAsync("nib.cpp", true);
      EXPECT(uninst.Succeeded());
      cpp_cleanup_done = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return cpp_cleanup_done.load(); }, 600));
  }

  // Optional nib.huxerui plugin test: verify pure C++ modules HuxerUI project (`mcpp.toml` + `build.mcpp`)
  // detection without `HuxerUIProject.cmake`, and verify plain non-HuxerUI `mcpp.toml` is NOT false-matched.
  if (const auto hux_pkg_dir = ReadEnvVar("HUXERUI_IDE_TEST_HUXERUI_PLUGIN_DIR")) {
    const std::filesystem::path hux_mod_ws = temp_root / "huxerui_mcpp_mod_app";
    const std::filesystem::path plain_mcpp_ws = temp_root / "plain_mcpp_only";
    std::filesystem::create_directories(hux_mod_ws / "src");
    std::filesystem::create_directories(plain_mcpp_ws / "src");
    WriteTextFile(hux_mod_ws / "mcpp.toml",
        "[package]\nname = \"pure_mod_app\"\nversion = \"0.1.0\"\n\n[dependencies]\nhuxerui = \"0.5.0\"\n");
    WriteTextFile(hux_mod_ws / "build.mcpp",
        "import mcpp;\nimport huxerui.rules;\nint main() { return huxerui::rules::configure({}) ? 0 : 1; }\n");
    WriteTextFile(plain_mcpp_ws / "mcpp.toml", "[package]\nname = \"plain_cli\"\nversion = \"0.1.0\"\n");

    std::atomic<bool> hux_done{false};
    app_scope->Launch([&]() -> Task<void> {
      auto inspected = co_await runtime->Plugins()->InspectPackageAsync(*hux_pkg_dir);
      EXPECT(inspected.Succeeded());
      if (inspected.Succeeded()) {
        EXPECT(inspected->plugin_id == "nib.huxerui");
        auto inst = co_await runtime->Plugins()->InstallPackageAsync(inspected.Value(), PluginExecutionMode::InProcess);
        EXPECT(inst.Succeeded());

        auto open_mod = co_await runtime->OpenLocalDirectoryAsync(hux_mod_ws.string());
        EXPECT(open_mod.Succeeded());
        const auto ps1 = runtime->Projects()->Snapshot();
        EXPECT(ps1.projects.size() == 1U);
        if (!ps1.projects.empty()) {
          EXPECT(ps1.projects[0].system_id == "huxerui");
          EXPECT(ps1.projects[0].name == "pure_mod_app");
          EXPECT(!ps1.projects[0].run_targets.empty());
          EXPECT(ps1.projects[0].run_targets[0].id == "huxerui:run:app");
        }

        auto open_plain = co_await runtime->OpenLocalDirectoryAsync(plain_mcpp_ws.string());
        EXPECT(open_plain.Succeeded());
        const auto ps2 = runtime->Projects()->Snapshot();
        EXPECT(ps2.projects.empty());

        auto uninst = co_await runtime->Plugins()->UninstallPackageAsync("nib.huxerui", true);
        EXPECT(uninst.Succeeded());
      }
      hux_done = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return hux_done.load(); }, 1000));
  }

  // Always verify clean async shutdown before retiring UiTest TaskScope.
  std::atomic<bool> shutdown_done{false};
  app_scope->Launch([&]() -> Task<void> {
    co_await runtime->ShutdownAsync();
    shutdown_done = true;
  });
  EXPECT(WaitForCondition(ui, [&] { return shutdown_done.load(); }));

#if defined(HUXERUI_IDE_TEST_BUNDLED_PLUGINS_DIR)
  // Verify host-bundled plugins via Lib-PluginKit's native `SyncBundledPackages()` and `PluginOrigin::Bundled`
  // using the self-contained `test.bundled.mock` fixture:
  // 1) WorkerProcess session: auto-install, live project detection + streaming task, uninstall protection,
  //    disable, and same-version digest-change refresh preserving `enabled == false`.
  // 2) Default InProcess session: live activation, project detection, and task execution inside `UiTest`.
  {
    const std::filesystem::path bundled_src(HUXERUI_IDE_TEST_BUNDLED_PLUGINS_DIR);
    EXPECT(std::filesystem::is_directory(bundled_src));
    const std::filesystem::path bundled_copy = temp_root / "bundled_copy";
    std::filesystem::copy(bundled_src, bundled_copy, std::filesystem::copy_options::recursive);

    const std::filesystem::path b_storage = temp_root / "bundled_storage";
    const std::filesystem::path b_profile = temp_root / "bundled_profile";
    const std::filesystem::path b_ws = temp_root / "bundled_workspace";
    std::filesystem::create_directories(b_storage);
    std::filesystem::create_directories(b_profile);
    WriteTextFile(b_ws / "mock.proj", "name=Synthetic\n");

    const PluginExecutionMode exec_mode =
        worker_override ? PluginExecutionMode::WorkerProcess : PluginExecutionMode::InProcess;
    std::string initial_digest;

    // Session 1: auto-install bundled mock plugin, detect & run task, verify uninstall rejection, disable.
    {
      std::shared_ptr<IdeRuntime> rt1;
      std::optional<TaskScope> scope1;
      const Application app1{
          []() -> View { return IdeWorkbench(); },
          AppOptions{
              .window = {.title = "BundledSession1", .initial_size = {1280.0F, 820.0F}},
              .show_debug_overlay = false,
              .application_hooks = {
                  Install(IdeOptions{
                      .app_name = "TestIDE",
                      .storage_directory_override = File(b_storage.string()),
                      .plugin_directory_override = File(b_profile.string()),
                      .plugin_worker_executable_override = worker_override,
                      .bundled_plugins_directory_override = File(bundled_copy.string()),
                      .bundled_plugin_execution_mode = exec_mode,
                      .modules = {[&](IdeRuntime& rt) { rt1 = rt.shared_from_this(); }},
                  }),
                  [&](ApplicationContext&) { scope1 = UseApplicationTaskScope(); },
              },
          },
      };
      testing::UiTestOptions opts1{.viewport = {1280.0F, 820.0F}};
#if defined(HUXERUI_IDE_TEST_BUILTIN_RESOURCES)
      opts1.resource_provider = std::make_shared<DirectoryPlatformResources>(HUXERUI_IDE_TEST_BUILTIN_RESOURCES);
#endif
      testing::UiTest ui1(app1, std::move(opts1));
      ui1.UpdateWindowLifecycleState(WindowLifecycleState::Active);
      ui1.PumpAndSettle();

      EXPECT(WaitForCondition(ui1, [&] {
        const auto s = rt1->Plugins()->Snapshot();
        return s.ready && s.plugins.size() == 1U;
      }));

      const auto snap1 = rt1->Plugins()->Snapshot();
      EXPECT(snap1.plugins.size() == 1U);
      if (!snap1.plugins.empty()) {
        EXPECT(snap1.plugins[0].id == "test.bundled.mock");
        EXPECT(snap1.plugins[0].bundled);
        EXPECT(snap1.plugins[0].enabled);
        EXPECT(snap1.plugins[0].mode == exec_mode);
        EXPECT(snap1.plugins[0].icon.has_value());
        initial_digest = snap1.plugins[0].digest;
      }

      // Verify live localization of manifest name, description, and settings via `appearance.language`.
      EXPECT(rt1->Settings()->Set("appearance.language", std::string("en")));
      EXPECT(WaitForCondition(ui1, [&] {
        const auto s = rt1->Plugins()->Snapshot();
        return !s.plugins.empty() && s.plugins[0].display_name == "Bundled Mock";
      }));
      {
        const auto s_en = rt1->Plugins()->Snapshot();
        EXPECT(s_en.plugins[0].description == "Synthetic bundled project system fixture for Lib-IDE plugin host tests.");
        const auto label_en = rt1->Settings()->FindDescriptor("plugin.test.bundled.mock.label");
        EXPECT(label_en.has_value() && label_en->title == "Project Label");
        const auto panel_en = rt1->Panels()->Find("test.bundled.mock.panel");
        EXPECT(panel_en.has_value() && panel_en->descriptor.icon.has_value() &&
               panel_en->descriptor.title == "Bundled Mock");
        // Verify LspServerProvider zero-activation availability probe reports unavailable for missing binary.
        bool found_mock_lsp = false;
        for (const auto& sv : rt1->Languages()->Snapshot().servers) {
          if (sv.provider_id == "test.mock.lsp") {
            found_mock_lsp = true;
            EXPECT(!sv.available);
          }
        }
        EXPECT(found_mock_lsp);
      }

      EXPECT(rt1->Settings()->Set("appearance.language", std::string("zh-Hans")));
      EXPECT(WaitForCondition(ui1, [&] {
        const auto s = rt1->Plugins()->Snapshot();
        const auto p = rt1->Panels()->Find("test.bundled.mock.panel");
        return !s.plugins.empty() &&
               s.plugins[0].display_name == "\xE5\x86\x85\xE7\xBD\xAE\xE6\xA8\xA1\xE6\x8B\x9F\xE6\x8F\x92\xE4\xBB\xB6" &&
               p.has_value() &&
               p->descriptor.title == "\xE5\x86\x85\xE7\xBD\xAE\xE6\xA8\xA1\xE6\x8B\x9F\xE6\x8F\x92\xE4\xBB\xB6";
      }));
      {
        const auto label_zh = rt1->Settings()->FindDescriptor("plugin.test.bundled.mock.label");
        EXPECT(label_zh.has_value() && label_zh->title == "\xE5\xB7\xA5\xE7\xA8\x8B\xE6\xA0\x87\xE7\xAD\xBE");
        const auto panel_zh = rt1->Panels()->Find("test.bundled.mock.panel");
        EXPECT(panel_zh.has_value() && panel_zh->descriptor.icon.has_value());
      }

      // Verify Extensions panel + Built-in detail tab render cleanly without crash.
      rt1->Workbench()->ShowPanel("ide.extensions", false);
      rt1->OpenExtensionTab("test.bundled.mock");
      ui1.PumpAndSettle();
      EXPECT(rt1->Documents()->ActiveUri() == "extension://test.bundled.mock");

      // Verify manifest setting bridged cleanly.
      EXPECT(rt1->Settings()->FindDescriptor("plugin.test.bundled.mock.label").has_value());

      std::atomic<bool> s1_done{false};
      scope1->Launch([&]() -> Task<void> {
        auto opened = co_await rt1->OpenLocalDirectoryAsync(b_ws.string());
        EXPECT(opened.Succeeded());

        const auto proj_snap = rt1->Projects()->Snapshot();
        EXPECT(proj_snap.projects.size() == 1U);
        if (!proj_snap.projects.empty()) {
          EXPECT(proj_snap.projects[0].system_id == "mock-bundled");
          EXPECT(proj_snap.projects[0].name == "MockProject");
          auto rc = co_await rt1->Projects()->RunTaskAsync(proj_snap.project_keys[0], "mock:build");
          EXPECT(rc.Succeeded() && rc.Value() == 0);
        }

        // Bundled extensions must reject direct uninstall.
        auto blocked = co_await rt1->Plugins()->UninstallPackageAsync("test.bundled.mock", false);
        EXPECT(!blocked.Succeeded());
        if (!blocked.Succeeded()) {
          EXPECT(blocked.Error().code == IoErrorCode::Unsupported);
        }

        // Disable bundled plugin and verify persistence across restart + digest change.
        auto dis = co_await rt1->Plugins()->SetPluginEnabledAsync("test.bundled.mock", false);
        EXPECT(dis.Succeeded());
        EXPECT(rt1->Projects()->Snapshot().projects.empty());

        co_await rt1->ShutdownAsync();
        s1_done = true;
      });
      EXPECT(WaitForCondition(ui1, [&] { return s1_done.load(); }, 1000));
    }

    // Mutate the staged manifest whitespace so its digest changes (simulating a host rebuild/upgrade),
    // then open Session 2 on the same profile.
    {
      const std::filesystem::path mf = bundled_copy / "test.bundled.mock" / "plugin.json";
      std::ifstream in(mf, std::ios::binary);
      std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      in.close();
      content.push_back('\n');
      WriteTextFile(mf, content);
    }

    // Session 2: digest change updates the bundled snapshot cleanly while keeping it disabled!
    {
      std::shared_ptr<IdeRuntime> rt2;
      std::optional<TaskScope> scope2;
      const Application app2{
          []() -> View { return IdeWorkbench(); },
          AppOptions{
              .window = {.title = "BundledSession2", .initial_size = {1280.0F, 820.0F}},
              .show_debug_overlay = false,
              .application_hooks = {
                  Install(IdeOptions{
                      .app_name = "TestIDE",
                      .storage_directory_override = File(b_storage.string()),
                      .plugin_directory_override = File(b_profile.string()),
                      .plugin_worker_executable_override = worker_override,
                      .bundled_plugins_directory_override = File(bundled_copy.string()),
                      .bundled_plugin_execution_mode = exec_mode,
                      .modules = {[&](IdeRuntime& rt) { rt2 = rt.shared_from_this(); }},
                  }),
                  [&](ApplicationContext&) { scope2 = UseApplicationTaskScope(); },
              },
          },
      };
      testing::UiTestOptions opts2{.viewport = {1280.0F, 820.0F}};
#if defined(HUXERUI_IDE_TEST_BUILTIN_RESOURCES)
      opts2.resource_provider = std::make_shared<DirectoryPlatformResources>(HUXERUI_IDE_TEST_BUILTIN_RESOURCES);
#endif
      testing::UiTest ui2(app2, std::move(opts2));
      ui2.UpdateWindowLifecycleState(WindowLifecycleState::Active);
      ui2.PumpAndSettle();

      EXPECT(WaitForCondition(ui2, [&] {
        const auto s = rt2->Plugins()->Snapshot();
        return s.ready && s.plugins.size() == 1U;
      }));

      const auto snap2 = rt2->Plugins()->Snapshot();
      EXPECT(snap2.plugins.size() == 1U);
      if (!snap2.plugins.empty()) {
        EXPECT(snap2.plugins[0].id == "test.bundled.mock");
        EXPECT(snap2.plugins[0].bundled);
        EXPECT(!snap2.plugins[0].enabled);
        EXPECT(snap2.plugins[0].digest != initial_digest);
      }

      std::atomic<bool> s2_done{false};
      scope2->Launch([&]() -> Task<void> {
        co_await rt2->ShutdownAsync();
        s2_done = true;
      });
      EXPECT(WaitForCondition(ui2, [&] { return s2_done.load(); }));
    }

    // Session 3: verify default `bundled_plugin_execution_mode` (`InProcess`) activates, detects,
    // and executes tasks live directly inside `UiTest`!
    {
      const std::filesystem::path ip_storage = temp_root / "bundled_inproc_storage";
      const std::filesystem::path ip_profile = temp_root / "bundled_inproc_profile";
      std::filesystem::create_directories(ip_storage);
      std::filesystem::create_directories(ip_profile);
      std::shared_ptr<IdeRuntime> rt3;
      std::optional<TaskScope> scope3;
      const Application app3{
          []() -> View { return IdeWorkbench(); },
          AppOptions{
              .window = {.title = "BundledInProcessLive", .initial_size = {1280.0F, 820.0F}},
              .show_debug_overlay = false,
              .application_hooks = {
                  Install(IdeOptions{
                      .app_name = "TestIDE",
                      .storage_directory_override = File(ip_storage.string()),
                      .plugin_directory_override = File(ip_profile.string()),
                      .plugin_worker_executable_override = worker_override,
                      .bundled_plugins_directory_override = File(bundled_copy.string()),
                      .modules = {[&](IdeRuntime& rt) { rt3 = rt.shared_from_this(); }},
                  }),
                  [&](ApplicationContext&) { scope3 = UseApplicationTaskScope(); },
              },
          },
      };
      testing::UiTestOptions opts3{.viewport = {1280.0F, 820.0F}};
#if defined(HUXERUI_IDE_TEST_BUILTIN_RESOURCES)
      opts3.resource_provider = std::make_shared<DirectoryPlatformResources>(HUXERUI_IDE_TEST_BUILTIN_RESOURCES);
#endif
      testing::UiTest ui3(app3, std::move(opts3));
      ui3.UpdateWindowLifecycleState(WindowLifecycleState::Active);
      ui3.PumpAndSettle();

      EXPECT(WaitForCondition(ui3, [&] {
        const auto s = rt3->Plugins()->Snapshot();
        return s.ready && s.plugins.size() == 1U;
      }));
      const auto snap3 = rt3->Plugins()->Snapshot();
      EXPECT(snap3.plugins.size() == 1U);
      if (!snap3.plugins.empty()) {
        const auto& rec = snap3.plugins[0];
        EXPECT(rec.id == "test.bundled.mock");
        EXPECT(rec.bundled);
        EXPECT(rec.enabled);
        EXPECT(rec.mode == PluginExecutionMode::InProcess);
      }

      std::atomic<bool> s3_done{false};
      scope3->Launch([&]() -> Task<void> {
        auto opened = co_await rt3->OpenLocalDirectoryAsync(b_ws.string());
        EXPECT(opened.Succeeded());

        const auto proj_snap = rt3->Projects()->Snapshot();
        EXPECT(proj_snap.projects.size() == 1U);
        if (!proj_snap.projects.empty()) {
          EXPECT(proj_snap.projects[0].system_id == "mock-bundled");
          auto rc = co_await rt3->Projects()->RunTaskAsync(proj_snap.project_keys[0], "mock:build");
          EXPECT(rc.Succeeded() && rc.Value() == 0);
        }

        co_await rt3->ShutdownAsync();
        s3_done = true;
      });
      EXPECT(WaitForCondition(ui3, [&] { return s3_done.load(); }, 1000));
    }

    // Verify custom plugin_extension_namespace isolates a "nib"-branded host from "huxerui.ide.*"-targeted plugins.
    {
      const std::filesystem::path nib_storage = temp_root / "nib_ns_storage";
      const std::filesystem::path nib_profile = temp_root / "nib_ns_profile";
      std::shared_ptr<IdeRuntime> rt_nib;
      std::optional<TaskScope> scope_nib;
      const Application app_nib{
          []() -> View { return IdeWorkbench(); },
          AppOptions{
              .window = {.title = "NibNamespaceTest", .initial_size = {1280.0F, 820.0F}},
              .show_debug_overlay = false,
              .application_hooks = {
                  Install(IdeOptions{
                      .app_name = "Nib",
                      .storage_directory_override = File(nib_storage.string()),
                      .plugin_directory_override = File(nib_profile.string()),
                      .plugin_worker_executable_override = worker_override,
                      .plugin_extension_namespace = "nib.",
                      .modules = {[&](IdeRuntime& rt) { rt_nib = rt.shared_from_this(); }},
                  }),
                  [&](ApplicationContext&) { scope_nib = UseApplicationTaskScope(); },
              },
          },
      };
      testing::UiTestOptions opts_nib{.viewport = {1280.0F, 820.0F}};
#if defined(HUXERUI_IDE_TEST_BUILTIN_RESOURCES)
      opts_nib.resource_provider = std::make_shared<DirectoryPlatformResources>(HUXERUI_IDE_TEST_BUILTIN_RESOURCES);
#endif
      testing::UiTest ui_nib(app_nib, std::move(opts_nib));
      ui_nib.UpdateWindowLifecycleState(WindowLifecycleState::Active);
      ui_nib.PumpAndSettle();

      EXPECT(rt_nib != nullptr && rt_nib->Plugins() != nullptr);
      EXPECT(rt_nib->Plugins()->ExtensionPointNamespace() == "nib");
      EXPECT(WaitForCondition(ui_nib, [&] { return rt_nib->Plugins()->Snapshot().ready; }));

      std::atomic<bool> nib_done{false};
      scope_nib->Launch([&]() -> Task<void> {
        // Installing the "huxerui.ide.*" mock fixture into a "nib" host must fail or stay unmounted.
        const auto mock_dir = std::filesystem::path(HUXERUI_IDE_TEST_BUNDLED_PLUGINS_DIR) / "test.bundled.mock";
        auto insp = co_await rt_nib->Plugins()->InspectPackageAsync(mock_dir.string());
        if (insp.Succeeded()) {
          auto inst = co_await rt_nib->Plugins()->InstallPackageAsync(insp.Value(), PluginExecutionMode::InProcess);
          EXPECT(!inst.Succeeded());
        }
        EXPECT(rt_nib->Projects()->RegisteredSystems().empty());
        co_await rt_nib->ShutdownAsync();
        nib_done = true;
      });
      EXPECT(WaitForCondition(ui_nib, [&] { return nib_done.load(); }, 600));
    }
  }
#endif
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
