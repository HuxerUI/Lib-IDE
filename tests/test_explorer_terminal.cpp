#include <huxerui/huxerui.h>
#include <huxerui/ide.h>
#include <huxerui/testing/ui_test.h>

#include "../src/core/runtime_internal.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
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

std::string ReadTextFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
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

[[huxerui::composable]]
View ExplorerTerminalTestHost() {
  return IdeWorkbench();
}

} // namespace

int main() {
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto root = std::filesystem::temp_directory_path() / ("huxerui_ide_exp_term_" + std::to_string(nonce));
  const auto ws_dir = root / "workspace";
  const auto storage_dir = root / "storage";
  std::filesystem::create_directories(ws_dir);
  std::filesystem::create_directories(storage_dir);

  WriteTextFile(ws_dir / ".gitignore", "build/\n*.log\n");
  WriteTextFile(ws_dir / "src" / "main.cpp", "int main() {\n  return 0;\n}\n");
  WriteTextFile(ws_dir / "src" / "nested" / "util.h", "int util();\n");
  WriteTextFile(ws_dir / "build" / "artifact.o", "obj");
  WriteTextFile(ws_dir / "debug.log", "ignored log");

  // Unit tests for terminal file:line:col link detection.
  {
    const std::string ws_str = ws_dir.string();
    const std::string main_uri = LocalPathToUri((ws_dir / "src" / "main.cpp").lexically_normal().string());

    const std::string line_clang = "  src/main.cpp:2:5: error: expected ';'";
    const auto hit1 = ide::detail::DetectTerminalFileLinkInLine(line_clang, 6, ws_str, ws_str);
    EXPECT(hit1.has_value());
    if (hit1) {
      EXPECT(hit1->uri == main_uri);
      EXPECT(hit1->line0 == 1U);
      EXPECT(hit1->col0 == 4U);
    }

    const std::string line_msvc = "src/main.cpp(3,2): warning C4100";
    const auto hit2 = ide::detail::DetectTerminalFileLinkInLine(line_msvc, 4, ws_str, ws_str);
    EXPECT(hit2.has_value());
    if (hit2) {
      EXPECT(hit2->uri == main_uri);
      EXPECT(hit2->line0 == 2U);
      EXPECT(hit2->col0 == 1U);
    }

    const std::string line_abs = (ws_dir / "src" / "main.cpp").string() + ":2";
    const auto hit3 = ide::detail::DetectTerminalFileLinkInLine(line_abs, 2, {}, ws_str);
    EXPECT(hit3.has_value() && hit3->uri == main_uri && hit3->line0 == 1U && hit3->col0 == 0U);

    // Must decline HTTP(S) URLs so built-in Terminal URL detection handles them.
    const std::string line_url = "Docs at https://example.com/path:443/index.html";
    EXPECT(!ide::detail::DetectTerminalFileLinkInLine(line_url, 12, ws_str, ws_str).has_value());

    // Must decline non-existent file paths to prevent false positives.
    const std::string line_missing = "nonexistent/foo.cpp:12:3";
    EXPECT(!ide::detail::DetectTerminalFileLinkInLine(line_missing, 5, ws_str, ws_str).has_value());
  }

  std::shared_ptr<IdeRuntime> runtime;
  std::optional<TaskScope> app_scope;
  const Application app{
      ExplorerTerminalTestHost,
      AppOptions{
          .application_hooks = {
              Install(IdeOptions{
                  .app_name = "ExplorerTerminalTest",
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

  // Verify new Batch 3 settings defaults and scopes.
  EXPECT(runtime->Settings()->GetBool("explorer.dimIgnoredFiles", false) == true);
  EXPECT(runtime->Settings()->GetFloat("terminal.fontSize", 0.0) == 12.5);
  EXPECT(runtime->Settings()->GetString("terminal.defaultShell", "x").empty());
  EXPECT(runtime->Settings()->GetInt("terminal.scrollbackLines", 0) == 10000);
  if (const auto desc = runtime->Settings()->FindDescriptor("terminal.defaultShell")) {
    EXPECT(desc->scope == SettingScope::Application);
  } else {
    EXPECT(false);
  }

  // Open workspace and exercise VFS CopyToAsync / MoveToAsync (local + memory://) and Git ignored paths.
  std::atomic<bool> vfs_and_git_done{false};
  app_scope->Launch([&]() -> Task<void> {
    auto opened = co_await runtime->OpenLocalDirectoryAsync(ws_dir.string());
    EXPECT(opened.Succeeded());

    // Local file CopyToAsync + MoveToAsync + self-copy guard + AlreadyExists guard.
    auto src_dir = (co_await runtime->Vfs()->ResolveAsync(LocalPathToUri((ws_dir / "src").string()))).Value();
    auto main_vf = (co_await runtime->Vfs()->ResolveAsync(LocalPathToUri((ws_dir / "src" / "main.cpp").string()))).Value();
    auto nested_vf = (co_await runtime->Vfs()->ResolveAsync(LocalPathToUri((ws_dir / "src" / "nested").string()))).Value();
    EXPECT(src_dir && main_vf && nested_vf);

    auto copied_file = co_await main_vf->CopyToAsync(src_dir, "main copy.cpp");
    EXPECT(copied_file.Succeeded());
    EXPECT(ReadTextFile(ws_dir / "src" / "main copy.cpp") == "int main() {\n  return 0;\n}\n");

    auto dup_err = co_await main_vf->CopyToAsync(src_dir, "main copy.cpp");
    EXPECT(!dup_err.Succeeded() && dup_err.Error().code == IoErrorCode::AlreadyExists);

    auto self_copy_err = co_await src_dir->CopyToAsync(nested_vf, "loop");
    EXPECT(!self_copy_err.Succeeded());

    // Recursive directory copy & move.
    auto copied_dir = co_await nested_vf->CopyToAsync(src_dir, "nested_copy");
    EXPECT(copied_dir.Succeeded());
    EXPECT(ReadTextFile(ws_dir / "src" / "nested_copy" / "util.h") == "int util();\n");

    auto dest_dir = (co_await src_dir->CreateChildDirectoryAsync("moved_target")).Value();
    EXPECT(dest_dir != nullptr);
    auto moved_file = co_await copied_file.Value()->MoveToAsync(dest_dir, "relocated.cpp");
    EXPECT(moved_file.Succeeded());
    EXPECT(!std::filesystem::exists(ws_dir / "src" / "main copy.cpp"));
    EXPECT(ReadTextFile(ws_dir / "src" / "moved_target" / "relocated.cpp") == "int main() {\n  return 0;\n}\n");

    // Memory VFS recursive copy & move.
    auto mem = runtime->Vfs()->Memory();
    auto m_dir = mem->PutDirectory("pkg");
    (void)mem->PutFile("pkg/a.txt", "hello-mem");
    auto m_dst = mem->PutDirectory("out");
    auto m_copied = co_await m_dir->CopyToAsync(m_dst, "pkg_copy");
    EXPECT(m_copied.Succeeded());
    auto m_read = co_await runtime->Vfs()->ResolveAsync("memory:///out/pkg_copy/a.txt");
    EXPECT(m_read.Succeeded());
    if (m_read.Succeeded()) {
      auto txt = co_await m_read.Value()->ReadTextAsync();
      EXPECT(txt.Succeeded() && txt.Value() == "hello-mem");
    }
    auto m_moved = co_await m_copied.Value()->MoveToAsync(m_dst, "pkg_moved");
    EXPECT(m_moved.Succeeded());
    auto old_exists = co_await runtime->Vfs()->ExistsAsync("memory:///out/pkg_copy/a.txt");
    auto new_exists = co_await runtime->Vfs()->ExistsAsync("memory:///out/pkg_moved/a.txt");
    EXPECT(old_exists.Succeeded() && !old_exists.Value());
    EXPECT(new_exists.Succeeded() && new_exists.Value());

    // Git .gitignore ignored_paths detection.
    if (IdeGitService::IsSupported()) {
      auto init = co_await runtime->Git()->InitRepositoryAsync(File(ws_dir.string()));
      EXPECT(init.Succeeded() && init->is_repository);
      if (init.Succeeded()) {
        const auto& ignored = init->ignored_paths;
        EXPECT(std::find(ignored.begin(), ignored.end(), "build") != ignored.end());
        EXPECT(std::find(ignored.begin(), ignored.end(), "debug.log") != ignored.end());
        for (const auto& ch : init->changes) {
          EXPECT(ch.path != "build" && ch.path != "build/artifact.o" && ch.path != "debug.log");
        }
      }
    }

    vfs_and_git_done = true;
  });
  EXPECT(WaitForCondition(ui, [&] { return vfs_and_git_done.load(); }, 300));

  // Explorer New File modal dialog: inline validation retains dialog, nested relative path creates parent dirs.
  runtime->Workbench()->ShowPanel("ide.explorer", false);
  EXPECT(WaitForCondition(ui, [&] { return ui.Find(testing::UiSelector::Key("explorer-new-file-btn")).Exists(); }));
  ui.Find(testing::UiSelector::Key("explorer-new-file-btn")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    return ui.Find(testing::UiSelector::Key("explorer-action-dialog")).Exists() &&
           ui.Find(testing::UiSelector::Key("explorer-action-input")).Exists() &&
           ui.Find(testing::UiSelector::Key("explorer-action-confirm")).Exists();
  }));
  {
    auto input = ui.Find(testing::UiSelector::Key("explorer-action-input"));
    input.Tap();
    input.ReplaceText("../invalid.txt");
  }
  ui.Find(testing::UiSelector::Key("explorer-action-confirm")).Tap();
  ui.Pump(std::chrono::milliseconds(40));
  EXPECT(ui.Find(testing::UiSelector::Key("explorer-action-dialog")).Exists());
  {
    auto input = ui.Find(testing::UiSelector::Key("explorer-action-input"));
    input.Tap();
    input.ReplaceText("nested_modal/created.h");
  }
  ui.Find(testing::UiSelector::Key("explorer-action-confirm")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    return !ui.Find(testing::UiSelector::Key("explorer-action-dialog")).Exists() &&
           std::filesystem::exists(ws_dir / "nested_modal" / "created.h");
  }));

  // Reveal in Explorer: hides Explorer first, then reveals deeply nested unexpanded file `src/nested/util.h`,
  // confirming Explorer reopens, loads & expands all ancestor folders, and selects the file (including repeat call).
  runtime->Workbench()->HideZone(PanelZone::Left);
  ui.Pump(std::chrono::milliseconds(30));
  EXPECT(!runtime->Workbench()->IsZoneVisible(PanelZone::Left));
  const std::string deep_uri = LocalPathToUri((ws_dir / "src" / "nested" / "util.h").string());
  runtime->Workbench()->RevealInExplorer(deep_uri);
  EXPECT(WaitForCondition(ui, [&] {
    return runtime->Workbench()->IsZoneVisible(PanelZone::Left) &&
           ui.Find(testing::UiSelector::Key("explorer-root-header")).Exists() &&
           ui.Find(testing::UiSelector::Key("exp-node-" + deep_uri)).Exists();
  }, 300));
  // Collapse all folders, then repeat RevealInExplorer on the same URI: must re-expand and locate it again.
  ui.Find(testing::UiSelector::Key("explorer-collapse-all-btn")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    return !ui.Find(testing::UiSelector::Key("exp-node-" + deep_uri)).Exists();
  }));
  runtime->Workbench()->RevealInExplorer(deep_uri);
  EXPECT(WaitForCondition(ui, [&] {
    return ui.Find(testing::UiSelector::Key("exp-node-" + deep_uri)).Exists();
  }, 300));

