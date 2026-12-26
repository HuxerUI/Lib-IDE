#pragma once

/// @file
/// @brief Design-system-agnostic workbench styling (`IdeWorkbenchPalette`, `IdeWorkbenchStyle`),
///        multi-theme registry (`IdeThemeRegistry`), and optional curated Studio theme builder.
///
/// `IdeWorkbench()` does **not** force any built-in HuxerUI design system. Host applications
/// wrap `IdeWorkbench()` in whatever `huxerui::Theme(...)` they choose (`MaterialThemeDefinition`,
/// `HuxerThemeDefinition`, or a completely custom `ThemeDefinition`), and optionally inject
/// `IdeWorkbenchStyle` via `ThemeDefinition::Set(...)` to customize IDE-specific chrome
/// surfaces, panel geometry (flat vs. Floating Islands), and semantic accents.
///
/// For applications supporting multiple user-selectable themes (including plugin-contributed themes),
/// register named themes into `runtime->Themes()` (`IdeThemeRegistry`) and apply
/// `runtime->Themes()->BuildActiveThemeDefinition()` in `App()`.
///
/// @code{.cpp}
/// // Example 1: Fixed Material 3 host application (zero theme switcher chrome)
/// huxerui::View App() {
///   return huxerui::Theme(
///       huxerui::MaterialThemeDefinition(),
///       huxerui::ide::IdeWorkbench()
///   );
/// }
///
/// // Example 2: Multi-theme host application (Studio / Classic / Material / Everforest / Plugins)
/// huxerui::View App() {
///   const auto rt = huxerui::UseService<huxerui::ide::IdeRuntime>();
///   if (auto def = rt->Themes()->BuildActiveThemeDefinition()) {
///     return huxerui::Theme(std::move(*def), huxerui::ide::IdeWorkbench(rt));
///   }
///   return huxerui::ide::IdeWorkbench(rt);
/// }
/// @endcode
///
/// @see huxerui/ide/workbench.h
/// @see huxerui/theme.h

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <huxerui/color.h>
#include <huxerui/ide/subscription.h>
#include <huxerui/modifier.h>
#include <huxerui/state.h>
#include <huxerui/theme.h>

namespace huxerui::ide {

/// @brief Semantic surface and accent color palette consumed by `IdeWorkbench()` chrome and panels.
///
/// Supplied optionally inside `IdeWorkbenchStyle::palette`. When omitted, `IdeWorkbench()`
/// derives every token automatically from the ambient `huxerui::ThemeSpec` via
/// `IdeWorkbenchStyle::PaletteFromThemeSpec()`.
struct IdeWorkbenchPalette {
  /// Outer shell canvas (title bar, activity rail, status bar, and inter-panel gutters).
  Color rail_bg;
  /// Secondary header strip surface inside panels and editor tab wells.
  Color chrome_bg;
  /// Docked sidebars and bottom tool panel surfaces.
  Color sidebar_bg;
  /// Primary code editor canvas, active tabs, and terminal canvas.
  Color editor_bg;
  /// Elevated overlays: context menus, Quick Open, Command Palette, and Find bar.
  Color elevated_bg;
  /// Recessed input box surface.
  Color input_bg;
  /// Subtle hover wash for interactive rows, tabs, and icon targets.
  Color hover_bg;
  /// Selected row or active item surface tint.
  Color active_bg;
  /// Delicate 1dp hairline divider or panel rim border.
  Color hairline;
  /// Higher-contrast rim border for elevated popups, menus, and floating bars.
  Color strong_border;
  /// Tertiary muted foreground ink (shortcut keycaps, relative paths, secondary captions).
  Color muted_text;
  /// Search match highlight fill.
  Color match_highlight_bg;
  /// Search match highlight foreground ink.
  Color match_highlight_fg;
  /// Git added / untracked semantic accent.
  Color git_added;
  /// Git modified semantic accent.
  Color git_modified;
  /// Git deleted / error semantic accent.
  Color git_deleted;
  /// Git conflicted / warning semantic accent.
  Color git_warning;
  /// File icon tint for primary source-code files.
  Color icon_code_blue;
  /// File icon tint for data, JSON, YAML, and script files.
  Color icon_data_amber;
  /// File icon tint for Markdown and documentation files.
  Color icon_doc_violet;
  /// File icon tint for CMake, build, and shell files.
  Color icon_build_green;
  /// File icon tint for systems, markup, and accent file types.
  Color icon_accent_coral;

