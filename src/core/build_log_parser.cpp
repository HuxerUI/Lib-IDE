#include <huxerui/ide/project.h>
#include <huxerui/ide/vfs.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace huxerui::ide {
namespace {

std::string LowerAscii(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (const char ch : input) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

bool ParsePositiveUint(std::string_view sv, std::uint32_t& out) {
  if (sv.empty()) {
    return false;
  }
  std::uint32_t value = 0;
  const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), value);
  if (ec != std::errc{} || ptr != sv.data() + sv.size() || value == 0) {
    return false;
  }
  out = value;
  return true;
}

bool LooksLikeSourcePath(std::string_view path) {
  if (path.size() < 2 || path.size() > 512) {
    return false;
  }
  // Reject URL schemes such as http:// or https://.
  if (path.find("://") != std::string_view::npos) {
    return false;
  }
  // Must contain a path separator or a file extension dot.
  const bool has_sep = (path.find('/') != std::string_view::npos) || (path.find('\\') != std::string_view::npos);
  const std::size_t dot = path.rfind('.');
  const bool has_ext = (dot != std::string_view::npos && dot > 0 && dot + 1 < path.size() &&
                        path.size() - dot <= 10);
  if (!has_sep && !has_ext) {
    return false;
  }
  for (const char ch : path) {
    if (ch == '\r' || ch == '\n' || ch == '\t' || ch == '"' || ch == '<' || ch == '>' || ch == '|') {
      return false;
    }
  }
  return true;
}

std::string ResolveDiagnosticUri(std::string_view raw_path, std::string_view base_dir) {
  std::filesystem::path p(raw_path);
  if (p.is_relative() && !base_dir.empty()) {
    p = std::filesystem::path(base_dir) / p;
  }
  p = p.lexically_normal();
  return VfsRegistry::LocalPathToUri(p.string());
}

BuildLogSeverity ClassifySeverityFromTag(std::string_view tail_lower, bool default_error) {
  if (tail_lower.find("fatal error") != std::string_view::npos ||
      tail_lower.find("error") != std::string_view::npos ||
      tail_lower.find("failed") != std::string_view::npos) {
    return BuildLogSeverity::Error;
  }
  if (tail_lower.find("warning") != std::string_view::npos) {
    return BuildLogSeverity::Warning;
  }
  return default_error ? BuildLogSeverity::Error : BuildLogSeverity::Info;
}

/// Parses Clang / GCC / Swift / Rust style diagnostics:
///   `/abs/path/file.cpp:42:10: error: ...`
///   `C:\proj\file.cpp:42:10: warning: ...`
///   `src/file.cpp:42: error: ...`
std::optional<BuildDiagnosticLink> TryParseColonDiagnostic(
    std::string_view line,
    std::string_view base_dir
) {
  std::string_view trimmed = line;
  while (!trimmed.empty() && (trimmed.front() == ' ' || trimmed.front() == '\t')) {
    trimmed.remove_prefix(1);
  }
  if (trimmed.empty()) {
    return std::nullopt;
  }

  // Skip leading Windows drive letter (e.g. "C:\").
  std::size_t search_from = 0;
  if (trimmed.size() >= 3 && std::isalpha(static_cast<unsigned char>(trimmed[0])) && trimmed[1] == ':' &&
      (trimmed[2] == '\\' || trimmed[2] == '/')) {
    search_from = 2;
  }

  const std::size_t c1 = trimmed.find(':', search_from);
  if (c1 == std::string_view::npos || c1 == 0) {
    return std::nullopt;
  }
  const std::string_view raw_path = trimmed.substr(0, c1);
  if (!LooksLikeSourcePath(raw_path)) {
    return std::nullopt;
  }

  const std::size_t c2 = trimmed.find(':', c1 + 1);
  if (c2 == std::string_view::npos) {
    return std::nullopt;
  }
  std::uint32_t line_1based = 0;
  if (!ParsePositiveUint(trimmed.substr(c1 + 1, c2 - (c1 + 1)), line_1based)) {
    return std::nullopt;
  }

  std::uint32_t col_1based = 1;
  std::size_t rest_start = c2 + 1;
  const std::size_t c3 = trimmed.find(':', c2 + 1);
  if (c3 != std::string_view::npos && c3 > c2 + 1) {
    std::uint32_t maybe_col = 0;
    if (ParsePositiveUint(trimmed.substr(c2 + 1, c3 - (c2 + 1)), maybe_col)) {
      col_1based = maybe_col;
      rest_start = c3 + 1;
    }
  }

  const std::string_view rest = trimmed.substr(rest_start);
  const std::string rest_lower = LowerAscii(rest.substr(0, std::min<std::size_t>(rest.size(), 40)));
  const bool is_diag_tag =
      rest_lower.find("error") != std::string::npos ||
      rest_lower.find("warning") != std::string::npos ||
      rest_lower.find("note:") != std::string::npos;
  if (!is_diag_tag) {
    return std::nullopt;
  }

  const BuildLogSeverity sev = ClassifySeverityFromTag(rest_lower, false);
  return BuildDiagnosticLink{
      .uri = ResolveDiagnosticUri(raw_path, base_dir),
      .line = line_1based - 1U,
      .column = col_1based > 0U ? (col_1based - 1U) : 0U,
      .severity = sev,
      .display_location = std::string(raw_path) + ":" + std::to_string(line_1based) + ":" + std::to_string(col_1based),
  };
}

