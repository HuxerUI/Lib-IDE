#pragma once

/// @file
/// @brief Bespoke HuxerUI-family faceted origami brand emblem for Nib.
///
/// Exact geometric twin of the six-platform Nib App Icon (`examples/nib/platform/*`):
/// luminous white squircle tile housing 180-degree symmetric 45-degree folded Sky/Cyan/Emerald
/// origami planes separated by uniform negative-space diagonal channels.

#include <huxerui/paint.h>
#include <huxerui/vector.h>

namespace nib {

inline huxerui::VectorAsset MakeNibBrandIcon(float size_dp) {
  using namespace huxerui;
  return VectorAsset::Create({0.0F, 0.0F, 300.0F, 300.0F}, {size_dp, size_dp}, [](VectorBuilder& b) {
    auto poly = [](std::initializer_list<Point> pts) {
      Path p;
      bool first = true;
      for (const Point pt : pts) {
        if (first) {
          p.MoveTo(pt);
          first = false;
        } else {
          p.LineTo(pt);
        }
      }
      p.Close();
      return p;
    };

    // Crisp luminous white squircle base with delicate ambient hairline rim for light & dark title bars.
    const Path tile = Path::RoundedRect({3.0F, 3.0F, 294.0F, 294.0F}, CornerRadii{68.0F});
    b.FillPath(tile, LinearGradient{
                         .start = {0.0F, 0.0F},
                         .end = {1.0F, 1.0F},
                         .stops = {
                             {0.0F, Color::Rgb(255, 255, 255)},
                             {1.0F, Color::Rgb(246, 249, 252)},
                         },
                     });
    b.StrokePath(tile, Color::Rgb(15, 23, 42, 0.095F), StrokeStyle{.width = 5.5F});

    // Coordinates match the master 300x300 SVG (`translate(30, 30)` baked in).
    // 1. Lower-Left Cobalt Pillar (exact 45-degree edge, uniform 14.14px channel below ribbon).
    b.FillPath(
        poly({{58.0F, 134.0F}, {114.0F, 190.0F}, {114.0F, 242.0F}, {58.0F, 242.0F}}),
        LinearGradient{
            .start = {0.0F, 0.0F},
            .end = {1.0F, 1.0F},
            .stops = {
                {0.0F, Color::Rgb(56, 189, 248)},
                {1.0F, Color::Rgb(37, 99, 235)},
            },
        }
    );
    b.FillPath(poly({{58.0F, 134.0F}, {114.0F, 190.0F}, {58.0F, 190.0F}}), Color::Rgb(29, 78, 216, 0.20F));
    b.FillPath(poly({{114.0F, 190.0F}, {114.0F, 242.0F}, {58.0F, 242.0F}}), Color::Rgb(255, 255, 255, 0.16F));

    // 2. Upper-Right Azure Pillar (exact 180-degree rotational mirror).
    b.FillPath(
        poly({{242.0F, 166.0F}, {186.0F, 110.0F}, {186.0F, 58.0F}, {242.0F, 58.0F}}),
        LinearGradient{
            .start = {1.0F, 1.0F},
            .end = {0.0F, 0.0F},
            .stops = {
                {0.0F, Color::Rgb(37, 99, 235)},
                {0.55F, Color::Rgb(14, 165, 233)},
                {1.0F, Color::Rgb(56, 189, 248)},
            },
        }
    );
    b.FillPath(poly({{186.0F, 58.0F}, {242.0F, 58.0F}, {186.0F, 110.0F}}), Color::Rgb(255, 255, 255, 0.24F));
    b.FillPath(poly({{186.0F, 110.0F}, {242.0F, 110.0F}, {242.0F, 166.0F}}), Color::Rgb(29, 78, 216, 0.18F));

    // 3. Sweeping Emerald -> Cyan -> Sky Origami Diagonal Ribbon (exact 45-degree centerline spine).
    b.FillPath(
        poly({{58.0F, 58.0F}, {114.0F, 58.0F}, {242.0F, 186.0F}, {242.0F, 242.0F}, {186.0F, 242.0F}, {58.0F, 114.0F}}),
        LinearGradient{
            .start = {0.0F, 0.0F},
            .end = {1.0F, 1.0F},
            .stops = {
                {0.0F, Color::Rgb(52, 211, 153)},
                {0.50F, Color::Rgb(34, 211, 238)},
                {1.0F, Color::Rgb(14, 165, 233)},
            },
        }
    );
    // Sunlit upper-right fold plane along the exact mathematical diagonal spine.
    b.FillPath(poly({{58.0F, 58.0F}, {114.0F, 58.0F}, {242.0F, 186.0F}, {242.0F, 242.0F}}),
               Color::Rgb(255, 255, 255, 0.20F));
    // Luminous top-left origami catchlight & cool bottom-right fold depth.
    b.FillPath(poly({{58.0F, 58.0F}, {114.0F, 58.0F}, {114.0F, 114.0F}}), Color::Rgb(255, 255, 255, 0.18F));
    b.FillPath(poly({{242.0F, 242.0F}, {186.0F, 242.0F}, {186.0F, 186.0F}}), Color::Rgb(3, 105, 161, 0.15F));
  });
}

} // namespace nib
