#include "ui/internal_ui.h"
#include "core/runtime_internal.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <huxerui/huxerui.h>

namespace huxerui::ide::ui {
namespace {

enum class DebugPanelTab : std::size_t {
  Debugger = 0,
  Console = 1,
  Breakpoints = 2,
};

std::string FileNameFromUri(std::string_view uri) {
  const std::size_t slash = uri.find_last_of("/\\");
  return slash == std::string_view::npos ? std::string(uri) : std::string(uri.substr(slash + 1));
}

std::string ParentFolderHintFromUri(std::string_view uri) {
  const std::size_t last = uri.find_last_of("/\\");
  if (last == std::string_view::npos || last == 0) {
    return {};
  }
  const std::size_t prev = uri.find_last_of("/\\", last - 1);
  if (prev == std::string_view::npos) {
    return {};
  }
  const std::string_view seg = uri.substr(prev + 1, last - prev - 1);
  if (seg.empty() || seg.find(':') != std::string_view::npos) {
    return {};
  }
  return std::string(seg);
}

struct VariableTreeNode final {
  std::string id;
  std::string name;
  std::string value;
  std::string type;
  std::string evaluate_name;
  std::int64_t variables_reference = 0;
  bool is_scope = false;
  bool expensive = false;
  std::vector<std::shared_ptr<VariableTreeNode>> children;
};

struct VariablesTreeController final {
  std::set<std::string, std::less<>> expanded_ids;
  std::set<std::string, std::less<>> collapsed_scope_ids;
  std::string selected_id;
};

struct DebugConsoleHistory final {
  std::vector<std::string> entries;
  std::string draft;
  int cursor = -1;
  std::size_t last_scrolled_count = 0;
  float last_observed_offset = 0.0F;
  bool paused_by_user_scroll = false;
  bool was_follow_on = true;
};

[[huxerui::composable]]
View DebugConsoleAutoScrollObserver(ScrollController scroll_ctrl, State<bool> auto_follow,
    std::shared_ptr<DebugConsoleHistory> tracker, std::size_t entry_count) {
  const ScrollMetrics m = scroll_ctrl.Metrics();
  const bool follow_on = static_cast<bool>(auto_follow);

  Lifecycle(
      [scroll_ctrl, tracker, auto_follow, entry_count, follow_on, m] {
        if (entry_count < tracker->last_scrolled_count) {
          tracker->last_observed_offset = 0.0F;
        }
        const bool content_changed = (entry_count != tracker->last_scrolled_count);
        const bool turned_on = follow_on && !tracker->was_follow_on;
        tracker->last_scrolled_count = entry_count;
        tracker->was_follow_on = follow_on;

        if (entry_count == 0 || !scroll_ctrl.IsConnected()) {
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
        if (!turned_on && m.maximum_offset > 0.0F && m.offset + 8.0F < tracker->last_observed_offset &&
            m.offset + 24.0F < m.maximum_offset) {
          tracker->paused_by_user_scroll = true;
          tracker->last_observed_offset = m.offset;
          auto_follow = false;
          return;
        }
        tracker->last_observed_offset = near_bottom ? m.offset : std::max(tracker->last_observed_offset, m.offset);
        if (content_changed || turned_on) {
          (void)scroll_ctrl.ScrollToItem(entry_count - 1, ScrollAlignment::End);
        }
      },
      entry_count,
      follow_on,
      m.offset,
      m.maximum_offset
  );

  return View{};
}

std::shared_ptr<VariableTreeNode> BuildVariableSubtree(const DebugVariable& var, const std::string& parent_path,
    const std::map<std::int64_t, std::vector<DebugVariable>>& cache, int depth) {
  auto node = std::make_shared<VariableTreeNode>();
  node->id = parent_path + "/" + var.name + "#" + std::to_string(var.variables_reference);
  node->name = var.name;
  node->value = var.value;
  node->type = var.type;
  node->evaluate_name = var.evaluate_name.empty() ? var.name : var.evaluate_name;
  node->variables_reference = var.variables_reference;
  node->is_scope = false;

  if (depth < 8 && var.variables_reference > 0) {
    if (const auto it = cache.find(var.variables_reference); it != cache.end()) {
      node->children.reserve(it->second.size());
      for (const auto& child : it->second) {
        node->children.push_back(BuildVariableSubtree(child, node->id, cache, depth + 1));
      }
    }
  }
  return node;
}

std::vector<std::shared_ptr<VariableTreeNode>> BuildVariablesRoots(const DebugServiceSnapshot& snap) {
  std::vector<std::shared_ptr<VariableTreeNode>> roots;
  roots.reserve(snap.scopes.size());
  for (std::size_t i = 0; i < snap.scopes.size(); ++i) {
    const auto& sc = snap.scopes[i];
    auto scope_node = std::make_shared<VariableTreeNode>();
    scope_node->id = "scope:" + std::to_string(i) + ":" + sc.name + "#" + std::to_string(sc.variables_reference);
    scope_node->name = sc.name;
    scope_node->variables_reference = sc.variables_reference;
    scope_node->is_scope = true;
    scope_node->expensive = sc.expensive;
    if (sc.variables_reference > 0) {
      if (const auto it = snap.variables_by_ref.find(sc.variables_reference); it != snap.variables_by_ref.end()) {
        scope_node->children.reserve(it->second.size());
        for (const auto& v : it->second) {
          scope_node->children.push_back(BuildVariableSubtree(v, scope_node->id, snap.variables_by_ref, 1));
        }
      }
    }
    roots.push_back(std::move(scope_node));
  }
  return roots;
}

[[huxerui::composable]]
View DebugSubheaderBar(std::string title, std::optional<std::size_t> count = std::nullopt, View trailing = View{}) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);

  return Row {
    Text(std::move(title))
        .Style(TextStyle{.font = Font::System(11.0F).WithWeight(FontWeight::SemiBold),
                         .foreground = pal.muted_text})
        .LineLimit(1),
    count.has_value()
        ? View(Text(std::to_string(*count))
                   .Style(TextStyle{.font = Font::Monospace(10.0F).WithWeight(FontWeight::Medium),
                                    .foreground = pal.muted_text})
                   .LineLimit(1)
                   .With(Padding(EdgeInsets::Symmetric(5.0F, 0.5F)), Background{pal.hover_bg}, CornerRadius(6.0F)))
        : View{},
    Spacer().With(Grow()),
    std::move(trailing),
  }.With(
      Frame{.height = 24.0F},
      Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
      Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{pal.editor_bg}
  );
}

[[huxerui::composable]]
View DebugTabPill(std::string label, std::optional<std::size_t> count, bool show_unread_dot, bool active,
    std::function<void()> on_click, std::string key) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;

  const Color bg = active
                       ? (is_m3 ? theme.colors.secondary_container : pal.elevated_bg)
                       : (static_cast<bool>(hovered)
                              ? WithAlpha(theme.colors.on_surface, dark ? 0.06F : 0.045F)
                              : Color::Transparent());
  const Color fg = active
                       ? (is_m3 ? theme.colors.on_secondary_container : theme.colors.on_surface)
                       : pal.muted_text;
  const Color badge_bg = active
                             ? WithAlpha(theme.colors.primary, dark ? 0.22F : 0.13F)
                             : WithAlpha(theme.colors.on_surface, dark ? 0.09F : 0.07F);
  const Color badge_fg = active ? theme.colors.primary : pal.muted_text;

  View pill = Row {
    Text(std::move(label))
        .Style(TextStyle{.font = Font::System(11.0F).WithWeight(active ? FontWeight::SemiBold : FontWeight::Medium),
                         .foreground = fg})
        .LineLimit(1),
    count.has_value()
        ? View(Text(std::to_string(*count))
                   .Style(TextStyle{.font = Font::Monospace(10.0F).WithWeight(FontWeight::Medium),
                                    .foreground = badge_fg})
                   .LineLimit(1)
                   .With(Padding(EdgeInsets::Symmetric(4.5F, 0.5F)), Background{badge_bg}, CornerRadius(6.0F)))
        : View{},
    show_unread_dot
        ? View(Column {}.With(Frame{.width = 5.0F, .height = 5.0F},
                              Background{theme.colors.primary},
                              CornerRadius(2.5F)))
        : View{},
  }.With(
      Frame{.height = 22.0F},
      Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
      Spacing(5.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      Border((active && !is_m3) ? WithAlpha(theme.colors.on_surface, dark ? 0.10F : 0.08F)
                                : Color::Transparent(),
             (active && !is_m3) ? 1.0F : 0.0F),
      CornerRadius(is_m3 ? 9.0F : (is_flat ? 4.0F : 5.0F)),
      PointerCursor(PointerCursorKind::Hand)
  );

  if (active && !is_m3 && !is_flat) {
    pill = std::move(pill).With(
        Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.26F : 0.06F), .offset = {0.0F, 1.0F}, .blur_radius = 2.0F});
  }

  return std::move(pill)
      .Key(std::move(key))
      .OnClick(std::move(on_click))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

