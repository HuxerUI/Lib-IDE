#include "core/editorconfig.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace huxerui::ide::detail {
namespace {

std::string_view TrimView(std::string_view sv) noexcept {
  while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
    sv.remove_suffix(1);
  }
  return sv;
}

std::string LowerAscii(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (unsigned char ch : sv) {
    out.push_back(static_cast<char>(std::tolower(ch)));
  }
  return out;
}

bool MatchExpandedGlob(std::string_view pat, std::size_t pi, std::string_view text, std::size_t ti) {
  while (pi < pat.size()) {
    const char c = pat[pi];
    if (c == '\\' && pi + 1 < pat.size()) {
      if (ti >= text.size() || text[ti] != pat[pi + 1]) {
        return false;
      }
      pi += 2;
      ++ti;
      continue;
    }
    if (c == '*') {
      if (pi + 1 < pat.size() && pat[pi + 1] == '*') {
        // Collapse consecutive '*' beyond '**'.
        while (pi + 1 < pat.size() && pat[pi + 1] == '*') {
          ++pi;
        }
        ++pi;
        if (pi == pat.size()) {
          return true;
        }
        // Handle `**/` matching zero or more path segments cleanly.
        if (pat[pi] == '/') {
          if (MatchExpandedGlob(pat, pi + 1, text, ti)) {
            return true;
          }
        }
        for (std::size_t k = ti; k <= text.size(); ++k) {
          if (MatchExpandedGlob(pat, pi, text, k)) {
            return true;
          }
        }
        return false;
      }
      ++pi;
      // Single `*` matches zero or more non-'/' characters.
      for (std::size_t k = ti; k <= text.size(); ++k) {
        if (k > ti && text[k - 1] == '/') {
          break;
        }
        if (MatchExpandedGlob(pat, pi, text, k)) {
          return true;
        }
      }
      return false;
    }
    if (c == '?') {
      if (ti >= text.size() || text[ti] == '/') {
        return false;
      }
      ++pi;
      ++ti;
      continue;
    }
    if (c == '[') {
      if (ti >= text.size() || text[ti] == '/') {
        return false;
      }
      std::size_t close = pi + 1;
      bool negate = false;
      if (close < pat.size() && pat[close] == '!') {
        negate = true;
        ++close;
      }
      bool matched = false;
      bool found_close = false;
      const char tc = text[ti];
      while (close < pat.size()) {
        if (pat[close] == ']' && close > pi + (negate ? 2U : 1U)) {
          found_close = true;
          break;
        }
        char lo = pat[close];
        if (lo == '\\' && close + 1 < pat.size()) {
          lo = pat[++close];
        }
        if (close + 2 < pat.size() && pat[close + 1] == '-' && pat[close + 2] != ']') {
          char hi = pat[close + 2];
          close += 3;
          if (tc >= lo && tc <= hi) {
            matched = true;
          }
        } else {
          if (tc == lo) {
            matched = true;
          }
          ++close;
        }
      }
      if (!found_close) {
        if (tc != '[') {
          return false;
        }
        ++pi;
        ++ti;
        continue;
      }
      if (negate ? matched : !matched) {
        return false;
      }
      pi = close + 1;
      ++ti;
      continue;
    }
    if (ti >= text.size() || text[ti] != c) {
      return false;
    }
    ++pi;
    ++ti;
  }
  return ti == text.size();
}

std::optional<std::pair<std::int64_t, std::int64_t>> ParseNumericRange(std::string_view inside) {
  const std::size_t dots = inside.find("..");
  if (dots == std::string_view::npos || dots == 0 || dots + 2 >= inside.size()) {
    return std::nullopt;
  }
  auto parse_int = [](std::string_view s) -> std::optional<std::int64_t> {
    if (s.empty()) return std::nullopt;
    std::size_t i = (s[0] == '-' || s[0] == '+') ? 1U : 0U;
    if (i >= s.size()) return std::nullopt;
    for (; i < s.size(); ++i) {
      if (!std::isdigit(static_cast<unsigned char>(s[i]))) {
        return std::nullopt;
      }
    }
    char* end = nullptr;
    const std::string buf(s);
    const long long val = std::strtoll(buf.c_str(), &end, 10);
    if (end != buf.c_str() + buf.size()) return std::nullopt;
    return static_cast<std::int64_t>(val);
  };
  const auto a = parse_int(inside.substr(0, dots));
  const auto b = parse_int(inside.substr(dots + 2));
  if (!a || !b) {
    return std::nullopt;
  }
  return std::pair<std::int64_t, std::int64_t>{*a, *b};
}

