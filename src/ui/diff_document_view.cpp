#include "ui/internal_ui.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include "core/runtime_internal.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <huxerui/huxerui.h>

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
#include <huxerui/codeeditor.h>
#endif

#if defined(HUXERUI_IDE_HAS_CODEEDITOR) && defined(HUXERUI_IDE_HAS_SWEETLINE)
#include "../core/sweetline_highlighter.h"
#endif

namespace huxerui::ide::ui {
namespace {

[[huxerui::composable]]
View BinaryDiffDocumentView(std::shared_ptr<IdeRuntime> runtime, DiffSessionRequest session) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto diff_icon = ResolveIdeIcon("diff", 14.0F);
  const auto file_icon = ResolveIdeIcon("file_code", 28.0F);
  const auto open_icon = ResolveIdeIcon("external_link", 13.5F);
  const auto tasks = UseTaskScope();

  const std::size_t orig_size = session.original_text.size();
  const std::size_t mod_size = session.modified_text.size();
  std::string size_summary;
  if (orig_size == 0U && mod_size > 0U) {
    size_summary = "New binary file · " + FormatByteSize(mod_size);
  } else if (orig_size > 0U && mod_size == 0U) {
    size_summary = "Deleted binary file · was " + FormatByteSize(orig_size);
  } else {
    size_summary = FormatByteSize(orig_size) + " → " + FormatByteSize(mod_size);
    if (mod_size > orig_size) {
      size_summary += " (+" + FormatByteSize(mod_size - orig_size) + ")";
    } else if (orig_size > mod_size) {
      size_summary += " (-" + FormatByteSize(orig_size - mod_size) + ")";
    } else {
      size_summary += " (same size)";
    }
  }

  namespace s = ::huxerui_ide::strings;
  const std::string open_working_label = UseIdeString(s::diff_open_working_file, "Open Working File");
  const std::string open_file_label = UseIdeString(s::common_open_file, "Open File");
  return Column {
    Row {
      diff_icon ? View(Image(*diff_icon).Tint(theme.colors.primary).With(Frame{.width = 14.0F, .height = 14.0F}))
                : View{},
      Text(session.title)
          .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium),
                           .foreground = theme.colors.on_surface})
          .LineLimit(1)
          .Overflow(TextOverflow::MiddleEllipsis),
      Text("BINARY")
          .Style(TextStyle{.font = Font::Monospace(10.0F).WithWeight(FontWeight::SemiBold),
                           .foreground = pal.muted_text})
          .With(Padding(EdgeInsets::Symmetric(6.0F, 1.5F)), Background{pal.hover_bg}, CornerRadius(4.0F)),
      Spacer().With(Grow()),
      !session.modified_target_uri.empty() && open_icon
          ? View(IconButton(*open_icon, open_working_label)
                     .With(Tooltip(open_file_label))
                     .OnClick([runtime, tasks, target = session.modified_target_uri] {
                       tasks.Launch([runtime, target]() -> Task<void> {
                         (void)co_await runtime->Documents()->OpenUriAsync(target);
                       });
                     }))
          : View{},
    }.With(
        Frame{.height = 32.0F},
        Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg}
    ),
    Divider(),
    Column {
      Spacer(),
      file_icon
          ? View(Image(*file_icon).Tint(pal.muted_text).With(Frame{.width = 28.0F, .height = 28.0F}))
          : View{},
      Text(UseIdeString(s::diff_binary_notice, "Binary file not shown in text diff"))
          .Style(TextStyle{.font = Font::System(13.5F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface}),
      Text(std::move(size_summary))
          .Style(TextStyle{.font = Font::Monospace(11.5F), .foreground = pal.muted_text}),
      Spacer(),
    }.With(Grow(), Padding(24.0F), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), Background{pal.editor_bg}).Key("diff-binary-view");
}

