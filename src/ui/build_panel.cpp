#include "ui/internal_ui.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <huxerui/huxerui.h>

namespace huxerui::ide::ui {
namespace {

struct BuildFollowTracker final {
  std::uint64_t last_exec_id = 0;
  std::uint64_t last_scrolled_rev = 0;
  std::size_t last_line_count = 0;
  float last_observed_offset = 0.0F;
  bool paused_by_user_scroll = false;
  bool was_follow_on = true;
};

[[huxerui::composable]]
View BuildAutoScrollObserver(ScrollController scroll_ctrl,
                             State<bool> auto_follow,
                             std::shared_ptr<BuildFollowTracker> tracker,
                             std::uint64_t exec_id,
                             std::uint64_t log_rev,
                             std::size_t line_count) {
  const ScrollMetrics m = scroll_ctrl.Metrics();
  const bool follow_on = static_cast<bool>(auto_follow);

  Lifecycle(
      [scroll_ctrl, tracker, auto_follow, exec_id, log_rev, line_count, follow_on, m] {
        // A fresh execution always resets sticky-bottom follow back ON.
        if (exec_id != tracker->last_exec_id) {
          tracker->last_exec_id = exec_id;
          tracker->last_scrolled_rev = 0;
          tracker->last_line_count = 0;
          tracker->last_observed_offset = 0.0F;
          tracker->paused_by_user_scroll = false;
          tracker->was_follow_on = true;
          if (!follow_on) {
            auto_follow = true;
            return;
          }
        }

        // Clearing logs or tightening filters shrinks line_count; never treat clamping as upward user scroll.
        if (line_count < tracker->last_line_count) {
          tracker->last_observed_offset = 0.0F;
        }
        const bool content_changed = (line_count != tracker->last_line_count) || (log_rev != tracker->last_scrolled_rev);
        const bool turned_on = follow_on && !tracker->was_follow_on;
        tracker->last_line_count = line_count;
        tracker->was_follow_on = follow_on;

        if (line_count == 0 || !scroll_ctrl.IsConnected()) {
          return;
        }

        const bool near_bottom = (m.maximum_offset <= 0.0F) || (m.offset >= m.maximum_offset - 4.0F);

        if (!follow_on) {
          tracker->last_observed_offset = m.offset;
          if (tracker->paused_by_user_scroll && m.maximum_offset > 0.0F && near_bottom) {
            tracker->paused_by_user_scroll = false;
            auto_follow = true;
          }
          return;
        }

        // Detect deliberate upward scroll away from the bottom (ignoring panel-resize clamping near bottom).
        if (!turned_on && m.maximum_offset > 0.0F && m.offset + 8.0F < tracker->last_observed_offset &&
            m.offset + 24.0F < m.maximum_offset) {
          tracker->paused_by_user_scroll = true;
          tracker->last_observed_offset = m.offset;
          auto_follow = false;
          return;
        }

        tracker->last_observed_offset = near_bottom ? m.offset : std::max(tracker->last_observed_offset, m.offset);

        // Scroll to the latest line whenever new lines arrive or follow was just re-enabled.
        if (content_changed || turned_on) {
          tracker->last_scrolled_rev = log_rev;
          (void)scroll_ctrl.ScrollToItem(line_count - 1, ScrollAlignment::End);
        }
      },
      exec_id,
      log_rev,
      line_count,
      follow_on,
      m.offset,
      m.maximum_offset
  );

  return View{};
}

std::string FormatElapsed(std::int64_t started_ms, std::int64_t finished_ms) {
  if (started_ms <= 0 || finished_ms <= started_ms) {
    return {};
  }
  const double sec = static_cast<double>(finished_ms - started_ms) / 1000.0;
  char buf[32];
  if (sec < 10.0) {
    std::snprintf(buf, sizeof(buf), "%.2fs", sec);
  } else if (sec < 60.0) {
    std::snprintf(buf, sizeof(buf), "%.1fs", sec);
  } else {
    const int mins = static_cast<int>(sec) / 60;
    const int rem = static_cast<int>(sec) % 60;
    std::snprintf(buf, sizeof(buf), "%dm %ds", mins, rem);
  }
  return std::string(buf);
}

[[huxerui::composable]]
View BuildLogRowView(std::shared_ptr<IdeRuntime> runtime, BuildLogLine line) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = UseIdePalette(theme);
  const auto tasks = UseTaskScope();

  Color fg = line.is_stderr ? theme.colors.on_surface_variant : theme.colors.on_surface;
  Color bg = Color::Transparent();
  FontWeight weight = FontWeight::Regular;

