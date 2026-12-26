#include <huxerui/huxerui.h>
#include <huxerui/ide.h>

#include <app_resources.h>
#include "nib_themes.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace huxerui;

namespace {

/// Keeps Nib's C/C++ language settings and LanguageManager primary overrides synchronized
/// for the lifetime of the owning IdeRuntime without global state or reference cycles.
struct NibCppLanguageBridge final {
  ide::IdeSubscription settings_sub;
  ide::IdeSubscription override_sub;
  ide::IdeSubscription lang_sub;
  std::atomic<bool> syncing{false};
};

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

/// Builds clangd `initializationOptions` JSON (`fallbackFlags`) from synchronized project
/// workspace properties so unbuilt projects and newly added files resolve SDK/project headers.
std::string BuildClangdInitOptionsJson(const ide::sdk::LanguageWorkspaceEnv& env) {
  std::vector<std::string> flags;
  auto split_lines = [](std::string_view text) {
    std::vector<std::string> items;
    std::size_t pos = 0;
    while (pos <= text.size()) {
      const std::size_t nl = text.find('\n', pos);
      const std::string_view part =
          (nl == std::string_view::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
      if (!part.empty()) {
        items.emplace_back(part);
      }
      if (nl == std::string_view::npos) {
        break;
      }
      pos = nl + 1;
    }
    return items;
  };

  if (const auto it = env.properties.find("cpp.standard"); it != env.properties.end() && !it->second.empty()) {
    flags.push_back("-std=" + it->second);
  }
  if (const auto it = env.properties.find("cpp.system_include_dirs");
      it != env.properties.end() && !it->second.empty()) {
    for (const auto& dir : split_lines(it->second)) {
      flags.push_back("-isystem");
      flags.push_back(dir);
    }
  }
  if (const auto it = env.properties.find("cpp.include_dirs"); it != env.properties.end() && !it->second.empty()) {
    for (const auto& dir : split_lines(it->second)) {
      flags.push_back("-I");
      flags.push_back(dir);
    }
  }
  if (const auto it = env.properties.find("cpp.extra_flags"); it != env.properties.end() && !it->second.empty()) {
    for (const auto& flag : split_lines(it->second)) {
      flags.push_back(flag);
    }
  }
  if (flags.empty()) {
    return {};
  }

  return nlohmann::json{{"fallbackFlags", std::move(flags)}}.dump();
}

void RegisterNibLanguageServers(ide::IdeRuntime& runtime) {
  auto settings = runtime.Settings();
  auto languages = runtime.Languages();
  auto wb = runtime.Workbench();
  auto bridge = std::make_shared<NibCppLanguageBridge>();

  auto register_localized_nib_settings = [settings, cmds = runtime.Commands(), wb,
                                          caps = runtime.Capabilities(), syn = runtime.Syntaxes()] {
    const auto* sptr = settings.get();
    settings->Register(ide::SettingDescriptor{
        .id = "language.cpp.server",
        .category = "Language",
        .subcategory = ResolveNibString(sptr, app::strings::cpp_subcat, "C / C++"),
        .title = ResolveNibString(sptr, app::strings::cpp_server_title, "C/C++ Language Server"),
        .description = ResolveNibString(
            sptr, app::strings::cpp_server_desc,
            "Select the primary C/C++ language server. Auto prefers clice, then mcppls (C++ modules), then clangd."),
        .keywords = {"cpp", "c++", "lsp", "clice", "mcppls", "clangd", "modules"},
        .kind = ide::SettingKind::Enum,
        .default_value = std::string("auto"),
        .enum_options = {
            {.value = "auto",
             .label = ResolveNibString(sptr, app::strings::cpp_server_auto, "Auto (clice / mcppls / clangd)")},
            {.value = "nib.lsp.clice", .label = "clice"},
            {.value = "nib.lsp.mcppls", .label = "mcppls"},
            {.value = "nib.lsp.clangd", .label = "clangd"},
            {.value = "disabled", .label = ResolveNibString(sptr, app::strings::cpp_server_disabled, "Disabled")},
        },
        .order = 10,
    });
    settings->Register(ide::SettingDescriptor{
        .id = "language.cpp.clicePath",
        .category = "Language",
        .subcategory = ResolveNibString(sptr, app::strings::cpp_subcat, "C / C++"),
        .title = ResolveNibString(sptr, app::strings::cpp_clice_path_title, "clice Executable Path"),
        .description = ResolveNibString(
            sptr, app::strings::cpp_clice_path_desc,
            "Optional custom path to the clice binary (searches PATH when empty)."),
        .keywords = {"clice", "path", "binary", "lsp"},
        .kind = ide::SettingKind::String,
        .default_value = std::string{},
        .order = 20,
    });
    settings->Register(ide::SettingDescriptor{
        .id = "language.cpp.mcpplsPath",
        .category = "Language",
        .subcategory = ResolveNibString(sptr, app::strings::cpp_subcat, "C / C++"),
        .title = ResolveNibString(sptr, app::strings::cpp_mcppls_path_title, "mcppls Executable Path"),
        .description = ResolveNibString(
            sptr, app::strings::cpp_mcppls_path_desc,
            "Optional custom path to the mcppls C++ modules language server (searches PATH when empty)."),
        .keywords = {"mcppls", "mcpp", "modules", "path", "binary", "lsp"},
        .kind = ide::SettingKind::String,
        .default_value = std::string{},
        .order = 25,
    });
    settings->Register(ide::SettingDescriptor{
        .id = "language.cpp.clangdPath",
        .category = "Language",
        .subcategory = ResolveNibString(sptr, app::strings::cpp_subcat, "C / C++"),
        .title = ResolveNibString(sptr, app::strings::cpp_clangd_path_title, "clangd Executable Path"),
        .description = ResolveNibString(
            sptr, app::strings::cpp_clangd_path_desc,
            "Optional custom path to the clangd binary (searches PATH when empty)."),
        .keywords = {"clangd", "path", "binary", "lsp"},
        .kind = ide::SettingKind::String,
        .default_value = std::string{},
        .order = 30,
    });
    (void)cmds->UnregisterCommand("nib.about");
    cmds->RegisterCommand(
        ide::CommandDescriptor{
            .id = "nib.about",
            .title = ResolveNibString(sptr, app::strings::about_title, "About Nib"),
            .category = "Nib",
        },
        [settings, wb, caps, syn](std::string_view) {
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

  register_localized_nib_settings();
  bridge->lang_sub = settings->Subscribe(
      "appearance.language",
      [register_localized_nib_settings](const std::string&, const ide::SettingValue&) {
        register_localized_nib_settings();
      }
  );

  constexpr std::uint64_t kCppCaps =
      ide::sdk::LanguageCapabilities::kDiagnostics |
      ide::sdk::LanguageCapabilities::kCompletion |
      ide::sdk::LanguageCapabilities::kHover |
      ide::sdk::LanguageCapabilities::kDefinition |
      ide::sdk::LanguageCapabilities::kReferences |
      ide::sdk::LanguageCapabilities::kRename |
      ide::sdk::LanguageCapabilities::kDocumentSymbols |
      ide::sdk::LanguageCapabilities::kSemanticTokens |
      ide::sdk::LanguageCapabilities::kCodeActions |
      ide::sdk::LanguageCapabilities::kInlayHints |
      ide::sdk::LanguageCapabilities::kFormatting |
      ide::sdk::LanguageCapabilities::kDocumentHighlights |
      ide::sdk::LanguageCapabilities::kSignatureHelp;

  auto clice_adapter = std::make_shared<ide::LspLanguageAdapter>(ide::LspServerConfig{
      .provider_id = "nib.lsp.clice",
      .display_name = "clice",
      .executable = "clice",
      .base_arguments = {"--mode=pipe"},
      .resolve_executable = [settings]() { return settings->GetString("language.cpp.clicePath", ""); },
      .resolve_arguments =
          [](const ide::sdk::LanguageWorkspaceEnv&) { return std::vector<std::string>{"--mode=pipe"}; },
      .trigger_characters = {".", ":", ">", "/", "<", "\""},
      .log_callback =
          [wb](std::string_view line, bool is_err) { wb->AppendOutput("clice", std::string(line), is_err); },
  });
  languages->RegisterProvider(
      ide::sdk::LanguageDescriptor{
          .provider_id = "nib.lsp.clice",
          .display_name = "clice",
          .language_ids = {"c", "cpp", "objc"},
          .role = ide::sdk::ProviderRole::Primary,
          .priority = 100,
          .capabilities = kCppCaps,
          .trigger_characters = {".", ":", ">", "/", "<", "\""},
      },
      clice_adapter,
      {},
      [clice_adapter, bridge]() { return clice_adapter->IsAvailable(); }
  );

  auto mcppls_adapter = std::make_shared<ide::LspLanguageAdapter>(ide::LspServerConfig{
      .provider_id = "nib.lsp.mcppls",
      .display_name = "mcppls",
      .executable = "mcppls",
      .base_arguments = {"serve"},
      .resolve_executable = [settings]() { return settings->GetString("language.cpp.mcpplsPath", ""); },
      .resolve_arguments =
          [settings](const ide::sdk::LanguageWorkspaceEnv&) {
            std::vector<std::string> args = {"serve"};
            if (const std::string clangd_path = settings->GetString("language.cpp.clangdPath", "");
                !clangd_path.empty()) {
              args.push_back("--clangd");
              args.push_back(clangd_path);
            }
            if (const std::string mcpp_path = settings->GetString("plugin.nib.mcpp.mcpp_path", "");
                !mcpp_path.empty()) {
              args.push_back("--mcpp");
              args.push_back(mcpp_path);
            }
            return args;
          },
      .trigger_characters = {".", ":", ">", "/", "<", "\""},
      .log_callback =
          [wb](std::string_view line, bool is_err) { wb->AppendOutput("mcppls", std::string(line), is_err); },
  });
  languages->RegisterProvider(
      ide::sdk::LanguageDescriptor{
          .provider_id = "nib.lsp.mcppls",
          .display_name = "mcppls",
          .language_ids = {"c", "cpp", "objc"},
          .role = ide::sdk::ProviderRole::Primary,
          .priority = 80,
          .capabilities = kCppCaps,
          .trigger_characters = {".", ":", ">", "/", "<", "\""},
      },
      mcppls_adapter,
      {},
      [mcppls_adapter]() { return mcppls_adapter->IsAvailable(); }
  );

  auto clangd_adapter = std::make_shared<ide::LspLanguageAdapter>(ide::LspServerConfig{
      .provider_id = "nib.lsp.clangd",
      .display_name = "clangd",
      .executable = "clangd",
      .base_arguments = {"--background-index", "--pch-storage=memory", "--header-insertion=iwyu"},
      .resolve_executable = [settings]() { return settings->GetString("language.cpp.clangdPath", ""); },
      .resolve_arguments =
          [](const ide::sdk::LanguageWorkspaceEnv& env) {
            std::vector<std::string> args = {
                "--background-index",
                "--pch-storage=memory",
                "--header-insertion=iwyu",
            };
            if (const auto it = env.properties.find("cpp.compile_commands_dir");
                it != env.properties.end() && !it->second.empty()) {
              args.push_back("--compile-commands-dir=" + it->second);
            }
            return args;
          },
      .resolve_initialization_options = [](const ide::sdk::LanguageWorkspaceEnv& env) {
        return BuildClangdInitOptionsJson(env);
      },
      .trigger_characters = {".", ":", ">", "/", "<", "\""},
      .log_callback =
          [wb](std::string_view line, bool is_err) { wb->AppendOutput("clangd", std::string(line), is_err); },
  });
  languages->RegisterProvider(
      ide::sdk::LanguageDescriptor{
          .provider_id = "nib.lsp.clangd",
          .display_name = "clangd",
          .language_ids = {"c", "cpp", "objc"},
          .role = ide::sdk::ProviderRole::Primary,
          .priority = 50,
          .capabilities = kCppCaps,
          .trigger_characters = {".", ":", ">", "/", "<", "\""},
      },
      clangd_adapter,
      {},
      [clangd_adapter]() { return clangd_adapter->IsAvailable(); }
  );

  std::weak_ptr<NibCppLanguageBridge> weak_bridge = bridge;
  std::weak_ptr<ide::LanguageManager> weak_langs = languages;
  std::weak_ptr<ide::SettingsRegistry> weak_settings = settings;

  bridge->settings_sub = settings->Subscribe(
      "language.cpp.",
      [weak_bridge, weak_langs, weak_settings](const std::string& id, const ide::SettingValue&) {
        auto b = weak_bridge.lock();
        auto langs = weak_langs.lock();
        auto s = weak_settings.lock();
        if (!b || !langs || !s || b->syncing.exchange(true)) {
          return;
        }
        struct ResetGuard {
          std::atomic<bool>& flag;
          ~ResetGuard() { flag.store(false); }
        } guard{b->syncing};

        if (id == "language.cpp.clicePath" || id == "language.cpp.mcpplsPath" || id == "language.cpp.clangdPath") {
          langs->RefreshAvailability();
        }
        if (id == "language.cpp.server" || id == "language.cpp.clicePath" || id == "language.cpp.mcpplsPath" ||
            id == "language.cpp.clangdPath") {
          const std::string selected = s->GetString("language.cpp.server", "auto");
          langs->SetPrimaryOverride("c", selected);
          langs->SetPrimaryOverride("cpp", selected);
          langs->SetPrimaryOverride("objc", selected);
        }
      }
  );

  bridge->override_sub = languages->SubscribePrimaryOverrideChanged(
      [weak_bridge, weak_langs, weak_settings](std::string_view lang_id, std::string_view override_val) {
        if (lang_id != "c" && lang_id != "cpp" && lang_id != "objc") {
          return;
        }
        auto b = weak_bridge.lock();
        auto langs = weak_langs.lock();
        auto s = weak_settings.lock();
        if (!b || !langs || !s || b->syncing.exchange(true)) {
          return;
        }
        struct ResetGuard {
          std::atomic<bool>& flag;
          ~ResetGuard() { flag.store(false); }
        } guard{b->syncing};

        const std::string ov(override_val);
        for (const char* peer : {"c", "cpp", "objc"}) {
          if (lang_id != peer) {
            langs->SetPrimaryOverride(peer, ov);
          }
        }
        (void)s->Set("language.cpp.server", ov);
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

/// Nib registers its core host modules strictly through Lib-IDE's public API (<huxerui/ide.h>).
/// Desktop project systems and debug providers (`nib.huxerui`, `nib.mcpp`, `nib.cpp`) are built
/// and packaged as Nib's bundled PluginKit extensions from `examples/plugins/`.
void RegisterNibModules(ide::IdeRuntime& runtime) {
  nib::RegisterNibThemes(runtime);
  RegisterBundledSyntaxes(runtime);
  RegisterNibLanguageServers(runtime);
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
