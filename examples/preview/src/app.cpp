#include <huxerui/huxerui.h>
#include <huxerui/ide.h>

#include <utility>

using namespace huxerui;

namespace {

void RegisterPreviewThemes(ide::IdeRuntime& runtime) {
  runtime.Themes()->RegisterTheme(
      ide::IdeThemeDescriptor{
          .id = "huxer.light",
          .label = "Huxer Light",
          .family = "Huxer",
          .brightness = ThemeBrightness::Light,
          .paired_theme_id = "huxer.dark",
      },
      [] { return HuxerThemeDefinition(); }
  );
  runtime.Themes()->RegisterTheme(
      ide::IdeThemeDescriptor{
          .id = "huxer.dark",
          .label = "Huxer Dark",
          .family = "Huxer",
          .brightness = ThemeBrightness::Dark,
          .paired_theme_id = "huxer.light",
      },
      [] { return HuxerDarkThemeDefinition(); }
  );
}

} // namespace

// Minimal domain-agnostic shell verifying that HuxerUI::IDE runs cleanly with zero Nib-specific code
// and inherits any host-supplied HuxerUI ThemeDefinition without forced preset lock-in.
View App() {
  const auto runtime = UseService<ide::IdeRuntime>();
  if (auto def = runtime->Themes()->BuildActiveThemeDefinition()) {
    return Theme(std::move(*def), ide::IdeWorkbench(runtime));
  }
  return ide::IdeWorkbench(runtime);
}

const Application application{
    App,
    AppOptions{
        .window = {
            .title = "Lib-IDE Preview",
            .initial_size = {1120.0F, 720.0F},
            .minimum_size = Size{480.0F, 360.0F},
            .center_on_open = true,
            .content_mode = WindowContentMode::EdgeToEdge,
            .chrome_mode = WindowChromeMode::Custom,
            .title_bar_height = 38.0F,
        },
        .show_debug_overlay = false,
        .application_hooks = {ide::Install({
            .app_name = "Lib-IDE Preview",
            .default_theme_id = "huxer.light",
            .builtin_features = ide::IdeBuiltinFeatures::None(),
            .modules = {RegisterPreviewThemes},
        })},
        .window_hooks = {ide::InstallWindow()},
    },
};