#if defined(HUXERUI_IDE_HAS_TERMINAL)
  // Integrated Terminal: Open in Directory -> mounts panel, spawns session, search bar, clear, restart, send text.
  ide::detail::RuntimeInternal::RequestOpenTerminalInDirectory(*runtime, (ws_dir / "src").string());
  EXPECT(WaitForCondition(ui, [&] {
    return runtime->Workbench()->IsZoneVisible(PanelZone::Bottom) &&
           runtime->Workbench()->ActivePanelInZone(PanelZone::Bottom) == "ide.terminal" &&
           ui.Find(testing::UiSelector::Key("ide-terminal-panel")).Exists() &&
           ui.Find(testing::UiSelector::Key("term-tab-1")).Exists() &&
           ui.Find(testing::UiSelector::Key("term-tab-empty-space")).Exists() &&
           ui.Find(testing::UiSelector::Key("term-search-toggle")).Exists() &&
           ui.Find(testing::UiSelector::Key("term-clear-btn")).Exists() &&
           ui.Find(testing::UiSelector::Key("term-restart-btn")).Exists();
  }, 300));

  // Toggle Terminal search bar open and closed cleanly.
  ui.Find(testing::UiSelector::Key("term-search-toggle")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    return ui.Find(testing::UiSelector::Key("term-search-bar")).Exists() &&
           ui.Find(testing::UiSelector::Key("term-search-input")).Exists() &&
           ui.Find(testing::UiSelector::Key("term-search-case")).Exists() &&
           ui.Find(testing::UiSelector::Key("term-search-word")).Exists();
  }));
  ui.Find(testing::UiSelector::Key("term-search-close")).Tap();
  EXPECT(WaitForCondition(ui, [&] { return !ui.Find(testing::UiSelector::Key("term-search-bar")).Exists(); }));

  // Send text, clear, and restart active session cleanly.
  ide::detail::RuntimeInternal::RequestSendTextToTerminal(*runtime, "echo terminal_ok", true);
  ui.Pump(std::chrono::milliseconds(80));
  ui.Find(testing::UiSelector::Key("term-clear-btn")).Tap();
  ui.Pump(std::chrono::milliseconds(40));
  ui.Find(testing::UiSelector::Key("term-restart-btn")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    return ui.Find(testing::UiSelector::Key("term-view-1-2")).Exists();
  }, 200));

  // Live font size setting change propagates without error.
  EXPECT(runtime->Settings()->Set("terminal.fontSize", 14.0));
  ui.Pump(std::chrono::milliseconds(30));

  // Close terminal panel cleanly so shell child process exits before teardown.
  ui.Find(testing::UiSelector::Key("term-kill-btn")).Tap();
  ui.Pump(std::chrono::milliseconds(50));
#endif

  std::error_code ec;
  std::filesystem::remove_all(root, ec);

  if (g_failures > 0) {
    std::cerr << g_failures << " failure(s) in ide_test_explorer_terminal\n";
    return 1;
  }
  std::cout << "ide_test_explorer_terminal PASSED\n";
  return 0;
}
