#pragma once

/// @file
/// @brief High-craft Obsidian Carbon Dark & Porcelain Light IDE ThemeDefinition, harmonized
///        CodeEditor/DiffEditor theme builder, and Terminal ANSI palette.

#include <array>
#include <string>
#include <string_view>

#include <huxerui/huxerui.h>

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
#include <huxerui/codeeditor/theme.h>
#endif

#if defined(HUXERUI_IDE_HAS_TERMINAL)
#include <huxerui/terminal.h>
#endif

namespace huxerui::ide::ui {

/// Semantic IDE color system with clear architectural luminance steps:
/// `rail_bg` / `chrome_bg` (frame) < `sidebar_bg` (panels) < `editor_bg` (canvas) < `elevated_bg` (overlays/menus).
struct IdePalette {
  /// Recessed activity bar background (`#141416` dark / `#EFEFF2` light).
  Color rail_bg;
  /// Title bar, tab strip well, and status bar background (`#161619` dark / `#F3F4F6` light).
  Color chrome_bg;
  /// Docked sidebars and bottom tool panels (`#19191D` dark / `#F7F8FA` light).
  Color sidebar_bg;
  /// Primary code editor canvas, active tab, and terminal canvas (`#1E1E22` dark / `#FFFFFF` light).
  Color editor_bg;
  /// Floating surfaces: context menus, Quick Open, Command Palette, Find bar (`#24242A` dark / `#FFFFFF` light).
  Color elevated_bg;
  /// Recessed input box surface (`#131317` dark / `#FFFFFF` light).
  Color input_bg;
  /// Subtle hover state for rows, tabs, and icon targets.
  Color hover_bg;
  /// Active / selected row or focused pill surface.
  Color active_bg;
  /// Subtle 1dp architectural hairline divider.
  Color hairline;
  /// Crisp rim border for elevated popups, menus, and floating bars.
  Color strong_border;
  /// Tertiary muted ink (shortcut hints, directory paths, line numbers).
  Color muted_text;
  /// Search match highlight fill and foreground.
  Color match_highlight_bg;
  Color match_highlight_fg;
  /// Git semantic accents.
  Color git_added;
  Color git_modified;
  Color git_deleted;
  Color git_warning;
  /// File-type iconography accents.
  Color icon_code_blue;
  Color icon_data_amber;
  Color icon_doc_violet;
  Color icon_build_green;
  Color icon_accent_coral;
};

/// Returns a color with an adjusted alpha channel in `[0, 1]`.
inline Color WithAlpha(Color color, float alpha) noexcept {
  color.alpha = alpha;
  return color;
}

/// Returns the semantic Obsidian Carbon Dark or Porcelain Light IDE palette.
inline IdePalette GetIdePalette(bool dark) noexcept {
  if (dark) {
    return IdePalette{
        .rail_bg = Color::Rgb(20, 20, 22),
        .chrome_bg = Color::Rgb(22, 22, 25),
        .sidebar_bg = Color::Rgb(25, 25, 29),
        .editor_bg = Color::Rgb(30, 30, 34),
        .elevated_bg = Color::Rgb(36, 36, 42),
        .input_bg = Color::Rgb(19, 19, 23),
        .hover_bg = Color::Rgb(40, 40, 48),
        .active_bg = Color::Rgb(42, 52, 74),
        .hairline = Color::Rgb(42, 42, 50),
        .strong_border = Color::Rgb(58, 58, 70),
        .muted_text = Color::Rgb(106, 106, 120),
        .match_highlight_bg = Color::Rgb(251, 191, 36, 0.24F),
        .match_highlight_fg = Color::Rgb(253, 230, 138),
        .git_added = Color::Rgb(74, 222, 128),
        .git_modified = Color::Rgb(96, 165, 250),
        .git_deleted = Color::Rgb(248, 113, 113),
        .git_warning = Color::Rgb(251, 191, 36),
        .icon_code_blue = Color::Rgb(96, 165, 250),
        .icon_data_amber = Color::Rgb(245, 197, 108),
        .icon_doc_violet = Color::Rgb(192, 132, 252),
        .icon_build_green = Color::Rgb(74, 222, 128),
        .icon_accent_coral = Color::Rgb(251, 146, 60),
    };
  }
  return IdePalette{
      .rail_bg = Color::Rgb(239, 240, 244),
      .chrome_bg = Color::Rgb(243, 244, 246),
      .sidebar_bg = Color::Rgb(247, 248, 250),
      .editor_bg = Color::Rgb(255, 255, 255),
      .elevated_bg = Color::Rgb(255, 255, 255),
      .input_bg = Color::Rgb(255, 255, 255),
      .hover_bg = Color::Rgb(233, 235, 240),
      .active_bg = Color::Rgb(219, 232, 253),
      .hairline = Color::Rgb(226, 229, 235),
      .strong_border = Color::Rgb(206, 211, 222),
      .muted_text = Color::Rgb(138, 145, 160),
      .match_highlight_bg = Color::Rgb(245, 158, 11, 0.24F),
      .match_highlight_fg = Color::Rgb(146, 64, 14),
      .git_added = Color::Rgb(22, 163, 74),
      .git_modified = Color::Rgb(37, 99, 235),
      .git_deleted = Color::Rgb(220, 38, 38),
      .git_warning = Color::Rgb(217, 119, 6),
      .icon_code_blue = Color::Rgb(37, 99, 235),
      .icon_data_amber = Color::Rgb(180, 105, 14),
      .icon_doc_violet = Color::Rgb(124, 58, 237),
      .icon_build_green = Color::Rgb(21, 128, 61),
      .icon_accent_coral = Color::Rgb(234, 88, 12),
  };
}

/// Builds a dense, crisp native IDE ThemeDefinition with harmonized surfaces, menus, tooltips, dialogs, and controls.
inline ThemeDefinition BuildIdeThemeDefinition(bool dark) {
  ThemeSpec theme = dark ? HuxerDarkThemeSpec() : HuxerLightThemeSpec();
  const IdePalette pal = GetIdePalette(dark);
  auto& colors = theme.colors;

  if (dark) {
    colors.primary = Color::Rgb(91, 141, 249);
    colors.on_primary = Color::Rgb(255, 255, 255);
    colors.primary_container = Color::Rgb(35, 50, 82);
    colors.on_primary_container = Color::Rgb(219, 231, 255);
    colors.secondary = Color::Rgb(152, 152, 166);
    colors.on_secondary = Color::Rgb(18, 18, 21);
    colors.secondary_container = Color::Rgb(36, 36, 44);
    colors.on_secondary_container = Color::Rgb(226, 226, 232);
    colors.background = pal.sidebar_bg;
    colors.surface = pal.editor_bg;
    colors.surface_container_low = pal.sidebar_bg;
    colors.surface_container = pal.chrome_bg;
    colors.surface_container_high = pal.hover_bg;
    colors.surface_container_highest = pal.active_bg;
    colors.on_surface = Color::Rgb(230, 230, 235);
    colors.on_surface_variant = Color::Rgb(152, 152, 166);
    colors.outline = pal.hairline;
    colors.error = pal.git_deleted;
  } else {
    colors.primary = Color::Rgb(37, 99, 235);
    colors.on_primary = Color::White();
    colors.primary_container = Color::Rgb(224, 235, 254);
    colors.on_primary_container = Color::Rgb(29, 78, 216);
    colors.secondary = Color::Rgb(99, 104, 116);
    colors.on_secondary = Color::White();
    colors.secondary_container = Color::Rgb(235, 237, 242);
    colors.on_secondary_container = Color::Rgb(24, 24, 27);
    colors.background = pal.sidebar_bg;
    colors.surface = pal.editor_bg;
    colors.surface_container_low = pal.sidebar_bg;
    colors.surface_container = pal.chrome_bg;
    colors.surface_container_high = pal.hover_bg;
    colors.surface_container_highest = pal.active_bg;
    colors.on_surface = Color::Rgb(24, 24, 27);
    colors.on_surface_variant = Color::Rgb(91, 97, 110);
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
  definition.Set(DividerStyle{.color = pal.hairline});
  definition.Set(SystemBarsAppearance{
      .status_bar_background = pal.chrome_bg,
      .navigation_bar_background = pal.chrome_bg,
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

  // Dense IDE Explorer TreeView rows (23dp height, crisp 14dp indent, subtle selection highlight).
  definition.Set(TreeViewStyle{
      .background = Color::Transparent(),
      .foreground = colors.on_surface,
      .disabled_foreground = WithAlpha(colors.on_surface_variant, 0.45F),
      .selected_background = pal.active_bg,
      .active_background = pal.hover_bg,
      .focus_indicator = colors.primary,
      .item_extent = 23.0F,
      .indentation = 14.0F,
      .indicator_size = 11.0F,
      .item_padding = 6.0F,
      .item_corner_radii = CornerRadii{4.0F},
      .indication = Indication{
          .hover = IndicationLayer{.fill = hover_overlay,
                                   .corner_radii = CornerRadii{4.0F},
                                   .placement = IndicationPlacement::BehindContent},
          .press = IndicationLayer{.fill = press_overlay,
                                   .corner_radii = CornerRadii{4.0F},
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
      .content_padding = EdgeInsets::All(4.0F),
      .item_padding = EdgeInsets::Symmetric(10.0F, 4.0F),
      .item_corner_radii = CornerRadii{5.0F},
      .item_content_spacing = 8.0F,
      .shortcut_spacing = 24.0F,
      .icon_size = 14.0F,
      .minimum_width = 196.0F,
      .minimum_item_height = 26.0F,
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

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
/// Builds a bespoke `EditorTheme` harmonized 1:1 with Obsidian Carbon Dark / Porcelain Light surfaces.
/// Uses balanced editorial pigments (desaturated, high-legibility inks with clear semantic separation)
/// and a calm 3-tone architectural bracket cycle instead of high-chroma neon rainbows.
inline codeeditor::EditorTheme BuildIdeEditorTheme(bool dark) {
  const IdePalette pal = GetIdePalette(dark);
  codeeditor::EditorTheme ed = dark ? codeeditor::EditorTheme::Dark() : codeeditor::EditorTheme::Light();
  ed.background_color = pal.editor_bg;
  ed.gutter_background = pal.editor_bg;
  ed.caret_width = 1.6F;
  ed.selection_text_color = Color::Transparent();
  ed.scrollbar_track_color = Color::Transparent();

  using ES = codeeditor::EditorStyle;
  using ETS = codeeditor::EditorTextStyle;

  if (dark) {
    // Obsidian Carbon Dark — Editorial Dusk palette (calm tonal harmony on #1E1E22 canvas).
    ed.text_color = Color::Rgb(216, 220, 230);
    ed.cursor_color = Color::Rgb(114, 168, 232);
    ed.selection_color = Color::Rgb(114, 168, 232, 0.22F);
    ed.current_line_color = Color::Rgb(255, 255, 255, 0.035F);
    ed.line_number_color = Color::Rgb(90, 93, 110);
    ed.current_line_number_color = Color::Rgb(186, 191, 206);
    ed.split_line_color = Color::Rgb(255, 255, 255, 0.055F);
    ed.guide_color = Color::Rgb(255, 255, 255, 0.065F);
    ed.link_color = Color::Rgb(114, 168, 232);
    ed.link_active_color = Color::Rgb(147, 192, 245);
    ed.bracket_highlight_bg_color = Color::Rgb(114, 168, 232, 0.14F);
    ed.bracket_highlight_border_color = Color::Rgb(114, 168, 232, 0.44F);
    ed.document_highlight_text_bg_color = Color::Rgb(255, 255, 255, 0.075F);
    ed.document_highlight_read_bg_color = Color::Rgb(114, 168, 232, 0.14F);
    ed.document_highlight_write_bg_color = Color::Rgb(217, 148, 100, 0.16F);
    ed.inlay_hint_bg_color = Color::Rgb(255, 255, 255, 0.055F);
    ed.inlay_hint_text_color = Color::Rgb(142, 148, 166);
    ed.inlay_hint_icon_color = Color::Rgb(142, 148, 166);
    ed.gutter_icon_color = Color::Rgb(136, 142, 160);
    ed.fold_placeholder_bg_color = Color::Rgb(255, 255, 255, 0.075F);
    ed.fold_placeholder_text_color = Color::Rgb(170, 176, 192);
    ed.scrollbar_thumb_color = Color::Rgb(255, 255, 255, 0.14F);
    ed.scrollbar_thumb_active_color = Color::Rgb(255, 255, 255, 0.28F);
    ed.diff_divider_background = pal.sidebar_bg;
    ed.diff_divider_border_color = pal.hairline;
    ed.completion_bg_color = pal.elevated_bg;
    ed.completion_border_color = pal.strong_border;
    ed.completion_selected_bg_color = pal.active_bg;
    ed.completion_label_color = Color::Rgb(226, 229, 238);
    ed.completion_detail_color = Color::Rgb(138, 142, 158);
    ed.search_match_bg_color = Color::Rgb(223, 184, 120, 0.22F);
    ed.search_current_bg_color = Color::Rgb(223, 184, 120, 0.42F);
    ed.search_current_border_color = Color::Rgb(223, 184, 120);
    ed.diff_added_background = Color::Rgb(148, 196, 124, 0.11F);
    ed.diff_removed_background = Color::Rgb(222, 120, 132, 0.12F);
    ed.diff_modified_background = Color::Rgb(114, 168, 232, 0.12F);
    ed.diff_added_gutter = Color::Rgb(148, 196, 124, 0.22F);
    ed.diff_removed_gutter = Color::Rgb(222, 120, 132, 0.24F);
    ed.diff_modified_gutter = Color::Rgb(114, 168, 232, 0.22F);
    ed.diff_added_word_background = Color::Rgb(148, 196, 124, 0.26F);
    ed.diff_removed_word_background = Color::Rgb(222, 120, 132, 0.28F);
    ed.diff_modified_word_background = Color::Rgb(114, 168, 232, 0.26F);

    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Keyword), ETS{.foreground = Color::Rgb(196, 140, 224)});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::String), ETS{.foreground = Color::Rgb(148, 196, 124)});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Comment),
                       ETS{.foreground = Color::Rgb(107, 114, 132), .font_style = codeeditor::FONT_STYLE_ITALIC});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Number), ETS{.foreground = Color::Rgb(217, 148, 100)});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Builtin), ETS{.foreground = Color::Rgb(222, 120, 132)});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Type), ETS{.foreground = Color::Rgb(107, 185, 181)});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Class), ETS{.foreground = Color::Rgb(223, 184, 120)});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Function), ETS{.foreground = Color::Rgb(114, 168, 232)});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Variable), ETS{.foreground = Color::Rgb(216, 220, 230)});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Punctuation), ETS{.foreground = Color::Rgb(127, 134, 152)});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Annotation), ETS{.foreground = Color::Rgb(217, 176, 108)});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Preprocessor), ETS{.foreground = Color::Rgb(222, 120, 132)});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Url), ETS{.foreground = Color::Rgb(114, 168, 232)});

    // Calm 3-tone architectural bracket hierarchy (dusk blue / champagne brass / soft orchid).
    const std::array<Color, 3> bracket_tones = {
        Color::Rgb(122, 153, 191),
        Color::Rgb(189, 160, 107),
        Color::Rgb(164, 132, 184),
    };
    for (std::uint32_t i = 0; i < 8; ++i) {
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::RainbowFirst) + i,
                         ETS{.foreground = bracket_tones[i % bracket_tones.size()]});
    }
    for (std::uint32_t i = 0; i < 6; ++i) {
      ed.DefineTextStyle(codeeditor::markdown_heading_style_base + i,
                         ETS{.foreground = Color::Rgb(114, 168, 232), .font_style = codeeditor::FONT_STYLE_BOLD});
    }
  } else {
    // Porcelain Light — Editorial Ink palette (refined low-glare pigments on pure #FFFFFF canvas).
    ed.text_color = Color::Rgb(36, 41, 47);
    ed.cursor_color = Color::Rgb(31, 86, 176);
    ed.selection_color = Color::Rgb(37, 99, 235, 0.14F);
    ed.current_line_color = Color::Rgb(15, 23, 42, 0.030F);
    ed.line_number_color = Color::Rgb(158, 166, 180);
    ed.current_line_number_color = Color::Rgb(51, 65, 85);
    ed.split_line_color = Color::Rgb(15, 23, 42, 0.060F);
    ed.guide_color = Color::Rgb(15, 23, 42, 0.065F);
    ed.link_color = Color::Rgb(31, 86, 176);
    ed.link_active_color = Color::Rgb(29, 78, 216);
    ed.bracket_highlight_bg_color = Color::Rgb(37, 99, 235, 0.09F);
    ed.bracket_highlight_border_color = Color::Rgb(37, 99, 235, 0.34F);
    ed.document_highlight_text_bg_color = Color::Rgb(15, 23, 42, 0.065F);
    ed.document_highlight_read_bg_color = Color::Rgb(37, 99, 235, 0.09F);
    ed.document_highlight_write_bg_color = Color::Rgb(174, 78, 25, 0.12F);
    ed.inlay_hint_bg_color = Color::Rgb(15, 23, 42, 0.048F);
    ed.inlay_hint_text_color = Color::Rgb(100, 110, 126);
    ed.inlay_hint_icon_color = Color::Rgb(110, 120, 136);
    ed.gutter_icon_color = Color::Rgb(120, 130, 146);
    ed.fold_placeholder_bg_color = Color::Rgb(15, 23, 42, 0.060F);
    ed.fold_placeholder_text_color = Color::Rgb(82, 92, 108);
    ed.scrollbar_thumb_color = Color::Rgb(15, 23, 42, 0.14F);
    ed.scrollbar_thumb_active_color = Color::Rgb(15, 23, 42, 0.28F);
    ed.diff_divider_background = pal.sidebar_bg;
    ed.diff_divider_border_color = pal.hairline;
    ed.completion_bg_color = pal.elevated_bg;
    ed.completion_border_color = pal.strong_border;
    ed.completion_selected_bg_color = pal.active_bg;
    ed.completion_label_color = Color::Rgb(36, 41, 47);
    ed.completion_detail_color = Color::Rgb(118, 128, 143);
    ed.search_match_bg_color = Color::Rgb(217, 150, 38, 0.22F);
    ed.search_current_bg_color = Color::Rgb(217, 150, 38, 0.42F);
    ed.search_current_border_color = Color::Rgb(180, 105, 14);
    ed.diff_added_background = Color::Rgb(38, 115, 71, 0.095F);
    ed.diff_removed_background = Color::Rgb(190, 48, 72, 0.095F);
    ed.diff_modified_background = Color::Rgb(31, 86, 176, 0.085F);
    ed.diff_added_gutter = Color::Rgb(38, 115, 71, 0.18F);
    ed.diff_removed_gutter = Color::Rgb(190, 48, 72, 0.18F);
    ed.diff_modified_gutter = Color::Rgb(31, 86, 176, 0.16F);
    ed.diff_added_word_background = Color::Rgb(38, 115, 71, 0.21F);
    ed.diff_removed_word_background = Color::Rgb(190, 48, 72, 0.21F);
    ed.diff_modified_word_background = Color::Rgb(31, 86, 176, 0.19F);

    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Keyword), ETS{.foreground = Color::Rgb(139, 58, 158)});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::String), ETS{.foreground = Color::Rgb(38, 115, 71)});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Comment),
                       ETS{.foreground = Color::Rgb(138, 148, 163), .font_style = codeeditor::FONT_STYLE_ITALIC});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Number), ETS{.foreground = Color::Rgb(174, 78, 25)});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Builtin), ETS{.foreground = Color::Rgb(176, 46, 79)});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Type), ETS{.foreground = Color::Rgb(12, 106, 130)});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Class), ETS{.foreground = Color::Rgb(15, 107, 117)});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Function), ETS{.foreground = Color::Rgb(31, 86, 176)});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Variable), ETS{.foreground = Color::Rgb(36, 41, 47)});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Punctuation), ETS{.foreground = Color::Rgb(118, 128, 143)});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Annotation), ETS{.foreground = Color::Rgb(150, 96, 20)});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Preprocessor), ETS{.foreground = Color::Rgb(176, 46, 79)});
    ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Url), ETS{.foreground = Color::Rgb(31, 86, 176)});

    // Calm 3-tone architectural bracket hierarchy (steel sapphire / antique brass / dusty plum).
    const std::array<Color, 3> bracket_tones = {
        Color::Rgb(92, 120, 158),
        Color::Rgb(156, 122, 66),
        Color::Rgb(131, 100, 154),
    };
    for (std::uint32_t i = 0; i < 8; ++i) {
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::RainbowFirst) + i,
                         ETS{.foreground = bracket_tones[i % bracket_tones.size()]});
    }
    for (std::uint32_t i = 0; i < 6; ++i) {
      ed.DefineTextStyle(codeeditor::markdown_heading_style_base + i,
                         ETS{.foreground = Color::Rgb(31, 86, 176), .font_style = codeeditor::FONT_STYLE_BOLD});
    }
  }
  return ed;
}
#endif