void ExpandBraces(std::string_view pat, std::vector<std::string>& out, std::size_t max_expansions = 128) {
  if (out.size() >= max_expansions) {
    return;
  }
  // Find the first unescaped `{` with a matching `}` containing either `,` or `..`.
  std::size_t open = std::string_view::npos;
  std::size_t close = std::string_view::npos;
  int depth = 0;
  std::vector<std::size_t> commas;
  for (std::size_t i = 0; i < pat.size(); ++i) {
    if (pat[i] == '\\' && i + 1 < pat.size()) {
      ++i;
      continue;
    }
    if (pat[i] == '{') {
      if (depth == 0) {
        open = i;
        commas.clear();
      }
      ++depth;
    } else if (pat[i] == ',' && depth == 1) {
      commas.push_back(i);
    } else if (pat[i] == '}' && depth > 0) {
      --depth;
      if (depth == 0 && open != std::string_view::npos) {
        close = i;
        const std::string_view inside = pat.substr(open + 1, close - open - 1);
        if (!commas.empty() || ParseNumericRange(inside).has_value()) {
          break;
        }
        // Single-item `{foo}` is literal in EditorConfig; keep searching after it.
        open = std::string_view::npos;
        close = std::string_view::npos;
      }
    }
  }

  if (open == std::string_view::npos || close == std::string_view::npos) {
    out.emplace_back(pat);
    return;
  }

  const std::string_view prefix = pat.substr(0, open);
  const std::string_view suffix = pat.substr(close + 1);
  if (!commas.empty()) {
    std::size_t start = open + 1;
    commas.push_back(close);
    for (const std::size_t sep : commas) {
      if (out.size() >= max_expansions) break;
      std::string combined;
      combined.reserve(prefix.size() + (sep - start) + suffix.size());
      combined.append(prefix);
      combined.append(pat.substr(start, sep - start));
      combined.append(suffix);
      ExpandBraces(combined, out, max_expansions);
      start = sep + 1;
    }
    return;
  }

  if (const auto range = ParseNumericRange(pat.substr(open + 1, close - open - 1))) {
    const std::int64_t lo = std::min(range->first, range->second);
    const std::int64_t hi = std::max(range->first, range->second);
    if (hi - lo <= 64) {
      for (std::int64_t v = lo; v <= hi && out.size() < max_expansions; ++v) {
        std::string combined;
        combined.append(prefix);
        combined.append(std::to_string(v));
        combined.append(suffix);
        ExpandBraces(combined, out, max_expansions);
      }
      return;
    }
  }
  out.emplace_back(pat);
}

std::string NormalizePosixPath(std::string_view raw) {
  std::string out(raw);
  std::replace(out.begin(), out.end(), '\\', '/');
  while (out.starts_with("./")) {
    out.erase(0, 2);
  }
  while (!out.empty() && out.front() == '/') {
    out.erase(0, 1);
  }
  return out;
}

std::optional<std::string> ReadSmallTextFile(const std::filesystem::path& path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    return std::nullopt;
  }
  const auto sz = std::filesystem::file_size(path, ec);
  if (ec || sz > 512 * 1024) {
    return std::nullopt;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return std::nullopt;
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

} // namespace

bool MatchEditorConfigGlob(std::string_view pattern, std::string_view relative_path) {
  if (pattern.empty()) {
    return false;
  }
  const std::string norm_path = NormalizePosixPath(relative_path);
  std::string norm_pat(pattern);
  const bool has_slash = norm_pat.find('/') != std::string::npos;
  if (has_slash) {
    if (norm_pat.front() == '/') {
      norm_pat.erase(0, 1);
    }
  } else {
    norm_pat = "**/" + norm_pat;
  }

  std::vector<std::string> expanded;
  ExpandBraces(norm_pat, expanded);
  for (const auto& candidate : expanded) {
    if (MatchExpandedGlob(candidate, 0, norm_path, 0)) {
      return true;
    }
  }
  return false;
}