View DebugSegmentedTrack(std::vector<View> items, const IdeWorkbenchStyle& wb_style, const ThemeSpec& theme) {
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const Color track_bg = is_m3 ? theme.colors.surface_container_high
                               : WithAlpha(theme.colors.on_surface, dark ? 0.08F : 0.055F);
  return Row(std::move(items)).With(
      Padding(EdgeInsets::All(2.0F)),
      Spacing(2.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{track_bg},
      CornerRadius(is_m3 ? 11.0F : (is_flat ? 5.0F : 7.0F))
  );
}

[[huxerui::composable]]
View DebugSessionToolbar(std::shared_ptr<IdeRuntime> runtime, const DebugServiceSnapshot& snap, bool narrow_layout,
    std::size_t active_tab, std::size_t breakpoint_count, bool has_unread_console,
    std::function<void(std::size_t)> on_select_tab) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto tasks = UseTaskScope();
  const auto menu = UseMenu();
  const auto thread_anchor = UseViewHandle();

  const bool idle = (snap.status == DebugSessionStatus::Idle);
  const bool running = (snap.status == DebugSessionStatus::Running);
  const bool paused = (snap.status == DebugSessionStatus::Paused);
  const bool busy_start = (snap.status == DebugSessionStatus::Building || snap.status == DebugSessionStatus::Starting);
  const bool active = !idle;
  const bool can_start = runtime->Debug()->CanDebugActive();

  const auto play_icon = ResolveIdeIcon("play", 13.0F);
  const auto pause_icon = ResolveIdeIcon("pause", 13.0F);
  const auto over_icon = ResolveIdeIcon("debug_step_over", 14.0F);
  const auto into_icon = ResolveIdeIcon("debug_step_into", 14.0F);
  const auto out_icon = ResolveIdeIcon("debug_step_out", 14.0F);
  const auto restart_icon = ResolveIdeIcon("refresh", 13.0F);
  const auto stop_icon = ResolveIdeIcon("stop", 12.0F);
  const auto config_icon = ResolveIdeIcon("sliders", 13.0F);
  const auto chev_icon = ResolveIdeIcon("chevron_down", 11.0F);
  const auto clear_icon = ResolveIdeIcon("eraser", 12.5F);
  const auto check_icon = ResolveIdeIcon("check", 12.5F);
  const auto trash_icon = ResolveIdeIcon("trash", 12.5F);

  std::string status_text = "Idle";
  Color status_color = pal.muted_text;
  switch (snap.status) {
    case DebugSessionStatus::Idle:
      status_text = snap.last_error.empty() ? "Idle" : "Error";
      status_color = snap.last_error.empty() ? pal.muted_text : pal.git_deleted;
      break;
    case DebugSessionStatus::Building:
      status_text = "Building...";
      status_color = theme.colors.primary;
      break;
    case DebugSessionStatus::Starting:
      status_text = "Starting...";
      status_color = theme.colors.primary;
      break;
    case DebugSessionStatus::Running:
      status_text = "Running";
      status_color = pal.git_added;
      break;
    case DebugSessionStatus::Paused:
      status_text = snap.stop_reason.empty() ? "Paused" : ("Paused · " + snap.stop_reason);
      status_color = pal.git_warning;
      break;
    case DebugSessionStatus::Terminating:
      status_text = "Stopping...";
      status_color = pal.git_deleted;
      break;
  }

  std::string thread_label;
  for (const auto& t : snap.threads) {
    if (t.id == snap.active_thread_id) {
      thread_label = t.name.empty() ? ("Thread #" + std::to_string(t.id)) : t.name;
      break;
    }
  }

  const std::uint64_t cmd_rev = runtime->Commands()->ObservableRevision();
  (void)cmd_rev;
  auto with_shortcut = [&](const std::string& label, std::string_view cmd_id) {
    const std::string sc = runtime->Commands()->ShortcutLabel(cmd_id);
    return sc.empty() ? label : (label + " (" + sc + ")");
  };

  namespace s = ::huxerui_ide::strings;
  const std::string clear_console_label = UseIdeString(s::debug_clear_console, "Clear Console");
  const std::string clear_console_tip = UseIdeString(s::debug_clear_console_tooltip, "Clear Debug Console");
  const std::string disable_all_bp_label = UseIdeString(s::debug_disable_all_bp, "Disable All Breakpoints");
  const std::string enable_all_bp_label = UseIdeString(s::debug_enable_all_bp, "Enable All Breakpoints");
  const std::string remove_all_bp_label = UseIdeString(s::debug_remove_all_bp, "Remove All Breakpoints");
  const std::string switch_thread_tip = UseIdeString(s::debug_switch_thread, "Switch Active Thread");
  const std::string continue_label = UseIdeString(s::debug_continue, "Continue");
  const std::string start_debug_label = UseIdeString(s::debug_start, "Start Debugging");
  const std::string pause_label = UseIdeString(s::debug_pause, "Pause");
  const std::string pause_tip = with_shortcut(pause_label, "ide.debug.pause");
  const std::string step_over_label = UseIdeString(s::cmd_debug_step_over, "Step Over");
  const std::string step_over_tip = with_shortcut(step_over_label, "ide.debug.stepOver");
  const std::string step_into_label = UseIdeString(s::cmd_debug_step_into, "Step Into");
  const std::string step_into_tip = with_shortcut(step_into_label, "ide.debug.stepInto");
  const std::string step_out_label = UseIdeString(s::cmd_debug_step_out, "Step Out");
  const std::string step_out_tip = with_shortcut(step_out_label, "ide.debug.stepOut");
  const std::string restart_label = UseIdeString(s::debug_restart, "Restart");
  const std::string restart_tip = with_shortcut(UseIdeString(s::cmd_debug_restart, "Restart Debugging"), "ide.debug.restart");
  const std::string stop_label = UseIdeString(s::common_stop, "Stop");
  const std::string stop_tip = with_shortcut(UseIdeString(s::cmd_debug_stop, "Stop Debugging"), "ide.debug.stop");
  const std::string edit_cfg_label = UseIdeString(s::cmd_edit_run_configs, "Edit Configurations...");

  View tabs_control;
  if (!narrow_layout) {
    std::vector<View> seg_items;
    seg_items.push_back(DebugTabPill(
        UseIdeString(s::panel_debug, "Debug"),
        std::nullopt,
        false,
        active_tab == static_cast<std::size_t>(DebugPanelTab::Debugger),
        [on_select_tab] { on_select_tab(static_cast<std::size_t>(DebugPanelTab::Debugger)); },
        "debug-tab-debugger"
    ));
    seg_items.push_back(DebugTabPill(
        UseIdeString(s::debug_tab_console, "Console"),
        snap.console_entries.empty() ? std::nullopt : std::optional<std::size_t>(snap.console_entries.size()),
        has_unread_console && active_tab != static_cast<std::size_t>(DebugPanelTab::Console),
        active_tab == static_cast<std::size_t>(DebugPanelTab::Console),
        [on_select_tab] { on_select_tab(static_cast<std::size_t>(DebugPanelTab::Console)); },
        "debug-tab-console"
    ));
    seg_items.push_back(DebugTabPill(
        UseIdeString(s::debug_tab_breakpoints, "Breakpoints"),
        breakpoint_count > 0 ? std::optional<std::size_t>(breakpoint_count) : std::nullopt,
        false,
        active_tab == static_cast<std::size_t>(DebugPanelTab::Breakpoints),
        [on_select_tab] { on_select_tab(static_cast<std::size_t>(DebugPanelTab::Breakpoints)); },
        "debug-tab-breakpoints"
    ));
    tabs_control = DebugSegmentedTrack(std::move(seg_items), wb_style, theme);
  }

  const auto dialog = UseDialog();
  View trailing_action;
  if (!narrow_layout && active_tab == static_cast<std::size_t>(DebugPanelTab::Console)) {
    trailing_action = clear_icon
                          ? View(IconButton(*clear_icon, clear_console_label)
                                     .With(Enabled(!snap.console_entries.empty()),
                                           Tooltip(clear_console_tip))
                                     .OnClick([runtime] { runtime->Debug()->ClearConsole(); })
                                     .Key("debug-console-clear"))
                          : View{};
  } else if (!narrow_layout && active_tab == static_cast<std::size_t>(DebugPanelTab::Breakpoints)) {
    const auto all_bps = runtime->Debug()->AllBreakpoints();
    bool any_enabled = false;
    for (const auto& bp : all_bps) {
      if (bp.enabled) {
        any_enabled = true;
        break;
      }
    }
    const std::string confirm_rm_title =
        UseIdeString(s::debug_remove_all_bp_title, "Remove All Breakpoints?");
    const std::string confirm_rm_body = UseIdeFormat(
        StringVariant::Format(s::debug_remove_all_bp_body_fmt, all_bps.size()),
        "Remove all " + std::to_string(all_bps.size()) + " breakpoint(s) in this workspace?");
    const std::string cancel_lbl = UseIdeString(s::common_cancel, "Cancel");
    trailing_action = Row {
      !all_bps.empty() && check_icon
          ? View(IconButton(*check_icon, any_enabled ? disable_all_bp_label : enable_all_bp_label)
                     .With(Tooltip(any_enabled ? disable_all_bp_label : enable_all_bp_label))
                     .OnClick([runtime, any_enabled] { runtime->Debug()->SetAllBreakpointsEnabled(!any_enabled); }))
          : View{},
      !all_bps.empty() && trash_icon
          ? View(IconButton(*trash_icon, remove_all_bp_label)
                     .With(Tooltip(remove_all_bp_label))
                     .OnClick([runtime, dialog, confirm_rm_title, confirm_rm_body, remove_all_bp_label, cancel_lbl] {
                       dialog.Show(
                           confirm_rm_title,
                           confirm_rm_body,
                           remove_all_bp_label,
                           cancel_lbl,
                           [runtime] { runtime->Debug()->ClearAllBreakpoints(); },
                           [] {}
                       );
                     }))
          : View{},
    }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center));
  } else if (!snap.threads.empty()) {
    trailing_action = Row {
      Text(thread_label.empty() ? "Threads" : thread_label)
          .Style(TextStyle{.font = Font::System(11.0F), .foreground = theme.colors.on_surface_variant})
          .LineLimit(1)
          .Overflow(TextOverflow::Ellipsis),
      chev_icon ? View(Image(*chev_icon).Tint(pal.muted_text).With(Frame{.width = 11.0F, .height = 11.0F}))
                : View{},
    }.With(
        thread_anchor,
        Frame{.height = 22.0F, .max_width = 160.0F},
        Padding(EdgeInsets::Symmetric(7.0F, 0.0F)),
        Spacing(4.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.hover_bg},
        CornerRadius(5.0F),
        PointerCursor(PointerCursorKind::Hand),
        Tooltip(switch_thread_tip)
    ).OnClick([runtime, tasks, menu, thread_anchor, threads = snap.threads, active_tid = snap.active_thread_id] {
      std::vector<MenuEntry> entries;
      for (const auto& t : threads) {
        const std::int64_t tid = t.id;
        const std::string lbl = t.name.empty() ? ("Thread #" + std::to_string(tid)) : t.name;
        entries.push_back(MenuItem(lbl, [runtime, tasks, tid] {
                            tasks.Launch([runtime, tid]() -> Task<void> {
                              co_await runtime->Debug()->SelectThreadAsync(tid);
                            });
                          }).Checked(tid == active_tid));
      }
      menu.Show(thread_anchor, std::move(entries),
                MenuOptions{.placement = AnchorPlacement{AnchorSide::Below, AnchorAlignment::End}});
    });
  }

  return Row {
    Row {
      Column {}.With(Frame{.width = 7.0F, .height = 7.0F}, Background{status_color}, CornerRadius(3.5F)),
      Text(snap.session_title.empty() ? status_text : (snap.session_title + " · " + status_text))
          .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::Medium),
                           .foreground = theme.colors.on_surface})
          .LineLimit(1)
          .Overflow(TextOverflow::Ellipsis),
    }.With(
        Frame{.max_width = 220.0F},
        Padding(EdgeInsets::Symmetric(8.0F, 3.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{WithAlpha(status_color, dark ? 0.16F : 0.10F)},
        CornerRadius(5.0F)
    ),
    Column {}.With(Frame{.width = 1.0F, .height = 14.0F},
                   Background{WithAlpha(theme.colors.on_surface, dark ? 0.14F : 0.12F)}),
    !running
        ? (play_icon
               ? View(IconButton(*play_icon, paused ? continue_label : start_debug_label)
                          .With(Enabled(paused || (idle && can_start)),
                                Foreground((paused || (idle && can_start)) ? pal.git_added : pal.muted_text),
                                Tooltip(with_shortcut(paused ? continue_label : start_debug_label, "ide.debug.start")))
                          .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.debug.start"); })
                          .Key("debug-panel-continue"))
               : View{})
        : (pause_icon
               ? View(IconButton(*pause_icon, pause_label)
                          .With(Foreground(pal.git_warning), Tooltip(pause_tip))
                          .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.debug.pause"); })
                          .Key("debug-panel-pause"))
               : View{}),
    over_icon
        ? View(IconButton(*over_icon, step_over_label)
                   .With(Enabled(paused),
                         Foreground(paused ? theme.colors.primary : pal.muted_text),
                         Tooltip(step_over_tip))
                   .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.debug.stepOver"); })
                   .Key("debug-panel-step-over"))
        : View{},
    into_icon
        ? View(IconButton(*into_icon, step_into_label)
                   .With(Enabled(paused),
                         Foreground(paused ? theme.colors.primary : pal.muted_text),
                         Tooltip(step_into_tip))
                   .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.debug.stepInto"); })
                   .Key("debug-panel-step-into"))
        : View{},
    out_icon
        ? View(IconButton(*out_icon, step_out_label)
                   .With(Enabled(paused),
                         Foreground(paused ? theme.colors.primary : pal.muted_text),
                         Tooltip(step_out_tip))
                   .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.debug.stepOut"); })
                   .Key("debug-panel-step-out"))
        : View{},
    restart_icon
        ? View(IconButton(*restart_icon, restart_label)
                   .With(Enabled(active && !busy_start),
                         Foreground((active && !busy_start) ? pal.git_added : pal.muted_text),
                         Tooltip(restart_tip))
                   .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.debug.restart"); })
                   .Key("debug-panel-restart"))
        : View{},
    stop_icon
        ? View(IconButton(*stop_icon, stop_label)
                   .With(Enabled(active),
                         Foreground(active ? pal.git_deleted : pal.muted_text),
                         Tooltip(stop_tip))
                   .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.debug.stop"); })
                   .Key("debug-panel-stop"))
        : View{},
    config_icon
        ? View(IconButton(*config_icon, edit_cfg_label)
                   .With(Foreground(pal.muted_text), Tooltip(edit_cfg_label))
                   .OnClick([runtime] {
                     detail::RuntimeInternal::RequestOpenRunConfigEditor(*runtime);
                   })
                   .Key("debug-panel-edit-configs"))
        : View{},
    Spacer().With(Grow()),
    std::move(tabs_control),
    std::move(trailing_action),
  }.With(
      Frame{.height = 34.0F},
      Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
      Spacing(5.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{pal.chrome_bg}
  );
}

[[huxerui::composable]]
View CallStackRowView(std::shared_ptr<IdeRuntime> runtime, DebugStackFrame frame, bool active,
    std::string full_callstack_text) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto tasks = UseTaskScope();
  const auto menu = UseMenu();
  const auto clipboard = TryUseClipboard();

  const bool subtle = (frame.presentation_hint == "subtle") || frame.source_uri.empty();
  std::string display_name = frame.name;
  while (!display_name.empty() && (display_name.front() == ' ' || display_name.front() == '\t')) {
    display_name.erase(display_name.begin());
  }
  if (display_name.empty()) {
    display_name = "<frame>";
  }
  std::string loc;
  if (!frame.source_uri.empty() && !frame.source_name.empty()) {
    loc = frame.source_name + ":" + std::to_string(frame.line + 1U);
  } else if (!frame.source_name.empty() && frame.source_name != display_name) {
    loc = frame.source_name + ":" + std::to_string(frame.line + 1U);
  } else if (!frame.module_name.empty()) {
    loc = frame.module_name;
  }
  const std::string frame_text = loc.empty() ? display_name : (display_name + " (" + loc + ")");
  const std::int64_t fid = frame.id;
  const Color bg = active ? pal.active_bg
                          : (static_cast<bool>(hovered) ? pal.hover_bg : Color::Transparent());

  return Row {
    Text(display_name)
        .Style(TextStyle{
            .font = Font::Monospace(11.5F).WithWeight(active ? FontWeight::SemiBold : FontWeight::Regular),
            .foreground = active ? theme.colors.primary
                                 : (subtle ? pal.muted_text : theme.colors.on_surface),
        })
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Frame{.min_width = 40.0F}, Grow()),
    !loc.empty()
        ? View(Text(loc)
                   .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                   .LineLimit(1)
                   .Overflow(TextOverflow::Ellipsis)
                   .With(Frame{.max_width = 128.0F}))
        : View{},
  }.With(
      Frame{.height = 24.0F},
      Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
      Spacing(8.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      CornerRadius(4.0F),
      PointerCursor(PointerCursorKind::Hand),
      Tooltip(frame_text)
  )
      .Key("debug-frame-" + std::to_string(fid))
      .OnClick([runtime, tasks, fid] {
        tasks.Launch([runtime, fid]() -> Task<void> {
          co_await runtime->Debug()->SelectFrameAsync(fid);
        });
      })
      .On<ViewEvents::ContextMenuRequested>([runtime, menu, clipboard, frame_text,
                                             full_callstack_text](Point pt) {
        namespace s = ::huxerui_ide::strings;
        std::vector<MenuEntry> entries;
        entries.push_back(MakeIdeMenuItem(
            "copy", GetIdeString(runtime.get(), s::debug_copy_frame, "Copy Frame"),
            [runtime, clipboard, frame_text] {
              CopyTextWithFeedback(runtime, clipboard, frame_text, "stack frame");
            }));
        if (!full_callstack_text.empty()) {
          entries.push_back(MakeIdeMenuItem(
              "copy", GetIdeString(runtime.get(), s::debug_copy_callstack, "Copy Call Stack"),
              [runtime, clipboard, full_callstack_text] {
                CopyTextWithFeedback(runtime, clipboard, full_callstack_text, "call stack");
              }));
        }
        menu.ShowAt(pt, std::move(entries));
      })
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

[[huxerui::composable]]
View CallStackPane(std::shared_ptr<IdeRuntime> runtime, const DebugServiceSnapshot& snap) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);

  std::string full_callstack;
  for (std::size_t i = 0; i < snap.frames.size(); ++i) {
    const auto& fr = snap.frames[i];
    if (i > 0U) full_callstack.push_back('\n');
    full_callstack += "#" + std::to_string(i) + " " + (fr.name.empty() ? "<frame>" : fr.name);
    if (!fr.source_name.empty()) {
      full_callstack += " (" + fr.source_name + ":" + std::to_string(fr.line + 1U) + ")";
    } else if (!fr.module_name.empty()) {
      full_callstack += " (" + fr.module_name + ")";
    }
  }

  std::vector<View> rows;
  if (snap.frames.empty()) {
    rows.push_back(
        Text(snap.status == DebugSessionStatus::Paused ? "No stack frames reported."
                                                       : "Pause execution to inspect call stack.")
            .Style(TextStyle{.font = Font::System(11.5F), .foreground = pal.muted_text})
            .With(Padding(EdgeInsets::Symmetric(10.0F, 10.0F)))
    );
    if (snap.status == DebugSessionStatus::Idle) {
      namespace s = ::huxerui_ide::strings;
      rows.push_back(
          Row {
            Button(UseIdeString(s::cmd_edit_run_configs, "Edit Configurations..."))
                .With(Frame{.height = 26.0F}, CornerRadius(5.0F))
                .OnClick([runtime] { detail::RuntimeInternal::RequestOpenRunConfigEditor(*runtime); })
                .Key("debug-idle-edit-configs"),
            Spacer().With(Grow()),
          }.With(Padding(EdgeInsets{.right = 10.0F, .bottom = 6.0F, .left = 10.0F}))
      );
    }
  } else {
    rows.reserve(snap.frames.size());
    for (const auto& frame : snap.frames) {
      const bool active = (frame.id == snap.active_frame_id);
      rows.push_back(CallStackRowView(runtime, frame, active, full_callstack));
    }
  }

  return Column {
    DebugSubheaderBar(UseIdeString(::huxerui_ide::strings::debug_tab_callstack, "Call Stack"),
                      snap.frames.empty() ? std::nullopt : std::optional<std::size_t>(snap.frames.size())),
    Divider(),
    ScrollView(Column(std::move(rows))
                   .With(Padding(EdgeInsets::Symmetric(4.0F, 4.0F)),
                         Spacing(1.0F),
                         CrossAlign(CrossAxisAlignment::Stretch)))
        .With(Grow(), ScrollBar()),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View VariableTreeRow(std::shared_ptr<IdeRuntime> runtime, const std::shared_ptr<VariableTreeNode>& node) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto menu = UseMenu();
  const auto clipboard = TryUseClipboard();

  if (node->is_scope) {
    return Text(node->name)
        .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::SemiBold),
                         .foreground = theme.colors.on_surface})
        .LineLimit(1);
  }

  const std::string tip = node->name + " = " + node->value + (node->type.empty() ? "" : (" (" + node->type + ")"));
  return Row {
    Text(node->name)
        .Style(TextStyle{.font = Font::Monospace(11.5F).WithWeight(FontWeight::Medium),
                         .foreground = theme.colors.primary})
        .LineLimit(1),
    Text("=")
        .Style(TextStyle{.font = Font::Monospace(11.0F), .foreground = pal.muted_text}),
    Text(node->value)
        .Style(TextStyle{.font = Font::Monospace(11.5F), .foreground = theme.colors.on_surface})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Grow()),
    !node->type.empty()
        ? View(Text(node->type)
                   .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                   .LineLimit(1)
                   .Overflow(TextOverflow::Ellipsis))
        : View{},
  }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Center), Tooltip(tip))
      .On<ViewEvents::ContextMenuRequested>([runtime, menu, clipboard, node](Point pt) {
        namespace s = ::huxerui_ide::strings;
        std::vector<MenuEntry> entries;
        entries.push_back(MakeIdeMenuItem("copy", GetIdeString(runtime.get(), s::debug_copy_value, "Copy Value"),
                                          [runtime, clipboard, val = node->value] {
                                            CopyTextWithFeedback(runtime, clipboard, val, "variable value");
                                          }));
        if (!node->evaluate_name.empty()) {
          entries.push_back(MakeIdeMenuItem("copy", GetIdeString(runtime.get(), s::debug_copy_expression, "Copy Expression"),
                                            [runtime, clipboard, expr = node->evaluate_name] {
                                              CopyTextWithFeedback(runtime, clipboard, expr, "expression");
                                            }));
          entries.push_back(MakeIdeMenuItem("plus", GetIdeString(runtime.get(), s::debug_add_watch, "Add to Watch"),
                                            [runtime, expr = node->evaluate_name] {
                                              (void)runtime->Debug()->AddWatch(expr);
                                              runtime->Workbench()->SetStatusMessage("Added '" + expr + "' to Watch", false);
                                            }));
        }
        menu.ShowAt(pt, std::move(entries));
      });
}