  bool operator==(const IdeWorkbenchPalette&) const = default;
};

/// @brief Lexical syntax-highlighting token palette optionally attached to `IdeWorkbenchStyle`.
///
/// When present and `editor.syntaxTheme` is `"auto"`, `CodeEditor` and `DiffEditor` render
/// these exact token colors so workbench chrome and code syntax form a single cohesive theme
/// (such as Material Ocean, Tokyo Night, One Dark Pro, or Catppuccin Mocha) without requiring
/// preset changes in `Lib-IDE`.
struct IdeSyntaxPalette {
  /// Language keywords (`if`, `return`, `class`, `const`).
  Color keyword;
  /// String and character literals.
  Color string_literal;
  /// Line and block comments (rendered italic).
  Color comment;
  /// Numeric and boolean constants.
  Color number;
  /// Built-in primitives and standard functions.
  Color builtin;
  /// Type names and object properties.
  Color type_name;
  /// Class, struct, and enum declarations.
  Color class_name;
  /// Function and method identifiers.
  Color function_name;
  /// Local variables and member fields.
  Color variable;
  /// Punctuation, delimiters, and operators.
  Color punctuation;
  /// Attributes, annotations, decorators, and lifetimes.
  Color annotation;
  /// Preprocessor directives and macros.
  Color preprocessor;
  /// Hyperlinks and URLs inside comments or strings.
  Color url;

