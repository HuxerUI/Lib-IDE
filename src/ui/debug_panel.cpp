#include "ui/internal_ui.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include <algorithm>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <huxerui/huxerui.h>

namespace huxerui::ide::ui {
namespace {

std::string FileNameFromUri(std::string_view uri) {
  const std::size_t slash = uri.find_last_of("/\\");
  return slash == std::string_view::npos ? std::string(uri) : std::string(uri.substr(slash + 1));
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
  int cursor = -1;
  std::size_t last_scrolled_count = 0;
};

std::shared_ptr<VariableTreeNode> BuildVariableSubtree(
    const DebugVariable& var,
    const std::string& parent_path,
    const std::map<std::int64_t, std::vector<DebugVariable>>& cache,
    int depth
) {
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
View SectionHeaderBar(std::string title, View trailing = View{}) {
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  return Row {
    Text(std::move(title))
        .Style(TextStyle{.font = Font::System(11.0F).WithWeight(FontWeight::SemiBold),
                         .foreground = pal.muted_text})
        .LineLimit(1)
        .With(Grow()),
    std::move(trailing),
  }.With(
      Frame{.height = 26.0F},
      Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
      Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{pal.chrome_bg}
  );
}

[[huxerui::composable]]
View DebugSessionToolbar(std::shared_ptr<IdeRuntime> runtime, const DebugServiceSnapshot& snap) {
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = UseIdePalette(theme);
  const auto tasks = UseTaskScope();
  const auto menu = UseMenu();
  const auto thread_anchor = UseViewHandle();

  const bool idle = (snap.status == DebugSessionStatus::Idle);
  const bool running = (snap.status == DebugSessionStatus::Running);
  const bool paused = (snap.status == DebugSessionStatus::Paused);
  const bool busy_start = (snap.status == DebugSessionStatus::Building || snap.status == DebugSessionStatus::Starting);
  const bool active = !idle;
  const bool can_start = runtime->Debug()->CanDebugActiveProject();

  const auto play_icon = ResolveIdeIcon("play", 13.0F);
  const auto pause_icon = ResolveIdeIcon("pause", 13.0F);
  const auto over_icon = ResolveIdeIcon("debug_step_over", 14.0F);
  const auto into_icon = ResolveIdeIcon("debug_step_into", 14.0F);
  const auto out_icon = ResolveIdeIcon("debug_step_out", 14.0F);
  const auto restart_icon = ResolveIdeIcon("refresh", 13.0F);
  const auto stop_icon = ResolveIdeIcon("stop", 12.0F);
  const auto chev_icon = ResolveIdeIcon("chevron_down", 11.0F);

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

  return Row {
    Row {
      Column {}.With(Frame{.width = 7.0F, .height = 7.0F}, Background{status_color}, CornerRadius(3.5F)),
      Text(snap.session_title.empty() ? status_text : (snap.session_title + " · " + status_text))
          .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::Medium),
                           .foreground = theme.colors.on_surface})
          .LineLimit(1)
          .Overflow(TextOverflow::Ellipsis),
    }.With(
        Padding(EdgeInsets::Symmetric(8.0F, 3.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{WithAlpha(status_color, dark ? 0.16F : 0.10F)},
        CornerRadius(5.0F)
    ),
    !running
        ? (play_icon
               ? View(IconButton(*play_icon, paused ? "Continue" : "Start Debugging")
                          .With(Enabled(paused || (idle && can_start)),
                                Foreground((paused || (idle && can_start)) ? pal.git_added : pal.muted_text),
                                Tooltip(paused ? "Continue (F5)" : "Start Debugging (F5)"))
                          .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.debug.start"); })
                          .Key("debug-panel-continue"))
               : View{})
        : (pause_icon
               ? View(IconButton(*pause_icon, "Pause")
                          .With(Foreground(pal.git_warning), Tooltip("Pause (F6)"))
                          .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.debug.pause"); })
                          .Key("debug-panel-pause"))
               : View{}),
    over_icon
        ? View(IconButton(*over_icon, "Step Over")
                   .With(Enabled(paused),
                         Foreground(paused ? theme.colors.primary : pal.muted_text),
                         Tooltip("Step Over (F10)"))
                   .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.debug.stepOver"); })
                   .Key("debug-panel-step-over"))
        : View{},
    into_icon
        ? View(IconButton(*into_icon, "Step Into")
                   .With(Enabled(paused),
                         Foreground(paused ? theme.colors.primary : pal.muted_text),
                         Tooltip("Step Into (F11)"))
                   .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.debug.stepInto"); })
                   .Key("debug-panel-step-into"))
        : View{},
    out_icon
        ? View(IconButton(*out_icon, "Step Out")
                   .With(Enabled(paused),
                         Foreground(paused ? theme.colors.primary : pal.muted_text),
                         Tooltip("Step Out (Shift+F11)"))
                   .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.debug.stepOut"); })
                   .Key("debug-panel-step-out"))
        : View{},
    restart_icon
        ? View(IconButton(*restart_icon, "Restart")
                   .With(Enabled(active && !busy_start),
                         Foreground((active && !busy_start) ? pal.git_added : pal.muted_text),
                         Tooltip("Restart Debugging"))
                   .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.debug.restart"); })
                   .Key("debug-panel-restart"))
        : View{},
    stop_icon
        ? View(IconButton(*stop_icon, "Stop")
                   .With(Enabled(active),
                         Foreground(active ? pal.git_deleted : pal.muted_text),
                         Tooltip("Stop Debugging (Shift+F5)"))
                   .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.debug.stop"); })
                   .Key("debug-panel-stop"))
        : View{},
    Spacer().With(Grow()),
    !snap.threads.empty()
        ? Row {
            Text(thread_label.empty() ? "Threads" : thread_label)
                .Style(TextStyle{.font = Font::System(11.0F), .foreground = theme.colors.on_surface_variant})
                .LineLimit(1)
                .Overflow(TextOverflow::Ellipsis),
            chev_icon ? View(Image(*chev_icon).Tint(pal.muted_text).With(Frame{.width = 11.0F, .height = 11.0F}))
                      : View{},
          }.With(
              thread_anchor,
              Frame{.height = 22.0F, .max_width = 180.0F},
              Padding(EdgeInsets::Symmetric(7.0F, 0.0F)),
              Spacing(4.0F),
              CrossAlign(CrossAxisAlignment::Center),
              Background{pal.hover_bg},
              CornerRadius(4.0F),
              PointerCursor(PointerCursorKind::Hand),
              Tooltip("Switch Active Thread")
          )
              .OnClick([runtime, tasks, menu, thread_anchor, threads = snap.threads, active_tid = snap.active_thread_id] {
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
              })
        : View{},
  }.With(
      Frame{.height = 34.0F},
      Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
      Spacing(4.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{pal.chrome_bg}
  );
}

[[huxerui::composable]]
View CallStackColumn(std::shared_ptr<IdeRuntime> runtime, const DebugServiceSnapshot& snap) {
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto tasks = UseTaskScope();

  std::vector<View> rows;
  if (snap.frames.empty()) {
    rows.push_back(
        Text(snap.status == DebugSessionStatus::Paused ? "No stack frames reported."
                                                     : "Pause execution to inspect call stack.")
            .Style(TextStyle{.font = Font::System(11.5F), .foreground = pal.muted_text})
            .With(Padding(EdgeInsets::All(10.0F)))
    );
  } else {
    rows.reserve(snap.frames.size());
    for (const auto& frame : snap.frames) {
      const bool active = (frame.id == snap.active_frame_id);
      const bool subtle = (frame.presentation_hint == "subtle");
      const std::string loc = frame.source_name.empty()
                                  ? frame.module_name
                                  : (frame.source_name + ":" + std::to_string(frame.line + 1U));
      const std::int64_t fid = frame.id;
      rows.push_back(
          Row {
            Text(frame.name)
                .Style(TextStyle{
                    .font = Font::Monospace(11.5F).WithWeight(active ? FontWeight::SemiBold : FontWeight::Regular),
                    .foreground = active ? theme.colors.primary
                                         : (subtle ? pal.muted_text : theme.colors.on_surface),
                })
                .LineLimit(1)
                .Overflow(TextOverflow::Ellipsis)
                .With(Grow()),
            !loc.empty()
                ? View(Text(loc)
                           .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                           .LineLimit(1))
                : View{},
          }.With(
              Frame{.height = 24.0F},
              Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
              Spacing(8.0F),
              CrossAlign(CrossAxisAlignment::Center),
              Background{active ? pal.active_bg : Color::Transparent()},
              PointerCursor(PointerCursorKind::Hand)
          )
              .Key("debug-frame-" + std::to_string(fid))
              .OnClick([runtime, tasks, fid] {
                tasks.Launch([runtime, fid]() -> Task<void> {
                  co_await runtime->Debug()->SelectFrameAsync(fid);
                });
              })
      );
    }
  }

  return Column {
    SectionHeaderBar("CALL STACK"),
    Divider(),
    ScrollView(Column(std::move(rows)).With(Spacing(1.0F), CrossAlign(CrossAxisAlignment::Stretch))).With(Grow()),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View BreakpointsColumn(std::shared_ptr<IdeRuntime> runtime, const DebugServiceSnapshot& snap) {
  (void)snap.breakpoints_revision;
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto tasks = UseTaskScope();
  const auto all_bps = runtime->Debug()->AllBreakpoints();

  auto editing_bp_id = UseState<std::uint64_t>(0);
  auto cond_val = UseState(TextEditingValue{});
  auto hit_val = UseState(TextEditingValue{});
  auto log_val = UseState(TextEditingValue{});

  const auto edit_icon = ResolveIdeIcon("pencil", 12.0F);
  const auto trash_icon = ResolveIdeIcon("trash", 12.0F);
  const auto check_icon = ResolveIdeIcon("check", 12.0F);
  const auto close_icon = ResolveIdeIcon("close", 12.0F);

  bool any_enabled = false;
  for (const auto& bp : all_bps) {
    if (bp.enabled) {
      any_enabled = true;
      break;
    }
  }

  View header_actions = Row {
    !all_bps.empty() && check_icon
        ? View(IconButton(*check_icon, any_enabled ? "Disable All Breakpoints" : "Enable All Breakpoints")
                   .With(Tooltip(any_enabled ? "Disable All Breakpoints" : "Enable All Breakpoints"))
                   .OnClick([runtime, any_enabled] { runtime->Debug()->SetAllBreakpointsEnabled(!any_enabled); }))
        : View{},
    !all_bps.empty() && trash_icon
        ? View(IconButton(*trash_icon, "Remove All Breakpoints")
                   .With(Tooltip("Remove All Breakpoints"))
                   .OnClick([runtime] { runtime->Debug()->ClearAllBreakpoints(); }))
        : View{},
  }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center));

  std::vector<View> rows;
  if (all_bps.empty()) {
    rows.push_back(
        Text("Click an editor gutter or press F9 to add a breakpoint.")
            .Style(TextStyle{.font = Font::System(11.5F), .foreground = pal.muted_text})
            .With(Padding(EdgeInsets::All(10.0F)))
    );
  } else {
    const std::uint64_t edit_id = editing_bp_id;
    for (const auto& bp : all_bps) {
      const std::uint64_t id = bp.id;
      const std::string fname = FileNameFromUri(bp.uri);
      const std::uint32_t disp_line = (bp.verified && bp.verified_line) ? *bp.verified_line : bp.line;
      std::string subtitle;
      if (!bp.log_message.empty()) {
        subtitle = "log: " + bp.log_message;
      } else if (!bp.condition.empty()) {
        subtitle = "if " + bp.condition;
      } else if (!bp.hit_condition.empty()) {
        subtitle = "hit " + bp.hit_condition;
      }

      const Color dot_color = !bp.enabled
                                  ? pal.muted_text
                                  : (!bp.log_message.empty() ? Color::Rgb(147, 51, 234) : Color::Rgb(229, 57, 53));

      rows.push_back(
          Row {
            Checkbox(bp.enabled)
                .OnChanged([runtime, id](bool checked) { (void)runtime->Debug()->SetBreakpointEnabled(id, checked); }),
            Column {}.With(Frame{.width = 7.0F, .height = 7.0F}, Background{dot_color}, CornerRadius(3.5F)),
            Row {
              Text(fname + ":" + std::to_string(disp_line + 1U))
                  .Style(TextStyle{.font = Font::Monospace(11.5F),
                                   .foreground = bp.enabled ? theme.colors.on_surface : pal.muted_text})
                  .LineLimit(1),
              !subtitle.empty()
                  ? View(Text(subtitle)
                             .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = theme.colors.primary})
                             .LineLimit(1)
                             .Overflow(TextOverflow::Ellipsis))
                  : View{},
            }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center), Grow(), PointerCursor(PointerCursorKind::Hand))
                .OnClick([runtime, tasks, uri = bp.uri, disp_line] {
                  tasks.Launch([runtime, uri, disp_line]() -> Task<void> {
                    (void)co_await runtime->OpenFileAtPositionAsync(uri, TextPosition{disp_line, 0});
                  });
                }),
            edit_icon
                ? View(IconButton(*edit_icon, "Edit Condition / Logpoint")
                           .With(Tooltip("Edit Condition / Logpoint"))
                           .OnClick([editing_bp_id, cond_val, hit_val, log_val, bp] {
                             editing_bp_id = bp.id;
                             cond_val = TextEditingValue{.text = bp.condition};
                             hit_val = TextEditingValue{.text = bp.hit_condition};
                             log_val = TextEditingValue{.text = bp.log_message};
                           }))
                : View{},
            close_icon
                ? View(IconButton(*close_icon, "Remove Breakpoint")
                           .With(Tooltip("Remove Breakpoint"))
                           .OnClick([runtime, editing_bp_id, id] {
                             if (static_cast<std::uint64_t>(editing_bp_id) == id) {
                               editing_bp_id = std::uint64_t{0};
                             }
                             (void)runtime->Debug()->RemoveBreakpoint(id);
                           }))
                : View{},
          }.With(
              Frame{.height = 26.0F},
              Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
              Spacing(6.0F),
              CrossAlign(CrossAxisAlignment::Center)
          ).Key("debug-bp-row-" + std::to_string(id))
      );