[[huxerui::composable]]
View VariablesPane(std::shared_ptr<IdeRuntime> runtime, const DebugServiceSnapshot& snap) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto tasks = UseTaskScope();
  const auto clipboard = TryUseClipboard();
  const auto menu = UseMenu();

  auto ui_state = UseState<std::shared_ptr<VariablesTreeController>>(nullptr);
  if (!ui_state.Get()) {
    ui_state = std::make_shared<VariablesTreeController>();
  }
  const auto vst = ui_state.Get();
  auto tree_rev = UseState<std::uint64_t>(0);
  (void)static_cast<std::uint64_t>(tree_rev);

  auto adding_watch = UseState(false);
  auto watch_input = UseState(TextEditingValue{});
  auto watch_focus = UseViewHandle();
  auto watches_collapsed = UseState(false);
  auto watches_height = UseState(96.0F);
  const auto plus_icon = ResolveIdeIcon("plus", 12.0F);
  const auto close_icon = ResolveIdeIcon("close", 12.0F);
  const auto chev_down_icon = ResolveIdeIcon("chevron_down", 11.0F);
  const auto chev_right_icon = ResolveIdeIcon("chevron_right", 11.0F);

  Lifecycle(
      [watch_focus, open = static_cast<bool>(adding_watch)] {
        if (open) {
          watch_focus.RequestFocus();
        }
      },
      static_cast<bool>(adding_watch)
  );

  auto submit_watch = [runtime, watch_input, adding_watch] {
    const std::string expr = watch_input->text;
    if (!expr.empty()) {
      (void)runtime->Debug()->AddWatch(expr);
      watch_input = TextEditingValue{};
      adding_watch = false;
    }
  };

  namespace s = ::huxerui_ide::strings;
  const std::string watch_label = UseIdeString(s::debug_watch, "Watch");
  const std::string add_watch_tip = UseIdeString(s::debug_add_watch_tooltip, "Add Watch Expression");
  const std::string remove_watch_label = UseIdeString(s::debug_remove_watch, "Remove Watch");

  View header_actions = Row {
    plus_icon
        ? View(Row {
                 Image(*plus_icon).Tint(pal.muted_text).With(Frame{.width = 11.5F, .height = 11.5F}),
                 Text(watch_label)
                     .Style(TextStyle{.font = Font::System(10.5F).WithWeight(FontWeight::Medium),
                                      .foreground = pal.muted_text})
                     .LineLimit(1),
               }.With(
                   Frame{.height = 20.0F},
                   Padding(EdgeInsets::Symmetric(6.0F, 0.0F)),
                   Spacing(3.0F),
                   CrossAlign(CrossAxisAlignment::Center),
                   Background{static_cast<bool>(adding_watch) ? pal.active_bg : Color::Transparent()},
                   CornerRadius(4.0F),
                   PointerCursor(PointerCursorKind::Hand),
                   Tooltip(add_watch_tip)
               )
                   .OnClick([adding_watch] { adding_watch = !static_cast<bool>(adding_watch); })
                   .Key("debug-watch-add-btn"))
        : View{},
  }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center));

  View watch_composer;
  if (static_cast<bool>(adding_watch)) {
    watch_composer = Column {
      Row {
        TextField(watch_input)
            .Placeholder(UseIdeString(s::debug_watch_placeholder, "Watch expression (Enter to add)..."))
            .OnChanged([watch_input](const TextEditingValue& v) { watch_input = v; })
            .OnSubmitted(submit_watch)
            .With(watch_focus, Grow()),
        plus_icon
            ? View(IconButton(*plus_icon, add_watch_tip)
                       .With(Tooltip(add_watch_tip))
                       .OnClick(submit_watch))
            : View{},
        close_icon
            ? View(IconButton(*close_icon, UseIdeString(s::common_cancel, "Cancel"))
                       .With(Tooltip(UseIdeString(s::common_close, "Close")))
                       .OnClick([adding_watch, watch_input] {
                         adding_watch = false;
                         watch_input = TextEditingValue{};
                       }))
            : View{},
      }.With(Padding(EdgeInsets::Symmetric(10.0F, 5.0F)),
             Spacing(4.0F),
             CrossAlign(CrossAxisAlignment::Center),
             Background{pal.chrome_bg})
          .On<ViewEvents::KeyIntercept>([adding_watch, watch_input](const KeyEvent& ev) {
            if (ev.type == KeyEventType::Down && ev.key == Key::Escape) {
              adding_watch = false;
              watch_input = TextEditingValue{};
              return true;
            }
            return false;
          }),
      Divider(),
    }.With(CrossAlign(CrossAxisAlignment::Stretch));
  }

  View watches_block;
  const bool watches_expanded = !snap.watches.empty() && !static_cast<bool>(watches_collapsed);
  if (!snap.watches.empty()) {
    std::vector<View> watch_rows;
    watch_rows.reserve(snap.watches.size());
    for (const auto& w : snap.watches) {
      const std::uint64_t wid = w.id;
      const bool has_err = !w.error.empty();
      const std::string rhs =
          w.evaluating ? "..." : (has_err ? w.error : (w.value.empty() ? "<not available>" : w.value));
      const std::string watch_tip = w.expression + " = " + rhs;
      watch_rows.push_back(
          Row {
            Text("watch")
                .Style(TextStyle{.font = Font::System(9.5F).WithWeight(FontWeight::SemiBold),
                                 .foreground = theme.colors.primary})
                .With(Padding(EdgeInsets::Symmetric(4.5F, 1.0F)),
                      Background{WithAlpha(theme.colors.primary, theme.brightness == ThemeBrightness::Dark ? 0.18F : 0.10F)},
                      CornerRadius(3.5F)),
            Text(w.expression)
                .Style(TextStyle{.font = Font::Monospace(11.5F).WithWeight(FontWeight::Medium),
                                 .foreground = theme.colors.primary})
                .LineLimit(1),
            Text("=").Style(TextStyle{.font = Font::Monospace(11.0F), .foreground = pal.muted_text}),
            Text(rhs)
                .Style(TextStyle{.font = Font::Monospace(11.5F),
                                 .foreground = has_err ? pal.git_deleted : theme.colors.on_surface})
                .LineLimit(1)
                .Overflow(TextOverflow::Ellipsis)
                .With(Grow()),
            !w.type.empty()
                ? View(Text(w.type)
                           .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                           .LineLimit(1))
                : View{},
            close_icon
                ? View(IconButton(*close_icon, remove_watch_label)
                           .With(Tooltip(remove_watch_label))
                           .OnClick([runtime, wid] { (void)runtime->Debug()->RemoveWatch(wid); }))
                : View{},
          }.With(
              Frame{.height = 24.0F},
              Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
              Spacing(6.0F),
              CrossAlign(CrossAxisAlignment::Center),
              Tooltip(watch_tip)
          )
              .Key("debug-watch-" + std::to_string(wid))
              .On<ViewEvents::ContextMenuRequested>([runtime, menu, clipboard, wid, expr = w.expression, rhs](Point pt) {
                namespace s = ::huxerui_ide::strings;
                std::vector<MenuEntry> entries;
                entries.push_back(MakeIdeMenuItem("copy", GetIdeString(runtime.get(), s::debug_copy_value, "Copy Value"),
                                                  [runtime, clipboard, rhs] {
                                                    CopyTextWithFeedback(runtime, clipboard, rhs, "watch value");
                                                  }));
                entries.push_back(MakeIdeMenuItem("copy",
                                                  GetIdeString(runtime.get(), s::debug_copy_expression, "Copy Expression"),
                                                  [runtime, clipboard, expr] {
                                                    CopyTextWithFeedback(runtime, clipboard, expr, "watch expression");
                                                  }));
                entries.push_back(MenuSection{});
                entries.push_back(MakeIdeMenuItem("trash", GetIdeString(runtime.get(), s::debug_remove_watch, "Remove Watch"),
                                                  [runtime, wid] { (void)runtime->Debug()->RemoveWatch(wid); }));
                menu.ShowAt(pt, std::move(entries));
              })
      );
    }
    const auto& chev = watches_expanded ? chev_down_icon : chev_right_icon;
    View watches_header = Row {
      chev ? View(Image(*chev).Tint(pal.muted_text).With(Frame{.width = 11.0F, .height = 11.0F})) : View{},
      Text(UseIdeString(s::debug_watches_section, "Watches"))
          .Style(TextStyle{.font = Font::System(10.5F).WithWeight(FontWeight::SemiBold),
                           .foreground = pal.muted_text}),
      Text(std::to_string(snap.watches.size()))
          .Style(TextStyle{.font = Font::Monospace(10.0F), .foreground = pal.muted_text})
          .With(Padding(EdgeInsets::Symmetric(4.0F, 0.5F)), Background{pal.hover_bg}, CornerRadius(4.0F)),
      Spacer().With(Grow()),
    }.With(
        Frame{.height = 22.0F},
        Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
        Spacing(5.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg},
        PointerCursor(PointerCursorKind::Hand)
    ).OnClick([watches_collapsed] { watches_collapsed = !static_cast<bool>(watches_collapsed); });

    if (watches_expanded) {
      const float wh = std::clamp(static_cast<float>(watches_height), 52.0F, 240.0F);
      watches_block = Column {
        std::move(watches_header),
        ScrollView(Column(std::move(watch_rows))
                       .With(Padding(EdgeInsets::Symmetric(0.0F, 3.0F)),
                             Spacing(1.0F),
                             CrossAlign(CrossAxisAlignment::Stretch)))
            .With(Grow(), ScrollBar()),
      }.With(
          Frame{.height = wh, .min_height = 52.0F, .max_height = 240.0F},
          CrossAlign(CrossAxisAlignment::Stretch)
      ).Key("debug-watches-pane");
    } else {
      watches_block = Column {
        std::move(watches_header),
        Divider(),
      }.With(CrossAlign(CrossAxisAlignment::Stretch)).Key("debug-watches-collapsed");
    }
  }

  auto roots = BuildVariablesRoots(snap);
  View vars_body;
  if (roots.empty()) {
    vars_body = Column {
      Spacer(),
      Text(snap.status == DebugSessionStatus::Paused ? "No variables in current scope."
                                                     : "Variables appear here when paused.")
          .Align(TextAlign::Center)
          .Style(TextStyle{.font = Font::System(11.5F), .foreground = pal.muted_text}),
      Spacer(),
    }.With(Grow(), Padding(10.0F), CrossAlign(CrossAxisAlignment::Center));
  } else {
    vars_body = TreeView(
                    std::move(roots),
                    [runtime](const std::shared_ptr<VariableTreeNode>& node) -> View {
                      return VariableTreeRow(runtime, node).Key("dbg-var-" + node->id);
                    },
                    [vst](const std::shared_ptr<VariableTreeNode>& node) {
                      const bool expandable = (node->variables_reference > 0 || !node->children.empty());
                      bool expanded = false;
                      if (expandable) {
                        if (node->is_scope && !node->expensive) {
                          expanded = !vst->collapsed_scope_ids.contains(node->id);
                        } else {
                          expanded = vst->expanded_ids.contains(node->id);
                        }
                      }
                      return TreeItemInfo{
                          .label = node->name,
                          .expandable = expandable,
                          .expanded = expanded,
                          .selected = (vst->selected_id == node->id),
                      };
                    }
                )
                    .Children([](const std::shared_ptr<VariableTreeNode>& node) { return node->children; })
                    .OnExpandedChanged([runtime, tasks, vst, tree_rev](const std::shared_ptr<VariableTreeNode>& node,
                        bool expanded) {
                      if (!node) {
                        return;
                      }
                      if (node->is_scope && !node->expensive) {
                        if (expanded) {
                          vst->collapsed_scope_ids.erase(node->id);
                        } else {
                          vst->collapsed_scope_ids.insert(node->id);
                        }
                      } else {
                        if (expanded) {
                          vst->expanded_ids.insert(node->id);
                        } else {
                          vst->expanded_ids.erase(node->id);
                        }
                      }
                      if (expanded && node->variables_reference > 0) {
                        const std::int64_t ref = node->variables_reference;
                        tasks.Launch([runtime, ref]() -> Task<void> {
                          (void)co_await runtime->Debug()->ExpandVariableAsync(ref);
                        });
                      } else if (!expanded && !node->is_scope && node->variables_reference > 0) {
                        runtime->Debug()->CollapseVariable(node->variables_reference);
                      }
                      tree_rev = static_cast<std::uint64_t>(tree_rev) + 1;
                    })
                    .OnSelectionChanged([vst, tree_rev](const std::shared_ptr<VariableTreeNode>& node, bool selected) {
                      if (!node || !selected) {
                        return;
                      }
                      vst->selected_id = node->id;
                      tree_rev = static_cast<std::uint64_t>(tree_rev) + 1;
                    })
                    .ShowFocusIndicator(false)
                    .ShowIndentGuides(true)
                    .ExpandOnSingleClick(true)
                    .Label("Debug Variables")
                    .With(Grow())
                    .Key("debug-variables-tree");
  }

  View body_region = watches_expanded
                         ? View(SplitLayout {
                                    std::move(watches_block),
                                    Column {
                                      std::move(vars_body),
                                    }
                                        .With(Grow(), CrossAlign(CrossAxisAlignment::Stretch))
                                        .Key("debug-vars-split-body"),
                                }
                                    .Orientation(Axis::Vertical)
                                    .ShowSeparators(true)
                                    .OnChanged([watches_height](const std::vector<SplitChange>& changes) {
                                      for (const auto& ch : changes) {
                                        if (ch.index == 0U && ch.frame.height.has_value()) {
                                          watches_height = std::clamp(*ch.frame.height, 52.0F, 240.0F);
                                        }
                                      }
                                    })
                                    .With(Grow()))
                         : View(Column {
                                    std::move(watches_block),
                                    std::move(vars_body),
                                }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)));

  return Column {
    DebugSubheaderBar(UseIdeString(s::debug_tab_variables, "Variables"), std::nullopt, std::move(header_actions)),
    Divider(),
    std::move(watch_composer),
    std::move(body_region),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View BreakpointRowView(std::shared_ptr<IdeRuntime> runtime, DebugBreakpoint bp, bool is_session_active,
    std::function<void()> on_edit, std::function<void()> on_remove) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto tasks = UseTaskScope();

  const auto edit_icon = ResolveIdeIcon("pencil", 12.0F);
  const auto close_icon = ResolveIdeIcon("close", 12.0F);

  const std::uint64_t id = bp.id;
  const std::string fname = FileNameFromUri(bp.uri);
  const std::string parent_hint = ParentFolderHintFromUri(bp.uri);
  const std::uint32_t disp_line = (bp.verified && bp.verified_line) ? *bp.verified_line : bp.line;
  const bool is_logpoint = !bp.log_message.empty();

  std::string condition_badge;
  if (is_logpoint) {
    condition_badge = "log: " + bp.log_message;
  } else if (!bp.condition.empty()) {
    condition_badge = "if " + bp.condition;
  } else if (!bp.hit_condition.empty()) {
    condition_badge = "hit " + bp.hit_condition;
  }

  const Color accent = is_logpoint ? Color::Rgb(147, 51, 234) : Color::Rgb(229, 57, 53);
  const bool hollow = !bp.enabled || (is_session_active && !bp.verified);
  const Color marker_fill = hollow ? Color::Transparent() : accent;
  const Color marker_border = !bp.enabled ? pal.muted_text : accent;

  return Row {
    // Compact toggleable breakpoint marker (replaces oversized Checkbox + redundant dot).
    Row {
      Column {}.With(
          Frame{.width = 10.0F, .height = 10.0F},
          Background{marker_fill},
          Border(marker_border, hollow ? 1.5F : 0.0F),
          CornerRadius(is_logpoint ? 2.0F : 5.0F)
      ),
    }.With(
        Frame{.width = 22.0F, .height = 22.0F},
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center),
        CornerRadius(4.0F),
        PointerCursor(PointerCursorKind::Hand),
        Tooltip(bp.enabled ? "Disable Breakpoint" : "Enable Breakpoint")
    ).OnClick([runtime, id, enabled = bp.enabled] {
      (void)runtime->Debug()->SetBreakpointEnabled(id, !enabled);
    }),
    Row {
      Text(fname + ":" + std::to_string(disp_line + 1U))
          .Style(TextStyle{.font = Font::Monospace(11.5F).WithWeight(FontWeight::Medium),
                           .foreground = bp.enabled ? theme.colors.on_surface : pal.muted_text})
          .LineLimit(1),
      !parent_hint.empty()
          ? View(Text(parent_hint)
                     .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})
                     .LineLimit(1))
          : View{},
      !condition_badge.empty()
          ? View(Text(condition_badge)
                     .Style(TextStyle{.font = Font::Monospace(10.5F),
                                      .foreground = is_logpoint ? accent : theme.colors.primary})
                     .LineLimit(1)
                     .Overflow(TextOverflow::Ellipsis)
                     .With(Padding(EdgeInsets::Symmetric(6.0F, 1.0F)),
                           Background{WithAlpha(is_logpoint ? accent : theme.colors.primary, dark ? 0.16F : 0.10F)},
                           CornerRadius(4.0F)))
          : View{},
      (is_session_active && bp.enabled && !bp.verified && !bp.message.empty())
          ? View(Text(bp.message)
                     .Style(TextStyle{.font = Font::System(10.5F), .foreground = pal.muted_text})
                     .LineLimit(1)
                     .Overflow(TextOverflow::Ellipsis))
          : View{},
      Spacer().With(Grow()),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center), Grow(), PointerCursor(PointerCursorKind::Hand))
        .OnClick([runtime, tasks, uri = bp.uri, disp_line] {
          tasks.Launch([runtime, uri, disp_line]() -> Task<void> {
            (void)co_await runtime->OpenFileAtPositionAsync(uri, TextPosition{disp_line, 0});
          });
        }),
    edit_icon
        ? View(IconButton(*edit_icon, UseIdeString(::huxerui_ide::strings::debug_edit_bp, "Edit Condition / Logpoint"))
                   .With(Tooltip(UseIdeString(::huxerui_ide::strings::debug_edit_bp, "Edit Condition / Logpoint")))
                   .OnClick(std::move(on_edit)))
        : View{},
    close_icon
        ? View(IconButton(*close_icon, UseIdeString(::huxerui_ide::strings::debug_remove_bp, "Remove Breakpoint"))
                   .With(Tooltip(UseIdeString(::huxerui_ide::strings::debug_remove_bp, "Remove Breakpoint")))
                   .OnClick(std::move(on_remove)))
        : View{},
  }.With(
      Frame{.height = 28.0F},
      Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
      Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{static_cast<bool>(hovered) ? pal.hover_bg : Color::Transparent()},
      CornerRadius(4.0F)
  )
      .Key("debug-bp-row-" + std::to_string(id))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

