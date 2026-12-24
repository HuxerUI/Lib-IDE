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

/// Builds a closed quadrilateral whose four vertices are smoothly rounded via quadratic Bezier corners.
inline Path RoundedQuad(Point p0, Point p1, Point p2, Point p3, float radius) {
  const std::array<Point, 4> pts{p0, p1, p2, p3};
  auto inset_toward = [](Point from, Point to, float dist) -> Point {
    const float dx = to.x - from.x;
    const float dy = to.y - from.y;
    const float len = std::hypot(dx, dy);
    if (len <= 1e-4F) {
      return from;
    }
    const float t = std::min(dist, len * 0.42F) / len;
    return Point{from.x + dx * t, from.y + dy * t};
  };

  Path path;
  for (std::size_t i = 0; i < 4; ++i) {
    const Point prev = pts[(i + 3) % 4];
    const Point curr = pts[i];
    const Point next = pts[(i + 1) % 4];
    const Point before = inset_toward(curr, prev, radius);
    const Point after = inset_toward(curr, next, radius);
    if (i == 0) {
      path.MoveTo(after);
    } else {
      path.LineTo(before);
      path.QuadraticTo(curr, after);
    }
  }
  const Point before0 = inset_toward(pts[0], pts[3], radius);
  const Point after0 = inset_toward(pts[0], pts[1], radius);
  path.LineTo(before0);
  path.QuadraticTo(pts[0], after0);
  path.Close();
  return path;
}

/// Enterprise-grade multi-layered full-color Nib brand emblem (cobalt-to-indigo gradient squircle
/// housing twin softly-rounded floating geometric prism layers). Render without `.Tint(...)`.
inline VectorAsset MakeNibEmblem(float size_dp) {
  return VectorAsset::Create({0.0F, 0.0F, 24.0F, 24.0F}, {size_dp, size_dp}, [](VectorBuilder& b) {
    const Path squircle = Path::RoundedRect({0.0F, 0.0F, 24.0F, 24.0F}, CornerRadii{6.0F});
    // Rich cobalt-to-indigo gradient squircle base.
    b.FillPath(squircle, LinearGradient{
                             .start = {0.0F, 0.0F},
                             .end = {1.0F, 1.0F},
                             .stops = {
                                 {0.0F, Color::Rgb(92, 142, 252)},
                                 {0.50F, Color::Rgb(61, 102, 232)},
                                 {1.0F, Color::Rgb(42, 66, 194)},
                             },
                         });

    b.PushClip(squircle);
    // Soft upper-left ambient glass sheen.
    b.FillPath(squircle, RadialGradient{
                             .center = {0.20F, 0.12F},
                             .radius = {0.72F, 0.68F},
                             .stops = {
                                 {0.0F, Color::Rgb(255, 255, 255, 0.24F)},
                                 {1.0F, Color::Rgb(255, 255, 255, 0.0F)},
                             },
                         });

    // Secondary frosted-glass lower prism layer.
    const Path lower_facet = RoundedQuad({12.0F, 10.8F}, {18.6F, 14.6F}, {12.0F, 18.7F}, {5.4F, 14.6F}, 1.65F);
    b.FillPath(lower_facet, LinearGradient{
                                .start = {0.0F, 0.0F},
                                .end = {1.0F, 1.0F},
                                .stops = {
                                    {0.0F, Color::Rgb(230, 240, 255, 0.56F)},
                                    {1.0F, Color::Rgb(186, 210, 255, 0.36F)},
                                },
                            });

    // Subtle elevation shadow beneath upper prism facet for physical depth.
    const Path upper_shadow = RoundedQuad({12.0F, 6.0F}, {18.6F, 9.8F}, {12.0F, 13.7F}, {5.4F, 9.8F}, 1.65F);
    b.FillPath(upper_shadow, Color::Rgb(16, 30, 110, 0.22F));

    // Primary luminous white upper prism layer.
    const Path upper_facet = RoundedQuad({12.0F, 5.2F}, {18.6F, 9.0F}, {12.0F, 12.9F}, {5.4F, 9.0F}, 1.65F);
    b.FillPath(upper_facet, LinearGradient{
                                .start = {0.0F, 0.0F},
                                .end = {1.0F, 1.0F},
                                .stops = {
                                    {0.0F, Color::Rgb(255, 255, 255, 1.0F)},
                                    {1.0F, Color::Rgb(232, 241, 255, 0.94F)},
                                },
                            });

    // Delicate top-lit specular inner rim.
    b.StrokePath(Path::RoundedRect({0.55F, 0.55F, 22.9F, 22.9F}, CornerRadii{5.5F}),
                 LinearGradient{
                     .start = {0.0F, 0.0F},
                     .end = {0.0F, 1.0F},
                     .stops = {
                         {0.0F, Color::Rgb(255, 255, 255, 0.30F)},
                         {1.0F, Color::Rgb(255, 255, 255, 0.06F)},
                     },
                 },
                 StrokeStyle{.width = 0.85F});
    b.PopClip();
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

} // namespace icon_geom

/// Resolves a crisp, optically fine-weighted vector icon by logical IDE icon identifier.
inline std::optional<VectorAsset> ResolveIdeIcon(std::string_view icon_id, float size_dp = 15.0F) {
  // Bespoke precision-drafted geometric icons for core IDE identity & layout chrome.
  if (icon_id == "nib") return icon_geom::MakeNibEmblem(size_dp);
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