      if (edit_id == id) {
        rows.push_back(
            Column {
              TextField(cond_val)
                  .Placeholder("Condition (e.g. count > 10)")
                  .OnChanged([cond_val](const TextEditingValue& v) { cond_val = v; })
                  .With(Frame{.height = 24.0F}),
              TextField(hit_val)
                  .Placeholder("Hit count (e.g. 5)")
                  .OnChanged([hit_val](const TextEditingValue& v) { hit_val = v; })
                  .With(Frame{.height = 24.0F}),
              TextField(log_val)
                  .Placeholder("Logpoint message (optional)")
                  .OnChanged([log_val](const TextEditingValue& v) { log_val = v; })
                  .With(Frame{.height = 24.0F}),
              Row {
                Spacer().With(Grow()),
                Button("Cancel").OnClick([editing_bp_id] { editing_bp_id = std::uint64_t{0}; }),
                Button("Apply").OnClick([runtime, editing_bp_id, cond_val, hit_val, log_val, id] {
                  (void)runtime->Debug()->SetBreakpointCondition(id, cond_val->text, hit_val->text, log_val->text);
                  editing_bp_id = std::uint64_t{0};
                }),
              }.With(Spacing(6.0F)),
            }.With(
                Padding(EdgeInsets::Symmetric(10.0F, 6.0F)),
                Spacing(4.0F),
                CrossAlign(CrossAxisAlignment::Stretch),
                Background{pal.chrome_bg}
            ).Key("debug-bp-editor-" + std::to_string(id))
        );
      }
    }
  }

  return Column {
    SectionHeaderBar("BREAKPOINTS (" + std::to_string(all_bps.size()) + ")", std::move(header_actions)),
    Divider(),
    ScrollView(Column(std::move(rows)).With(Spacing(1.0F), CrossAlign(CrossAxisAlignment::Stretch))).With(Grow()),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View VariableTreeRow(std::shared_ptr<IdeRuntime> runtime, const std::shared_ptr<VariableTreeNode>& node) {
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto menu = UseMenu();
  const auto clipboard = TryUseClipboard();

  if (node->is_scope) {
    return Text(node->name)
        .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::SemiBold),
                         .foreground = theme.colors.on_surface})
        .LineLimit(1);
  }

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
  }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Center))
      .On<ViewEvents::ContextMenuRequested>([runtime, menu, clipboard, node](Point pt) {
        std::vector<MenuEntry> entries;
        entries.push_back(MakeIdeMenuItem("copy", "Copy Value", [runtime, clipboard, val = node->value] {
          CopyTextWithFeedback(runtime, clipboard, val, "variable value");
        }));
        entries.push_back(MakeIdeMenuItem("plus", "Add to Watch", [runtime, expr = node->evaluate_name] {
          (void)runtime->Debug()->AddWatch(expr);
          runtime->Workbench()->SetStatusMessage("Added '" + expr + "' to Watch", false);
        }));
        menu.ShowAt(pt, std::move(entries));
      });
}

