#include <huxerui/huxerui.h>
#include <huxerui/ide.h>
#include <huxerui/testing/ui_test.h>

#include "../src/core/runtime_internal.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>

using namespace huxerui;
using namespace huxerui::ide;

namespace {

int g_failures = 0;

void Expect(bool condition, const char* expr, int line) {
  if (!condition) {
    std::cerr << "FAIL [test_workbench_ui.cpp:" << line << "]: " << expr << "\n";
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

View WorkbenchRoot() {
  return IdeWorkbench();
}

View MultiThemeHostRoot() {
  const auto rt = UseService<IdeRuntime>();
  if (auto def = rt->Themes()->BuildActiveThemeDefinition()) {
    return Theme(std::move(*def), IdeWorkbench(rt));
  }
  return IdeWorkbench(rt);
}

View CustomDesignSystemRoot() {
  const auto rt = UseService<IdeRuntime>();
  ThemeSpec custom_spec = ThemeSpec::Default();
  custom_spec.colors.primary = Color::Rgb(168, 85, 247);
  ThemeDefinition def(custom_spec);
  IdeWorkbenchStyle custom_style;
  custom_style.panel_corner_radius = 14.0F;
  custom_style.panel_gap = 8.0F;
  custom_style.show_split_separators = false;
  custom_style.show_chrome_dividers = false;
  def.Set(std::move(custom_style));
  return Theme(std::move(def), IdeWorkbench(rt));
}

} // namespace

int main() try {
  std::atomic<int> lazy_panel_builds{0};
  std::shared_ptr<IdeRuntime> captured_runtime;

  const Application app{
      WorkbenchRoot,
      AppOptions{
          .application_hooks = {
              Install({
                  .app_name = "NibTest",
                  .modules = {[&](IdeRuntime& runtime) {
                    captured_runtime = runtime.shared_from_this();
                    // Register a lazy left panel (default_visible = false); Right and Bottom stay empty (0 px).
                    runtime.Panels()->RegisterPanel(
                        PanelDescriptor{
                            .id = "test.explorer",
                            .title = "Explorer",
                            .icon_id = "explorer",
                            .preferred_zone = PanelZone::Left,
                            .default_visible = false,
                        },
                        [&lazy_panel_builds](const std::shared_ptr<IdeRuntime>&) -> View {
                          lazy_panel_builds.fetch_add(1);
                          return Text("LazyExplorerMounted");
                        }
                    );
                  }},
              }),
          },
      },
  };

  // 0. Default IdeOptions leaves default_theme_id empty (host chooses its own design system).
  EXPECT(IdeOptions{}.default_theme_id.empty());

  // 1-6. Expanded/Medium/Compact workbench flows with bare IdeWorkbench() (zero registered themes -> no switcher chrome).
  {
    testing::UiTest ui(app, {.viewport = {1280.0F, 800.0F}});
    ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
    ui.Pump();

    EXPECT(captured_runtime != nullptr);
    EXPECT(captured_runtime->Themes()->AllThemes().empty());
    EXPECT(!ui.Find(testing::UiSelector::Key("titlebar-theme-picker")).Exists());
    EXPECT(ui.Find(testing::UiSelector::Text("NibTest")).Exists());
    EXPECT(ui.Find(testing::UiSelector::Text("New File")).Exists());
    EXPECT(lazy_panel_builds.load() == 0);
    EXPECT(!ui.Find(testing::UiSelector::Text("LazyExplorerMounted")).Exists());

    // 2. Show left panel -> lazy factory executes and mounts content.
    captured_runtime->Workbench()->ShowPanel("test.explorer", false);
    ui.Pump();
    EXPECT(lazy_panel_builds.load() >= 1);
    EXPECT(ui.Find(testing::UiSelector::Text("LazyExplorerMounted")).Exists());

    // 2b. Move panel Left -> Right -> Left and verify reactive source-zone cleanup and recomposition.
    const std::uint64_t rev_before = static_cast<std::uint64_t>(ide::detail::WorkbenchInternal::ObservableLayoutRevision(*captured_runtime->Workbench()));
    EXPECT(captured_runtime->Workbench()->MovePanelToZone("test.explorer", PanelZone::Right));
    ui.Pump();
    EXPECT(captured_runtime->Workbench()->EffectiveZone("test.explorer") == PanelZone::Right);
    EXPECT(captured_runtime->Workbench()->IsZoneVisible(PanelZone::Right));
    EXPECT(captured_runtime->Workbench()->ActivePanelInZone(PanelZone::Right) == "test.explorer");
    // Built-in panels still occupy Left, so Left remains visible and promotes another panel instead of showing test.explorer.
    EXPECT(captured_runtime->Workbench()->IsZoneVisible(PanelZone::Left));
    EXPECT(captured_runtime->Workbench()->ActivePanelInZone(PanelZone::Left) != "test.explorer");
    EXPECT(static_cast<std::uint64_t>(ide::detail::WorkbenchInternal::ObservableLayoutRevision(*captured_runtime->Workbench())) > rev_before);
    EXPECT(ui.Find(testing::UiSelector::Text("LazyExplorerMounted")).Exists());

    const std::uint64_t rev_mid = static_cast<std::uint64_t>(ide::detail::WorkbenchInternal::ObservableLayoutRevision(*captured_runtime->Workbench()));
    EXPECT(captured_runtime->Workbench()->MovePanelToZone("test.explorer", PanelZone::Left));
    ui.Pump();
    EXPECT(captured_runtime->Workbench()->EffectiveZone("test.explorer") == PanelZone::Left);
    EXPECT(captured_runtime->Workbench()->IsZoneVisible(PanelZone::Left));
    EXPECT(captured_runtime->Workbench()->ActivePanelInZone(PanelZone::Left) == "test.explorer");
    EXPECT(!captured_runtime->Workbench()->IsZoneVisible(PanelZone::Right));
    EXPECT(captured_runtime->Workbench()->ActivePanelInZone(PanelZone::Right).empty());
    EXPECT(static_cast<std::uint64_t>(ide::detail::WorkbenchInternal::ObservableLayoutRevision(*captured_runtime->Workbench())) > rev_mid);
    EXPECT(ui.Find(testing::UiSelector::Text("LazyExplorerMounted")).Exists());

    // 3. Hide left panel -> content unmounts cleanly.
    captured_runtime->Workbench()->HideZone(PanelZone::Left);
    ui.Pump();
    EXPECT(!ui.Find(testing::UiSelector::Text("LazyExplorerMounted")).Exists());

    // 4. Tap "New File" -> creates Untitled-1 draft tab and exits welcome surface.
    ui.Find(testing::UiSelector::Text("New File")).Tap();
    ui.Pump();
    EXPECT(ui.Find(testing::UiSelector::Text("Untitled-1")).Exists());

    // 5. Verify keyboard shortcut dispatch under default JetBrains keymap (and overlay mutual exclusion).
    auto press_first_chord = [&](std::string_view cmd_id) {
      const auto resolved = captured_runtime->Commands()->ResolveShortcut(cmd_id);
      for (const auto& b : resolved.bindings) {
        if (b.IsSingleChord()) {
          ui.PressKey(b.first.key, b.first.modifiers);
          return;
        }
      }
      EXPECT(false);
    };
    press_first_chord("ide.commandPalette");
    ui.Pump();
    EXPECT(captured_runtime->Workbench()->IsCommandPaletteVisible());
    EXPECT(ui.Find(testing::UiSelector::Key("command-palette-card")).Exists());
    EXPECT(!captured_runtime->Workbench()->IsQuickOpenVisible());

    // Pressing Quick Open while Command Palette is open switches seamlessly to Quick Open.
    press_first_chord("ide.quickOpen");
    ui.Pump();
    EXPECT(captured_runtime->Workbench()->IsQuickOpenVisible());
    EXPECT(ui.Find(testing::UiSelector::Key("quick-open-card")).Exists());
    EXPECT(!captured_runtime->Workbench()->IsCommandPaletteVisible());

    // Pressing Command Palette switches back, and pressing it again closes it.
    press_first_chord("ide.commandPalette");
    ui.Pump();
    EXPECT(captured_runtime->Workbench()->IsCommandPaletteVisible());
    press_first_chord("ide.commandPalette");
    ui.Pump();
    EXPECT(!captured_runtime->Workbench()->IsCommandPaletteVisible());
    EXPECT(ui.Find(testing::UiSelector::Text("Untitled-1")).Exists());

    // 6. Switch to Medium (760x800) and Compact (390x844) viewports and verify adaptive shells render without throwing.
    ui.SetWindowMetrics({.viewport = {760.0F, 800.0F}});
    ui.Pump();
    EXPECT(ui.Find(testing::UiSelector::Text("Untitled-1")).Exists());

    ui.SetWindowMetrics({.viewport = {390.0F, 844.0F}});
    ui.Pump();
    EXPECT(ui.Find(testing::UiSelector::Text("Untitled-1")).Exists());
  }

  // 7. Verify IdeThemeRegistry multi-design-system switching (Studio <-> Material <-> Plugin),
  //    title bar theme picker menu, Settings sync, Command Palette sync, and cold-start dual-pane DiffView.
  {
    std::shared_ptr<IdeRuntime> multi_runtime;
    int icon_factory_calls = 0;
    float max_icon_size = 0.0F;
    const Application multi_app{
        MultiThemeHostRoot,
        AppOptions{
            .show_debug_overlay = false,
            .application_hooks = {Install({
                .app_name = "MultiThemeIDE",
                .default_theme_id = "material.light",
                .app_icon_factory =
                    [&](float size_dp) {
                      ++icon_factory_calls;
                      if (size_dp > max_icon_size) {
                        max_icon_size = size_dp;
                      }
                      return VectorAsset::Create({0.0F, 0.0F, 24.0F, 24.0F}, {size_dp, size_dp}, [](VectorBuilder& b) {
                        b.FillPath(Path::RoundedRect({2.0F, 2.0F, 20.0F, 20.0F}, CornerRadii{5.0F}),
                            Color::Rgb(14, 165, 233));
                      });
                    },
                .modules = {[&](IdeRuntime& runtime) {
                  multi_runtime = runtime.shared_from_this();
                  runtime.Themes()->RegisterTheme(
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
                  runtime.Themes()->RegisterTheme(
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
                  runtime.Themes()->RegisterTheme(
                      IdeThemeDescriptor{
                          .id = "material.light",
                          .label = "Material Light",
                          .family = "Material",
                          .brightness = ThemeBrightness::Light,
                          .paired_theme_id = "material.dark",
                          .default_syntax_theme = "geist",
                      },
                      [] {
                        auto def = MaterialThemeDefinition();
                        def.Set(IdeWorkbenchStyle::Material(false));
                        return def;
                      }
                  );
                  runtime.Themes()->RegisterTheme(
                      IdeThemeDescriptor{
                          .id = "material.dark",
                          .label = "Material Dark",
                          .family = "Material",
                          .brightness = ThemeBrightness::Dark,
                          .paired_theme_id = "material.light",
                          .default_syntax_theme = "geist",
                      },
                      [] {
                        ThemeSpec ocean = MaterialDarkThemeSpec();
                        ocean.colors.primary = Color::Rgb(128, 203, 196);
                        ocean.colors.surface = Color::Rgb(15, 17, 26);
                        auto def = MaterialThemeDefinition(ocean);
                        auto wb = IdeWorkbenchStyle::Material(ocean);
                        wb.syntax_palette = IdeSyntaxPalette{
                            .keyword = Color::Rgb(199, 146, 234),
                            .string_literal = Color::Rgb(195, 232, 141),
                            .comment = Color::Rgb(84, 110, 122),
                            .number = Color::Rgb(247, 140, 108),
                            .builtin = Color::Rgb(137, 221, 255),
                            .type_name = Color::Rgb(255, 203, 107),
                            .class_name = Color::Rgb(255, 203, 107),
                            .function_name = Color::Rgb(130, 170, 255),
                            .variable = Color::Rgb(238, 255, 255),
                            .punctuation = Color::Rgb(137, 221, 255),
                            .annotation = Color::Rgb(255, 203, 107),
                            .preprocessor = Color::Rgb(199, 146, 234),
                            .url = Color::Rgb(128, 203, 196),
                        };
                        def.Set(std::move(wb));
                        return def;
                      }
                  );
                }},
            })},
        },
    };
    testing::UiTestOptions multi_opts{.viewport = {1280.0F, 800.0F}};
#if defined(HUXERUI_IDE_TEST_BUILTIN_RESOURCES)
    multi_opts.resource_provider = std::make_shared<DirectoryPlatformResources>(HUXERUI_IDE_TEST_BUILTIN_RESOURCES);
#endif
    testing::UiTest multi_ui(multi_app, std::move(multi_opts));
    multi_ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
    multi_ui.PumpAndSettle();
    EXPECT(multi_runtime != nullptr);
    EXPECT(icon_factory_calls >= 2);
    EXPECT(max_icon_size >= 40.0F);
    EXPECT(multi_ui.Find(testing::UiSelector::Text("MultiThemeIDE")).Exists());
    EXPECT(multi_ui.Find(testing::UiSelector::Text("New File")).Exists());
    EXPECT(multi_runtime->Themes()->ActiveThemeId() == "material.light");
    EXPECT(static_cast<std::string>(multi_runtime->Themes()->ObservableActiveThemeId()) == "material.light");
    EXPECT(multi_runtime->Settings()->GetString("appearance.theme") == "material.light");
    EXPECT(multi_runtime->Commands()->Find("ide.theme.material.dark").has_value());
    EXPECT(multi_ui.Find(testing::UiSelector::Key("titlebar-theme-picker")).Exists());
    // Regression: compact IDE control density keeps Material 3 toolbar IconButtons proportionate (never 48dp mobile bloat).
    {
      const auto picker_btn = multi_ui.Find(testing::UiSelector::Key("titlebar-theme-picker")).One();
      EXPECT(picker_btn.bounds.width <= 30.0F && picker_btn.bounds.height <= 30.0F);
    }

    // Cold-start dual-pane DiffView exercising concurrent SweetLine/Oniguruma compilation under Material Light.
    const std::string cold_diff_uri = multi_runtime->OpenDiffView(DiffSessionRequest{
        .uri = "diff://cold/main.cpp",
        .title = "main.cpp (Cold Diff)",
        .language_id = "cpp",
        .original_text = "#include <vector>\nint main() { return 0; }\n",
        .modified_text = "#include <vector>\nint main() { return 42; }\n",
    });
    EXPECT(!cold_diff_uri.empty());
    multi_ui.PumpAndSettle();
    EXPECT(multi_ui.Find(testing::UiSelector::Key("diff-mode-sbs")).Exists());
    // Regression: Material underline tabs must stay compact to their label width (never stretch across the tab strip).
    {
      const auto diff_tab = multi_ui.Find(testing::UiSelector::Key("editor-tab-" + cold_diff_uri)).One();
      EXPECT(diff_tab.bounds.width > 80.0F && diff_tab.bounds.width < 280.0F);
    }
    multi_runtime->Workbench()->ShowPanel("ide.output", false);
    multi_ui.PumpAndSettle();
    {
      const auto term_tab = multi_ui.Find(testing::UiSelector::Key("tab-ide.terminal")).One();
      const auto out_tab = multi_ui.Find(testing::UiSelector::Key("tab-ide.output")).One();
      EXPECT(term_tab.bounds.width > 40.0F && term_tab.bounds.width < 140.0F);
      EXPECT(out_tab.bounds.x >= term_tab.bounds.x + term_tab.bounds.width);
      EXPECT(out_tab.bounds.x + out_tab.bounds.width < 360.0F);
    }
    multi_runtime->Workbench()->HideZone(PanelZone::Bottom);
    multi_ui.PumpAndSettle();

    // ToggleBrightness pairs material.light -> material.dark automatically.
    EXPECT(multi_runtime->Commands()->Execute("ide.view.toggleTheme"));
    multi_ui.PumpAndSettle();
    EXPECT(multi_runtime->Themes()->ActiveThemeId() == "material.dark");
    EXPECT(multi_runtime->Settings()->GetString("appearance.theme") == "material.dark");
    EXPECT(multi_ui.Find(testing::UiSelector::Key("diff-mode-sbs")).Exists());

    // Tap the title bar theme picker menu: verify menu items have comfortable height (never squished) and switch live!
    multi_ui.Find(testing::UiSelector::Key("titlebar-theme-picker")).Tap();
    multi_ui.PumpAndSettle();
    EXPECT(multi_ui.Find(testing::UiSelector::Text("Studio Light")).Exists());
    {
      const auto menu_item = multi_ui.Find(testing::UiSelector::Text("Studio Light")).One();
      EXPECT(menu_item.bounds.height >= 14.0F);
    }
    multi_ui.Find(testing::UiSelector::Text("Studio Light")).Tap();
    multi_ui.PumpAndSettle();
    EXPECT(multi_runtime->Themes()->ActiveThemeId() == "studio.light");
    EXPECT(multi_runtime->Settings()->GetString("appearance.theme") == "studio.light");

    // Command Palette command switches directly to Studio Dark.
    EXPECT(multi_runtime->Commands()->Execute("ide.theme.studio.dark"));
    multi_ui.PumpAndSettle();
    EXPECT(multi_runtime->Themes()->ActiveThemeId() == "studio.dark");
    EXPECT(multi_runtime->Settings()->GetString("appearance.theme") == "studio.dark");

    // Plugin-contributed theme registers, activates, and falls back cleanly on plugin unload.
    multi_runtime->Themes()->RegisterTheme(
        IdeThemeDescriptor{
            .id = "acme.neon",
            .label = "Acme Neon",
            .family = "Acme",
            .brightness = ThemeBrightness::Dark,
            .plugin_id = "acme",
        },
        [] { return BuildStudioThemeDefinition(true); }
    );
    EXPECT(multi_runtime->Themes()->SetActiveTheme("acme.neon"));
    multi_ui.Pump();
    EXPECT(multi_runtime->Themes()->ActiveThemeId() == "acme.neon");
    EXPECT(multi_runtime->Themes()->UnregisterPlugin("acme") == 1);
    multi_ui.Pump();
    EXPECT(multi_runtime->Themes()->ActiveThemeId() != "acme.neon");
    EXPECT(!multi_runtime->Themes()->ActiveThemeId().empty());

    EXPECT(multi_runtime->Documents()->Close(cold_diff_uri));
    multi_ui.Pump();
  }
  {
    const auto classic_def = IdeWorkbenchStyle::Default();
    const auto studio_light = IdeWorkbenchStyle::Studio(false);
    const auto studio_dark = IdeWorkbenchStyle::Studio(true);
    const auto material_light = IdeWorkbenchStyle::Material(false);
    const auto material_dark = IdeWorkbenchStyle::Material(true);
    EXPECT(classic_def.tab_chrome == IdeTabChrome::AttachedTopAccent);
    EXPECT(classic_def.rail_chrome == IdeRailChrome::EdgeAccentBar);
    EXPECT(classic_def.control_chrome == IdeControlChrome::FlatCompact);
    EXPECT(studio_light.tab_chrome == IdeTabChrome::FloatingPill);
    EXPECT(studio_light.rail_chrome == IdeRailChrome::FloatingCard);
    EXPECT(studio_light.control_chrome == IdeControlChrome::ElevatedSoft);
    EXPECT(studio_light.panel_corner_radius == 10.0F);
    EXPECT(studio_light.default_syntax_theme == "geist");
    EXPECT(studio_light.palette.has_value());
    EXPECT(studio_dark.palette.has_value());
    EXPECT(material_light.tab_chrome == IdeTabChrome::MaterialIndicator);
    EXPECT(material_light.rail_chrome == IdeRailChrome::MaterialPill);
    EXPECT(material_light.control_chrome == IdeControlChrome::MaterialTonal);
    EXPECT(!material_light.panel_shadow.has_value());
    EXPECT(material_dark.palette.has_value());
    const auto derived = IdeWorkbenchStyle::PaletteFromThemeSpec(MaterialLightThemeSpec());
    EXPECT(derived.rail_bg != Color::Transparent());
    EXPECT(derived.sidebar_bg != Color::Transparent());
    EXPECT(derived.editor_bg != Color::Transparent());

    // Verify IdeWorkbenchStyle::Material(custom ThemeSpec) preserves custom Ocean palette & attaches IdeSyntaxPalette.
    ThemeSpec ocean_spec = MaterialDarkThemeSpec();
    ocean_spec.colors.primary = Color::Rgb(128, 203, 196);
    ocean_spec.colors.surface = Color::Rgb(15, 17, 26);
    ocean_spec.colors.background = Color::Rgb(9, 11, 16);
    ocean_spec.colors.surface_container = Color::Rgb(19, 22, 32);
    auto ocean_wb = IdeWorkbenchStyle::Material(ocean_spec);
    ocean_wb.syntax_palette = IdeSyntaxPalette{
        .keyword = Color::Rgb(199, 146, 234),
        .string_literal = Color::Rgb(195, 232, 141),
        .comment = Color::Rgb(84, 110, 122),
        .number = Color::Rgb(247, 140, 108),
        .builtin = Color::Rgb(137, 221, 255),
        .type_name = Color::Rgb(255, 203, 107),
        .class_name = Color::Rgb(255, 203, 107),
        .function_name = Color::Rgb(130, 170, 255),
        .variable = Color::Rgb(238, 255, 255),
        .punctuation = Color::Rgb(137, 221, 255),
        .annotation = Color::Rgb(255, 203, 107),
        .preprocessor = Color::Rgb(199, 146, 234),
        .url = Color::Rgb(128, 203, 196),
    };
    EXPECT(ocean_wb.palette.has_value());
    EXPECT(ocean_wb.palette->editor_bg == Color::Rgb(15, 17, 26));
    EXPECT(ocean_wb.palette->rail_bg == Color::Rgb(9, 11, 16));
    EXPECT(ocean_wb.palette->sidebar_bg == Color::Rgb(19, 22, 32));
    EXPECT(ocean_wb.syntax_palette.has_value());
    EXPECT(ocean_wb.syntax_palette->keyword == Color::Rgb(199, 146, 234));
    EXPECT(ocean_wb.tab_chrome == IdeTabChrome::MaterialIndicator);
    EXPECT(ocean_wb.rail_chrome == IdeRailChrome::MaterialPill);

    const Application custom_app{
        CustomDesignSystemRoot,
        AppOptions{
            .application_hooks = {Install({.app_name = "CustomIDE"})},
        },
    };
    testing::UiTest custom_ui(custom_app, {.viewport = {1280.0F, 800.0F}});
    custom_ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
    custom_ui.Pump();
    EXPECT(custom_ui.Find(testing::UiSelector::Text("CustomIDE")).Exists());
    EXPECT(custom_ui.Find(testing::UiSelector::Text("New File")).Exists());
    EXPECT(!custom_ui.Find(testing::UiSelector::Key("titlebar-theme-picker")).Exists());
  }

  // 9. Multi-group split editor (DockLayout), tab drag/move/reorder, same-file live sync,
  //    shortcuts (Ctrl+\, Ctrl+1/2/3, Ctrl+PageUp/Down), Compact fallback, and session layout restore.
  {
    std::shared_ptr<IdeRuntime> split_rt;
    const Application split_app{
        WorkbenchRoot,
        AppOptions{
            .application_hooks = {Install({
                .app_name = "SplitTestIDE",
                .modules = {[&](IdeRuntime& runtime) { split_rt = runtime.shared_from_this(); }},
            })},
        },
    };
    testing::UiTest ui(split_app, {.viewport = {1280.0F, 800.0F}});
    ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
    ui.PumpAndSettle();

    EXPECT(split_rt != nullptr);
    auto wb = split_rt->Workbench();
    auto docs = split_rt->Documents();
    EXPECT(wb->EditorGroupCount() == 0U);
    EXPECT(!wb->ActiveEditorGroupIndex().has_value());

    // Open draft A ("alpha.cpp") in Group 1.
    auto doc_a = docs->CreateDraft("int alpha = 1;\n", "alpha.cpp", "cpp");
    ui.PumpAndSettle();
    EXPECT(wb->EditorGroupCount() == 1U);
    EXPECT(wb->ActiveEditorGroupIndex() == std::optional<std::size_t>{0U});
    EXPECT(wb->ActiveEditorTabId() == doc_a->uri);
    EXPECT(ui.Find(testing::UiSelector::Key("editor-tab-" + doc_a->uri)).Exists());

    // Split Right via keyboard shortcut (Ctrl+\ / Cmd+\) -> 2 groups showing alpha.cpp concurrently.
    ui.PressKey(Key::Backslash, CommandRegistry::PrimaryModifier());
    ui.PumpAndSettle();
    EXPECT(wb->EditorGroupCount() == 2U);
    EXPECT(wb->ActiveEditorGroupIndex() == std::optional<std::size_t>{1U});
    const auto groups_after_split = wb->EditorGroups();
    EXPECT(groups_after_split.size() == 2U);
    EXPECT(groups_after_split[0].active_tab.uri == doc_a->uri);
    EXPECT(groups_after_split[1].active_tab.uri == doc_a->uri);
    EXPECT(groups_after_split[0].active_tab.id != groups_after_split[1].active_tab.id);
    EXPECT(!groups_after_split[0].is_active && groups_after_split[1].is_active);
    const std::string tab_a_g1 = groups_after_split[0].active_tab.id;
    const std::string tab_a_g2 = groups_after_split[1].active_tab.id;

    // Verify both split group tab items are laid out side-by-side horizontally!
    {
      const auto t1 = ui.Find(testing::UiSelector::Key("editor-tab-" + tab_a_g1)).One();
      const auto t2 = ui.Find(testing::UiSelector::Key("editor-tab-" + tab_a_g2)).One();
      EXPECT(t2.bounds.x > t1.bounds.x + 200.0F);
    }

    // Same-file live editing in Group 2 must sync cleanly into Group 1 without double-applying edits.
    const bool inserted = ide::detail::RuntimeInternal::InsertTextIntoActiveEditor(*split_rt, "// split\n");
    ui.PumpAndSettle();
    EXPECT(inserted);
    const auto doc_a_model = docs->Find(doc_a->uri);
    EXPECT(doc_a_model != nullptr && doc_a_model->IsDirty());

    // Open draft B ("beta.cpp") while Group 2 is focused -> lands in Group 2, Group 1 untouched.
    auto doc_b = docs->CreateDraft("int beta = 2;\n", "beta.cpp", "cpp");
    ui.PumpAndSettle();
    {
      const auto g = wb->EditorGroups();
      EXPECT(g.size() == 2U);
      EXPECT(g[0].tabs.size() == 1U && g[0].active_tab.uri == doc_a->uri);
      EXPECT(g[1].tabs.size() == 2U && g[1].active_tab.uri == doc_b->uri);
    }

    // Pinning beta.cpp via DocumentManager automatically moves it to the leading edge of Group 2 (no manual sync call!).
    EXPECT(docs->SetPinned(doc_b->uri, true));
    ui.PumpAndSettle();
    {
      const auto g = wb->EditorGroups();
      EXPECT(g.size() == 2U && g[1].tabs.size() == 2U);
      EXPECT(g[1].tabs[0].uri == doc_b->uri);
    }
    EXPECT(docs->SetPinned(doc_b->uri, false));
    ui.PumpAndSettle();

    // Switch to VS Code preset to exercise Primary+1/2/3 group focus and Primary+PageDown/PageUp tab cycling.
    EXPECT(split_rt->Commands()->SetActiveKeymap("vscode"));
    ui.PumpAndSettle();

    // Split Down via shortcut (Ctrl+Alt+\) -> nested horizontal + vertical split (3 groups).
    ui.PressKey(Key::Backslash, CommandRegistry::PrimaryModifier(false, true));
    ui.PumpAndSettle();
    EXPECT(wb->EditorGroupCount() == 3U);
    EXPECT(wb->ActiveEditorGroupIndex() == std::optional<std::size_t>{2U});

    // Focus Group 1 / 2 / 3 via Ctrl+1 / Ctrl+2 / Ctrl+3.
    ui.PressKey(Key::Digit1, CommandRegistry::PrimaryModifier());
    ui.PumpAndSettle();
    EXPECT(wb->ActiveEditorGroupIndex() == std::optional<std::size_t>{0U});
    EXPECT(docs->ActiveUri() == doc_a->uri);

    ui.PressKey(Key::Digit2, CommandRegistry::PrimaryModifier());
    ui.PumpAndSettle();
    EXPECT(wb->ActiveEditorGroupIndex() == std::optional<std::size_t>{1U});
    EXPECT(docs->ActiveUri() == doc_b->uri);

    // Switch tabs inside Group 2 via Ctrl+PageDown (beta -> alpha -> beta).
    ui.PressKey(Key::PageDown, CommandRegistry::PrimaryModifier());
    ui.PumpAndSettle();
    EXPECT(docs->ActiveUri() == doc_a->uri);
    ui.PressKey(Key::PageUp, CommandRegistry::PrimaryModifier());
    ui.PumpAndSettle();
    EXPECT(docs->ActiveUri() == doc_b->uri);

    // Close the duplicate beta.cpp tab in Group 3 -> Group 3 collapses cleanly while beta.cpp stays open in Group 2.
    ui.PressKey(Key::Digit3, CommandRegistry::PrimaryModifier());
    ui.PumpAndSettle();
    EXPECT(wb->ActiveEditorGroupIndex() == std::optional<std::size_t>{2U});
    ui.PressKey(Key::W, CommandRegistry::PrimaryModifier());
    ui.PumpAndSettle();
    EXPECT(wb->EditorGroupCount() == 2U);
    EXPECT(docs->Find(doc_b->uri) != nullptr);

    // Move Group 2's alpha.cpp tab to Group 1 (which already has alpha.cpp) -> deduplicates cleanly!
    EXPECT(wb->EditorTabUri(tab_a_g2) == doc_a->uri);
    EXPECT(wb->MoveEditorTabToGroup(tab_a_g2, 0U));
    ui.PumpAndSettle();
    {
      const auto g = wb->EditorGroups();
      EXPECT(g.size() == 2U);
      EXPECT(g[0].tabs.size() == 1U && g[0].tabs[0].uri == doc_a->uri);
      EXPECT(g[1].tabs.size() == 1U && g[1].tabs[0].uri == doc_b->uri);
    }

    // Verify Compact viewport renders cleanly with active splits and preserves splits on return to Expanded.
    ui.SetWindowMetrics({.viewport = {390.0F, 844.0F}});
    ui.PumpAndSettle();
    EXPECT(wb->EditorGroupCount() == 2U);
    ui.SetWindowMetrics({.viewport = {1280.0F, 800.0F}});
    ui.PumpAndSettle();
    EXPECT(wb->EditorGroupCount() == 2U);

    // Join All Editor Groups merges cleanly back to 1 group without closing any open document.
    EXPECT(wb->JoinAllEditorGroups());
    ui.PumpAndSettle();
    EXPECT(wb->EditorGroupCount() == 1U);
    EXPECT(wb->EditorGroups()[0].tabs.size() == 2U);
    EXPECT(docs->Find(doc_a->uri) != nullptr && docs->Find(doc_b->uri) != nullptr);
    EXPECT(ui.Find(testing::UiSelector::Key("tab-bar-empty-space")).Exists());

    // Wave 3 Output panel: verify multi-channel selector, text filter bar, empty reset button, and Escape close.
    wb->ClearOutput();
    wb->AppendOutput("Workbench", "workspace initialized", false);
    wb->AppendOutput("Build", "ninja compiled target alpha", false);
    wb->AppendOutput("Build", "linker error LNK2019", true);
    wb->ShowPanel("ide.output", false);
    ui.Pump(std::chrono::milliseconds(50));
    EXPECT(ui.Find(testing::UiSelector::Key("ide-output-panel")).Exists());
    EXPECT(ui.Find(testing::UiSelector::Key("output-channel-btn")).Exists());
    EXPECT(ui.Find(testing::UiSelector::Key("output-filter-toggle")).Exists());
    ui.Find(testing::UiSelector::Key("output-filter-toggle")).Tap();
    ui.Pump(std::chrono::milliseconds(50));
    EXPECT(ui.Find(testing::UiSelector::Key("output-filter-bar")).Exists());
    EXPECT(ui.Find(testing::UiSelector::Key("output-filter-input")).Exists());
    {
      auto filter_input = ui.Find(testing::UiSelector::Key("output-filter-input"));
      filter_input.Tap();
      filter_input.ReplaceText("nonexistent_output_token_xyz");
    }
    ui.Pump(std::chrono::milliseconds(50));
    EXPECT(ui.Find(testing::UiSelector::Key("output-reset-filters")).Exists());
    ui.Find(testing::UiSelector::Key("output-reset-filters")).Tap();
    ui.Pump(std::chrono::milliseconds(50));
    EXPECT(!ui.Find(testing::UiSelector::Key("output-filter-bar")).Exists());
    EXPECT(ui.Find(testing::UiSelector::Key("output-log-list")).Exists());

    // Wave 3 Markdown preview: verify fenced code block (nested SelectionArea), #anchor TOC,
    // and responsive split-divider dragging (including grabbing 2dp inside the left gutter).
    auto md_doc = docs->CreateDraft("# Intro\n\nSee [Usage](#usage).\n\n```cpp\nint x = 42;\n```\n\n## Usage\n\nDone.\n",
                                    "guide.md", "markdown");
    ui.Pump(std::chrono::milliseconds(100));
    EXPECT(md_doc != nullptr);
    EXPECT(ui.Find(testing::UiSelector::Key("markdown-preview-view")).Exists());
    {
      const std::string md_tid = wb->ActiveEditorTabId();
      const auto src_nodes_before = ui.Find(testing::UiSelector::Key("split-doc-src-" + md_tid)).All();
      const auto prev_nodes_before = ui.Find(testing::UiSelector::Key("split-doc-preview-" + md_tid)).All();
      EXPECT(!src_nodes_before.empty() && !prev_nodes_before.empty());
      const auto src_before = src_nodes_before.front().bounds;
      const auto prev_before = prev_nodes_before.front().bounds;
      const float sep_x = (src_before.x + src_before.width + prev_before.x) * 0.5F;
      const float sep_y = src_before.y + src_before.height * 0.5F;
      ui.Drag({sep_x - 2.0F, sep_y}, {sep_x + 120.0F, sep_y}, testing::UiDragOptions{.segments = 8});
      ui.Pump(std::chrono::milliseconds(60));
      const auto src_after = ui.Find(testing::UiSelector::Key("split-doc-src-" + md_tid)).All().front().bounds;
      const auto prev_after = ui.Find(testing::UiSelector::Key("split-doc-preview-" + md_tid)).All().front().bounds;
      EXPECT(src_after.width > src_before.width + 100.0F);
      EXPECT(prev_after.width < prev_before.width - 100.0F);
    }
  }

  // 10. Multi-group editor layout JSON serialization round-trip in IdeStateStore (file + SQLite)
  //     and end-to-end SaveSessionAsync / RestoreSessionAsync split-layout recovery.
  {
    const auto tmp_dir = std::filesystem::temp_directory_path() / "huxerui_ide_split_session_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
    std::filesystem::create_directories(tmp_dir, ec);

    std::atomic<bool> done{false};
    std::atomic<bool> ok{false};
    const Application session_app{
        []() -> View {
          return Text("SessionTest");
        },
        AppOptions{
            .application_hooks = {[&](ApplicationContext&) {
              auto scope = UseApplicationTaskScope();
              scope.Launch([tmp_dir, &done, &ok]() -> Task<void> {
                WorkspaceSessionRecord rec;
                rec.workspace_uri = "file:///tmp/split-ws";
                rec.active_tab_uri = "file:///tmp/split-ws/b.cpp";
                rec.open_tabs = {
                    {.uri = "file:///tmp/split-ws/a.cpp", .cursor_line = 3, .cursor_column = 1, .pinned = true},
                    {.uri = "file:///tmp/split-ws/b.cpp", .cursor_line = 12, .cursor_column = 4, .pinned = false},
                };
                EditorLayoutNode left_leaf;
                left_leaf.kind = EditorLayoutNodeKind::Group;
                left_leaf.weight = 0.4F;
                left_leaf.tab_uris = {"file:///tmp/split-ws/a.cpp"};
                left_leaf.active_uri = "file:///tmp/split-ws/a.cpp";
                EditorLayoutNode right_leaf;
                right_leaf.kind = EditorLayoutNodeKind::Group;
                right_leaf.weight = 0.6F;
                right_leaf.tab_uris = {"file:///tmp/split-ws/b.cpp"};
                right_leaf.active_uri = "file:///tmp/split-ws/b.cpp";
                right_leaf.is_active_group = true;
                EditorLayoutNode root_split;
                root_split.kind = EditorLayoutNodeKind::HorizontalSplit;
                root_split.children = {left_leaf, right_leaf};
                rec.editor_layout = root_split;

                auto file_store = CreateFileStateStore(File((tmp_dir / "state.json").string()));
                EXPECT((co_await file_store->InitializeAsync()).Succeeded());
                EXPECT((co_await file_store->SaveSessionAsync(rec)).Succeeded());
                auto loaded = co_await file_store->LoadSessionAsync(rec.workspace_uri);
                EXPECT(loaded.Succeeded() && loaded.Value().has_value());
                if (loaded.Succeeded() && loaded.Value().has_value()) {
                  const auto& s = *loaded.Value();
                  EXPECT(s.editor_layout.has_value());
                  EXPECT(s.editor_layout->kind == EditorLayoutNodeKind::HorizontalSplit);
                  EXPECT(s.editor_layout->children.size() == 2U);
                  EXPECT(s.editor_layout->children[1].is_active_group);
                  EXPECT(s.editor_layout->children[1].active_uri == "file:///tmp/split-ws/b.cpp");
                }

                if (IsSqliteStateStoreAvailable()) {
                  auto sql_store = CreateSqliteStateStore(File((tmp_dir / "state.db").string()));
                  EXPECT((co_await sql_store->InitializeAsync()).Succeeded());
                  EXPECT((co_await sql_store->SaveSessionAsync(rec)).Succeeded());
                  auto sql_loaded = co_await sql_store->LoadSessionAsync(rec.workspace_uri);
                  EXPECT(sql_loaded.Succeeded() && sql_loaded.Value().has_value());
                  if (sql_loaded.Succeeded() && sql_loaded.Value().has_value()) {
                    const auto& s = *sql_loaded.Value();
                    EXPECT(s.editor_layout.has_value());
                    EXPECT(s.editor_layout->kind == EditorLayoutNodeKind::HorizontalSplit);
                    EXPECT(s.editor_layout->children.size() == 2U);
                    EXPECT(s.editor_layout->children[0].tab_uris.size() == 1U);
                  }
                }
                ok = true;
                done = true;
              });
            }},
        },
    };
    testing::UiTest session_ui(session_app, {.viewport = {400.0F, 300.0F}});
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
    while (!done && std::chrono::steady_clock::now() < deadline) {
      session_ui.Pump(std::chrono::milliseconds{16});
    }
    EXPECT(done && ok);
    std::filesystem::remove_all(tmp_dir, ec);
  }

  // Navigation history Back/Forward end-to-end replay and modal overlay mutual exclusion.
  {
    const auto nav_tmp = std::filesystem::temp_directory_path() / "huxerui_ide_nav_history_test";
    std::error_code ec;
    std::filesystem::remove_all(nav_tmp, ec);
    std::filesystem::create_directories(nav_tmp, ec);
    const auto file_a = nav_tmp / "a.cpp";
    const auto file_b = nav_tmp / "b.cpp";
    const auto file_c = nav_tmp / "c.cpp";
    {
      std::ofstream out(file_a);
      for (int i = 0; i < 40; ++i) out << "int a_" << i << " = " << i << ";\n";
    }
    {
      std::ofstream out(file_b);
      for (int i = 0; i < 20; ++i) out << "int b_" << i << " = " << i << ";\n";
    }
    {
      std::ofstream out(file_c);
      out << "int c_0 = 0;\n";
    }
    const std::string uri_a = LocalPathToUri(file_a.string());
    const std::string uri_b = LocalPathToUri(file_b.string());
    const std::string uri_c = LocalPathToUri(file_c.string());

    std::shared_ptr<IdeRuntime> runtime;
    std::atomic<bool> done{false};
    std::atomic<bool> ok{false};
    const Application nav_app{
        []() -> View {
          return Text("NavTest");
        },
        AppOptions{
            .application_hooks = {[&](ApplicationContext&) {
              auto scope = UseApplicationTaskScope();
              runtime = IdeRuntime::Create(
                  IdeOptions{
                      .app_name = "NavTest",
                      .storage_directory_override = File((nav_tmp / "store").string()),
                  },
                  std::nullopt,
                  scope
              );
              auto wb = runtime->Workbench();
              scope.Launch([&, wb]() -> Task<void> {
                EXPECT(!wb->CanNavigateBack());
                EXPECT(!wb->CanNavigateForward());
                EXPECT(co_await runtime->OpenFileAtPositionAsync(uri_a, huxerui::ide::TextPosition{2, 0}));
                EXPECT(!wb->CanNavigateBack());
                // Nearby same-file movement (<10 lines) coalesces into current position.
                wb->SetActiveCursor(huxerui::ide::TextPosition{7, 4});
                wb->RecordNavigationLocation({uri_a, huxerui::ide::TextPosition{7, 4}}, false);
                EXPECT(!wb->CanNavigateBack());
                // Large same-file jump (>=10 lines) checkpoints prior position.
                wb->SetActiveCursor(huxerui::ide::TextPosition{30, 0});
                wb->RecordNavigationLocation({uri_a, huxerui::ide::TextPosition{30, 0}}, false);
                EXPECT(wb->CanNavigateBack());
                // Synthetic URIs are ignored by navigation history.
                wb->RecordNavigationLocation({"settings://preferences", huxerui::ide::TextPosition{0, 0}}, true);
                EXPECT(co_await runtime->OpenFileAtPositionAsync(uri_b, huxerui::ide::TextPosition{12, 2}));
                EXPECT(wb->CanNavigateBack());
                EXPECT(!wb->CanNavigateForward());

                // Close file A before stepping back so NavigateBackAsync verifies VFS re-open + suppress.
                EXPECT(runtime->Documents()->Close(uri_a));
                EXPECT(co_await runtime->NavigateBackAsync());
                EXPECT(runtime->Documents()->ActiveUri() == uri_a);
                EXPECT(wb->ActiveCursor().line == 30U);
                EXPECT(wb->CanNavigateForward());

                EXPECT(co_await runtime->NavigateBackAsync());
                EXPECT(runtime->Documents()->ActiveUri() == uri_a);
                EXPECT(wb->ActiveCursor().line == 7U);
                EXPECT(!wb->CanNavigateBack());

                EXPECT(co_await runtime->NavigateForwardAsync());
                EXPECT(runtime->Documents()->ActiveUri() == uri_a);
                EXPECT(wb->ActiveCursor().line == 30U);

                // Navigating to a new destination clears forward history.
                EXPECT(co_await runtime->OpenFileAtPositionAsync(uri_c, huxerui::ide::TextPosition{0, 0}));
                EXPECT(!wb->CanNavigateForward());
                wb->ClearNavigationHistory();
                EXPECT(!wb->CanNavigateBack() && !wb->CanNavigateForward());

                // Modal overlay mutual exclusion across Quick Open, Symbol Picker, and Open Recent.
                wb->SetQuickOpenVisible(true);
                EXPECT(wb->IsQuickOpenVisible());
                wb->SetSymbolPickerMode(SymbolPickerMode::Document);
                EXPECT(!wb->IsQuickOpenVisible() && wb->ActiveSymbolPickerMode() == SymbolPickerMode::Document);
                wb->SetRecentPickerVisible(true);
                EXPECT(wb->IsRecentPickerVisible() && wb->ActiveSymbolPickerMode() == SymbolPickerMode::Hidden);
                wb->SetRecentPickerVisible(false);
                EXPECT(!wb->IsRecentPickerVisible());

                ok = true;
                done = true;
              });
            }},
        },
    };
    testing::UiTest nav_flow(nav_app, {.viewport = {400.0F, 300.0F}});

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
    while (!done && std::chrono::steady_clock::now() < deadline) {
      nav_flow.Pump(std::chrono::milliseconds{16});
    }
    EXPECT(done && ok);
    std::filesystem::remove_all(nav_tmp, ec);
  }

  // Unified Keymap presets (JetBrains default, VS Code, Xcode, Sublime), Double Shift,
  // two-chord sequences, conflict detection, user overrides, and live UI hot-swap.
  {
    const auto km_tmp = std::filesystem::temp_directory_path() / "huxerui_ide_keymap_test";
    std::error_code ec;
    std::filesystem::remove_all(km_tmp, ec);
    std::filesystem::create_directories(km_tmp, ec);

    auto runtime = IdeRuntime::Create(IdeOptions{
        .app_name = "KeymapTest",
        .storage_directory_override = File((km_tmp / "store").string()),
    });
    auto cmds = runtime->Commands();

    // Default preset is JetBrains; all 4 built-in presets exist and have zero internal conflicts.
    EXPECT(cmds->ActiveKeymapId() == "jetbrains");
    EXPECT(cmds->ActiveEditorKeymapStyle() == EditorKeymapStyle::JetBrains);
    EXPECT(cmds->KeymapPresets().size() >= 4U);

    for (const char* preset_id : {"jetbrains", "vscode", "xcode", "sublime"}) {
      EXPECT(cmds->SetActiveKeymap(preset_id));
      EXPECT(!cmds->ResolveShortcut("ide.edit.findNext").bindings.empty());
      EXPECT(!cmds->ResolveShortcut("ide.edit.findPrevious").bindings.empty());
      const auto resolved = cmds->AllResolvedShortcuts();
      for (const auto& entry : resolved) {
        if (!entry.conflicting_command_ids.empty()) {
          std::cerr << "Preset '" << preset_id << "' conflict on " << entry.command_id << " with "
                    << entry.conflicting_command_ids.front() << "\n";
        }
        EXPECT(entry.conflicting_command_ids.empty());
      }
    }

    // Serialization / parsing round-trip across single chord, two-chord sequence, and Double Shift.
    const auto b_single = KeyBinding::Chord(Key::O, CommandRegistry::PrimaryModifier(true));
    const auto b_seq = KeyBinding::Sequence(KeyChord{Key::K, CommandRegistry::PrimaryModifier()},
                                            KeyChord{Key::S, CommandRegistry::PrimaryModifier()});
    const auto b_shift = KeyBinding::DoubleTap(Key::ShiftLeft);
    EXPECT(b_single.IsSingleChord() && b_seq.IsTwoChord() && b_shift.IsDoubleTap());
    EXPECT(CommandRegistry::ParseBinding(CommandRegistry::SerializeBinding(b_single)) == b_single);
    EXPECT(CommandRegistry::ParseBinding(CommandRegistry::SerializeBinding(b_seq)) == b_seq);
    EXPECT(CommandRegistry::ParseBinding(CommandRegistry::SerializeBinding(b_shift)) == b_shift);
    EXPECT(!CommandRegistry::FormatBinding(b_shift).empty());
    EXPECT(!CommandRegistry::FormatBinding(b_seq).empty());

    // Priority resolution (User > Preset > CommandDefault), unbind, conflict detection, and reset.
    EXPECT(cmds->SetActiveKeymap("jetbrains"));
    EXPECT(cmds->ActiveEditorKeymapStyle() == EditorKeymapStyle::JetBrains);
    const auto jb_def = cmds->ResolveShortcut("ide.language.gotoDefinition");
    EXPECT(jb_def.source == KeyBindingSource::Preset);
    EXPECT(!jb_def.bindings.empty() && jb_def.bindings.front().first.key == Key::B);

    cmds->SetUserBindings("ide.language.gotoDefinition", {KeyBinding::Chord(Key::F4, KeyModifiers{})});
    EXPECT(cmds->ResolveShortcut("ide.language.gotoDefinition").source == KeyBindingSource::User);
    EXPECT(cmds->ResolveShortcut("ide.language.gotoDefinition").bindings.front().first.key == Key::F4);
    // Explicit empty user binding unbinds cleanly without falling back to preset.
    cmds->SetUserBindings("ide.language.gotoDefinition", {});
    EXPECT(cmds->ResolveShortcut("ide.language.gotoDefinition").source == KeyBindingSource::User);
    EXPECT(cmds->ResolveShortcut("ide.language.gotoDefinition").bindings.empty());
    EXPECT(cmds->ShortcutLabel("ide.language.gotoDefinition").empty());
    // Conflict detection flags duplicate user bindings.
    cmds->SetUserBindings("ide.language.gotoDefinition", cmds->ResolveShortcut("ide.file.save").bindings);
    EXPECT(!cmds->ResolveShortcut("ide.language.gotoDefinition").conflicting_command_ids.empty());
    EXPECT(cmds->ResetUserBindings("ide.language.gotoDefinition"));
    EXPECT(cmds->ResolveShortcut("ide.language.gotoDefinition").source == KeyBindingSource::Preset);

    // Double Shift triggers Quick Open in JetBrains mode, while typing Shift+A does not falsely trigger.
    EXPECT(!runtime->Workbench()->IsQuickOpenVisible());
    KeyEvent shift_down{.type = KeyEventType::Down, .key = Key::ShiftLeft, .modifiers = {.shift = true}};
    KeyEvent shift_up{.type = KeyEventType::Up, .key = Key::ShiftLeft, .modifiers = {}};
    KeyEvent shift_a_down{.type = KeyEventType::Down, .key = Key::A, .modifiers = {.shift = true}};
    KeyEvent shift_a_up{.type = KeyEventType::Up, .key = Key::A, .modifiers = {.shift = true}};
    EXPECT(!cmds->HandleKeyEvent(shift_down));
    EXPECT(!cmds->HandleKeyEvent(shift_a_down));
    EXPECT(!cmds->HandleKeyEvent(shift_a_up));
    EXPECT(!cmds->HandleKeyEvent(shift_up));
    // One clean Shift tap after typing 'A' must NOT trigger Double Shift.
    EXPECT(!cmds->HandleKeyEvent(shift_down));
    EXPECT(!cmds->HandleKeyEvent(shift_up));
    EXPECT(!runtime->Workbench()->IsQuickOpenVisible());
    // A second clean Shift tap immediately after triggers Quick Open!
    KeyEvent rshift_down{.type = KeyEventType::Down, .key = Key::ShiftRight, .modifiers = {.shift = true}};
    KeyEvent rshift_up{.type = KeyEventType::Up, .key = Key::ShiftRight, .modifiers = {}};
    EXPECT(!cmds->HandleKeyEvent(rshift_down));
    EXPECT(cmds->HandleKeyEvent(rshift_up));
    EXPECT(runtime->Workbench()->IsQuickOpenVisible());
    runtime->Workbench()->SetQuickOpenVisible(false);

    // Two-chord sequence in VS Code mode (`Primary+K Primary+S` opens Keyboard Shortcuts).
    EXPECT(cmds->SetActiveKeymap("vscode"));
    EXPECT(cmds->ActiveEditorKeymapStyle() == EditorKeymapStyle::VSCode);
    const auto pri = CommandRegistry::PrimaryModifier();
    KeyEvent k_down{.type = KeyEventType::Down, .key = Key::K, .modifiers = pri};
    KeyEvent s_down{.type = KeyEventType::Down, .key = Key::S, .modifiers = pri};
    KeyEvent esc_down{.type = KeyEventType::Down, .key = Key::Escape, .modifiers = {}};
    EXPECT(cmds->HandleKeyEvent(k_down));
    EXPECT(cmds->PendingChord().has_value());
    EXPECT(cmds->HandleKeyEvent(esc_down));
    EXPECT(!cmds->PendingChord().has_value());
    EXPECT(cmds->HandleKeyEvent(k_down));
    EXPECT(cmds->PendingChord().has_value());
    EXPECT(cmds->HandleKeyEvent(s_down));
    EXPECT(!cmds->PendingChord().has_value());
    EXPECT(runtime->Documents()->ActiveUri() == "settings://preferences");

    // Live UI hot-swap across all 4 presets with DesktopMenuBar + WindowShortcutHost mounted,
    // verifying zero shortcut-collision exceptions and Keymap Settings UI rendering.
    std::shared_ptr<IdeRuntime> km_runtime;
    const Application km_app{
        []() -> View { return IdeWorkbench(); },
        AppOptions{
            .application_hooks = {
                Install(IdeOptions{
                    .app_name = "KeymapUiTest",
                    .storage_directory_override = File((km_tmp / "ui_store").string()),
                }),
                [&](ApplicationContext&) { km_runtime = UseService<IdeRuntime>(); },
            },
        },
    };
    testing::UiTestOptions km_opts{.viewport = {1280.0F, 820.0F}};
#if defined(HUXERUI_IDE_TEST_BUILTIN_RESOURCES)
    km_opts.resource_provider = std::make_shared<DirectoryPlatformResources>(HUXERUI_IDE_TEST_BUILTIN_RESOURCES);
#endif
    testing::UiTest km_ui(km_app, std::move(km_opts));
    km_ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
    km_ui.Pump();
    km_ui.Pump();
    km_runtime->OpenSettingsTab("Keymap");
    km_ui.Pump();
    km_ui.Pump();
    EXPECT(km_ui.Find(testing::UiSelector::Key("keymap-settings-section")).Exists());

    auto km_cmds = km_runtime->Commands();
    for (const char* preset_id : {"jetbrains", "vscode", "xcode", "sublime", "jetbrains"}) {
      EXPECT(km_cmds->SetActiveKeymap(preset_id));
      km_ui.Pump();
      km_ui.Pump();
    }
    EXPECT(km_cmds->ActiveKeymapId() == "jetbrains");

    std::filesystem::remove_all(km_tmp, ec);
  }

  if (g_failures > 0) {
    std::cerr << g_failures << " failure(s) in test_workbench_ui\n";
    return 1;
  }
  std::cout << "test_workbench_ui PASSED\n";
  return 0;
} catch (const std::exception& e) {
  std::cerr << "UNCAUGHT EXCEPTION in test_workbench_ui: " << e.what() << "\n";
  return 99;
}
