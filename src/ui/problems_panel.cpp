#include "ui/internal_ui.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include <algorithm>
#include <cctype>
#include <map>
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

std::string BasenameOf(std::string_view uri) {
  const std::size_t slash = uri.find_last_of('/');
  return slash == std::string_view::npos ? std::string(uri) : std::string(uri.substr(slash + 1));
}

struct ProblemTreeNode final {
  std::string id;
  bool is_file_group = false;
  std::string uri;
  std::string title;
  std::string detail;
  std::uint32_t error_count = 0;
  std::uint32_t warning_count = 0;
  std::uint32_t total_count = 0;
  sdk::Diagnostic diagnostic;
  std::vector<std::shared_ptr<ProblemTreeNode>> children;
};

struct ProblemsTreeController final {
  std::set<std::string, std::less<>> collapsed_uris;
  std::string selected_id;
};

[[huxerui::composable]]
View SeverityFilterChip(std::string key_id, std::string icon_id, std::uint32_t count, Color accent, bool active,
    std::string tooltip, std::function<void()> on_click) {
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto icon = ResolveIdeIcon(icon_id, 12.5F);
  const Color fg = active ? accent : pal.muted_text;
  const Color bg = active ? WithAlpha(accent, theme.brightness == ThemeBrightness::Dark ? 0.16F : 0.10F)
                          : Color::Transparent();

  const std::string count_key = key_id + "-count";
  return Row {
    icon ? View(Image(*icon).Tint(fg).With(Frame{.width = 12.5F, .height = 12.5F})) : View{},
    Text(std::to_string(count))
        .Style(TextStyle{.font = Font::Monospace(11.0F).WithWeight(FontWeight::SemiBold), .foreground = fg})
        .Key(count_key),
  }.With(
      Frame{.height = 22.0F},
      Padding(EdgeInsets::Symmetric(6.0F, 0.0F)),
      Spacing(4.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      Border(active ? WithAlpha(accent, 0.28F) : Color::Transparent(), 1.0F),
      CornerRadius(5.0F),
      PointerCursor(PointerCursorKind::Hand),
      Tooltip(std::move(tooltip))
  )
      .Key(std::move(key_id))
      .OnClick(std::move(on_click));
}

[[huxerui::composable]]
View ProblemTreeRow(std::shared_ptr<IdeRuntime> runtime, const std::shared_ptr<ProblemTreeNode>& node,
    std::string all_problems_text) {
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto menu = UseMenu();
  const auto clipboard = TryUseClipboard();

  if (node->is_file_group) {
    const auto file_icon = ResolveFileIcon(node->title, false, false, 13.5F);
    const Color icon_tint = ResolveFileIconTint(node->title, false, pal, theme.colors);
    const std::string display_path = DisplayPathForUri(node->uri);
    const std::string rel_path = RelativePathForUri(runtime, node->uri);
    return WithOptionalTooltip(
        Row {
          file_icon ? View(Image(*file_icon).Tint(icon_tint).With(Frame{.width = 13.5F, .height = 13.5F})) : View{},
          Text(node->title)
              .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::SemiBold),
                               .foreground = theme.colors.on_surface})
              .LineLimit(1),
          !node->detail.empty()
              ? View(Text(node->detail)
                         .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})
                         .LineLimit(1)
                         .Overflow(TextOverflow::Ellipsis)
                         .With(Grow()))
              : View(Spacer().With(Grow())),
          Text(std::to_string(node->total_count))
              .Style(TextStyle{.font = Font::Monospace(10.5F).WithWeight(FontWeight::SemiBold),
                               .foreground = node->error_count > 0 ? pal.git_deleted
                                                                   : (node->warning_count > 0 ? pal.git_warning
                                                                                              : pal.muted_text)})
              .With(Padding(EdgeInsets::Symmetric(5.0F, 0.5F)), Background{pal.hover_bg}, CornerRadius(4.0F)),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center))
            .On<ViewEvents::ContextMenuRequested>([runtime, menu, clipboard, display_path, rel_path,
                                                   all_problems_text](Point pt) {
              namespace s = ::huxerui_ide::strings;
              std::vector<MenuEntry> entries;
              entries.push_back(MakeIdeMenuItem("copy", GetIdeString(runtime.get(), s::explorer_ctx_copy_path, "Copy Path"),
                                                [runtime, clipboard, display_path] {
                                                  CopyTextWithFeedback(runtime, clipboard, display_path, "path");
                                                }));
              entries.push_back(MenuItem(GetIdeString(runtime.get(), s::explorer_ctx_copy_rel_path, "Copy Relative Path"),
                                         [runtime, clipboard, rel_path] {
                                           CopyTextWithFeedback(runtime, clipboard, rel_path, "relative path");
                                         }));
              if (!all_problems_text.empty()) {
                entries.push_back(MenuSection{});
                entries.push_back(MakeIdeMenuItem(
                    "copy", GetIdeString(runtime.get(), s::problems_copy_all, "Copy All Problems"),
                    [runtime, clipboard, all_problems_text] {
                      CopyTextWithFeedback(runtime, clipboard, all_problems_text, "problems");
                    }));
              }
              menu.ShowAt(pt, std::move(entries));
            }),
        rel_path);
  }

  const char* icon_id = "info";
  Color tint = theme.colors.primary;
  switch (node->diagnostic.severity) {
    case sdk::DiagnosticSeverity::Error:
      icon_id = "circle_x";
      tint = pal.git_deleted;
      break;
    case sdk::DiagnosticSeverity::Warning:
      icon_id = "warning";
      tint = pal.git_warning;
      break;
    case sdk::DiagnosticSeverity::Information:
    case sdk::DiagnosticSeverity::Hint:
      icon_id = "info";
      tint = pal.muted_text;
      break;
  }
  const auto sev_icon = ResolveIdeIcon(icon_id, 13.0F);
  const std::string loc_label = std::to_string(node->diagnostic.range.start.line + 1U) + ":" +
                                std::to_string(node->diagnostic.range.start.column + 1U);
  const std::string full_tip = node->title + (node->detail.empty() ? "" : (" [" + node->detail + "]")) + " (" +
                               RelativePathForUri(runtime, node->uri) + ":" + loc_label + ")";

  return Row {
    sev_icon ? View(Image(*sev_icon).Tint(tint).With(Frame{.width = 13.0F, .height = 13.0F})) : View{},
    Text(node->title)
        .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Grow()),
    !node->detail.empty()
        ? View(Text(node->detail)
                   .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                   .LineLimit(1))
        : View{},
    Text(loc_label)
        .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
        .With(Padding(EdgeInsets::Symmetric(5.0F, 0.5F)), Background{pal.hover_bg}, CornerRadius(4.0F)),
  }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center), Tooltip(full_tip))
      .On<ViewEvents::ContextMenuRequested>([runtime, menu, clipboard, msg = node->title,
                                             full_tip, all_problems_text](Point pt) {
        namespace s = ::huxerui_ide::strings;
        std::vector<MenuEntry> entries;
        entries.push_back(MakeIdeMenuItem(
            "copy", GetIdeString(runtime.get(), s::problems_copy_message, "Copy Message"),
            [runtime, clipboard, msg] { CopyTextWithFeedback(runtime, clipboard, msg, "diagnostic message"); }));
        entries.push_back(MakeIdeMenuItem(
            "copy", GetIdeString(runtime.get(), s::log_copy_line, "Copy Line"),
            [runtime, clipboard, full_tip] { CopyTextWithFeedback(runtime, clipboard, full_tip, "diagnostic"); }));
        if (!all_problems_text.empty()) {
          entries.push_back(MenuSection{});
          entries.push_back(MakeIdeMenuItem(
              "copy", GetIdeString(runtime.get(), s::problems_copy_all, "Copy All Problems"),
              [runtime, clipboard, all_problems_text] {
                CopyTextWithFeedback(runtime, clipboard, all_problems_text, "problems");
              }));
        }
        menu.ShowAt(pt, std::move(entries));
      });
}

} // namespace

