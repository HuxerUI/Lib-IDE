#include "ui/internal_ui.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include "core/runtime_internal.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <huxerui/huxerui.h>

namespace huxerui::ide::ui {
namespace {

struct SymbolBadgeStyle {
  const char* glyph;
  Color tint;
};

SymbolBadgeStyle BadgeForCallSymbolKind(std::uint32_t kind, const IdePalette& pal, const ThemeSpec& theme) {
  switch (kind) {
    case 2: // Module
    case 3: // Namespace
    case 4: // Package
      return {"N", pal.muted_text};
    case 5: // Class
      return {"C", theme.colors.primary};
    case 6: // Method
    case 9: // Constructor
      return {"m", pal.git_added};
    case 7: // Property
    case 8: // Field
      return {"f", pal.git_warning};
    case 10: // Enum
    case 22: // EnumMember
      return {"E", pal.git_warning};
    case 11: // Interface
      return {"I", theme.colors.primary};
    case 12: // Function
      return {"ƒ", pal.git_added};
    case 13: // Variable
    case 14: // Constant
      return {"v", theme.colors.on_surface_variant};
    case 23: // Struct
      return {"S", theme.colors.primary};
    default:
      return {"ƒ", pal.git_added};
  }
}

std::string BasenameFromUri(std::string_view uri) {
  const std::size_t slash = uri.find_last_of("/\\");
  if (slash != std::string_view::npos && slash + 1 < uri.size()) {
    return std::string(uri.substr(slash + 1));
  }
  return std::string(uri);
}

struct CallHierarchyNode final {
  std::string id;
  sdk::CallHierarchyItem item;
  std::string jump_uri;
  TextPosition jump_pos;
  std::size_t call_site_count = 0;
  bool is_root = false;
  bool loaded = false;
  bool loading = false;
  std::vector<std::shared_ptr<CallHierarchyNode>> children;
};

struct CallHierarchyController final {
  std::atomic<std::uint64_t> request_gen{0};
  std::vector<std::shared_ptr<CallHierarchyNode>> roots;
  std::set<std::string, std::less<>> expanded_ids;
  std::string selected_id;
};

[[huxerui::composable]]
View CallHierarchyDirectionButton(std::string icon_id, std::string label, bool active, std::string tooltip,
    std::function<void()> on_click) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto icon = ResolveIdeIcon(icon_id, 12.5F);
  const bool is_hover = static_cast<bool>(hovered);

  const Color bg = active ? WithAlpha(theme.colors.primary, dark ? 0.22F : 0.14F)
                          : (is_hover ? pal.hover_bg : Color::Transparent());
  const Color fg = active ? theme.colors.primary : theme.colors.on_surface_variant;
  const Color border = active ? WithAlpha(theme.colors.primary, 0.35F) : Color::Transparent();

