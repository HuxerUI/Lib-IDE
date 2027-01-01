#pragma once

/// @file
/// @brief Internal UI component declarations for panel docking hosts, built-in editors, views, panels, and chrome.

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <huxerui/ide/app.h>
#include <huxerui/presentation.h>
#include <huxerui/view.h>

#if defined(HUXERUI_IDE_HAS_MARKDOWN)
#include <huxerui/markdown.h>
#endif

namespace huxerui::ide::ui {

// Panel Docking Host Helpers

/// Returns panels effectively assigned to zone (accounting for user zone overrides).
std::vector<PanelRegistration> PanelsForEffectiveZone(const std::shared_ptr<IdeRuntime>& runtime, PanelZone zone);

/// Lazily mounts the active panel's View only when is_visible is true and panel_id is non-empty.
/// When collapsed, returns an empty View without invoking the panel's factory.
View LazyPanelSlot(std::shared_ptr<IdeRuntime> runtime, std::string panel_id, bool is_visible);

/// Renders the thin activity icon rail for Left or Right docking zones.
/// Returns an empty View (0 px) when no panels are registered in that zone.
View ZoneActivityRail(std::shared_ptr<IdeRuntime> runtime, PanelZone zone);

/// Renders a docked panel host container (header, tab switcher, close button, lazy content) for zone.
/// Returns an empty View (0 px) when the zone is hidden or has no registered panels.
View DockedPanelContainer(std::shared_ptr<IdeRuntime> runtime, PanelZone zone);

/// Renders the drawer body for Compact/Medium viewports displaying all side panels.
View MobileDrawerContent(std::shared_ptr<IdeRuntime> runtime);

// Refined Micro-Icon Controls

/// Descriptor for one icon option inside `IdeIconSegmentGroup`.
struct IconSegmentOption {
  std::string icon_id;
  std::string tooltip;
  std::string key;
};

/// Typed drag-and-drop payload carried when dragging files or folders from the Explorer tree.
struct ExplorerDragPayload {
  std::string uri;
  std::string name;
  bool is_directory = false;
};

/// Sleek 24x22dp rounded icon toggle button (used for Align, Collapse, Case/Word/Regex, Tree/List).
View IdeIconToggle(std::string icon_id, bool active, std::string tooltip, std::function<void()> on_click,
    float icon_size_dp = 14.0F);

/// Compact recessed pill segment group of pure icon toggles (replaces wide text SegmentedButtons).
View IdeIconSegmentGroup(std::vector<IconSegmentOption> options, std::size_t active_index,
    std::function<void(std::size_t)> on_select, float icon_size_dp = 14.0F);

// Editor, Platform Chrome, and Built-in M1 Modules

/// Renders a code editor surface for `uri` (`HuxerUI::CodeEditor` + SweetLine when enabled,
/// falling back to a plain multiline TextField otherwise). When mounted inside a multi-group split
/// layout, `tab_id` and `is_active_group` scope hooks, focus activation, and the floating Find bar.
View IdeCodeEditorSurface(std::shared_ptr<IdeRuntime> runtime, std::string uri, std::string tab_id = {},
    bool is_active_group = true);

/// Renders the desktop window MenuBar bound to CommandRegistry.
View DesktopMenuBar(std::shared_ptr<IdeRuntime> runtime);

/// Mounts window lifecycle hooks (dirty close guard, window-inactive auto-save) and interactive dialog presenters.
View WorkbenchLifecycleHost(std::shared_ptr<IdeRuntime> runtime);

/// Shows the adaptive Run / Debug Configurations modal dialog positioned on `initial_config_id` (or active config).
void ShowRunConfigurationsDialog(const DialogHandle& dialog, std::shared_ptr<IdeRuntime> runtime,
    std::string initial_config_id = {});

/// Shows the plugin-extensible New Project Wizard modal dialog.
void ShowNewProjectDialog(const DialogHandle& dialog, std::shared_ptr<IdeRuntime> runtime);

/// Renders the Compact mobile keyboard symbol accessory bar (`AvoidKeyboard` + `PreventFocusChange`).
View MobileSymbolAccessoryBar(std::shared_ptr<IdeRuntime> runtime);

/// Registers built-in panels, document views, and feature menus according to `features`.
void RegisterBuiltinM1Modules(IdeRuntime& runtime, const IdeBuiltinFeatures& features);

/// Built-in panel and document view factories invoked by RegisterBuiltinM1Modules().
View ExplorerPanelView(std::shared_ptr<IdeRuntime> runtime);
View SearchPanelView(std::shared_ptr<IdeRuntime> runtime);
View GitPanelView(std::shared_ptr<IdeRuntime> runtime);
View TerminalPanelView(std::shared_ptr<IdeRuntime> runtime);
View BuildPanelView(std::shared_ptr<IdeRuntime> runtime);
View DebugPanelView(std::shared_ptr<IdeRuntime> runtime);
View ProblemsPanelView(std::shared_ptr<IdeRuntime> runtime);
View OutlinePanelView(std::shared_ptr<IdeRuntime> runtime);
View CallHierarchyPanelView(std::shared_ptr<IdeRuntime> runtime);
View TestingPanelView(std::shared_ptr<IdeRuntime> runtime);
View ExtensionsPanelView(std::shared_ptr<IdeRuntime> runtime);
View OutputPanelView(std::shared_ptr<IdeRuntime> runtime);
View MarkdownPreviewView(std::shared_ptr<IdeRuntime> runtime, std::string uri);
View DiffDocumentView(std::shared_ptr<IdeRuntime> runtime, std::string uri);
View SettingsDocumentView(std::shared_ptr<IdeRuntime> runtime, std::string uri);
View ExtensionDetailDocumentView(std::shared_ptr<IdeRuntime> runtime, std::string uri);

/// Reusable setting-row control shared between `SettingsDocumentView` and `ExtensionDetailDocumentView`.
View SettingDescriptorRowView(std::shared_ptr<SettingsRegistry> registry, SettingDescriptor desc,
    bool show_plugin_badge = true, SettingTarget target = SettingTarget::User);

/// Interactive keyboard shortcut table and live key recorder embedded inside Settings -> Keymap.
View KeymapSettingsSectionView(std::shared_ptr<IdeRuntime> runtime, std::string filter_query, bool modified_only);

#if defined(HUXERUI_IDE_HAS_MARKDOWN)
/// Builds a theme-harmonized MarkdownStyle layered on MarkdownStyle::FromTheme / CompactFromTheme.
markdown::MarkdownStyle BuildIdeMarkdownStyle(const ThemeSpec& theme, const IdeWorkbenchPalette& pal,
    bool compact_hover = false);

/// Builds MarkdownOptions with SweetLine syntax-highlighted code blocks, semantic admonitions,
/// and (for full preview) copyable code fences and local image rendering.
markdown::MarkdownOptions BuildIdeMarkdownOptions(std::shared_ptr<IdeRuntime> runtime, const ThemeSpec& theme,
    const IdeWorkbenchStyle& wb_style, const IdeWorkbenchPalette& pal, bool compact_hover = false,
    std::string base_uri = {}, std::string default_code_lang = {});
#endif

// Searchable Scrollable Picker Popovers

/// Footer action displayed at the bottom of `ShowGitBranchPickerPopup`.
struct PickerFooterAction {
  std::string icon_id;
  std::string label;
  std::function<void()> on_click;
};

/// Shows the anchored three-section Run Configuration popover (Targets/Tasks tabs,
/// threshold-gated search, height-capped scrollable VirtualList, and pinned Variant/Device/Sync footer).
void ShowRunConfigPickerPopup(const PopupHandle& popup, const ViewHandle& anchor, std::shared_ptr<IdeRuntime> runtime,
    AnchorPlacement placement = AnchorPlacement{AnchorSide::Below, AnchorAlignment::End});

/// Shows the anchored searchable, height-capped scrollable Git branch picker popover.
void ShowGitBranchPickerPopup(const PopupHandle& popup, const ViewHandle& anchor, std::shared_ptr<IdeRuntime> runtime,
    std::vector<GitBranchInfo> branches, AnchorPlacement placement, PickerFooterAction footer_action,
    std::function<void(const std::string&)> on_switched = {});

} // namespace huxerui::ide::ui
