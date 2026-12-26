#pragma once

/// @file
/// @brief Debug gutter icons resolved from packaged HuxerUI raster image resources (`resources/images/debug_*.png`).

#include <optional>
#include <string_view>

#include <huxerui/app.h>
#include <huxerui/resource.h>
#include <huxerui_ide_resources.h>

namespace huxerui::ide::ui {

/// Resolves a packaged gutter marker `ImageAsset` for CodeEditor's `EditorIconProvider`.
inline std::optional<ImageAsset> ResolveDebugGutterImageAsset(std::string_view icon_id) {
  namespace imgs = ::huxerui_ide::images;
  std::optional<ImageResource> res;
  if (icon_id == "debug.bp.verified") res = imgs::debug_bp_verified;
  else if (icon_id == "debug.bp.unverified") res = imgs::debug_bp_unverified;
  else if (icon_id == "debug.bp.disabled") res = imgs::debug_bp_disabled;
  else if (icon_id == "debug.bp.conditional") res = imgs::debug_bp_conditional;
  else if (icon_id == "debug.bp.logpoint") res = imgs::debug_bp_logpoint;
  else if (icon_id == "debug.pc") res = imgs::debug_pc;
  else if (icon_id == "debug.pc.bp") res = imgs::debug_pc_bp;
  if (!res) {
    return std::nullopt;
  }
  try {
    if (const auto resources = UseService<Resources>()) {
      return resources->GetImage(*res);
    }
  } catch (...) {
  }
  return std::nullopt;
}

} // namespace huxerui::ide::ui
