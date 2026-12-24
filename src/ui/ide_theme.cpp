#include <huxerui/ide/theme.h>

#include "core/runtime_internal.h"
#include "ui/ide_theme.h"

#include <algorithm>
#include <mutex>
#include <utility>

#include <huxerui/huxerui.h>

namespace huxerui::ide {
namespace {

Color WithAlpha(Color color, float alpha) noexcept {
  color.alpha = alpha;
  return color;
}

IdeWorkbenchPalette StudioPalette(bool dark) noexcept {
  if (dark) {
    return IdeWorkbenchPalette{
        .rail_bg = Color::Rgb(16, 16, 20),
        .chrome_bg = Color::Rgb(26, 26, 32),
        .sidebar_bg = Color::Rgb(23, 23, 28),
        .editor_bg = Color::Rgb(21, 21, 26),
        .elevated_bg = Color::Rgb(36, 36, 44),
        .input_bg = Color::Rgb(18, 18, 23),
        .hover_bg = Color::Rgb(255, 255, 255, 0.065F),
        .active_bg = Color::Rgb(82, 168, 255, 0.16F),
        .hairline = Color::Rgb(255, 255, 255, 0.075F),
        .strong_border = Color::Rgb(255, 255, 255, 0.13F),
        .muted_text = Color::Rgb(110, 114, 128),
        .match_highlight_bg = Color::Rgb(242, 163, 101, 0.24F),
        .match_highlight_fg = Color::Rgb(253, 224, 168),
        .git_added = Color::Rgb(88, 213, 163),
        .git_modified = Color::Rgb(82, 168, 255),
        .git_deleted = Color::Rgb(247, 95, 143),
        .git_warning = Color::Rgb(232, 188, 104),
        .icon_code_blue = Color::Rgb(82, 168, 255),
        .icon_data_amber = Color::Rgb(232, 188, 104),
        .icon_doc_violet = Color::Rgb(191, 122, 240),
        .icon_build_green = Color::Rgb(88, 213, 163),
        .icon_accent_coral = Color::Rgb(242, 163, 101),
    };
  }
  return IdeWorkbenchPalette{
      .rail_bg = Color::Rgb(239, 241, 245),
      .chrome_bg = Color::Rgb(246, 247, 250),
      .sidebar_bg = Color::Rgb(250, 251, 253),
      .editor_bg = Color::Rgb(255, 255, 255),
      .elevated_bg = Color::Rgb(255, 255, 255),
      .input_bg = Color::Rgb(255, 255, 255),
      .hover_bg = Color::Rgb(15, 23, 42, 0.055F),
      .active_bg = Color::Rgb(0, 104, 214, 0.105F),
      .hairline = Color::Rgb(15, 23, 42, 0.075F),
      .strong_border = Color::Rgb(15, 23, 42, 0.13F),
      .muted_text = Color::Rgb(136, 144, 158),
      .match_highlight_bg = Color::Rgb(245, 158, 11, 0.22F),
      .match_highlight_fg = Color::Rgb(146, 64, 14),
      .git_added = Color::Rgb(14, 124, 91),
      .git_modified = Color::Rgb(0, 104, 214),
      .git_deleted = Color::Rgb(214, 31, 105),
      .git_warning = Color::Rgb(194, 87, 10),
      .icon_code_blue = Color::Rgb(0, 104, 214),
      .icon_data_amber = Color::Rgb(194, 87, 10),
      .icon_doc_violet = Color::Rgb(115, 57, 216),
      .icon_build_green = Color::Rgb(14, 124, 91),
      .icon_accent_coral = Color::Rgb(214, 31, 105),
  };
}

} // namespace

IdeWorkbenchStyle IdeWorkbenchStyle::Default() {
  return IdeWorkbenchStyle{};
}

IdeWorkbenchStyle IdeWorkbenchStyle::Studio(bool dark) {
  return IdeWorkbenchStyle{
      .palette = StudioPalette(dark),
      .tab_chrome = IdeTabChrome::FloatingPill,
      .rail_chrome = IdeRailChrome::FloatingCard,
      .control_chrome = IdeControlChrome::ElevatedSoft,
      .panel_corner_radius = 10.0F,
      .panel_gap = 6.0F,
      .show_split_separators = false,
      .show_chrome_dividers = false,
      .panel_shadow = Shadow{
          .color = dark ? Color::Rgb(0, 0, 0, 0.24F) : Color::Rgb(15, 23, 42, 0.045F),
          .offset = {0.0F, 1.0F},
          .blur_radius = dark ? 6.0F : 4.0F,
      },
      .control_corner_radius = 6.0F,
      .activity_rail_width = 46.0F,
      .title_bar_height = 38.0F,
      .status_bar_height = 26.0F,
      .default_syntax_theme = "geist",
      .compact_control_density = true,
  };
}

IdeWorkbenchStyle IdeWorkbenchStyle::Material(const ThemeSpec& m3) {
  const bool dark = m3.brightness == ThemeBrightness::Dark;
  IdeWorkbenchPalette pal = PaletteFromThemeSpec(m3);
  if (dark) {
    pal.rail_bg = m3.colors.background;
    pal.sidebar_bg = m3.colors.surface_container;
    pal.chrome_bg = m3.colors.surface_container;
    pal.editor_bg = m3.colors.surface;
    pal.elevated_bg = m3.colors.surface_container_high;
    pal.input_bg = m3.colors.surface_container_highest;
    pal.active_bg = m3.colors.secondary_container;
    pal.hairline = WithAlpha(m3.colors.outline, 0.24F);
    pal.strong_border = WithAlpha(m3.colors.outline, 0.44F);
  } else {
    pal.rail_bg = m3.colors.surface_container;
    pal.sidebar_bg = m3.colors.surface_container_low;
    pal.chrome_bg = m3.colors.surface_container_low;
    pal.editor_bg = m3.colors.surface;
    pal.elevated_bg = m3.colors.surface_container_high;
    pal.input_bg = m3.colors.surface_container_highest;
    pal.active_bg = m3.colors.secondary_container;
    pal.hairline = WithAlpha(m3.colors.outline, 0.20F);
    pal.strong_border = WithAlpha(m3.colors.outline, 0.40F);
  }
  return IdeWorkbenchStyle{
      .palette = pal,
      .tab_chrome = IdeTabChrome::MaterialIndicator,
      .rail_chrome = IdeRailChrome::MaterialPill,
      .control_chrome = IdeControlChrome::MaterialTonal,
      .panel_corner_radius = 12.0F,
      .panel_gap = 6.0F,
      .show_split_separators = false,
      .show_chrome_dividers = false,
      .panel_shadow = std::nullopt,
      .control_corner_radius = 14.0F,
      .activity_rail_width = 52.0F,
      .title_bar_height = 40.0F,
      .status_bar_height = 26.0F,
      .default_syntax_theme = "geist",
      .compact_control_density = true,
  };
}

IdeWorkbenchStyle IdeWorkbenchStyle::Material(bool dark) {
  ThemeSpec m3 = dark ? MaterialDarkThemeSpec() : MaterialLightThemeSpec();
  if (dark) {
    // Official Material 3 Dark lowest tonal canvas (#141218) so tonal panes lift crisply over the shell.
    m3.colors.background = Color::Rgb(20, 18, 24);
  }
  return Material(m3);
}

IdeWorkbenchPalette IdeWorkbenchStyle::PaletteFromThemeSpec(const ThemeSpec& theme) {
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto& c = theme.colors;
  return IdeWorkbenchPalette{
      .rail_bg = dark ? c.background : c.surface_container,
      .chrome_bg = dark ? c.surface_container : c.surface_container_low,
      .sidebar_bg = dark ? c.surface_container : c.surface_container_low,
      .editor_bg = c.surface,
      .elevated_bg = dark ? c.surface_container_high : c.surface,
      .input_bg = c.surface,
      .hover_bg = WithAlpha(c.on_surface, dark ? 0.075F : 0.055F),
      .active_bg = WithAlpha(c.primary, dark ? 0.18F : 0.12F),
      .hairline = WithAlpha(c.outline, dark ? 0.28F : 0.24F),
      .strong_border = WithAlpha(c.outline, dark ? 0.50F : 0.44F),
      .muted_text = WithAlpha(c.on_surface_variant, 0.78F),
      .match_highlight_bg = dark ? Color::Rgb(242, 163, 101, 0.24F) : Color::Rgb(245, 158, 11, 0.22F),
      .match_highlight_fg = dark ? Color::Rgb(253, 224, 168) : Color::Rgb(146, 64, 14),
      .git_added = dark ? Color::Rgb(88, 213, 163) : Color::Rgb(14, 124, 91),
      .git_modified = c.primary,
      .git_deleted = c.error,
      .git_warning = dark ? Color::Rgb(232, 188, 104) : Color::Rgb(194, 87, 10),
      .icon_code_blue = c.primary,
      .icon_data_amber = dark ? Color::Rgb(232, 188, 104) : Color::Rgb(194, 87, 10),
      .icon_doc_violet = dark ? Color::Rgb(191, 122, 240) : Color::Rgb(115, 57, 216),
      .icon_build_green = dark ? Color::Rgb(88, 213, 163) : Color::Rgb(14, 124, 91),
      .icon_accent_coral = c.error,
  };
}

ThemeDefinition BuildStudioThemeDefinition(bool dark) {
  ThemeSpec theme = dark ? HuxerDarkThemeSpec() : HuxerLightThemeSpec();
  const IdeWorkbenchStyle wb_style = IdeWorkbenchStyle::Studio(dark);
  const IdeWorkbenchPalette& pal = *wb_style.palette;
  auto& colors = theme.colors;

  if (dark) {
    colors.primary = Color::Rgb(82, 168, 255);
    colors.on_primary = Color::Rgb(14, 17, 23);
    colors.primary_container = Color::Rgb(27, 45, 72);
    colors.on_primary_container = Color::Rgb(210, 232, 255);
    colors.secondary = Color::Rgb(152, 156, 172);
    colors.on_secondary = Color::Rgb(16, 16, 20);
    colors.secondary_container = Color::Rgb(34, 34, 42);
    colors.on_secondary_container = Color::Rgb(230, 232, 238);
    colors.background = pal.rail_bg;
    colors.surface = pal.editor_bg;
    colors.surface_container_low = pal.sidebar_bg;
    colors.surface_container = pal.chrome_bg;
    colors.surface_container_high = pal.elevated_bg;
    colors.surface_container_highest = pal.active_bg;
    colors.on_surface = Color::Rgb(234, 236, 239);
    colors.on_surface_variant = Color::Rgb(146, 151, 166);
    colors.outline = pal.hairline;
    colors.error = pal.git_deleted;
  } else {
    colors.primary = Color::Rgb(0, 104, 214);
    colors.on_primary = Color::White();
    colors.primary_container = Color::Rgb(224, 238, 255);
    colors.on_primary_container = Color::Rgb(0, 82, 176);
    colors.secondary = Color::Rgb(96, 102, 114);
    colors.on_secondary = Color::White();
    colors.secondary_container = Color::Rgb(236, 238, 243);
    colors.on_secondary_container = Color::Rgb(23, 23, 23);
    colors.background = pal.rail_bg;
    colors.surface = pal.editor_bg;
    colors.surface_container_low = pal.sidebar_bg;
    colors.surface_container = pal.chrome_bg;
    colors.surface_container_high = pal.elevated_bg;
    colors.surface_container_highest = pal.active_bg;
    colors.on_surface = Color::Rgb(23, 23, 23);
    colors.on_surface_variant = Color::Rgb(92, 99, 112);
    colors.outline = pal.hairline;
    colors.error = pal.git_deleted;
  }

  theme.typography.title_large = 15.0F;
  theme.typography.body_large = 13.5F;
  theme.typography.body_medium = 12.5F;
  theme.typography.body_small = 11.5F;
  theme.typography.label_large = 12.0F;
  theme.shapes.extra_small = 4.0F;
  theme.shapes.small = 6.0F;
  theme.shapes.medium = 8.0F;
  theme.shapes.large = 10.0F;
  theme.interactions.focus_ring.color = colors.primary;

  // Translucent state layers painted behind content so icons and labels stay 100% crisp on hover/press.
  const Color hover_overlay = dark ? Color::Rgb(255, 255, 255, 0.09F) : Color::Rgb(15, 23, 42, 0.07F);
  const Color press_overlay = dark ? Color::Rgb(255, 255, 255, 0.16F) : Color::Rgb(15, 23, 42, 0.13F);
  const Color accent_hover = WithAlpha(colors.primary, dark ? 0.22F : 0.13F);
  const Color accent_press = WithAlpha(colors.primary, dark ? 0.32F : 0.20F);
  theme.interactions.indication = Indication{
      .hover = IndicationLayer{.fill = hover_overlay, .placement = IndicationPlacement::BehindContent},
      .press = IndicationLayer{.fill = press_overlay, .placement = IndicationPlacement::BehindContent},
  };

  auto definition = HuxerThemeDefinition(theme, {.glass = false});
  definition.Set(wb_style);
  definition.Set(DividerStyle{.color = pal.hairline});
  definition.Set(SystemBarsAppearance{
      .status_bar_background = pal.rail_bg,
      .navigation_bar_background = pal.rail_bg,
      .status_bar_content = dark ? SystemBarContentBrightness::Light : SystemBarContentBrightness::Dark,
      .navigation_bar_content = dark ? SystemBarContentBrightness::Light : SystemBarContentBrightness::Dark,
  });

  definition.Set(ScrollBarStyle{
      .thickness = 6.0F,
      .minimum_thumb_extent = 24.0F,
      .margin = 2.0F,
      .corner_radius = 3.0F,
      .track_color = Color::Transparent(),
      .thumb_color = dark ? Color::Rgb(255, 255, 255, 0.16F) : Color::Rgb(0, 0, 0, 0.18F),
  });

  definition.Set(ProgressBarStyle{
      .height = 2.0F,
      .track_color = WithAlpha(colors.primary, dark ? 0.16F : 0.12F),
      .indicator = colors.primary,
      .corner_radius = 1.0F,
      .indeterminate_motion = ProgressBarIndeterminateMotion::Sweep,
      .indeterminate_fraction = 0.34F,
      .animation_duration = 1.05,
  });

  definition.Set(ProgressCircleStyle{
      .size = 18.0F,
      .stroke_width = 2.0F,
      .track_color = WithAlpha(colors.primary, dark ? 0.16F : 0.12F),
      .indeterminate_track_color = WithAlpha(colors.primary, dark ? 0.14F : 0.10F),
      .indicator_color = colors.primary,
      .animation_duration = 0.85,
  });

  // Compact IDE secondary button (clean neutral surface; primary CTA overrides Background/Foreground).
  definition.Set(ButtonStyle{
      .normal = {
          .background = pal.hover_bg,
          .foreground = colors.on_surface,
          .border = Border{.color = pal.strong_border, .width = 1.0F},
          .corner_radii = CornerRadii{5.0F},
      },
      .disabled = {
          .background = colors.surface_container,
          .foreground = WithAlpha(colors.on_surface_variant, 0.45F),
      },
      .label_style = TextStyle{Font::System(12.0F).WithWeight(FontWeight::Medium), colors.on_surface},
      .padding = EdgeInsets::Symmetric(10.0F, 4.0F),
      .minimum_width = 0.0F,
      .minimum_height = 26.0F,
      .indication = Indication{
          .hover = IndicationLayer{.fill = hover_overlay,
                                   .corner_radii = CornerRadii{5.0F},
                                   .placement = IndicationPlacement::BehindContent},
          .press = IndicationLayer{.fill = press_overlay,
                                   .corner_radii = CornerRadii{5.0F},
                                   .placement = IndicationPlacement::BehindContent},
      },
  });

  // Compact toolbar icon button.
  definition.Set(IconButtonStyle{
      .normal = {
          .foreground = colors.on_surface_variant,
          .corner_radii = CornerRadii{5.0F},
      },
      .disabled = {
          .foreground = WithAlpha(colors.on_surface_variant, 0.35F),
      },
      .icon_size = 14.5F,
      .minimum_interactive_size = 24.0F,
      .state_layer_size = 24.0F,
      .indication = Indication{
          .hover = IndicationLayer{.fill = hover_overlay,
                                   .foreground = colors.on_surface,
                                   .corner_radii = CornerRadii{5.0F},
                                   .placement = IndicationPlacement::BehindContent},
          .press = IndicationLayer{.fill = press_overlay,
                                   .foreground = colors.on_surface,
                                   .corner_radii = CornerRadii{5.0F},
                                   .placement = IndicationPlacement::BehindContent},
      },
  });

  // Crisp toggle chip (Aa / ab / .* / Amend).
  definition.Set(ChipStyle{
      .normal = {
          .background = Color::Transparent(),
          .foreground = colors.on_surface_variant,
          .border = Border{.color = pal.hairline, .width = 1.0F},
          .corner_radii = CornerRadii{4.0F},
      },
      .selected = {
          .background = colors.primary_container,
          .foreground = colors.on_primary_container,
          .border = Border{.color = WithAlpha(colors.primary, 0.65F), .width = 1.0F},
      },
      .label_style = TextStyle{Font::System(11.0F).WithWeight(FontWeight::Medium), colors.on_surface_variant},
      .padding = EdgeInsets::Symmetric(6.0F, 2.0F),
      .icon_size = 12.5F,
      .icon_spacing = 4.0F,
      .minimum_height = 22.0F,
      .indication = theme.interactions.indication,
      .selected_indication = theme.interactions.indication,
  });

  // Sleek segmented toggle for Code/Split/Preview and Side-by-Side/Unified Diff.
  definition.Set(SegmentedButtonStyle{
      .corner_radii = CornerRadii{5.0F},
      .background = pal.input_bg,
      .selected_background = pal.active_bg,
      .label_style = TextStyle{Font::System(11.5F), colors.on_surface_variant},
      .selected_label = colors.on_surface,
      .border = Border{.color = pal.hairline, .width = 1.0F},
      .selected_border = Border{.color = WithAlpha(colors.primary, 0.45F), .width = 1.0F},
      .padding = EdgeInsets::Symmetric(9.0F, 2.0F),
      .icon_size = 13.0F,
      .icon_spacing = 4.0F,
      .minimum_segment_width = 46.0F,
      .minimum_height = 23.0F,
      .indication = theme.interactions.indication,
      .selected_indication = theme.interactions.indication,
  });

  // Airy modern IDE TreeView rows (25dp height, 15dp indent, 6dp inset rounded selection, no edge focus bar).
  definition.Set(TreeViewStyle{
      .background = Color::Transparent(),
      .foreground = colors.on_surface,
      .disabled_foreground = WithAlpha(colors.on_surface_variant, 0.45F),
      .selected_background = pal.active_bg,
      .active_background = pal.hover_bg,
      .focus_indicator = colors.primary,
      .show_focus_indicator = false,
      .indent_guide = WithAlpha(colors.on_surface, dark ? 0.085F : 0.075F),
      .item_extent = 25.0F,
      .item_spacing = 1.0F,
      .item_inset = 6.0F,
      .indentation = 15.0F,
      .indicator_size = 11.0F,
      .item_padding = 6.0F,
      .item_corner_radii = CornerRadii{6.0F},
      .indication = Indication{
          .hover = IndicationLayer{.fill = hover_overlay,
                                   .corner_radii = CornerRadii{6.0F},
                                   .placement = IndicationPlacement::BehindContent},
          .press = IndicationLayer{.fill = press_overlay,
                                   .corner_radii = CornerRadii{6.0F},
                                   .placement = IndicationPlacement::BehindContent},
      },
  });

  // Native macOS / Zed style Context & Dropdown Menu.
  definition.Set(MenuStyle{
      .surface = {
          .background = pal.elevated_bg,
          .border = Border{.color = pal.strong_border, .width = 1.0F},
          .corner_radii = CornerRadii{8.0F},
          .shadow = Shadow{Color::Rgb(0, 0, 0, dark ? 0.56F : 0.16F), {0.0F, 6.0F}, 22.0F, 0.0F},
      },
      .foreground = colors.on_surface,
      .shortcut_foreground = pal.muted_text,
      .icon_tint = colors.on_surface_variant,
      .item_indication = Indication{
          .hover = IndicationLayer{.fill = accent_hover,
                                   .foreground = colors.on_surface,
                                   .corner_radii = CornerRadii{5.0F},
                                   .placement = IndicationPlacement::BehindContent},
          .press = IndicationLayer{.fill = accent_press,
                                   .foreground = colors.on_surface,
                                   .corner_radii = CornerRadii{5.0F},
                                   .placement = IndicationPlacement::BehindContent},
      },
      .separator_color = pal.hairline,
      .separator_mode = MenuSeparatorMode::BetweenSections,
      .separator_thickness = 1.0F,
      .separator_padding = EdgeInsets::Symmetric(6.0F, 3.0F),
      .content_padding = EdgeInsets::All(5.0F),
      .item_padding = EdgeInsets::Symmetric(10.0F, 5.0F),
      .item_corner_radii = CornerRadii{5.0F},
      .item_content_spacing = 8.0F,
      .shortcut_spacing = 24.0F,
      .icon_size = 14.5F,
      .minimum_width = 196.0F,
      .minimum_item_height = 30.0F,
      .motion = theme.motion.reduced_motion
                    ? std::nullopt
                    : std::optional{PresentationMotion{
                          .enter = PresentationEffect{TweenSpec{0.15, theme.motion.enter}}
                                       .Opacity(0.0F, TweenSpec{0.09, theme.motion.enter})
                                       .Scale(0.97F),
                          .exit = PresentationEffect{TweenSpec{0.09, theme.motion.exit}}.Opacity(0.0F).Scale(0.985F),
                      }},
  });

  // Crisp compact Tooltip.
  definition.Set(TooltipStyle{
      .surface = {
          .background = pal.elevated_bg,
          .border = Border{.color = pal.strong_border, .width = 1.0F},
          .corner_radii = CornerRadii{5.0F},
          .shadow = Shadow{Color::Rgb(0, 0, 0, dark ? 0.45F : 0.14F), {0.0F, 3.0F}, 10.0F, 0.0F},
      },
      .text_style = TextStyle{Font::System(11.5F), colors.on_surface},
      .padding = EdgeInsets::Symmetric(8.0F, 4.0F),
      .minimum_height = 22.0F,
      .hover_delay = 0.45,
  });

  // Harmonized modal Dialog for confirmations (Delete, Discard Changes, Replace All).
  definition.Set(DialogStyle{
      .scrim = Color::Rgb(0, 0, 0, dark ? 0.56F : 0.28F),
      .surface = {
          .background = pal.elevated_bg,
          .border = Border{.color = pal.strong_border, .width = 1.0F},
          .corner_radii = CornerRadii{10.0F},
          .shadow = Shadow{Color::Rgb(0, 0, 0, dark ? 0.60F : 0.22F), {0.0F, 12.0F}, 32.0F, 0.0F},
      },
      .title_style = TextStyle{Font::System(15.0F).WithWeight(FontWeight::SemiBold), colors.on_surface},
      .message_style = TextStyle{Font::System(12.5F), colors.on_surface_variant},
      .positive_action_style = TextStyle{Font::System(12.5F).WithWeight(FontWeight::Medium), colors.on_primary},
      .negative_action_style = TextStyle{Font::System(12.5F).WithWeight(FontWeight::Medium), colors.on_surface},
      .positive_action_background = colors.primary,
      .negative_action_background = pal.hover_bg,
      .negative_action_border = Border{.color = pal.strong_border, .width = 1.0F},
      .content_padding = EdgeInsets::All(20.0F),
      .action_padding = EdgeInsets::Symmetric(14.0F, 6.0F),
      .content_spacing = 10.0F,
      .action_spacing = 8.0F,
      .action_corner_radii = CornerRadii{6.0F},
      .minimum_action_height = 30.0F,
      .maximum_width = 420.0F,
      .motion = theme.motion.reduced_motion
                    ? std::nullopt
                    : std::optional{PresentationMotion{
                          .enter = PresentationEffect{theme.motion.responsive}
                                       .Opacity(0.0F, TweenSpec{0.12, theme.motion.enter})
                                       .Offset({0.0F, 6.0F})
                                       .Scale(0.96F),
                          .exit = PresentationEffect{TweenSpec{0.12, theme.motion.exit}}
                                      .Opacity(0.0F, TweenSpec{0.09, theme.motion.exit})
                                      .Offset({0.0F, 4.0F})
                                      .Scale(0.98F),
                      }},
      .scrim_motion = theme.motion.reduced_motion
                          ? std::nullopt
                          : std::optional{ScrimMotion{
                                TweenSpec{0.16, theme.motion.enter},
                                TweenSpec{0.12, theme.motion.exit},
                            }},
  });

  definition.Set(DrawerStyle{
      .surface = {
          .background = pal.sidebar_bg,
          .shadow = Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.52F : 0.16F), .blur_radius = 20.0F},
      },
      .scrim = Color::Rgb(0, 0, 0, dark ? 0.55F : 0.24F),
      .preferred_width = 276.0F,
      .minimum_width = 232.0F,
      .minimum_content_width = 480.0F,
      .modal_content_reveal = 56.0F,
      .edge_drag_width = 20.0F,
      .corner_radius = 10.0F,
  });

  auto fields = TextFieldStyle::Default();
  fields.label_placement = TextFieldLabelPlacement::Hidden;
  fields.standard = {
      .background = pal.input_bg,
      .border = pal.hairline,
      .hovered_border = pal.strong_border,
      .focused_border = colors.primary,
      .corner_radii = CornerRadii{5.0F},
      .minimum_height = 26.0F,
  };
  fields.outlined = fields.standard;
  fields.filled = fields.standard;
  fields.text_style = TextStyle{Font::System(12.0F), colors.on_surface};
  fields.placeholder_style = TextStyle{Font::System(12.0F), pal.muted_text};
  fields.padding = EdgeInsets::Symmetric(8.0F, 3.0F);
  fields.leading_icon_size = 14.0F;
  fields.trailing_icon_size = 14.0F;
  fields.caret = colors.primary;
  fields.selection = WithAlpha(colors.primary, 0.28F);
  fields.composition = colors.primary;
  definition.Set(fields);

  return definition;
}