  bool operator==(const IdeSyntaxPalette&) const = default;
};

/// @brief Visual chrome style for document tabs and bottom panel tabs.
enum class IdeTabChrome : std::uint8_t {
  /// Flush attached tabs with a 2dp top accent bar on the active tab (Classic VS Code / Xcode style).
  AttachedTopAccent = 0,
  /// Elevated rounded pill tabs lifted over the tab strip (Studio / Floating Islands style).
  FloatingPill = 1,
  /// Material 3 flat tabs with a 3dp rounded bottom primary indicator bar and primary active ink.
  MaterialIndicator = 2,
};

/// @brief Visual chrome style for the docked Left / Right Activity Rail.
enum class IdeRailChrome : std::uint8_t {
  /// Classic inset 3x16dp rounded vertical accent pill inside a subtle centered rounded tile.
  EdgeAccentBar = 0,
  /// Neutral elevated rounded card with subtle shadow (Studio / Floating Islands style).
  FloatingCard = 1,
  /// Material 3 NavigationRail stadium capsule filled with `secondary_container`.
  MaterialPill = 2,
};

/// @brief Visual chrome style for action buttons, toggles, segmented controls, command bar, and cards.
enum class IdeControlChrome : std::uint8_t {
  /// Crisp compact flat controls with small 4dp radii and subtle hairlines (Classic IDE).
  FlatCompact = 0,
  /// Soft elevated controls with 6-8dp radii and delicate lift shadows (Studio / Floating Islands).
  ElevatedSoft = 1,
  /// Material 3 tonal surfaces, stadium pill buttons/search/segments, and zero fake drop shadows.
  MaterialTonal = 2,
};

/// @brief Design-system-agnostic Environment style governing IDE workbench surfaces, chrome language, and geometry.
///
/// Satisfies `huxerui::EnvironmentValue` so any host `ThemeDefinition` or `Environment` can
/// attach it via `definition.Set(IdeWorkbenchStyle{...})` without coupling `Lib-IDE` to any
/// particular HuxerUI control theme.
struct IdeWorkbenchStyle {
  /// Optional explicit IDE color palette; when unset, derived automatically from `UseTheme()`.
  std::optional<IdeWorkbenchPalette> palette{};
  /// Document and bottom panel tab visual language (`AttachedTopAccent`, `FloatingPill`, or `MaterialIndicator`).
  IdeTabChrome tab_chrome = IdeTabChrome::AttachedTopAccent;
  /// Docked Left / Right activity rail active indicator language (`EdgeAccentBar`, `FloatingCard`, or `MaterialPill`).
  IdeRailChrome rail_chrome = IdeRailChrome::EdgeAccentBar;
  /// Chrome control language for command bar, toggles, segmented groups, buttons, and welcome cards.
  IdeControlChrome control_chrome = IdeControlChrome::FlatCompact;
  /// Corner radius in dp of docked sidebar, editor, and bottom panel containers (`0.0F` = classic flat, `10.0F` = Floating Islands, `12.0F` = Material 3).
  float panel_corner_radius = 0.0F;
  /// Breathing gap in dp separating adjacent docked panels (`0.0F` = flush classic layout, `6.0F` = Floating Islands / M3 tonal panes).
  float panel_gap = 0.0F;
  /// When `true`, `SplitLayout` paints visible hairline separators between adjacent panels.
  bool show_split_separators = true;
  /// When `true`, paints framing dividers along the title bar, activity rail, and status bar.
  bool show_chrome_dividers = true;
  /// Optional outer elevation shadow around rounded docked panel surfaces.
  std::optional<Shadow> panel_shadow{};
  /// Base corner radius in dp for tabs, pills, and compact toolbar controls.
  float control_corner_radius = 4.0F;
  /// Logical width in dp of the docked Left / Right activity rail.
  float activity_rail_width = 46.0F;
  /// Logical height in dp of the integrated desktop title bar.
  float title_bar_height = 36.0F;
  /// Logical height in dp of the bottom status bar.
  float status_bar_height = 24.0F;
  /// Recommended syntax preset (`"geist"`, `"github"`, `"everforest"`) used when `editor.syntaxTheme` is `"auto"`.
  std::string default_syntax_theme;
  /// Optional explicit syntax token palette applied when `editor.syntaxTheme` is `"auto"` (takes precedence over `default_syntax_theme`).
  std::optional<IdeSyntaxPalette> syntax_palette{};
  /// When `true`, `IdeWorkbench()` clamps oversized mobile control metrics (48dp IconButton, 56dp TextField)
  /// to harmonious IDE density while preserving 100% of the host design system's colors, radii, borders, and ripples.
  bool compact_control_density = true;

  /// @brief Returns the default neutral style: Classic flush IDE (`AttachedTopAccent` tabs, `EdgeAccentBar` rail, `FlatCompact` controls).
  /// @return Default `IdeWorkbenchStyle` satisfying `huxerui::EnvironmentValue`.
  static IdeWorkbenchStyle Default();

  /// @brief Returns the curated Floating Islands studio style preset (`FloatingPill` tabs, `FloatingCard` rail, `10dp` rounded panels).
  /// @param dark `true` for Obsidian Studio Dark; `false` for Porcelain Studio Light.
  /// @return Configured `IdeWorkbenchStyle` with explicit Studio palette and Floating Islands geometry.
  static IdeWorkbenchStyle Studio(bool dark);

  /// @brief Returns the authentic Material 3 IDE chrome style (`MaterialIndicator` tabs, `MaterialPill` NavigationRail, `MaterialTonal` controls).
  /// @param dark `true` for Material 3 Dark tonal hierarchy; `false` for Material 3 Light tonal hierarchy.
  /// @return Configured `IdeWorkbenchStyle` tailored to `MaterialThemeDefinition` / `MaterialDarkThemeDefinition`.
  static IdeWorkbenchStyle Material(bool dark);

