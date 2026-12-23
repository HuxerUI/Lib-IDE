#include "ui/internal_ui.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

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

struct TerminalPanelState final {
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
  opts.prompt = "nib> ";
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
      .help = "Switch theme: theme dark | theme light",
      .handler = [runtime](terminal::TerminalCommandContext ctx) -> Task<int> {
        if (!ctx.arguments.empty() && ctx.arguments[0] == "light") {
          runtime->Workbench()->SetDarkTheme(false);
          (void)co_await ctx.output.WriteAsync("Theme set to light\n");
          co_return 0;
        }
        runtime->Workbench()->SetDarkTheme(true);
        (void)co_await ctx.output.WriteAsync("Theme set to dark\n");
        co_return 0;
      },
  });
  return opts;
}

Task<void> SpawnTerminalTabAsync(
    std::shared_ptr<IdeRuntime> runtime,
    std::shared_ptr<TerminalPanelState> state,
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
  auto holder = UseState<std::shared_ptr<TerminalPanelState>>(nullptr);
  if (!holder.Get()) {
    holder = std::make_shared<TerminalPanelState>();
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

  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = GetIdePalette(dark);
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

  std::shared_ptr<TerminalTab> active_tab;
  std::vector<View> tab_buttons;
  for (const auto& tab : state->tabs) {
    const bool active = (tab->id == state->active_id);
    if (active) {
      active_tab = tab;
    }
    const std::uint64_t tid = tab->id;
    tab_buttons.push_back(
        Row {
          term_icon
              ? View(Image(*term_icon)
                         .Tint(active ? theme.colors.primary : theme.colors.on_surface_variant)
                         .With(Frame{.width = 12.5F, .height = 12.5F}))
              : View{},
          Text(tab->title)
              .Style(TextStyle{.font = Font::System(11.5F).WithWeight(active ? FontWeight::Medium : FontWeight::Regular),
                               .foreground = active ? theme.colors.on_surface : theme.colors.on_surface_variant})
              .LineLimit(1),
          close_icon ? View(IconButton(*close_icon, "Close Terminal").OnClick([close_tab, tab] { close_tab(tab); }))
                     : View{},
        }.With(
            Frame{.height = 24.0F},
            Padding(EdgeInsets{.top = 0.0F, .right = 2.0F, .bottom = 0.0F, .left = 8.0F}),
            Spacing(5.0F),
            CrossAlign(CrossAxisAlignment::Center),
            Background{active ? pal.active_bg : Color::Transparent()},
            CornerRadius(4.0F),
            PointerCursor(PointerCursorKind::Hand)
        )
            .OnClick([state, revision, tid] {
              state->active_id = tid;
              revision = static_cast<std::uint64_t>(revision) + 1;
            })
            .On<ViewEvents::ContextMenuRequested>([menu, spawn_new, close_tab, tab](Point pt) {
              menu.ShowAt(pt, {
                  MakeIdeMenuItem("plus", "New Terminal", spawn_new),
                  MenuSection{},
                  MakeIdeMenuItem("trash", "Kill Terminal", [close_tab, tab] { close_tab(tab); }),
              });
            })
            .Key("term-tab-" + std::to_string(tid))
    );
  }

  View add_btn = plus_icon ? View(IconButton(*plus_icon, "New Terminal")
                                      .With(Tooltip("New Terminal"))
                                      .OnClick(spawn_new))
                           : View(Button("+").OnClick(spawn_new));

  View kill_btn;
  if (active_tab && trash_icon) {
    kill_btn = IconButton(*trash_icon, "Kill Active Terminal")
                   .With(Tooltip("Kill Active Terminal"))
                   .OnClick([close_tab, active_tab] { close_tab(active_tab); });
  }

  View body;
  if (active_tab) {
    body = terminal::Terminal(active_tab->session, BuildIdeTerminalStyle(dark, theme))
               .On<terminal::TerminalEvents::LinkActivated>([runtime](const std::string& link) {
                 runtime->Workbench()->SetStatusMessage("Terminal link: " + link, false);
               })
               .With(Grow())
               .Key("term-view-" + std::to_string(active_tab->id));
  } else {
    body = Column {
      Spacer(),
      Text(state->last_error.empty() ? "No active terminal session" : state->last_error)
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant}),
      Button("New Terminal")
          .With(Frame{.height = 28.0F},
                Background{theme.colors.primary},
                Foreground(theme.colors.on_primary),
                Border{.color = Color::Transparent(), .width = 0.0F},
                CornerRadius(6.0F))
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
    Text("Terminal requires HUXERUI_IDE_ENABLE_TERMINAL=ON.")
        .With(Foreground(theme.colors.on_surface_variant)),
    Spacer(),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Center));
#endif
}

} // namespace huxerui::ide::ui
