#include "ui/internal_ui.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include <huxerui/huxerui.h>
#include <huxerui/ide/process.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace huxerui::ide::ui {
namespace {

enum class TestFilterMode {
  All,
  Failed,
  Passed,
};

struct TestTreeNode final {
  TestNodeState state;
  std::vector<std::shared_ptr<TestTreeNode>> children;
};

std::string FormatTestDuration(std::int64_t duration_ms) {
  if (duration_ms <= 0) {
    return {};
  }
  if (duration_ms < 1000) {
    return std::to_string(duration_ms) + "ms";
  }
  char buf[32];
  const double sec = static_cast<double>(duration_ms) / 1000.0;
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

bool MatchesTestFilter(sdk::TestStatus status, TestFilterMode mode) {
  switch (mode) {
    case TestFilterMode::All:
      return true;
    case TestFilterMode::Failed:
      return status == sdk::TestStatus::Failed || status == sdk::TestStatus::Errored;
    case TestFilterMode::Passed:
      return status == sdk::TestStatus::Passed;
  }
  return true;
}

std::shared_ptr<TestTreeNode> FilterSubtree(const std::shared_ptr<TestTreeNode>& node, TestFilterMode mode) {
  if (!node) {
    return nullptr;
  }
  if (mode == TestFilterMode::All) {
    return node;
  }
  if (node->state.item.kind == sdk::TestNodeKind::Case) {
    return MatchesTestFilter(node->state.status, mode) ? node : nullptr;
  }
  std::vector<std::shared_ptr<TestTreeNode>> kept;
  for (const auto& ch : node->children) {
    if (auto filtered = FilterSubtree(ch, mode)) {
      kept.push_back(std::move(filtered));
    }
  }
  if (kept.empty()) {
    return nullptr;
  }
  auto copy = std::make_shared<TestTreeNode>();
  copy->state = node->state;
  copy->children = std::move(kept);
  return copy;
}

std::vector<std::shared_ptr<TestTreeNode>> BuildTestTree(const std::vector<TestNodeState>& nodes,
    TestFilterMode mode) {
  std::unordered_map<std::string, std::shared_ptr<TestTreeNode>> map;
  map.reserve(nodes.size());
  std::vector<std::shared_ptr<TestTreeNode>> ordered;
  ordered.reserve(nodes.size());

  for (const auto& st : nodes) {
    auto n = std::make_shared<TestTreeNode>();
    n->state = st;
    map[st.key] = n;
    ordered.push_back(n);
  }

  std::vector<std::shared_ptr<TestTreeNode>> roots;
  for (const auto& n : ordered) {
    if (!n->state.parent_key.empty()) {
      if (const auto pit = map.find(n->state.parent_key); pit != map.end() && pit->second != n) {
        pit->second->children.push_back(n);
        continue;
      }
    }
    roots.push_back(n);
  }

  if (mode == TestFilterMode::All) {
    return roots;
  }
  std::vector<std::shared_ptr<TestTreeNode>> filtered_roots;
  for (const auto& root : roots) {
    if (auto f = FilterSubtree(root, mode)) {
      filtered_roots.push_back(std::move(f));
    }
  }
  return filtered_roots;
}

std::vector<std::string> SplitOutputLines(std::string_view text) {
  std::vector<std::string> lines;
  std::size_t pos = 0;
  while (pos < text.size()) {
    const std::size_t nl = text.find('\n', pos);
    std::string_view line = nl == std::string_view::npos ? text.substr(pos) : text.substr(pos, nl - pos);
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }
    lines.emplace_back(line);
    if (nl == std::string_view::npos) {
      break;
    }
    pos = nl + 1U;
  }
  return lines;
}

[[huxerui::composable]]
View TestToolbarIconButton(std::string icon_id, std::string tooltip, bool enabled, std::optional<Color> custom_tint,
    std::function<void()> on_click) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto icon = ResolveIdeIcon(icon_id, 13.5F);
  const bool is_hover = enabled && static_cast<bool>(hovered);

