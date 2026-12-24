#include <huxerui/huxerui.h>
#include <huxerui/ide.h>

#include <app_resources.h>
#include "nib_icon.h"
#include "nib_themes.h"
#include "projects/cmake_project_system.h"
#include "projects/huxerui_project_system.h"
#include "projects/makefile_project_system.h"

#include <utility>

using namespace huxerui;

namespace {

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

/// Nib registers its domain modules strictly through Lib-IDE's public API (<huxerui/ide.h>).
void RegisterNibModules(ide::IdeRuntime& runtime) {
  nib::RegisterNibThemes(runtime);
  RegisterBundledSyntaxes(runtime);

  // Register Nib's built-in ProjectSystems strictly through Lib-IDE's public ProjectManager API.
  const std::weak_ptr<ide::ProjectManager> projects = runtime.Projects();
  runtime.Projects()->RegisterSystem(
      ide::ProjectSystemDescriptor{
          .system_id = "huxerui",
          .display_name = "HuxerUI",
          .icon_id = "layers",
          .priority = 95,
          .manifest_patterns = {"HuxerUIProject.cmake"},
      },
      std::make_shared<nib::projects::HuxerUIProjectSystem>(projects)
  );
  runtime.Projects()->RegisterSystem(
      ide::ProjectSystemDescriptor{
          .system_id = "cmake",
          .display_name = "CMake",
          .icon_id = "build",
          .priority = 85,
          .manifest_patterns = {"CMakeLists.txt", "CMakePresets.json", "CMakeUserPresets.json", "*.cmake"},
      },
      std::make_shared<nib::projects::CMakeProjectSystem>(projects)
  );
  runtime.Projects()->RegisterSystem(
      ide::ProjectSystemDescriptor{
          .system_id = "makefile",
          .display_name = "Makefile",
          .icon_id = "wrench",
          .priority = 50,
          .manifest_patterns = {"Makefile", "GNUmakefile", "makefile", "*.mk"},
      },
      std::make_shared<nib::projects::MakefileProjectSystem>(projects)
  );

  runtime.Commands()->RegisterCommand(
      ide::CommandDescriptor{
          .id = "nib.about",
          .title = "About Nib",
          .category = "Nib",
      },
      [wb = runtime.Workbench(), caps = runtime.Capabilities(), syn = runtime.Syntaxes()](std::string_view) {
        const auto count = syn->RegisteredLanguages().size();
        wb->SetStatusMessage(
            "Nib IDE · Platform: " + caps.platform_name + " · " + std::to_string(count) + " grammars",
            false
        );
      }
  );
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
            .app_icon_factory = nib::MakeNibBrandIcon,
            .enable_builtin_panels = true,
            .modules = {RegisterNibModules},
        })},
        .window_hooks = {ide::InstallWindow()},
    },
};