// ---------------------------------------------------------------------------
// IdeThemeRegistry
// ---------------------------------------------------------------------------

struct IdeThemeRegistry::Impl final {
  struct Entry {
    IdeThemeDescriptor descriptor;
    IdeThemeBuilder builder;
  };
  struct Listener {
    std::uint64_t token = 0;
    std::function<void()> callback;
  };

  mutable std::mutex mutex;
  std::vector<Entry> entries;
  std::string preferred_id;
  detail::ReactiveCell<std::string> active_id{std::string{}};
  detail::ReactiveCell<std::uint64_t> revision{1};
  std::vector<Listener> listeners;
  std::uint64_t next_token = 1;

  bool ContainsLocked(std::string_view id) const {
    return std::any_of(entries.begin(), entries.end(), [&](const Entry& e) { return e.descriptor.id == id; });
  }

  void NotifyListeners() {
    std::vector<std::function<void()>> snapshot;
    {
      std::lock_guard lock(mutex);
      snapshot.reserve(listeners.size());
      for (const auto& l : listeners) {
        snapshot.push_back(l.callback);
      }
    }
    for (const auto& cb : snapshot) {
      if (cb) {
        cb();
      }
    }
  }
};

IdeThemeRegistry::IdeThemeRegistry() : impl_(std::make_shared<Impl>()) {}

