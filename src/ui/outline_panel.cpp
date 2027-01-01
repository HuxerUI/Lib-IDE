#include "ui/internal_ui.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <huxerui/huxerui.h>

namespace huxerui::ide::ui {
namespace {

std::string LowerAscii(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (unsigned char ch : input) {
    out.push_back(static_cast<char>(std::tolower(ch)));
  }
  return out;
}

struct SymbolBadgeStyle {
  const char* glyph;
  Color tint;
};

SymbolBadgeStyle BadgeForSymbolKind(std::uint32_t kind, const IdePalette& pal, const ThemeSpec& theme) {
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
      return {"•", pal.muted_text};
  }
}

struct OutlineNode final {
  std::string id;
  std::string name;
  std::string detail;
  std::uint32_t kind = 0;
  TextPosition selection_start;
  std::vector<std::shared_ptr<OutlineNode>> children;
};

struct OutlineTreeController final {
  std::atomic<std::uint64_t> request_gen{0};
  std::set<std::string, std::less<>> collapsed_ids;
  std::string selected_id;
};

std::vector<std::shared_ptr<OutlineNode>> BuildOutlineTree(const std::vector<sdk::DocumentSymbolEntry>& entries) {
  std::vector<std::shared_ptr<OutlineNode>> nodes;
  nodes.reserve(entries.size());
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const auto& e = entries[i];
    auto n = std::make_shared<OutlineNode>();
    n->id = "sym:" + std::to_string(i) + ":" + e.name;
    n->name = e.name;
    n->detail = e.detail;
    n->kind = e.kind;
    n->selection_start = e.selection_range.start;
    nodes.push_back(std::move(n));
  }

  std::vector<std::shared_ptr<OutlineNode>> roots;
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const std::int32_t p = entries[i].parent_index;
    if (p >= 0 && static_cast<std::size_t>(p) < nodes.size() && static_cast<std::size_t>(p) != i) {
      nodes[static_cast<std::size_t>(p)]->children.push_back(nodes[i]);
    } else {
      roots.push_back(nodes[i]);
    }
  }
  return roots;
}

bool OutlineMatchesFilter(const std::shared_ptr<OutlineNode>& node, std::string_view lower_query) {
  if (lower_query.empty()) {
    return true;
  }
  if (LowerAscii(node->name).find(lower_query) != std::string::npos ||
      LowerAscii(node->detail).find(lower_query) != std::string::npos) {
    return true;
  }
  for (const auto& ch : node->children) {
    if (OutlineMatchesFilter(ch, lower_query)) {
      return true;
    }
  }
  return false;
}

std::vector<std::shared_ptr<OutlineNode>> FilterOutlineNodes(const std::vector<std::shared_ptr<OutlineNode>>& nodes,
    std::string_view lower_query) {
  if (lower_query.empty()) {
    return nodes;
  }
  std::vector<std::shared_ptr<OutlineNode>> out;
  for (const auto& n : nodes) {
    if (OutlineMatchesFilter(n, lower_query)) {
      out.push_back(n);
    }
  }
  return out;
}

[[huxerui::composable]]
View OutlineRow(std::shared_ptr<IdeRuntime> runtime, const std::shared_ptr<OutlineNode>& node) {
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto menu = UseMenu();
  const auto clipboard = TryUseClipboard();
  const auto badge = BadgeForSymbolKind(node->kind, pal, theme);
  const std::string line_str = ":" + std::to_string(node->selection_start.line + 1U);
  const std::string full_tip =
      node->name + (node->detail.empty() ? "" : (" " + node->detail)) + " (line " +
      std::to_string(node->selection_start.line + 1U) + ")";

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
    Text(node->name)
        .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis),
    !node->detail.empty()
        ? View(Text(node->detail)
                   .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                   .LineLimit(1)
                   .Overflow(TextOverflow::Ellipsis)
                   .With(Grow()))
        : View(Spacer().With(Grow())),
    Text(line_str)
        .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text}),
  }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center), Tooltip(full_tip))
      .On<ViewEvents::ContextMenuRequested>([runtime, menu, clipboard, name = node->name, full_tip](Point pt) {
        namespace s = ::huxerui_ide::strings;
        std::vector<MenuEntry> entries;
        entries.push_back(MakeIdeMenuItem(
            "copy", GetIdeString(runtime.get(), s::outline_copy_symbol, "Copy Symbol Name"),
            [runtime, clipboard, name] { CopyTextWithFeedback(runtime, clipboard, name, "symbol name"); }));
        menu.ShowAt(pt, std::move(entries));
      });
}

} // namespace