[[huxerui::composable]]
View VariablesAndWatchColumn(std::shared_ptr<IdeRuntime> runtime, const DebugServiceSnapshot& snap) {
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto tasks = UseTaskScope();

  auto ui_state = UseState<std::shared_ptr<VariablesTreeController>>(nullptr);
  if (!ui_state.Get()) {
    ui_state = std::make_shared<VariablesTreeController>();
  }
  const auto vst = ui_state.Get();
  auto tree_rev = UseState<std::uint64_t>(0);
  (void)static_cast<std::uint64_t>(tree_rev);

  auto watch_input = UseState(TextEditingValue{});
  const auto plus_icon = ResolveIdeIcon("plus", 12.5F);
  const auto close_icon = ResolveIdeIcon("close", 12.0F);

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
                    .OnExpandedChanged([runtime, tasks, vst, tree_rev](
                                           const std::shared_ptr<VariableTreeNode>& node, bool expanded) {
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

  auto submit_watch = [runtime, watch_input] {
    const std::string expr = watch_input->text;
    if (!expr.empty()) {
      (void)runtime->Debug()->AddWatch(expr);
      watch_input = TextEditingValue{};
    }
  };

  std::vector<View> watch_rows;
  for (const auto& w : snap.watches) {
    const std::uint64_t wid = w.id;
    const bool has_err = !w.error.empty();
    const std::string rhs = w.evaluating ? "..." : (has_err ? w.error : (w.value.empty() ? "<not available>" : w.value));
    watch_rows.push_back(
        Row {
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
          close_icon
              ? View(IconButton(*close_icon, "Remove Watch")
                         .With(Tooltip("Remove Watch"))
                         .OnClick([runtime, wid] { (void)runtime->Debug()->RemoveWatch(wid); }))
              : View{},
        }.With(
            Frame{.height = 24.0F},
            Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
            Spacing(5.0F),
            CrossAlign(CrossAxisAlignment::Center)
        ).Key("debug-watch-" + std::to_string(wid))
    );
  }

  View watch_section = Column {
    SectionHeaderBar("WATCH (" + std::to_string(snap.watches.size()) + ")"),
    Divider(),
    Row {
      TextField(watch_input)
          .Placeholder("Add watch expression...")
          .OnChanged([watch_input](const TextEditingValue& v) { watch_input = v; })
          .OnSubmitted(submit_watch)
          .With(Frame{.height = 24.0F}, Grow()),
      plus_icon
          ? View(IconButton(*plus_icon, "Add Watch")
                     .With(Tooltip("Add Watch"))
                     .OnClick(submit_watch)
                     .Key("debug-watch-add-btn"))
          : View{},
    }.With(Padding(EdgeInsets::Symmetric(8.0F, 4.0F)), Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)),
    ScrollView(Column(std::move(watch_rows)).With(Spacing(1.0F), CrossAlign(CrossAxisAlignment::Stretch)))
        .With(Frame{.min_height = 44.0F, .max_height = 110.0F}),
  }.With(CrossAlign(CrossAxisAlignment::Stretch));

  return Column {
    SectionHeaderBar("VARIABLES"),
    Divider(),
    std::move(vars_body),
    Divider(),
    std::move(watch_section),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View DebugConsoleColumn(std::shared_ptr<IdeRuntime> runtime, const DebugServiceSnapshot& snap) {
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto tasks = UseTaskScope();

  auto input_val = UseState(TextEditingValue{});
  auto scroll_ctrl = UseScrollController();
  auto history = UseState<std::shared_ptr<DebugConsoleHistory>>(nullptr);
  if (!history.Get()) {
    history = std::make_shared<DebugConsoleHistory>();
  }
  const auto hist = history.Get();

  const std::size_t entry_count = snap.console_entries.size();
  Lifecycle(
      [scroll_ctrl, hist, entry_count] {
        if (entry_count > 0 && entry_count != hist->last_scrolled_count && scroll_ctrl.IsConnected()) {
          hist->last_scrolled_count = entry_count;
          (void)scroll_ctrl.ScrollToItem(entry_count - 1, ScrollAlignment::End);
        }
      },
      entry_count
  );

  const auto clear_icon = ResolveIdeIcon("eraser", 12.5F);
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
    hist->cursor = static_cast<int>(hist->entries.size());
    input_val = TextEditingValue{};
    tasks.Launch([runtime, expr]() -> Task<void> {
      co_await runtime->Debug()->SubmitConsoleExpressionAsync(expr);
    });
  };

  View log_view;
  if (snap.console_entries.empty()) {
    log_view = Column {
      Spacer(),
      Text("Debug output and expression evaluation appear here.")
          .Align(TextAlign::Center)
          .Style(TextStyle{.font = Font::System(11.5F), .foreground = pal.muted_text}),
      Spacer(),
    }.With(Grow(), Padding(10.0F), CrossAlign(CrossAxisAlignment::Center));
  } else {
    auto entries_copy = snap.console_entries;
    log_view = VirtualList(
                   entries_copy.size(),
                   [runtime, tasks, pal, theme, entries_copy](std::size_t idx) -> View {
                     const auto& entry = entries_copy[idx];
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
                     View row = Row {
                       Text(entry.text)
                           .Style(TextStyle{.font = Font::Monospace(11.5F).WithWeight(wt), .foreground = fg})
                           .LineLimit(1)
                           .Overflow(TextOverflow::Ellipsis)
                           .With(Grow()),
                       has_loc
                           ? View(Text(FileNameFromUri(entry.source_uri) + ":" + std::to_string(entry.line + 1U))
                                      .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                                      .LineLimit(1))
                           : View{},
                     }.With(
                         Frame{.height = 20.0F},
                         Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
                         Spacing(6.0F),
                         CrossAlign(CrossAxisAlignment::Center)
                     ).Key("dbg-con-" + std::to_string(entry.id));

                     if (has_loc) {
                       row = std::move(row)
                                 .With(PointerCursor(PointerCursorKind::Hand))
                                 .OnClick([runtime, tasks, uri = entry.source_uri, line = entry.line] {
                                   tasks.Launch([runtime, uri, line]() -> Task<void> {
                                     (void)co_await runtime->OpenFileAtPositionAsync(uri, TextPosition{line, 0});
                                   });
                                 });
                     }
                     return row;
                   }
               )
                   .Controller(scroll_ctrl)
                   .EstimatedItemExtent(20.0F)
                   .With(Grow())
                   .Key("debug-console-list");
  }

  return Column {
    SectionHeaderBar(
        "DEBUG CONSOLE",
        clear_icon ? View(IconButton(*clear_icon, "Clear Console")
                              .With(Tooltip("Clear Debug Console"))
                              .OnClick([runtime] { runtime->Debug()->ClearConsole(); })
                              .Key("debug-console-clear"))
                   : View{}
    ),
    Divider(),
    std::move(log_view),
    Divider(),
    Row {
      Text(">")
          .Style(TextStyle{.font = Font::Monospace(12.0F).WithWeight(FontWeight::Bold),
                           .foreground = can_eval ? theme.colors.primary : pal.muted_text}),
      TextField(input_val)
          .Placeholder(can_eval ? "Evaluate expression (Enter)..." : "Start debugging to evaluate expressions")
          .OnChanged([input_val](const TextEditingValue& v) { input_val = v; })
          .OnSubmitted(submit_repl)
          .With(Frame{.height = 24.0F}, Grow())
          .On<ViewEvents::KeyIntercept>([input_val, hist](const KeyEvent& ev) {
            if (ev.type != KeyEventType::Down || hist->entries.empty()) {
              return false;
            }
            if (ev.key == Key::ArrowUp) {
              if (hist->cursor <= 0) {
                hist->cursor = 0;
              } else {
                --hist->cursor;
              }
              input_val = TextEditingValue{.text = hist->entries[static_cast<std::size_t>(hist->cursor)]};
              return true;
            }
            if (ev.key == Key::ArrowDown) {
              if (hist->cursor + 1 < static_cast<int>(hist->entries.size())) {
                ++hist->cursor;
                input_val = TextEditingValue{.text = hist->entries[static_cast<std::size_t>(hist->cursor)]};
              } else {
                hist->cursor = static_cast<int>(hist->entries.size());
                input_val = TextEditingValue{};
              }
              return true;
            }
            return false;
          }),
    }.With(
        Frame{.height = 30.0F},
        Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg}
    ),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
}

} // namespace

[[huxerui::composable]]
View DebugPanelView(std::shared_ptr<IdeRuntime> runtime) {
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const DebugServiceSnapshot snap = runtime->Debug()->ObservableSnapshot();
  const auto vp = UseViewportClass();
  const PanelZone zone = runtime->Workbench()->EffectiveZone("ide.debug");
  const bool narrow_layout = (vp == ViewportClass::Compact || zone == PanelZone::Left || zone == PanelZone::Right);

  auto narrow_tab = UseState<std::size_t>(0);

  View content;
  if (narrow_layout) {
    const std::size_t tab = narrow_tab;
    auto seg_btn = [&](std::size_t idx, const char* label) -> View {
      const bool active = (tab == idx);
      return Row {
        Text(label)
            .Style(TextStyle{
                .font = Font::System(11.0F).WithWeight(active ? FontWeight::SemiBold : FontWeight::Regular),
                .foreground = active ? theme.colors.primary : theme.colors.on_surface_variant,
            })
            .LineLimit(1),
      }.With(
          Padding(EdgeInsets::Symmetric(8.0F, 3.0F)),
          Background{active ? pal.active_bg : Color::Transparent()},
          CornerRadius(4.0F),
          PointerCursor(PointerCursorKind::Hand)
      ).OnClick([narrow_tab, idx] { narrow_tab = idx; });
    };

    View body_view;
    if (tab == 0) {
      body_view = VariablesAndWatchColumn(runtime, snap);
    } else if (tab == 1) {
      body_view = CallStackColumn(runtime, snap);
    } else if (tab == 2) {
      body_view = BreakpointsColumn(runtime, snap);
    } else {
      body_view = DebugConsoleColumn(runtime, snap);
    }

    content = Column {
      Row {
        seg_btn(0, "Variables"),
        seg_btn(1, "Stack"),
        seg_btn(2, "Breakpoints"),
        seg_btn(3, "Console"),
      }.With(
          Padding(EdgeInsets::Symmetric(8.0F, 4.0F)),
          Spacing(4.0F),
          Background{pal.chrome_bg}
      ),
      Divider(),
      std::move(body_view),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
  } else {
    content = SplitLayout {
      SplitLayout {
        CallStackColumn(runtime, snap).With(Grow(0.55F)),
        BreakpointsColumn(runtime, snap).With(Grow(0.45F)),
      }
          .Orientation(Axis::Vertical)
          .ShowSeparators(true)
          .With(Grow(0.28F)),
      VariablesAndWatchColumn(runtime, snap).With(Grow(0.36F)),
      DebugConsoleColumn(runtime, snap).With(Grow(0.36F)),
    }
        .Orientation(Axis::Horizontal)
        .ShowSeparators(true)
        .With(Grow());
  }

  return Column {
    DebugSessionToolbar(runtime, snap),
    Divider(),
    std::move(content),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), Background{pal.editor_bg}).Key("ide-debug-panel");
}

} // namespace huxerui::ide::ui