  /// @brief Returns the authentic Material 3 IDE chrome style derived from a custom Material `ThemeSpec` (e.g. Material Ocean / Palenight / Lighter).
  /// @param theme Custom Material `ThemeSpec` supplying surface tones and accents.
  /// @return Configured `IdeWorkbenchStyle` harmonized with `theme`.
  static IdeWorkbenchStyle Material(const ThemeSpec& theme);

  /// @brief Derives a harmonious `IdeWorkbenchPalette` from any arbitrary `huxerui::ThemeSpec`.
  /// @param theme Active ambient theme specification (Material, Huxer, or custom design system).
  /// @return Derived `IdeWorkbenchPalette` aligned with `theme.colors` and `theme.brightness`.
  static IdeWorkbenchPalette PaletteFromThemeSpec(const ThemeSpec& theme);

  bool operator==(const IdeWorkbenchStyle&) const = default;
};

/// @brief Metadata describing one selectable IDE color theme registered in `IdeThemeRegistry`.
struct IdeThemeDescriptor {
  /// Stable canonical identifier persisted in `appearance.theme` (for example `"studio.light"`, `"material.dark"`).
  std::string id;
  /// Human-readable display name shown in theme switchers, Settings, and Command Palette.
  std::string label;
  /// Optional visual family label used for grouping menus (for example `"Studio"`, `"Classic"`, `"Material"`).
  std::string family;
  /// Overall brightness polarity (`ThemeBrightness::Light` or `ThemeBrightness::Dark`).
  ThemeBrightness brightness = ThemeBrightness::Light;
  /// Optional companion theme ID of opposite brightness targeted by `IdeThemeRegistry::ToggleBrightness()`.
  std::string paired_theme_id;
  /// Recommended syntax highlighting preset (`"geist"`, `"github"`, `"everforest"`) when `editor.syntaxTheme` is `"auto"`.
  std::string default_syntax_theme;
  /// Optional concise description of the theme's visual character.
  std::string description;
  /// Owning plugin identifier (`""` for host/built-in themes).
  std::string plugin_id;

  bool operator==(const IdeThemeDescriptor&) const = default;
};

/// @brief Factory callback constructing a complete `huxerui::ThemeDefinition` for a registered IDE theme.
using IdeThemeBuilder = std::function<ThemeDefinition()>;

/// @brief Thread-safe, reactive registry of multi-design-system IDE themes.
///
/// Host applications and plugins register arbitrary named themes here—mixing Floating Islands,
/// classic flush layouts, Material 3, Huxer, or bespoke brand themes freely. Workbench controls
/// (title bar theme picker, Settings `appearance.theme`, Command Palette theme actions) adapt
/// automatically to the registered set and hide switcher chrome when fewer than two themes exist.
class IdeThemeRegistry final {
public:
  /// @brief Constructs an empty theme registry.
  IdeThemeRegistry();
  IdeThemeRegistry(const IdeThemeRegistry&) = delete;
  IdeThemeRegistry& operator=(const IdeThemeRegistry&) = delete;
  ~IdeThemeRegistry();

  /// @brief Registers or replaces a selectable theme (`descriptor.id` must be non-empty and `builder` callable).
  ///
  /// Automatically activates this theme if no registered theme is active yet or if `descriptor.id`
  /// matches a previously set preferred ID.
  ///
  /// @param descriptor Theme metadata including stable `id`, display `label`, and `brightness`.
  /// @param builder Factory returning the complete `huxerui::ThemeDefinition` when active.
  void RegisterTheme(IdeThemeDescriptor descriptor, IdeThemeBuilder builder);

  /// @brief Removes a registered theme by identifier; falls back cleanly if the active theme was removed.
  /// @param id Canonical theme identifier.
  /// @return `true` if a theme with `id` existed and was removed.
  bool UnregisterTheme(std::string_view id);