IdeThemeRegistry::~IdeThemeRegistry() = default;

void IdeThemeRegistry::RegisterTheme(IdeThemeDescriptor descriptor, IdeThemeBuilder builder) {
  if (descriptor.id.empty() || !builder) {
    return;
  }
  if (descriptor.label.empty()) {
    descriptor.label = descriptor.id;
  }

  std::optional<std::string> next_active;
  {
    std::lock_guard lock(impl_->mutex);
    auto it = std::find_if(impl_->entries.begin(), impl_->entries.end(),
                           [&](const Impl::Entry& e) { return e.descriptor.id == descriptor.id; });
    if (it != impl_->entries.end()) {
      it->descriptor = descriptor;
      it->builder = std::move(builder);
    } else {
      impl_->entries.push_back(Impl::Entry{.descriptor = descriptor, .builder = std::move(builder)});
    }

    const std::string cur = impl_->active_id.Get();
    if (!impl_->preferred_id.empty() && descriptor.id == impl_->preferred_id) {
      if (cur != descriptor.id) {
        next_active = descriptor.id;
      }
    } else if (cur.empty() || !impl_->ContainsLocked(cur)) {
      next_active = descriptor.id;
    }
  }

  if (next_active) {
    impl_->active_id.Set(*next_active);
  }
  impl_->revision.Set(impl_->revision.Get() + 1);
  impl_->NotifyListeners();
}

