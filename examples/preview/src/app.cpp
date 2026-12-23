#include <huxerui/huxerui.h>
#include <huxerui/ide.h>

using namespace huxerui;

// Minimal domain-agnostic shell verifying that HuxerUI::IDE runs cleanly with zero Nib-specific code.
View App() {
  return ide::IdeWorkbench();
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
            .title_bar_height = 36.0F,
        },
        .show_debug_overlay = false,
        .application_hooks = {ide::Install({
            .app_name = "Lib-IDE Preview",
            .dark_theme_default = false,
            .enable_builtin_panels = false,
        })},
        .window_hooks = {ide::InstallWindow()},
    },
};
