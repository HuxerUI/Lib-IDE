#include <huxerui/huxerui.h>
#include <huxerui/ide.h>
#include <huxerui/testing/ui_test.h>

#include "../src/core/run_config_internal.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace huxerui;
using namespace huxerui::ide;

namespace {

int g_failures = 0;

void ExpectImpl(bool cond, const char* expr, int line) {
  if (!cond) {
    std::cerr << "FAILED at line " << line << ": " << expr << "\n";
    ++g_failures;
  }
}

#define EXPECT(cond) ExpectImpl(static_cast<bool>(cond), #cond, __LINE__)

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

bool WaitForCondition(testing::UiTest& ui, const std::function<bool()>& pred, int max_steps = 250) {
  for (int i = 0; i < max_steps; ++i) {
    if (pred()) {
      return true;
    }
    ui.Pump(std::chrono::milliseconds{15});
  }
  return pred();
}

testing::UiTestOptions MakeUiTestOpts(Size viewport = {1280.0F, 820.0F}) {
  testing::UiTestOptions opts{.viewport = viewport};
#if defined(HUXERUI_IDE_TEST_BUILTIN_RESOURCES)
  const std::filesystem::path builtin_res_dir(HUXERUI_IDE_TEST_BUILTIN_RESOURCES);
  if (std::filesystem::is_directory(builtin_res_dir)) {
    opts.resource_provider = std::make_shared<DirectoryPlatformResources>(builtin_res_dir);
  }
#endif
  return opts;
}

void WriteTextFile(const std::filesystem::path& path, std::string_view text) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
  ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
}

class LaunchPlanMockProjectSystem final : public sdk::ProjectSystem {
public:
  LaunchPlanMockProjectSystem(std::string sys_id, std::string marker, std::string proj_name,
      sdk::LaunchMode mode, std::string mock_program = {})
      : sys_id_(std::move(sys_id)),
        marker_(std::move(marker)),
        proj_name_(std::move(proj_name)),
        mode_(mode),
        mock_program_(std::move(mock_program)) {}

  Task<sdk::ProjectProbeResult> ProbeAsync(std::string directory_uri) override {
    const auto local = VfsRegistry::UriToLocalPath(directory_uri);
    std::error_code ec;
    if (!local || !std::filesystem::is_regular_file(std::filesystem::path(*local) / marker_, ec)) {
      co_return sdk::ProjectProbeResult{};
    }
    co_return sdk::ProjectProbeResult{
        .detected = true,
        .project_name = proj_name_,
        .confidence = 80,
        .marker_uris = {VfsRegistry::LocalPathToUri((std::filesystem::path(*local) / marker_).string())},
    };
  }

  Task<ProjectSnapshot> SyncAsync(std::string directory_uri, std::optional<std::string>,
      std::shared_ptr<sdk::OutputSink>) override {
    ProjectSnapshot snap;
    snap.system_id = sys_id_;
    snap.root_uri = VfsRegistry::NormalizeUri(directory_uri);
    snap.name = proj_name_;
    snap.tasks = {
        sdk::ProjectTask{.id = "build:app", .name = "Build App", .category = "build"},
        sdk::ProjectTask{.id = "build:custom", .name = "Custom Prebuild", .category = "build"},
    };
    snap.run_targets = {
        sdk::RunTarget{
            .id = "app",
            .name = proj_name_ + " App",
            .build_task_id = "build:app",
            .kind = "app",
            .supports_debug = (mode_ == sdk::LaunchMode::LocalExecutable),
        },
    };
    co_return snap;
  }

  Task<sdk::Subscription<>> SubscribeEventsAsync(std::string, std::shared_ptr<sdk::ProjectEventSink>) override {
    co_return sdk::Subscription<>{};
  }

  Task<std::int32_t> RunTaskAsync(std::string, std::string task_id, std::optional<std::string>,
      std::shared_ptr<sdk::OutputSink>) override {
    executed_tasks.push_back(task_id);
    co_return 0;
  }

