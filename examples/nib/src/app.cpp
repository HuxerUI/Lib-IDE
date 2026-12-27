#include <huxerui/huxerui.h>
#include <huxerui/ide.h>

#include <app_resources.h>
#include "nib_themes.h"

#include <memory>
#include <string>
#include <string_view>
#include <utility>

using namespace huxerui;

namespace {

std::string ResolveNibString(const ide::SettingsRegistry* settings,
                             StringResource resource,
                             std::string_view fallback) {
  try {
    if (const auto resources = UseService<Resources>()) {
      const std::string lang = settings ? settings->GetString("appearance.language", "auto") : std::string("auto");
      if (!lang.empty() && lang != "auto") {
        ResourceConfiguration cfg = resources->Configuration();
        cfg.locale = Locale::FromLanguageTag(lang);
        return resources->GetString(resource, cfg);
      }
      return resources->GetString(resource);
    }
  } catch (...) {
  }
  return std::string(fallback);
}

std::string ResolveNibFormat(const ide::SettingsRegistry* settings,
                             StringVariant value,
                             std::string_view fallback) {
  try {
    if (const auto resources = UseService<Resources>()) {
      const std::string lang = settings ? settings->GetString("appearance.language", "auto") : std::string("auto");
      if (!lang.empty() && lang != "auto") {
        ResourceConfiguration cfg = resources->Configuration();
        cfg.locale = Locale::FromLanguageTag(lang);
        return resources->GetString(value, cfg);
      }
      return resources->GetString(value);
    }
  } catch (...) {
  }
  return std::string(fallback);
}

void RegisterNibAboutCommand(ide::IdeRuntime& runtime) {
  auto settings = runtime.Settings();
  auto cmds = runtime.Commands();
  auto wb = runtime.Workbench();
  auto caps = runtime.Capabilities();
  auto syn = runtime.Syntaxes();

  auto lang_sub_holder = std::make_shared<ide::IdeSubscription>();
  auto register_about = [settings, cmds, wb, caps, syn](std::shared_ptr<ide::IdeSubscription> holder) {
    const auto* sptr = settings.get();
    (void)cmds->UnregisterCommand("nib.about");
    cmds->RegisterCommand(
        ide::CommandDescriptor{
            .id = "nib.about",
            .title = ResolveNibString(sptr, app::strings::about_title, "About Nib"),
            .category = "Nib",
        },
        [settings, wb, caps, syn, holder = std::move(holder)](std::string_view) {
          const auto count = syn->RegisteredLanguages().size();
          wb->SetStatusMessage(
              ResolveNibFormat(
                  settings.get(),
                  StringVariant::Format(app::strings::about_status_fmt, caps.platform_name, count),
                  "Nib IDE · Platform: " + caps.platform_name + " · " + std::to_string(count) + " grammars"),
              false
          );
        }
    );
  };

  register_about(lang_sub_holder);
  std::weak_ptr<ide::IdeSubscription> weak_holder = lang_sub_holder;
  *lang_sub_holder = settings->Subscribe(
      "appearance.language",
      [register_about, weak_holder](const std::string&, const ide::SettingValue&) {
        if (auto holder = weak_holder.lock()) {
          register_about(std::move(holder));
        }
      }
  );
}

/// Loads Nib's bundled SweetLine syntax grammars from HuxerUI app resources and registers them
/// strictly through Lib-IDE's public SyntaxRegistry API (`<huxerui/ide.h>`).
void RegisterBundledSyntaxes(ide::IdeRuntime& runtime) {
  std::shared_ptr<Resources> resources;
  try {
    resources = UseService<Resources>();
  } catch (...) {
    return;
  }
  if (!resources) {
    return;
  }

  auto reg = [&](const char* lang_id, const RawResource& res) {
    try {
      runtime.Syntaxes()->RegisterGrammarJson(lang_id, resources->GetRawResource(res).ReadString());
    } catch (...) {
    }
  };

  reg("c", app::raw::syntaxes_c_json);
  reg("cpp", app::raw::syntaxes_cpp_json);
  reg("objc", app::raw::syntaxes_objc_json);
  reg("cmake", app::raw::syntaxes_cmake_json);
  reg("makefile", app::raw::syntaxes_makefile_json);
  reg("jsonc", app::raw::syntaxes_jsonc_json);
  reg("yaml", app::raw::syntaxes_yaml_json);
  reg("toml", app::raw::syntaxes_toml_json);
  reg("xml", app::raw::syntaxes_xml_json);
  reg("html", app::raw::syntaxes_html_json);
  reg("css", app::raw::syntaxes_css_json);
  reg("javascript", app::raw::syntaxes_javascript_json);
  reg("typescript", app::raw::syntaxes_typescript_json);
  reg("tsx", app::raw::syntaxes_tsx_json);
  reg("python", app::raw::syntaxes_python_json);
  reg("rust", app::raw::syntaxes_rust_json);
  reg("go", app::raw::syntaxes_go_json);
  reg("java", app::raw::syntaxes_java_json);
  reg("kotlin", app::raw::syntaxes_kotlin_json);
  reg("swift", app::raw::syntaxes_swift_json);
  reg("dart", app::raw::syntaxes_dart_json);
  reg("shell", app::raw::syntaxes_shell_json);
  reg("markdown", app::raw::syntaxes_markdown_json);
  reg("sql", app::raw::syntaxes_sql_json);
  reg("dockerfile", app::raw::syntaxes_dockerfile_json);
  reg("diff", app::raw::syntaxes_diff_json);
  reg("gitignore", app::raw::syntaxes_gitignore_json);
}

/// Nib registers its core host modules strictly through Lib-IDE's public API (`<huxerui/ide.h>`).
/// Desktop project systems, language servers (`clice`, `mcppls`, `clangd`), and debug providers
/// (`nib.huxerui`, `nib.mcpp`, `nib.cpp`) are built and packaged as Nib's bundled PluginKit
/// extensions from `examples/plugins/`.
void RegisterNibModules(ide::IdeRuntime& runtime) {
  nib::RegisterNibThemes(runtime);
  RegisterBundledSyntaxes(runtime);
  RegisterNibAboutCommand(runtime);
}

} // namespace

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
            .title = "Nib",
            .initial_size = {1280.0F, 820.0F},
            .minimum_size = Size{360.0F, 480.0F},
            .center_on_open = true,
            .content_mode = WindowContentMode::EdgeToEdge,
            .chrome_mode = WindowChromeMode::Custom,
            .title_bar_height = 38.0F,
            .keyboard_avoidance = KeyboardAvoidance::Overlay,
        },
        .show_debug_overlay = false,
        .single_instance = true,
        .application_hooks = {ide::Install({
            .app_name = "Nib",
            .url_scheme = "nib",
            .default_theme_id = "nib.light",
            .app_icon = app::images::nib_logo,
            .builtin_features = ide::IdeBuiltinFeatures::All(),
            .fallback_git_author_name = "Nib User",
            .fallback_git_author_email = "nib@huxerui.local",
            .modules = {RegisterNibModules},
        })},
        .window_hooks = {ide::InstallWindow()},
    },
};