/// Parses MSVC diagnostics:
///   `C:\proj\main.cpp(42,10): error C2065: ...`
///   `src\main.cpp(42): warning C4100: ...`
std::optional<BuildDiagnosticLink> TryParseMsvcDiagnostic(
    std::string_view line,
    std::string_view base_dir
) {
  std::string_view trimmed = line;
  while (!trimmed.empty() && (trimmed.front() == ' ' || trimmed.front() == '\t')) {
    trimmed.remove_prefix(1);
  }
  const std::size_t open = trimmed.find('(');
  if (open == std::string_view::npos || open < 2) {
    return std::nullopt;
  }
  const std::size_t close = trimmed.find("):", open + 1);
  if (close == std::string_view::npos) {
    return std::nullopt;
  }
  const std::string_view raw_path = trimmed.substr(0, open);
  if (!LooksLikeSourcePath(raw_path)) {
    return std::nullopt;
  }

  const std::string_view inside = trimmed.substr(open + 1, close - (open + 1));
  std::uint32_t line_1based = 0;
  std::uint32_t col_1based = 1;
  const std::size_t comma = inside.find(',');
  if (comma == std::string_view::npos) {
    if (!ParsePositiveUint(inside, line_1based)) {
      return std::nullopt;
    }
  } else {
    if (!ParsePositiveUint(inside.substr(0, comma), line_1based)) {
      return std::nullopt;
    }
    (void)ParsePositiveUint(inside.substr(comma + 1), col_1based);
  }

  const std::string_view rest = trimmed.substr(close + 2);
  const std::string rest_lower = LowerAscii(rest.substr(0, std::min<std::size_t>(rest.size(), 40)));
  if (rest_lower.find("error") == std::string::npos && rest_lower.find("warning") == std::string::npos) {
    return std::nullopt;
  }
  const BuildLogSeverity sev = ClassifySeverityFromTag(rest_lower, false);
  return BuildDiagnosticLink{
      .uri = ResolveDiagnosticUri(raw_path, base_dir),
      .line = line_1based - 1U,
      .column = col_1based > 0U ? (col_1based - 1U) : 0U,
      .severity = sev,
      .display_location = std::string(raw_path) + ":" + std::to_string(line_1based),
  };
}