bool IdeThemeRegistry::UnregisterTheme(std::string_view id) {
  std::optional<std::string> next_active;
  bool removed = false;
  {
    std::lock_guard lock(impl_->mutex);
    const auto it = std::find_if(impl_->entries.begin(), impl_->entries.end(),
                                 [&](const Impl::Entry& e) { return e.descriptor.id == id; });
    if (it == impl_->entries.end()) {
      return false;
    }
    impl_->entries.erase(it);
    removed = true;
    if (impl_->active_id.Get() == id) {
      next_active = impl_->entries.empty() ? std::string{} : impl_->entries.front().descriptor.id;
    }
  }
  if (removed) {
    if (next_active) {
      impl_->active_id.Set(*next_active);
    }
    impl_->revision.Set(impl_->revision.Get() + 1);
    impl_->NotifyListeners();
  }
  return removed;
}

std::size_t IdeThemeRegistry::UnregisterPlugin(std::string_view plugin_id) {
  if (plugin_id.empty()) {
    return 0;
  }
  std::size_t removed = 0;
  std::optional<std::string> next_active;
  {
    std::lock_guard lock(impl_->mutex);
    const std::size_t before = impl_->entries.size();
    impl_->entries.erase(
        std::remove_if(impl_->entries.begin(), impl_->entries.end(),
                       [&](const Impl::Entry& e) { return e.descriptor.plugin_id == plugin_id; }),
        impl_->entries.end()
    );
    removed = before - impl_->entries.size();
    if (removed > 0) {
      const std::string cur = impl_->active_id.Get();
      if (!cur.empty() && !impl_->ContainsLocked(cur)) {
        next_active = impl_->entries.empty() ? std::string{} : impl_->entries.front().descriptor.id;
      }
    }
  }
  if (removed > 0) {
    if (next_active) {
      impl_->active_id.Set(*next_active);
    }
    impl_->revision.Set(impl_->revision.Get() + 1);
    impl_->NotifyListeners();
  }
  return removed;
}

