#include <huxerui/huxerui.h>
#include <huxerui/ide.h>
#include <huxerui/testing/ui_test.h>

#include "../src/core/editorconfig.h"
#include "../src/core/runtime_internal.h"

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

bool WaitForCondition(testing::UiTest& ui, const std::function<bool()>& pred, int max_ticks = 250) {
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

void RunEditorConfigUnitTests() {
  using namespace huxerui::ide::detail;

  // Glob matching rules: *, **, ?, [seq], [!seq], {a,b}, {1..5}, basename vs path.
  EXPECT(MatchEditorConfigGlob("*.cpp", "src/main.cpp"));
  EXPECT(!MatchEditorConfigGlob("*.cpp", "src/main.h"));
  EXPECT(MatchEditorConfigGlob("*.{h,hpp,cpp}", "include/foo.hpp"));
  EXPECT(!MatchEditorConfigGlob("*.{h,hpp,cpp}", "include/foo.c"));
  EXPECT(MatchEditorConfigGlob("src/*.cpp", "src/main.cpp"));
  EXPECT(!MatchEditorConfigGlob("src/*.cpp", "src/sub/main.cpp"));
  EXPECT(MatchEditorConfigGlob("src/**/*.cpp", "src/sub/deep/main.cpp"));
  EXPECT(MatchEditorConfigGlob("src/**/*.cpp", "src/main.cpp"));
  EXPECT(MatchEditorConfigGlob("file?.txt", "dir/fileA.txt"));
  EXPECT(!MatchEditorConfigGlob("file?.txt", "dir/fileAB.txt"));
  EXPECT(MatchEditorConfigGlob("item[12].txt", "item2.txt"));
  EXPECT(!MatchEditorConfigGlob("item[!12].txt", "item2.txt"));
  EXPECT(MatchEditorConfigGlob("item[!12].txt", "item3.txt"));
  EXPECT(MatchEditorConfigGlob("part{1..5}.md", "docs/part3.md"));
  EXPECT(!MatchEditorConfigGlob("part{1..5}.md", "docs/part9.md"));

  // Parsing: BOM, comments, indent_size=tab, unset, end_of_line.
  {
    const std::string ec_text =
        "\xEF\xBB\xBF"
        "# Top-level config\n"
        "root = true\n"
        "\n"
        "[*]\n"
        "indent_style = space\n"
        "indent_size = 2\n"
        "end_of_line = lf\n"
        "trim_trailing_whitespace = true\n"
        "insert_final_newline = true\n"
        "\n"
        "[*.md]\n"
        "trim_trailing_whitespace = unset\n"
        "\n"
        "[Makefile]\n"
        "indent_style = tab\n"
        "tab_width = 8\n"
        "indent_size = tab\n"
        "end_of_line = crlf\n";

    EditorConfigProperties md_props;
    const bool is_root = ApplyEditorConfigText(ec_text, "README.md", md_props);
    EXPECT(is_root);
    EXPECT(md_props.insert_spaces == true);
    EXPECT(md_props.tab_size == 2);
    EXPECT(!md_props.trim_trailing_whitespace.has_value());
    EXPECT(md_props.insert_final_newline == true);
    EXPECT(md_props.line_ending == LineEnding::Lf);

    EditorConfigProperties mk_props;
    (void)ApplyEditorConfigText(ec_text, "Makefile", mk_props);
    EXPECT(mk_props.insert_spaces == false);
    EXPECT(mk_props.tab_size == 8);
    EXPECT(mk_props.line_ending == LineEnding::Crlf);
  }

  // Multi-directory hierarchy with root = true boundary.
  {
    const auto tmp = std::filesystem::temp_directory_path() /
                     ("huxerui_ide_ec_test_" +
                      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(tmp / "outer" / "ws" / "src");
    WriteTextFile(tmp / "outer" / ".editorconfig",
                  "[*]\n"
                  "indent_size = 7\n");
    WriteTextFile(tmp / "outer" / "ws" / ".editorconfig",
                  "root = true\n"
                  "[*]\n"
                  "indent_style = space\n"
                  "indent_size = 2\n"
                  "insert_final_newline = true\n");
    WriteTextFile(tmp / "outer" / "ws" / "src" / ".editorconfig",
                  "[*.cpp]\n"
                  "indent_size = 4\n");

    const EditorConfigProperties cpp =
        ResolveEditorConfigForLocalPath((tmp / "outer" / "ws" / "src" / "app.cpp").string());
    EXPECT(cpp.insert_spaces == true);
    EXPECT(cpp.tab_size == 4);
    EXPECT(cpp.insert_final_newline == true);

    const EditorConfigProperties txt =
        ResolveEditorConfigForLocalPath((tmp / "outer" / "ws" / "src" / "notes.txt").string());
    EXPECT(txt.tab_size == 2); // Stopped at root = true; outer indent_size = 7 ignored.

    std::filesystem::remove_all(tmp);
  }
}

void RunWorkspaceSettingsAndConflictUiTests() {
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto root = std::filesystem::temp_directory_path() / ("huxerui_ide_ws_settings_" + std::to_string(nonce));
  const auto storage_dir = root / "storage";
  const auto ws_a = root / "ws_a";
  const auto ws_b = root / "ws_b";
  std::filesystem::create_directories(storage_dir);
  std::filesystem::create_directories(ws_a / "src");
  std::filesystem::create_directories(ws_b);

  WriteTextFile(ws_a / ".editorconfig",
                "root = true\n"
                "[*.cpp]\n"
                "indent_style = space\n"
                "indent_size = 4\n"
                "trim_trailing_whitespace = true\n"
                "insert_final_newline = true\n"
                "\n"
                "[Makefile]\n"
                "indent_style = tab\n"
                "tab_width = 8\n");
  WriteTextFile(ws_a / ".nib" / "settings.json",
                "{\n"
                "  \"editor.wordWrap\": true,\n"
                "  \"custom.futurePlugin\": \"keep-me\"\n"
                "}\n");
  WriteTextFile(ws_a / "src" / "main.cpp", "int main() { return 0; }\n");
  WriteTextFile(ws_a / "Makefile", "all:\n\t@echo hi\n");
  WriteTextFile(ws_b / "hello.txt", "hello\n");

  std::shared_ptr<IdeRuntime> runtime;
  std::optional<TaskScope> app_scope;
  const Application app{
      []() -> View { return IdeWorkbench(); },
      AppOptions{
          .application_hooks = {
              Install(IdeOptions{
                  .app_name = "WorkspaceSettingsTest",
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
  EXPECT(runtime != nullptr);
  EXPECT(app_scope.has_value());
  if (!runtime || !app_scope) {
    std::filesystem::remove_all(root);
    return;
  }

  auto scope = app_scope;
  EXPECT(!runtime->Settings()->HasWorkspaceScope());

  // Open workspace A -> loads .nib/settings.json and activates Workspace scope.
  bool ws_a_opened = false;
  scope->Launch([&]() -> Task<void> {
    auto res = co_await runtime->OpenLocalDirectoryAsync(ws_a.string());
    ws_a_opened = res.Succeeded();
  });
  EXPECT(WaitForCondition(ui, [&] { return ws_a_opened; }));
  EXPECT(runtime->Settings()->HasWorkspaceScope());

  // Verify two-tier precedence and Application-scope isolation.
  EXPECT(runtime->Settings()->GetBool("editor.wordWrap", false) == true);
  EXPECT(runtime->Settings()->HasOverride("editor.wordWrap", SettingTarget::Workspace));
  EXPECT(!runtime->Settings()->HasOverride("editor.wordWrap", SettingTarget::User));
  const auto user_wrap = runtime->Settings()->Get("editor.wordWrap", SettingTarget::User);
  EXPECT(user_wrap.has_value() && std::holds_alternative<bool>(*user_wrap) && !std::get<bool>(*user_wrap));
  EXPECT(!runtime->Settings()->Set("appearance.language", std::string("zh-Hans"), SettingTarget::Workspace));
  EXPECT(!runtime->Settings()->Set("keymap.preset", std::string("vscode"), SettingTarget::Workspace));

  // Verify unknown keys survive Workspace setting writes.
  EXPECT(runtime->Settings()->Set("editor.tabSize", std::int64_t{6}, SettingTarget::Workspace));
  EXPECT(WaitForCondition(ui, [&] {
    const std::string raw = ReadTextFile(ws_a / ".nib" / "settings.json");
    return raw.find("\"editor.tabSize\"") != std::string::npos && raw.find(": 6") != std::string::npos;
  }));
  {
    const std::string raw = ReadTextFile(ws_a / ".nib" / "settings.json");
    EXPECT(raw.find("\"custom.futurePlugin\"") != std::string::npos);
    EXPECT(raw.find("\"keep-me\"") != std::string::npos);
    EXPECT(raw.find("\"editor.wordWrap\"") != std::string::npos);
  }

  // Verify .editorconfig overrides effective format policy per file and respects editor.useEditorConfig.
  const std::string main_uri = LocalPathToUri((ws_a / "src" / "main.cpp").string());
  const std::string make_uri = LocalPathToUri((ws_a / "Makefile").string());
  {
    const auto cpp_pol = ide::detail::RuntimeInternal::EffectiveFormatPolicyForUri(*runtime, main_uri);
    EXPECT(cpp_pol.from_editorconfig);
    EXPECT(cpp_pol.tab_size == 4);
    EXPECT(cpp_pol.insert_spaces == true);
    EXPECT(cpp_pol.trim_trailing_whitespace == true);
    EXPECT(cpp_pol.insert_final_newline == true);

    const auto mk_pol = ide::detail::RuntimeInternal::EffectiveFormatPolicyForUri(*runtime, make_uri);
    EXPECT(mk_pol.from_editorconfig);
    EXPECT(mk_pol.tab_size == 8);
    EXPECT(mk_pol.insert_spaces == false);
  }
  EXPECT(runtime->Settings()->Set("editor.useEditorConfig", false, SettingTarget::Workspace));
  {
    const auto cpp_pol = ide::detail::RuntimeInternal::EffectiveFormatPolicyForUri(*runtime, main_uri);
    EXPECT(!cpp_pol.from_editorconfig);
    EXPECT(cpp_pol.tab_size == 6); // Falls back to Workspace editor.tabSize = 6.
  }
  EXPECT(runtime->Settings()->ModifiedCount(SettingTarget::Workspace) == 3U);
  EXPECT(runtime->Settings()->Reset("editor.useEditorConfig", SettingTarget::Workspace));
  EXPECT(runtime->Settings()->ModifiedCount(SettingTarget::Workspace) == 2U);

  // Settings UI: verify dedicated User | Workspace Tabs bar, path hint, and "Also modified in Workspace" badge.
  runtime->OpenSettingsTab("Editor");
  EXPECT(WaitForCondition(ui, [&] {
    return ui.Find(testing::UiSelector::Key("settings-scope-bar")).Exists() &&
           ui.Find(testing::UiSelector::Key("settings-scope-tabs")).Exists() &&
           ui.Find(testing::UiSelector::Key("ws-override-badge")).Exists() &&
           !ui.Find(testing::UiSelector::Key("settings-scope-path-hint")).Exists();
  }));
  // Switch to Workspace tab via native Tabs item and verify .nib/settings.json hint appears.
  EXPECT(ui.FindSemantics(testing::UiSemanticSelector::Role(SemanticRole::Tab)).Count() >= 2U);
  ui.Find(testing::UiSelector::Text("Workspace (2)")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    return ui.Find(testing::UiSelector::Key("settings-scope-path-hint")).Exists() &&
           ui.Find(testing::UiSelector::Key("settings-view")).Exists();
  }));
  (void)runtime->Documents()->Close("settings://preferences");
  ui.Pump(std::chrono::milliseconds(30));

  // Open src/main.cpp and verify save-time .editorconfig trim + final newline enforcement.
  bool main_opened = false;
  scope->Launch([&]() -> Task<void> {
    auto res = co_await runtime->Documents()->OpenUriAsync(main_uri);
    main_opened = res.Succeeded();
  });
  EXPECT(WaitForCondition(ui, [&] { return main_opened && runtime->Documents()->ActiveUri() == main_uri; }));
  ui.Pump(std::chrono::milliseconds(60));

  (void)runtime->Documents()->UpdateDocumentText(
      main_uri,
      std::string("int main() { return 1; }   "),
      {DocumentChange{.range = std::nullopt, .text = "int main() { return 1; }   "}},
      {}
  );
  ui.Pump(std::chrono::milliseconds(30));

  bool saved_ok = false;
  scope->Launch([&]() -> Task<void> {
    auto res = co_await runtime->SaveDocumentAsync(main_uri);
    saved_ok = res.Succeeded();
  });
  EXPECT(WaitForCondition(ui, [&] { return saved_ok; }));
  EXPECT(ReadTextFile(ws_a / "src" / "main.cpp") == "int main() { return 1; }\n");

  // Dirty document external change conflict bar: edit -> overwrite externally -> Compare Diff -> Reload.
  (void)runtime->Documents()->UpdateDocumentText(
      main_uri,
      std::string("int main() { return 2; }\n"),
      {DocumentChange{.range = std::nullopt, .text = "int main() { return 2; }\n"}},
      {}
  );
  ui.Pump(std::chrono::milliseconds(40));
  EXPECT(runtime->Documents()->Find(main_uri)->IsDirty());

  WriteTextFile(ws_a / "src" / "main.cpp", "int main() { return 99; }\n");
  EXPECT(WaitForCondition(ui, [&] {
    return ui.Find(testing::UiSelector::Key("editor-external-change-bar")).Exists() &&
           ui.Find(testing::UiSelector::Key("editor-ext-reload")).Exists() &&
           ui.Find(testing::UiSelector::Key("editor-ext-compare")).Exists() &&
           ui.Find(testing::UiSelector::Key("editor-ext-keep")).Exists();
  }, 400));

  // Click Compare Diff -> opens diff tab without losing dirty document.
  ui.Find(testing::UiSelector::Key("editor-ext-compare")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    return runtime->Documents()->ActiveUri() == NormalizeUri("diff://external/main.cpp");
  }));

  // Switch back to main.cpp and click Reload -> replaces buffer cleanly and dismisses banner.
  EXPECT(runtime->Documents()->SetActive(main_uri));
  EXPECT(WaitForCondition(ui, [&] {
    return ui.Find(testing::UiSelector::Key("editor-ext-reload")).Exists();
  }));
  ui.Find(testing::UiSelector::Key("editor-ext-reload")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    const auto d = runtime->Documents()->Find(main_uri);
    return d && !d->IsDirty() && !d->has_external_change &&
           !ui.Find(testing::UiSelector::Key("editor-external-change-bar")).Exists();
  }));
  const auto live_after_reload = ide::detail::RuntimeInternal::ReadLiveEditorText(*runtime, main_uri);
  EXPECT(live_after_reload.has_value() && *live_after_reload == "int main() { return 99; }\n");

  // External delete -> banner offers Save Again -> recreates file on disk.
  std::filesystem::remove(ws_a / "src" / "main.cpp");
  EXPECT(WaitForCondition(ui, [&] {
    return ui.Find(testing::UiSelector::Key("editor-ext-save-again")).Exists() &&
           ui.Find(testing::UiSelector::Key("editor-ext-close-tab")).Exists();
  }, 400));
  ui.Find(testing::UiSelector::Key("editor-ext-save-again")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    return std::filesystem::exists(ws_a / "src" / "main.cpp") &&
           !ui.Find(testing::UiSelector::Key("editor-external-change-bar")).Exists();
  }));
  EXPECT(ReadTextFile(ws_a / "src" / "main.cpp") == "int main() { return 99; }\n");

  // Switch to workspace B -> resets ws_a overrides and keeps .nib/settings.json lazy until modified.
  (void)runtime->Documents()->CloseAll(true);
  bool ws_b_opened = false;
  scope->Launch([&]() -> Task<void> {
    auto res = co_await runtime->OpenLocalDirectoryAsync(ws_b.string());
    ws_b_opened = res.Succeeded();
  });
  EXPECT(WaitForCondition(ui, [&] { return ws_b_opened; }));
  EXPECT(runtime->Settings()->HasWorkspaceScope());
  EXPECT(runtime->Settings()->GetBool("editor.wordWrap", false) == false);
  EXPECT(runtime->Settings()->GetInt("editor.tabSize", 2) == 2);
  EXPECT(!std::filesystem::exists(ws_b / ".nib" / "settings.json"));

  // Writing a workspace override lazily creates ws_b/.nib/settings.json.
  EXPECT(runtime->Settings()->Set("editor.tabSize", std::int64_t{3}, SettingTarget::Workspace));
  EXPECT(WaitForCondition(ui, [&] {
    if (!std::filesystem::exists(ws_b / ".nib" / "settings.json")) {
      return false;
    }
    const std::string raw = ReadTextFile(ws_b / ".nib" / "settings.json");
    return raw.find("\"editor.tabSize\"") != std::string::npos && raw.find(": 3") != std::string::npos;
  }));

  ui.Pump(std::chrono::milliseconds(30));
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
}

} // namespace

int main() {
  RunEditorConfigUnitTests();
  RunWorkspaceSettingsAndConflictUiTests();
  if (g_failures > 0) {
    std::cerr << g_failures << " assertion(s) failed\n";
    return 1;
  }
  return 0;
}
