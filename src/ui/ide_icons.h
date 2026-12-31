#pragma once

/// @file
/// @brief IDE iconography backed by compiled HuxerUI vector image resources (`resources/images/*.svg`)
///        and optically fine-stroked `HuxerUI::Icons` (Lucide) vector glyphs.

#include <algorithm>
#include <optional>
#include <string_view>

#include <huxerui/app.h>
#include <huxerui/resource.h>
#include <huxerui/vector.h>
#include <huxerui_ide_resources.h>

#if defined(HUXERUI_IDE_HAS_ICONS)
#include <huxerui/icons/core.h>
#include <huxerui/icons/lucide.h>
#endif

namespace huxerui::ide::ui {

/// Resolves a compiled vector `ImageResource` from an explicit or active HuxerUI `Resources` service.
inline std::optional<VectorAsset> ResolvePackagedVectorIcon(ImageResource resource,
    const Resources* explicit_resources = nullptr) {
  try {
    if (explicit_resources) {
      return explicit_resources->GetVectorImage(resource);
    }
    if (const auto resources = UseService<Resources>()) {
      return resources->GetVectorImage(resource);
    }
  } catch (...) {
  }
  return std::nullopt;
}

/// Resolves a crisp, optically fine-weighted vector icon by logical IDE icon identifier.
inline std::optional<VectorAsset> ResolveIdeIcon(std::string_view icon_id, float size_dp = 15.0F,
    const Resources* explicit_resources = nullptr) {
  namespace imgs = ::huxerui_ide::images;

  // Packaged AOT SVG resources under `resources/images/` for bespoke IDE chrome & layout glyphs.
  if (icon_id == "ide_default") return ResolvePackagedVectorIcon(imgs::ide_default, explicit_resources);
  if (icon_id == "panel_left") return ResolvePackagedVectorIcon(imgs::panel_left, explicit_resources);
  if (icon_id == "panel_left_active") return ResolvePackagedVectorIcon(imgs::panel_left_active, explicit_resources);
  if (icon_id == "panel_right") return ResolvePackagedVectorIcon(imgs::panel_right, explicit_resources);
  if (icon_id == "panel_right_active") return ResolvePackagedVectorIcon(imgs::panel_right_active, explicit_resources);
  if (icon_id == "panel_bottom") return ResolvePackagedVectorIcon(imgs::panel_bottom, explicit_resources);
  if (icon_id == "panel_bottom_active") return ResolvePackagedVectorIcon(imgs::panel_bottom_active, explicit_resources);
  if (icon_id == "view_split") return ResolvePackagedVectorIcon(imgs::view_split, explicit_resources);
  if (icon_id == "diff_side_by_side") return ResolvePackagedVectorIcon(imgs::diff_side_by_side, explicit_resources);
  if (icon_id == "diff_unified") return ResolvePackagedVectorIcon(imgs::diff_unified, explicit_resources);
  if (icon_id == "diff_align") return ResolvePackagedVectorIcon(imgs::diff_align, explicit_resources);
  if (icon_id == "debug_step_over") return ResolvePackagedVectorIcon(imgs::debug_step_over, explicit_resources);
  if (icon_id == "debug_step_into") return ResolvePackagedVectorIcon(imgs::debug_step_into, explicit_resources);
  if (icon_id == "debug_step_out") return ResolvePackagedVectorIcon(imgs::debug_step_out, explicit_resources);
  if (icon_id == "extensions" || icon_id == "puzzle") return ResolvePackagedVectorIcon(imgs::extensions, explicit_resources);

#if defined(HUXERUI_IDE_HAS_ICONS)
  namespace ic = huxerui::icons;
  // Optical stroke weighting matched to Linear / Zed / SF Symbols Regular feel (never chunky at small sizes).
  const float optical_stroke = size_dp <= 12.5F ? 1.15F : (size_dp <= 16.0F ? 1.25F : 1.38F);
  const ic::VectorOptions opts{
      .intrinsic_size = size_dp,
      .stroke_width = optical_stroke,
      .absolute_stroke_width = true,
  };
  if (icon_id == "explorer" || icon_id == "files") return ic::ToVectorAsset(ic::files, opts);
  if (icon_id == "folder_tree") return ic::ToVectorAsset(ic::folder_tree, opts);
  if (icon_id == "search") return ic::ToVectorAsset(ic::search, opts);
  if (icon_id == "git" || icon_id == "git_branch") return ic::ToVectorAsset(ic::git_branch, opts);
  if (icon_id == "git_commit") return ic::ToVectorAsset(ic::git_commit_vertical, opts);
  if (icon_id == "git_merge") return ic::ToVectorAsset(ic::git_merge, opts);
  if (icon_id == "terminal") return ic::ToVectorAsset(ic::square_terminal, opts);
  if (icon_id == "output") return ic::ToVectorAsset(ic::scroll_text, opts);
  if (icon_id == "folder") return ic::ToVectorAsset(ic::folder_closed, opts);
  if (icon_id == "folder_open") return ic::ToVectorAsset(ic::folder_open, opts);
  if (icon_id == "folder_plus") return ic::ToVectorAsset(ic::folder_plus, opts);
  if (icon_id == "file") return ic::ToVectorAsset(ic::file, opts);
  if (icon_id == "file_code") return ic::ToVectorAsset(ic::file_code, opts);
  if (icon_id == "file_braces") return ic::ToVectorAsset(ic::file_braces, opts);
  if (icon_id == "file_terminal") return ic::ToVectorAsset(ic::file_terminal, opts);
  if (icon_id == "file_text") return ic::ToVectorAsset(ic::file_text, opts);
  if (icon_id == "file_plus") return ic::ToVectorAsset(ic::file_plus, opts);
  if (icon_id == "file_diff") return ic::ToVectorAsset(ic::file_diff, opts);
  if (icon_id == "plus") return ic::ToVectorAsset(ic::plus, opts);
  if (icon_id == "minus") return ic::ToVectorAsset(ic::minus, opts);
  if (icon_id == "close") return ic::ToVectorAsset(ic::x, opts);
  if (icon_id == "circle_x") return ic::ToVectorAsset(ic::circle_x, opts);
  if (icon_id == "refresh") return ic::ToVectorAsset(ic::refresh_cw, opts);
  if (icon_id == "rotate_ccw" || icon_id == "discard") return ic::ToVectorAsset(ic::rotate_ccw, opts);
  if (icon_id == "save") return ic::ToVectorAsset(ic::save, opts);
  if (icon_id == "sun") return ic::ToVectorAsset(ic::sun, opts);
  if (icon_id == "moon") return ic::ToVectorAsset(ic::moon, opts);
  if (icon_id == "palette") return ic::ToVectorAsset(ic::palette, opts);
  if (icon_id == "command") return ic::ToVectorAsset(ic::command, opts);
  if (icon_id == "menu") return ic::ToVectorAsset(ic::menu, opts);
  if (icon_id == "ellipsis") return ic::ToVectorAsset(ic::ellipsis, opts);
  if (icon_id == "columns") return ic::ToVectorAsset(ic::columns_2, opts);
  if (icon_id == "rows") return ic::ToVectorAsset(ic::rows_2, opts);
  if (icon_id == "diff") return ic::ToVectorAsset(ic::git_compare, opts);
  if (icon_id == "eye" || icon_id == "view_preview") return ic::ToVectorAsset(ic::book_open, opts);
  if (icon_id == "code" || icon_id == "view_source") return ic::ToVectorAsset(ic::code_xml, opts);
  if (icon_id == "chevron_up") return ic::ToVectorAsset(ic::chevron_up, opts);
  if (icon_id == "chevron_down") return ic::ToVectorAsset(ic::chevron_down, opts);
  if (icon_id == "chevron_right") return ic::ToVectorAsset(ic::chevron_right, opts);
  if (icon_id == "chevron_left") return ic::ToVectorAsset(ic::chevron_left, opts);
  if (icon_id == "arrow_up") return ic::ToVectorAsset(ic::arrow_up, opts);
  if (icon_id == "arrow_down") return ic::ToVectorAsset(ic::arrow_down, opts);
  if (icon_id == "arrow_left") return ic::ToVectorAsset(ic::arrow_left, opts);
  if (icon_id == "arrow_right") return ic::ToVectorAsset(ic::arrow_right, opts);
  if (icon_id == "cloud_upload") return ic::ToVectorAsset(ic::cloud_upload, opts);
  if (icon_id == "cloud_download") return ic::ToVectorAsset(ic::cloud_download, opts);
  if (icon_id == "download") return ic::ToVectorAsset(ic::download, opts);
  if (icon_id == "upload") return ic::ToVectorAsset(ic::upload, opts);
  if (icon_id == "lock") return ic::ToVectorAsset(ic::lock, opts);
  if (icon_id == "skip_forward") return ic::ToVectorAsset(ic::skip_forward, opts);
  if (icon_id == "collapse_all") return ic::ToVectorAsset(ic::chevrons_down_up, opts);
  if (icon_id == "expand_all") return ic::ToVectorAsset(ic::chevrons_up_down, opts);
  if (icon_id == "settings") return ic::ToVectorAsset(ic::settings, opts);
  if (icon_id == "sliders") return ic::ToVectorAsset(ic::sliders_horizontal, opts);
  if (icon_id == "pin") return ic::ToVectorAsset(ic::pin, opts);
  if (icon_id == "pin_off") return ic::ToVectorAsset(ic::pin_off, opts);
  if (icon_id == "copy") return ic::ToVectorAsset(ic::copy, opts);
  if (icon_id == "scissors" || icon_id == "cut") return ic::ToVectorAsset(ic::scissors, opts);
  if (icon_id == "clipboard" || icon_id == "paste") return ic::ToVectorAsset(ic::clipboard, opts);
  if (icon_id == "trash" || icon_id == "delete") return ic::ToVectorAsset(ic::trash, opts);
  if (icon_id == "pencil" || icon_id == "rename") return ic::ToVectorAsset(ic::pencil, opts);
  if (icon_id == "undo") return ic::ToVectorAsset(ic::undo_2, opts);
  if (icon_id == "redo") return ic::ToVectorAsset(ic::redo_2, opts);
  if (icon_id == "wrap") return ic::ToVectorAsset(ic::text_wrap, opts);
  if (icon_id == "replace") return ic::ToVectorAsset(ic::replace, opts);
  if (icon_id == "replace_all") return ic::ToVectorAsset(ic::replace_all, opts);
  if (icon_id == "filter") return ic::ToVectorAsset(ic::list_filter, opts);
  if (icon_id == "funnel") return ic::ToVectorAsset(ic::funnel, opts);
  if (icon_id == "check") return ic::ToVectorAsset(ic::check, opts);
  if (icon_id == "check_all") return ic::ToVectorAsset(ic::check_check, opts);
  if (icon_id == "clock" || icon_id == "history") return ic::ToVectorAsset(ic::clock, opts);
  if (icon_id == "maximize") return ic::ToVectorAsset(ic::maximize_2, opts);
  if (icon_id == "minimize") return ic::ToVectorAsset(ic::minimize_2, opts);
  if (icon_id == "external_link") return ic::ToVectorAsset(ic::external_link, opts);
  if (icon_id == "eraser") return ic::ToVectorAsset(ic::eraser, opts);
  if (icon_id == "tree_view") return ic::ToVectorAsset(ic::list_tree, opts);
  if (icon_id == "call_hierarchy") return ic::ToVectorAsset(ic::network, opts);
  if (icon_id == "call_incoming") return ic::ToVectorAsset(ic::arrow_down_left, opts);
  if (icon_id == "call_outgoing") return ic::ToVectorAsset(ic::arrow_up_right, opts);
  if (icon_id == "list_view") return ic::ToVectorAsset(ic::list, opts);
  if (icon_id == "case_sensitive") return ic::ToVectorAsset(ic::case_sensitive, opts);
  if (icon_id == "whole_word") return ic::ToVectorAsset(ic::whole_word, opts);
  if (icon_id == "regex") return ic::ToVectorAsset(ic::regex, opts);
  if (icon_id == "stash_save") return ic::ToVectorAsset(ic::archive_arrow_down, opts);
  if (icon_id == "stash_pop") return ic::ToVectorAsset(ic::archive_arrow_up, opts);
  if (icon_id == "zoom_in") return ic::ToVectorAsset(ic::zoom_in, opts);
  if (icon_id == "zoom_out") return ic::ToVectorAsset(ic::zoom_out, opts);
  if (icon_id == "whitespace") return ic::ToVectorAsset(ic::pilcrow, opts);
  if (icon_id == "sparkles") return ic::ToVectorAsset(ic::sparkles, opts);
  if (icon_id == "play" || icon_id == "run") return ic::ToVectorAsset(ic::play, opts);
  if (icon_id == "pause" || icon_id == "debug_pause") return ic::ToVectorAsset(ic::pause, opts);
  if (icon_id == "bug" || icon_id == "debug") return ic::ToVectorAsset(ic::bug, opts);
  if (icon_id == "testing" || icon_id == "flask") return ic::ToVectorAsset(ic::flask_conical, opts);
  if (icon_id == "debug_play") return ic::ToVectorAsset(ic::bug_play, opts);
  if (icon_id == "stop") return ic::ToVectorAsset(ic::square, opts);
  if (icon_id == "build" || icon_id == "hammer") return ic::ToVectorAsset(ic::hammer, opts);
  if (icon_id == "wrench") return ic::ToVectorAsset(ic::wrench, opts);
  if (icon_id == "layers" || icon_id == "project") return ic::ToVectorAsset(ic::layers, opts);
  if (icon_id == "package") return ic::ToVectorAsset(ic::package, opts);
  if (icon_id == "blocks") return ic::ToVectorAsset(ic::blocks, opts);
  if (icon_id == "plug") return ic::ToVectorAsset(ic::plug, opts);
  if (icon_id == "cpu") return ic::ToVectorAsset(ic::cpu, opts);
  if (icon_id == "smartphone") return ic::ToVectorAsset(ic::smartphone, opts);
  if (icon_id == "monitor") return ic::ToVectorAsset(ic::monitor, opts);
  if (icon_id == "laptop") return ic::ToVectorAsset(ic::laptop, opts);
  if (icon_id == "globe") return ic::ToVectorAsset(ic::globe, opts);
  if (icon_id == "circle_check") return ic::ToVectorAsset(ic::circle_check, opts);
  if (icon_id == "warning") return ic::ToVectorAsset(ic::triangle_exclamation_point, opts);
  if (icon_id == "info") return ic::ToVectorAsset(ic::info, opts);
  if (icon_id == "keyboard") return ic::ToVectorAsset(ic::keyboard, opts);
  return std::nullopt;
#else
  (void)icon_id;
  (void)size_dp;
  return std::nullopt;
#endif
}

/// Resolves a semantically categorized file or folder icon by filename and expansion state.
inline std::optional<VectorAsset> ResolveFileIcon(std::string_view filename, bool is_directory, bool expanded,
    float size_dp = 14.0F) {
  if (is_directory) {
    return ResolveIdeIcon(expanded ? "folder_open" : "folder", size_dp);
  }
  if (filename == "CMakeLists.txt" || filename == "Makefile" || filename == "Dockerfile") {
    return ResolveIdeIcon("file_terminal", size_dp);
  }
  const std::size_t dot = filename.find_last_of('.');
  if (dot != std::string_view::npos && dot + 1 < filename.size()) {
    const std::string_view ext = filename.substr(dot + 1);
    if (ext == "json" || ext == "jsonc" || ext == "yaml" || ext == "yml" || ext == "toml" || ext == "xml") {
      return ResolveIdeIcon("file_braces", size_dp);
    }
    if (ext == "sh" || ext == "zsh" || ext == "bash" || ext == "cmake" || ext == "bat" || ext == "ps1") {
      return ResolveIdeIcon("file_terminal", size_dp);
    }
    if (ext == "cpp" || ext == "cc" || ext == "cxx" || ext == "cppm" || ext == "ixx" || ext == "mcpp" || ext == "c" ||
        ext == "h" || ext == "hpp" || ext == "hh" || ext == "mm" || ext == "m" || ext == "rs" || ext == "go" ||
        ext == "py" || ext == "ts" || ext == "tsx" || ext == "js" || ext == "jsx" || ext == "kt" || ext == "kts" ||
        ext == "java" || ext == "swift" || ext == "html" || ext == "css" || ext == "sql" || ext == "dart") {
      return ResolveIdeIcon("file_code", size_dp);
    }
    if (ext == "md" || ext == "markdown" || ext == "mdx" || ext == "txt" || ext == "rst") {
      return ResolveIdeIcon("file_text", size_dp);
    }
    if (ext == "diff" || ext == "patch") {
      return ResolveIdeIcon("file_diff", size_dp);
    }
  }
  return ResolveIdeIcon("file", size_dp);
}

} // namespace huxerui::ide::ui