std::vector<IdeThemeDescriptor> IdeThemeRegistry::AllThemes() const {
  std::lock_guard lock(impl_->mutex);
  std::vector<IdeThemeDescriptor> out;
  out.reserve(impl_->entries.size());
  for (const auto& entry : impl_->entries) {
    out.push_back(entry.descriptor);
  }
  return out;
}

std::optional<IdeThemeDescriptor> IdeThemeRegistry::FindTheme(std::string_view id) const {
  std::lock_guard lock(impl_->mutex);
  for (const auto& entry : impl_->entries) {
    if (entry.descriptor.id == id) {
      return entry.descriptor;
    }
  }
  return std::nullopt;
}

std::string IdeThemeRegistry::ActiveThemeId() const {
  return impl_->active_id.Get();
}

std::optional<IdeThemeDescriptor> IdeThemeRegistry::ActiveTheme() const {
  const std::string cur = impl_->active_id.Get();
  std::lock_guard lock(impl_->mutex);
  for (const auto& entry : impl_->entries) {
    if (entry.descriptor.id == cur) {
      return entry.descriptor;
    }
  }
  if (!impl_->entries.empty()) {
    return impl_->entries.front().descriptor;
  }
  return std::nullopt;
}

bool IdeThemeRegistry::SetActiveTheme(std::string_view id) {
  bool changed = false;
  {
    std::lock_guard lock(impl_->mutex);
    if (!impl_->ContainsLocked(id)) {
      return false;
    }
    impl_->preferred_id = std::string(id);
    changed = (impl_->active_id.Get() != id);
  }
  if (changed) {
    impl_->active_id.Set(std::string(id));
    impl_->NotifyListeners();
  }
  return true;
}