  /// @brief Removes every theme contributed by `plugin_id` (invoked on plugin unload).
  /// @param plugin_id Non-empty plugin identifier matching `IdeThemeDescriptor::plugin_id`.
  /// @return Number of themes removed.
  std::size_t UnregisterPlugin(std::string_view plugin_id);

  /// @brief Returns all registered themes in stable registration order.
  /// @return Snapshot vector of `IdeThemeDescriptor`s.
  std::vector<IdeThemeDescriptor> AllThemes() const;

  /// @brief Looks up a registered theme descriptor by identifier.
  /// @param id Canonical theme identifier.
  /// @return Copy of the matching descriptor, or `std::nullopt` if unregistered.
  std::optional<IdeThemeDescriptor> FindTheme(std::string_view id) const;

  /// @brief Returns the currently active theme identifier (empty when no themes are registered and no preference is pending).
  /// @return Active theme identifier.
  std::string ActiveThemeId() const;

  /// @brief Returns the currently active theme descriptor, or `std::nullopt` when no registered theme matches.
  /// @return Active `IdeThemeDescriptor`, or `std::nullopt`.
  std::optional<IdeThemeDescriptor> ActiveTheme() const;

  /// @brief Switches the active theme to `id` when registered.
  /// @param id Canonical theme identifier.
  /// @return `true` if `id` is registered (whether newly activated or already active); `false` if unknown.
  bool SetActiveTheme(std::string_view id);

  /// @brief Records a preferred theme ID that activates immediately if registered, or once registered later.
  /// @param id Preferred canonical theme identifier.
  void SetPreferredThemeId(std::string_view id);

  /// @brief Switches to the active theme's opposite-brightness pair (`paired_theme_id`, or first opposite-brightness theme).
  /// @return `true` if the active theme changed to a different theme.
  bool ToggleBrightness();

  /// @brief Reactive helper for composable roots (`App()`): observes active theme and builds its `ThemeDefinition`.
  ///
  /// Must be called during active composition. Returns `std::nullopt` when the registry is empty,
  /// allowing host apps to fall back cleanly to their own static `huxerui::Theme(...)`.
  ///
  /// @return Active `huxerui::ThemeDefinition`, or `std::nullopt` when no themes are registered.
  std::optional<ThemeDefinition> BuildActiveThemeDefinition() const;

  /// @brief Non-reactive helper constructing the `ThemeDefinition` for `id` (safe outside composition).
  /// @param id Canonical theme identifier.
  /// @return Built `huxerui::ThemeDefinition`, or `std::nullopt` if `id` is unregistered.
  std::optional<ThemeDefinition> BuildThemeDefinition(std::string_view id) const;

  /// @brief Observable active theme identifier for composable UI scopes.
  State<std::string> ObservableActiveThemeId() const;

  /// @brief Observable revision counter incremented whenever themes are registered or unregistered.
  State<std::uint64_t> ObservableRevision() const;

  /// @brief Subscribes a listener invoked whenever themes are registered/unregistered or the active theme changes.
  /// @param listener Zero-argument callback invoked outside internal locks.
  /// @return Move-only RAII `IdeSubscription` cancelling the registration on destruction or `Reset()`.
  IdeSubscription Subscribe(std::function<void()> listener);

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

/// @brief Optional convenience preset building the curated Floating Islands Studio `ThemeDefinition`.
///
/// Pairs `HuxerThemeDefinition(..., {.glass = false})` with dense IDE control metrics and
/// `IdeWorkbenchStyle::Studio(dark)`. Host applications using Material 3 or a bespoke design
/// system do **not** need to call this function—simply wrap `IdeWorkbench()` in your own
/// `huxerui::Theme(...)` or register custom builders in `runtime->Themes()`.
///
/// @param dark `true` for Obsidian Studio Dark; `false` for Porcelain Studio Light.
/// @return Complete `huxerui::ThemeDefinition` ready to pass to `huxerui::Theme(...)`.
ThemeDefinition BuildStudioThemeDefinition(bool dark);

} // namespace huxerui::ide