  const Color base_fg = custom_tint.value_or(theme.colors.on_surface_variant);
  const Color fg = enabled ? (is_hover ? theme.colors.on_surface : base_fg) : WithAlpha(pal.muted_text, 0.42F);
  const Color bg = is_hover ? pal.hover_bg : Color::Transparent();

  if (!enabled) {
    return Row {
      icon ? View(Image(*icon).Tint(fg).With(Frame{.width = 13.5F, .height = 13.5F})) : View{},
    }.With(
        Frame{.width = 24.0F, .height = 22.0F},
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center),
        Background{bg},
        CornerRadius(5.0F),
        Tooltip(std::move(tooltip))
    );
  }

  return Row {
    icon ? View(Image(*icon).Tint(fg).With(Frame{.width = 13.5F, .height = 13.5F})) : View{},
  }.With(
      Frame{.width = 24.0F, .height = 22.0F},
      MainAlign(MainAxisAlignment::Center),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      CornerRadius(5.0F),
      Indication{},
      PointerCursor(PointerCursorKind::Hand),
      Tooltip(std::move(tooltip))
  )
      .OnClick(std::move(on_click))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

[[huxerui::composable]]
View TestFilterPill(std::string label, bool active, std::optional<Color> accent, std::function<void()> on_click) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_hover = static_cast<bool>(hovered);

  const Color active_fg = accent.value_or(theme.colors.primary);
  const Color bg = active ? WithAlpha(active_fg, dark ? 0.22F : 0.14F)
                          : (is_hover ? pal.hover_bg : Color::Transparent());
  const Color fg = active ? active_fg : theme.colors.on_surface_variant;
  const Color border = active ? WithAlpha(active_fg, 0.35F) : Color::Transparent();

  return Row {
    Text(std::move(label))
        .Style(TextStyle{
            .font = Font::System(11.0F).WithWeight(active ? FontWeight::SemiBold : FontWeight::Medium),
            .foreground = fg,
        })
        .LineLimit(1),
  }.With(
      Frame{.height = 20.0F},
      Padding(EdgeInsets::Symmetric(7.0F, 0.0F)),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      Border(border, 1.0F),
      CornerRadius(5.0F),
      Indication{},
      PointerCursor(PointerCursorKind::Hand)
  )
      .OnClick(std::move(on_click))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

[[huxerui::composable]]
View TestInlineActionIcon(std::string icon_id, std::string tooltip, Color tint, std::function<void()> on_click) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto icon = ResolveIdeIcon(icon_id, 11.5F);
  const bool is_hover = static_cast<bool>(hovered);

  return Row {
    icon ? View(Image(*icon).Tint(is_hover ? tint : WithAlpha(tint, 0.72F)).With(Frame{.width = 11.5F, .height = 11.5F}))
         : View{},
  }.With(
      Frame{.width = 18.0F, .height = 18.0F},
      MainAlign(MainAxisAlignment::Center),
      CrossAlign(CrossAxisAlignment::Center),
      Background{is_hover ? pal.hover_bg : Color::Transparent()},
      CornerRadius(4.0F),
      Indication{},
      PointerCursor(PointerCursorKind::Hand),
      Tooltip(std::move(tooltip))
  )
      .OnClick(std::move(on_click))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

[[huxerui::composable]]
View TestStatusGlyph(sdk::TestStatus status) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);

  const char* icon_id = nullptr;
  Color tint = pal.muted_text;
  switch (status) {
    case sdk::TestStatus::Passed:
      icon_id = "circle_check";
      tint = pal.git_added;
      break;
    case sdk::TestStatus::Failed:
    case sdk::TestStatus::Errored:
      icon_id = "circle_x";
      tint = pal.git_deleted;
      break;
    case sdk::TestStatus::Skipped:
      icon_id = "skip_forward";
      tint = pal.muted_text;
      break;
    case sdk::TestStatus::Running:
    case sdk::TestStatus::Queued:
      icon_id = "clock";
      tint = theme.colors.primary;
      break;
    case sdk::TestStatus::Unknown:
      break;
  }

  if (icon_id) {
    if (const auto icon = ResolveIdeIcon(icon_id, 13.0F)) {
      return Image(*icon).Tint(tint).With(Frame{.width = 13.0F, .height = 13.0F});
    }
  }
  return Row{}.With(
      Frame{.width = 7.0F, .height = 7.0F},
      Background{WithAlpha(pal.muted_text, 0.55F)},
      CornerRadius(3.5F)
  );
}

