#include <huxerui/huxerui.h>
#include <huxerui/ide.h>
#include <huxerui/testing/ui_test.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>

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

View TestM1App() {
  const auto runtime = UseService<IdeRuntime>();
  if (auto def = runtime->Themes()->BuildActiveThemeDefinition()) {
    return Theme(std::move(*def), IdeWorkbench(runtime));
  }
  return IdeWorkbench(runtime);
}

void WriteTextFile(const std::filesystem::path& path, const std::string& content) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << content;
}

template <class Pred>
bool WaitForCondition(testing::UiTest& ui, Pred&& pred, std::chrono::seconds timeout = std::chrono::seconds{10}) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    ui.Pump(std::chrono::milliseconds{16});
    if (pred()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{5});
  }
  return pred();
}

} // namespace

int main() {
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const std::filesystem::path temp_dir =
      std::filesystem::temp_directory_path() / ("huxerui_ide_m1_ui_" + std::to_string(nonce));
  const std::filesystem::path ws_a = temp_dir / "workspace_a";
  const std::filesystem::path ws_b = temp_dir / "workspace_b";
  WriteTextFile(ws_a / "alpha.cpp", "int alpha() { return 1; }\n");
  WriteTextFile(ws_a / "z_folder" / "nested.h", "#pragma once\n");
  WriteTextFile(ws_b / "beta.cpp", "int beta() { return 2; }\n");

  std::shared_ptr<IdeRuntime> runtime;
  std::optional<TaskScope> app_scope;

  const Application app{
      TestM1App,
      AppOptions{
          .application_hooks = {
              Install(IdeOptions{
                  .app_name = "NibM1Test",
                  .url_scheme = "nib",
                  .default_theme_id = "studio.dark",
                  .builtin_features = IdeBuiltinFeatures::All(),
                  .storage_directory_override = File((temp_dir / "storage").string()),
                  .modules = {[&](IdeRuntime& rt) {
                    runtime = rt.shared_from_this();
                    rt.Themes()->RegisterTheme(
                        IdeThemeDescriptor{
                            .id = "studio.light",
                            .label = "Studio Light",
                            .family = "Studio",
                            .brightness = ThemeBrightness::Light,
                            .paired_theme_id = "studio.dark",
                            .default_syntax_theme = "geist",
                        },
                        [] { return BuildStudioThemeDefinition(false); }
                    );
                    rt.Themes()->RegisterTheme(
                        IdeThemeDescriptor{
                            .id = "studio.dark",
                            .label = "Studio Dark",
                            .family = "Studio",
                            .brightness = ThemeBrightness::Dark,
                            .paired_theme_id = "studio.light",
                            .default_syntax_theme = "geist",
                        },
                        [] { return BuildStudioThemeDefinition(true); }
                    );
                    rt.Themes()->RegisterTheme(
                        IdeThemeDescriptor{
                            .id = "material.light",
                            .label = "Material Light",
                            .family = "Material",
                            .brightness = ThemeBrightness::Light,
                            .default_syntax_theme = "geist",
                        },
                        [] { return MaterialThemeDefinition(); }
                    );
                  }},
              }),
              [&](ApplicationContext&) { app_scope = UseApplicationTaskScope(); },
          },
          .window_hooks = {InstallWindow()},
      },
  };

  testing::UiTestOptions ui_opts{.viewport = {1280.0F, 800.0F}};
#if defined(HUXERUI_IDE_TEST_BUILTIN_RESOURCES)
  ui_opts.resource_provider = std::make_shared<DirectoryPlatformResources>(HUXERUI_IDE_TEST_BUILTIN_RESOURCES);
#endif
  testing::UiTest ui(app, std::move(ui_opts));
  EXPECT(runtime != nullptr);
  EXPECT(app_scope.has_value());

  // 1. Built-in M1 panels are registered, and ALL default to collapsed (0px footprint, lazy mount).
  EXPECT(runtime->Panels()->Find("ide.explorer").has_value());
  EXPECT(runtime->Panels()->Find("ide.search").has_value());
  EXPECT(runtime->Panels()->Find("ide.terminal").has_value());
  EXPECT(!runtime->Workbench()->IsZoneVisible(PanelZone::Left));
  EXPECT(!runtime->Workbench()->IsZoneVisible(PanelZone::Bottom));
  EXPECT(!runtime->Commands()->ContextSnapshot().IsTruthy("hasActiveDocument"));

  // 2. Open Explorer panel in L0 -> renders empty-folder state cleanly; then hide it again to test auto-reveal on folder open.
  runtime->Workbench()->ShowPanel("ide.explorer", false);
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Text("No Folder Opened")).Exists());
  runtime->Workbench()->HideZone(PanelZone::Left);
  ui.Pump();
  EXPECT(!runtime->Workbench()->IsZoneVisible(PanelZone::Left));

  // 3. Regression: opening Workspace A automatically reveals Explorer on desktop, and switching A -> B remounts safely.
  {
    std::atomic<bool> ws_a_done{false};
    app_scope->Launch([&]() -> Task<void> {
      auto res = co_await runtime->OpenLocalDirectoryAsync(ws_a.string());
      EXPECT(res.Succeeded());
      ws_a_done = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return ws_a_done.load(); }));
    EXPECT(runtime->Workbench()->IsZoneVisible(PanelZone::Left));
    EXPECT(runtime->Workbench()->ActivePanelInZone(PanelZone::Left) == "ide.explorer");
    EXPECT(WaitForCondition(ui, [&] { return ui.Find(testing::UiSelector::Text("alpha.cpp")).Exists(); }));
    EXPECT(WaitForCondition(ui, [&] { return ui.Find(testing::UiSelector::Text("z_folder")).Exists(); }));
    // Explorer sorts directories before files even when alphabetically later (`z_folder` above `alpha.cpp`).
    {
      const auto dir_row = ui.Find(testing::UiSelector::Text("z_folder")).One();
      const auto file_row = ui.Find(testing::UiSelector::Text("alpha.cpp")).One();
      EXPECT(dir_row.bounds.y < file_row.bounds.y);
    }
    // Explorer SDK TreeView expands folders on single click and reveals nested children.
    ui.Find(testing::UiSelector::Text("z_folder")).Tap();
    EXPECT(WaitForCondition(ui, [&] { return ui.Find(testing::UiSelector::Text("nested.h")).Exists(); }));
    ui.Find(testing::UiSelector::Text("z_folder")).Tap();
    ui.Pump();
    EXPECT(!ui.Find(testing::UiSelector::Text("nested.h")).Exists());
    EXPECT(runtime->Commands()->ContextSnapshot().IsTruthy("hasWorkspace"));
    EXPECT(runtime->Paths()->Search("alpha").size() == 1);

    std::atomic<bool> ws_b_done{false};
    app_scope->Launch([&]() -> Task<void> {
      auto res = co_await runtime->OpenLocalDirectoryAsync(ws_b.string());
      EXPECT(res.Succeeded());
      ws_b_done = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return ws_b_done.load(); }));
    EXPECT(WaitForCondition(ui, [&] { return ui.Find(testing::UiSelector::Text("beta.cpp")).Exists(); }));
    EXPECT(runtime->Paths()->Search("beta").size() == 1);
  }

  // 4. Open Search panel -> renders workspace search input, icon toggles, and SDK TreeView results.
  runtime->Workbench()->ShowPanel("ide.search", false);
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Key("search-query-input")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("search-toggle-case")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("search-toggle-word")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("search-toggle-regex")).Exists());
  auto search_box = ui.Find(testing::UiSelector::Key("search-query-input"));
  search_box.Tap();
  search_box.EnterText("beta");
  EXPECT(WaitForCondition(ui, [&] { return ui.Find(testing::UiSelector::Text("beta.cpp")).Exists(); }));
  EXPECT(WaitForCondition(ui, [&] { return ui.Find(testing::UiSelector::Text("1 results in 1 files")).Exists(); }));
  // Clicking the file node in Search TreeView collapses and re-expands its match lines.
  ui.Find(testing::UiSelector::Text("beta.cpp")).Tap();
  ui.Pump();
  EXPECT(!ui.Find(testing::UiSelector::Text("int beta() { return 2; }")).Exists());
  ui.Find(testing::UiSelector::Text("beta.cpp")).Tap();
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Text("int beta() { return 2; }")).Exists());

  // 5. Create a Markdown draft -> automatically matches Markdown split preview with icon view controls
  //    and sets `hasActiveDocument` via DocumentEventBus automatically.
  auto md_doc = runtime->Documents()->CreateDraft(
      "# Hello Nib\n\nLive **Markdown** preview.\n\n## Code\n\n```cpp\nint answer = 42;\n```\n\n> [!NOTE]\n> Styled callout.\n",
      "README.md", "markdown");
  EXPECT(md_doc != nullptr);
  EXPECT(runtime->Commands()->ContextSnapshot().IsTruthy("hasActiveDocument"));
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Text("README.md")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("view-mode-source")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("view-mode-split")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("view-mode-preview")).Exists());

  // Verify upgraded Markdown preview renders centered readable column, syntax-highlighted fenced block, and callout.
  ui.Find(testing::UiSelector::Key("view-mode-preview")).Tap();
  ui.Pump();
  const auto md_body = ui.Find(testing::UiSelector::Key("markdown-preview-body")).One();
  EXPECT(md_body.bounds.width >= 400.0F && md_body.bounds.width <= 861.0F);
  EXPECT(md_body.bounds.height >= 200.0F);
  EXPECT(ui.Find(testing::UiSelector::Text("cpp")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Text("Copy")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Text("Note")).Exists());
  ui.Find(testing::UiSelector::Key("view-mode-source")).Tap();
  ui.Pump();

  // 5b. Verify Spotlight-style Quick Open overlay centers horizontally and dismisses when tapping the scrim.
  runtime->Workbench()->SetQuickOpenVisible(true);
  ui.Pump();
  const auto qo_card = ui.Find(testing::UiSelector::Key("quick-open-card")).One();
  EXPECT(qo_card.bounds.width >= 500.0F);
  EXPECT(qo_card.bounds.x > 250.0F && qo_card.bounds.x < 450.0F);
  ui.TapAt({24.0F, 600.0F});
  EXPECT(!runtime->Workbench()->IsQuickOpenVisible());

  // 5c. Verify floating In-Editor Find & Replace Bar, Go to Line, Settings overlay & interactive Status Bar.
  EXPECT(ui.Find(testing::UiSelector::Text("Spaces: 2")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Text("No Wrap")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Text("LF")).Exists());
  (void)runtime->Commands()->Execute("ide.view.toggleWordWrap");
  (void)runtime->Documents()->SetLineEnding(md_doc->uri, LineEnding::Crlf);
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Text("Wrap")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Text("CRLF")).Exists());

  (void)runtime->Commands()->Execute("ide.edit.replace");
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Key("editor-find-bar")).Exists());
  runtime->Workbench()->SetFindBarVisible(false);
  ui.Pump();
  EXPECT(!ui.Find(testing::UiSelector::Key("editor-find-bar")).Exists());

  (void)runtime->Commands()->Execute("ide.edit.gotoLine");
  ui.Pump();
  const auto goto_card = ui.Find(testing::UiSelector::Key("goto-line-card")).One();
  EXPECT(goto_card.bounds.x > 350.0F && goto_card.bounds.x < 550.0F);
  ui.TapAt({24.0F, 600.0F});
  EXPECT(!runtime->Workbench()->IsGotoLineVisible());

  // Verify categorized two-pane Settings editor tab + dynamic plugin setting extension.
  runtime->Settings()->Register(SettingDescriptor{
      .id = "plugin.clice.inlayHints",
      .category = "Extensions",
      .subcategory = "Clice C++",
      .title = "Inlay Type Hints",
      .description = "Display deduced C++ types inline.",
      .kind = SettingKind::Bool,
      .default_value = true,
      .plugin_id = "clice",
  });
  // Verify modern editor defaults: auto syntax theme (follows active Color Theme), 1.48 line height, quiet brackets.
  EXPECT(runtime->Settings()->GetString("editor.syntaxTheme") == "auto");
  EXPECT(!runtime->Settings()->GetBool("editor.rainbowBrackets", true));
  EXPECT(std::abs(runtime->Settings()->GetFloat("editor.lineHeight", 0.0) - 1.48) < 1e-4);
  EXPECT(runtime->Settings()->Set("editor.syntaxTheme", SettingValue{std::string("geist")}));
  EXPECT(runtime->Settings()->Set("editor.syntaxTheme", SettingValue{std::string("github")}));
  EXPECT(runtime->Settings()->Set("editor.syntaxTheme", SettingValue{std::string("everforest")}));
  EXPECT(runtime->Settings()->Reset("editor.syntaxTheme"));
  EXPECT(runtime->Settings()->GetString("editor.syntaxTheme") == "auto");

  (void)runtime->Settings()->Set("editor.lineNumbers", SettingValue{false});
  (void)runtime->Commands()->Execute("ide.view.settings");
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Key("settings-view")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("settings-search-input")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("settings-filter-modified")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("settings-reset-all")).Exists());
  {
    const auto search_box = ui.Find(testing::UiSelector::Key("settings-search-input")).One();
    const auto mod_btn = ui.Find(testing::UiSelector::Key("settings-filter-modified")).One();
    const auto reset_btn = ui.Find(testing::UiSelector::Key("settings-reset-all")).One();
    // Regression: variable-width Settings toolbar buttons must stay compact and never crush the search box.
    EXPECT(search_box.bounds.width >= 300.0F);
    EXPECT(mod_btn.bounds.width > 40.0F && mod_btn.bounds.width < 160.0F);
    EXPECT(reset_btn.bounds.width > 40.0F && reset_btn.bounds.width < 160.0F);
    EXPECT(std::abs(search_box.bounds.height - mod_btn.bounds.height) < 1.5F);
    EXPECT(std::abs(mod_btn.bounds.height - reset_btn.bounds.height) < 1.5F);
  }
  (void)runtime->Settings()->Reset("editor.lineNumbers");
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Text("Appearance")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Text("Editor")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Text("Diff Viewer")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Text("Extensions")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Text("Plugin · clice")).Exists());
  // Settings SDK TreeView filters by selected category without collapsing it on single click.
  ui.Find(testing::UiSelector::Text("Extensions")).Tap();
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Text("Inlay Type Hints")).Exists());
  EXPECT(!ui.Find(testing::UiSelector::Text("Word Wrap")).Exists());
  ui.Find(testing::UiSelector::Text("All Settings")).Tap();
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Text("Word Wrap")).Exists());
  EXPECT(runtime->Documents()->Close("settings://preferences"));
  ui.Pump();
  EXPECT(!ui.Find(testing::UiSelector::Key("settings-view")).Exists());

  // 5d. Verify Output panel is registered and renders recorded workbench events.
  EXPECT(runtime->Panels()->Find("ide.output").has_value());
  runtime->Workbench()->ShowPanel("ide.output", false);
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Text("Output")).Exists());
  runtime->Workbench()->HideZone(PanelZone::Bottom);

  // 5e. Verify Git panel renders cleanly even in a non-git workspace, shows indeterminate initial scan spinner when busy,
  //     and Tree View renders compacted folders in a git repo.
  runtime->Workbench()->ShowPanel("ide.git", false);
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Text("Initialize Repository")).Exists());
  if (IdeGitService::IsSupported()) {
    // When Git discovery/scan is in progress before a repository summary arrives, never flash "Not a Git Repository".
    {
      State<bool> git_busy = runtime->Git()->ObservableBusy();
      git_busy = true;
      ui.Pump();
      EXPECT(ui.Find(testing::UiSelector::Key("git-initial-scan-spinner")).Exists());
      EXPECT(ui.Find(testing::UiSelector::Text("Scanning Git repository...")).Exists());
      EXPECT(ui.Find(testing::UiSelector::Key("status-git-scanning")).Exists());
      EXPECT(!ui.Find(testing::UiSelector::Text("Not a Git Repository")).Exists());
      git_busy = false;
      ui.Pump();
      EXPECT(!ui.Find(testing::UiSelector::Key("git-initial-scan-spinner")).Exists());
      EXPECT(ui.Find(testing::UiSelector::Text("Not a Git Repository")).Exists());
    }
    WriteTextFile(ws_b / "nested" / "sub" / "file.cpp", "int n = 1;\n");
    WriteTextFile(ws_b / "nested" / "sub" / "second.cpp", "int m = 2;\nint k = 3;\n");
    {
      // Write a real PNG binary header (contains NUL bytes) to verify binary diff placeholder.
      const std::string png_bytes("\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR\x00\x00\x00\x01\xff\xfe", 22);
      WriteTextFile(ws_b / "nested" / "sub" / "icon.png", png_bytes);
      // Write a legacy GBK-encoded source file (invalid UTF-8 without NUL bytes) to verify it is NOT
      // falsely classified as binary and opens cleanly in DiffView via lossy UTF-8 sanitization.
      const std::string gbk_cpp("// \xD6\xD0\xCE\xC4\nint legacy = 7;\n");
      WriteTextFile(ws_b / "nested" / "sub" / "legacy_gbk.cpp", gbk_cpp);
    }
    std::atomic<bool> git_init_done{false};
    app_scope->Launch([&]() -> Task<void> {
      auto res = co_await runtime->Git()->InitRepositoryAsync(File(ws_b.string()));
      EXPECT(res.Succeeded());
      git_init_done = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return git_init_done.load(); }));
    EXPECT(!runtime->Git()->IsBusy());
    EXPECT(WaitForCondition(ui, [&] { return ui.Find(testing::UiSelector::Key("git-toggle-tree")).Exists(); }));
    EXPECT(!ui.Find(testing::UiSelector::Key("git-scan-progress")).Exists());
    // Regression: Amend toggle and Stage/Commit primary button share the exact same 28dp height.
    {
      const auto amend_btn = ui.Find(testing::UiSelector::Key("git-amend-toggle")).One();
      const auto commit_btn = ui.Find(testing::UiSelector::Key("git-commit-button")).One();
      EXPECT(amend_btn.bounds.width > 40.0F && amend_btn.bounds.width < 120.0F);
      EXPECT(commit_btn.bounds.width > 80.0F);
      EXPECT(std::abs(amend_btn.bounds.height - 28.0F) < 1.0F);
      EXPECT(std::abs(amend_btn.bounds.height - commit_btn.bounds.height) < 1.0F);
    }
    // Verify indeterminate Git scan progress bar spans the Source Control panel cleanly when busy.
    {
      State<bool> git_busy = runtime->Git()->ObservableBusy();
      git_busy = true;
      ui.Pump();
      EXPECT(ui.Find(testing::UiSelector::Key("git-scan-progress")).Exists());
      const auto scan_bar = ui.Find(testing::UiSelector::Key("git-scan-progress")).One();
      EXPECT(scan_bar.bounds.width >= 200.0F);
      EXPECT(scan_bar.bounds.height >= 1.5F && scan_bar.bounds.height <= 3.0F);
      git_busy = false;
      ui.Pump();
      EXPECT(!ui.Find(testing::UiSelector::Key("git-scan-progress")).Exists());
    }
    // Single-child directory compaction merges `nested/sub` into one tree folder node!
    EXPECT(WaitForCondition(ui, [&] { return ui.Find(testing::UiSelector::Text("nested/sub")).Exists(); }));
    EXPECT(ui.Find(testing::UiSelector::Text("file.cpp")).Exists());

    // Regression: clicking a folder row in Git TreeView collapses and expands cleanly.
    ui.Find(testing::UiSelector::Text("nested/sub")).Tap();
    ui.Pump();
    EXPECT(!ui.Find(testing::UiSelector::Text("file.cpp")).Exists());
    ui.Find(testing::UiSelector::Text("nested/sub")).Tap();
    ui.Pump();
    EXPECT(ui.Find(testing::UiSelector::Text("file.cpp")).Exists());

    // Regression: clicking a file row in Git TreeView opens Side-by-Side DiffView (two concurrent
    // SweetLine highlight workers), clicking a SECOND file row switches cleanly to the second diff
    // without reusing the first DiffEditor's mounted controller/options, clicking a BINARY `.png` file
    // renders the binary diff placeholder instead of crashing CoreText, and live multi-theme switches succeed.
    ui.Find(testing::UiSelector::Text("file.cpp")).Tap();
    EXPECT(WaitForCondition(ui, [&] { return ui.Find(testing::UiSelector::Key("diff-mode-sbs")).Exists(); }));
    ui.PumpAndSettle();
    ui.Find(testing::UiSelector::Text("second.cpp")).Tap();
    EXPECT(WaitForCondition(ui, [&] {
      return runtime->Documents()->ActiveUri() == "diff://git/nested/sub/second.cpp";
    }));
    ui.PumpAndSettle();
    EXPECT(ui.Find(testing::UiSelector::Key("diff-mode-sbs")).Exists());
    ui.Find(testing::UiSelector::Text("icon.png")).Tap();
    EXPECT(WaitForCondition(ui, [&] {
      return runtime->Documents()->ActiveUri() == "diff://git/nested/sub/icon.png";
    }));
    ui.PumpAndSettle();
    EXPECT(ui.Find(testing::UiSelector::Key("diff-binary-view")).Exists());
    EXPECT(ui.Find(testing::UiSelector::Text("Binary file not shown in text diff")).Exists());
    // Legacy non-UTF-8 text file (no NUL bytes) opens in text DiffView rather than binary placeholder.
    ui.Find(testing::UiSelector::Text("legacy_gbk.cpp")).Tap();
    EXPECT(WaitForCondition(ui, [&] {
      return runtime->Documents()->ActiveUri() == "diff://git/nested/sub/legacy_gbk.cpp";
    }));
    ui.PumpAndSettle();
    EXPECT(ui.Find(testing::UiSelector::Key("diff-mode-sbs")).Exists());
    EXPECT(!ui.Find(testing::UiSelector::Key("diff-binary-view")).Exists());
    // Switch back to text diff and verify live theme switches.
    ui.Find(testing::UiSelector::Text("second.cpp")).Tap();
    EXPECT(WaitForCondition(ui, [&] {
      return runtime->Documents()->ActiveUri() == "diff://git/nested/sub/second.cpp";
    }));
    ui.PumpAndSettle();
    EXPECT(ui.Find(testing::UiSelector::Key("diff-mode-sbs")).Exists());
    EXPECT(runtime->Themes()->SetActiveTheme("material.light"));
    ui.PumpAndSettle();
    EXPECT(runtime->Themes()->SetActiveTheme("studio.dark"));
    ui.PumpAndSettle();
    EXPECT(runtime->Documents()->Close("diff://git/nested/sub/legacy_gbk.cpp"));
    EXPECT(runtime->Documents()->Close("diff://git/nested/sub/icon.png"));
    EXPECT(runtime->Documents()->Close("diff://git/nested/sub/second.cpp"));
    EXPECT(runtime->Documents()->Close("diff://git/nested/sub/file.cpp"));
    ui.Pump();
  }

  // Open a Diff view -> default Align is ON, renders pure icon mode/align/collapse toolbar cleanly,
  // and automatically scrolls to reveal the first changed hunk far down the file.
  EXPECT(runtime->Settings()->GetString("diff.alignmentMode", "aligned") == "aligned");
  std::string orig_long;
  std::string mod_long;
  for (int i = 0; i < 150; ++i) {
    if (i == 119) {
      orig_long += "int value_120 = 1;\n";
      mod_long += "int value_120 = 42;\n";
    } else if (i == 139) {
      orig_long += "int value_140 = 1;\n";
      mod_long += "int value_140 = 99;\n";
    } else {
      const std::string ln = "int line_" + std::to_string(i + 1) + " = " + std::to_string(i) + ";\n";
      orig_long += ln;
      mod_long += ln;
    }
  }
  const std::string diff_uri = runtime->OpenDiffView(DiffSessionRequest{
      .uri = "diff://test/main.cpp",
      .title = "main.cpp (Diff)",
      .language_id = "cpp",
      .original_text = orig_long,
      .modified_text = mod_long,
  });
  EXPECT(!diff_uri.empty());
  EXPECT(WaitForCondition(ui, [&] {
    const auto d = runtime->Documents()->Find(diff_uri);
    return d != nullptr && d->cursor.line == 119U && d->scroll_y > 100.0F;
  }));
  EXPECT(ui.Find(testing::UiSelector::Key("diff-mode-sbs")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("diff-mode-unified")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("diff-toggle-align")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("diff-toggle-collapse")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Text("1 / 2")).Exists());

  // 7. Regression: closing the Diff tab automatically evicts its DiffSessionRequest on DidClose.
  EXPECT(runtime->Documents()->Close(diff_uri));
  (void)runtime->Documents()->OpenSyntheticDocument(diff_uri, "Stale Diff", "cpp", true);
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Text("Diff session unavailable.")).Exists());
  EXPECT(runtime->Documents()->Close(diff_uri));

  // 7b. Regression: moving a panel Left -> Right -> Left via UI menu updates both zones and collapses empty Right edge.
  runtime->Workbench()->ShowPanel("ide.explorer", false);
  ui.PumpAndSettle();
  EXPECT(ui.Find(testing::UiSelector::Key("panel-more-left")).Exists());
  ui.Find(testing::UiSelector::Key("panel-more-left")).Tap();
  ui.PumpAndSettle();
  EXPECT(ui.Find(testing::UiSelector::Text("Move to Right Sidebar")).Exists());
  ui.Find(testing::UiSelector::Text("Move to Right Sidebar")).Tap();
  ui.PumpAndSettle();
  EXPECT(runtime->Workbench()->EffectiveZone("ide.explorer") == PanelZone::Right);
  EXPECT(runtime->Workbench()->IsZoneVisible(PanelZone::Right));
  EXPECT(runtime->Workbench()->ActivePanelInZone(PanelZone::Right) == "ide.explorer");
  EXPECT(runtime->Workbench()->ActivePanelInZone(PanelZone::Left) == "ide.search");
  EXPECT(ui.Find(testing::UiSelector::Key("panel-more-right")).Exists());

  ui.Find(testing::UiSelector::Key("panel-more-right")).Tap();
  ui.PumpAndSettle();
  EXPECT(ui.Find(testing::UiSelector::Text("Move to Left Sidebar")).Exists());
  ui.Find(testing::UiSelector::Text("Move to Left Sidebar")).Tap();
  ui.PumpAndSettle();
  EXPECT(runtime->Workbench()->EffectiveZone("ide.explorer") == PanelZone::Left);
  EXPECT(runtime->Workbench()->ActivePanelInZone(PanelZone::Left) == "ide.explorer");
  EXPECT(!runtime->Workbench()->IsZoneVisible(PanelZone::Right));
  EXPECT(runtime->Workbench()->ActivePanelInZone(PanelZone::Right).empty());
  EXPECT(!ui.Find(testing::UiSelector::Key("panel-more-right")).Exists());

  // 8. Switch to Compact mobile viewport (390x844) -> renders MobileSymbolAccessoryBar cleanly.
  (void)runtime->Documents()->SetActive(md_doc->uri);
  ui.SetWindowMetrics({.viewport = {390.0F, 844.0F}});
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Text("Tab")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Text("Undo")).Exists());

  // 9. Switch theme on Compact viewport and verify no crash or throw.
  EXPECT(runtime->Themes()->SetActiveTheme("studio.light"));
  EXPECT(runtime->Themes()->ActiveThemeId() == "studio.light");
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Text("README.md")).Exists());

  // 10. Regression: closing the last open document clears `hasActiveDocument` automatically.
  EXPECT(runtime->Documents()->Close(md_doc->uri));
  EXPECT(!runtime->Commands()->ContextSnapshot().IsTruthy("hasActiveDocument"));

  // 11. Public extensibility APIs: OpenSettingsTab(initial_category), custom file/language associations,
  //     unified Workspace ignore policy, custom icons, MenuRegistry, and granular IdeBuiltinFeatures.
  {
    runtime->OpenSettingsTab("Language");
    ui.PumpAndSettle();
    EXPECT(runtime->Documents()->ActiveUri() == "settings://preferences");
    EXPECT(ui.Find(testing::UiSelector::Key("sec-Language-Editor Intelligence")).Exists());
    EXPECT(!ui.Find(testing::UiSelector::Key("sec-Editor-Typography")).Exists());

    // Calling OpenSettingsTab with a new category while Settings is already open switches categories live.
    runtime->OpenSettingsTab("Editor");
    ui.PumpAndSettle();
    EXPECT(ui.Find(testing::UiSelector::Key("sec-Editor-Typography")).Exists());
    EXPECT(runtime->Documents()->Close("settings://preferences"));
    ui.Pump();

    // Custom file extension & filename language associations.
    runtime->Documents()->RegisterFileExtension(".wgsl", "wgsl");
    runtime->Documents()->RegisterFileName("Justfile", "just");
    EXPECT(runtime->Documents()->DetectLanguageForPath("shaders/pbr.WGSL") == "wgsl");
    EXPECT(runtime->Documents()->DetectLanguageForPath("repo/Justfile") == "just");
    auto wgsl_draft = runtime->Documents()->CreateDraft("@vertex fn main() {}", "tri.wgsl");
    EXPECT(wgsl_draft != nullptr && wgsl_draft->language_id == "wgsl");
    EXPECT(runtime->Documents()->Close(wgsl_draft->uri));

    // Unified Workspace ignore policy (supports trailing `*` prefix patterns).
    EXPECT(runtime->Workspace()->IsPathIgnored("cmake-build-custom/obj.o"));
    EXPECT(!runtime->Workspace()->IsPathIgnored("src/main.cpp"));
    runtime->Workspace()->SetIgnoredDirectories({"vendor", "gen-*"});
    EXPECT(runtime->Workspace()->IsPathIgnored("vendor/third_party.h"));
    EXPECT(runtime->Workspace()->IsPathIgnored("gen-proto/api.pb.cc"));
    EXPECT(!runtime->Workspace()->IsPathIgnored("build/out.o"));
    runtime->Workspace()->SetIgnoredDirectories(WorkspaceService::DefaultIgnoredDirectories());

    // Custom icon registration and override lookup.
    runtime->RegisterIcon("custom.badge", [](float size_dp) {
      return VectorAsset::Create({0.0F, 0.0F, 16.0F, 16.0F}, {size_dp, size_dp}, [](VectorBuilder&) {});
    });
    EXPECT(runtime->ResolveIcon("custom.badge", 14.0F).has_value());
    EXPECT(runtime->UnregisterIcon("custom.badge"));
    EXPECT(!runtime->ResolveIcon("custom.badge", 14.0F).has_value());

    // Extensible top-level menu bar registry.
    runtime->Menus()->RegisterMenu(MenuDescriptor{.id = "help", .title = "Help", .order = 90});
    runtime->Menus()->RegisterItem(
        "help",
        MenuItemContribution{.id = "help.about", .label = "About", .action = [] {}, .group = "1_about", .order = 10}
    );
    const auto help_items = runtime->Menus()->ItemsInMenu("help");
    EXPECT(help_items.size() == 1U && help_items[0].id == "help.about");
    EXPECT(runtime->Menus()->UnregisterMenu("help"));
    EXPECT(runtime->Menus()->ItemsInMenu("help").empty());

    // CommandRegistry::ObservableRevision bumps on command & value-changing context mutations.
    const std::uint64_t rev0 = runtime->Commands()->ObservableRevision().Get();
    runtime->Commands()->RegisterCommand(
        CommandDescriptor{.id = "test.rev.cmd", .title = "Rev Test"},
        [](std::string_view) {}
    );
    const std::uint64_t rev1 = runtime->Commands()->ObservableRevision().Get();
    EXPECT(rev1 > rev0);
    runtime->Commands()->SetContext("test.rev.flag", true);
    const std::uint64_t rev2 = runtime->Commands()->ObservableRevision().Get();
    EXPECT(rev2 > rev1);
    runtime->Commands()->SetContext("test.rev.flag", true);
    EXPECT(runtime->Commands()->ObservableRevision().Get() == rev2);
    EXPECT(runtime->Commands()->UnregisterCommand("test.rev.cmd"));
    EXPECT(runtime->Commands()->ObservableRevision().Get() > rev2);

    // Granular IdeBuiltinFeatures::MinimalEditor() excludes Build/Debug/Terminal/Extensions.
    auto minimal_rt = std::make_shared<IdeRuntime>(IdeOptions{
        .app_name = "MinimalPad",
        .builtin_features = IdeBuiltinFeatures::MinimalEditor(),
    });
    minimal_rt->Initialize();
    EXPECT(minimal_rt->Panels()->Find("ide.explorer").has_value());
    EXPECT(minimal_rt->Panels()->Find("ide.search").has_value());
    EXPECT(!minimal_rt->Panels()->Find("ide.build").has_value());
    EXPECT(!minimal_rt->Panels()->Find("ide.debug").has_value());
    EXPECT(!minimal_rt->Panels()->Find("ide.extensions").has_value());
    EXPECT(minimal_rt->Menus()->ItemsInMenu("build").empty());
    EXPECT(minimal_rt->Menus()->ItemsInMenu("run").empty());
  }

  // 12. Packaged SVG icon resolution & live bilingual i18n (`appearance.language` + host Locale).
  {
    ui.SetWindowMetrics({.viewport = {1280.0F, 800.0F}});
    ui.PumpAndSettle();

    // Every migrated SVG icon resolves from HuxerUI's packaged resource bundle (no hand-drawn VectorAsset).
    for (const char* icon_id : {
             "ide_default",
             "extensions",
             "panel_left",
             "panel_left_active",
             "panel_right",
             "panel_right_active",
             "panel_bottom",
             "panel_bottom_active",
             "view_split",
             "diff_side_by_side",
             "diff_unified",
             "diff_align",
             "debug_step_over",
             "debug_step_into",
             "debug_step_out",
         }) {
      EXPECT(runtime->ResolveIcon(icon_id, 16.0F).has_value());
    }

    // Default English locale renders canonical English Settings & Explorer chrome.
    runtime->Workbench()->ShowPanel("ide.explorer", false);
    runtime->OpenSettingsTab();
    ui.Pump();
    ui.Pump();
    EXPECT(ui.Find(testing::UiSelector::Text("All Settings")).Exists());
    EXPECT(ui.Find(testing::UiSelector::Text("Display Language")).Exists());
    EXPECT(ui.Find(testing::UiSelector::Text("Explorer")).Exists());
    if (runtime->Capabilities().platform_name != "macos") {
      EXPECT(ui.Find(testing::UiSelector::Text("File")).Exists());
    }

    // Switch `appearance.language` to Simplified Chinese live — zero restart required.
    EXPECT(runtime->Settings()->Set("appearance.language", std::string("zh-Hans")));
    ui.Pump();
    ui.Pump();
    EXPECT(ui.Find(testing::UiSelector::Text("全部设置")).Exists());
    EXPECT(ui.Find(testing::UiSelector::Text("界面语言")).Exists());
    EXPECT(ui.Find(testing::UiSelector::Text("资源管理器")).Exists());
    EXPECT(ui.Find(testing::UiSelector::Text("设置")).Exists());
    if (runtime->Capabilities().platform_name != "macos") {
      EXPECT(ui.Find(testing::UiSelector::Text("文件")).Exists());
    }

    // Bilingual search: querying both English and Chinese titles, categories, and subcategories matches in zh-Hans mode.
    EXPECT(!runtime->Settings()->Search("Display Language").empty());
    EXPECT(!runtime->Settings()->Search("界面语言").empty());
    EXPECT(!runtime->Settings()->Search("Font Size").empty());
    EXPECT(!runtime->Settings()->Search("字体大小").empty());
    EXPECT(!runtime->Settings()->Search("Appearance").empty());
    EXPECT(!runtime->Settings()->Search("外观").empty());
    EXPECT(!runtime->Settings()->Search("Typography").empty());
    EXPECT(!runtime->Settings()->Search("排版").empty());

    // Host-registered custom StringResource descriptors (command title + category, setting category) update live.
    runtime->Commands()->RegisterCommand(
        CommandDescriptor{
            .id = "test.host.i18n.cmd",
            .title = StringResource("huxerui_ide", "strings/dock_close_drawer"),
            .category = StringResource("huxerui_ide", "strings/cat_file"),
        },
        [](std::string_view) {}
    );
    runtime->Settings()->RegisterCategory(SettingCategoryDescriptor{
        .id = "test.host.cat",
        .title = StringResource("huxerui_ide", "strings/dock_panel_position"),
        .icon_id = "sparkles",
        .order = 5,
    });
    runtime->Settings()->Register(SettingDescriptor{
        .id = "test.host.cat.flag",
        .category = "test.host.cat",
        .title = StringResource("huxerui_ide", "strings/dock_hide_panel"),
        .kind = SettingKind::Bool,
        .default_value = true,
    });
    ui.Pump();
    ui.Pump();
    EXPECT(ui.Find(testing::UiSelector::Text("面板位置")).Exists());
    runtime->Workbench()->SetStatusMessage(StringResource("huxerui_ide", "strings/msg_saved"), false);
    runtime->Workbench()->SetCommandPaletteVisible(true);
    ui.Pump();
    ui.Pump();
    EXPECT(ui.Find(testing::UiSelector::Key("cmd-test.host.i18n.cmd")).Exists());
    EXPECT(ui.Find(testing::UiSelector::Text("关闭抽屉")).Exists());
    EXPECT(ui.Find(testing::UiSelector::Text("已保存")).Exists());
    EXPECT(runtime->Settings()->Set("appearance.language", std::string("en")));
    ui.Pump();
    ui.Pump();
    EXPECT(ui.Find(testing::UiSelector::Text("Close Drawer")).Exists());
    EXPECT(ui.Find(testing::UiSelector::Text("Saved")).Exists());
    runtime->Workbench()->SetStatusMessage({}, false);
    runtime->Workbench()->SetCommandPaletteVisible(false);
    ui.Pump();
    ui.Pump();
    EXPECT(ui.Find(testing::UiSelector::Text("Panel Position")).Exists());
    EXPECT(runtime->Commands()->UnregisterCommand("test.host.i18n.cmd"));
    EXPECT(runtime->Settings()->Unregister("test.host.cat.flag"));
    EXPECT(runtime->Settings()->UnregisterCategory("test.host.cat"));
    ui.Pump();

    // Switch explicitly back to English live (already in en above).
    EXPECT(ui.Find(testing::UiSelector::Text("All Settings")).Exists());
    EXPECT(ui.Find(testing::UiSelector::Text("Display Language")).Exists());

    // Switch to `"auto"` and verify it tracks host `Locale` overrides dynamically.
    EXPECT(runtime->Settings()->Set("appearance.language", std::string("auto")));
    ui.UpdateResourceConfiguration(ResourceConfiguration{.locale = Locale::FromLanguageTag("zh-CN")});
    ui.Pump();
    ui.Pump();
    EXPECT(ui.Find(testing::UiSelector::Text("全部设置")).Exists());
    EXPECT(ui.Find(testing::UiSelector::Text("界面语言")).Exists());

    ui.UpdateResourceConfiguration(ResourceConfiguration{.locale = Locale::Default()});
    ui.Pump();
    ui.Pump();
    EXPECT(ui.Find(testing::UiSelector::Text("All Settings")).Exists());
    EXPECT(runtime->Documents()->Close("settings://preferences"));
    ui.Pump();
  }

  // Symbol Picker, Open Recent overlay, and Breadcrumb Git diff pill / inline diff toggle.
  {
    EXPECT(runtime->Commands()->Execute("ide.nav.workspaceSymbols"));
    ui.Pump();
    ui.Pump();
    EXPECT(ui.Find(testing::UiSelector::Key("symbol-picker-card")).Exists());
    runtime->Workbench()->SetSymbolPickerMode(SymbolPickerMode::Hidden);
    ui.Pump();
    EXPECT(!ui.Find(testing::UiSelector::Key("symbol-picker-card")).Exists());

    EXPECT(runtime->Commands()->Execute("ide.file.openRecent"));
    ui.Pump();
    ui.Pump();
    EXPECT(ui.Find(testing::UiSelector::Key("open-recent-card")).Exists());
    runtime->Workbench()->SetRecentPickerVisible(false);
    ui.Pump();
    EXPECT(!ui.Find(testing::UiSelector::Key("open-recent-card")).Exists());

    if (IdeGitService::IsSupported()) {
      const auto git_ws = temp_dir / "inline_git_repo";
      std::filesystem::create_directories(git_ws);
      const auto tracked = git_ws / "hello.cpp";
      WriteTextFile(tracked, "int alpha() {\n  return 1;\n}\n");
      std::atomic<bool> git_ready{false};
      app_scope->Launch([&]() -> Task<void> {
        auto init_res = co_await runtime->Git()->InitRepositoryAsync(File(git_ws.string()));
        EXPECT(init_res.Succeeded());
        auto open_res = co_await runtime->OpenLocalDirectoryAsync(git_ws.string());
        EXPECT(open_res.Succeeded());
        EXPECT((co_await runtime->Git()->StageAllAsync()).Succeeded());
        EXPECT((co_await runtime->Git()->CommitAsync("initial commit")).Succeeded());
        WriteTextFile(tracked, "int alpha() {\n  return 42;\n}\n");
        (void)co_await runtime->Git()->RefreshStatusAsync();
        EXPECT((co_await runtime->Documents()->OpenUriAsync(VfsRegistry::LocalPathToUri(tracked.string()))).Succeeded());
        git_ready = true;
      });
      EXPECT(WaitForCondition(ui, [&] { return git_ready.load(); }));
      EXPECT(WaitForCondition(ui, [&] {
        return ui.Find(testing::UiSelector::Key("breadcrumb-git-diff-pill")).Exists();
      }));
      EXPECT(runtime->Commands()->Execute("ide.git.toggleInlineDiff"));
      ui.Pump();
      ui.Pump();
      EXPECT(runtime->Commands()->Execute("ide.git.nextChange"));
      ui.Pump();
      EXPECT(runtime->Commands()->Execute("ide.git.toggleInlineDiff"));
      ui.Pump();
    }
  }

  std::error_code ec;
  std::filesystem::remove_all(temp_dir, ec);

  if (g_failures > 0) {
    std::cerr << g_failures << " failure(s) in test_workbench_m1_ui\n";
    return 1;
  }
  std::cout << "test_workbench_m1_ui PASSED\n";
  return 0;
}