  switch (line.severity) {
    case BuildLogSeverity::Command:
      fg = theme.colors.primary;
      weight = FontWeight::SemiBold;
      break;
    case BuildLogSeverity::Error:
      fg = pal.git_deleted;
      bg = WithAlpha(pal.git_deleted, dark ? 0.095F : 0.06F);
      break;
    case BuildLogSeverity::Warning:
      fg = pal.git_warning;
      bg = WithAlpha(pal.git_warning, dark ? 0.085F : 0.055F);
      break;
    case BuildLogSeverity::Info:
      break;
  }

  const bool clickable = line.link.has_value();
  if (clickable && static_cast<bool>(hovered)) {
    bg = pal.hover_bg;
  }

  View row = Row {
    Text(line.text)
        .Style(TextStyle{
            .font = Font::Monospace(11.5F).WithWeight(weight),
            .foreground = fg,
            .decoration = (clickable && static_cast<bool>(hovered)) ? TextDecoration::Underline : TextDecoration::None,
        })
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Grow()),
    clickable
        ? View(Text(line.link->display_location)
                   .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                   .LineLimit(1)
                   .With(Padding(EdgeInsets::Symmetric(6.0F, 0.5F)), Background{pal.hover_bg}, CornerRadius(4.0F)))
        : View{},
  }.With(
      Frame{.height = 20.0F},
      Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
      Spacing(8.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg}
  );

  if (clickable) {
    const BuildDiagnosticLink target = *line.link;
    row = std::move(row)
              .With(PointerCursor(PointerCursorKind::Hand), Tooltip("Open " + target.display_location))
              .OnClick([runtime, tasks, target] {
                tasks.Launch([runtime, target]() -> Task<void> {
                  (void)co_await runtime->OpenFileAtPositionAsync(
                      target.uri, TextPosition{target.line, target.column});
                });
              })
              .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
                if (ev.type == HoverEventType::Enter) {
                  hovered = true;
                } else if (ev.type == HoverEventType::Leave) {
                  hovered = false;
                }
              });
  }
  return row;
}

} // namespace