  return Row {
    icon ? View(Image(*icon).Tint(fg).With(Frame{.width = 12.5F, .height = 12.5F})) : View{},
    Text(label)
        .Style(TextStyle{.font = Font::System(11.0F).WithWeight(active ? FontWeight::SemiBold : FontWeight::Medium),
                         .foreground = fg})
        .LineLimit(1),
  }.With(
      Frame{.height = 22.0F},
      Padding(EdgeInsets::Symmetric(7.0F, 0.0F)),
      Spacing(4.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      Border(border, 1.0F),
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
View CallHierarchyRow(std::shared_ptr<IdeRuntime> runtime, const std::shared_ptr<CallHierarchyNode>& node) {
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto menu = UseMenu();
  const auto clipboard = TryUseClipboard();
  const auto badge = BadgeForCallSymbolKind(node->item.kind, pal, theme);
  const std::string file_loc = BasenameFromUri(node->item.uri) + ":" +
                               std::to_string(node->jump_pos.line + 1U);
  const std::string rel_loc = RelativePathForUri(runtime, node->item.uri) + ":" +
                              std::to_string(node->jump_pos.line + 1U);
  const std::string full_tip =
      node->item.name + (node->item.detail.empty() ? "" : (" " + node->item.detail)) + " (" + rel_loc + ")";

  return Row {
    Row {
      Text(badge.glyph)
          .Style(TextStyle{.font = Font::Monospace(10.5F).WithWeight(FontWeight::SemiBold),
                           .foreground = badge.tint}),
    }.With(
        Frame{.width = 16.0F, .height = 16.0F},
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center),
        Background{WithAlpha(badge.tint, theme.brightness == ThemeBrightness::Dark ? 0.16F : 0.10F)},
        CornerRadius(4.0F)
    ),
    Text(node->item.name)
        .Style(TextStyle{
            .font = Font::System(12.0F).WithWeight(node->is_root ? FontWeight::SemiBold : FontWeight::Regular),
            .foreground = theme.colors.on_surface,
        })
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis),
    !node->item.detail.empty()
        ? View(Text(node->item.detail)
                   .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                   .LineLimit(1)
                   .Overflow(TextOverflow::Ellipsis)
                   .With(Grow()))
        : View(Spacer().With(Grow())),
    node->loading
        ? View(Text("…").Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text}))
        : View{},
    node->call_site_count > 1U
        ? View(Text("×" + std::to_string(node->call_site_count))
                   .Style(TextStyle{.font = Font::Monospace(10.0F).WithWeight(FontWeight::Medium),
                                    .foreground = theme.colors.primary})
                   .With(Padding(EdgeInsets::Symmetric(4.0F, 1.0F)),
                         Background{WithAlpha(theme.colors.primary, 0.12F)},
                         CornerRadius(4.0F)))
        : View{},
    Text(file_loc)
        .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
        .LineLimit(1),
  }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center), Tooltip(full_tip))
      .On<ViewEvents::ContextMenuRequested>([runtime, menu, clipboard, name = node->item.name, full_tip](Point pt) {
        namespace s = ::huxerui_ide::strings;
        std::vector<MenuEntry> entries;
        entries.push_back(MakeIdeMenuItem(
            "copy", GetIdeString(runtime.get(), s::outline_copy_symbol, "Copy Symbol Name"),
            [runtime, clipboard, name] { CopyTextWithFeedback(runtime, clipboard, name, "symbol name"); }));
        entries.push_back(MakeIdeMenuItem(
            "copy", GetIdeString(runtime.get(), s::call_hierarchy_copy_symbol, "Copy Symbol & Location"),
            [runtime, clipboard, full_tip] { CopyTextWithFeedback(runtime, clipboard, full_tip, "call hierarchy item"); }));
        menu.ShowAt(pt, std::move(entries));
      });
}

void LoadChildrenAsync(const std::shared_ptr<IdeRuntime>& runtime, const TaskScope& tasks,
    const std::shared_ptr<CallHierarchyController>& ctrl, const std::shared_ptr<CallHierarchyNode>& parent,
    detail::CallHierarchyDirection direction, std::uint64_t gen, State<std::uint64_t> tree_rev) {
  if (!runtime || !ctrl || !parent || parent->loaded || parent->loading) {
    return;
  }
  parent->loading = true;
  tree_rev = static_cast<std::uint64_t>(tree_rev) + 1U;
  const sdk::CallHierarchyItem anchor = parent->item;
  tasks.Launch([runtime, ctrl, parent, anchor, direction, gen, tree_rev]() -> Task<void> {
    std::vector<sdk::CallHierarchyCall> calls;
    if (direction == detail::CallHierarchyDirection::Incoming) {
      calls = co_await runtime->Languages()->IncomingCallsAsync(anchor);
    } else {
      calls = co_await runtime->Languages()->OutgoingCallsAsync(anchor);
    }
    if (ctrl->request_gen.load(std::memory_order_relaxed) != gen) {
      co_return;
    }
    parent->children.clear();
    parent->children.reserve(calls.size());
    for (std::size_t i = 0; i < calls.size(); ++i) {
      const auto& c = calls[i];
      auto child = std::make_shared<CallHierarchyNode>();
      child->id = parent->id + "/" + std::to_string(i) + ":" + c.item.name;
      child->item = c.item;
      child->call_site_count = c.from_ranges.size();
      if (direction == detail::CallHierarchyDirection::Incoming) {
        child->jump_uri = c.item.uri;
        child->jump_pos = !c.from_ranges.empty() ? c.from_ranges.front().start : c.item.selection_range.start;
      } else {
        child->jump_uri = !c.from_ranges.empty() ? parent->item.uri : c.item.uri;
        child->jump_pos = !c.from_ranges.empty() ? c.from_ranges.front().start : c.item.selection_range.start;
      }
      parent->children.push_back(std::move(child));
    }
    parent->loading = false;
    parent->loaded = true;
    tree_rev = static_cast<std::uint64_t>(tree_rev) + 1U;
  });
}

} // namespace