[[huxerui::composable]]
View BreakpointsPane(std::shared_ptr<IdeRuntime> runtime, const DebugServiceSnapshot& snap) {
  (void)snap.breakpoints_revision;
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto all_bps = runtime->Debug()->AllBreakpoints();
  const bool session_active = (snap.status == DebugSessionStatus::Running || snap.status == DebugSessionStatus::Paused);

  auto editing_bp_id = UseState<std::uint64_t>(0);
  auto cond_val = UseState(TextEditingValue{});
  auto hit_val = UseState(TextEditingValue{});
  auto log_val = UseState(TextEditingValue{});

  namespace s = ::huxerui_ide::strings;
  std::vector<View> rows;
  if (all_bps.empty()) {
    rows.push_back(
        Column {
          Spacer(),
          Text(UseIdeString(s::debug_no_breakpoints, "Click an editor gutter or press F9 to add a breakpoint."))
              .Align(TextAlign::Center)
              .Style(TextStyle{.font = Font::System(11.5F), .foreground = pal.muted_text}),
          Spacer(),
        }.With(Grow(), Padding(16.0F), CrossAlign(CrossAxisAlignment::Center))
    );
  } else {
    const std::uint64_t edit_id = editing_bp_id;
    for (const auto& bp : all_bps) {
      const std::uint64_t id = bp.id;
      rows.push_back(BreakpointRowView(
          runtime,
          bp,
          session_active,
          [editing_bp_id, cond_val, hit_val, log_val, bp] {
            editing_bp_id = bp.id;
            cond_val = TextEditingValue{.text = bp.condition};
            hit_val = TextEditingValue{.text = bp.hit_condition};
            log_val = TextEditingValue{.text = bp.log_message};
          },
          [runtime, editing_bp_id, id] {
            if (static_cast<std::uint64_t>(editing_bp_id) == id) {
              editing_bp_id = std::uint64_t{0};
            }
            (void)runtime->Debug()->RemoveBreakpoint(id);
          }
      ));

      if (edit_id == id) {
        auto apply_bp = [runtime, editing_bp_id, cond_val, hit_val, log_val, id] {
          (void)runtime->Debug()->SetBreakpointCondition(id, cond_val->text, hit_val->text, log_val->text);
          editing_bp_id = std::uint64_t{0};
        };
        rows.push_back(
            Column {
              Row {
                TextField(cond_val)
                    .Placeholder(UseIdeString(s::debug_bp_condition_placeholder, "Condition (e.g. count > 10)"))
                    .OnChanged([cond_val](const TextEditingValue& v) { cond_val = v; })
                    .OnSubmitted(apply_bp)
                    .With(Grow()),
                TextField(hit_val)
                    .Placeholder(UseIdeString(s::debug_bp_hit_placeholder, "Hit count (e.g. 5)"))
                    .OnChanged([hit_val](const TextEditingValue& v) { hit_val = v; })
                    .OnSubmitted(apply_bp)
                    .With(Frame{.width = 128.0F}),
              }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
              Row {
                TextField(log_val)
                    .Placeholder(UseIdeString(s::debug_bp_logpoint_placeholder, "Logpoint message (optional)"))
                    .OnChanged([log_val](const TextEditingValue& v) { log_val = v; })
                    .OnSubmitted(apply_bp)
                    .With(Grow()),
                Button(UseIdeString(s::common_cancel, "Cancel"))
                    .OnClick([editing_bp_id] { editing_bp_id = std::uint64_t{0}; }),
                Button(UseIdeString(s::common_apply, "Apply")).OnClick(apply_bp),
              }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
            }.With(
                Padding(EdgeInsets::Symmetric(10.0F, 8.0F)),
                Spacing(6.0F),
                CrossAlign(CrossAxisAlignment::Stretch),
                Background{pal.chrome_bg},
                CornerRadius(6.0F)
            )
                .On<ViewEvents::KeyIntercept>([editing_bp_id](const KeyEvent& ev) {
                  if (ev.type == KeyEventType::Down && ev.key == Key::Escape) {
                    editing_bp_id = std::uint64_t{0};
                    return true;
                  }
                  return false;
                })
                .Key("debug-bp-editor-" + std::to_string(id))
        );
      }
    }
  }

  return ScrollView(Column(std::move(rows))
                        .With(Padding(EdgeInsets::Symmetric(6.0F, 6.0F)),
                              Spacing(2.0F),
                              CrossAlign(CrossAxisAlignment::Stretch)))
      .With(Grow(), ScrollBar());
}