#if defined(HUXERUI_IDE_HAS_TERMINAL)
/// Builds a harmonized `TerminalStyle` with a curated 16-color ANSI palette for Dark and Light themes.
inline terminal::TerminalStyle BuildIdeTerminalStyle(bool dark, const ThemeSpec& theme) {
  const IdePalette pal = GetIdePalette(dark);
  terminal::TerminalStyle style;
  style.font = Font::Monospace(12.5F);
  style.line_height_scale = 1.28F;
  style.background = pal.editor_bg;
  style.foreground = theme.colors.on_surface;
  style.cursor = theme.colors.primary;
  style.selection = WithAlpha(theme.colors.primary, 0.28F);
  if (dark) {
    style.ansi = std::array<Color, 16>{
        Color::Rgb(39, 39, 46),    // Black
        Color::Rgb(248, 113, 113), // Red
        Color::Rgb(74, 222, 128),  // Green
        Color::Rgb(251, 191, 36),  // Yellow
        Color::Rgb(96, 165, 250),  // Blue
        Color::Rgb(192, 132, 252), // Magenta
        Color::Rgb(45, 212, 191),  // Cyan
        Color::Rgb(212, 212, 220), // White
        Color::Rgb(106, 106, 120), // Bright Black
        Color::Rgb(252, 165, 165), // Bright Red
        Color::Rgb(134, 239, 172), // Bright Green
        Color::Rgb(253, 224, 71),  // Bright Yellow
        Color::Rgb(147, 197, 253), // Bright Blue
        Color::Rgb(216, 180, 254), // Bright Magenta
        Color::Rgb(94, 234, 212),  // Bright Cyan
        Color::Rgb(244, 244, 248), // Bright White
    };
  } else {
    style.ansi = std::array<Color, 16>{
        Color::Rgb(24, 24, 27),    // Black
        Color::Rgb(207, 34, 46),   // Red
        Color::Rgb(22, 128, 61),   // Green
        Color::Rgb(180, 83, 9),    // Yellow
        Color::Rgb(37, 99, 235),   // Blue
        Color::Rgb(124, 58, 237),  // Magenta
        Color::Rgb(13, 148, 136),  // Cyan
        Color::Rgb(100, 116, 139), // White
        Color::Rgb(113, 113, 122), // Bright Black
        Color::Rgb(220, 38, 38),   // Bright Red
        Color::Rgb(22, 163, 74),   // Bright Green
        Color::Rgb(217, 119, 6),   // Bright Yellow
        Color::Rgb(59, 130, 246),  // Bright Blue
        Color::Rgb(147, 51, 234),  // Bright Magenta
        Color::Rgb(20, 184, 166),  // Bright Cyan
        Color::Rgb(24, 24, 27),    // Bright White
    };
  }
  return style;
}
#endif

