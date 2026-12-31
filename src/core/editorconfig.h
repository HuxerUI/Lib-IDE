#pragma once

/// @file
/// @brief Zero-dependency `.editorconfig` parser and hierarchical resolver for per-file editor formatting.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include <huxerui/ide/document.h>

namespace huxerui::ide::detail {

/// Effective per-file formatting overrides resolved from one or more `.editorconfig` files.
struct EditorConfigProperties final {
  std::optional<bool> insert_spaces;
  std::optional<std::int64_t> tab_size;
  std::optional<LineEnding> line_ending;
  std::optional<bool> trim_trailing_whitespace;
  std::optional<bool> insert_final_newline;

  bool Empty() const noexcept {
    return !insert_spaces.has_value() && !tab_size.has_value() && !line_ending.has_value() &&
           !trim_trailing_whitespace.has_value() && !insert_final_newline.has_value();
  }

  bool operator==(const EditorConfigProperties&) const = default;
};

/// Matches an EditorConfig section glob pattern (`*`, `**`, `?`, `[abc]`, `[!abc]`, `{a,b}`, `{1..5}`)
/// against a POSIX relative path from the directory containing `.editorconfig`.
bool MatchEditorConfigGlob(std::string_view pattern, std::string_view relative_path);

/// Parses a single `.editorconfig` document and overlays any sections matching `relative_path`
/// onto `out_props`. Returns `true` when the preamble declares `root = true`.
bool ApplyEditorConfigText(std::string_view config_text, std::string_view relative_path,
    EditorConfigProperties& out_props);

/// Resolves hierarchical `.editorconfig` properties for a local filesystem file path, walking upward
/// from the file's directory through `stop_directory` (or filesystem root when empty) until `root = true`.
EditorConfigProperties ResolveEditorConfigForLocalPath(std::string_view local_file_path,
    std::string_view stop_directory = {});

} // namespace huxerui::ide::detail
