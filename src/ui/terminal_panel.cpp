#include "ui/internal_ui.h"
#include "core/runtime_internal.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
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
  std::uint64_t session_gen = 1;
  std::string title;
  std::optional<std::filesystem::path> working_directory;
  terminal::TerminalSession session;
};

struct TerminalSessionController final {
  std::uint64_t next_id = 1;
  std::vector<std::shared_ptr<TerminalTab>> tabs;
  std::uint64_t active_id = 0;
  std::uint64_t last_handled_action_rev = 0;
  std::string last_error;
};

std::filesystem::path DetectDefaultShell(const std::shared_ptr<IdeRuntime>& runtime) {
  if (runtime && runtime->Settings()) {
    std::string custom = runtime->Settings()->GetString("terminal.defaultShell", {});
    while (!custom.empty() && std::isspace(static_cast<unsigned char>(custom.front()))) {
      custom.erase(custom.begin());
    }
    while (!custom.empty() && std::isspace(static_cast<unsigned char>(custom.back()))) {
      custom.pop_back();
    }
    if (!custom.empty()) {
      std::filesystem::path p(custom);
      std::error_code ec;
      if (std::filesystem::is_regular_file(p, ec)) {
        return p;
      }
      if (auto on_path = FindExecutableOnPath(custom)) {
        return std::filesystem::path(*on_path);
      }
    }
  }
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

std::size_t ResolveScrollbackLines(const std::shared_ptr<IdeRuntime>& runtime) {
  if (runtime && runtime->Settings()) {
    const std::int64_t raw = runtime->Settings()->GetInt("terminal.scrollbackLines", 10000);
    return static_cast<std::size_t>(std::clamp<std::int64_t>(raw, 500, 100000));
  }
  return 10000U;
}

std::string ShellDisplayName(const std::filesystem::path& shell_path,
    const std::optional<std::filesystem::path>& cwd, std::uint64_t id) {
  const std::string stem = shell_path.filename().string();
  std::string base = !stem.empty() ? stem : ("Shell " + std::to_string(id));
  if (cwd && !cwd->filename().string().empty() && id > 1) {
    return base + " · " + cwd->filename().string();
  }
  return id == 1 ? base : (base + " " + std::to_string(id));
}

std::optional<std::filesystem::path> ResolveWorkspaceDirectory(const std::shared_ptr<IdeRuntime>& runtime) {
  const auto snap = runtime->Workspace()->Snapshot();
  if (snap.active_folder_uri.empty()) {
    return std::nullopt;
  }
  if (const auto local = UriToLocalPath(snap.active_folder_uri)) {
    return std::filesystem::path(*local);
  }
  return std::nullopt;
}

/// Detects clickable compiler/runtime file paths (`path:line:col`, `path:line`, `path(line,col)`, or plain
/// workspace file paths) inside a terminal logical line, declining HTTP(S) URLs so built-in URL detection handles them.
std::optional<terminal::TerminalLinkMatch> DetectTerminalFileLink(const terminal::TerminalLinkContext& ctx,
    const std::optional<std::filesystem::path>& tab_cwd, const std::optional<std::filesystem::path>& workspace_dir) {
  const auto detected = detail::DetectTerminalFileLinkInLine(
      ctx.line,
      ctx.byte_offset,
      tab_cwd ? tab_cwd->string() : std::string{},
      workspace_dir ? workspace_dir->string() : std::string{}
  );
  if (!detected) {
    return std::nullopt;
  }
  return terminal::TerminalLinkMatch{
      .start = detected->start,
      .length = detected->length,
      .target = detected->uri + "|" + std::to_string(detected->line0) + "|" + std::to_string(detected->col0),
      .tag = "file",
  };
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

Task<std::optional<terminal::TerminalSession>> CreateSessionForDirectoryAsync(std::shared_ptr<IdeRuntime> runtime,
    std::optional<std::filesystem::path> cwd, std::string& out_title, std::string& out_error, std::uint64_t id) {
  terminal::TerminalSessionOptions session_opts;
  session_opts.scrollback_lines = ResolveScrollbackLines(runtime);

  if (runtime->Capabilities().local_shell) {
    terminal::TerminalShellOptions shell_opts;
    shell_opts.executable = DetectDefaultShell(runtime);
    shell_opts.working_directory = cwd;
    out_title = ShellDisplayName(shell_opts.executable, cwd, id);
    auto opened = co_await terminal::OpenShellAsync(std::move(shell_opts), session_opts);
    if (opened.Succeeded()) {
      out_error.clear();
      co_return opened.Value();
    }
    out_error = opened.Error().message;
  }

  auto cmd_res = terminal::CreateCommandSession(BuildMobileWebCommands(runtime), session_opts);
  if (cmd_res.Succeeded()) {
    out_title = "Console " + std::to_string(id);
    out_error.clear();
    co_return cmd_res.Value();
  }
  out_error = cmd_res.Error().message;
  co_return std::nullopt;
}

Task<std::shared_ptr<TerminalTab>> SpawnTerminalTabAsync(std::shared_ptr<IdeRuntime> runtime,
    std::shared_ptr<TerminalSessionController> state, State<std::uint64_t> revision,
    std::optional<std::filesystem::path> explicit_cwd = std::nullopt) {
  const std::uint64_t id = state->next_id++;
  auto cwd = explicit_cwd.has_value() ? std::move(explicit_cwd) : ResolveWorkspaceDirectory(runtime);
  std::string title;
  std::string err;
  auto created = co_await CreateSessionForDirectoryAsync(runtime, cwd, title, err, id);
  if (created) {
    auto tab = std::make_shared<TerminalTab>(TerminalTab{
        .id = id,
        .title = std::move(title),
        .working_directory = std::move(cwd),
        .session = *created,
    });
    state->tabs.push_back(tab);
    state->active_id = id;
    state->last_error.clear();
    revision = static_cast<std::uint64_t>(revision) + 1;
    co_return tab;
  }
  state->last_error = std::move(err);
  revision = static_cast<std::uint64_t>(revision) + 1;
  co_return nullptr;
}

Task<void> RestartTerminalTabAsync(std::shared_ptr<IdeRuntime> runtime, std::shared_ptr<TerminalSessionController> state,
    std::shared_ptr<TerminalTab> target_tab, State<std::uint64_t> revision) {
  if (!target_tab) {
    co_return;
  }
  const auto old_session = target_tab->session;
  std::string title;
  std::string err;
  auto fresh = co_await CreateSessionForDirectoryAsync(runtime, target_tab->working_directory, title, err, target_tab->id);
  if (fresh) {
    target_tab->session_gen += 1U;
    target_tab->title = std::move(title);
    target_tab->session = *fresh;
    state->last_error.clear();
    revision = static_cast<std::uint64_t>(revision) + 1;
    (void)co_await old_session.CloseAsync();
  } else {
    state->last_error = std::move(err);
    revision = static_cast<std::uint64_t>(revision) + 1;
  }
}

} // namespace
#endif // HUXERUI_IDE_HAS_TERMINAL

[[huxerui::composable]]
View TerminalPanelView(std::shared_ptr<IdeRuntime> runtime) {
  const ThemeSpec& theme = UseTheme();

#if defined(HUXERUI_IDE_HAS_TERMINAL)
  const auto tasks = UseTaskScope();
  const auto menu = UseMenu();
  const auto application = UseApplication();
  const auto clipboard = TryUseClipboard();
  auto revision = UseState<std::uint64_t>(0);
  auto search_open = UseState(false);
  auto search_query = UseState(TextEditingValue{});
  auto search_case = UseState(false);
  auto search_word = UseState(false);
  auto search_focus = UseViewHandle();
  auto search_focus_rev = UseState<std::uint64_t>(0);
  auto term_focus = UseViewHandle();
  auto tab_scroll = UseScrollController();
  const auto active_tab_bounds = UseState(std::make_shared<HorizontalTabBounds>()).Get();
  auto holder = UseState<std::shared_ptr<TerminalSessionController>>(nullptr);
  if (!holder.Get()) {
    holder = std::make_shared<TerminalSessionController>();
  }
  const auto state = holder.Get();

  (void)static_cast<std::uint64_t>(runtime->Settings()->ObservableRevision());
  const float term_font_size = static_cast<float>(runtime->Settings()->GetFloat("terminal.fontSize", 12.5));
  const auto action_req = detail::RuntimeInternal::ObservableTerminalActionRequest(*runtime).Get();

  Lifecycle([runtime, state, tasks, revision] {
    const auto initial_req = detail::RuntimeInternal::ObservableTerminalActionRequest(*runtime).Get();
    const bool has_pending_action =
        initial_req.revision > 0U && initial_req.revision != state->last_handled_action_rev &&
        initial_req.kind != detail::TerminalActionKind::None;
    if (state->tabs.empty() && !has_pending_action) {
      tasks.Launch([runtime, state, revision]() -> Task<void> {
        (void)co_await SpawnTerminalTabAsync(runtime, state, revision);
      });
    }
    return [state] { state->tabs.clear(); };
  });

  Lifecycle(
      [runtime, state, tasks, revision, action_req] {
        if (action_req.revision == 0U || action_req.revision == state->last_handled_action_rev) {
          return;
        }
        state->last_handled_action_rev = action_req.revision;
        if (action_req.kind == detail::TerminalActionKind::NewInDirectory) {
          std::optional<std::filesystem::path> cwd;
          if (!action_req.directory_path.empty()) {
            cwd = std::filesystem::path(action_req.directory_path);
          }
          tasks.Launch([runtime, state, revision, cwd = std::move(cwd)]() mutable -> Task<void> {
            (void)co_await SpawnTerminalTabAsync(runtime, state, revision, std::move(cwd));
          });
        } else if (action_req.kind == detail::TerminalActionKind::SendText && !action_req.text.empty()) {
          tasks.Launch([runtime, state, revision, text = action_req.text, execute = action_req.execute]() -> Task<void> {
            std::shared_ptr<TerminalTab> target;
            for (const auto& t : state->tabs) {
              if (t && t->id == state->active_id) {
                target = t;
                break;
              }
            }
            if (!target && !state->tabs.empty()) {
              target = state->tabs.back();
              state->active_id = target->id;
            }
            if (!target || target->session.Snapshot().status != terminal::TerminalStatus::Open) {
              target = co_await SpawnTerminalTabAsync(runtime, state, revision);
            }
            if (target) {
              (void)co_await target->session.SendTextAsync(
                  text, terminal::TerminalSendOptions{.bracketed_paste = true, .execute = execute});
            }
          });
        }
      },
      action_req.revision
  );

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
  const auto refresh_icon = ResolveIdeIcon("refresh", 13.0F);
  const auto stop_icon = ResolveIdeIcon("stop", 12.0F);
  const auto clear_icon = ResolveIdeIcon("eraser", 13.0F);
  const auto search_icon = ResolveIdeIcon("search", 13.0F);
  const auto prev_icon = ResolveIdeIcon("arrow_up", 12.5F);
  const auto next_icon = ResolveIdeIcon("arrow_down", 12.5F);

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
      (void)co_await SpawnTerminalTabAsync(runtime, state, revision);
    });
  };

  auto restart_tab = [runtime, state, tasks, revision](std::shared_ptr<TerminalTab> tab) {
    if (!tab) return;
    tasks.Launch([runtime, state, tab, revision]() -> Task<void> {
      co_await RestartTerminalTabAsync(runtime, state, tab, revision);
    });
  };

  namespace s = ::huxerui_ide::strings;
  const std::string close_term_label = UseIdeString(s::terminal_close, "Close Terminal");
  const std::string new_term_label = UseIdeString(s::terminal_new, "New Terminal");
  const std::string restart_term_label = UseIdeString(s::terminal_restart, "Restart Terminal");
  const std::string interrupt_term_label = UseIdeString(s::terminal_interrupt, "Interrupt (Ctrl+C)");
  const std::string clear_term_label = UseIdeString(s::terminal_clear, "Clear Terminal");
  const std::string paste_term_label = UseIdeString(s::terminal_paste, "Paste");
  const std::string find_term_label = UseIdeString(s::terminal_find, "Find in Terminal");
  const std::string kill_term_label = UseIdeString(s::terminal_kill, "Kill Terminal");
  const std::string kill_active_label = UseIdeString(s::terminal_kill_active, "Kill Active Terminal");

  std::shared_ptr<TerminalTab> active_tab;
  std::optional<terminal::TerminalSnapshot> active_snap;
  std::vector<View> tab_buttons;
  for (const auto& tab : state->tabs) {
    const bool active = (tab->id == state->active_id);
    const terminal::TerminalSnapshot snap = tab->session.Snapshot();
    if (active) {
      active_tab = tab;
      active_snap = snap;
    }
    const std::uint64_t tid = tab->id;
    const bool is_exited = (snap.status == terminal::TerminalStatus::Exited ||
                            snap.status == terminal::TerminalStatus::Closed);
    const bool is_failed = (snap.status == terminal::TerminalStatus::Failed);
    const int exit_code = (snap.exit && snap.exit->code) ? *snap.exit->code : 0;
    const bool bad_exit = is_failed || (is_exited && exit_code != 0);

    std::string status_badge;
    if (is_failed) {
      status_badge = UseIdeString(s::terminal_failed, "failed");
    } else if (is_exited) {
      status_badge = UseIdeFormat(StringVariant::Format(s::terminal_exited_fmt, exit_code),
                                  "exited " + std::to_string(exit_code));
    }

    const Color active_tab_bg =
        is_m3 ? theme.colors.surface_container_high : (is_flat ? pal.hover_bg : pal.elevated_bg);
    const Color active_tab_fg = theme.colors.on_surface;
    const Color active_icon_tint = bad_exit ? theme.colors.error : theme.colors.primary;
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
    View tab_pill =
        Row {
          term_icon
              ? View(Image(*term_icon)
                         .Tint(active ? active_icon_tint
                                      : (bad_exit ? theme.colors.error : theme.colors.on_surface_variant))
                         .With(Frame{.width = 12.5F, .height = 12.5F}))
              : View{},
          Text(tab->title)
              .Style(TextStyle{.font = Font::System(11.5F).WithWeight(active ? FontWeight::Medium : FontWeight::Regular),
                               .foreground = active ? active_tab_fg : theme.colors.on_surface_variant})
              .LineLimit(1),
          !status_badge.empty()
              ? View(Text(status_badge)
                         .Style(TextStyle{.font = Font::Monospace(10.0F),
                                          .foreground = bad_exit ? theme.colors.error : pal.muted_text})
                         .LineLimit(1)
                         .With(Padding(EdgeInsets::Symmetric(4.0F, 1.0F)),
                               Background{bad_exit ? WithAlpha(theme.colors.error, 0.14F) : pal.hover_bg},
                               CornerRadius(4.0F))
                         .Key("term-tab-exit-" + std::to_string(tid)))
              : View{},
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
            .OnClick([state, revision, tid, term_focus] {
              state->active_id = tid;
              revision = static_cast<std::uint64_t>(revision) + 1;
              term_focus.RequestFocus();
            })
            .On<ViewEvents::Pointer>([close_tab, tab](const PointerEvent& ev) {
              if (ev.type == PointerEventType::Up && ev.changed_button == PointerButton::Middle) {
                close_tab(tab);
              }
            })
            .On<ViewEvents::ContextMenuRequested>(
                [menu, spawn_new, restart_tab, close_tab, tab, new_term_label, restart_term_label, clear_term_label,
                 kill_term_label](Point pt) {
                  menu.ShowAt(pt, {
                      MakeIdeMenuItem("plus", new_term_label, spawn_new),
                      MakeIdeMenuItem("refresh", restart_term_label, [restart_tab, tab] { restart_tab(tab); }),
                      MakeIdeMenuItem("eraser", clear_term_label, [session = tab->session] { (void)session.Clear(); }),
                      MenuSection{},
                      MakeIdeMenuItem("trash", kill_term_label, [close_tab, tab] { close_tab(tab); }),
                  });
                });
    if (active) {
      tab_pill = std::move(tab_pill).With(HorizontalTabBoundsTracker{
          .target = active_tab_bounds,
          .token = std::to_string(tid),
      });
    }
    tab_buttons.push_back(std::move(tab_pill).Key("term-tab-" + std::to_string(tid)));
  }

  const bool is_active_open = active_snap && active_snap->status == terminal::TerminalStatus::Open;
  auto apply_search = [active_tab](std::string query, bool cs, bool ww) {
    if (!active_tab) {
      return;
    }
    const auto search = active_tab->session.Search();
    if (query.empty()) {
      search.Clear();
    } else {
      (void)search.SetQuery(std::move(query),
                            terminal::TerminalSearchOptions{.case_sensitive = cs, .whole_word = ww});
    }
  };

  auto open_search = [search_open, search_focus_rev] {
    search_open = true;
    search_focus_rev = static_cast<std::uint64_t>(search_focus_rev) + 1U;
  };

  auto close_search = [search_open, search_query, active_tab, term_focus] {
    search_open = false;
    search_query = TextEditingValue{};
    if (active_tab) {
      active_tab->session.Search().Clear();
    }
    term_focus.RequestFocus();
  };

  auto paste_clipboard_to_terminal = [clipboard, tasks, active_tab] {
    if (!clipboard || !active_tab) {
      return;
    }
    if (clipboard->SupportsSynchronousText()) {
      std::string text;
      try {
        text = clipboard->ReadText().value_or(std::string{});
      } catch (...) {
      }
      if (!text.empty()) {
        tasks.Launch([session = active_tab->session, text = std::move(text)]() mutable -> Task<void> {
          (void)co_await session.SendTextAsync(
              std::move(text), terminal::TerminalSendOptions{.bracketed_paste = true, .execute = false});
        });
      }
      return;
    }
    tasks.Launch([clipboard, session = active_tab->session]() -> Task<void> {
      std::string text;
      try {
        if (auto res = co_await clipboard->ReadTextAsync(); res.Succeeded()) {
          text = std::move(res).Value();
        }
      } catch (...) {
      }
      if (!text.empty()) {
        (void)co_await session.SendTextAsync(
            std::move(text), terminal::TerminalSendOptions{.bracketed_paste = true, .execute = false});
      }
    });
  };

  Lifecycle(
      [search_focus, search_query, open = static_cast<bool>(search_open)] {
        if (open) {
          if (!search_query->text.empty()) {
            search_query = TextEditingValueSelectAll(search_query->text);
          }
          search_focus.RequestFocus();
        }
      },
      static_cast<bool>(search_open),
      static_cast<std::uint64_t>(search_focus_rev)
  );

  // Synchronize terminal search query when switching between tabs while the search bar is open.
  const std::uint64_t cur_active_tab_id = active_tab ? active_tab->id : 0U;
  const std::size_t tab_count = state->tabs.size();
  Lifecycle(
      [tasks, tab_scroll, active_tab_bounds, cur_active_tab_id] {
        if (cur_active_tab_id == 0U) {
          return;
        }
        const std::string token = std::to_string(cur_active_tab_id);
        tasks.Post([tab_scroll, active_tab_bounds, token] {
          RevealHorizontalBoundsInScroll(tab_scroll, active_tab_bounds, token);
        });
      },
      cur_active_tab_id,
      tab_count
  );
  Lifecycle(
      [active_tab, open = static_cast<bool>(search_open), query_text = search_query->text,
       cs = static_cast<bool>(search_case), ww = static_cast<bool>(search_word)] {
        if (open && active_tab && !query_text.empty()) {
          (void)active_tab->session.Search().SetQuery(
              query_text, terminal::TerminalSearchOptions{.case_sensitive = cs, .whole_word = ww});
        }
      },
      cur_active_tab_id,
      static_cast<bool>(search_open)
  );

  View find_btn;
  if (active_tab && search_icon) {
    find_btn = IdeIconToggle(
        "search",
        static_cast<bool>(search_open),
        find_term_label,
        [search_open, open_search, close_search] {
          if (static_cast<bool>(search_open)) {
            close_search();
          } else {
            open_search();
          }
        },
        13.0F
    ).Key("term-search-toggle");
  }

  View clear_btn;
  if (active_tab && clear_icon) {
    clear_btn = IconButton(*clear_icon, clear_term_label)
                    .With(Tooltip(clear_term_label))
                    .OnClick([session = active_tab->session] { (void)session.Clear(); })
                    .Key("term-clear-btn");
  }

  View interrupt_btn;
  if (active_tab && is_active_open && stop_icon) {
    interrupt_btn = IconButton(*stop_icon, interrupt_term_label)
                        .With(Tooltip(interrupt_term_label))
                        .OnClick([session = active_tab->session] { (void)session.Interrupt(); })
                        .Key("term-interrupt-btn");
  }

  View restart_btn;
  if (active_tab && refresh_icon) {
    restart_btn = IconButton(*refresh_icon, restart_term_label)
                      .With(Tooltip(restart_term_label))
                      .OnClick([restart_tab, active_tab] { restart_tab(active_tab); })
                      .Key("term-restart-btn");
  }

  View add_btn = plus_icon ? View(IconButton(*plus_icon, new_term_label)
                                      .With(Tooltip(new_term_label))
                                      .OnClick(spawn_new)
                                      .Key("term-new-btn"))
                           : View(Button("+").OnClick(spawn_new).Key("term-new-btn"));

  View kill_btn;
  if (active_tab && trash_icon) {
    kill_btn = IconButton(*trash_icon, kill_active_label)
                   .With(Tooltip(kill_active_label))
                   .OnClick([close_tab, active_tab] { close_tab(active_tab); })
                   .Key("term-kill-btn");
  }

  View search_bar;
  if (active_tab && static_cast<bool>(search_open)) {
    const terminal::TerminalSearchSnapshot ssnap = active_tab->session.Search().Snapshot();
    const bool cs_now = static_cast<bool>(search_case);
    const bool ww_now = static_cast<bool>(search_word);
    std::string count_label;
    if (!ssnap.query.empty()) {
      if (ssnap.match_count == 0U || !ssnap.active_index) {
        count_label = "0/0";
      } else {
        count_label = std::to_string(*ssnap.active_index + 1U) + "/" + std::to_string(ssnap.match_count);
      }
    }
    search_bar = Column {
      Row {
        TextField(search_query)
            .Placeholder(UseIdeString(s::terminal_find_placeholder, "Find in terminal..."))
            .OnChanged([search_query, apply_search, cs_now, ww_now](const TextEditingValue& v) {
              search_query = v;
              apply_search(v.text, cs_now, ww_now);
            })
            .OnSubmitted([session = active_tab->session] { (void)session.Search().Next(); })
            .With(search_focus, Frame{.height = 24.0F}, Grow())
            .Key("term-search-input"),
        !count_label.empty()
            ? View(Text(count_label)
                       .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                       .LineLimit(1)
                       .Key("term-search-count"))
            : View{},
        IdeIconToggle(
            "case_sensitive",
            cs_now,
            UseIdeString(s::search_match_case, "Match Case"),
            [search_case, search_query, ww_now, apply_search, cs_now] {
              const bool next = !cs_now;
              search_case = next;
              apply_search(search_query.Get().text, next, ww_now);
            },
            12.5F
        ).Key("term-search-case"),
        IdeIconToggle(
            "whole_word",
            ww_now,
            UseIdeString(s::search_whole_word, "Match Whole Word"),
            [search_word, search_query, cs_now, apply_search, ww_now] {
              const bool next = !ww_now;
              search_word = next;
              apply_search(search_query.Get().text, cs_now, next);
            },
            12.5F
        ).Key("term-search-word"),
        prev_icon ? View(IconButton(*prev_icon, UseIdeString(s::editor_prev_match, "Previous Match"))
                             .OnClick([session = active_tab->session] { (void)session.Search().Previous(); })
                             .Key("term-search-prev"))
                  : View{},
        next_icon ? View(IconButton(*next_icon, UseIdeString(s::editor_next_match, "Next Match"))
                             .OnClick([session = active_tab->session] { (void)session.Search().Next(); })
                             .Key("term-search-next"))
                  : View{},
        close_icon ? View(IconButton(*close_icon, UseIdeString(s::editor_close_find, "Close (Esc)"))
                              .OnClick(close_search)
                              .Key("term-search-close"))
                   : View{},
      }.With(
          Frame{.height = 30.0F},
          Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
          Spacing(4.0F),
          CrossAlign(CrossAxisAlignment::Center),
          Background{pal.chrome_bg}
      ),
      Divider(),
    }.On<ViewEvents::KeyIntercept>([close_search, session = active_tab->session](const KeyEvent& ev) {
      if (ev.type != KeyEventType::Down) {
        return false;
      }
      if (ev.key == Key::Escape) {
        close_search();
        return true;
      }
      if ((ev.key == Key::Enter || ev.key == Key::NumpadEnter) && ev.modifiers.shift) {
        (void)session.Search().Previous();
        return true;
      }
      return false;
    }).Key("term-search-bar");
  }

  View body;
  if (active_tab) {
    const auto ws_dir = ResolveWorkspaceDirectory(runtime);
    const auto tab_cwd = active_tab->working_directory;
    body = terminal::Terminal(active_tab->session, BuildIdeTerminalStyle(theme, pal, term_font_size),
                              terminal::TerminalOptions{.handle = term_focus, .detect_urls = true})
               .On<terminal::TerminalEvents::DetectLink>(
                   [tab_cwd, ws_dir](const terminal::TerminalLinkContext& ctx) {
                     return DetectTerminalFileLink(ctx, tab_cwd, ws_dir);
                   })
               .On<terminal::TerminalEvents::LinkActivated>(
                   [runtime, application, tasks](const terminal::TerminalLink& link) {
                     if (link.kind == terminal::TerminalLinkKind::Custom && link.tag == "file") {
                       const std::size_t p1 = link.target.rfind('|');
                       const std::size_t p0 = (p1 != std::string::npos) ? link.target.rfind('|', p1 - 1) : std::string::npos;
                       std::string target_uri = link.target;
                       std::uint32_t line0 = 0;
                       std::uint32_t col0 = 0;
                       if (p0 != std::string::npos && p1 != std::string::npos && p0 < p1) {
                         target_uri = link.target.substr(0, p0);
                         std::uint32_t parsed = 0;
                         const std::string_view l_sv = std::string_view(link.target).substr(p0 + 1, p1 - p0 - 1);
                         const std::string_view c_sv = std::string_view(link.target).substr(p1 + 1);
                         auto [lp, lec] = std::from_chars(l_sv.data(), l_sv.data() + l_sv.size(), parsed);
                         if (lec == std::errc{} && lp == l_sv.data() + l_sv.size()) {
                           line0 = parsed;
                         }
                         parsed = 0;
                         auto [cp, cec] = std::from_chars(c_sv.data(), c_sv.data() + c_sv.size(), parsed);
                         if (cec == std::errc{} && cp == c_sv.data() + c_sv.size()) {
                           col0 = parsed;
                         }
                       }
                       tasks.Launch([runtime, target_uri = std::move(target_uri), line0, col0]() -> Task<void> {
                         (void)co_await runtime->OpenFileAtPositionAsync(target_uri, TextPosition{line0, col0});
                       });
                       return;
                     }
                     if (auto parsed_uri = Uri::Parse(link.target)) {
                       tasks.Launch([runtime, application, uri = std::move(*parsed_uri), raw = link.target]() -> Task<void> {
                         if (!co_await application.OpenUriAsync(uri)) {
                           runtime->Workbench()->SetStatusMessage("Link: " + raw, false);
                         }
                       });
                     } else {
                       runtime->Workbench()->SetStatusMessage("Link: " + link.target, false);
                     }
                   })
               .On<ViewEvents::ContextMenuRequested>(
                   [menu, active_tab, is_active_open, clipboard, paste_clipboard_to_terminal, open_search, spawn_new,
                    restart_tab, close_tab, paste_term_label, find_term_label, clear_term_label, interrupt_term_label,
                    new_term_label, restart_term_label, kill_term_label](Point pt) {
                     std::vector<MenuEntry> entries;
                     entries.push_back(MakeIdeMenuItem("copy", paste_term_label, paste_clipboard_to_terminal,
                                                       is_active_open && static_cast<bool>(clipboard)));
                     entries.push_back(MakeIdeMenuItem("search", find_term_label, open_search));
                     entries.push_back(MakeIdeMenuItem("eraser", clear_term_label,
                                                       [session = active_tab->session] { (void)session.Clear(); }));
                     if (is_active_open) {
                       entries.push_back(MakeIdeMenuItem("stop", interrupt_term_label,
                                                         [session = active_tab->session] { (void)session.Interrupt(); }));
                     }
                     entries.push_back(MenuSection{});
                     entries.push_back(MakeIdeMenuItem("plus", new_term_label, spawn_new));
                     entries.push_back(MakeIdeMenuItem("refresh", restart_term_label,
                                                       [restart_tab, active_tab] { restart_tab(active_tab); }));
                     entries.push_back(MakeIdeMenuItem("trash", kill_term_label,
                                                       [close_tab, active_tab] { close_tab(active_tab); }));
                     menu.ShowAt(pt, std::move(entries));
                   })
               .With(Grow())
               .Key("term-view-" + std::to_string(active_tab->id) + "-" + std::to_string(active_tab->session_gen));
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

  tab_buttons.push_back(
      Row {}
          .With(Grow(), Frame{.height = 24.0F, .min_width = 18.0F}, MultiTapGesture{.count = 2})
          .On<MultiTapEvents::Recognized>([spawn_new](const MultiTapEvent&) { spawn_new(); })
          .Key("term-tab-empty-space")
  );

  return Column {
    Row {
      Row {
        ScrollView(
            Row(std::move(tab_buttons)).With(
                Frame{.height = 26.0F},
                Spacing(4.0F),
                CrossAlign(CrossAxisAlignment::Center)
            )
        )
            .ScrollAxis(Axis::Horizontal)
            .FillViewport()
            .Controller(tab_scroll)
            .With(Grow(), Frame{.height = 26.0F}),
      }.With(Grow(), Frame{.height = 26.0F}, CrossAlign(CrossAxisAlignment::Center))
          .On<ViewEvents::ScrollInput>([tab_scroll](const ScrollInputEvent& ev) {
            return HandleHorizontalTabWheel(tab_scroll, ev);
          }),
      std::move(find_btn),
      std::move(clear_btn),
      std::move(interrupt_btn),
      std::move(restart_btn),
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
    std::move(search_bar),
    std::move(body),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), Background{pal.editor_bg})
      .On<ViewEvents::KeyIntercept>([active_tab, search_open, open_search](const KeyEvent& ev) {
        if (ev.type != KeyEventType::Down || !active_tab) {
          return false;
        }
        const KeyModifiers primary = CommandRegistry::PrimaryModifier();
        if (ev.key == Key::F && ev.modifiers == primary) {
          open_search();
          return true;
        }
        if (ev.key == Key::F3 && static_cast<bool>(search_open) && !ev.modifiers.control && !ev.modifiers.alt &&
            !ev.modifiers.meta) {
          if (ev.modifiers.shift) {
            (void)active_tab->session.Search().Previous();
          } else {
            (void)active_tab->session.Search().Next();
          }
          return true;
        }
        return false;
      })
      .Key("ide-terminal-panel");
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

namespace huxerui::ide::detail {
namespace {

bool ParsePositiveUintLink(std::string_view sv, std::uint32_t& out) {
  if (sv.empty()) {
    return false;
  }
  std::uint32_t value = 0;
  const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), value);
  if (ec != std::errc{} || ptr != sv.data() + sv.size() || value == 0) {
    return false;
  }
  out = value;
  return true;
}

bool IsLinkBoundaryChar(char ch) {
  const unsigned char uc = static_cast<unsigned char>(ch);
  if (std::isspace(uc) != 0) {
    return true;
  }
  switch (ch) {
    case '"':
    case '\'':
    case '`':
    case '<':
    case '>':
    case '[':
    case ']':
    case '{':
    case '}':
    case ';':
      return true;
    default:
      return false;
  }
}

std::optional<std::filesystem::path> ResolveExistingLinkFile(std::string_view raw_path,
    std::string_view tab_cwd, std::string_view workspace_dir) {
  if (raw_path.size() < 2 || raw_path.size() > 512) {
    return std::nullopt;
  }
  if (raw_path.find("://") != std::string_view::npos) {
    return std::nullopt;
  }
  std::filesystem::path p(raw_path);
  std::error_code ec;
  if (p.is_absolute()) {
    if (std::filesystem::is_regular_file(p, ec)) {
      return p.lexically_normal();
    }
    return std::nullopt;
  }
  if (!tab_cwd.empty()) {
    const std::filesystem::path cand = (std::filesystem::path(tab_cwd) / p).lexically_normal();
    if (std::filesystem::is_regular_file(cand, ec)) {
      return cand;
    }
  }
  if (!workspace_dir.empty() && workspace_dir != tab_cwd) {
    const std::filesystem::path cand = (std::filesystem::path(workspace_dir) / p).lexically_normal();
    if (std::filesystem::is_regular_file(cand, ec)) {
      return cand;
    }
  }
  return std::nullopt;
}

} // namespace

std::optional<DetectedTerminalFileLink> DetectTerminalFileLinkInLine(std::string_view line, std::size_t byte_offset,
    std::string_view tab_cwd, std::string_view workspace_dir) {
  if (line.empty() || byte_offset >= line.size() || IsLinkBoundaryChar(line[byte_offset])) {
    return std::nullopt;
  }

  std::size_t start = byte_offset;
  while (start > 0 && !IsLinkBoundaryChar(line[start - 1])) {
    --start;
  }
  std::size_t end = byte_offset + 1;
  while (end < line.size() && !IsLinkBoundaryChar(line[end])) {
    ++end;
  }

  while (start < end && (line[start] == '(' || line[start] == ',')) {
    ++start;
  }
  while (end > start) {
    const char back = line[end - 1];
    if (back == ',' || back == '.' || back == ':') {
      --end;
    } else if (back == ')') {
      const std::size_t open = line.rfind('(', end - 1);
      if (open != std::string_view::npos && open >= start) {
        break;
      }
      --end;
    } else {
      break;
    }
  }
  if (end <= start) {
    return std::nullopt;
  }

  const std::string_view token = line.substr(start, end - start);
  if (token.find("://") != std::string_view::npos) {
    return std::nullopt;
  }

  std::string_view raw_path = token;
  std::uint32_t line_1based = 1;
  std::uint32_t col_1based = 1;

  if (token.back() == ')') {
    if (const std::size_t lparen = token.rfind('('); lparen != std::string_view::npos && lparen > 0) {
      const std::string_view inside = token.substr(lparen + 1, token.size() - lparen - 2);
      const std::size_t comma = inside.find(',');
      std::uint32_t parsed_line = 0;
      std::uint32_t parsed_col = 1;
      bool matched = false;
      if (comma == std::string_view::npos) {
        matched = ParsePositiveUintLink(inside, parsed_line);
      } else if (ParsePositiveUintLink(inside.substr(0, comma), parsed_line)) {
        (void)ParsePositiveUintLink(inside.substr(comma + 1), parsed_col);
        matched = true;
      }
      if (matched) {
        raw_path = token.substr(0, lparen);
        line_1based = parsed_line;
        col_1based = parsed_col;
      }
    }
  } else {
    std::size_t drive_skip = 0;
    if (token.size() >= 3 && std::isalpha(static_cast<unsigned char>(token[0])) && token[1] == ':' &&
        (token[2] == '\\' || token[2] == '/')) {
      drive_skip = 2;
    }
    const std::size_t c1 = token.find(':', drive_skip);
    if (c1 != std::string_view::npos && c1 > 0) {
      const std::string_view rest = token.substr(c1 + 1);
      const std::size_t c2 = rest.find(':');
      std::uint32_t parsed_line = 0;
      if (c2 == std::string_view::npos) {
        if (ParsePositiveUintLink(rest, parsed_line)) {
          raw_path = token.substr(0, c1);
          line_1based = parsed_line;
        }
      } else {
        if (ParsePositiveUintLink(rest.substr(0, c2), parsed_line)) {
          raw_path = token.substr(0, c1);
          line_1based = parsed_line;
          std::uint32_t parsed_col = 1;
          const std::string_view col_part = rest.substr(c2 + 1);
          const std::size_t extra_colon = col_part.find(':');
          if (ParsePositiveUintLink(extra_colon == std::string_view::npos ? col_part : col_part.substr(0, extra_colon),
                                    parsed_col)) {
            col_1based = parsed_col;
          }
        }
      }
    }
  }

  const auto resolved = ResolveExistingLinkFile(raw_path, tab_cwd, workspace_dir);
  if (!resolved) {
    return std::nullopt;
  }
  return DetectedTerminalFileLink{
      .start = start,
      .length = end - start,
      .uri = LocalPathToUri(resolved->string()),
      .line0 = line_1based > 0 ? line_1based - 1U : 0U,
      .col0 = col_1based > 0 ? col_1based - 1U : 0U,
  };
}

} // namespace huxerui::ide::detail