[[huxerui::composable]]
View TestTreeRow(std::shared_ptr<IdeRuntime> runtime, const std::shared_ptr<TestTreeNode>& node, bool busy) {
  namespace s = ::huxerui_ide::strings;
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto app_tasks = UseApplicationTaskScope();

  const TestNodeState& st = node->state;
  const bool is_suite = (st.item.kind == sdk::TestNodeKind::Suite);
  const std::string dur = FormatTestDuration(st.duration_ms);
  const std::string node_key = st.key;

  return Row {
    Row {
      TestStatusGlyph(st.status),
    }.With(
        Frame{.width = 15.0F, .height = 15.0F},
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center)
    ),
    Text(st.item.label)
        .Style(TextStyle{
            .font = Font::System(12.0F).WithWeight(is_suite ? FontWeight::SemiBold : FontWeight::Regular),
            .foreground = theme.colors.on_surface,
        })
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Grow()),
    !dur.empty()
        ? View(Text(dur)
                   .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                   .LineLimit(1))
        : View{},
    !busy
        ? View(TestInlineActionIcon(
                   "play",
                   UseIdeString(s::testing_run_item, "Run Test"),
                   pal.git_added,
                   [runtime, app_tasks, node_key] {
                     app_tasks.Launch([runtime, node_key]() -> Task<void> {
                       if (runtime && runtime->Testing()) {
                         (void)co_await runtime->Testing()->RunTestsAsync({node_key});
                       }
                     });
                   }
               )
                   .Key("test-run-" + node_key))
        : View{},
    (!busy && st.item.can_debug)
        ? View(TestInlineActionIcon(
                   "bug",
                   UseIdeString(s::testing_debug_item, "Debug Test"),
                   theme.colors.primary,
                   [runtime, app_tasks, node_key] {
                     app_tasks.Launch([runtime, node_key]() -> Task<void> {
                       if (runtime && runtime->Testing()) {
                         auto res = co_await runtime->Testing()->DebugTestAsync(node_key);
                         if (!res.Succeeded()) {
                           runtime->Workbench()->SetStatusMessage(res.Error().message, true);
                         }
                       }
                     });
                   }
               )
                   .Key("test-debug-" + node_key))
        : View{},
  }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Center));
}