void IdeThemeRegistry::SetPreferredThemeId(std::string_view id) {
  bool activate_now = false;
  {
    std::lock_guard lock(impl_->mutex);
    impl_->preferred_id = std::string(id);
    if (!id.empty() && impl_->ContainsLocked(id) && impl_->active_id.Get() != id) {
      activate_now = true;
    }
  }
  if (activate_now) {
    impl_->active_id.Set(std::string(id));
    impl_->NotifyListeners();
  }
}

bool IdeThemeRegistry::ToggleBrightness() {
  std::string target;
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->entries.size() < 2) {
      return false;
    }
    const std::string cur = impl_->active_id.Get();
    const Impl::Entry* active = nullptr;
    for (const auto& entry : impl_->entries) {
      if (entry.descriptor.id == cur) {
        active = &entry;
        break;
      }
    }
    if (!active) {
      active = &impl_->entries.front();
    }

    if (!active->descriptor.paired_theme_id.empty() &&
        active->descriptor.paired_theme_id != active->descriptor.id &&
        impl_->ContainsLocked(active->descriptor.paired_theme_id)) {
      target = active->descriptor.paired_theme_id;
    } else {
      const ThemeBrightness want =
          active->descriptor.brightness == ThemeBrightness::Dark ? ThemeBrightness::Light : ThemeBrightness::Dark;
      // Prefer an opposite-brightness theme from the same visual family first.
      if (!active->descriptor.family.empty()) {
        for (const auto& entry : impl_->entries) {
          if (entry.descriptor.family == active->descriptor.family && entry.descriptor.brightness == want) {
            target = entry.descriptor.id;
            break;
          }
        }
      }
      if (target.empty()) {
        for (const auto& entry : impl_->entries) {
          if (entry.descriptor.brightness == want) {
            target = entry.descriptor.id;
            break;
          }
        }
      }
    }
  }
  return !target.empty() && SetActiveTheme(target);
}