[[huxerui::composable]]
View OutlinePanelView(std::shared_ptr<IdeRuntime> runtime) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto tasks = UseTaskScope();

  const std::string active_uri = runtime->Documents()->ObservableActiveUri();
  const auto tabs = runtime->Documents()->ObservableTabs();
  const std::uint64_t diag_rev = runtime->Languages()->ObservableDiagnosticsRevision();
  const auto lang_snap = runtime->Languages()->ObservableSnapshot();
  (void)lang_snap;
  const auto active_doc = active_uri.empty() ? nullptr : runtime->Documents()->Find(active_uri);
  const std::uint64_t doc_ver = active_doc ? active_doc->version : 0U;
  const std::size_t tab_count = tabs->size();

  auto symbols = UseState<std::vector<sdk::DocumentSymbolEntry>>({});
  auto loading = UseState(false);
  auto filter_val = UseState(TextEditingValue{});
  auto refresh_epoch = UseState<std::uint64_t>(0);
  auto tree_rev = UseState<std::uint64_t>(0);
  const auto ui_state = UseState(std::make_shared<OutlineTreeController>()).Get();
  (void)static_cast<std::uint64_t>(tree_rev);

  const std::uint64_t epoch = refresh_epoch;
  Lifecycle(
      [runtime, tasks, active_uri, symbols, loading, ui_state] {
        const std::uint64_t gen = ui_state->request_gen.fetch_add(1, std::memory_order_relaxed) + 1;
        if (active_uri.empty() || !runtime->Languages()->IsSemanticDocument(active_uri)) {
          symbols = std::vector<sdk::DocumentSymbolEntry>{};
          loading = false;
          return;
        }
        loading = true;
        tasks.Launch([runtime, active_uri, symbols, loading, ui_state, gen]() -> Task<void> {
          auto list = co_await runtime->Languages()->DocumentSymbolsAsync(active_uri);
          if (ui_state->request_gen.load(std::memory_order_relaxed) != gen) {
            co_return;
          }
          symbols = std::move(list);
          loading = false;
        });
      },
      active_uri,
      doc_ver,
      tab_count,
      diag_rev,
      epoch
  );

  const std::vector<sdk::DocumentSymbolEntry> raw_symbols = symbols;
  const std::string lower_query = LowerAscii(filter_val->text);
  auto roots = FilterOutlineNodes(BuildOutlineTree(raw_symbols), lower_query);
  const auto refresh_icon = ResolveIdeIcon("refresh", 13.0F);

  namespace s = ::huxerui_ide::strings;
  View body;
  if (active_uri.empty()) {
    body = Column {
      Spacer(),
      Text(UseIdeString(s::outline_open_file, "Open a source file to inspect its symbols."))
          .Align(TextAlign::Center)
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = pal.muted_text}),
      Spacer(),
    }.With(Grow(), Padding(16.0F), CrossAlign(CrossAxisAlignment::Center));
  } else if (static_cast<bool>(loading) && raw_symbols.empty()) {
    body = Column {
      Spacer(),
      Text(UseIdeString(s::outline_loading, "Loading symbols..."))
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = pal.muted_text}),
      Spacer(),
    }.With(Grow(), Padding(16.0F), CrossAlign(CrossAxisAlignment::Center));
  } else if (roots.empty()) {
    body = Column {
      Spacer(),
      Text(raw_symbols.empty() ? UseIdeString(s::outline_empty, "No outline symbols available for this file.")
                               : UseIdeString(s::outline_no_matches, "No matching symbols."))
          .Align(TextAlign::Center)
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = pal.muted_text}),
      Spacer(),
    }.With(Grow(), Padding(16.0F), CrossAlign(CrossAxisAlignment::Center));
  } else {
    body = TreeView(
               std::move(roots),
               [runtime](const std::shared_ptr<OutlineNode>& node) -> View {
                 return OutlineRow(runtime, node).Key("outline-row-" + node->id);
               },
               [ui_state](const std::shared_ptr<OutlineNode>& node) {
                 return TreeItemInfo{
                     .label = node->name,
                     .expandable = !node->children.empty(),
                     .expanded = !node->children.empty() && !ui_state->collapsed_ids.contains(node->id),
                     .selected = (ui_state->selected_id == node->id),
                 };
               }
           )
               .Children([lower_query](const std::shared_ptr<OutlineNode>& node) {
                 return FilterOutlineNodes(node->children, lower_query);
               })
               .OnExpandedChanged([ui_state, tree_rev](const std::shared_ptr<OutlineNode>& node, bool expanded) {
                 if (!node || node->children.empty()) {
                   return;
                 }
                 if (expanded) {
                   ui_state->collapsed_ids.erase(node->id);
                 } else {
                   ui_state->collapsed_ids.insert(node->id);
                 }
                 tree_rev = static_cast<std::uint64_t>(tree_rev) + 1;
               })
               .OnSelectionChanged([runtime, tasks, active_uri, ui_state, tree_rev](
                   const std::shared_ptr<OutlineNode>& node, bool selected) {
                 if (!node || !selected) {
                   return;
                 }
                 ui_state->selected_id = node->id;
                 tree_rev = static_cast<std::uint64_t>(tree_rev) + 1;
                 const TextPosition pos = node->selection_start;
                 tasks.Launch([runtime, active_uri, pos]() -> Task<void> {
                   (void)co_await runtime->OpenFileAtPositionAsync(active_uri, pos);
                 });
               })
               .OnActivated([runtime, tasks, active_uri](const std::shared_ptr<OutlineNode>& node) {
                 if (!node) {
                   return;
                 }
                 const TextPosition pos = node->selection_start;
                 tasks.Launch([runtime, active_uri, pos]() -> Task<void> {
                   (void)co_await runtime->OpenFileAtPositionAsync(active_uri, pos);
                 });
               })
               .ShowFocusIndicator(false)
               .ShowIndentGuides(true)
               .ExpandOnSingleClick(true)
               .Label(UseIdeString(s::outline_tree_label, "Document Outline"))
               .With(Grow())
               .Key("outline-tree");
  }

  return Column {
    Row {
      TextField(filter_val)
          .Placeholder(UseIdeString(s::outline_filter_placeholder, "Filter symbols..."))
          .OnChanged([filter_val](const TextEditingValue& v) { filter_val = v; })
          .With(Frame{.height = 24.0F}, Grow()),
      refresh_icon
          ? View(IconButton(*refresh_icon, UseIdeString(s::outline_refresh, "Refresh Outline"))
                     .With(Tooltip(UseIdeString(s::outline_refresh, "Refresh Outline")))
                     .OnClick([refresh_epoch] { refresh_epoch = static_cast<std::uint64_t>(refresh_epoch) + 1; })
                     .Key("outline-refresh-btn"))
          : View{},
    }.With(
        Frame{.height = 32.0F},
        Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg}
    ),
    Divider(),
    std::move(body),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), Background{pal.sidebar_bg}).Key("ide-outline-panel");
}

} // namespace huxerui::ide::ui
