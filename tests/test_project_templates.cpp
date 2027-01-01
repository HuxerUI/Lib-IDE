#include <huxerui/huxerui.h>
#include <huxerui/ide.h>
#include <huxerui/testing/ui_test.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace huxerui;
using namespace huxerui::ide;

namespace {

int g_failures = 0;

void Expect(bool condition, const char* expr, int line) {
  if (!condition) {
    std::cerr << "FAIL [test_project_templates.cpp:" << line << "]: " << expr << "\n";
    ++g_failures;
  }
}

#define EXPECT(cond) Expect((cond), #cond, __LINE__)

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

bool WaitForCondition(testing::UiTest& ui, const std::function<bool()>& pred, int max_iters = 250) {
  for (int i = 0; i < max_iters; ++i) {
    ui.Pump(std::chrono::milliseconds(16));
    if (pred()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return pred();
}

void WriteTextFile(const std::filesystem::path& path, const std::string& content) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << content;
}

class MockProjectTemplateProvider final : public sdk::ProjectTemplateProvider {
public:
  explicit MockProjectTemplateProvider(std::vector<sdk::ProjectTemplateDescriptor> templates)
      : templates_(std::move(templates)) {}

  Task<std::vector<sdk::ProjectTemplateDescriptor>> ListTemplatesAsync(std::string locale_tag) override {
    {
      std::lock_guard lock(mutex_);
      last_locale_tag_ = locale_tag;
      ++list_calls_;
    }
    co_return templates_;
  }

  Task<sdk::CreateProjectResult> CreateProjectAsync(sdk::CreateProjectRequest request,
      std::shared_ptr<sdk::OutputSink> output) override {
    {
      std::lock_guard lock(mutex_);
      last_request_ = request;
      ++create_calls_;
    }

    if (output) {
      co_await output->OnOutputAsync("Scaffolding " + request.project_name + "...\n", false);
    }

    if (request.template_id == "alpha.fail") {
      if (output) {
        co_await output->OnOutputAsync("error: simulated CLI exit 1\n", true);
      }
      co_return sdk::CreateProjectResult{
          .succeeded = false,
          .error_message = "Simulated CLI failure",
      };
    }

    const auto parent_local = UriToLocalPath(request.parent_directory_uri);
    if (!parent_local) {
      co_return sdk::CreateProjectResult{
          .succeeded = false,
          .error_message = "Invalid parent directory URI",
      };
    }

    const std::filesystem::path target_dir = std::filesystem::path(*parent_local) / request.project_name;
    const std::filesystem::path main_cpp = target_dir / "src" / "main.cpp";
    WriteTextFile(main_cpp, "int main() { return 0; }\n");

    if (output) {
      co_await output->OnOutputAsync("Created " + main_cpp.generic_string() + "\n", false);
    }

    co_return sdk::CreateProjectResult{
        .succeeded = true,
        .created_directory_uri = LocalPathToUri(target_dir.string()),
        .open_file_uris = {LocalPathToUri(main_cpp.string())},
    };
  }

  std::string LastLocaleTag() const {
    std::lock_guard lock(mutex_);
    return last_locale_tag_;
  }

  int ListCalls() const {
    std::lock_guard lock(mutex_);
    return list_calls_;
  }

  int CreateCalls() const {
    std::lock_guard lock(mutex_);
    return create_calls_;
  }

  std::optional<sdk::CreateProjectRequest> LastRequest() const {
    std::lock_guard lock(mutex_);
    return last_request_;
  }

private:
  mutable std::mutex mutex_;
  std::vector<sdk::ProjectTemplateDescriptor> templates_;
  std::string last_locale_tag_;
  int list_calls_ = 0;
  int create_calls_ = 0;
  std::optional<sdk::CreateProjectRequest> last_request_;
};

View ProjectTemplatesTestHost() { return IdeWorkbench(); }

} // namespace

int main() try {
  const auto suffix = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  const std::filesystem::path temp_root =
      std::filesystem::temp_directory_path() / ("huxerui_ide_proj_tmpl_test_" + suffix);
  const std::filesystem::path storage_dir = temp_root / "storage";
  const std::filesystem::path projects_parent = temp_root / "projects";
  std::filesystem::create_directories(storage_dir);
  std::filesystem::create_directories(projects_parent);

  std::shared_ptr<IdeRuntime> runtime;
  std::optional<TaskScope> app_scope;
  const Application app{
      ProjectTemplatesTestHost,
      AppOptions{
          .window = {.title = "ProjectTemplatesTest", .initial_size = {1280.0F, 820.0F}},
          .show_debug_overlay = false,
          .application_hooks = {
              Install(IdeOptions{
                  .app_name = "Nib",
                  .storage_directory_override = File(storage_dir.string()),
                  .modules = {[&](IdeRuntime& rt) { runtime = rt.shared_from_this(); }},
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
  ui.Pump(std::chrono::milliseconds(30));

  EXPECT(runtime != nullptr && app_scope.has_value());
  if (!runtime || !app_scope) {
    return 1;
  }

  // 1. Zero providers initially: command context is false and WelcomeSurface hides the New Project card.
  EXPECT(!runtime->ProjectTemplates()->HasProviders());
  EXPECT(!runtime->ProjectTemplates()->Snapshot().has_providers);
  EXPECT(!runtime->Commands()->ContextSnapshot().IsTruthy("hasProjectTemplates"));
  EXPECT(!runtime->Commands()->Execute("ide.file.newProject"));
  EXPECT(!ui.Find(testing::UiSelector::Key("welcome-new-project-card")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Text("New File")).Exists());

  // 2. Register two providers with overlapping template priorities to test sorting, locale pass-through,
  //    reactive WelcomeSurface update, and UnregisterPlugin cleanup.
  sdk::ProjectTemplateDescriptor tmpl_high{
      .id = "alpha.high",
      .name = "Alpha App",
      .category = "C++",
      .description = "Primary mock application template",
      .icon_id = "terminal",
      .tags = {"C++23", "App"},
      .priority = 95,
      .default_project_name = "demo_app",
      .options = {
          sdk::ProjectTemplateOption{
              .id = "enable_tests",
              .label = "Include Tests",
              .kind = sdk::ProjectTemplateOptionKind::Bool,
              .default_value = "false",
          },
          sdk::ProjectTemplateOption{
              .id = "std",
              .label = "C++ Standard",
              .kind = sdk::ProjectTemplateOptionKind::Choice,
              .default_value = "20",
              .choices = {{"17", "C++17"}, {"20", "C++20"}, {"23", "C++23"}},
          },
          sdk::ProjectTemplateOption{
              .id = "platforms",
              .label = "Platforms",
              .kind = sdk::ProjectTemplateOptionKind::MultiChoice,
              .default_value = "windows",
              .choices = {{"windows", "Windows"}, {"linux", "Linux"}, {"macos", "macOS"}},
          },
          sdk::ProjectTemplateOption{
              .id = "namespace",
              .label = "Namespace",
              .description = "Optional root namespace",
              .kind = sdk::ProjectTemplateOptionKind::Text,
              .default_value = "",
              .advanced = true,
          },
      },
  };
  sdk::ProjectTemplateDescriptor tmpl_fail{
      .id = "alpha.fail",
      .name = "Alpha Failing",
      .category = "C++",
      .description = "Always returns a simulated CLI error",
      .priority = 40,
      .default_project_name = "broken_app",
  };
  sdk::ProjectTemplateDescriptor tmpl_beta{
      .id = "beta.mid",
      .name = "Beta Library",
      .category = "Library",
      .description = "Higher provider priority tie-breaker",
      .tags = {"Lib"},
      .priority = 95,
      .default_project_name = "beta_lib",
  };

  auto alpha_provider = std::make_shared<MockProjectTemplateProvider>(std::vector{tmpl_high, tmpl_fail});
  auto beta_provider = std::make_shared<MockProjectTemplateProvider>(std::vector{tmpl_beta});

  runtime->ProjectTemplates()->RegisterProvider(
      ProjectTemplateProviderDescriptor{
          .provider_id = "mock.alpha",
          .display_name = "Alpha Plugin",
          .priority = 80,
          .plugin_id = "plugin.alpha",
      },
      alpha_provider
  );
  runtime->ProjectTemplates()->RegisterProvider(
      ProjectTemplateProviderDescriptor{
          .provider_id = "mock.beta",
          .display_name = "Beta Plugin",
          .priority = 90,
          .plugin_id = "plugin.beta",
      },
      beta_provider
  );

  EXPECT(runtime->ProjectTemplates()->HasProviders());
  EXPECT(runtime->Commands()->ContextSnapshot().IsTruthy("hasProjectTemplates"));
  EXPECT(WaitForCondition(ui, [&] {
    return ui.Find(testing::UiSelector::Key("welcome-new-project-card")).Exists();
  }));

  std::atomic<bool> refresh_done{false};
  app_scope->Launch([&]() -> Task<void> {
    auto snap = co_await runtime->ProjectTemplates()->RefreshTemplatesAsync("zh-CN");
    EXPECT(snap.loaded_locale_tag == "zh-CN");
    EXPECT(snap.templates.size() == 3U);
    if (snap.templates.size() == 3U) {
      // Tie-breaker: beta.mid (template 95, provider 90) > alpha.high (95, 80) > alpha.fail (40, 80).
      EXPECT(snap.templates[0].key == "mock.beta::beta.mid");
      EXPECT(snap.templates[1].key == "mock.alpha::alpha.high");
      EXPECT(snap.templates[2].key == "mock.alpha::alpha.fail");
    }
    refresh_done = true;
  });
  EXPECT(WaitForCondition(ui, [&] { return refresh_done.load(); }));
  EXPECT(alpha_provider->LastLocaleTag() == "zh-CN");
  EXPECT(beta_provider->LastLocaleTag() == "zh-CN");

  // UnregisterPlugin removes only plugin.beta's provider and cached templates.
  EXPECT(runtime->ProjectTemplates()->UnregisterPlugin("plugin.beta") == 1U);
  EXPECT(runtime->ProjectTemplates()->RegisteredProviders().size() == 1U);
  EXPECT(runtime->ProjectTemplates()->Snapshot().templates.size() == 2U);

  // 3. Tap WelcomeSurface's New Project card -> opens New Project Wizard modal.
  ui.Find(testing::UiSelector::Key("welcome-new-project-card")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    return ui.Find(testing::UiSelector::Key("new-project-dialog")).Exists() &&
           ui.Find(testing::UiSelector::Key("new-proj-tmpl-mock.alpha::alpha.high")).Exists() &&
           ui.Find(testing::UiSelector::Key("new-proj-name-input")).Exists();
  }));

  // Search box filters the template list cleanly and restores when cleared.
  {
    auto search = ui.Find(testing::UiSelector::Key("new-proj-search"));
    search.Tap();
    search.ReplaceText("Failing");
    EXPECT(WaitForCondition(ui, [&] {
      return !ui.Find(testing::UiSelector::Key("new-proj-tmpl-mock.alpha::alpha.high")).Exists() &&
             ui.Find(testing::UiSelector::Key("new-proj-tmpl-mock.alpha::alpha.fail")).Exists();
    }));
    search.ReplaceText("");
    EXPECT(WaitForCondition(ui, [&] {
      return ui.Find(testing::UiSelector::Key("new-proj-tmpl-mock.alpha::alpha.high")).Exists();
    }));
  }

  // Select alpha.high explicitly and set parent location to our temp directory.
  ui.Find(testing::UiSelector::Key("new-proj-tmpl-mock.alpha::alpha.high")).Tap();
  ui.Pump(std::chrono::milliseconds(30));
  {
    auto loc_input = ui.Find(testing::UiSelector::Key("new-proj-location-input"));
    loc_input.Tap();
    loc_input.ReplaceText(projects_parent.generic_string());
  }

  // Validation guard 1: invalid name ("bad/name") blocks creation.
  {
    auto name_input = ui.Find(testing::UiSelector::Key("new-proj-name-input"));
    name_input.Tap();
    name_input.ReplaceText("bad/name");
  }
  ui.Pump(std::chrono::milliseconds(30));
  EXPECT(!ui.Find(testing::UiSelector::Key("new-proj-create-btn")).One().enabled);
  EXPECT(alpha_provider->CreateCalls() == 0);

  // Validation guard 2: existing non-empty target directory blocks creation.
  WriteTextFile(projects_parent / "existing_proj" / "README.md", "occupied\n");
  {
    auto name_input = ui.Find(testing::UiSelector::Key("new-proj-name-input"));
    name_input.Tap();
    name_input.ReplaceText("existing_proj");
  }
  ui.Pump(std::chrono::milliseconds(30));
  EXPECT(!ui.Find(testing::UiSelector::Key("new-proj-create-btn")).One().enabled);

  // Fill valid name and exercise Bool, Choice, MultiChoice, and Advanced Text options.
  {
    auto name_input = ui.Find(testing::UiSelector::Key("new-proj-name-input"));
    name_input.Tap();
    name_input.ReplaceText("created_app");
  }
  ui.Pump(std::chrono::milliseconds(30));
  EXPECT(ui.Find(testing::UiSelector::Key("new-proj-create-btn")).One().enabled);

  ui.Find(testing::UiSelector::Key("new-proj-opt-enable_tests")).Tap();
  ui.Find(testing::UiSelector::Key("new-proj-opt-std-23")).Tap();
  ui.Find(testing::UiSelector::Key("new-proj-opt-platforms-linux")).Tap();
  ui.Find(testing::UiSelector::Key("new-proj-advanced-toggle")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    return ui.Find(testing::UiSelector::Key("new-proj-opt-namespace")).Exists();
  }));
  {
    auto ns_input = ui.Find(testing::UiSelector::Key("new-proj-opt-namespace"));
    ns_input.Tap();
    ns_input.ReplaceText("acme");
  }
  ui.Pump(std::chrono::milliseconds(30));

  // Click Create -> creates files, streams logs, saves last parent dir, closes dialog, switches workspace, opens main.cpp!
  ui.Find(testing::UiSelector::Key("new-proj-create-btn")).Tap();
  const std::filesystem::path expected_dir = projects_parent / "created_app";
  const std::string expected_dir_uri = LocalPathToUri(expected_dir.string());
  const std::string expected_main_uri = LocalPathToUri((expected_dir / "src" / "main.cpp").string());

  EXPECT(WaitForCondition(ui, [&] {
    return !ui.Find(testing::UiSelector::Key("new-project-dialog")).Exists() &&
           runtime->Workspace()->Snapshot().active_folder_uri == expected_dir_uri &&
           runtime->Documents()->ActiveUri() == expected_main_uri;
  }, 400));

  EXPECT(alpha_provider->CreateCalls() == 1);
  if (const auto req = alpha_provider->LastRequest()) {
    EXPECT(req->template_id == "alpha.high");
    EXPECT(req->project_name == "created_app");
    EXPECT(req->option_values.at("enable_tests") == "true");
    EXPECT(req->option_values.at("std") == "23");
    EXPECT(req->option_values.at("platforms") == "windows,linux");
    EXPECT(req->option_values.at("namespace") == "acme");
  } else {
    EXPECT(false);
  }

  // Streaming output lines were captured on ProjectTemplateManagerSnapshot.
  {
    const auto snap = runtime->ProjectTemplates()->Snapshot();
    bool saw_scaffolding = false;
    for (const auto& ln : snap.log_lines) {
      if (ln.find("Scaffolding created_app") != std::string::npos) {
        saw_scaffolding = true;
      }
    }
    EXPECT(saw_scaffolding);
  }

  // 4. Open wizard via command `ide.file.newProject` and test failure log + Back + Cancel flow.
  EXPECT(runtime->Commands()->Execute("ide.file.newProject"));
  EXPECT(WaitForCondition(ui, [&] {
    return ui.Find(testing::UiSelector::Key("new-project-dialog")).Exists() &&
           ui.Find(testing::UiSelector::Key("new-proj-tmpl-mock.alpha::alpha.fail")).Exists();
  }));
  // Persisted parent directory should already be prefilled in the Location input.
  EXPECT(WaitForCondition(ui, [&] {
    const auto loc_val = ui.Find(testing::UiSelector::Key("new-proj-location-input")).One().value;
    return loc_val.has_value() && *loc_val == projects_parent.generic_string();
  }));

  ui.Find(testing::UiSelector::Key("new-proj-tmpl-mock.alpha::alpha.fail")).Tap();
  ui.Pump(std::chrono::milliseconds(30));
  EXPECT(ui.Find(testing::UiSelector::Key("new-proj-create-btn")).One().enabled);
  ui.Find(testing::UiSelector::Key("new-proj-create-btn")).Tap();

  EXPECT(WaitForCondition(ui, [&] {
    return ui.Find(testing::UiSelector::Key("new-proj-log-view")).Exists() &&
           ui.Find(testing::UiSelector::Key("new-proj-back-btn")).Exists();
  }));
  ui.Find(testing::UiSelector::Key("new-proj-back-btn")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    return ui.Find(testing::UiSelector::Key("new-proj-create-btn")).Exists();
  }));
  ui.Find(testing::UiSelector::Key("new-proj-cancel-btn")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    return !ui.Find(testing::UiSelector::Key("new-project-dialog")).Exists();
  }));

  // Clean unregister toggles context back off.
  EXPECT(runtime->ProjectTemplates()->UnregisterProvider("mock.alpha"));
  EXPECT(!runtime->ProjectTemplates()->HasProviders());
  EXPECT(!runtime->Commands()->ContextSnapshot().IsTruthy("hasProjectTemplates"));

  std::atomic<bool> shutdown_done{false};
  app_scope->Launch([&]() -> Task<void> {
    co_await runtime->ShutdownAsync();
    shutdown_done = true;
  });
  EXPECT(WaitForCondition(ui, [&] { return shutdown_done.load(); }));

  std::error_code ec;
  std::filesystem::remove_all(temp_root, ec);

  if (g_failures > 0) {
    std::cerr << g_failures << " failure(s) in test_project_templates\n";
    return 1;
  }
  std::cout << "test_project_templates PASSED\n";
  return 0;
} catch (const std::exception& ex) {
  std::cerr << "Unhandled exception in test_project_templates: " << ex.what() << "\n";
  return 1;
}