std::optional<ThemeDefinition> IdeThemeRegistry::BuildActiveThemeDefinition() const {
  const std::string cur = impl_->active_id.Observable();
  const std::uint64_t rev = impl_->revision.Observable();
  (void)rev;

  IdeThemeBuilder builder;
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->entries.empty()) {
      return std::nullopt;
    }
    for (const auto& entry : impl_->entries) {
      if (entry.descriptor.id == cur) {
        builder = entry.builder;
        break;
      }
    }
    if (!builder) {
      builder = impl_->entries.front().builder;
    }
  }
  return builder ? std::optional<ThemeDefinition>(builder()) : std::nullopt;
}

std::optional<ThemeDefinition> IdeThemeRegistry::BuildThemeDefinition(std::string_view id) const {
  IdeThemeBuilder builder;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& entry : impl_->entries) {
      if (entry.descriptor.id == id) {
        builder = entry.builder;
        break;
      }
    }
  }
  return builder ? std::optional<ThemeDefinition>(builder()) : std::nullopt;
}

State<std::string> IdeThemeRegistry::ObservableActiveThemeId() const {
  return impl_->active_id.Observable();
}

State<std::uint64_t> IdeThemeRegistry::ObservableRevision() const {
  return impl_->revision.Observable();
}

std::function<void()> IdeThemeRegistry::Subscribe(std::function<void()> listener) {
  std::uint64_t token = 0;
  {
    std::lock_guard lock(impl_->mutex);
    token = impl_->next_token++;
    impl_->listeners.push_back(Impl::Listener{.token = token, .callback = std::move(listener)});
  }
  std::weak_ptr<Impl> weak_impl = impl_;
  return [weak_impl, token] {
    if (auto locked = weak_impl.lock()) {
      std::lock_guard lock(locked->mutex);
      locked->listeners.erase(
          std::remove_if(locked->listeners.begin(), locked->listeners.end(),
                         [token](const Impl::Listener& l) { return l.token == token; }),
          locked->listeners.end()
      );
    }
  };
}

} // namespace huxerui::ide