  Task<std::optional<sdk::LaunchPlan>> ResolveLaunchAsync(std::string directory_uri, std::string,
      std::optional<std::string>) override {
    const std::string local = VfsRegistry::UriToLocalPath(directory_uri).value_or(std::string{});
    if (mode_ == sdk::LaunchMode::CustomRunner) {
      co_return sdk::LaunchPlan{.mode = sdk::LaunchMode::CustomRunner};
    }
    co_return sdk::LaunchPlan{
        .mode = sdk::LaunchMode::LocalExecutable,
        .program = mock_program_,
        .args = {"plan-arg"},
        .cwd = local,
        .env = {{"PLAN_ENV", "from-plan"}, {"OVERRIDE_ME", "old"}},
        .debug_adapter_id = "mock-lldb",
    };
  }

  Task<std::int32_t> RunTargetAsync(std::string, std::string target_id, std::optional<std::string>,
      sdk::RunTargetOptions options, std::shared_ptr<sdk::OutputSink> output) override {
    last_custom_target_id = target_id;
    last_custom_options = options;
    if (output) {
      co_await output->OnOutputAsync("custom-runner-ok\n", false);
    }
    co_return 0;
  }

  Task<std::vector<sdk::TargetDevice>> ListDevicesAsync(std::string) override {
    co_return std::vector<sdk::TargetDevice>{};
  }

  std::vector<std::string> executed_tasks;
  std::string last_custom_target_id;
  sdk::RunTargetOptions last_custom_options;

private:
  std::string sys_id_;
  std::string marker_;
  std::string proj_name_;
  sdk::LaunchMode mode_;
  std::string mock_program_;
};

class MockAutoDebugProvider final : public sdk::DebugProvider {
public:
  Task<std::optional<sdk::DapLaunchSpec>> ResolveLaunchSpecAsync(std::string adapter_id, std::string,
      std::optional<std::string>) override {
    last_requested_adapter_id = adapter_id;
    ++resolve_count;
    // Return empty adapter_executable so StartSessionAsync reports NotFound cleanly without spawning a process,
    // while still proving default adapter fallback selected this provider!
    co_return std::nullopt;
  }

  Task<std::vector<std::string>> ListAdaptersAsync() override {
    co_return std::vector<std::string>{"auto-dap"};
  }

  std::string last_requested_adapter_id;
  std::atomic<int> resolve_count{0};
};

void TestPureShellArgsAndVariables() {
  std::cout << "[test] SplitShellArguments / JoinShellArguments / ExpandLaunchVariables...\n";

  const auto split1 = ide::detail::SplitShellArguments(R"(--port 8080 --msg "hello world" 'single quoted' a\ b "")");
  EXPECT(split1.size() == 7U);
  if (split1.size() == 7U) {
    EXPECT(split1[0] == "--port");
    EXPECT(split1[1] == "8080");
    EXPECT(split1[2] == "--msg");
    EXPECT(split1[3] == "hello world");
    EXPECT(split1[4] == "single quoted");
    EXPECT(split1[5] == "a b");
    EXPECT(split1[6].empty());
  }

  const std::vector<std::string> tricky = {
      "plain",
      "with spaces",
      "quote\"inside",
      "slash\\path",
      "",
      "${workspaceFolder}/my file",
  };
  const std::string joined = ide::detail::JoinShellArguments(tricky);
  EXPECT(ide::detail::SplitShellArguments(joined) == tricky);

#if defined(_WIN32)
  _putenv_s("HUXERUI_IDE_RUN_CFG_TEST_VAR", "magic_42");
#else
  setenv("HUXERUI_IDE_RUN_CFG_TEST_VAR", "magic_42", 1);
#endif
  const std::string expanded = ide::detail::ExpandLaunchVariables(
      "${workspaceFolder}/bin/${workspaceFolderBasename} --token=${env:HUXERUI_IDE_RUN_CFG_TEST_VAR} ${unknownVar}",
      "/tmp/my-repo"
  );
  EXPECT(expanded == "/tmp/my-repo/bin/my-repo --token=magic_42 ${unknownVar}");
}