[[huxerui::composable]]
View TestOutputLineRow(std::shared_ptr<IdeRuntime> runtime, BuildLogLine line, TextBlockId block_id,
    std::string block_text, std::shared_ptr<const LineListSelectionSource> selection_source, bool soft_wrap) {
  namespace s = ::huxerui_ide::strings;
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto tasks = UseTaskScope();
  const auto menu = UseMenu();
  const auto clipboard = TryUseClipboard();

  Color fg = theme.colors.on_surface_variant;
  Color bg = Color::Transparent();
  switch (line.severity) {
    case BuildLogSeverity::Error:
      fg = pal.git_deleted;
      bg = WithAlpha(pal.git_deleted, dark ? 0.095F : 0.06F);
      break;
    case BuildLogSeverity::Warning:
      fg = pal.git_warning;
      break;
    case BuildLogSeverity::Command:
      fg = theme.colors.primary;
      break;
    case BuildLogSeverity::Info:
      break;
  }

  const bool clickable = line.link.has_value();
  if (clickable && static_cast<bool>(hovered)) {
    bg = pal.hover_bg;
  }

  Text line_view = Text(block_text)
                       .Style(TextStyle{
                           .font = Font::Monospace(11.0F),
                           .foreground = fg,
                           .decoration = (clickable && static_cast<bool>(hovered)) ? TextDecoration::Underline
                                                                                   : TextDecoration::None,
                       })
                       .SelectionBlock(block_id);
  if (!soft_wrap) {
    line_view = std::move(line_view).LineLimit(1).Overflow(TextOverflow::Ellipsis);
  }

  View link_badge;
  if (clickable) {
    const BuildDiagnosticLink target = *line.link;
    link_badge = Text(target.display_location)
                     .Style(TextStyle{.font = Font::Monospace(10.0F), .foreground = theme.colors.primary})
                     .LineLimit(1)
                     .With(
                         Padding(EdgeInsets::Symmetric(5.0F, 0.5F)),
                         Background{pal.hover_bg},
                         CornerRadius(4.0F),
                         PointerCursor(PointerCursorKind::Hand),
                         Tooltip("Open " + target.display_location)
                     )
                     .OnClick([runtime, tasks, target] {
                       tasks.Launch([runtime, target]() -> Task<void> {
                         (void)co_await runtime->OpenFileAtPositionAsync(
                             target.uri, TextPosition{target.line, target.column});
                       });
                     });
  }

  View row = Row {
    std::move(line_view).With(Grow()),
    std::move(link_badge),
  }.With(
      soft_wrap ? Frame{.min_height = 18.0F} : Frame{.height = 18.0F},
      Padding(EdgeInsets::Symmetric(8.0F, soft_wrap ? 1.5F : 0.0F)),
      Spacing(6.0F),
      CrossAlign(soft_wrap ? CrossAxisAlignment::Start : CrossAxisAlignment::Center),
      Background{bg}
  ).On<ViewEvents::ContextMenuRequested>([runtime, tasks, menu, clipboard, block_text, selection_source,
                                          link = line.link](Point pt) {
    std::vector<MenuEntry> entries;
    if (link.has_value()) {
      const BuildDiagnosticLink target = *link;
      entries.push_back(MakeIdeMenuItem("external_link", "Open " + target.display_location, [runtime, tasks, target] {
        tasks.Launch([runtime, target]() -> Task<void> {
          (void)co_await runtime->OpenFileAtPositionAsync(target.uri, TextPosition{target.line, target.column});
        });
      }));
      entries.push_back(MenuSection{});
    }
    entries.push_back(MakeIdeMenuItem("copy", GetIdeString(runtime.get(), s::log_copy_line, "Copy Line"),
                                      [runtime, clipboard, block_text] {
                                        CopyTextWithFeedback(runtime, clipboard, block_text, "line");
                                      }));
    if (selection_source && selection_source->Count() > 0U) {
      entries.push_back(MakeIdeMenuItem("copy", GetIdeString(runtime.get(), s::log_copy_all, "Copy All Output"),
                                        [runtime, clipboard, selection_source] {
                                          CopyTextWithFeedback(runtime, clipboard, selection_source->JoinAllText(),
                                                               "test output");
                                        }));
    }
    menu.ShowAt(pt, std::move(entries));
  });

  if (!soft_wrap && !block_text.empty()) {
    row = std::move(row).With(Tooltip(block_text));
  }

  if (clickable) {
    row = std::move(row).On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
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
View TestingPanelView(std::shared_ptr<IdeRuntime> runtime) {
  namespace s = ::huxerui_ide::strings;
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto tasks = UseTaskScope();
  const auto app_tasks = UseApplicationTaskScope();
  const auto clipboard = TryUseClipboard();

  const WorkspaceSnapshot ws = runtime->Workspace()->ObservableSnapshot();
  const TestManagerSnapshot snap = runtime->Testing() ? runtime->Testing()->ObservableSnapshot().Get()
                                                      : TestManagerSnapshot{};

  auto filter_mode = UseState(TestFilterMode::All);
  auto selected_key = UseState(std::string{});
  auto output_dismissed = UseState(false);
  auto output_height = UseState(200.0F);
  auto output_wrap = UseState(false);
  auto tree_rev = UseState<std::uint64_t>(0);
  const auto collapsed_keys = UseState(std::make_shared<std::set<std::string, std::less<>>>()).Get();
  (void)static_cast<std::uint64_t>(tree_rev);

  const TestFilterMode active_filter = filter_mode;
  const std::string cur_selected = selected_key;
  const bool has_workspace = !ws.active_folder_uri.empty();
  const bool busy = snap.running || snap.discovering;

  const auto roots = BuildTestTree(snap.nodes, active_filter);

  const TestNodeState* selected_node = nullptr;
  for (const auto& n : snap.nodes) {
    if (n.key == cur_selected) {
      selected_node = &n;
      break;
    }
  }

  std::string summary_text;
  if (snap.discovering) {
    summary_text = UseIdeString(s::testing_discovering, "Discovering tests...");
  } else if (snap.running) {
    summary_text = UseIdeString(s::testing_running, "Running tests...");
  } else if (snap.total_cases > 0) {
    if (snap.passed_count > 0 || snap.failed_count > 0 || snap.skipped_count > 0) {
      summary_text = std::to_string(snap.passed_count) + " passed";
      if (snap.failed_count > 0) {
        summary_text += " · " + std::to_string(snap.failed_count) + " failed";
      }
      if (snap.skipped_count > 0) {
        summary_text += " · " + std::to_string(snap.skipped_count) + " skipped";
      }
      if (const std::string d = FormatTestDuration(snap.total_duration_ms); !d.empty()) {
        summary_text += " · " + d;
      }
    } else {
      summary_text = std::to_string(snap.total_cases) + (snap.total_cases == 1U ? " test" : " tests");
    }
  } else {
    summary_text = snap.status_message;
  }

  const std::string failed_label = UseIdeString(s::testing_filter_failed, "Failed") +
                                   (snap.failed_count > 0 ? (" (" + std::to_string(snap.failed_count) + ")") : "");
  const std::string passed_label = UseIdeString(s::testing_filter_passed, "Passed") +
                                   (snap.passed_count > 0 ? (" (" + std::to_string(snap.passed_count) + ")") : "");

  View tree_section;
  if (!has_workspace) {
    tree_section = Column {
      Spacer(),
      Text(UseIdeString(s::testing_empty_no_workspace, "Open a workspace folder to discover and run tests."))
          .Align(TextAlign::Center)
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = pal.muted_text}),
      Spacer(),
    }.With(Grow(), Padding(16.0F), CrossAlign(CrossAxisAlignment::Center));
  } else if (snap.nodes.empty()) {
    tree_section = Column {
      Spacer(),
      Text(snap.discovering
               ? UseIdeString(s::testing_discovering, "Discovering tests...")
               : UseIdeString(s::testing_empty_no_tests,
                              "No tests discovered yet. Build/sync your project or click Refresh."))
          .Align(TextAlign::Center)
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = pal.muted_text}),
      Spacer(),
    }.With(Grow(), Padding(16.0F), CrossAlign(CrossAxisAlignment::Center));
  } else if (roots.empty()) {
    tree_section = Column {
      Spacer(),
      Text(UseIdeString(s::testing_empty_filter, "No tests match the current filter."))
          .Align(TextAlign::Center)
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = pal.muted_text}),
      Spacer(),
    }.With(Grow(), Padding(16.0F), CrossAlign(CrossAxisAlignment::Center));
  } else {
    tree_section = TreeView(
                       roots,
                       [runtime, busy](const std::shared_ptr<TestTreeNode>& node) -> View {
                         return TestTreeRow(runtime, node, busy).Key("test-row-" + node->state.key);
                       },
                       [collapsed_keys, cur_selected](const std::shared_ptr<TestTreeNode>& node) {
                         const bool can_expand = !node->children.empty();
                         return TreeItemInfo{
                             .label = node->state.item.label,
                             .expandable = can_expand,
                             .expanded = can_expand && !collapsed_keys->contains(node->state.key),
                             .selected = (cur_selected == node->state.key),
                         };
                       }
                   )
                       .Children([](const std::shared_ptr<TestTreeNode>& node) { return node->children; })
                       .OnExpandedChanged([collapsed_keys, tree_rev](
                           const std::shared_ptr<TestTreeNode>& node, bool expanded) {
                         if (!node) {
                           return;
                         }
                         if (expanded) {
                           collapsed_keys->erase(node->state.key);
                         } else {
                           collapsed_keys->insert(node->state.key);
                         }
                         tree_rev = static_cast<std::uint64_t>(tree_rev) + 1U;
                       })
                       .OnSelectionChanged([selected_key, output_dismissed](
                           const std::shared_ptr<TestTreeNode>& node, bool selected) {
                         if (!node || !selected) {
                           return;
                         }
                         selected_key = node->state.key;
                         output_dismissed = false;
                       })
                       .OnActivated([runtime, tasks](const std::shared_ptr<TestTreeNode>& node) {
                         if (!node) {
                           return;
                         }
                         if (!node->state.item.source_uri.empty()) {
                           const std::string uri = node->state.item.source_uri;
                           const TextPosition pos{node->state.item.source_line, 0};
                           tasks.Launch([runtime, uri, pos]() -> Task<void> {
                             (void)co_await runtime->OpenFileAtPositionAsync(uri, pos);
                           });
                         } else if (node->state.failure_location.has_value()) {
                           const sdk::Location loc = *node->state.failure_location;
                           tasks.Launch([runtime, loc]() -> Task<void> {
                             (void)co_await runtime->OpenFileAtPositionAsync(loc.uri, loc.range.start);
                           });
                         }
                       })
                       .ShowFocusIndicator(false)
                       .ShowIndentGuides(true)
                       .ExpandOnSingleClick(false)
                       .Label(UseIdeString(s::testing_tree_label, "Test Explorer"))
                       .With(Grow())
                       .Key("test-tree");
  }

  View output_pane;
  const bool has_selected_output = selected_node && !static_cast<bool>(output_dismissed) &&
                                   (!selected_node->output.empty() || !selected_node->message.empty() ||
                                    selected_node->failure_location.has_value());
  if (has_selected_output) {
    const std::string base_dir = UriToLocalPath(ws.active_folder_uri).value_or(std::string{});
    const std::string raw_text = !selected_node->output.empty() ? selected_node->output : selected_node->message;
    const auto raw_lines = SplitOutputLines(raw_text);
    const bool treat_as_err = (selected_node->status == sdk::TestStatus::Failed ||
                               selected_node->status == sdk::TestStatus::Errored);
    const bool wrap_on = static_cast<bool>(output_wrap);

    auto parsed_lines = std::make_shared<std::vector<BuildLogLine>>();
    parsed_lines->reserve(raw_lines.size());
    std::vector<LineListSelectionSource::Entry> sel_entries;
    sel_entries.reserve(raw_lines.size());
    for (std::size_t i = 0; i < raw_lines.size(); ++i) {
      BuildLogLine parsed = ParseBuildLogLine(raw_lines[i], treat_as_err, base_dir);
      sel_entries.push_back(LineListSelectionSource::Entry{
          .id = static_cast<TextBlockId>(i + 1U),
          .text = parsed.text,
      });
      parsed_lines->push_back(std::move(parsed));
    }
    auto sel_source = std::make_shared<LineListSelectionSource>(std::move(sel_entries));

    View jump_failure_btn;
    if (selected_node->failure_location.has_value()) {
      const sdk::Location loc = *selected_node->failure_location;
      jump_failure_btn = TestToolbarIconButton(
                             "external_link",
                             UseIdeString(s::testing_jump_failure, "Jump to Failure Location"),
                             true,
                             pal.git_deleted,
                             [runtime, tasks, loc] {
                               tasks.Launch([runtime, loc]() -> Task<void> {
                                 (void)co_await runtime->OpenFileAtPositionAsync(loc.uri, loc.range.start);
                               });
                             }
                         )
                             .Key("test-output-jump");
    }

    View output_list =
        wrap_on
            ? View(SelectionArea(
                       VirtualList(parsed_lines->size(),
                                   [runtime, parsed_lines, sel_source](std::size_t i) -> View {
                                     return TestOutputLineRow(runtime, (*parsed_lines)[i], sel_source->IdAt(i),
                                                              sel_source->TextAt(i), sel_source, true)
                                         .Key("test-out-line-" + std::to_string(i));
                                   })
                           .EstimatedItemExtent(20.0F)
                           .With(Grow(), ScrollBar())
                   )
                       .Source(sel_source)
                       .With(Grow()))
            : View(SelectionArea(
                       VirtualList(parsed_lines->size(),
                                   [runtime, parsed_lines, sel_source](std::size_t i) -> View {
                                     return TestOutputLineRow(runtime, (*parsed_lines)[i], sel_source->IdAt(i),
                                                              sel_source->TextAt(i), sel_source, false)
                                         .Key("test-out-line-" + std::to_string(i));
                                   })
                           .ItemExtent(18.0F)
                           .With(Grow(), ScrollBar())
                   )
                       .Source(sel_source)
                       .With(Grow()));

    const float pane_h = std::clamp(static_cast<float>(output_height), 88.0F, 560.0F);
    output_pane = Column {
      Row {
        Text(UseIdeString(s::testing_output_title, "Test Output") + " · " + selected_node->item.label)
            .Style(TextStyle{.font = Font::System(11.0F).WithWeight(FontWeight::SemiBold),
                             .foreground = theme.colors.on_surface_variant})
            .LineLimit(1)
            .Overflow(TextOverflow::Ellipsis)
            .With(Grow()),
        IdeIconToggle(
            "wrap",
            wrap_on,
            UseIdeString(s::log_wrap_lines, "Toggle Soft Wrap"),
            [output_wrap] { output_wrap = !static_cast<bool>(output_wrap); },
            12.5F
        ).Key("test-output-wrap"),
        TestToolbarIconButton(
            "copy",
            UseIdeString(s::testing_copy_output, "Copy Test Output"),
            sel_source->Count() > 0U,
            std::nullopt,
            [runtime, clipboard, sel_source] {
              CopyTextWithFeedback(runtime, clipboard, sel_source->JoinAllText(), "test output");
            }
        ).Key("test-output-copy"),
        std::move(jump_failure_btn),
        TestToolbarIconButton(
            "close",
            UseIdeString(s::testing_close_output, "Close Output"),
            true,
            std::nullopt,
            [output_dismissed] { output_dismissed = true; }
        )
            .Key("test-output-close"),
      }.With(
          Frame{.height = 26.0F},
          Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
          Spacing(4.0F),
          CrossAlign(CrossAxisAlignment::Center),
          Background{pal.chrome_bg}
      ),
      Divider(),
      std::move(output_list),
    }.With(
        Frame{.height = pane_h, .min_height = 88.0F, .max_height = 560.0F},
        CrossAlign(CrossAxisAlignment::Stretch),
        Background{pal.editor_bg}
    ).Key("test-output-pane");
  }

  View body_region = has_selected_output
                         ? View(SplitLayout {
                                    Column {
                                      std::move(tree_section),
                                    }
                                        .With(Frame{.min_height = 88.0F}, Grow(),
                                              CrossAlign(CrossAxisAlignment::Stretch))
                                        .Key("test-split-tree"),
                                    std::move(output_pane),
                                }
                                    .Orientation(Axis::Vertical)
                                    .ShowSeparators(true)
                                    .OnChanged([output_height](const std::vector<SplitChange>& changes) {
                                      for (const auto& ch : changes) {
                                        if (ch.index == 1U && ch.frame.height.has_value()) {
                                          output_height = std::clamp(*ch.frame.height, 88.0F, 560.0F);
                                        }
                                      }
                                    })
                                    .With(Grow())
                                    .Key("test-split-layout"))
                         : std::move(tree_section);

  return Column {
    Row {
      TestToolbarIconButton(
          "play",
          UseIdeString(s::testing_run_all, "Run All Tests"),
          !busy && snap.total_cases > 0,
          pal.git_added,
          [runtime, app_tasks] {
            app_tasks.Launch([runtime]() -> Task<void> {
              if (runtime && runtime->Testing()) {
                (void)co_await runtime->Testing()->RunAllAsync();
              }
            });
          }
      )
          .Key("test-run-all"),
      TestToolbarIconButton(
          "rotate_ccw",
          UseIdeString(s::testing_rerun_failed, "Rerun Failed Tests"),
          !busy && snap.failed_count > 0,
          pal.git_warning,
          [runtime, app_tasks] {
            app_tasks.Launch([runtime]() -> Task<void> {
              if (runtime && runtime->Testing()) {
                (void)co_await runtime->Testing()->RerunFailedAsync();
              }
            });
          }
      )
          .Key("test-rerun-failed"),
      snap.running
          ? View(TestToolbarIconButton(
                     "stop",
                     UseIdeString(s::testing_stop, "Stop Test Run"),
                     true,
                     pal.git_deleted,
                     [runtime] {
                       if (runtime && runtime->Testing()) {
                         runtime->Testing()->StopActiveRun();
                       }
                     }
                 )
                     .Key("test-stop"))
          : View{},
      TestToolbarIconButton(
          "refresh",
          UseIdeString(s::testing_refresh, "Refresh Tests"),
          has_workspace && !busy,
          std::nullopt,
          [runtime, app_tasks] {
            app_tasks.Launch([runtime]() -> Task<void> {
              if (runtime && runtime->Testing()) {
                (void)co_await runtime->Testing()->DiscoverAllAsync();
              }
            });
          }
      )
          .Key("test-refresh"),
      TestToolbarIconButton(
          "eraser",
          UseIdeString(s::testing_clear, "Clear Test Results"),
          !snap.running && snap.total_cases > 0,
          std::nullopt,
          [runtime] {
            if (runtime && runtime->Testing()) {
              runtime->Testing()->ClearResults();
            }
          }
      )
          .Key("test-clear"),
      Spacer().With(Grow()),
      !summary_text.empty()
          ? View(Text(summary_text)
                     .Style(TextStyle{
                         .font = Font::Monospace(10.5F),
                         .foreground = snap.failed_count > 0 ? pal.git_deleted : pal.muted_text,
                     })
                     .LineLimit(1)
                     .Overflow(TextOverflow::Ellipsis)
                     .Key("test-summary-bar"))
          : View{},
    }.With(
        Frame{.height = 30.0F},
        Padding(EdgeInsets::Symmetric(6.0F, 0.0F)),
        Spacing(3.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg}
    ),
    Divider(),
    Row {
      TestFilterPill(
          UseIdeString(s::testing_filter_all, "All"),
          active_filter == TestFilterMode::All,
          std::nullopt,
          [filter_mode] { filter_mode = TestFilterMode::All; }
      )
          .Key("test-filter-all"),
      TestFilterPill(
          failed_label,
          active_filter == TestFilterMode::Failed,
          pal.git_deleted,
          [filter_mode] { filter_mode = TestFilterMode::Failed; }
      )
          .Key("test-filter-failed"),
      TestFilterPill(
          passed_label,
          active_filter == TestFilterMode::Passed,
          pal.git_added,
          [filter_mode] { filter_mode = TestFilterMode::Passed; }
      )
          .Key("test-filter-passed"),
      Spacer().With(Grow()),
    }.With(
        Frame{.height = 28.0F},
        Padding(EdgeInsets::Symmetric(6.0F, 0.0F)),
        Spacing(4.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.sidebar_bg}
    ),
    Divider(),
    std::move(body_region),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), Background{pal.sidebar_bg}).Key("ide-testing-panel");
}

} // namespace huxerui::ide::ui