[[huxerui::composable]]
View DebugConsoleRowView(std::shared_ptr<IdeRuntime> runtime, DebugConsoleEntry entry, TextBlockId block_id,
    std::string block_text, std::shared_ptr<const LineListSelectionSource> selection_source) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto tasks = UseTaskScope();
  const auto menu = UseMenu();
  const auto clipboard = TryUseClipboard();

  Color fg = theme.colors.on_surface;
  FontWeight wt = FontWeight::Regular;
  switch (entry.category) {
    case DebugConsoleCategory::Console:
      fg = pal.muted_text;
      break;
    case DebugConsoleCategory::Stdout:
      fg = theme.colors.on_surface;
      break;
    case DebugConsoleCategory::Stderr:
    case DebugConsoleCategory::Error:
      fg = pal.git_deleted;
      break;
    case DebugConsoleCategory::Input:
      fg = theme.colors.primary;
      wt = FontWeight::SemiBold;
      break;
    case DebugConsoleCategory::Result:
      fg = pal.git_added;
      break;
  }

  const bool has_loc = !entry.source_uri.empty();
  View loc_chip;
  if (has_loc) {
    const std::string uri = entry.source_uri;
    const std::uint32_t line = entry.line;
    loc_chip = Text(FileNameFromUri(uri) + ":" + std::to_string(line + 1U))
                   .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                   .LineLimit(1)
                   .With(
                       Padding(EdgeInsets::Symmetric(6.0F, 1.0F)),
                       Background{pal.hover_bg},
                       CornerRadius(4.0F),
                       PointerCursor(PointerCursorKind::Hand)
                   )
                   .OnClick([runtime, tasks, uri, line] {
                     tasks.Launch([runtime, uri, line]() -> Task<void> {
                       (void)co_await runtime->OpenFileAtPositionAsync(uri, TextPosition{line, 0});
                     });
                   });
  }

  return Row {
    Text(block_text)
        .Style(TextStyle{.font = Font::Monospace(11.0F).WithWeight(wt), .foreground = fg})
        .SelectionBlock(block_id)
        .With(Grow()),
    std::move(loc_chip),
  }.With(
      Padding(EdgeInsets::Symmetric(10.0F, 2.5F)),
      Spacing(8.0F),
      CrossAlign(CrossAxisAlignment::Start)
  ).Key("dbg-con-" + std::to_string(entry.id))
      .On<ViewEvents::ContextMenuRequested>([runtime, menu, clipboard, block_text, selection_source](Point pt) {
        namespace s = ::huxerui_ide::strings;
        std::vector<MenuEntry> entries;
        entries.push_back(MakeIdeMenuItem("copy", GetIdeString(runtime.get(), s::debug_copy_line, "Copy Line"),
                                          [runtime, clipboard, block_text] {
                                            CopyTextWithFeedback(runtime, clipboard, block_text, "console line");
                                          }));
        if (selection_source && selection_source->Count() > 0U) {
          entries.push_back(MakeIdeMenuItem("copy", GetIdeString(runtime.get(), s::log_copy_all, "Copy All Output"),
                                            [runtime, clipboard, selection_source] {
                                              CopyTextWithFeedback(runtime, clipboard, selection_source->JoinAllText(),
                                                                   "debug console");
                                            }));
        }
        entries.push_back(MenuSection{});
        entries.push_back(MakeIdeMenuItem("eraser", GetIdeString(runtime.get(), s::debug_clear_console, "Clear Console"),
                                          [runtime] { runtime->Debug()->ClearConsole(); }));
        menu.ShowAt(pt, std::move(entries));
      });
}

