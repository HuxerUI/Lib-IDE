#pragma once

/// @file
/// @brief Internal UI theme helpers resolving ambient `IdeWorkbenchStyle`, `IdeWorkbenchPalette`,
///        harmonized `CodeEditor`/`DiffEditor` themes, and `Terminal` ANSI palettes.

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

#include <huxerui/huxerui.h>
#include <huxerui/ide/theme.h>

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
#include <huxerui/codeeditor/theme.h>
#endif

#if defined(HUXERUI_IDE_HAS_TERMINAL)
#include <huxerui/terminal.h>
#endif

namespace huxerui::ide::ui {

using IdePalette = IdeWorkbenchPalette;

/// Returns a color with an adjusted alpha channel in `[0, 1]`.
inline Color WithAlpha(Color color, float alpha) noexcept {
  color.alpha = alpha;
  return color;
}

/// Reads the active `IdeWorkbenchStyle` from the ambient HuxerUI Environment.
inline const IdeWorkbenchStyle& UseIdeWorkbenchStyle() {
  return UseEnvironment<IdeWorkbenchStyle>();
}

/// Resolves the effective `IdeWorkbenchPalette` from `style` (falling back to `ThemeSpec` derivation).
inline IdeWorkbenchPalette ResolveIdePalette(const IdeWorkbenchStyle& style, const ThemeSpec& theme) {
  if (style.palette.has_value()) {
    return *style.palette;
  }
  return IdeWorkbenchStyle::PaletteFromThemeSpec(theme);
}

/// Reads the active `IdeWorkbenchPalette` from the ambient `IdeWorkbenchStyle` using a pre-fetched `ThemeSpec`.
inline IdeWorkbenchPalette UseIdePalette(const ThemeSpec& theme) {
  return ResolveIdePalette(UseEnvironment<IdeWorkbenchStyle>(), theme);
}

/// Reads the active `IdeWorkbenchPalette` from the ambient `IdeWorkbenchStyle` and `ThemeSpec`.
inline IdeWorkbenchPalette UseIdePalette() {
  return ResolveIdePalette(UseEnvironment<IdeWorkbenchStyle>(), UseTheme());
}

/// Resolves the effective syntax preset (`"geist"`, `"github"`, `"everforest"`) when `configured` is `"auto"`.
inline std::string ResolveEffectiveSyntaxTheme(std::string_view configured,
                                               const IdeWorkbenchStyle& wb_style,
                                               const std::shared_ptr<IdeThemeRegistry>& themes) {
  if (!configured.empty() && configured != "auto") {
    return std::string(configured);
  }
  if (!wb_style.default_syntax_theme.empty()) {
    return wb_style.default_syntax_theme;
  }
  if (themes) {
    if (const auto active = themes->ActiveTheme(); active && !active->default_syntax_theme.empty()) {
      return active->default_syntax_theme;
    }
  }
  return "geist";
}

/// Builds a non-destructive IDE-density Environment overlay from the host's active control styles.
/// Preserves the host design system's colors, borders, shadows, and ripple indications (Material 3,
/// Huxer, Studio, or custom), while harmonizing oversized mobile controls (48dp IconButton, 56dp
/// TextField) and ensuring menus, trees, and inputs stay proportionate to `theme.typography` and
/// `wb_style.control_chrome`.
inline Environment BuildCompactIdeControlEnvironment(const ThemeSpec& theme, const IdeWorkbenchStyle& wb_style) {
  auto clamp_font = [](const Font& f, float max_size) -> Font {
    return f.Size() > max_size ? f.WithSize(max_size) : f;
  };
  auto clamp_insets = [](const EdgeInsets& e, float max_h, float max_v) -> EdgeInsets {
    return EdgeInsets{
        .top = std::min(e.top, max_v),
        .right = std::min(e.right, max_h),
        .bottom = std::min(e.bottom, max_v),
        .left = std::min(e.left, max_h),
    };
  };

  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const float body_px = std::clamp(theme.typography.body_medium, 12.0F, 14.5F);

  Environment env;

  IconButtonStyle icon_btn = UseEnvironment<IconButtonStyle>();
  icon_btn.icon_size = std::min(icon_btn.icon_size, 15.0F);
  icon_btn.minimum_interactive_size = std::min(icon_btn.minimum_interactive_size, 26.0F);
  icon_btn.state_layer_size = std::min(icon_btn.state_layer_size, 26.0F);
  if (is_flat) {
    icon_btn.normal.corner_radii = CornerRadii{4.0F};
  }
  env.Set(std::move(icon_btn));

  ButtonStyle btn = UseEnvironment<ButtonStyle>();
  btn.label_style.font = clamp_font(btn.label_style.font, 12.5F);
  btn.padding = clamp_insets(btn.padding, 14.0F, 5.0F);
  btn.minimum_width = 0.0F;
  btn.minimum_height = std::min(btn.minimum_height, 28.0F);
  if (is_flat) {
    btn.normal.corner_radii = CornerRadii{4.0F};
  }
  env.Set(std::move(btn));

  ChipStyle chip = UseEnvironment<ChipStyle>();
  chip.label_style.font = clamp_font(chip.label_style.font, 11.5F);
  chip.padding = clamp_insets(chip.padding, 9.0F, 3.0F);
  chip.icon_size = std::min(chip.icon_size, 13.5F);
  chip.icon_spacing = std::min(chip.icon_spacing, 5.0F);
  chip.minimum_height = std::min(chip.minimum_height, 24.0F);
  if (is_flat) {
    chip.normal.corner_radii = CornerRadii{4.0F};
  }
  env.Set(std::move(chip));

  SegmentedButtonStyle seg = UseEnvironment<SegmentedButtonStyle>();
  seg.label_style.font = clamp_font(seg.label_style.font, 11.5F);
  seg.padding = clamp_insets(seg.padding, 10.0F, 3.0F);
  seg.icon_size = std::min(seg.icon_size, 14.0F);
  seg.icon_spacing = std::min(seg.icon_spacing, 5.0F);
  seg.minimum_segment_width = std::min(seg.minimum_segment_width, 44.0F);
  seg.minimum_height = std::min(seg.minimum_height, 26.0F);
  if (is_flat) {
    seg.corner_radii = CornerRadii{4.0F};
  }
  env.Set(std::move(seg));

  TreeViewStyle tree = UseEnvironment<TreeViewStyle>();
  tree.show_focus_indicator = false;
  tree.indent_guide = WithAlpha(theme.colors.on_surface, theme.brightness == ThemeBrightness::Dark ? 0.085F : 0.075F);
  tree.item_extent = std::min(tree.item_extent, is_m3 ? 28.0F : 25.0F);
  tree.item_spacing = is_m3 ? 2.0F : 1.0F;
  tree.item_inset = is_flat ? 4.0F : 6.0F;
  tree.indentation = std::min(tree.indentation, 15.0F);
  tree.indicator_size = std::min(tree.indicator_size, 11.5F);
  tree.item_padding = std::min(tree.item_padding, 6.0F);
  if (is_m3) {
    tree.selected_background = theme.colors.secondary_container;
    tree.item_corner_radii = CornerRadii{8.0F};
  } else if (is_flat) {
    tree.item_corner_radii = CornerRadii{4.0F};
  }
  env.Set(std::move(tree));

  TextFieldStyle field = UseEnvironment<TextFieldStyle>();
  field.label_placement = TextFieldLabelPlacement::Hidden;
  field.standard.minimum_height = std::min(field.standard.minimum_height, 28.0F);
  field.filled.minimum_height = std::min(field.filled.minimum_height, 28.0F);
  field.outlined.minimum_height = std::min(field.outlined.minimum_height, 28.0F);
  if (is_m3) {
    // Desktop Material 3 uses Outlined 8dp fields for compact IDE inputs instead of 56dp mobile underline Filled fields.
    const bool dark = theme.brightness == ThemeBrightness::Dark;
    field.variant = TextFieldVariant::Outlined;
    field.outlined.background = theme.colors.surface;
    field.outlined.border = WithAlpha(theme.colors.outline, dark ? 0.50F : 0.42F);
    field.outlined.hovered_border = WithAlpha(theme.colors.on_surface, dark ? 0.54F : 0.45F);
    field.outlined.focused_border = theme.colors.primary;
    field.outlined.corner_radii = CornerRadii{8.0F};
    field.focused_border_width = 1.5F;
    field.placeholder_style.foreground = WithAlpha(theme.colors.on_surface_variant, 0.70F);
  } else if (is_flat) {
    field.outlined.corner_radii = CornerRadii{4.0F};
    field.filled.corner_radii = CornerRadii::Top(4.0F);
  }
  field.text_style.font = clamp_font(field.text_style.font, 12.5F);
  field.placeholder_style.font = clamp_font(field.placeholder_style.font, 12.5F);
  field.padding = clamp_insets(field.padding, is_m3 ? 10.0F : 9.0F, 4.0F);
  field.leading_icon_size = std::min(field.leading_icon_size, 14.5F);
  field.trailing_icon_size = std::min(field.trailing_icon_size, 14.5F);
  env.Set(std::move(field));

  // Scale menu item heights proportionally to the active theme's body font size so menus never feel squished,
  // and guarantee section separators render cleanly across every design system (including Material 3).
  MenuStyle menu = UseEnvironment<MenuStyle>();
  const float target_menu_item_h = is_m3 ? std::max(34.0F, body_px * 2.45F) : std::max(30.0F, body_px * 2.35F);
  menu.minimum_item_height = std::clamp(menu.minimum_item_height, target_menu_item_h, target_menu_item_h + 2.0F);
  menu.item_padding = EdgeInsets{
      .top = std::clamp(menu.item_padding.top, is_m3 ? 6.0F : 5.0F, 8.0F),
      .right = std::clamp(menu.item_padding.right, 10.0F, 14.0F),
      .bottom = std::clamp(menu.item_padding.bottom, is_m3 ? 6.0F : 5.0F, 8.0F),
      .left = std::clamp(menu.item_padding.left, 10.0F, 14.0F),
  };
  menu.content_padding = EdgeInsets{
      .top = std::max(menu.content_padding.top, is_m3 ? 6.0F : 4.0F),
      .right = std::max(menu.content_padding.right, is_m3 ? 4.0F : 4.0F),
      .bottom = std::max(menu.content_padding.bottom, is_m3 ? 6.0F : 4.0F),
      .left = std::max(menu.content_padding.left, is_m3 ? 4.0F : 4.0F),
  };
  menu.icon_size = std::clamp(menu.icon_size, 14.0F, is_m3 ? 16.0F : 15.0F);
  menu.minimum_width = std::clamp(menu.minimum_width, 180.0F, 210.0F);
  if (menu.separator_mode == MenuSeparatorMode::None) {
    menu.separator_mode = MenuSeparatorMode::BetweenSections;
  }
  if (menu.separator_padding.top < 2.0F && menu.separator_padding.bottom < 2.0F) {
    menu.separator_padding = EdgeInsets::Symmetric(is_m3 ? 8.0F : 6.0F, 4.0F);
  }
  if (is_m3) {
    menu.surface.corner_radii = CornerRadii{8.0F};
    menu.item_corner_radii = CornerRadii{6.0F};
  } else if (is_flat) {
    menu.surface.corner_radii = CornerRadii{6.0F};
    menu.item_corner_radii = CornerRadii{4.0F};
  }
  env.Set(std::move(menu));

  TooltipStyle tip = UseEnvironment<TooltipStyle>();
  tip.text_style.font = clamp_font(tip.text_style.font, 11.5F);
  tip.padding = clamp_insets(tip.padding, 8.0F, 4.0F);
  tip.minimum_height = std::min(tip.minimum_height, 22.0F);
  env.Set(std::move(tip));

  SwitchStyle sw = UseEnvironment<SwitchStyle>();
  if (sw.height > 22.0F) {
    const float k = 22.0F / sw.height;
    sw.width *= k;
    sw.height = 22.0F;
    sw.minimum_interactive_height = std::min(sw.minimum_interactive_height, 24.0F);
    sw.state_layer_size *= k;
    sw.corner_radius *= k;
    sw.unchecked_thumb_radius *= k;
    sw.checked_thumb_radius *= k;
    sw.pressed_thumb_extension *= k;
  }
  env.Set(std::move(sw));

  ProgressBarStyle pbar = UseEnvironment<ProgressBarStyle>();
  pbar.height = std::min(pbar.height, 2.5F);
  env.Set(std::move(pbar));

  ProgressCircleStyle pcirc = UseEnvironment<ProgressCircleStyle>();
  pcirc.size = std::min(pcirc.size, 20.0F);
  pcirc.stroke_width = std::min(pcirc.stroke_width, 2.2F);
  env.Set(std::move(pcirc));

  ScrollBarStyle sb = UseEnvironment<ScrollBarStyle>();
  sb.thickness = std::min(sb.thickness, 6.5F);
  env.Set(std::move(sb));

  return env;
}

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
/// Style ID offset added to base `EditorStyle` IDs (`1..12`) for deprecated semantic tokens.
inline constexpr std::uint32_t kSemanticDeprecatedStyleOffset = 240U;

/// Registers strikethrough variants for every base `EditorStyle` so deprecated semantic tokens
/// preserve the active theme palette while visually marking deprecation.
inline void RegisterSemanticDeprecatedStyles(codeeditor::EditorTheme& ed) {
  for (std::uint32_t base = static_cast<std::uint32_t>(codeeditor::EditorStyle::Keyword);
       base <= static_cast<std::uint32_t>(codeeditor::EditorStyle::Preprocessor);
       ++base) {
    if (const auto it = ed.text_styles.find(base); it != ed.text_styles.end()) {
      codeeditor::EditorTextStyle dep = it->second;
      dep.font_style |= codeeditor::FONT_STYLE_STRIKETHROUGH;
      ed.DefineTextStyle(base + kSemanticDeprecatedStyleOffset, dep);
    }
  }
}

/// Builds a modern `EditorTheme` harmonized with the ambient `ThemeSpec`, `IdeWorkbenchPalette`,
/// and optional theme-provided `IdeSyntaxPalette` (used automatically when `syntax_theme == "auto"`).
inline codeeditor::EditorTheme BuildIdeEditorTheme(const ThemeSpec& theme,
                                                   const IdeWorkbenchPalette& pal,
                                                   std::string_view syntax_theme = "geist",
                                                   bool rainbow_brackets = false,
                                                   const std::optional<IdeSyntaxPalette>& custom_syntax = std::nullopt) {
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  using ES = codeeditor::EditorStyle;
  using ETS = codeeditor::EditorTextStyle;

  if (!custom_syntax.has_value() && syntax_theme == "everforest" && dark) {
    codeeditor::EditorTheme ed = codeeditor::EditorTheme::Everforest();
    ed.background_color = pal.editor_bg;
    ed.gutter_background = pal.editor_bg;
    ed.caret_width = 1.6F;
    ed.selection_text_color = Color::Transparent();
    ed.scrollbar_track_color = Color::Transparent();
    ed.split_line_color = Color::Rgb(255, 255, 255, 0.055F);
    ed.guide_color = Color::Rgb(255, 255, 255, 0.060F);
    if (!rainbow_brackets) {
      const Color quiet = Color::Rgb(157, 169, 160);
      for (std::uint32_t i = 0; i < 8; ++i) {
        ed.DefineTextStyle(static_cast<std::uint32_t>(ES::RainbowFirst) + i, ETS{.foreground = quiet});
      }
    }
    RegisterSemanticDeprecatedStyles(ed);
    return ed;
  }

  codeeditor::EditorTheme ed = dark ? codeeditor::EditorTheme::Dark() : codeeditor::EditorTheme::Light();
  ed.background_color = pal.editor_bg;
  ed.gutter_background = pal.editor_bg;
  ed.caret_width = 1.6F;
  ed.selection_text_color = Color::Transparent();
  ed.scrollbar_track_color = Color::Transparent();

  const bool is_github = (syntax_theme == "github");
  const bool is_everforest_light = (syntax_theme == "everforest" && !dark);
  const Color accent = theme.colors.primary;

  if (dark) {
    ed.text_color = theme.colors.on_surface;
    ed.cursor_color = accent;
    ed.selection_color = WithAlpha(accent, 0.22F);
    ed.current_line_color = Color::Rgb(255, 255, 255, 0.030F);
    ed.line_number_color = WithAlpha(pal.muted_text, 0.85F);
    ed.current_line_number_color = WithAlpha(theme.colors.on_surface, 0.88F);
    ed.split_line_color = Color::Rgb(255, 255, 255, 0.050F);
    ed.guide_color = Color::Rgb(255, 255, 255, 0.055F);
    ed.link_color = accent;
    ed.link_active_color = Color::Rgb(130, 194, 255);
    ed.bracket_highlight_bg_color = WithAlpha(accent, 0.14F);
    ed.bracket_highlight_border_color = WithAlpha(accent, 0.42F);
    ed.document_highlight_text_bg_color = Color::Rgb(255, 255, 255, 0.070F);
    ed.document_highlight_read_bg_color = WithAlpha(accent, 0.14F);
    ed.document_highlight_write_bg_color = Color::Rgb(242, 163, 101, 0.16F);
    ed.inlay_hint_bg_color = Color::Rgb(255, 255, 255, 0.052F);
    ed.inlay_hint_text_color = Color::Rgb(138, 144, 162);
    ed.inlay_hint_icon_color = Color::Rgb(138, 144, 162);
    ed.gutter_icon_color = Color::Rgb(128, 134, 152);
    ed.fold_placeholder_bg_color = Color::Rgb(255, 255, 255, 0.070F);
    ed.fold_placeholder_text_color = Color::Rgb(172, 178, 194);
    ed.scrollbar_thumb_color = Color::Rgb(255, 255, 255, 0.13F);
    ed.scrollbar_thumb_active_color = Color::Rgb(255, 255, 255, 0.27F);
    ed.diff_divider_background = pal.sidebar_bg;
    ed.diff_divider_border_color = pal.hairline;
    ed.completion_bg_color = pal.elevated_bg;
    ed.completion_border_color = pal.strong_border;
    ed.completion_selected_bg_color = pal.active_bg;
    ed.completion_label_color = theme.colors.on_surface;
    ed.completion_detail_color = pal.muted_text;
    ed.search_match_bg_color = Color::Rgb(232, 188, 104, 0.22F);
    ed.search_current_bg_color = Color::Rgb(232, 188, 104, 0.42F);
    ed.search_current_border_color = Color::Rgb(232, 188, 104);
    ed.diff_added_background = WithAlpha(pal.git_added, 0.10F);
    ed.diff_removed_background = WithAlpha(pal.git_deleted, 0.11F);
    ed.diff_modified_background = WithAlpha(pal.git_modified, 0.11F);
    ed.diff_added_gutter = WithAlpha(pal.git_added, 0.20F);
    ed.diff_removed_gutter = WithAlpha(pal.git_deleted, 0.22F);
    ed.diff_modified_gutter = WithAlpha(pal.git_modified, 0.20F);
    ed.diff_added_word_background = WithAlpha(pal.git_added, 0.25F);
    ed.diff_removed_word_background = WithAlpha(pal.git_deleted, 0.26F);
    ed.diff_modified_word_background = WithAlpha(pal.git_modified, 0.25F);

    if (custom_syntax.has_value()) {
      const auto& s = *custom_syntax;
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Keyword), ETS{.foreground = s.keyword});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::String), ETS{.foreground = s.string_literal});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Comment),
                         ETS{.foreground = s.comment, .font_style = codeeditor::FONT_STYLE_ITALIC});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Number), ETS{.foreground = s.number});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Builtin), ETS{.foreground = s.builtin});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Type), ETS{.foreground = s.type_name});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Class), ETS{.foreground = s.class_name});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Function), ETS{.foreground = s.function_name});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Variable), ETS{.foreground = s.variable});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Punctuation), ETS{.foreground = s.punctuation});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Annotation), ETS{.foreground = s.annotation});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Preprocessor), ETS{.foreground = s.preprocessor});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Url), ETS{.foreground = s.url});
    } else if (is_github) {
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Keyword), ETS{.foreground = Color::Rgb(255, 123, 114)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::String), ETS{.foreground = Color::Rgb(165, 214, 255)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Comment),
                         ETS{.foreground = Color::Rgb(126, 134, 148), .font_style = codeeditor::FONT_STYLE_ITALIC});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Number), ETS{.foreground = Color::Rgb(121, 192, 255)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Builtin), ETS{.foreground = Color::Rgb(121, 192, 255)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Type), ETS{.foreground = Color::Rgb(121, 192, 255)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Class), ETS{.foreground = Color::Rgb(255, 166, 87)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Function), ETS{.foreground = Color::Rgb(210, 168, 255)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Variable), ETS{.foreground = Color::Rgb(230, 237, 243)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Punctuation), ETS{.foreground = Color::Rgb(128, 136, 150)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Annotation), ETS{.foreground = Color::Rgb(255, 166, 87)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Preprocessor), ETS{.foreground = Color::Rgb(255, 123, 114)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Url), ETS{.foreground = Color::Rgb(121, 192, 255)});
    } else {
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Keyword), ETS{.foreground = Color::Rgb(247, 95, 143)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::String), ETS{.foreground = Color::Rgb(88, 213, 163)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Comment),
                         ETS{.foreground = Color::Rgb(104, 110, 126), .font_style = codeeditor::FONT_STYLE_ITALIC});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Number), ETS{.foreground = Color::Rgb(242, 163, 101)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Builtin), ETS{.foreground = Color::Rgb(242, 163, 101)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Type), ETS{.foreground = Color::Rgb(82, 168, 255)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Class), ETS{.foreground = Color::Rgb(82, 168, 255)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Function), ETS{.foreground = Color::Rgb(191, 122, 240)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Variable), ETS{.foreground = Color::Rgb(234, 236, 239)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Punctuation), ETS{.foreground = Color::Rgb(110, 116, 133)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Annotation), ETS{.foreground = Color::Rgb(232, 188, 104)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Preprocessor), ETS{.foreground = Color::Rgb(247, 95, 143)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Url), ETS{.foreground = Color::Rgb(82, 168, 255)});
    }

    const Color quiet_punct = ed.text_styles.at(static_cast<std::uint32_t>(ES::Punctuation)).foreground;
    const std::array<Color, 3> bracket_tones = {
        Color::Rgb(118, 168, 224),
        Color::Rgb(210, 178, 118),
        Color::Rgb(178, 138, 214),
    };
    for (std::uint32_t i = 0; i < 8; ++i) {
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::RainbowFirst) + i,
                         ETS{.foreground = rainbow_brackets ? bracket_tones[i % bracket_tones.size()] : quiet_punct});
    }
    const Color heading_fg = ed.text_styles.at(static_cast<std::uint32_t>(ES::Class)).foreground;
    for (std::uint32_t i = 0; i < 6; ++i) {
      ed.DefineTextStyle(codeeditor::markdown_heading_style_base + i,
                         ETS{.foreground = heading_fg, .font_style = codeeditor::FONT_STYLE_BOLD});
    }
  } else {
    if (is_everforest_light) {
      ed.background_color = pal.editor_bg;
      ed.gutter_background = pal.editor_bg;
    }
    ed.text_color = theme.colors.on_surface;
    ed.cursor_color = accent;
    ed.selection_color = WithAlpha(accent, 0.14F);
    ed.current_line_color = Color::Rgb(15, 23, 42, 0.028F);
    ed.line_number_color = WithAlpha(pal.muted_text, 0.78F);
    ed.current_line_number_color = WithAlpha(theme.colors.on_surface, 0.85F);
    ed.split_line_color = Color::Rgb(15, 23, 42, 0.055F);
    ed.guide_color = Color::Rgb(15, 23, 42, 0.055F);
    ed.link_color = accent;
    ed.link_active_color = accent;
    ed.bracket_highlight_bg_color = WithAlpha(accent, 0.09F);
    ed.bracket_highlight_border_color = WithAlpha(accent, 0.34F);
    ed.document_highlight_text_bg_color = Color::Rgb(15, 23, 42, 0.060F);
    ed.document_highlight_read_bg_color = WithAlpha(accent, 0.09F);
    ed.document_highlight_write_bg_color = Color::Rgb(194, 87, 10, 0.12F);
    ed.inlay_hint_bg_color = Color::Rgb(15, 23, 42, 0.045F);
    ed.inlay_hint_text_color = Color::Rgb(106, 115, 130);
    ed.inlay_hint_icon_color = Color::Rgb(118, 126, 140);
    ed.gutter_icon_color = Color::Rgb(126, 134, 148);
    ed.fold_placeholder_bg_color = Color::Rgb(15, 23, 42, 0.055F);
    ed.fold_placeholder_text_color = Color::Rgb(86, 95, 110);
    ed.scrollbar_thumb_color = Color::Rgb(15, 23, 42, 0.13F);
    ed.scrollbar_thumb_active_color = Color::Rgb(15, 23, 42, 0.27F);
    ed.diff_divider_background = pal.sidebar_bg;
    ed.diff_divider_border_color = pal.hairline;
    ed.completion_bg_color = pal.elevated_bg;
    ed.completion_border_color = pal.strong_border;
    ed.completion_selected_bg_color = pal.active_bg;
    ed.completion_label_color = theme.colors.on_surface;
    ed.completion_detail_color = pal.muted_text;
    ed.search_match_bg_color = Color::Rgb(234, 168, 42, 0.22F);
    ed.search_current_bg_color = Color::Rgb(234, 168, 42, 0.42F);
    ed.search_current_border_color = Color::Rgb(194, 87, 10);
    ed.diff_added_background = WithAlpha(pal.git_added, 0.090F);
    ed.diff_removed_background = WithAlpha(pal.git_deleted, 0.090F);
    ed.diff_modified_background = WithAlpha(pal.git_modified, 0.080F);
    ed.diff_added_gutter = WithAlpha(pal.git_added, 0.17F);
    ed.diff_removed_gutter = WithAlpha(pal.git_deleted, 0.17F);
    ed.diff_modified_gutter = WithAlpha(pal.git_modified, 0.15F);
    ed.diff_added_word_background = WithAlpha(pal.git_added, 0.20F);
    ed.diff_removed_word_background = WithAlpha(pal.git_deleted, 0.20F);
    ed.diff_modified_word_background = WithAlpha(pal.git_modified, 0.18F);

    if (custom_syntax.has_value()) {
      const auto& s = *custom_syntax;
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Keyword), ETS{.foreground = s.keyword});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::String), ETS{.foreground = s.string_literal});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Comment),
                         ETS{.foreground = s.comment, .font_style = codeeditor::FONT_STYLE_ITALIC});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Number), ETS{.foreground = s.number});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Builtin), ETS{.foreground = s.builtin});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Type), ETS{.foreground = s.type_name});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Class), ETS{.foreground = s.class_name});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Function), ETS{.foreground = s.function_name});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Variable), ETS{.foreground = s.variable});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Punctuation), ETS{.foreground = s.punctuation});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Annotation), ETS{.foreground = s.annotation});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Preprocessor), ETS{.foreground = s.preprocessor});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Url), ETS{.foreground = s.url});
    } else if (is_github) {
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Keyword), ETS{.foreground = Color::Rgb(207, 34, 46)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::String), ETS{.foreground = Color::Rgb(10, 48, 105)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Comment),
                         ETS{.foreground = Color::Rgb(110, 119, 129), .font_style = codeeditor::FONT_STYLE_ITALIC});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Number), ETS{.foreground = Color::Rgb(5, 80, 174)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Builtin), ETS{.foreground = Color::Rgb(5, 80, 174)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Type), ETS{.foreground = Color::Rgb(5, 80, 174)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Class), ETS{.foreground = Color::Rgb(149, 56, 0)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Function), ETS{.foreground = Color::Rgb(102, 57, 186)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Variable), ETS{.foreground = Color::Rgb(31, 35, 40)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Punctuation), ETS{.foreground = Color::Rgb(110, 119, 129)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Annotation), ETS{.foreground = Color::Rgb(149, 56, 0)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Preprocessor), ETS{.foreground = Color::Rgb(207, 34, 46)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Url), ETS{.foreground = Color::Rgb(9, 105, 218)});
    } else if (is_everforest_light) {
      ed.text_color = Color::Rgb(92, 106, 114);
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Keyword), ETS{.foreground = Color::Rgb(218, 98, 99)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::String), ETS{.foreground = Color::Rgb(112, 148, 56)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Comment),
                         ETS{.foreground = Color::Rgb(147, 159, 145), .font_style = codeeditor::FONT_STYLE_ITALIC});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Number), ETS{.foreground = Color::Rgb(214, 114, 62)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Builtin), ETS{.foreground = Color::Rgb(58, 148, 197)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Type), ETS{.foreground = Color::Rgb(53, 167, 124)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Class), ETS{.foreground = Color::Rgb(205, 148, 32)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Function), ETS{.foreground = Color::Rgb(58, 148, 197)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Variable), ETS{.foreground = Color::Rgb(92, 106, 114)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Punctuation), ETS{.foreground = Color::Rgb(138, 148, 140)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Annotation), ETS{.foreground = Color::Rgb(191, 105, 154)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Preprocessor), ETS{.foreground = Color::Rgb(214, 114, 62)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Url), ETS{.foreground = Color::Rgb(58, 148, 197)});
    } else {
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Keyword), ETS{.foreground = Color::Rgb(214, 31, 105)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::String), ETS{.foreground = Color::Rgb(14, 124, 91)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Comment),
                         ETS{.foreground = Color::Rgb(142, 149, 162), .font_style = codeeditor::FONT_STYLE_ITALIC});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Number), ETS{.foreground = Color::Rgb(194, 87, 10)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Builtin), ETS{.foreground = Color::Rgb(0, 104, 214)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Type), ETS{.foreground = Color::Rgb(0, 104, 214)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Class), ETS{.foreground = Color::Rgb(0, 104, 214)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Function), ETS{.foreground = Color::Rgb(115, 57, 216)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Variable), ETS{.foreground = Color::Rgb(23, 23, 23)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Punctuation), ETS{.foreground = Color::Rgb(138, 146, 160)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Annotation), ETS{.foreground = Color::Rgb(194, 87, 10)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Preprocessor), ETS{.foreground = Color::Rgb(214, 31, 105)});
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::Url), ETS{.foreground = Color::Rgb(0, 104, 214)});
    }

    const Color quiet_punct = ed.text_styles.at(static_cast<std::uint32_t>(ES::Punctuation)).foreground;
    const std::array<Color, 3> bracket_tones = {
        Color::Rgb(56, 114, 184),
        Color::Rgb(166, 114, 42),
        Color::Rgb(126, 86, 178),
    };
    for (std::uint32_t i = 0; i < 8; ++i) {
      ed.DefineTextStyle(static_cast<std::uint32_t>(ES::RainbowFirst) + i,
                         ETS{.foreground = rainbow_brackets ? bracket_tones[i % bracket_tones.size()] : quiet_punct});
    }
    const Color heading_fg = ed.text_styles.at(static_cast<std::uint32_t>(ES::Class)).foreground;
    for (std::uint32_t i = 0; i < 6; ++i) {
      ed.DefineTextStyle(codeeditor::markdown_heading_style_base + i,
                         ETS{.foreground = heading_fg, .font_style = codeeditor::FONT_STYLE_BOLD});
    }
  }
  RegisterSemanticDeprecatedStyles(ed);
  return ed;
}
#endif

#if defined(HUXERUI_IDE_HAS_TERMINAL)
/// Builds a harmonized `TerminalStyle` with a curated 16-color ANSI palette aligned with the ambient theme.
inline terminal::TerminalStyle BuildIdeTerminalStyle(const ThemeSpec& theme, const IdeWorkbenchPalette& pal) {
  const bool dark = theme.brightness == ThemeBrightness::Dark;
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