[[huxerui::composable]]
View ProblemsPanelView(std::shared_ptr<IdeRuntime> runtime) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto tasks = UseTaskScope();

  const std::uint64_t diag_rev = runtime->Languages()->ObservableDiagnosticsRevision();
  const LanguageServiceSnapshot lang_snap = runtime->Languages()->ObservableSnapshot();
  const std::string active_uri = runtime->Documents()->ObservableActiveUri();
  (void)diag_rev;

  auto show_errors = UseState(true);
  auto show_warnings = UseState(true);
  auto show_info = UseState(true);
  auto current_only = UseState(false);
  auto filter_val = UseState(TextEditingValue{});
  auto tree_rev = UseState<std::uint64_t>(0);
  const auto tree_state = UseState(std::make_shared<ProblemsTreeController>()).Get();
  (void)static_cast<std::uint64_t>(tree_rev);

  const bool err_on = static_cast<bool>(show_errors);
  const bool warn_on = static_cast<bool>(show_warnings);
  const bool info_on = static_cast<bool>(show_info);
  const bool cur_only = static_cast<bool>(current_only);
  const std::string q_lower = LowerAscii(filter_val->text);

  const auto all_items = runtime->Languages()->AllDiagnostics();
  std::uint32_t scoped_errors = 0;
  std::uint32_t scoped_warnings = 0;
  std::uint32_t scoped_info = 0;
  std::map<std::string, std::shared_ptr<ProblemTreeNode>, std::less<>> groups;
  std::size_t idx = 0;
  for (const auto& item : all_items) {
    if (cur_only && (active_uri.empty() || item.uri != active_uri)) {
      continue;
    }
    const auto sev = item.diagnostic.severity;
    if (sev == sdk::DiagnosticSeverity::Error) {
      ++scoped_errors;
    } else if (sev == sdk::DiagnosticSeverity::Warning) {
      ++scoped_warnings;
    } else {
      ++scoped_info;
    }
    if (sev == sdk::DiagnosticSeverity::Error && !err_on) {
      continue;
    }
    if (sev == sdk::DiagnosticSeverity::Warning && !warn_on) {
      continue;
    }
    if ((sev == sdk::DiagnosticSeverity::Information || sev == sdk::DiagnosticSeverity::Hint) && !info_on) {
      continue;
    }
    if (!q_lower.empty()) {
      const bool hit_msg = LowerAscii(item.diagnostic.message).find(q_lower) != std::string::npos;
      const bool hit_uri = LowerAscii(item.uri).find(q_lower) != std::string::npos;
      const bool hit_src = LowerAscii(item.diagnostic.source).find(q_lower) != std::string::npos;
      if (!hit_msg && !hit_uri && !hit_src) {
        continue;
      }
    }

    auto& grp = groups[item.uri];
    if (!grp) {
      grp = std::make_shared<ProblemTreeNode>();
      grp->id = "file:" + item.uri;
      grp->is_file_group = true;
      grp->uri = item.uri;
      grp->title = BasenameOf(item.uri);
      const std::string rel = RelativePathForUri(runtime, item.uri);
      if (const std::size_t slash = rel.find_last_of('/'); slash != std::string::npos) {
        grp->detail = rel.substr(0, slash);
      }
    }

    auto leaf = std::make_shared<ProblemTreeNode>();
    leaf->id = "diag:" + item.uri + ":" + std::to_string(idx++);
    leaf->is_file_group = false;
    leaf->uri = item.uri;
    leaf->title = item.diagnostic.message;
    leaf->detail = item.diagnostic.source.empty() ? item.provider_id : item.diagnostic.source;
    leaf->diagnostic = item.diagnostic;
    grp->children.push_back(std::move(leaf));
    ++grp->total_count;
    if (sev == sdk::DiagnosticSeverity::Error) {
      ++grp->error_count;
    } else if (sev == sdk::DiagnosticSeverity::Warning) {
      ++grp->warning_count;
    }
  }

  std::vector<std::shared_ptr<ProblemTreeNode>> roots;
  roots.reserve(groups.size());
  std::string all_problems_text;
  for (auto& [_, grp] : groups) {
    const std::string rel = RelativePathForUri(runtime, grp->uri);
    for (const auto& leaf : grp->children) {
      if (!all_problems_text.empty()) {
        all_problems_text.push_back('\n');
      }
      all_problems_text += rel + ":" + std::to_string(leaf->diagnostic.range.start.line + 1U) + ":" +
                           std::to_string(leaf->diagnostic.range.start.column + 1U) + ": " + leaf->title;
    }
    roots.push_back(std::move(grp));
  }

  (void)lang_snap;
  const auto clipboard = TryUseClipboard();
  const auto copy_icon = ResolveIdeIcon("copy", 13.0F);
  const auto close_icon = ResolveIdeIcon("close", 12.0F);

  namespace s = ::huxerui_ide::strings;
  View body;
  if (roots.empty()) {
    body = Column {
      Spacer(),
      Text(all_items.empty() ? UseIdeString(s::problems_empty, "No problems detected in the workspace.")
                             : UseIdeString(s::problems_no_matches, "No problems match the current filter."))
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = pal.muted_text}),
      Spacer(),
    }.With(Grow(), Padding(16.0F), CrossAlign(CrossAxisAlignment::Center));
  } else {
    body = TreeView(
               std::move(roots),
               [runtime, all_problems_text](const std::shared_ptr<ProblemTreeNode>& node) -> View {
                 return ProblemTreeRow(runtime, node, all_problems_text).Key("problem-row-" + node->id);
               },
               [tree_state](const std::shared_ptr<ProblemTreeNode>& node) {
                 return TreeItemInfo{
                     .label = node->title,
                     .expandable = node->is_file_group,
                     .expanded = node->is_file_group && !tree_state->collapsed_uris.contains(node->uri),
                     .selected = (tree_state->selected_id == node->id),
                 };
               }
           )
               .Children([](const std::shared_ptr<ProblemTreeNode>& node) { return node->children; })
               .OnExpandedChanged([tree_state, tree_rev](const std::shared_ptr<ProblemTreeNode>& node, bool expanded) {
                 if (!node || !node->is_file_group) {
                   return;
                 }
                 if (expanded) {
                   tree_state->collapsed_uris.erase(node->uri);
                 } else {
                   tree_state->collapsed_uris.insert(node->uri);
                 }
                 tree_rev = static_cast<std::uint64_t>(tree_rev) + 1;
               })
               .OnSelectionChanged([runtime, tasks, tree_state, tree_rev](const std::shared_ptr<ProblemTreeNode>& node,
                   bool selected) {
                 if (!node || !selected) {
                   return;
                 }
                 tree_state->selected_id = node->id;
                 tree_rev = static_cast<std::uint64_t>(tree_rev) + 1;
                 if (!node->is_file_group) {
                   const std::string target_uri = node->uri;
                   const TextPosition target_pos = node->diagnostic.range.start;
                   tasks.Launch([runtime, target_uri, target_pos]() -> Task<void> {
                     (void)co_await runtime->OpenFileAtPositionAsync(target_uri, target_pos);
                   });
                 }
               })
               .OnActivated([runtime, tasks](const std::shared_ptr<ProblemTreeNode>& node) {
                 if (!node || node->is_file_group) {
                   return;
                 }
                 const std::string target_uri = node->uri;
                 const TextPosition target_pos = node->diagnostic.range.start;
                 tasks.Launch([runtime, target_uri, target_pos]() -> Task<void> {
                   (void)co_await runtime->OpenFileAtPositionAsync(target_uri, target_pos);
                 });
               })
               .ShowFocusIndicator(false)
               .ShowIndentGuides(true)
               .ExpandOnSingleClick(true)
               .Label(UseIdeString(s::problems_tree_label, "Workspace Problems"))
               .With(Grow())
               .Key("problems-tree");
  }

  return Column {
    Row {
      SeverityFilterChip("problems-filter-errors", "circle_x", scoped_errors, pal.git_deleted, err_on,
                         UseIdeString(s::problems_toggle_errors, "Toggle Errors"),
                         [show_errors] { show_errors = !static_cast<bool>(show_errors); }),
      SeverityFilterChip("problems-filter-warnings", "warning", scoped_warnings, pal.git_warning, warn_on,
                         UseIdeString(s::problems_toggle_warnings, "Toggle Warnings"),
                         [show_warnings] { show_warnings = !static_cast<bool>(show_warnings); }),
      SeverityFilterChip("problems-filter-info", "info", scoped_info, theme.colors.primary, info_on,
                         UseIdeString(s::problems_toggle_info, "Toggle Info & Hints"),
                         [show_info] { show_info = !static_cast<bool>(show_info); }),
      IdeIconToggle(
          "file_text",
          cur_only,
          UseIdeString(s::problems_current_file_only, "Show Current File Only"),
          [current_only] { current_only = !static_cast<bool>(current_only); },
          13.0F
      ).Key("problems-current-file-only"),
      Spacer().With(Grow()),
      copy_icon && !all_problems_text.empty()
          ? View(IconButton(*copy_icon, UseIdeString(s::problems_copy_all, "Copy All Problems"))
                     .With(Tooltip(UseIdeString(s::problems_copy_all, "Copy All Problems")))
                     .OnClick([runtime, clipboard, all_problems_text] {
                       CopyTextWithFeedback(runtime, clipboard, all_problems_text, "problems");
                     }))
          : View{},
      [&]() -> View {
        TextField tf = TextField(filter_val)
                           .Placeholder(UseIdeString(s::problems_filter_placeholder, "Filter problems..."))
                           .OnChanged([filter_val](const TextEditingValue& v) { filter_val = v; });
        if (!filter_val->text.empty() && close_icon) {
          tf = std::move(tf)
                   .TrailingIcon(*close_icon, UseIdeString(s::common_clear, "Clear"))
                   .OnTrailingIconClick([filter_val] { filter_val = TextEditingValue{}; });
        }
        return std::move(tf)
            .With(Frame{.width = 180.0F, .height = 24.0F})
            .On<ViewEvents::KeyIntercept>([filter_val](const KeyEvent& ev) {
              if (ev.type == KeyEventType::Down && ev.key == Key::Escape && !filter_val->text.empty()) {
                filter_val = TextEditingValue{};
                return true;
              }
              return false;
            });
      }(),
    }.With(
        Frame{.height = 30.0F},
        Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg}
    ),
    Divider(),
    std::move(body),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), Background{pal.editor_bg}).Key("ide-problems-panel");
}

} // namespace huxerui::ide::ui