[[huxerui::composable]]
View BuildPanelView(std::shared_ptr<IdeRuntime> runtime) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto app_tasks = UseApplicationTaskScope();
  const auto tasks_menu = UseMenu();
  const auto tasks_anchor = UseViewHandle();
  const auto tasks_hovered = UseState(false);

  const ProjectServiceSnapshot snap = runtime->Projects()->ObservableSnapshot();
  const std::uint64_t log_rev = runtime->Projects()->ObservableLogRevision();
  (void)log_rev;

  auto problems_only = UseState(false);
  auto auto_follow = UseState(true);
  auto scroll_ctrl = UseScrollController();
  const auto tracker = UseState(std::make_shared<BuildFollowTracker>()).Get();

  const bool is_busy = (snap.activity == ProjectActivity::Probing || snap.activity == ProjectActivity::Syncing ||
                        snap.activity == ProjectActivity::Building || snap.activity == ProjectActivity::Running);
  const bool has_projects = !snap.projects.empty();
  const bool can_spawn = runtime->Capabilities().local_process;

  const ProjectSnapshot* active_proj = nullptr;
  std::string active_project_key = snap.active_project_key;
  for (std::size_t i = 0; i < snap.projects.size() && i < snap.project_keys.size(); ++i) {
    if (snap.project_keys[i] == snap.active_project_key) {
      active_proj = &snap.projects[i];
      break;
    }
  }
  if (!active_proj && !snap.projects.empty()) {
    active_proj = &snap.projects.front();
    if (!snap.project_keys.empty()) {
      active_project_key = snap.project_keys.front();
    }
  }
  const std::vector<sdk::ProjectTask> active_project_tasks =
      active_proj ? active_proj->tasks : std::vector<sdk::ProjectTask>{};
  const bool has_tasks = !active_project_tasks.empty();

  const auto play_icon = ResolveIdeIcon("play", 13.0F);
  const auto stop_icon = ResolveIdeIcon("stop", 12.5F);
  const auto build_icon = ResolveIdeIcon("build", 13.0F);
  const auto wrench_icon = ResolveIdeIcon("wrench", 12.0F);
  const auto chevron_down_icon = ResolveIdeIcon("chevron_down", 11.0F);
  const auto refresh_icon = ResolveIdeIcon("refresh", 13.0F);
  const auto clear_icon = ResolveIdeIcon("eraser", 13.0F);
  const auto ok_icon = ResolveIdeIcon("circle_check", 13.0F);
  const auto err_icon = ResolveIdeIcon("circle_x", 13.0F);
  const auto warn_icon = ResolveIdeIcon("warning", 13.0F);

  namespace s = ::huxerui_ide::strings;
  std::string status_label = UseIdeString(s::common_ready, "Ready");
  Color status_color = pal.muted_text;
  std::optional<VectorAsset> status_icon;
  switch (snap.execution.status) {
    case ProjectExecutionStatus::Running:
      status_label = snap.execution.kind == ProjectExecutionKind::Sync
                         ? UseIdeString(s::build_status_syncing, "Syncing...")
                         : (snap.execution.kind == ProjectExecutionKind::Run
                                ? UseIdeString(s::build_status_running, "Running...")
                                : UseIdeString(s::build_status_building, "Building..."));
      status_color = theme.colors.primary;
      break;
    case ProjectExecutionStatus::Succeeded:
      status_label = UseIdeString(s::build_status_succeeded, "Succeeded");
      status_color = pal.git_added;
      status_icon = ok_icon;
      break;
    case ProjectExecutionStatus::Failed:
      status_label = UseIdeFormat(StringVariant::Format(s::build_status_failed_fmt, snap.execution.exit_code),
                                  "Failed (exit " + std::to_string(snap.execution.exit_code) + ")");
      status_color = pal.git_deleted;
      status_icon = err_icon;
      break;
    case ProjectExecutionStatus::Stopped:
      status_label = UseIdeString(s::build_status_stopped, "Stopped");
      status_color = pal.git_warning;
      status_icon = warn_icon;
      break;
    case ProjectExecutionStatus::Idle:
      break;
  }

  const std::string elapsed = FormatElapsed(snap.execution.started_at_ms, snap.execution.finished_at_ms);

  std::vector<BuildLogLine> all_lines = runtime->Projects()->LogLines();
  std::vector<BuildLogLine> visible_lines;
  if (static_cast<bool>(problems_only)) {
    for (auto& ln : all_lines) {
      if (ln.severity == BuildLogSeverity::Error || ln.severity == BuildLogSeverity::Warning ||
          ln.severity == BuildLogSeverity::Command) {
        visible_lines.push_back(std::move(ln));
      }
    }
  } else {
    visible_lines = std::move(all_lines);
  }
  auto shared_lines = std::make_shared<std::vector<BuildLogLine>>(std::move(visible_lines));
  const std::size_t line_count = shared_lines->size();
  const std::uint64_t exec_id = snap.execution.id;
  const bool follow_on = static_cast<bool>(auto_follow);

  View progress_slot;
  if (is_busy) {
    if (snap.execution.progress && snap.execution.progress->percentage.has_value()) {
      const float frac = std::clamp(static_cast<float>(*snap.execution.progress->percentage) / 100.0F, 0.0F, 1.0F);
      progress_slot = ProgressBar(frac)
                          .With(Frame{.height = 2.0F})
                          .Key("build-progress-bar");
    } else {
      progress_slot = ProgressBar().With(Frame{.height = 2.0F}).Key("build-progress-bar");
    }
  } else {
    progress_slot = Column {}.With(Frame{.height = 2.0F});
  }

  View body;
  if (shared_lines->empty()) {
    body = Column {
      Spacer(),
      Text(has_projects
               ? (static_cast<bool>(problems_only)
                      ? UseIdeString(s::build_empty_no_problems, "No errors or warnings in current log.")
                      : UseIdeString(s::build_empty_prompt,
                                     "Select Build, Run, or Sync to stream live project output here."))
               : UseIdeString(s::build_empty_no_projects, "No recognized project in this workspace."))
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = pal.muted_text}),
      has_projects && can_spawn && !is_busy && !static_cast<bool>(problems_only)
          ? View(Row {
                Button(UseIdeString(s::common_build, "Build"))
                    .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.project.build"); }),
                Button(UseIdeString(s::common_run, "Run"))
                    .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.project.run"); }),
                Button(UseIdeString(s::common_sync, "Sync"))
                    .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.project.sync"); }),
            }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)))
          : View{},
      Spacer(),
    }.With(Grow(), Padding(16.0F), Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center));
  } else {
    body = VirtualList(shared_lines->size(), [runtime, shared_lines](std::size_t index) -> View {
             return BuildLogRowView(runtime, (*shared_lines)[index]);
           })
               .Controller(scroll_ctrl)
               .ItemExtent(20.0F)
               .With(Grow(), ScrollBar())
               .Key("build-log-list");
  }

  return Column {
    Row {
      status_icon
          ? View(Image(*status_icon).Tint(status_color).With(Frame{.width = 13.0F, .height = 13.0F}))
          : View{},
      Text(snap.execution.title.empty() ? status_label : (snap.execution.title + " · " + status_label))
          .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::Medium), .foreground = status_color})
          .LineLimit(1)
          .Overflow(TextOverflow::Ellipsis),
      !elapsed.empty()
          ? View(Text(elapsed)
                     .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                     .With(Padding(EdgeInsets::Symmetric(5.0F, 1.0F)), Background{pal.hover_bg}, CornerRadius(4.0F)))
          : View{},
      snap.execution.error_count > 0
          ? View(Text(UseIdeFormat(StringVariant::Format(s::build_err_badge_fmt, snap.execution.error_count),
                                   std::to_string(snap.execution.error_count) + " err"))
                     .Style(TextStyle{.font = Font::Monospace(10.5F).WithWeight(FontWeight::SemiBold),
                                      .foreground = pal.git_deleted})
                     .With(Padding(EdgeInsets::Symmetric(5.0F, 1.0F)),
                           Background{WithAlpha(pal.git_deleted, dark ? 0.16F : 0.12F)},
                           CornerRadius(4.0F)))
          : View{},
      snap.execution.warning_count > 0
          ? View(Text(UseIdeFormat(StringVariant::Format(s::build_warn_badge_fmt, snap.execution.warning_count),
                                   std::to_string(snap.execution.warning_count) + " warn"))
                     .Style(TextStyle{.font = Font::Monospace(10.5F).WithWeight(FontWeight::SemiBold),
                                      .foreground = pal.git_warning})
                     .With(Padding(EdgeInsets::Symmetric(5.0F, 1.0F)),
                           Background{WithAlpha(pal.git_warning, dark ? 0.16F : 0.12F)},
                           CornerRadius(4.0F)))
          : View{},
      Spacer().With(Grow()),
      IdeIconToggle(
          "arrow_down",
          follow_on,
          follow_on ? UseIdeString(s::output_auto_follow_on, "Auto-Scroll to End (On)")
                    : UseIdeString(s::output_auto_follow_off, "Auto-Scroll to End (Paused — Click to Resume)"),
          [auto_follow, tracker, scroll_ctrl, line_count] {
            const bool next = !static_cast<bool>(auto_follow);
            tracker->paused_by_user_scroll = false;
            tracker->last_observed_offset = 0.0F;
            auto_follow = next;
            if (next && line_count > 0 && scroll_ctrl.IsConnected()) {
              (void)scroll_ctrl.ScrollToItem(line_count - 1, ScrollAlignment::End);
            }
          },
          13.0F
      ).Key("build-auto-follow"),
      IdeIconToggle(
          "filter",
          static_cast<bool>(problems_only),
          UseIdeString(s::build_filter_problems, "Filter Errors & Warnings Only"),
          [problems_only] { problems_only = !static_cast<bool>(problems_only); },
          13.0F
      ).Key("build-filter-problems"),
      has_tasks && can_spawn && !is_busy
          ? View(Row {
                wrench_icon
                    ? View(Image(*wrench_icon)
                               .Tint(static_cast<bool>(tasks_hovered) ? theme.colors.on_surface : pal.muted_text)
                               .With(Frame{.width = 12.0F, .height = 12.0F}))
                    : View{},
                Text(UseIdeString(s::common_tasks, "Tasks"))
                    .Style(TextStyle{.font = Font::System(11.0F).WithWeight(FontWeight::Medium),
                                     .foreground = static_cast<bool>(tasks_hovered) ? theme.colors.on_surface
                                                                                    : theme.colors.on_surface_variant})
                    .LineLimit(1),
                chevron_down_icon
                    ? View(Image(*chevron_down_icon)
                               .Tint(pal.muted_text)
                               .With(Frame{.width = 11.0F, .height = 11.0F}))
                    : View{},
            }
                     .With(
                         tasks_anchor,
                         Frame{.height = 22.0F},
                         Padding(EdgeInsets::Symmetric(7.0F, 0.0F)),
                         Spacing(4.0F),
                         CrossAlign(CrossAxisAlignment::Center),
                         Background{static_cast<bool>(tasks_hovered) ? pal.hover_bg : Color::Transparent()},
                         Border(pal.hairline, 1.0F),
                         CornerRadius(5.0F),
                         PointerCursor(PointerCursorKind::Hand),
                         Tooltip(UseIdeString(s::build_run_task_tooltip, "Run Project Task"))
                     )
                     .OnClick([runtime, app_tasks, tasks_menu, tasks_anchor, active_project_key,
                               active_project_tasks] {
                       auto cat_order = [](std::string_view cat) -> int {
                         if (cat == "build") return 0;
                         if (cat == "test") return 1;
                         if (cat == "package") return 2;
                         if (cat == "clean") return 3;
                         return 4;
                       };
                       auto icon_for = [](std::string_view cat) -> std::string_view {
                         if (cat == "test") return "circle_check";
                         if (cat == "package") return "package";
                         if (cat == "clean") return "eraser";
                         return "build";
                       };
                       std::vector<const sdk::ProjectTask*> ordered;
                       ordered.reserve(active_project_tasks.size());
                       for (const auto& t : active_project_tasks) {
                         ordered.push_back(&t);
                       }
                       std::stable_sort(ordered.begin(), ordered.end(),
                                        [&](const sdk::ProjectTask* a, const sdk::ProjectTask* b) {
                                          return cat_order(a->category) < cat_order(b->category);
                                        });

                       std::vector<MenuEntry> entries;
                       int last_cat = -1;
                       for (const auto* t : ordered) {
                         const int c = cat_order(t->category);
                         if (last_cat >= 0 && c != last_cat) {
                           entries.push_back(MenuSection{});
                         }
                         last_cat = c;
                         const std::string tid = t->id;
                         const std::string tname = t->name.empty() ? t->id : t->name;
                         entries.push_back(MakeIdeMenuItem(
                             icon_for(t->category),
                             tname,
                             [runtime, app_tasks, active_project_key, tid, tname] {
                               app_tasks.Launch([runtime, active_project_key, tid, tname]() -> Task<void> {
                                 auto res = co_await runtime->Projects()->RunTaskAsync(active_project_key, tid);
                                 if (!res.Succeeded()) {
                                   runtime->Workbench()->SetStatusMessage(
                                       tname + " failed: " + res.Error().message, true);
                                 } else if (res.Value() == 0) {
                                   runtime->Workbench()->SetStatusMessage(tname + " succeeded", false);
                                 } else {
                                   runtime->Workbench()->SetStatusMessage(
                                       tname + " failed (exit " + std::to_string(res.Value()) + ")", true);
                                 }
                               });
                             }
                         ));
                       }
                       if (!entries.empty()) {
                         tasks_menu.Show(
                             tasks_anchor,
                             std::move(entries),
                             MenuOptions{.placement = AnchorPlacement{AnchorSide::Below, AnchorAlignment::End}}
                         );
                       }
                     })
                     .On<ViewEvents::Hover>([tasks_hovered](const HoverEvent& ev) {
                       if (ev.type == HoverEventType::Enter) {
                         tasks_hovered = true;
                       } else if (ev.type == HoverEventType::Leave) {
                         tasks_hovered = false;
                       }
                     })
                     .Key("build-panel-tasks"))
          : View{},
      has_projects && can_spawn && !is_busy && build_icon
          ? View(IconButton(*build_icon, UseIdeString(s::cmd_build_active, "Build Active Target"))
                     .With(Tooltip(UseIdeString(s::cmd_build_active, "Build Active Target")))
                     .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.project.build"); }))
          : View{},
      has_projects && can_spawn && !is_busy && play_icon
          ? View(IconButton(*play_icon, UseIdeString(s::cmd_run_active, "Run Active Configuration"))
                     .With(Foreground(pal.git_added), Tooltip(UseIdeString(s::cmd_run_active, "Run Active Configuration")))
                     .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.project.run"); }))
          : View{},
      is_busy && stop_icon
          ? View(IconButton(*stop_icon, UseIdeString(s::common_stop, "Stop"))
                     .With(Foreground(pal.git_deleted), Tooltip(UseIdeString(s::build_stop_tooltip, "Stop Running Process")))
                     .OnClick([runtime] { runtime->Projects()->StopActive(); })
                     .Key("build-panel-stop"))
          : View{},
      has_projects && !is_busy && refresh_icon
          ? View(IconButton(*refresh_icon, UseIdeString(s::cmd_sync_projects, "Sync Projects"))
                     .With(Tooltip(UseIdeString(s::cmd_sync_projects, "Sync Projects")))
                     .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.project.sync"); }))
          : View{},
      clear_icon
          ? View(IconButton(*clear_icon, UseIdeString(s::output_clear, "Clear Output"))
                     .With(Tooltip(UseIdeString(s::build_clear_tooltip, "Clear Build Output")))
                     .OnClick([runtime] { runtime->Projects()->ClearLogs(); }))
          : View{},
    }.With(
        Frame{.height = 30.0F},
        Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg}
    ),
    std::move(progress_slot),
    Divider(),
    std::move(body),
    BuildAutoScrollObserver(scroll_ctrl, auto_follow, tracker, exec_id, log_rev, line_count),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), Background{pal.editor_bg}).Key("ide-build-panel");
}

} // namespace huxerui::ide::ui
