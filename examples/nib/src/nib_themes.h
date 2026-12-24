#pragma once

/// @file
/// @brief Curated mainstream IDE themes shipped with Nib (Material Ocean / Palenight / Lighter,
///        Tokyo Night / Day, GitHub Light / One Dark Pro, Catppuccin Latte / Mocha).
///
/// Built strictly on top of HuxerUI's public `ThemeDefinition` and `Lib-IDE`'s public
/// `IdeWorkbenchStyle` / `IdeSyntaxPalette` / `IdeThemeRegistry` APIs (`<huxerui/ide.h>`).

#include <huxerui/huxerui.h>
#include <huxerui/ide.h>

#include <utility>

namespace nib {

namespace detail {

inline huxerui::Color WithAlpha(huxerui::Color color, float alpha) noexcept {
  color.alpha = alpha;
  return color;
}

inline void ApplyIdeTypography(huxerui::ThemeSpec& spec, bool material) noexcept {
  spec.typography.title_large = material ? 16.0F : 15.0F;
  spec.typography.body_large = material ? 14.0F : 13.5F;
  spec.typography.body_medium = material ? 13.0F : 12.5F;
  spec.typography.body_small = 11.5F;
  spec.typography.label_large = material ? 12.5F : 12.0F;
}

inline void ApplySystemBars(huxerui::ThemeDefinition& def, huxerui::Color bar_bg, bool dark) {
  def.Set(huxerui::SystemBarsAppearance{
      .status_bar_background = bar_bg,
      .navigation_bar_background = bar_bg,
      .status_bar_content =
          dark ? huxerui::SystemBarContentBrightness::Light : huxerui::SystemBarContentBrightness::Dark,
      .navigation_bar_content =
          dark ? huxerui::SystemBarContentBrightness::Light : huxerui::SystemBarContentBrightness::Dark,
  });
}

/// Applies crisp, theme-matched control styles onto Huxer-based themes (Tokyo Night, Classic, Catppuccin).
inline huxerui::ThemeDefinition FinalizeHuxerIdeTheme(
    huxerui::ThemeSpec spec,
    huxerui::ide::IdeWorkbenchStyle wb,
    bool dark,
    float item_radius
) {
  using namespace huxerui;
  const auto& pal = *wb.palette;
  const auto& c = spec.colors;
  ApplyIdeTypography(spec, false);
  spec.interactions.focus_ring.color = c.primary;

  const Color hover_overlay = WithAlpha(c.on_surface, dark ? 0.085F : 0.065F);
  const Color press_overlay = WithAlpha(c.on_surface, dark ? 0.15F : 0.12F);
  spec.interactions.indication = Indication{
      .hover = IndicationLayer{.fill = hover_overlay, .placement = IndicationPlacement::BehindContent},
      .press = IndicationLayer{.fill = press_overlay, .placement = IndicationPlacement::BehindContent},
  };

  auto def = HuxerThemeDefinition(spec, {.glass = false});
  def.Set(wb);
  def.Set(DividerStyle{.color = pal.hairline});
  ApplySystemBars(def, pal.rail_bg, dark);

  def.Set(ScrollBarStyle{
      .thickness = 6.0F,
      .minimum_thumb_extent = 24.0F,
      .margin = 2.0F,
      .corner_radius = 3.0F,
      .track_color = Color::Transparent(),
      .thumb_color = WithAlpha(c.on_surface, dark ? 0.18F : 0.19F),
  });

  def.Set(TreeViewStyle{
      .background = Color::Transparent(),
      .foreground = c.on_surface,
      .disabled_foreground = WithAlpha(c.on_surface_variant, 0.45F),
      .selected_background = pal.active_bg,
      .active_background = pal.hover_bg,
      .focus_indicator = c.primary,
      .show_focus_indicator = false,
      .indent_guide = WithAlpha(c.on_surface, dark ? 0.085F : 0.075F),
      .item_extent = 25.0F,
      .item_spacing = 1.0F,
      .item_inset = item_radius <= 4.0F ? 4.0F : 6.0F,
      .indentation = 15.0F,
      .indicator_size = 11.0F,
      .item_padding = 6.0F,
      .item_corner_radii = CornerRadii{item_radius},
      .indication = Indication{
          .hover = IndicationLayer{.fill = hover_overlay,
                                   .corner_radii = CornerRadii{item_radius},
                                   .placement = IndicationPlacement::BehindContent},
          .press = IndicationLayer{.fill = press_overlay,
                                   .corner_radii = CornerRadii{item_radius},
                                   .placement = IndicationPlacement::BehindContent},
      },
  });

  def.Set(MenuStyle{
      .surface = {
          .background = pal.elevated_bg,
          .border = Border{.color = pal.strong_border, .width = 1.0F},
          .corner_radii = CornerRadii{item_radius + 2.0F},
          .shadow = Shadow{Color::Rgb(0, 0, 0, dark ? 0.54F : 0.16F), {0.0F, 6.0F}, 20.0F, 0.0F},
      },
      .foreground = c.on_surface,
      .shortcut_foreground = pal.muted_text,
      .icon_tint = c.on_surface_variant,
      .item_indication = Indication{
          .hover = IndicationLayer{.fill = WithAlpha(c.primary, dark ? 0.20F : 0.12F),
                                   .foreground = c.on_surface,
                                   .corner_radii = CornerRadii{item_radius},
                                   .placement = IndicationPlacement::BehindContent},
          .press = IndicationLayer{.fill = WithAlpha(c.primary, dark ? 0.30F : 0.18F),
                                   .foreground = c.on_surface,
                                   .corner_radii = CornerRadii{item_radius},
                                   .placement = IndicationPlacement::BehindContent},
      },
      .separator_color = pal.hairline,
      .separator_mode = MenuSeparatorMode::BetweenSections,
      .separator_thickness = 1.0F,
      .separator_padding = EdgeInsets::Symmetric(6.0F, 4.0F),
      .content_padding = EdgeInsets::All(5.0F),
      .item_padding = EdgeInsets::Symmetric(10.0F, 5.0F),
      .item_corner_radii = CornerRadii{item_radius},
      .item_content_spacing = 8.0F,
      .shortcut_spacing = 24.0F,
      .icon_size = 14.5F,
      .minimum_width = 196.0F,
      .minimum_item_height = 30.0F,
  });

  auto fields = TextFieldStyle::Default();
  fields.variant = TextFieldVariant::Outlined;
  fields.label_placement = TextFieldLabelPlacement::Hidden;
  fields.standard = {
      .background = pal.input_bg,
      .border = WithAlpha(c.on_surface, dark ? 0.14F : 0.13F),
      .hovered_border = WithAlpha(c.on_surface, dark ? 0.28F : 0.26F),
      .focused_border = c.primary,
      .corner_radii = CornerRadii{item_radius},
      .minimum_height = 26.0F,
  };
  fields.outlined = fields.standard;
  fields.filled = fields.standard;
  fields.text_style = TextStyle{Font::System(12.0F), c.on_surface};
  fields.placeholder_style = TextStyle{Font::System(12.0F), pal.muted_text};
  fields.leading_icon = pal.muted_text;
  fields.focused_leading_icon = c.on_surface_variant;
  fields.trailing_icon = pal.muted_text;
  fields.focused_trailing_icon = c.on_surface_variant;
  fields.focused_border_width = 1.5F;
  fields.padding = EdgeInsets::Symmetric(8.0F, 3.0F);
  fields.leading_icon_size = 14.0F;
  fields.trailing_icon_size = 14.0F;
  fields.caret = c.primary;
  fields.selection = WithAlpha(c.primary, 0.28F);
  fields.composition = c.primary;
  def.Set(fields);

  return def;
}

// ===========================================================================
// 0. Nib Signature Family (Nib Light / Nib Dark) — Flagship Fresh & Airy Default
//    Sunlit porcelain & glacier sky-cyan aesthetic matching the HuxerUI / Nib brand.
// ===========================================================================

inline huxerui::ThemeDefinition BuildNibLight() {
  using namespace huxerui;
  ThemeSpec spec = HuxerLightThemeSpec();
  auto& c = spec.colors;
  const ide::IdeWorkbenchPalette pal{
      .rail_bg = Color::Rgb(242, 245, 248),       // Sunlit glacier mist shell (#F2F5F8)
      .chrome_bg = Color::Rgb(248, 250, 252),     // Crisp Slate-50 tab/header chrome (#F8FAFC)
      .sidebar_bg = Color::Rgb(250, 252, 254),    // Airy porcelain sidebar island (#FAFCFE)
      .editor_bg = Color::White(),                // Pure daylight gallery paper (#FFFFFF)
      .elevated_bg = Color::White(),
      .input_bg = Color::White(),
      .hover_bg = Color::Rgb(15, 23, 42, 0.048F),
      .active_bg = Color::Rgb(2, 132, 199, 0.105F),
      .hairline = Color::Rgb(15, 23, 42, 0.068F),
      .strong_border = Color::Rgb(15, 23, 42, 0.135F),
      .muted_text = Color::Rgb(148, 163, 184),    // Clean neutral Slate-400 (#94A3B8)
      .match_highlight_bg = Color::Rgb(245, 158, 11, 0.22F),
      .match_highlight_fg = Color::Rgb(146, 64, 14),
      .git_added = Color::Rgb(13, 148, 136),      // Fresh emerald-teal (#0D9488)
      .git_modified = Color::Rgb(2, 132, 199),    // Clear sky-azure (#0284C7)
      .git_deleted = Color::Rgb(225, 29, 72),     // Clean rose-crimson (#E11D48)
      .git_warning = Color::Rgb(217, 119, 6),     // Bright amber (#D97706)
      .icon_code_blue = Color::Rgb(2, 132, 199),
      .icon_data_amber = Color::Rgb(217, 119, 6),
      .icon_doc_violet = Color::Rgb(124, 58, 237),
      .icon_build_green = Color::Rgb(13, 148, 136),
      .icon_accent_coral = Color::Rgb(225, 29, 72),
  };

  c.primary = Color::Rgb(2, 132, 199);            // Sky-600 (#0284C7)
  c.on_primary = Color::White();
  c.primary_container = Color::Rgb(224, 242, 254);
  c.on_primary_container = Color::Rgb(7, 89, 133);
  c.secondary = Color::Rgb(13, 148, 136);         // Teal-600 (#0D9488)
  c.on_secondary = Color::White();
  c.secondary_container = Color::Rgb(224, 245, 242);
  c.on_secondary_container = Color::Rgb(17, 94, 89);
  c.background = pal.rail_bg;
  c.surface = pal.editor_bg;
  c.surface_container_low = pal.sidebar_bg;
  c.surface_container = pal.chrome_bg;
  c.surface_container_high = pal.elevated_bg;
  c.surface_container_highest = pal.active_bg;
  c.on_surface = Color::Rgb(15, 23, 42);          // Crisp Slate-900 ink (#0F172A)
  c.on_surface_variant = Color::Rgb(71, 85, 105); // Slate-600 (#475569)
  c.outline = pal.hairline;
  c.error = pal.git_deleted;

  auto wb = ide::IdeWorkbenchStyle::Studio(false);
  wb.palette = pal;
  wb.panel_corner_radius = 9.0F;
  wb.panel_gap = 5.0F;
  wb.panel_shadow = Shadow{
      .color = Color::Rgb(15, 23, 42, 0.038F),
      .offset = {0.0F, 1.0F},
      .blur_radius = 4.0F,
  };
  wb.syntax_palette = ide::IdeSyntaxPalette{
      .keyword = Color::Rgb(124, 58, 237),        // Luminous Violet-600 (#7C3AED)
      .string_literal = Color::Rgb(13, 148, 136), // Fresh Emerald-Teal (#0D9488)
      .comment = Color::Rgb(148, 163, 184),       // Clean Slate-400 (#94A3B8)
      .number = Color::Rgb(217, 119, 6),          // Clear Amber-600 (#D97706)
      .builtin = Color::Rgb(8, 145, 178),         // Cyan-600 (#0891B2)
      .type_name = Color::Rgb(3, 105, 161),       // Deep Ocean Sky-700 (#0369A1)
      .class_name = Color::Rgb(3, 105, 161),      // Deep Ocean Sky-700 (#0369A1)
      .function_name = Color::Rgb(2, 132, 199),   // Clear Azure Sky-600 (#0284C7)
      .variable = Color::Rgb(15, 23, 42),         // Crisp Slate-900 (#0F172A)
      .punctuation = Color::Rgb(100, 116, 139),   // Calm Slate-500 (#64748B)
      .annotation = Color::Rgb(217, 119, 6),      // Amber-600 (#D97706)
      .preprocessor = Color::Rgb(124, 58, 237),   // Violet-600 (#7C3AED)
      .url = Color::Rgb(2, 132, 199),             // Sky-600 (#0284C7)
  };

  return FinalizeHuxerIdeTheme(std::move(spec), std::move(wb), false, 6.0F);
}

inline huxerui::ThemeDefinition BuildNibDark() {
  using namespace huxerui;
  ThemeSpec spec = HuxerDarkThemeSpec();
  auto& c = spec.colors;
  const ide::IdeWorkbenchPalette pal{
      .rail_bg = Color::Rgb(11, 15, 23),          // Deep clear obsidian shell (#0B0F17)
      .chrome_bg = Color::Rgb(20, 26, 38),        // Calm lifted slate header (#141A26)
      .sidebar_bg = Color::Rgb(17, 22, 33),       // Distinct floating dark island (#111621)
      .editor_bg = Color::Rgb(15, 20, 30),        // Crisp deep ocean-obsidian canvas (#0F141E)
      .elevated_bg = Color::Rgb(26, 34, 49),      // #1A2231
      .input_bg = Color::Rgb(13, 18, 27),         // #0D121B
      .hover_bg = Color::Rgb(226, 232, 240, 0.065F),
      .active_bg = Color::Rgb(56, 189, 248, 0.165F),
      .hairline = Color::Rgb(226, 232, 240, 0.082F),
      .strong_border = Color::Rgb(226, 232, 240, 0.16F),
      .muted_text = Color::Rgb(100, 116, 139),    // Slate-500 (#64748B)
      .match_highlight_bg = Color::Rgb(251, 191, 36, 0.24F),
      .match_highlight_fg = Color::Rgb(254, 240, 180),
      .git_added = Color::Rgb(52, 211, 153),      // Luminous Emerald-400 (#34D399)
      .git_modified = Color::Rgb(56, 189, 248),   // Luminous Sky-400 (#38BDF8)
      .git_deleted = Color::Rgb(251, 113, 133),   // Rose-400 (#FB7185)
      .git_warning = Color::Rgb(251, 191, 36),    // Amber-400 (#FBBF24)
      .icon_code_blue = Color::Rgb(56, 189, 248),
      .icon_data_amber = Color::Rgb(251, 191, 36),
      .icon_doc_violet = Color::Rgb(167, 139, 250),
      .icon_build_green = Color::Rgb(52, 211, 153),
      .icon_accent_coral = Color::Rgb(251, 113, 133),
  };

  c.primary = Color::Rgb(56, 189, 248);           // Sky-400 (#38BDF8)
  c.on_primary = Color::Rgb(11, 15, 23);
  c.primary_container = Color::Rgb(18, 49, 72);
  c.on_primary_container = Color::Rgb(186, 230, 253);
  c.secondary = Color::Rgb(45, 212, 191);         // Teal-400 (#2DD4BF)
  c.on_secondary = Color::Rgb(11, 15, 23);
  c.secondary_container = Color::Rgb(19, 54, 56);
  c.on_secondary_container = Color::Rgb(204, 251, 241);
  c.background = pal.rail_bg;
  c.surface = pal.editor_bg;
  c.surface_container_low = pal.sidebar_bg;
  c.surface_container = pal.chrome_bg;
  c.surface_container_high = pal.elevated_bg;
  c.surface_container_highest = pal.active_bg;
  c.on_surface = Color::Rgb(226, 232, 240);       // Slate-200 (#E2E8F0)
  c.on_surface_variant = Color::Rgb(148, 163, 184); // Slate-400 (#94A3B8)
  c.outline = pal.hairline;
  c.error = pal.git_deleted;

  auto wb = ide::IdeWorkbenchStyle::Studio(true);
  wb.palette = pal;
  wb.panel_corner_radius = 9.0F;
  wb.panel_gap = 5.0F;
  wb.syntax_palette = ide::IdeSyntaxPalette{
      .keyword = Color::Rgb(167, 139, 250),       // Violet-400 (#A78BFA)
      .string_literal = Color::Rgb(52, 211, 153), // Emerald-400 (#34D399)
      .comment = Color::Rgb(100, 116, 139),       // Slate-500 (#64748B)
      .number = Color::Rgb(251, 191, 36),         // Amber-400 (#FBBF24)
      .builtin = Color::Rgb(34, 211, 238),        // Cyan-400 (#22D3EE)
      .type_name = Color::Rgb(125, 211, 252),     // Sky-300 (#7DD3FC)
      .class_name = Color::Rgb(125, 211, 252),    // Sky-300 (#7DD3FC)
      .function_name = Color::Rgb(56, 189, 248),  // Sky-400 (#38BDF8)
      .variable = Color::Rgb(226, 232, 240),      // Slate-200 (#E2E8F0)
      .punctuation = Color::Rgb(148, 163, 184),   // Slate-400 (#94A3B8)
      .annotation = Color::Rgb(251, 191, 36),     // Amber-400 (#FBBF24)
      .preprocessor = Color::Rgb(167, 139, 250),  // Violet-400 (#A78BFA)
      .url = Color::Rgb(45, 212, 191),            // Teal-400 (#2DD4BF)
  };

  return FinalizeHuxerIdeTheme(std::move(spec), std::move(wb), true, 6.0F);
}

// ===========================================================================
// 1. Material Theme Family (Material Lighter / Material Ocean / Palenight)
//    Genuine Material 3 widgets & chrome powered by iconic IDE Material palettes.
// ===========================================================================

inline huxerui::ThemeDefinition BuildMaterialLighter() {
  using namespace huxerui;
  ThemeSpec spec = MaterialLightThemeSpec();
  ApplyIdeTypography(spec, true);
  auto& c = spec.colors;
  c.primary = Color::Rgb(0, 137, 123);                   // Material Teal 600 (#00897B)
  c.on_primary = Color::White();
  c.primary_container = Color::Rgb(221, 237, 234);       // Composed low-saturation Teal container
  c.on_primary_container = Color::Rgb(16, 68, 61);       // Deep Teal-Slate ink
  c.secondary = Color::Rgb(84, 110, 122);                // Blue-Grey 600 (#546E7A)
  c.on_secondary = Color::White();
  c.secondary_container = Color::Rgb(221, 237, 234);     // Refined muted Teal-Slate M3 pill
  c.on_secondary_container = Color::Rgb(16, 68, 61);
  c.background = Color::Rgb(236, 239, 241);              // Blue-Grey 50 (#ECEFF1)
  c.surface = Color::Rgb(255, 255, 255);                 // Pure crisp editor (#FFFFFF)
  c.surface_container_low = Color::Rgb(245, 247, 249);   // Soft cool panel (#F5F7F9)
  c.surface_container = Color::Rgb(236, 239, 241);       // Shell canvas (#ECEFF1)
  c.surface_container_high = Color::Rgb(230, 236, 239);  // Tonal search bar & menus
  c.surface_container_highest = Color::Rgb(223, 230, 234);
  c.on_surface = Color::Rgb(38, 50, 56);                 // Blue-Grey 900 (#263238)
  c.on_surface_variant = Color::Rgb(84, 110, 122);       // Blue-Grey 600 (#546E7A)
  c.outline = Color::Rgb(144, 164, 174);                 // Blue-Grey 300 (#90A4AE)
  c.error = Color::Rgb(229, 57, 53);                     // Material Red 600

  auto wb = ide::IdeWorkbenchStyle::Material(spec);
  wb.palette->elevated_bg = Color::Rgb(248, 250, 251);
  wb.palette->input_bg = Color::Rgb(234, 240, 243);
  wb.palette->muted_text = Color::Rgb(144, 164, 174);
  wb.palette->git_added = Color::Rgb(67, 160, 71);
  wb.palette->git_modified = Color::Rgb(0, 137, 123);
  wb.palette->git_deleted = Color::Rgb(229, 57, 53);
  wb.palette->git_warning = Color::Rgb(245, 124, 0);
  wb.syntax_palette = ide::IdeSyntaxPalette{
      .keyword = Color::Rgb(124, 77, 255),       // #7C4DFF
      .string_literal = Color::Rgb(104, 159, 56),// #689F38
      .comment = Color::Rgb(144, 164, 174),      // #90A4AE
      .number = Color::Rgb(247, 109, 71),        // #F76D47
      .builtin = Color::Rgb(0, 172, 193),        // #00ACC1
      .type_name = Color::Rgb(226, 147, 29),     // #E2931D
      .class_name = Color::Rgb(226, 147, 29),    // #E2931D
      .function_name = Color::Rgb(57, 104, 198), // #3968C6
      .variable = Color::Rgb(38, 50, 56),        // #263238
      .punctuation = Color::Rgb(57, 173, 181),   // #39ADB5
      .annotation = Color::Rgb(156, 39, 176),    // #9C27B0
      .preprocessor = Color::Rgb(124, 77, 255),  // #7C4DFF
      .url = Color::Rgb(0, 137, 123),            // #00897B
  };

  auto def = MaterialThemeDefinition(spec);
  def.Set(std::move(wb));
  ApplySystemBars(def, c.surface_container, false);
  return def;
}

inline huxerui::ThemeDefinition BuildMaterialOcean() {
  using namespace huxerui;
  ThemeSpec spec = MaterialDarkThemeSpec();
  ApplyIdeTypography(spec, true);
  auto& c = spec.colors;
  c.primary = Color::Rgb(128, 203, 196);                 // Material Ocean Teal (#80CBC4)
  c.on_primary = Color::Rgb(9, 19, 20);
  c.primary_container = Color::Rgb(25, 52, 56);
  c.on_primary_container = Color::Rgb(178, 223, 219);
  c.secondary = Color::Rgb(130, 170, 255);               // Ocean Sky (#82AAFF)
  c.on_secondary = Color::Rgb(12, 18, 30);
  c.secondary_container = Color::Rgb(27, 51, 56);        // Luminous deep teal M3 pill
  c.on_secondary_container = Color::Rgb(178, 223, 219);
  c.background = Color::Rgb(9, 11, 16);                  // Deep Abyss Shell (#090B10)
  c.surface = Color::Rgb(15, 17, 26);                    // Iconic Material Ocean (#0F111A)
  c.surface_container_low = Color::Rgb(16, 19, 28);
  c.surface_container = Color::Rgb(19, 22, 32);          // Lifted Ocean Sidebar (#131620)
  c.surface_container_high = Color::Rgb(26, 29, 43);     // Search bar & menus (#1A1D2B)
  c.surface_container_highest = Color::Rgb(33, 37, 54);
  c.on_surface = Color::Rgb(230, 237, 243);              // Crisp ice-white ink
  c.on_surface_variant = Color::Rgb(143, 147, 162);      // #8F93A2
  c.outline = Color::Rgb(70, 75, 93);                    // #464B5D
  c.error = Color::Rgb(240, 113, 120);                   // #F07178

  auto wb = ide::IdeWorkbenchStyle::Material(spec);
  wb.palette->muted_text = Color::Rgb(89, 96, 122);
  wb.palette->git_added = Color::Rgb(195, 232, 141);     // #C3E88D
  wb.palette->git_modified = Color::Rgb(130, 170, 255);  // #82AAFF
  wb.palette->git_deleted = Color::Rgb(240, 113, 120);   // #F07178
  wb.palette->git_warning = Color::Rgb(255, 203, 107);   // #FFCB6B
  wb.syntax_palette = ide::IdeSyntaxPalette{
      .keyword = Color::Rgb(199, 146, 234),      // #C792EA
      .string_literal = Color::Rgb(195, 232, 141),// #C3E88D
      .comment = Color::Rgb(84, 110, 122),       // #546E7A
      .number = Color::Rgb(247, 140, 108),       // #F78C6C
      .builtin = Color::Rgb(137, 221, 255),      // #89DDFF
      .type_name = Color::Rgb(255, 203, 107),    // #FFCB6B
      .class_name = Color::Rgb(255, 203, 107),   // #FFCB6B
      .function_name = Color::Rgb(130, 170, 255),// #82AAFF
      .variable = Color::Rgb(238, 255, 255),     // #EEFFFF
      .punctuation = Color::Rgb(137, 221, 255),  // #89DDFF
      .annotation = Color::Rgb(255, 203, 107),   // #FFCB6B
      .preprocessor = Color::Rgb(199, 146, 234), // #C792EA
      .url = Color::Rgb(128, 203, 196),          // #80CBC4
  };

  auto def = MaterialThemeDefinition(spec);
  def.Set(std::move(wb));
  ApplySystemBars(def, c.background, true);
  return def;
}

inline huxerui::ThemeDefinition BuildMaterialPalenight() {
  using namespace huxerui;
  ThemeSpec spec = MaterialDarkThemeSpec();
  ApplyIdeTypography(spec, true);
  auto& c = spec.colors;
  c.primary = Color::Rgb(130, 170, 255);                 // Palenight Sky (#82AAFF)
  c.on_primary = Color::Rgb(18, 24, 42);
  c.primary_container = Color::Rgb(50, 58, 86);
  c.on_primary_container = Color::Rgb(210, 224, 255);
  c.secondary = Color::Rgb(199, 146, 234);               // Soft Violet (#C792EA)
  c.on_secondary = Color::Rgb(28, 18, 38);
  c.secondary_container = Color::Rgb(56, 62, 92);        // Twilight indigo M3 pill
  c.on_secondary_container = Color::Rgb(216, 224, 252);
  c.background = Color::Rgb(27, 30, 43);                 // #1B1E2B
  c.surface = Color::Rgb(41, 45, 62);                    // Iconic Palenight (#292D3E)
  c.surface_container_low = Color::Rgb(37, 41, 56);
  c.surface_container = Color::Rgb(35, 39, 56);          // #232738
  c.surface_container_high = Color::Rgb(50, 55, 77);     // #32374D
  c.surface_container_highest = Color::Rgb(60, 66, 92);
  c.on_surface = Color::Rgb(216, 222, 238);
  c.on_surface_variant = Color::Rgb(149, 157, 203);      // #959DCB
  c.outline = Color::Rgb(86, 94, 130);
  c.error = Color::Rgb(240, 113, 120);

  auto wb = ide::IdeWorkbenchStyle::Material(spec);
  wb.palette->muted_text = Color::Rgb(103, 110, 149);    // #676E95
  wb.palette->git_added = Color::Rgb(195, 232, 141);
  wb.palette->git_modified = Color::Rgb(130, 170, 255);
  wb.palette->git_deleted = Color::Rgb(240, 113, 120);
  wb.palette->git_warning = Color::Rgb(255, 203, 107);
  wb.syntax_palette = ide::IdeSyntaxPalette{
      .keyword = Color::Rgb(199, 146, 234),      // #C792EA
      .string_literal = Color::Rgb(195, 232, 141),// #C3E88D
      .comment = Color::Rgb(103, 110, 149),      // #676E95
      .number = Color::Rgb(247, 140, 108),       // #F78C6C
      .builtin = Color::Rgb(137, 221, 255),      // #89DDFF
      .type_name = Color::Rgb(255, 203, 107),    // #FFCB6B
      .class_name = Color::Rgb(255, 203, 107),   // #FFCB6B
      .function_name = Color::Rgb(130, 170, 255),// #82AAFF
      .variable = Color::Rgb(191, 199, 213),     // #BFC7D5
      .punctuation = Color::Rgb(137, 221, 255),  // #89DDFF
      .annotation = Color::Rgb(255, 203, 107),   // #FFCB6B
      .preprocessor = Color::Rgb(199, 146, 234), // #C792EA
      .url = Color::Rgb(128, 203, 196),          // #80CBC4
  };

  auto def = MaterialThemeDefinition(spec);
  def.Set(std::move(wb));
  ApplySystemBars(def, c.background, true);
  return def;
}

// ===========================================================================
// 2. Tokyo Night Family (Tokyo Day / Tokyo Night) — Floating Islands (10dp)
// ===========================================================================

inline huxerui::ThemeDefinition BuildTokyoDay() {
  using namespace huxerui;
  ThemeSpec spec = HuxerLightThemeSpec();
  auto& c = spec.colors;
  const ide::IdeWorkbenchPalette pal{
      .rail_bg = Color::Rgb(235, 238, 245),      // Airy cool-indigo mist shell (#EBEEF5)
      .chrome_bg = Color::Rgb(244, 246, 251),    // Luminous porcelain header/tabs (#F4F6FB)
      .sidebar_bg = Color::Rgb(247, 248, 252),   // Crisp floating sidebar island (#F7F8FC)
      .editor_bg = Color::White(),               // Pure daylight paper for maximum syntax pop (#FFFFFF)
      .elevated_bg = Color::White(),
      .input_bg = Color::White(),
      .hover_bg = Color::Rgb(32, 40, 62, 0.055F),
      .active_bg = Color::Rgb(46, 125, 233, 0.115F),
      .hairline = Color::Rgb(32, 40, 62, 0.08F),
      .strong_border = Color::Rgb(32, 40, 62, 0.15F),
      .muted_text = Color::Rgb(118, 127, 156),   // Balanced cool slate-indigo (#767F9C)
      .match_highlight_bg = Color::Rgb(184, 92, 0, 0.18F),
      .match_highlight_fg = Color::Rgb(124, 60, 0),
      .git_added = Color::Rgb(46, 125, 50),      // Crisp forest green (#2E7D32)
      .git_modified = Color::Rgb(46, 125, 233),  // Tokyo cobalt (#2E7DE9)
      .git_deleted = Color::Rgb(204, 51, 63),    // Clean crimson (#CC333F)
      .git_warning = Color::Rgb(184, 92, 0),     // Warm amber (#B85C00)
      .icon_code_blue = Color::Rgb(46, 125, 233),
      .icon_data_amber = Color::Rgb(184, 92, 0),
      .icon_doc_violet = Color::Rgb(140, 75, 240),
      .icon_build_green = Color::Rgb(46, 125, 50),
      .icon_accent_coral = Color::Rgb(208, 66, 94),
  };

  c.primary = Color::Rgb(46, 125, 233);          // Tokyo Cobalt (#2E7DE9)
  c.on_primary = Color::White();
  c.primary_container = Color::Rgb(221, 234, 253);
  c.on_primary_container = Color::Rgb(26, 74, 148);
  c.secondary = Color::Rgb(140, 75, 240);        // Tokyo Violet (#8C4BF0)
  c.on_secondary = Color::White();
  c.secondary_container = Color::Rgb(235, 227, 252);
  c.on_secondary_container = Color::Rgb(66, 36, 118);
  c.background = pal.rail_bg;
  c.surface = pal.editor_bg;
  c.surface_container_low = pal.sidebar_bg;
  c.surface_container = pal.chrome_bg;
  c.surface_container_high = pal.elevated_bg;
  c.surface_container_highest = pal.active_bg;
  c.on_surface = Color::Rgb(32, 40, 62);         // Deep navy ink (#20283E)
  c.on_surface_variant = Color::Rgb(84, 94, 122);// Cool graphite (#545E7A)
  c.outline = pal.hairline;
  c.error = pal.git_deleted;

  auto wb = ide::IdeWorkbenchStyle::Studio(false);
  wb.palette = pal;
  wb.syntax_palette = ide::IdeSyntaxPalette{
      .keyword = Color::Rgb(140, 75, 240),       // #8C4BF0
      .string_literal = Color::Rgb(56, 112, 57), // #387039
      .comment = Color::Rgb(139, 149, 181),      // #8B95B5
      .number = Color::Rgb(184, 92, 0),          // #B85C00
      .builtin = Color::Rgb(0, 110, 150),        // #006E96
      .type_name = Color::Rgb(0, 110, 150),      // #006E96
      .class_name = Color::Rgb(150, 98, 30),     // #96621E
      .function_name = Color::Rgb(46, 125, 233), // #2E7DE9
      .variable = Color::Rgb(32, 40, 62),        // #20283E
      .punctuation = Color::Rgb(104, 120, 168),  // #6878A8
      .annotation = Color::Rgb(184, 92, 0),      // #B85C00
      .preprocessor = Color::Rgb(140, 75, 240),  // #8C4BF0
      .url = Color::Rgb(0, 110, 150),            // #006E96
  };

  return FinalizeHuxerIdeTheme(std::move(spec), std::move(wb), false, 6.0F);
}

inline huxerui::ThemeDefinition BuildTokyoNight() {
  using namespace huxerui;
  ThemeSpec spec = HuxerDarkThemeSpec();
  auto& c = spec.colors;
  const ide::IdeWorkbenchPalette pal{
      .rail_bg = Color::Rgb(17, 18, 25),         // Deep midnight shell (#111219)
      .chrome_bg = Color::Rgb(28, 30, 43),       // Lifted indigo tab/header chrome (#1C1E2B)
      .sidebar_bg = Color::Rgb(25, 27, 39),      // Distinct floating sidebar island (#191B27)
      .editor_bg = Color::Rgb(26, 27, 38),       // Iconic Tokyo Night canvas (#1A1B26)
      .elevated_bg = Color::Rgb(36, 40, 59),     // #24283B
      .input_bg = Color::Rgb(21, 22, 32),        // #151620
      .hover_bg = Color::Rgb(192, 202, 245, 0.068F),
      .active_bg = Color::Rgb(122, 162, 247, 0.175F),
      .hairline = Color::Rgb(192, 202, 245, 0.09F),
      .strong_border = Color::Rgb(192, 202, 245, 0.17F),
      .muted_text = Color::Rgb(86, 95, 137),     // #565F89
      .match_highlight_bg = Color::Rgb(224, 175, 104, 0.25F),
      .match_highlight_fg = Color::Rgb(255, 226, 175),
      .git_added = Color::Rgb(158, 206, 106),    // #9ECE6A
      .git_modified = Color::Rgb(122, 162, 247), // #7AA2F7
      .git_deleted = Color::Rgb(247, 118, 142),  // #F7768E
      .git_warning = Color::Rgb(224, 175, 104),  // #E0AF68
      .icon_code_blue = Color::Rgb(122, 162, 247),
      .icon_data_amber = Color::Rgb(224, 175, 104),
      .icon_doc_violet = Color::Rgb(187, 154, 247),
      .icon_build_green = Color::Rgb(158, 206, 106),
      .icon_accent_coral = Color::Rgb(247, 118, 142),
  };

  c.primary = Color::Rgb(122, 162, 247);         // #7AA2F7
  c.on_primary = Color::Rgb(19, 20, 28);
  c.primary_container = Color::Rgb(40, 52, 87);
  c.on_primary_container = Color::Rgb(192, 202, 245);
  c.secondary = Color::Rgb(187, 154, 247);       // #BB9AF7
  c.on_secondary = Color::Rgb(19, 20, 28);
  c.secondary_container = Color::Rgb(46, 42, 74);
  c.on_secondary_container = Color::Rgb(215, 202, 250);
  c.background = pal.rail_bg;
  c.surface = pal.editor_bg;
  c.surface_container_low = pal.sidebar_bg;
  c.surface_container = pal.chrome_bg;
  c.surface_container_high = pal.elevated_bg;
  c.surface_container_highest = pal.active_bg;
  c.on_surface = Color::Rgb(192, 202, 245);      // #C0CAF5
  c.on_surface_variant = Color::Rgb(137, 148, 188);
  c.outline = pal.hairline;
  c.error = pal.git_deleted;

  auto wb = ide::IdeWorkbenchStyle::Studio(true);
  wb.palette = pal;
  wb.syntax_palette = ide::IdeSyntaxPalette{
      .keyword = Color::Rgb(187, 154, 247),      // #BB9AF7
      .string_literal = Color::Rgb(158, 206, 106),// #9ECE6A
      .comment = Color::Rgb(86, 95, 137),        // #565F89
      .number = Color::Rgb(255, 158, 100),       // #FF9E64
      .builtin = Color::Rgb(42, 195, 222),       // #2AC3DE
      .type_name = Color::Rgb(42, 195, 222),     // #2AC3DE
      .class_name = Color::Rgb(224, 175, 104),   // #E0AF68
      .function_name = Color::Rgb(122, 162, 247),// #7AA2F7
      .variable = Color::Rgb(192, 202, 245),     // #C0CAF5
      .punctuation = Color::Rgb(137, 221, 255),  // #89DDFF
      .annotation = Color::Rgb(224, 175, 104),   // #E0AF68
      .preprocessor = Color::Rgb(125, 207, 255), // #7DCFFF
      .url = Color::Rgb(115, 218, 202),          // #73DACA
  };

  return FinalizeHuxerIdeTheme(std::move(spec), std::move(wb), true, 6.0F);
}

// ===========================================================================
// 3. Classic High-Density Family (GitHub Light / One Dark Pro) — 0dp Flush
// ===========================================================================

inline huxerui::ThemeDefinition BuildGitHubLight() {
  using namespace huxerui;
  ThemeSpec spec = HuxerLightThemeSpec();
  auto& c = spec.colors;
  const ide::IdeWorkbenchPalette pal{
      .rail_bg = Color::Rgb(246, 248, 250),      // #F6F8FA
      .chrome_bg = Color::Rgb(246, 248, 250),
      .sidebar_bg = Color::Rgb(246, 248, 250),
      .editor_bg = Color::White(),               // #FFFFFF
      .elevated_bg = Color::White(),
      .input_bg = Color::White(),
      .hover_bg = Color::Rgb(31, 35, 40, 0.055F),
      .active_bg = Color::Rgb(9, 105, 218, 0.11F),
      .hairline = Color::Rgb(208, 215, 222, 0.72F),
      .strong_border = Color::Rgb(208, 215, 222),
      .muted_text = Color::Rgb(110, 119, 129),
      .match_highlight_bg = Color::Rgb(255, 211, 61, 0.36F),
      .match_highlight_fg = Color::Rgb(115, 72, 0),
      .git_added = Color::Rgb(26, 127, 55),      // #1A7F37
      .git_modified = Color::Rgb(9, 105, 218),   // #0969DA
      .git_deleted = Color::Rgb(207, 34, 46),    // #CF222E
      .git_warning = Color::Rgb(154, 103, 0),    // #9A6700
      .icon_code_blue = Color::Rgb(9, 105, 218),
      .icon_data_amber = Color::Rgb(154, 103, 0),
      .icon_doc_violet = Color::Rgb(130, 80, 223),
      .icon_build_green = Color::Rgb(26, 127, 55),
      .icon_accent_coral = Color::Rgb(207, 34, 46),
  };

  c.primary = Color::Rgb(9, 105, 218);           // #0969DA
  c.on_primary = Color::White();
  c.primary_container = Color::Rgb(221, 244, 255);
  c.on_primary_container = Color::Rgb(9, 105, 218);
  c.secondary = Color::Rgb(89, 99, 110);
  c.on_secondary = Color::White();
  c.secondary_container = Color::Rgb(234, 238, 242);
  c.on_secondary_container = Color::Rgb(31, 35, 40);
  c.background = pal.rail_bg;
  c.surface = pal.editor_bg;
  c.surface_container_low = pal.sidebar_bg;
  c.surface_container = pal.chrome_bg;
  c.surface_container_high = pal.elevated_bg;
  c.surface_container_highest = pal.active_bg;
  c.on_surface = Color::Rgb(31, 35, 40);         // #1F2328
  c.on_surface_variant = Color::Rgb(89, 99, 110);// #59636E
  c.outline = pal.strong_border;
  c.error = pal.git_deleted;

  ide::IdeWorkbenchStyle wb = ide::IdeWorkbenchStyle::Default();
  wb.palette = pal;
  wb.tab_chrome = ide::IdeTabChrome::AttachedTopAccent;
  wb.rail_chrome = ide::IdeRailChrome::EdgeAccentBar;
  wb.control_chrome = ide::IdeControlChrome::FlatCompact;
  wb.panel_corner_radius = 0.0F;
  wb.panel_gap = 0.0F;
  wb.show_split_separators = true;
  wb.show_chrome_dividers = true;
  wb.default_syntax_theme = "github";
  wb.syntax_palette = ide::IdeSyntaxPalette{
      .keyword = Color::Rgb(207, 34, 46),        // #CF222E
      .string_literal = Color::Rgb(10, 48, 105), // #0A3069
      .comment = Color::Rgb(110, 119, 129),      // #6E7781
      .number = Color::Rgb(5, 80, 174),          // #0550AE
      .builtin = Color::Rgb(5, 80, 174),         // #0550AE
      .type_name = Color::Rgb(5, 80, 174),       // #0550AE
      .class_name = Color::Rgb(149, 56, 0),      // #953800
      .function_name = Color::Rgb(130, 80, 223), // #8250DF
      .variable = Color::Rgb(31, 35, 40),        // #1F2328
      .punctuation = Color::Rgb(87, 96, 106),    // #57606A
      .annotation = Color::Rgb(149, 56, 0),      // #953800
      .preprocessor = Color::Rgb(207, 34, 46),   // #CF222E
      .url = Color::Rgb(9, 105, 218),            // #0969DA
  };

  return FinalizeHuxerIdeTheme(std::move(spec), std::move(wb), false, 4.0F);
}

inline huxerui::ThemeDefinition BuildOneDarkPro() {
  using namespace huxerui;
  ThemeSpec spec = HuxerDarkThemeSpec();
  auto& c = spec.colors;
  const ide::IdeWorkbenchPalette pal{
      .rail_bg = Color::Rgb(33, 37, 43),         // #21252B
      .chrome_bg = Color::Rgb(33, 37, 43),
      .sidebar_bg = Color::Rgb(33, 37, 43),
      .editor_bg = Color::Rgb(40, 44, 52),       // Iconic One Dark (#282C34)
      .elevated_bg = Color::Rgb(44, 49, 58),     // #2C313A
      .input_bg = Color::Rgb(29, 31, 35),        // #1D1F23
      .hover_bg = Color::Rgb(171, 178, 191, 0.075F),
      .active_bg = Color::Rgb(97, 175, 239, 0.18F),
      .hairline = Color::Rgb(24, 26, 31),        // #181A1F crisp dark seam
      .strong_border = Color::Rgb(62, 68, 81),   // #3E4451
      .muted_text = Color::Rgb(92, 99, 112),     // #5C6370
      .match_highlight_bg = Color::Rgb(229, 192, 123, 0.26F),
      .match_highlight_fg = Color::Rgb(245, 224, 176),
      .git_added = Color::Rgb(152, 195, 121),    // #98C379
      .git_modified = Color::Rgb(97, 175, 239),  // #61AFEF
      .git_deleted = Color::Rgb(224, 108, 117),  // #E06C75
      .git_warning = Color::Rgb(229, 192, 123),  // #E5C07B
      .icon_code_blue = Color::Rgb(97, 175, 239),
      .icon_data_amber = Color::Rgb(229, 192, 123),
      .icon_doc_violet = Color::Rgb(198, 120, 221),
      .icon_build_green = Color::Rgb(152, 195, 121),
      .icon_accent_coral = Color::Rgb(224, 108, 117),
  };

  c.primary = Color::Rgb(97, 175, 239);          // #61AFEF
  c.on_primary = Color::Rgb(24, 26, 31);
  c.primary_container = Color::Rgb(44, 62, 85);
  c.on_primary_container = Color::Rgb(196, 225, 252);
  c.secondary = Color::Rgb(198, 120, 221);       // #C678DD
  c.on_secondary = Color::Rgb(24, 26, 31);
  c.secondary_container = Color::Rgb(56, 46, 68);
  c.on_secondary_container = Color::Rgb(225, 200, 236);
  c.background = pal.rail_bg;
  c.surface = pal.editor_bg;
  c.surface_container_low = pal.sidebar_bg;
  c.surface_container = pal.chrome_bg;
  c.surface_container_high = pal.elevated_bg;
  c.surface_container_highest = pal.active_bg;
  c.on_surface = Color::Rgb(198, 205, 217);
  c.on_surface_variant = Color::Rgb(132, 140, 152);
  c.outline = pal.strong_border;
  c.error = pal.git_deleted;

  ide::IdeWorkbenchStyle wb = ide::IdeWorkbenchStyle::Default();
  wb.palette = pal;
  wb.tab_chrome = ide::IdeTabChrome::AttachedTopAccent;
  wb.rail_chrome = ide::IdeRailChrome::EdgeAccentBar;
  wb.control_chrome = ide::IdeControlChrome::FlatCompact;
  wb.panel_corner_radius = 0.0F;
  wb.panel_gap = 0.0F;
  wb.show_split_separators = true;
  wb.show_chrome_dividers = true;
  wb.syntax_palette = ide::IdeSyntaxPalette{
      .keyword = Color::Rgb(198, 120, 221),      // #C678DD
      .string_literal = Color::Rgb(152, 195, 121),// #98C379
      .comment = Color::Rgb(92, 99, 112),        // #5C6370
      .number = Color::Rgb(209, 154, 102),       // #D19A66
      .builtin = Color::Rgb(86, 182, 194),       // #56B6C2
      .type_name = Color::Rgb(229, 192, 123),    // #E5C07B
      .class_name = Color::Rgb(229, 192, 123),   // #E5C07B
      .function_name = Color::Rgb(97, 175, 239), // #61AFEF
      .variable = Color::Rgb(224, 108, 117),     // #E06C75
      .punctuation = Color::Rgb(171, 178, 191),  // #ABB2BF
      .annotation = Color::Rgb(229, 192, 123),   // #E5C07B
      .preprocessor = Color::Rgb(198, 120, 221), // #C678DD
      .url = Color::Rgb(86, 182, 194),           // #56B6C2
  };

  return FinalizeHuxerIdeTheme(std::move(spec), std::move(wb), true, 4.0F);
}

// ===========================================================================
// 4. Catppuccin Family (Latte / Mocha) — Soft Islands (8dp)
// ===========================================================================

inline huxerui::ThemeDefinition BuildCatppuccinLatte() {
  using namespace huxerui;
  ThemeSpec spec = HuxerLightThemeSpec();
  auto& c = spec.colors;
  const ide::IdeWorkbenchPalette pal{
      .rail_bg = Color::Rgb(220, 224, 232),      // Crust (#DCE0E8)
      .chrome_bg = Color::Rgb(230, 233, 239),    // Mantle (#E6E9EF)
      .sidebar_bg = Color::Rgb(230, 233, 239),   // Mantle (#E6E9EF)
      .editor_bg = Color::Rgb(239, 241, 245),    // Base (#EFF1F5)
      .elevated_bg = Color::White(),
      .input_bg = Color::Rgb(246, 247, 250),
      .hover_bg = Color::Rgb(76, 79, 105, 0.065F),
      .active_bg = Color::Rgb(30, 102, 245, 0.12F),
      .hairline = Color::Rgb(76, 79, 105, 0.10F),
      .strong_border = Color::Rgb(76, 79, 105, 0.18F),
      .muted_text = Color::Rgb(140, 143, 161),   // Overlay1 (#8C8FA1)
      .match_highlight_bg = Color::Rgb(223, 142, 29, 0.22F),
      .match_highlight_fg = Color::Rgb(140, 82, 0),
      .git_added = Color::Rgb(64, 160, 43),      // Green (#40A02B)
      .git_modified = Color::Rgb(30, 102, 245),  // Blue (#1E66F5)
      .git_deleted = Color::Rgb(210, 15, 57),    // Red (#D20F39)
      .git_warning = Color::Rgb(223, 142, 29),   // Yellow (#DF8E1D)
      .icon_code_blue = Color::Rgb(30, 102, 245),
      .icon_data_amber = Color::Rgb(223, 142, 29),
      .icon_doc_violet = Color::Rgb(136, 57, 239),
      .icon_build_green = Color::Rgb(64, 160, 43),
      .icon_accent_coral = Color::Rgb(230, 69, 83),
  };

  c.primary = Color::Rgb(30, 102, 245);          // Latte Blue (#1E66F5)
  c.on_primary = Color::White();
  c.primary_container = Color::Rgb(214, 228, 252);
  c.on_primary_container = Color::Rgb(20, 68, 168);
  c.secondary = Color::Rgb(136, 57, 239);        // Latte Mauve (#8839EF)
  c.on_secondary = Color::White();
  c.secondary_container = Color::Rgb(232, 222, 250);
  c.on_secondary_container = Color::Rgb(84, 34, 156);
  c.background = pal.rail_bg;
  c.surface = pal.editor_bg;
  c.surface_container_low = pal.sidebar_bg;
  c.surface_container = pal.chrome_bg;
  c.surface_container_high = pal.elevated_bg;
  c.surface_container_highest = pal.active_bg;
  c.on_surface = Color::Rgb(76, 79, 105);        // Text (#4C4F69)
  c.on_surface_variant = Color::Rgb(108, 111, 133); // Subtext0 (#6C6F85)
  c.outline = pal.hairline;
  c.error = pal.git_deleted;

  auto wb = ide::IdeWorkbenchStyle::Studio(false);
  wb.palette = pal;
  wb.panel_corner_radius = 8.0F;
  wb.panel_gap = 5.0F;
  wb.syntax_palette = ide::IdeSyntaxPalette{
      .keyword = Color::Rgb(136, 57, 239),       // Mauve (#8839EF)
      .string_literal = Color::Rgb(64, 160, 43), // Green (#40A02B)
      .comment = Color::Rgb(156, 160, 176),      // Overlay0 (#9CA0B0)
      .number = Color::Rgb(254, 100, 11),        // Peach (#FE640B)
      .builtin = Color::Rgb(4, 165, 229),        // Sky (#04A5E5)
      .type_name = Color::Rgb(223, 142, 29),     // Yellow (#DF8E1D)
      .class_name = Color::Rgb(223, 142, 29),    // Yellow (#DF8E1D)
      .function_name = Color::Rgb(30, 102, 245), // Blue (#1E66F5)
      .variable = Color::Rgb(76, 79, 105),       // Text (#4C4F69)
      .punctuation = Color::Rgb(124, 127, 147),  // Overlay2 (#7C7F93)
      .annotation = Color::Rgb(234, 118, 203),   // Pink (#EA76CB)
      .preprocessor = Color::Rgb(210, 15, 57),   // Red (#D20F39)
      .url = Color::Rgb(23, 146, 153),           // Teal (#179299)
  };

  return FinalizeHuxerIdeTheme(std::move(spec), std::move(wb), false, 6.0F);
}

inline huxerui::ThemeDefinition BuildCatppuccinMocha() {
  using namespace huxerui;
  ThemeSpec spec = HuxerDarkThemeSpec();
  auto& c = spec.colors;
  const ide::IdeWorkbenchPalette pal{
      .rail_bg = Color::Rgb(17, 17, 27),         // Crust (#11111B)
      .chrome_bg = Color::Rgb(24, 24, 37),       // Mantle (#181825)
      .sidebar_bg = Color::Rgb(24, 24, 37),      // Mantle (#181825)
      .editor_bg = Color::Rgb(30, 30, 46),       // Base (#1E1E2E)
      .elevated_bg = Color::Rgb(49, 50, 68),     // Surface0 (#313244)
      .input_bg = Color::Rgb(24, 24, 37),
      .hover_bg = Color::Rgb(205, 214, 244, 0.068F),
      .active_bg = Color::Rgb(137, 180, 250, 0.17F),
      .hairline = Color::Rgb(205, 214, 244, 0.09F),
      .strong_border = Color::Rgb(205, 214, 244, 0.17F),
      .muted_text = Color::Rgb(108, 112, 134),   // Overlay0 (#6C7086)
      .match_highlight_bg = Color::Rgb(249, 226, 175, 0.24F),
      .match_highlight_fg = Color::Rgb(250, 236, 200),
      .git_added = Color::Rgb(166, 227, 161),    // Green (#A6E3A1)
      .git_modified = Color::Rgb(137, 180, 250), // Blue (#89B4FA)
      .git_deleted = Color::Rgb(243, 139, 168),  // Red (#F38BA8)
      .git_warning = Color::Rgb(249, 226, 175),  // Yellow (#F9E2AF)
      .icon_code_blue = Color::Rgb(137, 180, 250),
      .icon_data_amber = Color::Rgb(249, 226, 175),
      .icon_doc_violet = Color::Rgb(203, 166, 247),
      .icon_build_green = Color::Rgb(166, 227, 161),
      .icon_accent_coral = Color::Rgb(243, 139, 168),
  };

  c.primary = Color::Rgb(137, 180, 250);         // Mocha Blue (#89B4FA)
  c.on_primary = Color::Rgb(17, 17, 27);
  c.primary_container = Color::Rgb(42, 54, 82);
  c.on_primary_container = Color::Rgb(205, 214, 244);
  c.secondary = Color::Rgb(203, 166, 247);       // Mocha Mauve (#CBA6F7)
  c.on_secondary = Color::Rgb(17, 17, 27);
  c.secondary_container = Color::Rgb(56, 46, 76);
  c.on_secondary_container = Color::Rgb(230, 214, 252);
  c.background = pal.rail_bg;
  c.surface = pal.editor_bg;
  c.surface_container_low = pal.sidebar_bg;
  c.surface_container = pal.chrome_bg;
  c.surface_container_high = pal.elevated_bg;
  c.surface_container_highest = pal.active_bg;
  c.on_surface = Color::Rgb(205, 214, 244);      // Text (#CDD6F4)
  c.on_surface_variant = Color::Rgb(166, 173, 200); // Subtext0 (#A6ADC8)
  c.outline = pal.hairline;
  c.error = pal.git_deleted;

  auto wb = ide::IdeWorkbenchStyle::Studio(true);
  wb.palette = pal;
  wb.panel_corner_radius = 8.0F;
  wb.panel_gap = 5.0F;
  wb.syntax_palette = ide::IdeSyntaxPalette{
      .keyword = Color::Rgb(203, 166, 247),      // Mauve (#CBA6F7)
      .string_literal = Color::Rgb(166, 227, 161),// Green (#A6E3A1)
      .comment = Color::Rgb(108, 112, 134),      // Overlay0 (#6C7086)
      .number = Color::Rgb(250, 179, 135),       // Peach (#FAB387)
      .builtin = Color::Rgb(137, 220, 235),      // Sky (#89DCEB)
      .type_name = Color::Rgb(249, 226, 175),    // Yellow (#F9E2AF)
      .class_name = Color::Rgb(249, 226, 175),   // Yellow (#F9E2AF)
      .function_name = Color::Rgb(137, 180, 250),// Blue (#89B4FA)
      .variable = Color::Rgb(205, 214, 244),     // Text (#CDD6F4)
      .punctuation = Color::Rgb(147, 153, 178),  // Overlay2 (#9399B2)
      .annotation = Color::Rgb(245, 194, 231),   // Pink (#F5C2E7)
      .preprocessor = Color::Rgb(243, 139, 168), // Red (#F38BA8)
      .url = Color::Rgb(148, 226, 213),          // Teal (#94E2D5)
  };

  return FinalizeHuxerIdeTheme(std::move(spec), std::move(wb), true, 6.0F);
}

} // namespace detail

/// Registers Nib's flagship and mainstream IDE themes strictly via `IdeRuntime::Themes()`.
inline void RegisterNibThemes(huxerui::ide::IdeRuntime& runtime) {
  using namespace huxerui;
  auto themes = runtime.Themes();

  // 0. Nib Signature (Flagship sunlit porcelain & glacier sky-cyan default)
  themes->RegisterTheme(
      ide::IdeThemeDescriptor{
          .id = "nib.light",
          .label = "Nib Light",
          .family = "Nib",
          .brightness = ThemeBrightness::Light,
          .paired_theme_id = "nib.dark",
          .description = "Sunlit porcelain Floating Islands with clear sky-azure and emerald-teal syntax.",
      },
      [] { return detail::BuildNibLight(); }
  );
  themes->RegisterTheme(
      ide::IdeThemeDescriptor{
          .id = "nib.dark",
          .label = "Nib Dark",
          .family = "Nib",
          .brightness = ThemeBrightness::Dark,
          .paired_theme_id = "nib.light",
          .description = "Clear deep obsidian Floating Islands with luminous glacier sky-cyan and mint highlights.",
      },
      [] { return detail::BuildNibDark(); }
  );

  // 1. Tokyo Night (Floating Islands 10dp)
  themes->RegisterTheme(
      ide::IdeThemeDescriptor{
          .id = "tokyo.day",
          .label = "Tokyo Day",
          .family = "Tokyo Night",
          .brightness = ThemeBrightness::Light,
          .paired_theme_id = "tokyo.night",
          .description = "Porcelain-crisp daylight Floating Islands workspace with cobalt and violet highlights.",
      },
      [] { return detail::BuildTokyoDay(); }
  );
  themes->RegisterTheme(
      ide::IdeThemeDescriptor{
          .id = "tokyo.night",
          .label = "Tokyo Night",
          .family = "Tokyo Night",
          .brightness = ThemeBrightness::Dark,
          .paired_theme_id = "tokyo.day",
          .description = "Midnight Tokyo Night Floating Islands with luminous indigo and neon blue syntax.",
      },
      [] { return detail::BuildTokyoNight(); }
  );

  // 2. Classic High-Density (0dp flush + AttachedTopAccent tabs + EdgeAccentBar rail)
  themes->RegisterTheme(
      ide::IdeThemeDescriptor{
          .id = "github.light",
          .label = "GitHub Light",
          .family = "Classic",
          .brightness = ThemeBrightness::Light,
          .paired_theme_id = "onedark.pro",
          .description = "Crisp high-density GitHub Light flush IDE with top-accent tabs.",
      },
      [] { return detail::BuildGitHubLight(); }
  );
  themes->RegisterTheme(
      ide::IdeThemeDescriptor{
          .id = "onedark.pro",
          .label = "One Dark Pro",
          .family = "Classic",
          .brightness = ThemeBrightness::Dark,
          .paired_theme_id = "github.light",
          .description = "Iconic high-density One Dark Pro flush IDE with classic syntax palette.",
      },
      [] { return detail::BuildOneDarkPro(); }
  );

  // 3. Catppuccin (Soft Islands 8dp)
  themes->RegisterTheme(
      ide::IdeThemeDescriptor{
          .id = "catppuccin.latte",
          .label = "Catppuccin Latte",
          .family = "Catppuccin",
          .brightness = ThemeBrightness::Light,
          .paired_theme_id = "catppuccin.mocha",
          .description = "Soothing pastel Catppuccin Latte with soft rounded island panels.",
      },
      [] { return detail::BuildCatppuccinLatte(); }
  );
  themes->RegisterTheme(
      ide::IdeThemeDescriptor{
          .id = "catppuccin.mocha",
          .label = "Catppuccin Mocha",
          .family = "Catppuccin",
          .brightness = ThemeBrightness::Dark,
          .paired_theme_id = "catppuccin.latte",
          .description = "Cozy low-fatigue Catppuccin Mocha with soft rounded island panels.",
      },
      [] { return detail::BuildCatppuccinMocha(); }
  );

  // 4. Material Theme (Material 3 chrome + Equinusocio Material Lighter / Ocean / Palenight)
  themes->RegisterTheme(
      ide::IdeThemeDescriptor{
          .id = "material.lighter",
          .label = "Material Lighter",
          .family = "Material",
          .brightness = ThemeBrightness::Light,
          .paired_theme_id = "material.ocean",
          .description = "Crisp Material Lighter surfaces with signature teal accents and M3 chrome.",
      },
      [] { return detail::BuildMaterialLighter(); }
  );
  themes->RegisterTheme(
      ide::IdeThemeDescriptor{
          .id = "material.ocean",
          .label = "Material Ocean",
          .family = "Material",
          .brightness = ThemeBrightness::Dark,
          .paired_theme_id = "material.lighter",
          .description = "Deep abyssal Material Ocean canvas with luminous teal highlights and M3 chrome.",
      },
      [] { return detail::BuildMaterialOcean(); }
  );
  themes->RegisterTheme(
      ide::IdeThemeDescriptor{
          .id = "material.palenight",
          .label = "Material Palenight",
          .family = "Material",
          .brightness = ThemeBrightness::Dark,
          .paired_theme_id = "material.lighter",
          .description = "Velvety twilight indigo Material Palenight with sky-blue and violet accents.",
      },
      [] { return detail::BuildMaterialPalenight(); }
  );
}

} // namespace nib