[[huxerui::composable]]
View DebugConsolePane(std::shared_ptr<IdeRuntime> runtime, const DebugServiceSnapshot& snap) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto tasks = UseTaskScope();
  const auto clipboard = TryUseClipboard();

  auto input_val = UseState(TextEditingValue{});
  auto auto_follow = UseState(true);
  auto scroll_ctrl = UseScrollController();
  auto history = UseState<std::shared_ptr<DebugConsoleHistory>>(nullptr);
  if (!history.Get()) {
    history = std::make_shared<DebugConsoleHistory>();
  }
  const auto hist = history.Get();

  const std::size_t entry_count = snap.console_entries.size();
  const bool can_eval = (snap.status == DebugSessionStatus::Paused || snap.status == DebugSessionStatus::Running);

  auto submit_repl = [runtime, tasks, input_val, hist] {
    const std::string expr = input_val->text;
    if (expr.empty()) {
      return;
    }
    hist->entries.push_back(expr);
    if (hist->entries.size() > 100) {
      hist->entries.erase(hist->entries.begin());
    }
    hist->draft.clear();
    hist->cursor = static_cast<int>(hist->entries.size());
    input_val = TextEditingValue{};
    tasks.Launch([runtime, expr]() -> Task<void> {
      co_await runtime->Debug()->SubmitConsoleExpressionAsync(expr);
    });
  };

  namespace s = ::huxerui_ide::strings;
  std::shared_ptr<LineListSelectionSource> sel_source;
  View log_view;
  if (snap.console_entries.empty()) {
    log_view = Column {
      Spacer(),
      Text(UseIdeString(s::debug_console_empty, "Debug output and expression evaluation appear here."))
          .Align(TextAlign::Center)
          .Style(TextStyle{.font = Font::System(11.5F), .foreground = pal.muted_text}),
      Spacer(),
    }.With(Grow(), Padding(16.0F), CrossAlign(CrossAxisAlignment::Center));
  } else {
    auto entries_copy = std::make_shared<std::vector<DebugConsoleEntry>>(snap.console_entries);
    std::vector<LineListSelectionSource::Entry> sel_entries;
    sel_entries.reserve(entries_copy->size());
    for (std::size_t i = 0; i < entries_copy->size(); ++i) {
      sel_entries.push_back(LineListSelectionSource::Entry{
          .id = static_cast<TextBlockId>((*entries_copy)[i].id ? (*entries_copy)[i].id : (i + 1U)),
          .text = (*entries_copy)[i].text,
      });
    }
    sel_source = std::make_shared<LineListSelectionSource>(std::move(sel_entries));
    log_view = SelectionArea(
                   VirtualList(
                       entries_copy->size(),
                       [runtime, entries_copy, sel_source](std::size_t idx) -> View {
                         return DebugConsoleRowView(runtime, (*entries_copy)[idx], sel_source->IdAt(idx),
                                                    sel_source->TextAt(idx), sel_source);
                       }
                   )
                       .Controller(scroll_ctrl)
                       .EstimatedItemExtent(22.0F)
                       .With(Grow(), ScrollBar(), Padding(EdgeInsets::Symmetric(0.0F, 4.0F)))
                       .Key("debug-console-list")
               )
                   .Source(sel_source)
                   .With(Grow());
  }

  const auto copy_icon = ResolveIdeIcon("copy", 12.5F);
  const auto clear_icon = ResolveIdeIcon("eraser", 12.5F);
  const bool follow_on = static_cast<bool>(auto_follow);

  return Column {
    std::move(log_view),
    DebugConsoleAutoScrollObserver(scroll_ctrl, auto_follow, hist, entry_count),
    Divider(),
    Row {
      Text(">")
          .Style(TextStyle{.font = Font::Monospace(12.0F).WithWeight(FontWeight::Bold),
                           .foreground = can_eval ? theme.colors.primary : pal.muted_text}),
      TextField(input_val)
          .Placeholder(UseIdeString(s::debug_console_placeholder, "Evaluate expression..."))
          .OnChanged([input_val](const TextEditingValue& v) { input_val = v; })
          .OnSubmitted(submit_repl)
          .With(Grow())
          .On<ViewEvents::KeyIntercept>([input_val, hist](const KeyEvent& ev) {
            if (ev.type != KeyEventType::Down) {
              return false;
            }
            if (ev.key == Key::Escape && !input_val->text.empty()) {
              input_val = TextEditingValue{};
              hist->cursor = static_cast<int>(hist->entries.size());
              return true;
            }
            if (hist->entries.empty()) {
              return false;
            }
            if (ev.key == Key::ArrowUp) {
              if (hist->cursor < 0 || hist->cursor >= static_cast<int>(hist->entries.size())) {
                hist->draft = input_val->text;
                hist->cursor = static_cast<int>(hist->entries.size()) - 1;
              } else if (hist->cursor > 0) {
                --hist->cursor;
              }
              input_val = TextEditingValueCaretAtEnd(hist->entries[static_cast<std::size_t>(hist->cursor)]);
              return true;
            }
            if (ev.key == Key::ArrowDown) {
              if (hist->cursor >= 0 && hist->cursor + 1 < static_cast<int>(hist->entries.size())) {
                ++hist->cursor;
                input_val = TextEditingValueCaretAtEnd(hist->entries[static_cast<std::size_t>(hist->cursor)]);
              } else {
                hist->cursor = static_cast<int>(hist->entries.size());
                input_val = TextEditingValueCaretAtEnd(hist->draft);
              }
              return true;
            }
            return false;
          }),
      IdeIconToggle(
          "arrow_down",
          follow_on,
          follow_on ? UseIdeString(s::output_auto_follow_on, "Auto-Scroll to End (On)")
                    : UseIdeString(s::output_auto_follow_off, "Auto-Scroll to End (Paused — Click to Resume)"),
          [auto_follow, hist, scroll_ctrl, entry_count] {
            const bool next = !static_cast<bool>(auto_follow);
            hist->paused_by_user_scroll = false;
            hist->last_observed_offset = 0.0F;
            auto_follow = next;
            if (next && entry_count > 0 && scroll_ctrl.IsConnected()) {
              (void)scroll_ctrl.ScrollToItem(entry_count - 1, ScrollAlignment::End);
            }
          },
          12.5F
      ),
      copy_icon && sel_source && sel_source->Count() > 0U
          ? View(IconButton(*copy_icon, UseIdeString(s::log_copy_all, "Copy All Output"))
                     .With(Tooltip(UseIdeString(s::log_copy_all, "Copy All Output")))
                     .OnClick([runtime, clipboard, sel_source] {
                       CopyTextWithFeedback(runtime, clipboard, sel_source->JoinAllText(), "debug console");
                     }))
          : View{},
      clear_icon && entry_count > 0U
          ? View(IconButton(*clear_icon, UseIdeString(s::debug_clear_console, "Clear Console"))
                     .With(Tooltip(UseIdeString(s::debug_clear_console_tooltip, "Clear Debug Console")))
                     .OnClick([runtime] { runtime->Debug()->ClearConsole(); }))
          : View{},
    }.With(
        Padding(EdgeInsets::Symmetric(10.0F, 5.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg}
    ),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
}

} // namespace

