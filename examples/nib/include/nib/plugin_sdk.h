#pragma once

/// @file
/// @brief Nib-branded extension point constants for Nib plugins (`nib.*`).
///
/// Includes only the public `<huxerui/ide/extension_points.h>` header so both headless
/// plugins and UI plugins can share one header without pulling `<huxerui/view.h>` into
/// headless plugin targets.

#include <huxerui/ide/extension_points.h>

namespace nib::sdk {

using Points = huxerui::ide::sdk::ExtensionPointsFor<"nib">;

inline constexpr auto ProjectSystems = Points::ProjectSystems;
inline constexpr auto LanguageProviders = Points::LanguageProviders;
inline constexpr auto LspServerProviders = Points::LspServerProviders;
inline constexpr auto DebugProviders = Points::DebugProviders;
inline constexpr auto TestProviders = Points::TestProviders;
inline constexpr auto ProjectTemplateProviders = Points::ProjectTemplateProviders;
inline constexpr auto DocumentViewProviders = Points::DocumentViewProviders;
inline constexpr auto ToolPanelProviders = Points::ToolPanelProviders;

} // namespace nib::sdk