[[huxerui::composable]]
View CallHierarchyPanelView(std::shared_ptr<IdeRuntime> runtime) {
  namespace s = ::huxerui_ide::strings;
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto tasks = UseTaskScope();

  const auto session = detail::RuntimeInternal::ObservableCallHierarchy(*runtime).Get();
  auto refresh_epoch = UseState<std::uint64_t>(0);
  auto tree_rev = UseState<std::uint64_t>(0);
  const auto ctrl = UseState(std::make_shared<CallHierarchyController>()).Get();
  (void)static_cast<std::uint64_t>(tree_rev);

  const std::uint64_t cur_refresh = refresh_epoch;
  const std::uint64_t session_rev = session.revision;
  const int dir_int = static_cast<int>(session.direction);

  Lifecycle(
      [runtime, tasks, ctrl, session, tree_rev] {
        const std::uint64_t gen = ctrl->request_gen.fetch_add(1, std::memory_order_relaxed) + 1U;
        ctrl->roots.clear();
        ctrl->expanded_ids.clear();
        ctrl->selected_id.clear();
        for (std::size_t i = 0; i < session.roots.size(); ++i) {
          const auto& item = session.roots[i];
          auto root = std::make_shared<CallHierarchyNode>();
          root->id = "root:" + std::to_string(i) + ":" + item.name;
          root->item = item;
          root->jump_uri = item.uri;
          root->jump_pos = item.selection_range.start;
          root->is_root = true;
          ctrl->expanded_ids.insert(root->id);
          ctrl->roots.push_back(root);
          LoadChildrenAsync(runtime, tasks, ctrl, root, session.direction, gen, tree_rev);
        }
        tree_rev = static_cast<std::uint64_t>(tree_rev) + 1U;
      },
      session_rev,
      dir_int,
      cur_refresh
  );

  const auto refresh_icon = ResolveIdeIcon("refresh", 13.0F);
  const bool is_incoming = (session.direction == detail::CallHierarchyDirection::Incoming);
  const bool roots_loading = !ctrl->roots.empty() && ctrl->roots.front()->loading;
  const bool roots_empty_calls = !ctrl->roots.empty() && ctrl->roots.front()->loaded &&
                                 ctrl->roots.size() == 1U && ctrl->roots.front()->children.empty();

  View body;
  if (ctrl->roots.empty()) {
    body = Column {
      Spacer(),
      Text(UseIdeString(s::call_hierarchy_empty,
                        "Invoke Show Call Hierarchy on a function or method to inspect callers and callees."))
          .Align(TextAlign::Center)
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = pal.muted_text}),
      Spacer(),
    }.With(Grow(), Padding(16.0F), CrossAlign(CrossAxisAlignment::Center));
  } else {
    const std::uint64_t active_gen = ctrl->request_gen.load(std::memory_order_relaxed);
    const detail::CallHierarchyDirection dir = session.direction;
    View tree = TreeView(
                    ctrl->roots,
                    [runtime](const std::shared_ptr<CallHierarchyNode>& node) -> View {
                      return CallHierarchyRow(runtime, node).Key("call-hierarchy-row-" + node->id);
                    },
                    [ctrl](const std::shared_ptr<CallHierarchyNode>& node) {
                      const bool can_expand = !node->loaded || !node->children.empty();
                      return TreeItemInfo{
                          .label = node->item.name,
                          .expandable = can_expand,
                          .expanded = can_expand && ctrl->expanded_ids.contains(node->id),
                          .selected = (ctrl->selected_id == node->id),
                      };
                    }
                )
                    .Children([](const std::shared_ptr<CallHierarchyNode>& node) { return node->children; })
                    .OnExpandedChanged([runtime, tasks, ctrl, dir, active_gen, tree_rev](
                        const std::shared_ptr<CallHierarchyNode>& node, bool expanded) {
                      if (!node) {
                        return;
                      }
                      if (expanded) {
                        ctrl->expanded_ids.insert(node->id);
                        if (!node->loaded && !node->loading) {
                          LoadChildrenAsync(runtime, tasks, ctrl, node, dir, active_gen, tree_rev);
                          return;
                        }
                      } else {
                        ctrl->expanded_ids.erase(node->id);
                      }
                      tree_rev = static_cast<std::uint64_t>(tree_rev) + 1U;
                    })
                    .OnSelectionChanged([runtime, tasks, ctrl, tree_rev](
                        const std::shared_ptr<CallHierarchyNode>& node, bool selected) {
                      if (!node || !selected) {
                        return;
                      }
                      ctrl->selected_id = node->id;
                      tree_rev = static_cast<std::uint64_t>(tree_rev) + 1U;
                      const std::string target_uri = node->jump_uri;
                      const TextPosition target_pos = node->jump_pos;
                      tasks.Launch([runtime, target_uri, target_pos]() -> Task<void> {
                        (void)co_await runtime->OpenFileAtPositionAsync(target_uri, target_pos);
                      });
                    })
                    .OnActivated([runtime, tasks](const std::shared_ptr<CallHierarchyNode>& node) {
                      if (!node) {
                        return;
                      }
                      const std::string target_uri = node->item.uri;
                      const TextPosition target_pos = node->item.selection_range.start;
                      tasks.Launch([runtime, target_uri, target_pos]() -> Task<void> {
                        (void)co_await runtime->OpenFileAtPositionAsync(target_uri, target_pos);
                      });
                    })
                    .ShowFocusIndicator(false)
                    .ShowIndentGuides(true)
                    .ExpandOnSingleClick(false)
                    .Label(UseIdeString(s::call_hierarchy_tree_label, "Call Hierarchy"))
                    .With(Grow())
                    .Key("call-hierarchy-tree");

    View status_hint;
    if (roots_loading) {
      status_hint = Row {
        Text(UseIdeString(s::call_hierarchy_loading, "Loading calls..."))
            .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text}),
      }.With(Padding(EdgeInsets::Symmetric(10.0F, 6.0F)));
    } else if (roots_empty_calls) {
      status_hint = Row {
        Text(is_incoming ? UseIdeString(s::call_hierarchy_no_incoming, "No incoming calls found.")
                         : UseIdeString(s::call_hierarchy_no_outgoing, "No outgoing calls found."))
            .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text}),
      }.With(Padding(EdgeInsets::Symmetric(10.0F, 6.0F)));
    }

    body = Column {
      std::move(tree),
      std::move(status_hint),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
  }

  return Column {
    Row {
      CallHierarchyDirectionButton(
          "call_incoming",
          UseIdeString(s::call_hierarchy_incoming, "Incoming"),
          is_incoming,
          UseIdeString(s::call_hierarchy_incoming_tooltip, "Show Incoming Calls (Callers)"),
          [runtime] {
            detail::RuntimeInternal::SetCallHierarchyDirection(*runtime, detail::CallHierarchyDirection::Incoming);
          }
      ).Key("call-hierarchy-incoming"),
      CallHierarchyDirectionButton(
          "call_outgoing",
          UseIdeString(s::call_hierarchy_outgoing, "Outgoing"),
          !is_incoming,
          UseIdeString(s::call_hierarchy_outgoing_tooltip, "Show Outgoing Calls (Callees)"),
          [runtime] {
            detail::RuntimeInternal::SetCallHierarchyDirection(*runtime, detail::CallHierarchyDirection::Outgoing);
          }
      ).Key("call-hierarchy-outgoing"),
      Spacer().With(Grow()),
      refresh_icon
          ? View(IconButton(*refresh_icon, UseIdeString(s::call_hierarchy_refresh, "Refresh Call Hierarchy"))
                     .With(Tooltip(UseIdeString(s::call_hierarchy_refresh, "Refresh Call Hierarchy")))
                     .OnClick([refresh_epoch] { refresh_epoch = static_cast<std::uint64_t>(refresh_epoch) + 1U; })
                     .Key("call-hierarchy-refresh"))
          : View{},
    }.With(
        Frame{.height = 32.0F},
        Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
        Spacing(4.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg}
    ),
    Divider(),
    std::move(body),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), Background{pal.sidebar_bg}).Key("ide-call-hierarchy-panel");
}

} // namespace huxerui::ide::ui
