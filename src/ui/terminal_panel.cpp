#include "ui/internal_ui.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <huxerui/huxerui.h>

#if defined(HUXERUI_IDE_HAS_TERMINAL)
#include <huxerui/terminal.h>
#endif

namespace huxerui::ide::ui {

#if defined(HUXERUI_IDE_HAS_TERMINAL)
namespace {

struct TerminalTab final {
  std::uint64_t id = 0;
  std::string title;
  terminal::TerminalSession session;
};

struct TerminalSessionController final {
  std::uint64_t next_id = 1;
  std::vector<std::shared_ptr<TerminalTab>> tabs;
  std::uint64_t active_id = 0;
  std::string last_error;
};

std::filesystem::path DetectDefaultShell() {
#if defined(_WIN32)
  if (const char* comspec = std::getenv("COMSPEC"); comspec && *comspec) {
    return std::filesystem::path(comspec);
  }
  return std::filesystem::path("cmd.exe");
#else
  if (const char* shell = std::getenv("SHELL"); shell && *shell) {
    return std::filesystem::path(shell);
  }
#if defined(__APPLE__)
  return std::filesystem::path("/bin/zsh");
#else
  return std::filesystem::path("/bin/sh");
#endif
#endif
}

std::string ShellDisplayName(const std::filesystem::path& shell_path, std::uint64_t id) {
  const std::string stem = shell_path.filename().string();
  if (!stem.empty()) {
    return id == 1 ? stem : (stem + " " + std::to_string(id));
  }
  return "Shell " + std::to_string(id);
}

std::optional<std::filesystem::path> ResolveWorkspaceDirectory(const std::shared_ptr<IdeRuntime>& runtime) {
  const auto snap = runtime->Workspace()->Snapshot();
  if (snap.active_folder_uri.empty()) {
    return std::nullopt;
  }
  if (const auto local = VfsRegistry::UriToLocalPath(snap.active_folder_uri)) {
    return std::filesystem::path(*local);
  }
  return std::nullopt;
}

terminal::TerminalCommandOptions BuildMobileWebCommands(std::shared_ptr<IdeRuntime> runtime) {
  terminal::TerminalCommandOptions opts;
  std::string prompt_prefix;
  if (runtime && !runtime->Options().app_name.empty()) {
    for (const char ch : runtime->Options().app_name) {
      if (std::isalnum(static_cast<unsigned char>(ch)) || ch == '-' || ch == '_') {
        prompt_prefix.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
      }
    }
  }
  opts.prompt = (prompt_prefix.empty() ? std::string("ide") : prompt_prefix) + "> ";
  opts.commands.push_back(terminal::TerminalCommand{
      .name = "pwd",
      .help = "Print active workspace URI",
      .handler = [runtime](terminal::TerminalCommandContext ctx) -> Task<int> {
        const auto snap = runtime->Workspace()->Snapshot();
        const std::string out = snap.active_folder_uri.empty() ? "(L0 single-file mode)\n"
                                                               : (snap.active_folder_uri + "\n");
        (void)co_await ctx.output.WriteAsync(out);
        co_return 0;
      },
  });
  opts.commands.push_back(terminal::TerminalCommand{
      .name = "ls",
      .help = "List indexed files in the active workspace",
      .handler = [runtime](terminal::TerminalCommandContext ctx) -> Task<int> {
        const auto files = runtime->Paths()->AllFiles();
        if (files.empty()) {
          (void)co_await ctx.output.WriteAsync("(no indexed workspace files)\n");
          co_return 0;
        }
        std::string out;
        const std::size_t cap = std::min<std::size_t>(files.size(), 50);
        for (std::size_t i = 0; i < cap; ++i) {
          out += files[i].relative_path + "\n";
        }
        if (files.size() > cap) {
          out += "... (" + std::to_string(files.size() - cap) + " more)\n";
        }
        (void)co_await ctx.output.WriteAsync(std::move(out));
        co_return 0;
      },
  });
  opts.commands.push_back(terminal::TerminalCommand{
      .name = "status",
      .help = "Show IDE platform capabilities and open tabs",
      .handler = [runtime](terminal::TerminalCommandContext ctx) -> Task<int> {
        const auto& caps = runtime->Capabilities();
        std::string out = "Platform: " + caps.platform_name + "\n";
        out += "Open tabs: " + std::to_string(runtime->Documents()->OpenDocuments().size()) + "\n";
        (void)co_await ctx.output.WriteAsync(std::move(out));
        co_return 0;
      },
  });
  opts.commands.push_back(terminal::TerminalCommand{
      .name = "theme",
      .help = "List or switch themes: theme [list | toggle | <id>]",
      .handler = [runtime](terminal::TerminalCommandContext ctx) -> Task<int> {
        const auto themes = runtime->Themes();
        const auto all = themes->AllThemes();
        if (all.empty()) {
          (void)co_await ctx.output.WriteAsync("No switchable themes registered by host.\n");
          co_return 0;
        }
        if (ctx.arguments.empty() || ctx.arguments[0] == "list") {
          const std::string cur = themes->ActiveThemeId();
          std::string out;
          for (const auto& t : all) {
            out += (t.id == cur ? "* " : "  ") + t.id + " (" + t.label + ")\n";
          }
          (void)co_await ctx.output.WriteAsync(std::move(out));
          co_return 0;
        }
        const std::string& arg = ctx.arguments[0];
        if (arg == "toggle") {
          if (themes->ToggleBrightness()) {
            const std::string active = themes->ActiveThemeId();
            (void)runtime->Settings()->Set("appearance.theme", active);
            (void)co_await ctx.output.WriteAsync("Theme switched to " + active + "\n");
          }
          co_return 0;
        }
        if (themes->SetActiveTheme(arg)) {
          (void)runtime->Settings()->Set("appearance.theme", arg);
          (void)co_await ctx.output.WriteAsync("Theme set to " + arg + "\n");
          co_return 0;
        }
        if (arg == "light" || arg == "dark") {
          const ThemeBrightness want = (arg == "dark") ? ThemeBrightness::Dark : ThemeBrightness::Light;
          for (const auto& t : all) {
            if (t.brightness == want) {
              (void)themes->SetActiveTheme(t.id);
              (void)runtime->Settings()->Set("appearance.theme", t.id);
              (void)co_await ctx.output.WriteAsync("Theme set to " + t.id + "\n");
              co_return 0;
            }
          }
        }
        (void)co_await ctx.output.WriteAsync("Unknown theme: " + arg + " (run 'theme list')\n");
        co_return 1;
      },
  });
  return opts;
}

Task<void> SpawnTerminalTabAsync(
    std::shared_ptr<IdeRuntime> runtime,
    std::shared_ptr<TerminalSessionController> state,
    State<std::uint64_t> revision
) {
  const std::uint64_t id = state->next_id++;
  if (runtime->Capabilities().local_shell) {
    terminal::TerminalShellOptions shell_opts;
    shell_opts.executable = DetectDefaultShell();
    shell_opts.working_directory = ResolveWorkspaceDirectory(runtime);
    const std::string title = ShellDisplayName(shell_opts.executable, id);
    auto opened = co_await terminal::OpenShellAsync(std::move(shell_opts));
    if (opened.Succeeded()) {
      auto tab = std::make_shared<TerminalTab>(TerminalTab{
          .id = id,
          .title = title,
          .session = opened.Value(),
      });
      state->tabs.push_back(std::move(tab));
      state->active_id = id;
      state->last_error.clear();
      revision = static_cast<std::uint64_t>(revision) + 1;
      co_return;
    }
    state->last_error = opened.Error().message;
  }

  // Mobile / Web or shell fallback: built-in interactive command session.
  auto cmd_res = terminal::CreateCommandSession(BuildMobileWebCommands(runtime));
  if (cmd_res.Succeeded()) {
    auto tab = std::make_shared<TerminalTab>(TerminalTab{
        .id = id,
        .title = "Console " + std::to_string(id),
        .session = cmd_res.Value(),
    });
    state->tabs.push_back(std::move(tab));
    state->active_id = id;
    state->last_error.clear();
  } else {
    state->last_error = cmd_res.Error().message;
  }
  revision = static_cast<std::uint64_t>(revision) + 1;
}

} // namespace
#endif // HUXERUI_IDE_HAS_TERMINAL

[[huxerui::composable]]
View TerminalPanelView(std::shared_ptr<IdeRuntime> runtime) {
  const ThemeSpec& theme = UseTheme();

#if defined(HUXERUI_IDE_HAS_TERMINAL)
  const auto tasks = UseTaskScope();
  const auto menu = UseMenu();
  auto revision = UseState<std::uint64_t>(0);
  auto holder = UseState<std::shared_ptr<TerminalSessionController>>(nullptr);
  if (!holder.Get()) {
    holder = std::make_shared<TerminalSessionController>();
  }
  const auto state = holder.Get();

  Lifecycle([runtime, state, tasks, revision] {
    if (state->tabs.empty()) {
      tasks.Launch([runtime, state, revision]() -> Task<void> {
        co_await SpawnTerminalTabAsync(runtime, state, revision);
      });
    }
    return [state] { state->tabs.clear(); };
  });

  const std::uint64_t rev = revision;
  (void)rev;

  const auto wb_style = UseIdeWorkbenchStyle();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const auto term_icon = ResolveIdeIcon("terminal", 12.5F);
  const auto close_icon = ResolveIdeIcon("close", 11.5F);
  const auto plus_icon = ResolveIdeIcon("plus", 14.0F);
  const auto trash_icon = ResolveIdeIcon("trash", 13.5F);

  auto close_tab = [state, tasks, revision](std::shared_ptr<TerminalTab> tab) {
    if (!tab) return;
    const std::uint64_t tid = tab->id;
    std::erase_if(state->tabs, [tid](const auto& t) { return t->id == tid; });
    if (state->active_id == tid) {
      state->active_id = state->tabs.empty() ? 0 : state->tabs.back()->id;
    }
    revision = static_cast<std::uint64_t>(revision) + 1;
    tasks.Launch([session = tab->session]() -> Task<void> { (void)co_await session.CloseAsync(); });
  };

  auto spawn_new = [runtime, state, tasks, revision] {
    tasks.Launch([runtime, state, revision]() -> Task<void> {
      co_await SpawnTerminalTabAsync(runtime, state, revision);
    });
  };

  namespace s = ::huxerui_ide::strings;
  const std::string close_term_label = UseIdeString(s::terminal_close, "Close Terminal");
  const std::string new_term_label = UseIdeString(s::terminal_new, "New Terminal");
  const std::string kill_term_label = UseIdeString(s::terminal_kill, "Kill Terminal");
  const std::string kill_active_label = UseIdeString(s::terminal_kill_active, "Kill Active Terminal");

  std::shared_ptr<TerminalTab> active_tab;
  std::vector<View> tab_buttons;
  for (const auto& tab : state->tabs) {
    const bool active = (tab->id == state->active_id);
    if (active) {
      active_tab = tab;
    }
    const std::uint64_t tid = tab->id;
    // Restrained neutral chip for secondary terminal sessions so it doesn't compete with the parent Terminal tab.
    const Color active_tab_bg =
        is_m3 ? theme.colors.surface_container_high : (is_flat ? pal.hover_bg : pal.elevated_bg);
    const Color active_tab_fg = theme.colors.on_surface;
    const Color active_icon_tint = theme.colors.primary;
    const Color active_border = (active && !is_m3) ? pal.hairline : Color::Transparent();
    View close_pill;
    if (close_icon) {
      close_pill = Row {
        Image(*close_icon)
            .Tint(theme.colors.on_surface_variant)
            .With(Frame{.width = 11.0F, .height = 11.0F}),
      }.With(
          Frame{.width = 18.0F, .height = 18.0F},
          MainAlign(MainAxisAlignment::Center),
          CrossAlign(CrossAxisAlignment::Center),
          CornerRadius(is_m3 ? 9.0F : 4.0F),
          PointerCursor(PointerCursorKind::Hand),
          Tooltip(close_term_label)
      ).OnClick([close_tab, tab] { close_tab(tab); });
    }
    tab_buttons.push_back(
        Row {
          term_icon
              ? View(Image(*term_icon)
                         .Tint(active ? active_icon_tint : theme.colors.on_surface_variant)
                         .With(Frame{.width = 12.5F, .height = 12.5F}))
              : View{},
          Text(tab->title)
              .Style(TextStyle{.font = Font::System(11.5F).WithWeight(active ? FontWeight::Medium : FontWeight::Regular),
                               .foreground = active ? active_tab_fg : theme.colors.on_surface_variant})
              .LineLimit(1),
          std::move(close_pill),
        }.With(
            Frame{.height = 24.0F},
            Padding(EdgeInsets{.top = 0.0F, .right = 4.0F, .bottom = 0.0F, .left = 8.0F}),
            Spacing(5.0F),
            CrossAlign(CrossAxisAlignment::Center),
            Background{active ? active_tab_bg : Color::Transparent()},
            Border(active_border, (active && !is_m3) ? 1.0F : 0.0F),
            CornerRadius(is_m3 ? 12.0F : (is_flat ? 4.0F : 6.0F)),
            PointerCursor(PointerCursorKind::Hand)
        )
            .OnClick([state, revision, tid] {
              state->active_id = tid;
              revision = static_cast<std::uint64_t>(revision) + 1;
            })
            .On<ViewEvents::ContextMenuRequested>([menu, spawn_new, close_tab, tab, new_term_label, kill_term_label](Point pt) {
              menu.ShowAt(pt, {
                  MakeIdeMenuItem("plus", new_term_label, spawn_new),
                  MenuSection{},
                  MakeIdeMenuItem("trash", kill_term_label, [close_tab, tab] { close_tab(tab); }),
              });
            })
            .Key("term-tab-" + std::to_string(tid))
    );
  }

  View add_btn = plus_icon ? View(IconButton(*plus_icon, new_term_label)
                                      .With(Tooltip(new_term_label))
                                      .OnClick(spawn_new))
                           : View(Button("+").OnClick(spawn_new));

  View kill_btn;
  if (active_tab && trash_icon) {
    kill_btn = IconButton(*trash_icon, kill_active_label)
                   .With(Tooltip(kill_active_label))
                   .OnClick([close_tab, active_tab] { close_tab(active_tab); });
  }

  View body;
  if (active_tab) {
    body = terminal::Terminal(active_tab->session, BuildIdeTerminalStyle(theme, pal))
               .On<terminal::TerminalEvents::LinkActivated>([runtime](const std::string& link) {
                 runtime->Workbench()->SetStatusMessage("Terminal link: " + link, false);
               })
               .With(Grow())
               .Key("term-view-" + std::to_string(active_tab->id));
  } else {
    body = Column {
      Spacer(),
      Text(state->last_error.empty() ? UseIdeString(s::terminal_no_session, "No active terminal session") : state->last_error)
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant}),
      Button(new_term_label)
          .With(Frame{.height = 28.0F},
                Background{theme.colors.primary},
                Foreground(theme.colors.on_primary),
                Border(Color::Transparent(), 0.0F),
                CornerRadius(is_m3 ? 14.0F : (is_flat ? 4.0F : 6.0F)))
          .OnClick(spawn_new),
      Spacer(),
    }.With(Grow(), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
  }

  return Column {
    Row {
      Row(std::move(tab_buttons)).With(Spacing(4.0F), Grow(), CrossAlign(CrossAxisAlignment::Center)),
      std::move(add_btn),
      std::move(kill_btn),
    }.With(
        Frame{.height = 28.0F},
        Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
        Spacing(2.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.sidebar_bg}
    ),
    Divider(),
    std::move(body),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), Background{pal.editor_bg});
#else
  return Column {
    Spacer(),
    Text(UseIdeString(::huxerui_ide::strings::terminal_unavailable,
                      "Terminal requires HUXERUI_IDE_ENABLE_TERMINAL=ON."))
        .With(Foreground(theme.colors.on_surface_variant)),
    Spacer(),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Center));
#endif
}

} // namespace huxerui::ide::ui
