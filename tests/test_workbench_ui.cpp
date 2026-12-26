#include <huxerui/huxerui.h>
#include <huxerui/ide.h>
#include <huxerui/testing/ui_test.h>

#include <atomic>
#include <chrono>
#include <filesystem>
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

int main() {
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
          .window_hooks = {InstallWindow()},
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
    const std::uint64_t rev_before = static_cast<std::uint64_t>(captured_runtime->Workbench()->ObservableLayoutRevision());
    EXPECT(captured_runtime->Workbench()->MovePanelToZone("test.explorer", PanelZone::Right));
    ui.Pump();
    EXPECT(captured_runtime->Workbench()->EffectiveZone("test.explorer") == PanelZone::Right);
    EXPECT(captured_runtime->Workbench()->IsZoneVisible(PanelZone::Right));
    EXPECT(captured_runtime->Workbench()->ActivePanelInZone(PanelZone::Right) == "test.explorer");
    // Built-in panels still occupy Left, so Left remains visible and promotes another panel instead of showing test.explorer.
    EXPECT(captured_runtime->Workbench()->IsZoneVisible(PanelZone::Left));
    EXPECT(captured_runtime->Workbench()->ActivePanelInZone(PanelZone::Left) != "test.explorer");
    EXPECT(static_cast<std::uint64_t>(captured_runtime->Workbench()->ObservableLayoutRevision()) > rev_before);
    EXPECT(ui.Find(testing::UiSelector::Text("LazyExplorerMounted")).Exists());

    const std::uint64_t rev_mid = static_cast<std::uint64_t>(captured_runtime->Workbench()->ObservableLayoutRevision());
    EXPECT(captured_runtime->Workbench()->MovePanelToZone("test.explorer", PanelZone::Left));
    ui.Pump();
    EXPECT(captured_runtime->Workbench()->EffectiveZone("test.explorer") == PanelZone::Left);
    EXPECT(captured_runtime->Workbench()->IsZoneVisible(PanelZone::Left));
    EXPECT(captured_runtime->Workbench()->ActivePanelInZone(PanelZone::Left) == "test.explorer");
    EXPECT(!captured_runtime->Workbench()->IsZoneVisible(PanelZone::Right));
    EXPECT(captured_runtime->Workbench()->ActivePanelInZone(PanelZone::Right).empty());
    EXPECT(static_cast<std::uint64_t>(captured_runtime->Workbench()->ObservableLayoutRevision()) > rev_mid);
    EXPECT(ui.Find(testing::UiSelector::Text("LazyExplorerMounted")).Exists());

    // 3. Hide left panel -> content unmounts cleanly.
    captured_runtime->Workbench()->HideZone(PanelZone::Left);
    ui.Pump();
    EXPECT(!ui.Find(testing::UiSelector::Text("LazyExplorerMounted")).Exists());

    // 4. Tap "New File" -> creates Untitled-1 draft tab and exits welcome surface.
    ui.Find(testing::UiSelector::Text("New File")).Tap();
    ui.Pump();
    EXPECT(ui.Find(testing::UiSelector::Text("Untitled-1")).Exists());

    // 5. Verify keyboard shortcut dispatch (Cmd/Ctrl+Shift+P, Cmd/Ctrl+P, Cmd/Ctrl+B) and overlay mutual exclusion.
    ui.PressKey(Key::P, CommandRegistry::PrimaryModifier(true));
    ui.Pump();
    EXPECT(captured_runtime->Workbench()->IsCommandPaletteVisible());
    EXPECT(ui.Find(testing::UiSelector::Key("command-palette-card")).Exists());
    EXPECT(!captured_runtime->Workbench()->IsQuickOpenVisible());

    // Pressing Cmd/Ctrl+P while Command Palette is open switches seamlessly to Quick Open.
    ui.PressKey(Key::P, CommandRegistry::PrimaryModifier());
    ui.Pump();
    EXPECT(captured_runtime->Workbench()->IsQuickOpenVisible());
    EXPECT(ui.Find(testing::UiSelector::Key("quick-open-card")).Exists());
    EXPECT(!captured_runtime->Workbench()->IsCommandPaletteVisible());

    // Pressing Cmd/Ctrl+Shift+P switches back to Command Palette, and pressing it again closes it.
    ui.PressKey(Key::P, CommandRegistry::PrimaryModifier(true));
    ui.Pump();
    EXPECT(captured_runtime->Workbench()->IsCommandPaletteVisible());
    ui.PressKey(Key::P, CommandRegistry::PrimaryModifier(true));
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
            .window_hooks = {InstallWindow()},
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
            .window_hooks = {InstallWindow()},
        },
    };
    testing::UiTest custom_ui(custom_app, {.viewport = {1280.0F, 800.0F}});
    custom_ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
    custom_ui.Pump();
    EXPECT(custom_ui.Find(testing::UiSelector::Text("CustomIDE")).Exists());
    EXPECT(custom_ui.Find(testing::UiSelector::Text("New File")).Exists());
    EXPECT(!custom_ui.Find(testing::UiSelector::Key("titlebar-theme-picker")).Exists());
  }

  if (g_failures > 0) {
    std::cerr << g_failures << " failure(s) in test_workbench_ui\n";
    return 1;
  }
  std::cout << "test_workbench_ui PASSED\n";
  return 0;
}