[[huxerui::composable]]
View TextDiffDocumentView(std::shared_ptr<IdeRuntime> runtime, std::string session_uri, DiffSessionRequest session_val) {
  const ThemeSpec& theme = UseTheme();
  const auto* session = &session_val;

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
  namespace ce = huxerui::codeeditor;
  const auto diff_ctrl = ce::UseDiffEditor();
  const auto menu = UseMenu();
  const auto dialog = UseDialog();
  const auto opts_anchor = UseViewHandle();
  auto tasks = UseTaskScope();

  const auto wb_style = UseIdeWorkbenchStyle();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto reg = runtime->Settings();
  const std::uint64_t settings_rev = reg->ObservableRevision();
  (void)settings_rev;
  const bool word_wrap = reg->GetBool("editor.wordWrap", false);
  const std::uint32_t tab_size =
      static_cast<std::uint32_t>(std::clamp<std::int64_t>(reg->GetInt("editor.tabSize", 2), 1, 16));
  const float font_size = static_cast<float>(std::clamp(reg->GetFloat("editor.fontSize", 13.5), 9.0, 28.0));
  const bool show_ws = reg->GetBool("editor.renderWhitespace", false);
  const bool show_lines = reg->GetBool("editor.lineNumbers", true);
  const bool default_aligned = reg->GetString("diff.alignmentMode", "aligned") != "bezier";
  const float line_height_mult = static_cast<float>(reg->GetFloat("editor.lineHeight", 1.48));
  const std::string configured_syntax = reg->GetString("editor.syntaxTheme", "auto");
  const bool use_theme_syntax = (configured_syntax.empty() || configured_syntax == "auto");
  const std::string syntax_theme = ResolveEffectiveSyntaxTheme(configured_syntax, wb_style, runtime->Themes());
  const bool rainbow_brackets = reg->GetBool("editor.rainbowBrackets", false);
  const bool default_unified = reg->GetString("diff.defaultViewMode", "side-by-side") == "unified";
  const bool default_collapse = reg->GetBool("diff.collapseUnchanged", false);
  const bool default_inline = reg->GetBool("diff.inlineWordDiff", true);
  const bool default_sync = reg->GetBool("diff.syncScroll", true);
  const std::string default_ws_str = reg->GetString("diff.whitespace", "exact");
  const ce::DiffWhitespaceMode default_ws =
      default_ws_str == "ignore-all"
          ? ce::DiffWhitespaceMode::IgnoreAll
          : (default_ws_str == "trim" ? ce::DiffWhitespaceMode::IgnoreLeadingTrailing : ce::DiffWhitespaceMode::Exact);

  auto unified = UseState(default_unified);
  auto aligned = UseState(default_aligned);
  auto collapse_unchanged = UseState(default_collapse);
  auto inline_changes = UseState(default_inline);
  auto sync_scroll = UseState(default_sync);
  auto ws_mode = UseState(default_ws);

  auto hunk_count = UseState<std::size_t>(0);
  auto active_hunk = UseState<std::optional<std::size_t>>(std::nullopt);
  auto added_lines = UseState<std::size_t>(0);
  auto deleted_lines = UseState<std::size_t>(0);
  const auto initial_jump_done = UseState(std::make_shared<bool>(false)).Get();

  auto build_diff_settings = [](bool is_unified, bool is_aligned, bool is_collapsed, bool show_inline,
                                bool is_sync, ce::DiffWhitespaceMode whitespace, bool show_hunk_actions) {
    ce::DiffSettings ds;
    ds.view_mode = is_unified ? ce::DiffViewMode::Unified : ce::DiffViewMode::SideBySide;
    ds.alignment_mode = is_aligned ? ce::DiffAlignmentMode::AlignedSpacers : ce::DiffAlignmentMode::JetBrains;
    ds.collapse_unchanged_regions = is_collapsed;
    ds.show_inline_changes = show_inline;
    ds.sync_scroll = is_sync;
    ds.sync_horizontal_scroll = is_sync;
    ds.show_hunk_actions = show_hunk_actions;
    ds.compare.whitespace = whitespace;
    ds.compare.compute_inline_changes = show_inline;
    return ds;
  };

  const bool can_edit_modified = !session->modified_read_only;

  ce::DiffOptions opts;
  opts.original.document = detail::SanitizeUtf8Lossy(session->original_text);
  opts.original.read_only = true;
  opts.modified.document = detail::SanitizeUtf8Lossy(session->modified_text);
  opts.modified.read_only = session->modified_read_only;
  opts.diff_settings = build_diff_settings(static_cast<bool>(unified), static_cast<bool>(aligned),
                                           static_cast<bool>(collapse_unchanged), static_cast<bool>(inline_changes),
                                           static_cast<bool>(sync_scroll), static_cast<ce::DiffWhitespaceMode>(ws_mode),
                                           can_edit_modified);
  opts.theme = BuildIdeEditorTheme(
      theme, pal, syntax_theme, rainbow_brackets, use_theme_syntax ? wb_style.syntax_palette : std::nullopt);
  opts.editor_settings.editor_text_size = font_size;
  opts.editor_settings.line_spacing_mult = line_height_mult;
  opts.editor_settings.tab_size = tab_size;
  opts.editor_settings.wrap_mode = word_wrap ? ce::WrapMode::WORD_BREAK : ce::WrapMode::NONE;
  opts.editor_settings.render_whitespace = show_ws ? ce::WhitespaceRenderMode::ALL : ce::WhitespaceRenderMode::NONE;
  opts.editor_settings.gutter_visible = show_lines;
  opts.editor_settings.current_line_render_mode = ce::CurrentLineRenderMode::BACKGROUND;
  opts.language_configuration = std::make_shared<ce::LanguageConfiguration>(ce::LanguageConfiguration{
      .language_id = session->language_id,
  });

#if defined(HUXERUI_IDE_HAS_SWEETLINE)
  if (auto grammar = runtime->Syntaxes()->GrammarJson(session->language_id)) {
    opts.decoration_provider_factory = [json = std::move(*grammar)](ce::DiffSide) {
      std::vector<std::shared_ptr<ce::DecorationProvider>> providers;
      detail::IdeSweetLineDecorationProvider::Options sl_opts;
      sl_opts.enable_rich_decorations = false;
      providers.push_back(std::make_shared<detail::IdeSweetLineDecorationProvider>(json, sl_opts));
      return providers;
    };
  }
#endif

  auto apply_settings = [diff_ctrl, build_diff_settings, can_edit_modified](
                            bool is_unified, bool is_aligned, bool is_collapsed, bool show_inline, bool is_sync,
                            ce::DiffWhitespaceMode whitespace) {
    (void)diff_ctrl.ApplyDiffSettings(
        build_diff_settings(is_unified, is_aligned, is_collapsed, show_inline, is_sync, whitespace, can_edit_modified));
  };

  const auto diff_icon = ResolveIdeIcon("diff", 14.0F);
  const auto prev_icon = ResolveIdeIcon("arrow_up", 13.5F);
  const auto next_icon = ResolveIdeIcon("arrow_down", 13.5F);
  const auto sliders_icon = ResolveIdeIcon("sliders", 13.5F);
  const auto open_icon = ResolveIdeIcon("external_link", 13.5F);

  const std::size_t total_hunks = hunk_count;
  const std::optional<std::size_t> cur_hunk = active_hunk;
  const std::size_t added = added_lines;
  const std::size_t deleted = deleted_lines;

  std::string hunk_text;
  if (total_hunks > 0) {
    const std::size_t display_idx = cur_hunk ? (*cur_hunk + 1) : 1;
    hunk_text = std::to_string(display_idx) + " / " + std::to_string(total_hunks);
  } else {
    hunk_text = "No changes";
  }

  auto sync_hunk_cursor = [runtime, diff_ctrl, session_uri](std::optional<std::size_t> hunk_index) {
    if (!hunk_index.has_value()) {
      return;
    }
    const auto res = diff_ctrl.GetDiffResult();
    if (!res || *hunk_index >= res->hunks.size()) {
      return;
    }
    const auto& hunk = res->hunks[*hunk_index];
    std::size_t target_line = hunk.modified_range.start_line;
    if (const auto mod_doc = diff_ctrl.GetModifiedDocument(); mod_doc.has_value()) {
      const std::size_t total = mod_doc->GetLineCount();
      target_line = total > 0 ? std::min(target_line, total - 1) : 0;
    }
    float scroll_y = 0.0F;
    if (const auto metrics = diff_ctrl.GetModifiedEditor().GetScrollMetrics(); metrics.has_value()) {
      scroll_y = static_cast<float>(metrics->scroll_y);
    }
    runtime->Documents()->UpdateCursor(
        session_uri, TextPosition{static_cast<std::uint32_t>(target_line), 0U}, scroll_y);
  };

  // Scroll once to the first changed hunk when a Diff session finishes initial load and layout.
  auto schedule_initial_jump = [diff_ctrl, initial_jump_done, tasks, sync_hunk_cursor] {
    auto attempt = std::make_shared<std::function<void(int)>>();
    *attempt = [diff_ctrl, initial_jump_done, tasks, sync_hunk_cursor, attempt](int retries_left) {
      if (*initial_jump_done) {
        return;
      }
      const auto res = diff_ctrl.GetDiffResult();
      if (!res) {
        return;
      }
      if (res->hunks.empty()) {
        *initial_jump_done = true;
        return;
      }
      const auto metrics = diff_ctrl.GetModifiedEditor().GetScrollMetrics();
      if ((!metrics || metrics->viewport_size.height <= 1.0F) && retries_left > 0) {
        tasks.Post([attempt, retries_left] { (*attempt)(retries_left - 1); });
        return;
      }
      *initial_jump_done = true;
      (void)diff_ctrl.GoToHunk(0U);
      sync_hunk_cursor(0U);
    };
    (*attempt)(4);
  };

  namespace s = ::huxerui_ide::strings;
  const std::string sbs_label = UseIdeString(s::diff_mode_sbs, "Side-by-Side Diff");
  const std::string unified_label = UseIdeString(s::diff_mode_unified, "Unified Diff");
  const std::string align_on_tip = UseIdeString(s::diff_align_on, "Aligned Spacers (On) — Click for Compact Bezier");
  const std::string align_off_tip = UseIdeString(s::diff_align_off, "Compact Bezier — Click for Aligned Spacers");
  const std::string expand_unchanged_tip = UseIdeString(s::diff_expand_unchanged, "Expand All Unchanged Regions");
  const std::string collapse_unchanged_tip = UseIdeString(s::diff_collapse_unchanged, "Collapse Unchanged Regions");
  const std::string diff_options_label = UseIdeString(s::diff_options, "Diff Options");
  const std::string prev_change_label = UseIdeString(s::diff_prev_change, "Previous Change");
  const std::string next_change_label = UseIdeString(s::diff_next_change, "Next Change");
  const std::string open_working_label = UseIdeString(s::diff_open_working_file, "Open Working File");
  const std::string open_file_label = UseIdeString(s::common_open_file, "Open File");

  return Column {
    Row {
      diff_icon ? View(Image(*diff_icon).Tint(theme.colors.primary).With(Frame{.width = 14.0F, .height = 14.0F}))
                : View{},
      Text(session->title)
          .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium),
                           .foreground = theme.colors.on_surface})
          .LineLimit(1)
          .Overflow(TextOverflow::MiddleEllipsis),
      added > 0
          ? View(Text("+" + std::to_string(added))
                     .Style(TextStyle{.font = Font::Monospace(10.5F).WithWeight(FontWeight::SemiBold),
                                      .foreground = pal.git_added})
                     .With(Padding(EdgeInsets::Symmetric(5.0F, 1.0F)),
                           Background{WithAlpha(pal.git_added, dark ? 0.14F : 0.12F)},
                           CornerRadius(4.0F)))
          : View{},
      deleted > 0
          ? View(Text("-" + std::to_string(deleted))
                     .Style(TextStyle{.font = Font::Monospace(10.5F).WithWeight(FontWeight::SemiBold),
                                      .foreground = pal.git_deleted})
                     .With(Padding(EdgeInsets::Symmetric(5.0F, 1.0F)),
                           Background{WithAlpha(pal.git_deleted, dark ? 0.14F : 0.12F)},
                           CornerRadius(4.0F)))
          : View{},
      Spacer().With(Grow()),
      // Pure icon layout toggle: Side-by-Side vs Unified.
      IdeIconSegmentGroup(
          {
              {.icon_id = "diff_side_by_side", .tooltip = sbs_label, .key = "diff-mode-sbs"},
              {.icon_id = "diff_unified", .tooltip = unified_label, .key = "diff-mode-unified"},
          },
          static_cast<bool>(unified) ? 1U : 0U,
          [unified, aligned, collapse_unchanged, inline_changes, sync_scroll, ws_mode, diff_ctrl,
           apply_settings](std::size_t idx) {
            const bool next_unified = (idx == 1U);
            unified = next_unified;
            (void)diff_ctrl.SetViewMode(next_unified ? ce::DiffViewMode::Unified : ce::DiffViewMode::SideBySide);
            apply_settings(next_unified, static_cast<bool>(aligned), static_cast<bool>(collapse_unchanged),
                           static_cast<bool>(inline_changes), static_cast<bool>(sync_scroll),
                           static_cast<ce::DiffWhitespaceMode>(ws_mode));
          },
          13.5F
      ),
      // Align Lines (AlignedSpacers) toggle — enabled by default in Side-by-Side mode.
      !static_cast<bool>(unified)
          ? IdeIconToggle(
                "diff_align",
                static_cast<bool>(aligned),
                static_cast<bool>(aligned) ? align_on_tip : align_off_tip,
                [unified, aligned, collapse_unchanged, inline_changes, sync_scroll, ws_mode, apply_settings] {
                  const bool next = !static_cast<bool>(aligned);
                  aligned = next;
                  apply_settings(static_cast<bool>(unified), next, static_cast<bool>(collapse_unchanged),
                                 static_cast<bool>(inline_changes), static_cast<bool>(sync_scroll),
                                 static_cast<ce::DiffWhitespaceMode>(ws_mode));
                },
                13.5F
            ).Key("diff-toggle-align")
          : View{},
      IdeIconToggle(
          "collapse_all",
          static_cast<bool>(collapse_unchanged),
          static_cast<bool>(collapse_unchanged) ? expand_unchanged_tip : collapse_unchanged_tip,
          [unified, aligned, collapse_unchanged, inline_changes, sync_scroll, ws_mode, diff_ctrl, apply_settings] {
            const bool next = !static_cast<bool>(collapse_unchanged);
            collapse_unchanged = next;
            apply_settings(static_cast<bool>(unified), static_cast<bool>(aligned), next,
                           static_cast<bool>(inline_changes), static_cast<bool>(sync_scroll),
                           static_cast<ce::DiffWhitespaceMode>(ws_mode));
            if (next) {
              (void)diff_ctrl.CollapseAllUnchangedRegions();
            } else {
              (void)diff_ctrl.ExpandAllUnchangedRegions();
            }
          },
          13.5F
      ).Key("diff-toggle-collapse"),
      sliders_icon
          ? View(IconButton(*sliders_icon, diff_options_label)
                     .With(opts_anchor, Tooltip(diff_options_label))
                     .OnClick([runtime, menu, dialog, opts_anchor, unified, aligned, collapse_unchanged, inline_changes,
                               sync_scroll, ws_mode, diff_ctrl, apply_settings, can_edit_modified, reg] {
                       namespace s = ::huxerui_ide::strings;
                       const bool u = unified;
                       const bool a = aligned;
                       const bool c = collapse_unchanged;
                       const bool inl = inline_changes;
                       const bool sy = sync_scroll;
                       const ce::DiffWhitespaceMode wm = ws_mode;

                       std::vector<MenuEntry> entries;
                       entries.push_back(MenuItem(GetIdeString(runtime.get(), s::diff_opt_aligned, "Aligned Spacers"),
                                                  [u, aligned, c, inl, sy, wm, apply_settings, reg] {
                                                    aligned = true;
                                                    (void)reg->Set("diff.alignmentMode", std::string("aligned"));
                                                    apply_settings(u, true, c, inl, sy, wm);
                                                  }).Checked(a));
                       entries.push_back(MenuItem(GetIdeString(runtime.get(), s::diff_opt_bezier, "Compact Bezier"),
                                                  [u, aligned, c, inl, sy, wm, apply_settings, reg] {
                                                    aligned = false;
                                                    (void)reg->Set("diff.alignmentMode", std::string("bezier"));
                                                    apply_settings(u, false, c, inl, sy, wm);
                                                  }).Checked(!a));
                       entries.push_back(MenuSection{});
                       entries.push_back(MenuItem(GetIdeString(runtime.get(), s::diff_opt_ws_exact, "Exact Whitespace"),
                                                  [u, a, c, inl, sy, ws_mode, apply_settings] {
                                                    ws_mode = ce::DiffWhitespaceMode::Exact;
                                                    apply_settings(u, a, c, inl, sy, ce::DiffWhitespaceMode::Exact);
                                                  }).Checked(wm == ce::DiffWhitespaceMode::Exact));
                       entries.push_back(MenuItem(GetIdeString(runtime.get(), s::diff_opt_ws_trim, "Ignore Trimming Whitespace"),
                                                  [u, a, c, inl, sy, ws_mode, apply_settings] {
                                                    ws_mode = ce::DiffWhitespaceMode::IgnoreLeadingTrailing;
                                                    apply_settings(u, a, c, inl, sy,
                                                                   ce::DiffWhitespaceMode::IgnoreLeadingTrailing);
                                                  })
                                             .Checked(wm == ce::DiffWhitespaceMode::IgnoreLeadingTrailing));
                       entries.push_back(MenuItem(GetIdeString(runtime.get(), s::diff_opt_ws_all, "Ignore All Whitespace"),
                                                  [u, a, c, inl, sy, ws_mode, apply_settings] {
                                                    ws_mode = ce::DiffWhitespaceMode::IgnoreAll;
                                                    apply_settings(u, a, c, inl, sy, ce::DiffWhitespaceMode::IgnoreAll);
                                                  }).Checked(wm == ce::DiffWhitespaceMode::IgnoreAll));
                       entries.push_back(MenuSection{});
                       entries.push_back(MenuItem(GetIdeString(runtime.get(), s::diff_opt_inline_words, "Highlight Inline Word Changes"),
                                                  [u, a, c, inl, inline_changes, sy, wm, apply_settings] {
                                                    const bool next = !inl;
                                                    inline_changes = next;
                                                    apply_settings(u, a, c, next, sy, wm);
                                                  })
                                             .Checked(inl));
                       entries.push_back(MenuItem(GetIdeString(runtime.get(), s::diff_opt_sync_scroll, "Synchronize Scrolling"),
                                                  [u, a, c, inl, sy, sync_scroll, wm, apply_settings] {
                                                    const bool next = !sy;
                                                    sync_scroll = next;
                                                    apply_settings(u, a, c, inl, next, wm);
                                                  })
                                             .Checked(sy));
                       entries.push_back(MenuItem(GetIdeString(runtime.get(), s::diff_collapse_unchanged, "Collapse Unchanged Regions"),
                                                  [u, a, c, collapse_unchanged, inl, sy, wm, diff_ctrl, apply_settings] {
                                                    const bool next = !c;
                                                    collapse_unchanged = next;
                                                    apply_settings(u, a, next, inl, sy, wm);
                                                    if (next) {
                                                      (void)diff_ctrl.CollapseAllUnchangedRegions();
                                                    } else {
                                                      (void)diff_ctrl.ExpandAllUnchangedRegions();
                                                    }
                                                  })
                                             .Checked(c));
                       if (can_edit_modified) {
                         entries.push_back(MenuSection{});
                         entries.push_back(MakeIdeMenuItem(
                             "discard",
                             GetIdeString(runtime.get(), s::diff_revert_all_ellipsis, "Revert All Changes..."),
                             [runtime, dialog, diff_ctrl] {
                               namespace s = ::huxerui_ide::strings;
                               dialog.Show(
                                   GetIdeString(runtime.get(), s::diff_revert_all_title, "Revert All Changes?"),
                                   GetIdeString(runtime.get(), s::diff_revert_all_body,
                                                "Replace the modified document with the original baseline?"),
                                   GetIdeString(runtime.get(), s::diff_revert_all_confirm, "Revert All"),
                                   GetIdeString(runtime.get(), s::common_cancel, "Cancel"),
                                   [diff_ctrl] { (void)diff_ctrl.RevertAllHunks(); },
                                   [] {}
                               );
                             }));
                       }
                       menu.Show(opts_anchor, std::move(entries),
                                 MenuOptions{.placement = AnchorPlacement{AnchorSide::Below, AnchorAlignment::End}});
                     }))
          : View{},
      Divider(Axis::Vertical).With(Frame{.height = 14.0F}),
      Text(hunk_text)
          .Style(TextStyle{.font = Font::Monospace(11.0F), .foreground = pal.muted_text})
          .LineLimit(1)
          .With(Padding(EdgeInsets::Symmetric(2.0F, 0.0F))),
      prev_icon ? View(IconButton(*prev_icon, prev_change_label)
                           .With(Tooltip(prev_change_label))
                           .OnClick([diff_ctrl] { (void)diff_ctrl.GoToPreviousHunk(); }))
                : View{},
      next_icon ? View(IconButton(*next_icon, next_change_label)
                           .With(Tooltip(next_change_label))
                           .OnClick([diff_ctrl] { (void)diff_ctrl.GoToNextHunk(); }))
                : View{},
      !session->modified_target_uri.empty() && open_icon
          ? View(IconButton(*open_icon, open_working_label)
                     .With(Tooltip(open_file_label))
                     .OnClick([runtime, tasks, target = session->modified_target_uri] {
                       tasks.Launch([runtime, target]() -> Task<void> {
                         (void)co_await runtime->Documents()->OpenUriAsync(target);
                       });
                     }))
          : View{},
    }.With(
        Frame{.height = 32.0F},
        Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg}
    ),
    Divider(),
    ce::DiffEditor(diff_ctrl, std::move(opts))
        .With(Grow())
        .On<ce::DiffEvents::Ready>(schedule_initial_jump)
        .On<ce::DiffEvents::DiffUpdated>(
            [hunk_count, active_hunk, added_lines, deleted_lines](const ce::DiffUpdatedEvent& ev) {
              hunk_count = ev.result.stats.hunk_count;
              active_hunk = ev.active_hunk_index;
              added_lines = ev.result.stats.added_lines + ev.result.stats.modified_lines;
              deleted_lines = ev.result.stats.deleted_lines + ev.result.stats.modified_lines;
            })
        .On<ce::DiffEvents::ActiveHunkChanged>([active_hunk, sync_hunk_cursor](const ce::ActiveHunkChangedEvent& ev) {
          active_hunk = ev.hunk_index;
          sync_hunk_cursor(ev.hunk_index);
        }),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), Background{pal.editor_bg});
#else
  return Column {
    Spacer(),
    Text("Diff viewer requires HUXERUI_IDE_ENABLE_CODEEDITOR=ON.")
        .With(Foreground(theme.colors.on_surface_variant)),
    Spacer(),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Center));
#endif
}

} // namespace

[[huxerui::composable]]
View DiffDocumentView(std::shared_ptr<IdeRuntime> runtime, std::string uri) {
  const ThemeSpec& theme = UseTheme();
  const auto session = detail::RuntimeInternal::FindDiffSession(*runtime, uri);
  if (!session) {
    return Column {
      Spacer(),
      Text(UseIdeString(::huxerui_ide::strings::diff_unavailable, "Diff session unavailable."))
          .With(Foreground(theme.colors.on_surface_variant)),
      Spacer(),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Center));
  }

  if (detail::IsBinaryContent(session->original_text) || detail::IsBinaryContent(session->modified_text)) {
    return BinaryDiffDocumentView(std::move(runtime), *session);
  }
  return TextDiffDocumentView(std::move(runtime), std::move(uri), *session);
}

} // namespace huxerui::ide::ui
