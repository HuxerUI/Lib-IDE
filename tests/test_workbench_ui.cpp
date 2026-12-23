#include <huxerui/huxerui.h>
#include <huxerui/ide.h>
#include <huxerui/testing/ui_test.h>

#include <atomic>
#include <chrono>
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

View WorkbenchRoot() {
  return IdeWorkbench();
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
                  .dark_theme_default = true,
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

  // 0. Default IdeOptions uses Light theme.
  EXPECT(IdeOptions{}.dark_theme_default == false);

  // 1. Expanded desktop viewport (1280x800): welcome surface renders, collapsed panel is NOT built, empty edges hidden.
  testing::UiTest ui(app, {.viewport = {1280.0F, 800.0F}});
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.Pump();

  EXPECT(captured_runtime != nullptr);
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

  // 5. Verify WorkbenchController setters keep backing values and State<T> observables in lockstep.
  captured_runtime->Workbench()->SetDarkTheme(false);
  EXPECT(!captured_runtime->Workbench()->IsDarkTheme());
  EXPECT(!static_cast<bool>(captured_runtime->Workbench()->ObservableDarkTheme()));
  captured_runtime->Workbench()->SetQuickOpenVisible(true);
  EXPECT(captured_runtime->Workbench()->IsQuickOpenVisible());
  EXPECT(!captured_runtime->Workbench()->IsCommandPaletteVisible());
  captured_runtime->Workbench()->SetCommandPaletteVisible(true);
  EXPECT(!captured_runtime->Workbench()->IsQuickOpenVisible());
  EXPECT(captured_runtime->Workbench()->IsCommandPaletteVisible());
  captured_runtime->Workbench()->SetCommandPaletteVisible(false);
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Text("Untitled-1")).Exists());

  // 6. Switch to Medium (760x800) and Compact (390x844) viewports and verify adaptive shells render without throwing.
  ui.SetWindowMetrics({.viewport = {760.0F, 800.0F}});
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Text("Untitled-1")).Exists());

  ui.SetWindowMetrics({.viewport = {390.0F, 844.0F}});
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Text("Untitled-1")).Exists());

  if (g_failures > 0) {
    std::cerr << g_failures << " failure(s) in test_workbench_ui\n";
    return 1;
  }
  std::cout << "test_workbench_ui PASSED\n";
  return 0;
}