[[huxerui::composable]]
View DebugPanelView(std::shared_ptr<IdeRuntime> runtime) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const DebugServiceSnapshot snap = runtime->Debug()->ObservableSnapshot();
  const auto vp = UseViewportClass();
  const PanelZone zone = runtime->Workbench()->EffectiveZone("ide.debug");
  const bool narrow_layout = (vp == ViewportClass::Compact || zone == PanelZone::Left || zone == PanelZone::Right);

  auto desktop_tab = UseState<std::size_t>(static_cast<std::size_t>(DebugPanelTab::Debugger));
  auto narrow_tab = UseState<std::size_t>(0);
  auto seen_console_count = UseState<std::size_t>(0);
  auto prev_status = UseState(DebugSessionStatus::Idle);
  auto split_ratio = UseState(0.34F);

  const std::size_t bp_count = runtime->Debug()->AllBreakpoints().size();
  const std::size_t console_count = snap.console_entries.size();
  const std::size_t cur_desktop_tab = desktop_tab;
  const std::size_t cur_narrow_tab = narrow_tab;
  const bool viewing_console =
      (!narrow_layout && cur_desktop_tab == static_cast<std::size_t>(DebugPanelTab::Console)) ||
      (narrow_layout && cur_narrow_tab == 3);

  Lifecycle(
      [seen_console_count, viewing_console, console_count] {
        const std::size_t seen = seen_console_count;
        if (viewing_console || console_count < seen) {
          if (seen != console_count) {
            seen_console_count = console_count;
          }
        }
      },
      viewing_console,
      console_count
  );

  // Automatically bring the Debugger (Frames + Variables) tab forward on transition into Paused.
  Lifecycle(
      [prev_status, desktop_tab, narrow_tab, status = snap.status] {
        const DebugSessionStatus was = prev_status;
        if (was != status) {
          prev_status = status;
          if (status == DebugSessionStatus::Paused && was != DebugSessionStatus::Paused) {
            desktop_tab = static_cast<std::size_t>(DebugPanelTab::Debugger);
            narrow_tab = 0;
          }
        }
      },
      snap.status
  );

  const bool has_unread_console = !viewing_console && (console_count > static_cast<std::size_t>(seen_console_count));

  namespace s = ::huxerui_ide::strings;
  View content;
  if (narrow_layout) {
    const std::size_t tab = narrow_tab;
    std::vector<View> seg_items;
    seg_items.push_back(DebugTabPill(
        UseIdeString(s::debug_tab_variables, "Variables"), std::nullopt, false, tab == 0, [narrow_tab] { narrow_tab = 0; }, "debug-narrow-vars"));
    seg_items.push_back(DebugTabPill(
        UseIdeString(s::debug_tab_callstack, "Call Stack"),
        snap.frames.empty() ? std::nullopt : std::optional<std::size_t>(snap.frames.size()),
        false,
        tab == 1,
        [narrow_tab] { narrow_tab = 1; },
        "debug-narrow-frames"
    ));
    seg_items.push_back(DebugTabPill(
        UseIdeString(s::debug_tab_console, "Console"),
        console_count > 0 ? std::optional<std::size_t>(console_count) : std::nullopt,
        has_unread_console && tab != 3,
        tab == 3,
        [narrow_tab, seen_console_count, console_count] {
          narrow_tab = 3;
          seen_console_count = console_count;
        },
        "debug-narrow-console"
    ));
    seg_items.push_back(DebugTabPill(
        UseIdeString(s::debug_tab_breakpoints, "Breakpoints"),
        bp_count > 0 ? std::optional<std::size_t>(bp_count) : std::nullopt,
        false,
        tab == 2,
        [narrow_tab] { narrow_tab = 2; },
        "debug-narrow-bps"
    ));

    View body_view;
    if (tab == 0) {
      body_view = VariablesPane(runtime, snap);
    } else if (tab == 1) {
      body_view = CallStackPane(runtime, snap);
    } else if (tab == 2) {
      body_view = BreakpointsPane(runtime, snap);
    } else {
      body_view = DebugConsolePane(runtime, snap);
    }

    content = Column {
      Row {
        DebugSegmentedTrack(std::move(seg_items), wb_style, theme),
        Spacer().With(Grow()),
      }.With(
          Padding(EdgeInsets::Symmetric(8.0F, 5.0F)),
          Background{pal.chrome_bg}
      ),
      Divider(),
      std::move(body_view),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
  } else {
    if (cur_desktop_tab == static_cast<std::size_t>(DebugPanelTab::Debugger)) {
      const float ratio = std::clamp(static_cast<float>(split_ratio), 0.18F, 0.72F);
      content = SplitLayout {
        Column { CallStackPane(runtime, snap) }
            .With(Frame{.min_width = 140.0F}, Grow(ratio), CrossAlign(CrossAxisAlignment::Stretch))
            .Key("debug-split-stack"),
        Column { VariablesPane(runtime, snap) }
            .With(Frame{.min_width = 160.0F}, Grow(1.0F - ratio), CrossAlign(CrossAxisAlignment::Stretch))
            .Key("debug-split-vars"),
      }
          .Orientation(Axis::Horizontal)
          .ShowSeparators(true)
          .OnChanged([split_ratio](const std::vector<SplitChange>& changes) {
            float w0 = -1.0F;
            float w1 = -1.0F;
            for (const auto& ch : changes) {
              const float proposed =
                  ch.grow.factor > 0.0F
                      ? ch.grow.factor
                      : (ch.frame.width.has_value() && *ch.frame.width > 0.0F ? *ch.frame.width : -1.0F);
              if (ch.index == 0U && proposed > 0.0F) {
                w0 = proposed;
              } else if (ch.index == 1U && proposed > 0.0F) {
                w1 = proposed;
              }
            }
            if (w0 > 0.0F && w1 > 0.0F) {
              split_ratio = std::clamp(w0 / (w0 + w1), 0.18F, 0.72F);
            }
          })
          .With(Grow());
    } else if (cur_desktop_tab == static_cast<std::size_t>(DebugPanelTab::Console)) {
      content = DebugConsolePane(runtime, snap);
    } else {
      content = BreakpointsPane(runtime, snap);
    }
  }

  return Column {
    DebugSessionToolbar(
        runtime,
        snap,
        narrow_layout,
        cur_desktop_tab,
        bp_count,
        has_unread_console,
        [desktop_tab, seen_console_count, console_count](std::size_t next_tab) {
          desktop_tab = next_tab;
          if (next_tab == static_cast<std::size_t>(DebugPanelTab::Console)) {
            seen_console_count = console_count;
          }
        }
    ),
    Divider(),
    std::move(content),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), Background{pal.editor_bg}).Key("ide-debug-panel");
}

} // namespace huxerui::ide::ui