void TestUnifiedModelPersistenceAndExecution(const std::filesystem::path& temp_root) {
  std::cout << "[test] Unified RunConfiguration model, multi-project isolation, LaunchPlan & persistence...\n";

  const std::filesystem::path ws_dir = temp_root / "ws_multi";
  const std::filesystem::path empty_ws_dir = temp_root / "ws_empty";
  const std::filesystem::path storage_dir = temp_root / "storage";
  std::filesystem::create_directories(ws_dir);
  std::filesystem::create_directories(empty_ws_dir);
  std::filesystem::create_directories(storage_dir);
  WriteTextFile(ws_dir / "alpha.proj", "a");
  WriteTextFile(ws_dir / "beta.proj", "b");

#if defined(_WIN32)
  const std::string echo_exe = "cmd.exe";
#else
  const std::string echo_exe = "/bin/echo";
#endif

  auto alpha = std::make_shared<LaunchPlanMockProjectSystem>(
      "alpha", "alpha.proj", "Alpha", sdk::LaunchMode::LocalExecutable, echo_exe);
  auto beta = std::make_shared<LaunchPlanMockProjectSystem>(
      "beta", "beta.proj", "Beta", sdk::LaunchMode::CustomRunner);
  auto auto_dbg = std::make_shared<MockAutoDebugProvider>();

  std::shared_ptr<IdeRuntime> runtime;
  std::optional<TaskScope> app_scope;

  const Application app{
      []() -> View { return IdeWorkbench(); },
      AppOptions{
          .application_hooks = {
              Install(IdeOptions{
                  .app_name = "RunCfgTest",
                  .storage_directory_override = File(storage_dir.string()),
                  .modules = {[&](IdeRuntime& rt) {
                    rt.Projects()->RegisterSystem(
                        ProjectSystemDescriptor{.system_id = "alpha", .display_name = "Alpha", .priority = 90}, alpha);
                    rt.Projects()->RegisterSystem(
                        ProjectSystemDescriptor{.system_id = "beta", .display_name = "Beta", .priority = 80}, beta);
                    rt.Debug()->RegisterProvider(
                        DebugProviderDescriptor{
                            .provider_id = "mock.auto",
                            .display_name = "Mock Auto DAP",
                            .adapter_ids = {"auto-dap"},
                            .priority = 95,
                        },
                        auto_dbg
                    );
                  }},
              }),
              ApplicationHook([&](ApplicationContext&) {
                runtime = UseService<IdeRuntime>();
                app_scope = UseApplicationTaskScope();
              }),
          },
          .window_hooks = {InstallWindow()},
      },
  };

  testing::UiTest ui(app, MakeUiTestOpts());
  ui.PumpAndSettle();
  EXPECT(runtime != nullptr && app_scope.has_value());

  // Open multi-project workspace where both projects expose target id `"app"`.
  std::atomic<bool> step_done{false};
  app_scope->Launch([&]() -> Task<void> {
    auto opened = co_await runtime->OpenLocalDirectoryAsync(ws_dir.string());
    EXPECT(opened.Succeeded());

    const auto snap = runtime->Projects()->Snapshot();
    EXPECT(snap.projects.size() == 2U);
    EXPECT(snap.run_configs.size() == 2U);
    const std::string alpha_cid = ProjectManager::MakeRunConfigId(snap.project_keys[0], "app");
    const std::string beta_cid = ProjectManager::MakeRunConfigId(snap.project_keys[1], "app");
    EXPECT(alpha_cid != beta_cid);
    EXPECT(snap.active_run_config_id == alpha_cid);

    // Customize Alpha target in place -> ID stays identical, origin flips to Modified!
    auto modified_alpha = runtime->Projects()->FindRunConfiguration(alpha_cid);
    EXPECT(modified_alpha.has_value());
    if (modified_alpha) {
      EXPECT(modified_alpha->origin == RunConfigOrigin::AutoDetected);
      modified_alpha->name = "Alpha Custom";
      auto& tl = std::get<ProjectTargetLaunch>(modified_alpha->launch);
      tl.args = {"--ws", "${workspaceFolderBasename}"};
      tl.cwd = "${workspaceFolder}";
      tl.env = {{"OVERRIDE_ME", "new"}, {"EXTRA", "${workspaceFolderBasename}"}};
      tl.build_task_id = std::string("build:custom");
      tl.stop_on_entry = true;
      modified_alpha->extra_dap_json = R"({"initCommands":["settings set foo bar"]})";

      auto saved = runtime->Projects()->SaveRunConfiguration(*modified_alpha);
      EXPECT(saved.id == alpha_cid);
      EXPECT(saved.origin == RunConfigOrigin::Modified);
    }

    // Verify Beta target is completely unaffected (no multi-project collision).
    auto beta_cfg = runtime->Projects()->FindRunConfiguration(beta_cid);
    EXPECT(beta_cfg.has_value() && beta_cfg->origin == RunConfigOrigin::AutoDetected);

    // Run Alpha (LocalExecutable): runs custom pre-build task, resolves LaunchPlan, merges args/env, runs /bin/echo!
    if (IsSubprocessSupported()) {
      auto run_alpha = co_await runtime->Projects()->RunConfigurationAsync(alpha_cid);
      EXPECT(run_alpha.Succeeded() && run_alpha.Value() == 0);
      EXPECT(alpha->executed_tasks.size() == 1U && alpha->executed_tasks[0] == "build:custom");
      bool saw_merged_args = false;
      for (const auto& ln : runtime->Projects()->LogLines()) {
        if (ln.text.find("plan-arg --ws ws_multi") != std::string::npos) {
          saw_merged_args = true;
        }
      }
      EXPECT(saw_merged_args);
    }

    // PrepareDebugAsync on Alpha merges plan defaults + user overrides + stopOnEntry + extra_dap_json.
    {
      auto dbg_spec = co_await runtime->Projects()->PrepareDebugAsync(alpha_cid);
      EXPECT(dbg_spec.Succeeded());
      if (dbg_spec.Succeeded()) {
        EXPECT(dbg_spec.Value().adapter_id == "mock-lldb");
        const std::string& json = dbg_spec.Value().launch_arguments_json;
        EXPECT(json.find("\"request\":\"launch\"") != std::string::npos);
        EXPECT(json.find("\"program\":") != std::string::npos);
        EXPECT(json.find("\"stopOnEntry\":true") != std::string::npos);
        EXPECT(json.find("[\"plan-arg\",\"--ws\",\"ws_multi\"]") != std::string::npos);
        EXPECT(json.find("\"PLAN_ENV\":\"from-plan\"") != std::string::npos);
        EXPECT(json.find("\"OVERRIDE_ME\":\"new\"") != std::string::npos);
        EXPECT(json.find("\"EXTRA\":\"ws_multi\"") != std::string::npos);
        EXPECT(json.find("\"initCommands\":[\"settings set foo bar\"]") != std::string::npos);
      }
    }

    // Customize Beta (CustomRunner) with Skip Build (`""`) + args/env and run -> skips pre-build, forwards options!
    if (beta_cfg) {
      auto& tl = std::get<ProjectTargetLaunch>(beta_cfg->launch);
      tl.build_task_id = std::string{};
      tl.args = {"--tag", "${workspaceFolderBasename}"};
      tl.env = {{"MODE", "fast"}};
      (void)runtime->Projects()->SaveRunConfiguration(*beta_cfg);

      auto run_beta = co_await runtime->Projects()->RunConfigurationAsync(beta_cid);
      EXPECT(run_beta.Succeeded() && run_beta.Value() == 0);
      EXPECT(beta->executed_tasks.empty());
      EXPECT(beta->last_custom_target_id == "app");
      EXPECT(beta->last_custom_options.args.size() == 2U && beta->last_custom_options.args[1] == "ws_multi");
      EXPECT(beta->last_custom_options.env["MODE"] == "fast");
    }

    // Reset Alpha back to default -> stays same ID, returns to AutoDetected!
    EXPECT(runtime->Projects()->DeleteOrResetRunConfiguration(alpha_cid));
    auto reset_alpha = runtime->Projects()->FindRunConfiguration(alpha_cid);
    EXPECT(reset_alpha.has_value() && reset_alpha->origin == RunConfigOrigin::AutoDetected);
    EXPECT(reset_alpha->name == "Alpha App");

    // Add standalone Executable + Attach configs, select Attach, persist explicitly, then reopen workspace!
    RunConfiguration exec_cfg;
    exec_cfg.name = "Echo Tool";
    exec_cfg.launch = ExecutableLaunch{
        .program = echo_exe,
        .args = {"standalone-hello", "${workspaceFolderBasename}"},
        .cwd = "${workspaceFolder}",
    };
    const auto saved_exec = runtime->Projects()->SaveRunConfiguration(exec_cfg);
    EXPECT(saved_exec.origin == RunConfigOrigin::UserCreated && !saved_exec.id.empty());

    if (IsSubprocessSupported()) {
      auto exec_run = co_await runtime->Projects()->RunConfigurationAsync(saved_exec.id);
      EXPECT(exec_run.Succeeded() && exec_run.Value() == 0);
      bool saw_standalone = false;
      for (const auto& ln : runtime->Projects()->LogLines()) {
        if (ln.text.find("standalone-hello ws_multi") != std::string::npos) {
          saw_standalone = true;
        }
      }
      EXPECT(saw_standalone);
    }

    RunConfiguration attach_cfg;
    attach_cfg.name = "Attach Daemon";
    attach_cfg.launch = AttachLaunch{
        .pid = 4321,
        .process_name = "my_daemon",
        .wait_for_process = true,
    };
    attach_cfg.extra_dap_json = R"({"sourceMap":{"/a":"/b"}})";
    const auto saved_attach = runtime->Projects()->SaveRunConfiguration(attach_cfg);
    EXPECT(!saved_attach.SupportsRun() && saved_attach.supports_debug);

    // Attach rejects Run with Unsupported, succeeds PrepareDebugAsync, and triggers default DebugProvider fallback.
    auto attach_run = co_await runtime->Projects()->RunConfigurationAsync(saved_attach.id);
    EXPECT(!attach_run.Succeeded() && attach_run.Error().code == IoErrorCode::Unsupported);

    auto attach_dbg = co_await runtime->Projects()->PrepareDebugAsync(saved_attach.id);
    EXPECT(attach_dbg.Succeeded());
    if (attach_dbg.Succeeded()) {
      EXPECT(attach_dbg.Value().adapter_id.empty());
      const std::string& json = attach_dbg.Value().launch_arguments_json;
      EXPECT(json.find("\"request\":\"attach\"") != std::string::npos);
      EXPECT(json.find("\"pid\":4321") != std::string::npos);
      EXPECT(json.find("\"program\":\"my_daemon\"") != std::string::npos);
      EXPECT(json.find("\"waitFor\":true") != std::string::npos);
      EXPECT(json.find("\"/a\":\"/b\"") != std::string::npos);
    }

    runtime->Projects()->SetActiveRunConfig(saved_attach.id);
    EXPECT(runtime->Debug()->CanDebugActiveProject());
    (void)co_await runtime->Debug()->StartActiveProjectAsync();
    EXPECT(auto_dbg->resolve_count.load() >= 1);
    EXPECT(auto_dbg->last_requested_adapter_id == "auto-dap");

    co_await runtime->Projects()->SaveRunConfigsAsync();

    // Switch to empty folder (0 projects): old workspace configs clear; create standalone config & persist;
    // then reload and verify 0-project workspace restores its own standalone config!
    auto opened_empty = co_await runtime->OpenLocalDirectoryAsync(empty_ws_dir.string());
    EXPECT(opened_empty.Succeeded());
    EXPECT(runtime->Projects()->Snapshot().projects.empty());
    EXPECT(runtime->Projects()->Snapshot().run_configs.empty());

    RunConfiguration solo_exec;
    solo_exec.name = "ZeroProjectRunner";
    solo_exec.launch = ExecutableLaunch{.program = echo_exe, .args = {"zero-proj"}};
    const auto saved_solo = runtime->Projects()->SaveRunConfiguration(solo_exec);
    runtime->Projects()->SetActiveRunConfig(saved_solo.id);
    co_await runtime->Projects()->SaveRunConfigsAsync();

    // Reopen ws_multi -> restores persisted Beta Modified + Echo Tool + Attach Daemon + active selection!
    auto reopened_multi = co_await runtime->OpenLocalDirectoryAsync(ws_dir.string());
    EXPECT(reopened_multi.Succeeded());
    const auto multi_restored = runtime->Projects()->Snapshot();
    EXPECT(multi_restored.active_run_config_id == saved_attach.id);
    EXPECT(runtime->Projects()->FindRunConfiguration(saved_exec.id).has_value());
    EXPECT(runtime->Projects()->FindRunConfiguration(saved_attach.id).has_value());
    const auto beta_restored = runtime->Projects()->FindRunConfiguration(beta_cid);
    EXPECT(beta_restored.has_value() && beta_restored->origin == RunConfigOrigin::Modified);

    // Reopen empty_ws_dir -> restores ZeroProjectRunner even with 0 detected projects!
    auto reopened_empty = co_await runtime->OpenLocalDirectoryAsync(empty_ws_dir.string());
    EXPECT(reopened_empty.Succeeded());
    const auto empty_restored = runtime->Projects()->Snapshot();
    EXPECT(empty_restored.projects.empty());
    EXPECT(empty_restored.run_configs.size() == 1U);
    EXPECT(empty_restored.active_run_config_id == saved_solo.id);

    step_done = true;
  });
  EXPECT(WaitForCondition(ui, [&] { return step_done.load(); }, 600));
}