/// Parses CMake diagnostics:
///   `CMake Error at CMakeLists.txt:42 (add_executable):`
///   `CMake Warning at cmake/Foo.cmake:18 (message):`
std::optional<BuildDiagnosticLink> TryParseCmakeDiagnostic(
    std::string_view line,
    std::string_view base_dir
) {
  const bool is_err = line.find("CMake Error at ") != std::string_view::npos;
  const bool is_warn = !is_err && (line.find("CMake Warning at ") != std::string_view::npos);
  if (!is_err && !is_warn) {
    return std::nullopt;
  }
  const std::string_view marker = is_err ? "CMake Error at " : "CMake Warning at ";
  const std::size_t start = line.find(marker) + marker.size();
  const std::size_t sp = line.find(' ', start);
  const std::string_view loc = sp == std::string_view::npos ? line.substr(start) : line.substr(start, sp - start);
  const std::size_t colon = loc.rfind(':');
  if (colon == std::string_view::npos || colon == 0) {
    return std::nullopt;
  }
  const std::string_view raw_path = loc.substr(0, colon);
  std::uint32_t line_1based = 0;
  if (!LooksLikeSourcePath(raw_path) || !ParsePositiveUint(loc.substr(colon + 1), line_1based)) {
    return std::nullopt;
  }
  return BuildDiagnosticLink{
      .uri = ResolveDiagnosticUri(raw_path, base_dir),
      .line = line_1based - 1U,
      .column = 0U,
      .severity = is_err ? BuildLogSeverity::Error : BuildLogSeverity::Warning,
      .display_location = std::string(raw_path) + ":" + std::to_string(line_1based),
  };
}

} // namespace

std::string StripAnsiSequences(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  const std::size_t n = input.size();
  std::size_t i = 0;
  while (i < n) {
    const unsigned char c = static_cast<unsigned char>(input[i]);
    if (c == 0x1BU) {
      if (i + 1 < n && input[i + 1] == '[') {
        // CSI sequence: ESC [ ... final byte in 0x40..0x7E
        i += 2;
        while (i < n) {
          const unsigned char b = static_cast<unsigned char>(input[i++]);
          if (b >= 0x40U && b <= 0x7EU) {
            break;
          }
        }
        continue;
      }
      if (i + 1 < n && input[i + 1] == ']') {
        // OSC sequence: ESC ] ... BEL or ESC \
        i += 2;
        while (i < n) {
          if (input[i] == '\x07') {
            ++i;
            break;
          }
          if (input[i] == '\x1B' && i + 1 < n && input[i + 1] == '\\') {
            i += 2;
            break;
          }
          ++i;
        }
        continue;
      }
      // Other 2-byte escape sequence.
      i += (i + 1 < n) ? 2 : 1;
      continue;
    }
    if (c == '\r') {
      ++i;
      continue;
    }
    out.push_back(input[i]);
    ++i;
  }
  return out;
}

BuildLogLine ParseBuildLogLine(
    std::string_view raw_line,
    bool is_stderr,
    std::string_view base_directory_path
) {
  std::string clean = StripAnsiSequences(raw_line);
  BuildLogLine result;
  result.text = clean;
  result.is_stderr = is_stderr;

  if (clean.starts_with("$ ") || clean.starts_with("> ")) {
    result.severity = BuildLogSeverity::Command;
    return result;
  }

  if (auto link = TryParseCmakeDiagnostic(clean, base_directory_path)) {
    result.severity = link->severity;
    result.link = std::move(link);
    return result;
  }
  if (auto link = TryParseColonDiagnostic(clean, base_directory_path)) {
    result.severity = link->severity;
    result.link = std::move(link);
    return result;
  }
  if (auto link = TryParseMsvcDiagnostic(clean, base_directory_path)) {
    result.severity = link->severity;
    result.link = std::move(link);
    return result;
  }

  const std::string lower = LowerAscii(clean);
  if (lower.find("error:") != std::string::npos ||
      lower.find("fatal error") != std::string::npos ||
      lower.find("ld: symbol(s) not found") != std::string::npos ||
      lower.find("undefined reference to") != std::string::npos ||
      lower.find("ninja: build stopped") != std::string::npos ||
      lower.find("build failed") != std::string::npos ||
      lower.find("cmake error") != std::string::npos) {
    result.severity = BuildLogSeverity::Error;
  } else if (lower.find("warning:") != std::string::npos ||
             lower.find("cmake warning") != std::string::npos) {
    result.severity = BuildLogSeverity::Warning;
  } else {
    result.severity = BuildLogSeverity::Info;
  }
  return result;
}

} // namespace huxerui::ide
