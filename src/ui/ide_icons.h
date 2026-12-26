#pragma once

/// @file
/// @brief High-precision IDE iconography combining bespoke handcrafted geometric VectorAssets
///        and optically fine-stroked Lucide vector glyphs.

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string_view>

#include <huxerui/paint.h>
#include <huxerui/vector.h>

#if defined(HUXERUI_IDE_HAS_ICONS)
#include <huxerui/icons/core.h>
#include <huxerui/icons/lucide.h>
#endif

namespace huxerui::ide::ui {
namespace icon_geom {

inline StrokeStyle IdeStroke(float width) noexcept {
  return StrokeStyle{.width = width, .cap = StrokeCap::Round, .join = StrokeJoin::Round};
}

/// Neutral modern geometric IDE emblem used when a host application does not supply `IdeOptions::app_icon_factory`.
inline VectorAsset MakeDefaultIdeEmblem(float size_dp) {
  return VectorAsset::Create({0.0F, 0.0F, 300.0F, 300.0F}, {size_dp, size_dp}, [](VectorBuilder& b) {
    const Path tile = Path::RoundedRect({3.0F, 3.0F, 294.0F, 294.0F}, CornerRadii{68.0F});
    b.FillPath(tile, LinearGradient{
                         .start = {0.0F, 0.0F},
                         .end = {1.0F, 1.0F},
                         .stops = {
                             {0.0F, Color::Rgb(255, 255, 255)},
                             {1.0F, Color::Rgb(244, 248, 252)},
                         },
                     });
    b.StrokePath(tile, Color::Rgb(15, 23, 42, 0.095F), StrokeStyle{.width = 5.5F});

    // Clean dual-chevron geometric IDE mark (`<>`) in fresh sky-to-azure tones.
    Path left_chev;
    left_chev.MoveTo({132.0F, 72.0F});
    left_chev.LineTo({64.0F, 150.0F});
    left_chev.LineTo({132.0F, 228.0F});
    left_chev.LineTo({158.0F, 202.0F});
    left_chev.LineTo({112.0F, 150.0F});
    left_chev.LineTo({158.0F, 98.0F});
    left_chev.Close();
    b.FillPath(left_chev, LinearGradient{
                              .start = {0.0F, 0.0F},
                              .end = {1.0F, 1.0F},
                              .stops = {
                                  {0.0F, Color::Rgb(56, 189, 248)},
                                  {1.0F, Color::Rgb(37, 99, 235)},
                              },
                          });

    Path right_chev;
    right_chev.MoveTo({168.0F, 72.0F});
    right_chev.LineTo({236.0F, 150.0F});
    right_chev.LineTo({168.0F, 228.0F});
    right_chev.LineTo({142.0F, 202.0F});
    right_chev.LineTo({188.0F, 150.0F});
    right_chev.LineTo({142.0F, 98.0F});
    right_chev.Close();
    b.FillPath(right_chev, LinearGradient{
                               .start = {0.0F, 0.0F},
                               .end = {1.0F, 1.0F},
                               .stops = {
                                   {0.0F, Color::Rgb(52, 211, 153)},
                                   {0.55F, Color::Rgb(34, 211, 238)},
                                   {1.0F, Color::Rgb(14, 165, 233)},
                               },
                           });
  });
}

/// Soft precision 16x16 docking layout icon (Left / Right / Bottom) with rounded active fill.
inline VectorAsset MakePanelDockIcon(float size_dp, int edge /* 0=left, 1=right, 2=bottom */, bool filled) {
  return VectorAsset::Create({0.0F, 0.0F, 16.0F, 16.0F}, {size_dp, size_dp}, [edge, filled](VectorBuilder& b) {
    const StrokeStyle stroke = IdeStroke(1.2F);
    b.StrokePath(Path::RoundedRect({1.75F, 2.25F, 12.5F, 11.5F}, CornerRadii{3.0F}), Color::Black(), stroke);

    if (edge == 0) {
      if (filled) {
        b.FillPath(Path::RoundedRect({2.8F, 3.2F, 3.4F, 9.6F}, CornerRadii{1.6F}), Color::Black());
      } else {
        Path div;
        div.MoveTo({6.0F, 2.8F}).LineTo({6.0F, 13.2F});
        b.StrokePath(div, Color::Black(), stroke);
      }
    } else if (edge == 1) {
      if (filled) {
        b.FillPath(Path::RoundedRect({9.8F, 3.2F, 3.4F, 9.6F}, CornerRadii{1.6F}), Color::Black());
      } else {
        Path div;
        div.MoveTo({10.0F, 2.8F}).LineTo({10.0F, 13.2F});
        b.StrokePath(div, Color::Black(), stroke);
      }
    } else {
      if (filled) {
        b.FillPath(Path::RoundedRect({2.8F, 9.4F, 10.4F, 3.4F}, CornerRadii{1.6F}), Color::Black());
      } else {
        Path div;
        div.MoveTo({2.3F, 9.5F}).LineTo({13.7F, 9.5F});
        b.StrokePath(div, Color::Black(), stroke);
      }
    }
  });
}

/// Soft precision 16x16 split editor + live preview icon.
inline VectorAsset MakeSplitPreviewIcon(float size_dp) {
  return VectorAsset::Create({0.0F, 0.0F, 16.0F, 16.0F}, {size_dp, size_dp}, [](VectorBuilder& b) {
    const StrokeStyle stroke = IdeStroke(1.2F);
    b.StrokePath(Path::RoundedRect({1.75F, 2.25F, 12.5F, 11.5F}, CornerRadii{3.0F}), Color::Black(), stroke);
    Path mid;
    mid.MoveTo({8.0F, 2.8F}).LineTo({8.0F, 13.2F});
    b.StrokePath(mid, Color::Black(), stroke);
    Path l1;
    l1.MoveTo({3.7F, 5.8F}).LineTo({6.2F, 5.8F});
    Path l2;
    l2.MoveTo({3.7F, 8.0F}).LineTo({5.7F, 8.0F});
    Path l3;
    l3.MoveTo({3.7F, 10.2F}).LineTo({6.2F, 10.2F});
    b.StrokePath(l1, Color::Black(), IdeStroke(1.15F));
    b.StrokePath(l2, Color::Black(), IdeStroke(1.15F));
    b.StrokePath(l3, Color::Black(), IdeStroke(1.15F));
    b.FillPath(Path::RoundedRect({9.6F, 4.9F, 3.0F, 6.2F}, CornerRadii{1.2F}), Color::Black());
  });
}

/// Soft precision 16x16 Side-by-Side Diff icon.
inline VectorAsset MakeDiffSideBySideIcon(float size_dp) {
  return VectorAsset::Create({0.0F, 0.0F, 16.0F, 16.0F}, {size_dp, size_dp}, [](VectorBuilder& b) {
    const StrokeStyle stroke = IdeStroke(1.2F);
    b.StrokePath(Path::RoundedRect({1.75F, 2.25F, 12.5F, 11.5F}, CornerRadii{3.0F}), Color::Black(), stroke);
    Path mid;
    mid.MoveTo({8.0F, 2.8F}).LineTo({8.0F, 13.2F});
    b.StrokePath(mid, Color::Black(), stroke);
    Path minus;
    minus.MoveTo({3.8F, 8.0F}).LineTo({6.0F, 8.0F});
    b.StrokePath(minus, Color::Black(), IdeStroke(1.25F));
    Path ph;
    ph.MoveTo({10.0F, 8.0F}).LineTo({12.2F, 8.0F});
    Path pv;
    pv.MoveTo({11.1F, 6.9F}).LineTo({11.1F, 9.1F});
    b.StrokePath(ph, Color::Black(), IdeStroke(1.25F));
    b.StrokePath(pv, Color::Black(), IdeStroke(1.25F));
  });
}

/// Soft precision 16x16 Unified Diff icon.
inline VectorAsset MakeDiffUnifiedIcon(float size_dp) {
  return VectorAsset::Create({0.0F, 0.0F, 16.0F, 16.0F}, {size_dp, size_dp}, [](VectorBuilder& b) {
    const StrokeStyle stroke = IdeStroke(1.2F);
    b.StrokePath(Path::RoundedRect({1.75F, 2.25F, 12.5F, 11.5F}, CornerRadii{3.0F}), Color::Black(), stroke);
    Path m;
    m.MoveTo({4.3F, 5.8F}).LineTo({11.7F, 5.8F});
    b.StrokePath(m, Color::Black(), IdeStroke(1.2F));
    Path ph;
    ph.MoveTo({4.3F, 10.2F}).LineTo({6.5F, 10.2F});
    Path pv;
    pv.MoveTo({5.4F, 9.1F}).LineTo({5.4F, 11.3F});
    Path l;
    l.MoveTo({8.2F, 10.2F}).LineTo({11.7F, 10.2F});
    b.StrokePath(ph, Color::Black(), IdeStroke(1.2F));
    b.StrokePath(pv, Color::Black(), IdeStroke(1.2F));
    b.StrokePath(l, Color::Black(), IdeStroke(1.2F));
  });
}

/// Precision 16x16 Aligned Diff Spacers icon (paired aligned horizontal blocks with center alignment bar).
inline VectorAsset MakeDiffAlignIcon(float size_dp) {
  return VectorAsset::Create({0.0F, 0.0F, 16.0F, 16.0F}, {size_dp, size_dp}, [](VectorBuilder& b) {
    const StrokeStyle s = IdeStroke(1.25F);
    // Top aligned pair.
    Path l1;
    l1.MoveTo({2.0F, 4.2F}).LineTo({6.6F, 4.2F});
    Path r1;
    r1.MoveTo({9.4F, 4.2F}).LineTo({14.0F, 4.2F});
    b.StrokePath(l1, Color::Black(), s);
    b.StrokePath(r1, Color::Black(), s);
    // Middle aligned block + spacer indicator.
    b.FillPath(Path::RoundedRect({2.0F, 6.8F, 4.6F, 2.4F}, CornerRadii{0.9F}), Color::Black());
    b.StrokePath(Path::RoundedRect({9.4F, 6.8F, 4.6F, 2.4F}, CornerRadii{0.9F}), Color::Black(),
                 StrokeStyle{.width = 1.1F, .cap = StrokeCap::Round, .join = StrokeJoin::Round});
    // Bottom aligned pair.
    Path l3;
    l3.MoveTo({2.0F, 11.8F}).LineTo({6.6F, 11.8F});
    Path r3;
    r3.MoveTo({9.4F, 11.8F}).LineTo({14.0F, 11.8F});
    b.StrokePath(l3, Color::Black(), s);
    b.StrokePath(r3, Color::Black(), s);
  });
}

/// Precision 16x16 Debug Step Over icon (arched arrow stepping over a dot).
inline VectorAsset MakeDebugStepOverIcon(float size_dp) {
  return VectorAsset::Create({0.0F, 0.0F, 16.0F, 16.0F}, {size_dp, size_dp}, [](VectorBuilder& b) {
    const StrokeStyle s = IdeStroke(1.3F);
    Path arc;
    arc.MoveTo({2.6F, 8.8F});
    arc.QuadraticTo({8.0F, 1.8F}, {13.0F, 8.4F});
    b.StrokePath(arc, Color::Black(), s);
    Path head;
    head.MoveTo({10.1F, 8.5F}).LineTo({13.2F, 8.6F}).LineTo({12.9F, 5.5F});
    b.StrokePath(head, Color::Black(), s);
    b.FillPath(Path::RoundedRect({6.3F, 10.6F, 3.4F, 3.4F}, CornerRadii{1.7F}), Color::Black());
  });
}

/// Precision 16x16 Debug Step Into icon (downward arrow pointing onto a dot).
inline VectorAsset MakeDebugStepIntoIcon(float size_dp) {
  return VectorAsset::Create({0.0F, 0.0F, 16.0F, 16.0F}, {size_dp, size_dp}, [](VectorBuilder& b) {
    const StrokeStyle s = IdeStroke(1.3F);
    Path stem;
    stem.MoveTo({8.0F, 2.2F}).LineTo({8.0F, 9.2F});
    b.StrokePath(stem, Color::Black(), s);
    Path head;
    head.MoveTo({5.0F, 6.4F}).LineTo({8.0F, 9.4F}).LineTo({11.0F, 6.4F});
    b.StrokePath(head, Color::Black(), s);
    b.FillPath(Path::RoundedRect({6.3F, 11.0F, 3.4F, 3.4F}, CornerRadii{1.7F}), Color::Black());
  });
}

/// Precision 16x16 Debug Step Out icon (upward arrow rising from a dot).
inline VectorAsset MakeDebugStepOutIcon(float size_dp) {
  return VectorAsset::Create({0.0F, 0.0F, 16.0F, 16.0F}, {size_dp, size_dp}, [](VectorBuilder& b) {
    const StrokeStyle s = IdeStroke(1.3F);
    Path stem;
    stem.MoveTo({8.0F, 9.4F}).LineTo({8.0F, 2.4F});
    b.StrokePath(stem, Color::Black(), s);
    Path head;
    head.MoveTo({5.0F, 5.2F}).LineTo({8.0F, 2.2F}).LineTo({11.0F, 5.2F});
    b.StrokePath(head, Color::Black(), s);
    b.FillPath(Path::RoundedRect({6.3F, 11.0F, 3.4F, 3.4F}, CornerRadii{1.7F}), Color::Black());
  });
}

/// Precision upright 24x24 Extensions puzzle piece icon (matching Lucide optical stroke weight).
inline VectorAsset MakeExtensionsPuzzleIcon(float size_dp) {
  const float optical_stroke = size_dp <= 12.5F ? 1.15F : (size_dp <= 16.0F ? 1.25F : 1.38F);
  const float stroke_24 = optical_stroke * (24.0F / std::max(size_dp, 1.0F));
  return VectorAsset::Create({0.0F, 0.0F, 24.0F, 24.0F}, {size_dp, size_dp}, [stroke_24](VectorBuilder& b) {
    // Upright square body (3.0..16.5, 7.5..21.0) with outward top & right puzzle tabs
    // and clean semicircular inward bottom & left sockets, optically centered at (12, 12).
    Path p;
    p.MoveTo({5.0F, 7.5F})
        .LineTo({8.1F, 7.5F})
        .ArcTo({2.5F, 2.5F}, 0.0F, ArcSize::Large, ArcDirection::Clockwise, {11.4F, 7.5F})
        .LineTo({14.5F, 7.5F})
        .ArcTo({2.0F, 2.0F}, 0.0F, ArcSize::Small, ArcDirection::Clockwise, {16.5F, 9.5F})
        .LineTo({16.5F, 12.6F})
        .ArcTo({2.5F, 2.5F}, 0.0F, ArcSize::Large, ArcDirection::Clockwise, {16.5F, 15.9F})
        .LineTo({16.5F, 19.0F})
        .ArcTo({2.0F, 2.0F}, 0.0F, ArcSize::Small, ArcDirection::Clockwise, {14.5F, 21.0F})
        .LineTo({12.0F, 21.0F})
        .ArcTo({2.25F, 2.25F}, 0.0F, ArcSize::Small, ArcDirection::CounterClockwise, {9.75F, 18.75F})
        .ArcTo({2.25F, 2.25F}, 0.0F, ArcSize::Small, ArcDirection::CounterClockwise, {7.5F, 21.0F})
        .LineTo({5.0F, 21.0F})
        .ArcTo({2.0F, 2.0F}, 0.0F, ArcSize::Small, ArcDirection::Clockwise, {3.0F, 19.0F})
        .LineTo({3.0F, 16.5F})
        .ArcTo({2.25F, 2.25F}, 0.0F, ArcSize::Small, ArcDirection::CounterClockwise, {5.25F, 14.25F})
        .ArcTo({2.25F, 2.25F}, 0.0F, ArcSize::Small, ArcDirection::CounterClockwise, {3.0F, 12.0F})
        .LineTo({3.0F, 9.5F})
        .ArcTo({2.0F, 2.0F}, 0.0F, ArcSize::Small, ArcDirection::Clockwise, {5.0F, 7.5F})
        .Close();
    b.StrokePath(p, Color::Black(), IdeStroke(stroke_24));
  });
}

} // namespace icon_geom

/// Resolves a crisp, optically fine-weighted vector icon by logical IDE icon identifier.
inline std::optional<VectorAsset> ResolveIdeIcon(std::string_view icon_id, float size_dp = 15.0F) {
  // Bespoke precision-drafted geometric icons for core IDE identity & layout chrome.
  if (icon_id == "ide_default") return icon_geom::MakeDefaultIdeEmblem(size_dp);
  if (icon_id == "panel_left") return icon_geom::MakePanelDockIcon(size_dp, 0, false);
  if (icon_id == "panel_left_active") return icon_geom::MakePanelDockIcon(size_dp, 0, true);
  if (icon_id == "panel_right") return icon_geom::MakePanelDockIcon(size_dp, 1, false);
  if (icon_id == "panel_right_active") return icon_geom::MakePanelDockIcon(size_dp, 1, true);
  if (icon_id == "panel_bottom") return icon_geom::MakePanelDockIcon(size_dp, 2, false);
  if (icon_id == "panel_bottom_active") return icon_geom::MakePanelDockIcon(size_dp, 2, true);
  if (icon_id == "view_split") return icon_geom::MakeSplitPreviewIcon(size_dp);
  if (icon_id == "diff_side_by_side") return icon_geom::MakeDiffSideBySideIcon(size_dp);
  if (icon_id == "diff_unified") return icon_geom::MakeDiffUnifiedIcon(size_dp);
  if (icon_id == "diff_align") return icon_geom::MakeDiffAlignIcon(size_dp);
  if (icon_id == "debug_step_over") return icon_geom::MakeDebugStepOverIcon(size_dp);
  if (icon_id == "debug_step_into") return icon_geom::MakeDebugStepIntoIcon(size_dp);
  if (icon_id == "debug_step_out") return icon_geom::MakeDebugStepOutIcon(size_dp);
  if (icon_id == "extensions" || icon_id == "puzzle") return icon_geom::MakeExtensionsPuzzleIcon(size_dp);

#if defined(HUXERUI_IDE_HAS_ICONS)
  namespace ic = huxerui::icons;
  // Optical stroke weighting matched to Linear / Zed / SF Symbols Regular feel (never chunky at small sizes).
  const float optical_stroke = size_dp <= 12.5F ? 1.15F : (size_dp <= 16.0F ? 1.25F : 1.38F);
  const ic::VectorOptions opts{
      .intrinsic_size = size_dp,
      .stroke_width = optical_stroke,
      .absolute_stroke_width = true,
  };
  if (icon_id == "explorer" || icon_id == "files") return ic::ToVectorAsset(ic::files, opts);
  if (icon_id == "folder_tree") return ic::ToVectorAsset(ic::folder_tree, opts);
  if (icon_id == "search") return ic::ToVectorAsset(ic::search, opts);
  if (icon_id == "git" || icon_id == "git_branch") return ic::ToVectorAsset(ic::git_branch, opts);
  if (icon_id == "git_commit") return ic::ToVectorAsset(ic::git_commit_vertical, opts);
  if (icon_id == "git_merge") return ic::ToVectorAsset(ic::git_merge, opts);
  if (icon_id == "terminal") return ic::ToVectorAsset(ic::square_terminal, opts);
  if (icon_id == "output") return ic::ToVectorAsset(ic::scroll_text, opts);
  if (icon_id == "folder") return ic::ToVectorAsset(ic::folder_closed, opts);
  if (icon_id == "folder_open") return ic::ToVectorAsset(ic::folder_open, opts);
  if (icon_id == "folder_plus") return ic::ToVectorAsset(ic::folder_plus, opts);
  if (icon_id == "file") return ic::ToVectorAsset(ic::file, opts);
  if (icon_id == "file_code") return ic::ToVectorAsset(ic::file_code, opts);
  if (icon_id == "file_braces") return ic::ToVectorAsset(ic::file_braces, opts);
  if (icon_id == "file_terminal") return ic::ToVectorAsset(ic::file_terminal, opts);
  if (icon_id == "file_text") return ic::ToVectorAsset(ic::file_text, opts);
  if (icon_id == "file_plus") return ic::ToVectorAsset(ic::file_plus, opts);
  if (icon_id == "file_diff") return ic::ToVectorAsset(ic::file_diff, opts);
  if (icon_id == "plus") return ic::ToVectorAsset(ic::plus, opts);
  if (icon_id == "minus") return ic::ToVectorAsset(ic::minus, opts);
  if (icon_id == "close") return ic::ToVectorAsset(ic::x, opts);
  if (icon_id == "circle_x") return ic::ToVectorAsset(ic::circle_x, opts);
  if (icon_id == "refresh") return ic::ToVectorAsset(ic::refresh_cw, opts);
  if (icon_id == "rotate_ccw" || icon_id == "discard") return ic::ToVectorAsset(ic::rotate_ccw, opts);
  if (icon_id == "save") return ic::ToVectorAsset(ic::save, opts);
  if (icon_id == "sun") return ic::ToVectorAsset(ic::sun, opts);
  if (icon_id == "moon") return ic::ToVectorAsset(ic::moon, opts);
  if (icon_id == "palette") return ic::ToVectorAsset(ic::palette, opts);
  if (icon_id == "command") return ic::ToVectorAsset(ic::command, opts);
  if (icon_id == "menu") return ic::ToVectorAsset(ic::menu, opts);
  if (icon_id == "ellipsis") return ic::ToVectorAsset(ic::ellipsis, opts);
  if (icon_id == "columns") return ic::ToVectorAsset(ic::columns_2, opts);
  if (icon_id == "rows") return ic::ToVectorAsset(ic::rows_2, opts);
  if (icon_id == "diff") return ic::ToVectorAsset(ic::git_compare, opts);
  if (icon_id == "eye" || icon_id == "view_preview") return ic::ToVectorAsset(ic::book_open, opts);
  if (icon_id == "code" || icon_id == "view_source") return ic::ToVectorAsset(ic::code_xml, opts);
  if (icon_id == "chevron_up") return ic::ToVectorAsset(ic::chevron_up, opts);
  if (icon_id == "chevron_down") return ic::ToVectorAsset(ic::chevron_down, opts);
  if (icon_id == "chevron_right") return ic::ToVectorAsset(ic::chevron_right, opts);
  if (icon_id == "chevron_left") return ic::ToVectorAsset(ic::chevron_left, opts);
  if (icon_id == "arrow_up") return ic::ToVectorAsset(ic::arrow_up, opts);
  if (icon_id == "arrow_down") return ic::ToVectorAsset(ic::arrow_down, opts);
  if (icon_id == "collapse_all") return ic::ToVectorAsset(ic::chevrons_down_up, opts);
  if (icon_id == "expand_all") return ic::ToVectorAsset(ic::chevrons_up_down, opts);
  if (icon_id == "settings") return ic::ToVectorAsset(ic::settings, opts);
  if (icon_id == "sliders") return ic::ToVectorAsset(ic::sliders_horizontal, opts);
  if (icon_id == "pin") return ic::ToVectorAsset(ic::pin, opts);
  if (icon_id == "pin_off") return ic::ToVectorAsset(ic::pin_off, opts);
  if (icon_id == "copy") return ic::ToVectorAsset(ic::copy, opts);
  if (icon_id == "scissors" || icon_id == "cut") return ic::ToVectorAsset(ic::scissors, opts);
  if (icon_id == "clipboard" || icon_id == "paste") return ic::ToVectorAsset(ic::clipboard, opts);
  if (icon_id == "trash" || icon_id == "delete") return ic::ToVectorAsset(ic::trash, opts);
  if (icon_id == "pencil" || icon_id == "rename") return ic::ToVectorAsset(ic::pencil, opts);
  if (icon_id == "undo") return ic::ToVectorAsset(ic::undo_2, opts);
  if (icon_id == "redo") return ic::ToVectorAsset(ic::redo_2, opts);
  if (icon_id == "wrap") return ic::ToVectorAsset(ic::text_wrap, opts);
  if (icon_id == "replace") return ic::ToVectorAsset(ic::replace, opts);
  if (icon_id == "replace_all") return ic::ToVectorAsset(ic::replace_all, opts);
  if (icon_id == "filter") return ic::ToVectorAsset(ic::list_filter, opts);
  if (icon_id == "funnel") return ic::ToVectorAsset(ic::funnel, opts);
  if (icon_id == "check") return ic::ToVectorAsset(ic::check, opts);
  if (icon_id == "check_all") return ic::ToVectorAsset(ic::check_check, opts);
  if (icon_id == "clock" || icon_id == "history") return ic::ToVectorAsset(ic::clock, opts);
  if (icon_id == "maximize") return ic::ToVectorAsset(ic::maximize_2, opts);
  if (icon_id == "minimize") return ic::ToVectorAsset(ic::minimize_2, opts);
  if (icon_id == "external_link") return ic::ToVectorAsset(ic::external_link, opts);
  if (icon_id == "eraser") return ic::ToVectorAsset(ic::eraser, opts);
  if (icon_id == "tree_view") return ic::ToVectorAsset(ic::list_tree, opts);
  if (icon_id == "list_view") return ic::ToVectorAsset(ic::list, opts);
  if (icon_id == "case_sensitive") return ic::ToVectorAsset(ic::case_sensitive, opts);
  if (icon_id == "whole_word") return ic::ToVectorAsset(ic::whole_word, opts);
  if (icon_id == "regex") return ic::ToVectorAsset(ic::regex, opts);
  if (icon_id == "stash_save") return ic::ToVectorAsset(ic::archive_arrow_down, opts);
  if (icon_id == "stash_pop") return ic::ToVectorAsset(ic::archive_arrow_up, opts);
  if (icon_id == "zoom_in") return ic::ToVectorAsset(ic::zoom_in, opts);
  if (icon_id == "zoom_out") return ic::ToVectorAsset(ic::zoom_out, opts);
  if (icon_id == "whitespace") return ic::ToVectorAsset(ic::pilcrow, opts);
  if (icon_id == "sparkles") return ic::ToVectorAsset(ic::sparkles, opts);
  if (icon_id == "play" || icon_id == "run") return ic::ToVectorAsset(ic::play, opts);
  if (icon_id == "pause" || icon_id == "debug_pause") return ic::ToVectorAsset(ic::pause, opts);
  if (icon_id == "bug" || icon_id == "debug") return ic::ToVectorAsset(ic::bug, opts);
  if (icon_id == "debug_play") return ic::ToVectorAsset(ic::bug_play, opts);
  if (icon_id == "stop") return ic::ToVectorAsset(ic::square, opts);
  if (icon_id == "build" || icon_id == "hammer") return ic::ToVectorAsset(ic::hammer, opts);
  if (icon_id == "wrench") return ic::ToVectorAsset(ic::wrench, opts);
  if (icon_id == "layers" || icon_id == "project") return ic::ToVectorAsset(ic::layers, opts);
  if (icon_id == "package") return ic::ToVectorAsset(ic::package, opts);
  if (icon_id == "blocks") return ic::ToVectorAsset(ic::blocks, opts);
  if (icon_id == "plug") return ic::ToVectorAsset(ic::plug, opts);
  if (icon_id == "cpu") return ic::ToVectorAsset(ic::cpu, opts);
  if (icon_id == "smartphone") return ic::ToVectorAsset(ic::smartphone, opts);
  if (icon_id == "monitor") return ic::ToVectorAsset(ic::monitor, opts);
  if (icon_id == "laptop") return ic::ToVectorAsset(ic::laptop, opts);
  if (icon_id == "globe") return ic::ToVectorAsset(ic::globe, opts);
  if (icon_id == "circle_check") return ic::ToVectorAsset(ic::circle_check, opts);
  if (icon_id == "warning") return ic::ToVectorAsset(ic::triangle_exclamation_point, opts);
  if (icon_id == "info") return ic::ToVectorAsset(ic::info, opts);
  return std::nullopt;
#else
  (void)icon_id;
  (void)size_dp;
  return std::nullopt;
#endif
}

/// Resolves a semantically categorized file or folder icon by filename and expansion state.
inline std::optional<VectorAsset> ResolveFileIcon(std::string_view filename, bool is_directory, bool expanded,
                                                  float size_dp = 14.0F) {
  if (is_directory) {
    return ResolveIdeIcon(expanded ? "folder_open" : "folder", size_dp);
  }
  if (filename == "CMakeLists.txt" || filename == "Makefile" || filename == "Dockerfile") {
    return ResolveIdeIcon("file_terminal", size_dp);
  }
  const std::size_t dot = filename.find_last_of('.');
  if (dot != std::string_view::npos && dot + 1 < filename.size()) {
    const std::string_view ext = filename.substr(dot + 1);
    if (ext == "json" || ext == "jsonc" || ext == "yaml" || ext == "yml" || ext == "toml" || ext == "xml") {
      return ResolveIdeIcon("file_braces", size_dp);
    }
    if (ext == "sh" || ext == "zsh" || ext == "bash" || ext == "cmake" || ext == "bat" || ext == "ps1") {
      return ResolveIdeIcon("file_terminal", size_dp);
    }
    if (ext == "cpp" || ext == "cc" || ext == "cxx" || ext == "c" || ext == "h" || ext == "hpp" || ext == "hh" ||
        ext == "mm" || ext == "m" || ext == "rs" || ext == "go" || ext == "py" || ext == "ts" || ext == "tsx" ||
        ext == "js" || ext == "jsx" || ext == "kt" || ext == "kts" || ext == "java" || ext == "swift" ||
        ext == "html" || ext == "css" || ext == "sql" || ext == "dart") {
      return ResolveIdeIcon("file_code", size_dp);
    }
    if (ext == "md" || ext == "markdown" || ext == "mdx" || ext == "txt" || ext == "rst") {
      return ResolveIdeIcon("file_text", size_dp);
    }
    if (ext == "diff" || ext == "patch") {
      return ResolveIdeIcon("file_diff", size_dp);
    }
  }
  return ResolveIdeIcon("file", size_dp);
}

} // namespace huxerui::ide::ui