bool ApplyEditorConfigText(std::string_view config_text, std::string_view relative_path,
    EditorConfigProperties& out_props) {
  // Strip UTF-8 BOM if present.
  if (config_text.size() >= 3 && static_cast<unsigned char>(config_text[0]) == 0xEF &&
      static_cast<unsigned char>(config_text[1]) == 0xBB &&
      static_cast<unsigned char>(config_text[2]) == 0xBF) {
    config_text.remove_prefix(3);
  }

  bool is_root = false;
  bool in_preamble = true;
  bool section_matches = false;

  std::optional<std::string> section_indent_size_raw;
  std::optional<std::int64_t> section_tab_width;

  auto flush_section = [&]() {
    if (section_matches && section_indent_size_raw) {
      if (*section_indent_size_raw == "tab") {
        if (section_tab_width) {
          out_props.tab_size = *section_tab_width;
        }
      } else if (*section_indent_size_raw == "unset") {
        out_props.tab_size.reset();
      } else {
        char* end = nullptr;
        const long long n = std::strtoll(section_indent_size_raw->c_str(), &end, 10);
        if (end == section_indent_size_raw->c_str() + section_indent_size_raw->size() && n >= 1 && n <= 16) {
          out_props.tab_size = static_cast<std::int64_t>(n);
        }
      }
    } else if (section_matches && section_tab_width && !section_indent_size_raw) {
      out_props.tab_size = *section_tab_width;
    }
    section_indent_size_raw.reset();
    section_tab_width.reset();
  };

  std::size_t pos = 0;
  while (pos < config_text.size()) {
    const std::size_t nl = config_text.find('\n', pos);
    const std::string_view raw_line =
        (nl == std::string_view::npos) ? config_text.substr(pos) : config_text.substr(pos, nl - pos);
    pos = (nl == std::string_view::npos) ? config_text.size() : (nl + 1);

    const std::string_view line = TrimView(raw_line);
    if (line.empty() || line.front() == '#' || line.front() == ';') {
      continue;
    }

    if (line.front() == '[' && line.back() == ']' && line.size() >= 2) {
      flush_section();
      in_preamble = false;
      const std::string_view glob = line.substr(1, line.size() - 2);
      section_matches = MatchEditorConfigGlob(glob, relative_path);
      continue;
    }

    const std::size_t eq = line.find('=');
    if (eq == std::string_view::npos) {
      continue;
    }
    const std::string key = LowerAscii(TrimView(line.substr(0, eq)));
    const std::string val = LowerAscii(TrimView(line.substr(eq + 1)));

    if (in_preamble) {
      if (key == "root" && val == "true") {
        is_root = true;
      }
      continue;
    }
    if (!section_matches) {
      continue;
    }

    if (key == "indent_style") {
      if (val == "space") {
        out_props.insert_spaces = true;
      } else if (val == "tab") {
        out_props.insert_spaces = false;
      } else if (val == "unset") {
        out_props.insert_spaces.reset();
      }
    } else if (key == "indent_size") {
      section_indent_size_raw = val;
    } else if (key == "tab_width") {
      if (val == "unset") {
        section_tab_width.reset();
      } else {
        char* end = nullptr;
        const long long n = std::strtoll(val.c_str(), &end, 10);
        if (end == val.c_str() + val.size() && n >= 1 && n <= 16) {
          section_tab_width = static_cast<std::int64_t>(n);
        }
      }
    } else if (key == "end_of_line") {
      if (val == "lf") {
        out_props.line_ending = LineEnding::Lf;
      } else if (val == "crlf") {
        out_props.line_ending = LineEnding::Crlf;
      } else if (val == "cr") {
        out_props.line_ending = LineEnding::Cr;
      } else if (val == "unset") {
        out_props.line_ending.reset();
      }
    } else if (key == "trim_trailing_whitespace") {
      if (val == "true") {
        out_props.trim_trailing_whitespace = true;
      } else if (val == "false") {
        out_props.trim_trailing_whitespace = false;
      } else if (val == "unset") {
        out_props.trim_trailing_whitespace.reset();
      }
    } else if (key == "insert_final_newline") {
      if (val == "true") {
        out_props.insert_final_newline = true;
      } else if (val == "false") {
        out_props.insert_final_newline = false;
      } else if (val == "unset") {
        out_props.insert_final_newline.reset();
      }
    }
  }
  flush_section();
  return is_root;
}

EditorConfigProperties ResolveEditorConfigForLocalPath(std::string_view local_file_path,
    std::string_view stop_directory) {
  EditorConfigProperties result;
  if (local_file_path.empty()) {
    return result;
  }

  std::error_code ec;
  std::filesystem::path file_path = std::filesystem::path(local_file_path).lexically_normal();
  if (!file_path.has_parent_path()) {
    return result;
  }
  std::filesystem::path stop_path;
  if (!stop_directory.empty()) {
    stop_path = std::filesystem::path(stop_directory).lexically_normal();
  }

  // Collect `.editorconfig` files from innermost directory outward, stopping at `root = true` or `stop_path`.
  struct ConfigLayer {
    std::string text;
    std::string rel_path;
  };
  std::vector<ConfigLayer> layers;
  std::filesystem::path dir = file_path.parent_path();
  for (int guard = 0; guard < 64; ++guard) {
    const std::filesystem::path cfg_path = dir / ".editorconfig";
    if (auto content = ReadSmallTextFile(cfg_path)) {
      const std::filesystem::path rel = file_path.lexically_relative(dir);
      const std::string rel_posix = NormalizePosixPath(rel.generic_string());
      // Peek whether this file declares `root = true` by testing preamble before pushing.
      EditorConfigProperties dummy;
      const bool root_here = ApplyEditorConfigText(*content, {}, dummy);
      layers.push_back(ConfigLayer{.text = std::move(*content), .rel_path = rel_posix});
      if (root_here) {
        break;
      }
    }
    if (!stop_path.empty() && (dir == stop_path || std::filesystem::equivalent(dir, stop_path, ec))) {
      break;
    }
    const std::filesystem::path parent = dir.parent_path();
    if (parent.empty() || parent == dir) {
      break;
    }
    dir = parent;
  }

  // Apply outermost -> innermost so closer `.editorconfig` files override parent rules.
  for (auto it = layers.rbegin(); it != layers.rend(); ++it) {
    (void)ApplyEditorConfigText(it->text, it->rel_path, result);
  }
  return result;
}

} // namespace huxerui::ide::detail