/// Returns a refined semantic tint for a file icon based on filename/extension.
inline Color ResolveFileIconTint(std::string_view filename, bool is_directory, const IdePalette& pal,
                                 const ColorScheme& colors) noexcept {
  if (is_directory) {
    return colors.on_surface_variant;
  }
  if (filename == "CMakeLists.txt" || filename == "Makefile" || filename == "Dockerfile") {
    return pal.icon_build_green;
  }
  const std::size_t dot = filename.find_last_of('.');
  if (dot == std::string_view::npos || dot + 1 >= filename.size()) {
    return colors.on_surface_variant;
  }
  std::string ext;
  ext.reserve(filename.size() - dot - 1);
  for (std::size_t i = dot + 1; i < filename.size(); ++i) {
    const char ch = filename[i];
    ext.push_back((ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch);
  }
  if (ext == "cpp" || ext == "cc" || ext == "cxx" || ext == "c" || ext == "h" || ext == "hpp" || ext == "hh" ||
      ext == "mm" || ext == "m" || ext == "ts" || ext == "tsx" || ext == "go" || ext == "dart") {
    return pal.icon_code_blue;
  }
  if (ext == "json" || ext == "jsonc" || ext == "js" || ext == "mjs" || ext == "jsx" || ext == "yaml" ||
      ext == "yml" || ext == "toml" || ext == "py") {
    return pal.icon_data_amber;
  }
  if (ext == "md" || ext == "markdown" || ext == "mdown" || ext == "mdx") {
    return pal.icon_doc_violet;
  }
  if (ext == "cmake" || ext == "sh" || ext == "zsh" || ext == "bash" || ext == "gradle") {
    return pal.icon_build_green;
  }
  if (ext == "rs" || ext == "swift" || ext == "html" || ext == "htm" || ext == "kt" || ext == "kts") {
    return pal.icon_accent_coral;
  }
  return colors.on_surface_variant;
}

/// Formats a canonical language identifier into a concise status-bar display label.
inline std::string FormatLanguageLabel(std::string_view language_id) {
  if (language_id == "cpp") return "C++";
  if (language_id == "c") return "C";
  if (language_id == "objective-cpp" || language_id == "objc") return "Obj-C++";
  if (language_id == "cmake") return "CMake";
  if (language_id == "markdown") return "Markdown";
  if (language_id == "json" || language_id == "jsonc") return "JSON";
  if (language_id == "javascript") return "JavaScript";
  if (language_id == "typescript") return "TypeScript";
  if (language_id == "python") return "Python";
  if (language_id == "rust") return "Rust";
  if (language_id == "go") return "Go";
  if (language_id == "kotlin") return "Kotlin";
  if (language_id == "java") return "Java";
  if (language_id == "swift") return "Swift";
  if (language_id == "shell") return "Shell";
  if (language_id == "yaml") return "YAML";
  if (language_id == "toml") return "TOML";
  if (language_id == "xml") return "XML";
  if (language_id == "html") return "HTML";
  if (language_id == "css") return "CSS";
  if (language_id == "sql") return "SQL";
  if (language_id == "diff") return "Diff";
  if (language_id == "plaintext" || language_id.empty()) return "Plain Text";
  std::string out(language_id);
  if (!out.empty() && out[0] >= 'a' && out[0] <= 'z') {
    out[0] = static_cast<char>(out[0] - 'a' + 'A');
  }
  return out;
}

} // namespace huxerui::ide::ui
