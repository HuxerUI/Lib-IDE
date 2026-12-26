#pragma once
#ifndef HUXERUI_IDE_UI_CONTRACTS_H
#define HUXERUI_IDE_UI_CONTRACTS_H

/// @file
/// @brief `View`-returning UI plugin extension contracts (`DocumentViewProvider`, `ToolPanelProvider`).
///
/// Kept separate from `<huxerui/ide/contracts.h>` so `hpk gen` emits `HuxerUI::RemoteRender`
/// bindings exclusively for UI plugins while headless plugins remain completely free of UI
/// framework dependencies.
///
/// @see huxerui/ide/contracts.h
/// @see huxerui/ide/receivers.h
/// @see huxerui/ide/workbench.h

#include <memory>
#include <string_view>

#include <huxerui/ide/detail/contract_macros.h>
#include <huxerui/ide/receivers.h>
#include <huxerui/ide/types.h>
#include <huxerui/view.h>

namespace huxerui::ide::sdk {

/// @brief Provides a custom visual representation for matching document URIs or extensions.
///
/// Examples include live Markdown split preview, side-by-side Diff, diagram/PDF viewers, and
/// HuxerUI `RemoteRender` interactive previews. `BuildDocumentView()` is invoked lazily only
/// when a matching tab is actively displayed.
class IDE_REMOTE_CONTRACT("huxerui.ide.document-view-provider", 1) DocumentViewProvider {
public:
  virtual ~DocumentViewProvider() = default;

  /// @brief Builds a HuxerUI `View` rendering the document identified by `uri`.
  /// @param uri Canonical `VirtualFile` URI of the document being displayed.
  /// @param bridge Mount-scoped callback bridge into the IDE host; revoked automatically on unmount.
  /// @return Declarative `View` mounted inside the center editor or split preview pane.
  virtual View BuildDocumentView(std::string_view uri, std::shared_ptr<WorkbenchBridge> bridge) = 0;
};

/// @brief Provides a dockable tool panel supporting Left, Right, Bottom, or Float workbench zones.
///
/// `BuildPanelView()` is invoked lazily only when the panel is both selected and visible in its
/// docking zone (or inside a mobile drawer/bottom sheet), keeping collapsed panels at zero cost.
class IDE_REMOTE_CONTRACT("huxerui.ide.tool-panel-provider", 1) ToolPanelProvider {
public:
  virtual ~ToolPanelProvider() = default;

  /// @brief Builds the HuxerUI `View` for a registered tool panel.
  /// @param panel_id Stable panel identifier matching `PanelDescriptor::id`.
  /// @param bridge Mount-scoped callback bridge into the IDE host; revoked automatically on unmount.
  /// @return Declarative `View` mounted inside the panel container.
  virtual View BuildPanelView(std::string_view panel_id, std::shared_ptr<WorkbenchBridge> bridge) = 0;
};

/// @brief Extension point identifier for registering `DocumentViewProvider` contributions.
inline constexpr ExtensionPoint<DocumentViewProvider> DocumentViewProviders{"huxerui.ide.document-view-providers"};

/// @brief Extension point identifier for registering `ToolPanelProvider` contributions.
inline constexpr ExtensionPoint<ToolPanelProvider> ToolPanelProviders{"huxerui.ide.tool-panel-providers"};

} // namespace huxerui::ide::sdk

#endif // HUXERUI_IDE_UI_CONTRACTS_H