void TestRunConfigurationsDialogAndTitleBarUi(const std::filesystem::path& temp_root) {
  std::cout << "[test] Run / Debug Configurations modal UI & zero-project Title Bar integration...\n";

  const std::filesystem::path ws_dir = temp_root / "ws_ui";
  const std::filesystem::path storage_dir = temp_root / "storage_ui";
  std::filesystem::create_directories(ws_dir);
  std::filesystem::create_directories(storage_dir);

  std::shared_ptr<IdeRuntime> runtime;
  std::optional<TaskScope> app_scope;

  const Application app{
      []() -> View { return IdeWorkbench(); },
      AppOptions{
          .application_hooks = {
              Install(IdeOptions{
                  .app_name = "RunCfgUiTest",
                  .storage_directory_override = File(storage_dir.string()),
              }),
              ApplicationHook([&](ApplicationContext&) {
                runtime = UseService<IdeRuntime>();
                app_scope = UseApplicationTaskScope();
              }),
          },
          .window_hooks = {InstallWindow()},
      },
  };

  testing::UiTest ui(app, MakeUiTestOpts());
  ui.PumpAndSettle();

  std::atomic<bool> opened{false};
  app_scope->Launch([&]() -> Task<void> {
    (void)co_await runtime->OpenLocalDirectoryAsync(ws_dir.string());
    opened = true;
  });
  EXPECT(WaitForCondition(ui, [&] { return opened.load(); }));
  ui.PumpAndSettle();

  // With 0 projects and 0 user configs, Title Bar project cluster stays hidden.
  EXPECT(!ui.Find(testing::UiSelector::Key("titlebar-project-cluster")).Exists());

  // Open Run / Debug Configurations dialog via command.
  EXPECT(runtime->Commands()->Execute("ide.run.editConfigurations"));
  ui.PumpAndSettle();
  EXPECT(ui.Find(testing::UiSelector::Key("run-configs-dialog")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("run-cfg-empty-add-exec")).Exists());

  // Create a custom executable config in the empty state and fill Name + Program + Args.
  ui.Find(testing::UiSelector::Key("run-cfg-empty-add-exec")).Tap();
  ui.PumpAndSettle();
  EXPECT(ui.Find(testing::UiSelector::Key("run-cfg-name-field")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("run-cfg-program-field")).Exists());
  {
    auto f = ui.Find(testing::UiSelector::Key("run-cfg-name-field"));
    f.Tap();
    f.ReplaceText("My CLI Tool");
  }
  {
    auto f = ui.Find(testing::UiSelector::Key("run-cfg-program-field"));
    f.Tap();
    f.ReplaceText("/bin/echo");
  }
  {
    auto f = ui.Find(testing::UiSelector::Key("run-cfg-args-field"));
    f.Tap();
    f.ReplaceText("--flag \"hello world\"");
  }
  ui.Pump();
  ui.Pump();

  // Expand Advanced and test invalid Extra DAP JSON validation blocks Save, then fix it.
  (void)ui.Find(testing::UiSelector::Key("run-cfg-form-scroll"))
      .ScrollUntil(testing::UiSelector::Key("run-cfg-advanced-toggle"));
  ui.Find(testing::UiSelector::Key("run-cfg-advanced-toggle")).Tap();
  ui.Pump();
  ui.Pump();
  (void)ui.Find(testing::UiSelector::Key("run-cfg-form-scroll"))
      .ScrollUntil(testing::UiSelector::Key("run-cfg-extra-dap-field"));
  EXPECT(ui.Find(testing::UiSelector::Key("run-cfg-extra-dap-field")).Exists());
  {
    auto f = ui.Find(testing::UiSelector::Key("run-cfg-extra-dap-field"));
    f.Tap();
    f.ReplaceText("{bad json");
  }
  ui.Pump();
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Text("Extra DAP JSON must be a valid JSON object ({...})")).Exists());
  {
    auto f = ui.Find(testing::UiSelector::Key("run-cfg-extra-dap-field"));
    f.Tap();
    f.ReplaceText(R"({"stopAtEntry":true})");
  }
  ui.Pump();
  ui.Pump();

  // Save commits configuration and immediately reveals Title Bar cluster even with 0 projects!
  ui.Find(testing::UiSelector::Key("run-cfg-save-btn")).Tap();
  ui.Pump(std::chrono::milliseconds{350});
  ui.Pump();
  EXPECT(!ui.Find(testing::UiSelector::Key("run-configs-dialog")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("titlebar-project-cluster")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("titlebar-project-config")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Text("My CLI Tool")).Exists());
  EXPECT(runtime->Commands()->ContextSnapshot().IsTruthy("hasRunConfigs"));

  const auto saved_snap = runtime->Projects()->Snapshot();
  EXPECT(saved_snap.run_configs.size() == 1U);
  if (!saved_snap.run_configs.empty()) {
    const auto* ex = std::get_if<ExecutableLaunch>(&saved_snap.run_configs[0].launch);
    EXPECT(ex != nullptr);
    if (ex) {
      EXPECT(ex->program == "/bin/echo");
      EXPECT(ex->args.size() == 2U && ex->args[0] == "--flag" && ex->args[1] == "hello world");
    }
    EXPECT(saved_snap.run_configs[0].extra_dap_json == R"({"stopAtEntry":true})");
  }

  // Open Title Bar picker popover and verify `Edit Configurations...` footer entry re-opens modal.
  ui.Find(testing::UiSelector::Key("titlebar-project-config")).Tap();
  ui.Pump(std::chrono::milliseconds{350});
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Key("run-config-popover")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("run-config-edit-btn")).Exists());
  ui.Find(testing::UiSelector::Key("run-config-edit-btn")).Tap();
  ui.Pump(std::chrono::milliseconds{350});
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Key("run-configs-dialog")).Exists());
  ui.Find(testing::UiSelector::Key("run-cfg-cancel-btn")).Tap();
  ui.Pump(std::chrono::milliseconds{350});
  ui.Pump();
  EXPECT(!ui.Find(testing::UiSelector::Key("run-configs-dialog")).Exists());
}

} // namespace

int main() {
  const auto suffix = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  const std::filesystem::path temp_root =
      std::filesystem::temp_directory_path() / ("huxerui_ide_run_cfg_test_" + suffix);
  std::filesystem::create_directories(temp_root);

  TestPureShellArgsAndVariables();
  TestUnifiedModelPersistenceAndExecution(temp_root);
  TestRunConfigurationsDialogAndTitleBarUi(temp_root);

  std::error_code ec;
  std::filesystem::remove_all(temp_root, ec);

  if (g_failures == 0) {
    std::cout << "ALL RUN CONFIG TESTS PASSED\n";
    return 0;
  }
  std::cerr << g_failures << " assertion(s) FAILED\n";
  return 1;
}
