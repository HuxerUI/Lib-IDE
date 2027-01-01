#include "ui/internal_ui.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <huxerui/huxerui.h>

namespace huxerui::ide::ui {
namespace {

struct SearchController final {
  TaskHandle active_job;
  std::atomic<std::uint64_t> generation{0};
  std::set<std::string, std::less<>> collapsed_uris;
  std::set<std::string, std::less<>> dismissed_uris;
  std::string selected_key;
};

struct SearchTreeItem final {
  bool is_file = false;
  std::string key;
  std::string uri;
  std::string relative_path;
  std::string label;
  std::uint32_t line = 0;
  std::uint32_t column = 0;
  std::string preview_line;
  std::size_t match_count = 0;
  std::vector<std::shared_ptr<SearchTreeItem>> children;
};

std::string LowerAscii(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (const char ch : input) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

/// Builds an AttributedText highlighting the first occurrence of `needle` inside `preview`.
AttributedText BuildHighlightedPreview(const std::string& preview, const std::string& needle, bool case_sensitive,
    bool use_regex, const IdePalette& pal) {
  if (preview.empty() || needle.empty() || use_regex) {
    return AttributedText(preview);
  }
  std::size_t pos = std::string::npos;
  if (case_sensitive) {
    pos = preview.find(needle);
  } else {
    pos = LowerAscii(preview).find(LowerAscii(needle));
  }
  if (pos == std::string::npos || pos + needle.size() > preview.size()) {
    return AttributedText(preview);
  }
  std::vector<TextSpan> spans;
  if (pos > 0) {
    spans.push_back(TextSpan(preview.substr(0, pos)));
  }
  spans.push_back(TextSpan(preview.substr(pos, needle.size()))
                      .Style(TextSpanStyle{
                          .font_weight = FontWeight::SemiBold,
                          .foreground = pal.match_highlight_fg,
                          .background = TextSpanBackground{
                              .color = pal.match_highlight_bg,
                              .corner_radius = 3.0F,
                              .outset = EdgeInsets::Symmetric(1.5F, 0.5F),
                          },
                      }));
  if (pos + needle.size() < preview.size()) {
    spans.push_back(TextSpan(preview.substr(pos + needle.size())));
  }
  return AttributedText(spans);
}

[[huxerui::composable]]
View SearchFileHeaderRow(std::shared_ptr<IdeRuntime> runtime, std::string uri, std::string relative_path,
    std::size_t match_count, std::function<void()> on_dismiss) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto menu = UseMenu();
  const auto clipboard = TryUseClipboard();
  auto tasks = UseTaskScope();

  const std::size_t slash = relative_path.rfind('/');
  const std::string fname = slash == std::string::npos ? relative_path : relative_path.substr(slash + 1);
  const std::string dir = slash == std::string::npos ? std::string{} : relative_path.substr(0, slash);
  const auto icon = ResolveFileIcon(fname, false, false, 13.5F);
  const Color tint = ResolveFileIconTint(fname, false, pal, theme.colors);
  const auto close_icon = ResolveIdeIcon("close", 12.0F);

  return Row {
    icon ? View(Image(*icon).Tint(tint).With(Frame{.width = 13.5F, .height = 13.5F})) : View{},
    Text(fname)
        .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium),
                         .foreground = theme.colors.on_surface})
        .LineLimit(1),
    dir.empty()
        ? Spacer().With(Grow())
        : View(Text(dir)
                   .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})
                   .LineLimit(1)
                   .Overflow(TextOverflow::StartEllipsis)
                   .With(Grow())),
    static_cast<bool>(hovered) && close_icon
        ? View(IconButton(*close_icon, "Dismiss File")
                   .With(Tooltip("Dismiss File"))
                   .OnClick(std::move(on_dismiss)))
        : View{},
    Text(std::to_string(match_count))
        .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = theme.colors.on_surface_variant})
        .With(Padding(EdgeInsets::Symmetric(6.0F, 1.0F)), Background{pal.hover_bg}, CornerRadius(8.0F)),
  }.With(
      Spacing(5.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Tooltip(relative_path)
  )
      .On<ViewEvents::ContextMenuRequested>([runtime, menu, clipboard, tasks, uri, relative_path](Point pt) {
        std::vector<MenuEntry> entries;
        entries.push_back(MakeIdeMenuItem("file", "Open File", [runtime, tasks, uri] {
          tasks.Launch([runtime, uri]() -> Task<void> { (void)co_await runtime->Documents()->OpenUriAsync(uri); });
        }));
        entries.push_back(MenuSection{});
        entries.push_back(MakeIdeMenuItem("copy", "Copy Path", [runtime, clipboard, uri] {
          CopyTextWithFeedback(runtime, clipboard, DisplayPathForUri(uri), "file path");
        }));
        entries.push_back(MenuItem("Copy Relative Path", [runtime, clipboard, relative_path] {
          CopyTextWithFeedback(runtime, clipboard, relative_path, "relative path");
        }));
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
View SearchMatchRow(std::shared_ptr<IdeRuntime> runtime, std::string uri, std::uint32_t line_zero_based,
    std::string preview, std::string needle, bool case_sensitive, bool use_regex) {
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto menu = UseMenu();
  const auto clipboard = TryUseClipboard();

  const AttributedText rich_preview = BuildHighlightedPreview(preview, needle, case_sensitive, use_regex, pal);

  return Row {
    Text(std::to_string(line_zero_based + 1))
        .Align(TextAlign::Trailing)
        .Style(TextStyle{.font = Font::Monospace(11.0F), .foreground = pal.muted_text})
        .With(Frame{.min_width = 26.0F}),
    Text(rich_preview)
        .Style(TextStyle{.font = Font::Monospace(11.5F), .foreground = theme.colors.on_surface_variant})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Grow()),
  }.With(
      Spacing(8.0F),
      CrossAlign(CrossAxisAlignment::Center)
  )
      .On<ViewEvents::ContextMenuRequested>([runtime, menu, clipboard, uri, preview](Point pt) {
        std::vector<MenuEntry> entries;
        entries.push_back(MakeIdeMenuItem("copy", "Copy Line", [runtime, clipboard, preview] {
          CopyTextWithFeedback(runtime, clipboard, preview, "line");
        }));
        entries.push_back(MenuItem("Copy File Path", [runtime, clipboard, uri] {
          CopyTextWithFeedback(runtime, clipboard, DisplayPathForUri(uri), "file path");
        }));
        menu.ShowAt(pt, std::move(entries));
      });
}

} // namespace

[[huxerui::composable]]
View SearchPanelView(std::shared_ptr<IdeRuntime> runtime) {
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto tasks = UseTaskScope();
  const auto dialog = UseDialog();

  auto query = UseState(TextEditingValue{});
  auto replace_val = UseState(TextEditingValue{});
  auto include_val = UseState(TextEditingValue{});
  auto exclude_val = UseState(TextEditingValue{});
  auto show_replace = UseState(false);
  auto show_filters = UseState(false);
  auto case_sensitive = UseState(false);
  auto whole_word = UseState(false);
  auto use_regex = UseState(false);
  auto searching = UseState(false);
  auto error_text = UseState<std::string>(std::string{});
  auto results = UseState<std::vector<TextSearchFileResult>>({});
  auto ui_rev = UseState<std::uint64_t>(0);

  auto holder = UseState<std::shared_ptr<SearchController>>(nullptr);
  if (!holder.Get()) {
    holder = std::make_shared<SearchController>();
  }
  const auto state = holder.Get();

  auto trigger_search = [runtime, tasks, state, searching, error_text, results](std::string pattern, bool cs, bool ww,
      bool rx, std::string inc, std::string exc) {
    state->active_job.Cancel();
    const std::uint64_t gen = state->generation.fetch_add(1, std::memory_order_relaxed) + 1;
    state->dismissed_uris.clear();
    if (pattern.empty()) {
      searching = false;
      error_text = std::string{};
      results = {};
      return;
    }
    searching = true;
    error_text = std::string{};
    state->active_job = tasks.Launch([runtime, state, gen, pattern = std::move(pattern), cs, ww, rx,
                                      inc = std::move(inc), exc = std::move(exc), searching, error_text,
                                      results]() -> Task<void> {
      co_await Delay(std::chrono::milliseconds{140});
      if (state->generation.load(std::memory_order_relaxed) != gen) {
        co_return;
      }
      const auto files = runtime->Paths()->AllFiles();
      auto res = co_await runtime->Search()->SearchFilesAsync(
          files,
          TextSearchQuery{
              .pattern = pattern,
              .case_sensitive = cs,
              .whole_word = ww,
              .use_regex = rx,
              .max_results = 600,
              .include_glob = inc,
              .exclude_glob = exc,
          }
      );
      if (state->generation.load(std::memory_order_relaxed) != gen) {
        co_return;
      }
      searching = false;
      if (!res.Succeeded()) {
        error_text = res.Error().message;
        results = {};
      } else {
        error_text = std::string{};
        results = std::move(res).Value();
      }
    });
  };

  auto rerun_current = [trigger_search, query, case_sensitive, whole_word, use_regex, include_val, exclude_val] {
    trigger_search(query->text, static_cast<bool>(case_sensitive), static_cast<bool>(whole_word),
                   static_cast<bool>(use_regex), include_val->text, exclude_val->text);
  };

  Lifecycle([state] {
    return [state] { state->active_job.Cancel(); };
  });

  const std::uint64_t rev = ui_rev;
  (void)rev;

  const auto current_results = static_cast<std::vector<TextSearchFileResult>>(results);
  std::size_t visible_files = 0;
  std::size_t match_count = 0;
  for (const auto& f : current_results) {
    if (state->dismissed_uris.count(f.uri) > 0) continue;
    ++visible_files;
    match_count += f.matches.size();
  }

  std::vector<std::shared_ptr<SearchTreeItem>> tree_roots;
  const std::string active_pattern = query->text;
  const bool cs_flag = case_sensitive;
  const bool rx_flag = use_regex;

  for (const auto& file_res : current_results) {
    if (state->dismissed_uris.count(file_res.uri) > 0) {
      continue;
    }
    auto file_node = std::make_shared<SearchTreeItem>();
    file_node->is_file = true;
    file_node->key = "sr-file-" + file_res.uri;
    file_node->uri = file_res.uri;
    file_node->relative_path = file_res.relative_path;
    file_node->label = file_res.relative_path.empty() ? file_res.uri : file_res.relative_path;
    file_node->match_count = file_res.matches.size();
    file_node->children.reserve(file_res.matches.size());

    std::size_t hit_idx = 0;
    for (const auto& m : file_res.matches) {
      auto hit_node = std::make_shared<SearchTreeItem>();
      hit_node->is_file = false;
      hit_node->key = "sr-hit-" + file_res.uri + "-" + std::to_string(m.line) + "-" +
                      std::to_string(m.column) + "-" + std::to_string(hit_idx++);
      hit_node->uri = file_res.uri;
      hit_node->line = m.line;
      hit_node->column = m.column;
      hit_node->preview_line = m.preview_line;
      hit_node->label = "Line " + std::to_string(m.line + 1);
      file_node->children.push_back(std::move(hit_node));
    }
    tree_roots.push_back(std::move(file_node));
  }

  const auto chev_icon = ResolveIdeIcon(static_cast<bool>(show_replace) ? "chevron_down" : "chevron_right", 13.0F);
  const auto rep_all_icon = ResolveIdeIcon("replace_all", 14.0F);
  const auto refresh_icon = ResolveIdeIcon("refresh", 13.5F);
  const auto collapse_icon = ResolveIdeIcon("collapse_all", 13.5F);
  const auto clear_icon = ResolveIdeIcon("eraser", 13.5F);

  namespace s = ::huxerui_ide::strings;
  const std::string err = error_text;
  std::string summary;
  if (static_cast<bool>(searching)) {
    summary = UseIdeString(s::search_summary_searching, "Searching...");
  } else if (!err.empty()) {
    summary = err;
  } else if (!active_pattern.empty()) {
    summary = UseIdeFormat(
        StringVariant::Format(s::search_summary_results_fmt, std::to_string(match_count), std::to_string(visible_files)),
        std::to_string(match_count) + " results in " + std::to_string(visible_files) + " files");
  } else {
    summary = UseIdeString(s::search_summary_idle, "Search across workspace files");
  }

  View replace_row;
  if (static_cast<bool>(show_replace)) {
    auto prompt_replace_all = [runtime, tasks, dialog, state, query, replace_val, case_sensitive, whole_word, use_regex,
                               include_val, exclude_val, rerun_current, visible_files, match_count] {
      const std::string pattern = query->text;
      if (pattern.empty() || match_count == 0) {
        return;
      }
      namespace s = ::huxerui_ide::strings;
      const std::string repl = replace_val->text;
      const auto dismissed_copy = state->dismissed_uris;
      dialog.Show(
          GetIdeString(runtime.get(), s::search_replace_all_title, "Replace All Across Files?"),
          GetIdeFormat(
              runtime.get(),
              StringVariant::Format(s::search_replace_all_body_fmt, std::to_string(match_count),
                           std::to_string(visible_files), repl),
              "Replace " + std::to_string(match_count) + " occurrence(s) across " + std::to_string(visible_files) +
                  " file(s) with \"" + repl + "\"?"),
          GetIdeString(runtime.get(), s::common_replace_all, "Replace All"),
          GetIdeString(runtime.get(), s::common_cancel, "Cancel"),
          [runtime, tasks, pattern, repl, cs = static_cast<bool>(case_sensitive), ww = static_cast<bool>(whole_word),
           rx = static_cast<bool>(use_regex), inc = include_val->text, exc = exclude_val->text, dismissed_copy,
           rerun_current] {
            tasks.Launch([runtime, pattern, repl, cs, ww, rx, inc, exc, dismissed_copy, rerun_current]() -> Task<void> {
              namespace s = ::huxerui_ide::strings;
              std::vector<IndexedFileEntry> target_files;
              const auto all_files = runtime->Paths()->AllFiles();
              target_files.reserve(all_files.size());
              for (const auto& entry : all_files) {
                if (dismissed_copy.count(entry.uri) == 0U) {
                  target_files.push_back(entry);
                }
              }
              auto res = co_await runtime->Search()->ReplaceInFilesAsync(
                  std::move(target_files),
                  TextSearchQuery{
                      .pattern = pattern,
                      .case_sensitive = cs,
                      .whole_word = ww,
                      .use_regex = rx,
                      .include_glob = inc,
                      .exclude_glob = exc,
                  },
                  repl
              );
              if (res.Succeeded()) {
                runtime->Workbench()->SetStatusMessage(
                    GetIdeFormat(
                        runtime.get(),
                        StringVariant::Format(s::search_replaced_fmt, std::to_string(res->replacements),
                                     std::to_string(res->files_modified)),
                        "Replaced " + std::to_string(res->replacements) + " match(es) in " +
                            std::to_string(res->files_modified) + " file(s)"),
                    false
                );
                if (IdeGitService::IsSupported()) {
                  (void)co_await runtime->Git()->RefreshStatusAsync();
                }
                rerun_current();
              } else {
                runtime->Workbench()->SetStatusMessage(
                    GetIdeFormat(runtime.get(),
                                 StringVariant::Format(s::search_replace_failed_fmt, res.Error().message),
                                 "Replace failed: " + res.Error().message),
                    true);
              }
            });
          },
          [] {}
      );
    };

    const std::string replace_all_label = UseIdeString(s::common_replace_all, "Replace All");
    const std::string replace_all_tip = UseIdeString(s::search_replace_all_tooltip, "Replace All Across Files");
    replace_row = Row {
      Column {}.With(Frame{.width = 22.0F, .height = 1.0F}),
      TextField(replace_val)
          .Placeholder(UseIdeString(s::search_replace_placeholder, "Replace"))
          .OnChanged([replace_val](const TextEditingValue& v) { replace_val = v; })
          .With(Grow()),
      rep_all_icon ? View(IconButton(*rep_all_icon, replace_all_label)
                              .With(Enabled(match_count > 0), Tooltip(replace_all_tip))
                              .OnClick(prompt_replace_all))
                   : View(Button(UseIdeString(s::common_all, "All"))
                              .With(Enabled(match_count > 0))
                              .OnClick(prompt_replace_all)),
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center));
  }

  View filter_rows;
  if (static_cast<bool>(show_filters)) {
    filter_rows = Column {
      TextField(include_val)
          .Placeholder(UseIdeString(s::search_include_placeholder, "Files to include (e.g. *.cpp, *.h)"))
          .OnChanged([include_val, query, case_sensitive, whole_word, use_regex, exclude_val,
                      trigger_search](const TextEditingValue& v) {
            include_val = v;
            trigger_search(query->text, static_cast<bool>(case_sensitive), static_cast<bool>(whole_word),
                           static_cast<bool>(use_regex), v.text, exclude_val->text);
          }),
      TextField(exclude_val)
          .Placeholder(UseIdeString(s::search_exclude_placeholder, "Files to exclude (e.g. tests/, *.md)"))
          .OnChanged([exclude_val, query, case_sensitive, whole_word, use_regex, include_val,
                      trigger_search](const TextEditingValue& v) {
            exclude_val = v;
            trigger_search(query->text, static_cast<bool>(case_sensitive), static_cast<bool>(whole_word),
                           static_cast<bool>(use_regex), include_val->text, v.text);
          }),
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch));
  }

  const std::string toggle_replace_label = UseIdeString(s::search_toggle_replace, "Toggle Replace");
  const std::string refresh_search_label = UseIdeString(s::search_refresh, "Refresh Search");
  const std::string collapse_results_label = UseIdeString(s::search_collapse_all, "Collapse All Results");
  const std::string collapse_expand_tip = UseIdeString(s::search_collapse_expand_tooltip, "Collapse / Expand All");
  const std::string clear_search_label = UseIdeString(s::search_clear, "Clear Search");
  const std::string clear_search_tip = UseIdeString(s::search_clear_tooltip, "Clear Search Results");

  return Column {
    Column {
      Row {
        chev_icon
            ? View(IconButton(*chev_icon, toggle_replace_label)
                       .With(Tooltip(toggle_replace_label))
                       .OnClick([show_replace] { show_replace = !static_cast<bool>(show_replace); }))
            : View{},
        TextField(query)
            .Placeholder(UseIdeString(s::search_placeholder, "Search"))
            .OnChanged([query, case_sensitive, whole_word, use_regex, include_val, exclude_val,
                        trigger_search](const TextEditingValue& next) {
              query = next;
              trigger_search(next.text, static_cast<bool>(case_sensitive), static_cast<bool>(whole_word),
                             static_cast<bool>(use_regex), include_val->text, exclude_val->text);
            })
            .With(Grow())
            .Key("search-query-input"),
      }.With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Center)),
      std::move(replace_row),
      Row {
        IdeIconToggle(
            "case_sensitive",
            static_cast<bool>(case_sensitive),
            UseIdeString(s::search_match_case, "Match Case"),
            [query, case_sensitive, whole_word, use_regex, include_val, exclude_val, trigger_search] {
              const bool v = !static_cast<bool>(case_sensitive);
              case_sensitive = v;
              trigger_search(query->text, v, static_cast<bool>(whole_word), static_cast<bool>(use_regex),
                             include_val->text, exclude_val->text);
            },
            13.5F
        ).Key("search-toggle-case"),
        IdeIconToggle(
            "whole_word",
            static_cast<bool>(whole_word),
            UseIdeString(s::search_whole_word, "Match Whole Word"),
            [query, case_sensitive, whole_word, use_regex, include_val, exclude_val, trigger_search] {
              const bool v = !static_cast<bool>(whole_word);
              whole_word = v;
              trigger_search(query->text, static_cast<bool>(case_sensitive), v, static_cast<bool>(use_regex),
                             include_val->text, exclude_val->text);
            },
            13.5F
        ).Key("search-toggle-word"),
        IdeIconToggle(
            "regex",
            static_cast<bool>(use_regex),
            UseIdeString(s::search_use_regex, "Use Regular Expression"),
            [query, case_sensitive, whole_word, use_regex, include_val, exclude_val, trigger_search] {
              const bool v = !static_cast<bool>(use_regex);
              use_regex = v;
              trigger_search(query->text, static_cast<bool>(case_sensitive), static_cast<bool>(whole_word), v,
                             include_val->text, exclude_val->text);
            },
            13.5F
        ).Key("search-toggle-regex"),
        Spacer().With(Grow()),
        IdeIconToggle(
            "funnel",
            static_cast<bool>(show_filters) || !include_val->text.empty() || !exclude_val->text.empty(),
            UseIdeString(s::search_filters_tooltip, "Include / Exclude Files"),
            [show_filters] { show_filters = !static_cast<bool>(show_filters); },
            13.5F
        ),
        refresh_icon ? View(IconButton(*refresh_icon, refresh_search_label)
                                .With(Tooltip(refresh_search_label))
                                .OnClick(rerun_current))
                     : View{},
        collapse_icon ? View(IconButton(*collapse_icon, collapse_results_label)
                                 .With(Tooltip(collapse_expand_tip))
                                 .OnClick([state, current_results, ui_rev] {
                                   if (state->collapsed_uris.size() < current_results.size()) {
                                     for (const auto& f : current_results) {
                                       state->collapsed_uris.insert(f.uri);
                                     }
                                   } else {
                                     state->collapsed_uris.clear();
                                   }
                                   ui_rev = static_cast<std::uint64_t>(ui_rev) + 1;
                                 }))
                      : View{},
        clear_icon ? View(IconButton(*clear_icon, clear_search_label)
                              .With(Tooltip(clear_search_tip))
                              .OnClick([query, results, error_text, searching, state] {
                                state->generation.fetch_add(1, std::memory_order_relaxed);
                                state->active_job.Cancel();
                                searching = false;
                                query = TextEditingValue{};
                                results = {};
                                error_text = std::string{};
                              }))
                   : View{},
      }.With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Center)),
      std::move(filter_rows),
      Text(summary)
          .Style(TextStyle{
              .font = Font::System(11.0F),
              .foreground = err.empty() ? pal.muted_text : theme.colors.error,
          }),
    }.With(Padding(EdgeInsets::Symmetric(8.0F, 8.0F)), Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    Divider(),
    TreeView<std::shared_ptr<SearchTreeItem>>(
        std::move(tree_roots),
        [runtime, state, ui_rev, active_pattern, cs_flag, rx_flag](const std::shared_ptr<SearchTreeItem>& item) {
          if (item->is_file) {
            const std::string uri = item->uri;
            return SearchFileHeaderRow(
                       runtime,
                       uri,
                       item->relative_path,
                       item->match_count,
                       [state, ui_rev, uri] {
                         state->dismissed_uris.insert(uri);
                         ui_rev = static_cast<std::uint64_t>(ui_rev) + 1;
                       }
                   )
                .Key(item->key);
          }
          return SearchMatchRow(
                     runtime,
                     item->uri,
                     item->line,
                     item->preview_line,
                     active_pattern,
                     cs_flag,
                     rx_flag
                 )
              .Key(item->key);
        },
        [state](const std::shared_ptr<SearchTreeItem>& item) {
          const bool expandable = item->is_file && !item->children.empty();
          return TreeItemInfo{
              .label = item->label,
              .expandable = expandable,
              .expanded = expandable && (state->collapsed_uris.count(item->uri) == 0),
              .selected = (state->selected_key == item->key),
          };
        }
    )
        .Children([](const std::shared_ptr<SearchTreeItem>& item) { return item->children; })
        .OnExpandedChanged([state, ui_rev](const std::shared_ptr<SearchTreeItem>& item, bool expanded) {
          if (!item || !item->is_file) {
            return;
          }
          if (expanded) {
            state->collapsed_uris.erase(item->uri);
          } else {
            state->collapsed_uris.insert(item->uri);
          }
          ui_rev = static_cast<std::uint64_t>(ui_rev) + 1;
        })
        .OnSelectionChanged([runtime, tasks, state, ui_rev](const std::shared_ptr<SearchTreeItem>& item, bool selected) {
          if (!item || !selected) {
            return;
          }
          state->selected_key = item->key;
          ui_rev = static_cast<std::uint64_t>(ui_rev) + 1;
          if (!item->is_file) {
            const std::string uri = item->uri;
            const TextPosition pos{item->line, item->column};
            tasks.Launch([runtime, uri, pos]() -> Task<void> {
              (void)co_await runtime->OpenFileAtPositionAsync(uri, pos);
            });
          }
        })
        .OnActivated([runtime, tasks](const std::shared_ptr<SearchTreeItem>& item) {
          if (!item || item->is_file) {
            return;
          }
          const std::string uri = item->uri;
          const TextPosition pos{item->line, item->column};
          tasks.Launch([runtime, uri, pos]() -> Task<void> {
            (void)co_await runtime->OpenFileAtPositionAsync(uri, pos);
          });
        })
        .ShowFocusIndicator(false)
        .ShowIndentGuides(true)
        .ExpandOnSingleClick(true)
        .ItemExtent(24.0F)
        .Label(UseIdeString(s::search_tree_label, "Search Results"))
        .With(Grow()),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
}

} // namespace huxerui::ide::ui
