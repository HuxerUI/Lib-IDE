#pragma once

/// @file
/// @brief Pure C++20 parsers for Android Gradle project files, manifests, ADB devices, and compiler diagnostics.

#include <huxerui/ide/types.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace android_gradle {

namespace sdk = huxerui::ide::sdk;

inline std::optional<std::string> ReadTextFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) return std::nullopt;
  std::ostringstream oss;
  oss << in.rdbuf();
  return oss.str();
}

inline std::string Trim(std::string_view s) {
  std::size_t start = 0;
  while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
  std::size_t end = s.size();
  while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
  return std::string(s.substr(start, end - start));
}

inline std::string CapitalizeFirst(std::string s) {
  if (!s.empty()) {
    s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
  }
  return s;
}

inline std::string LocalPathToFileUri(const std::filesystem::path& path) {
  std::error_code ec;
  std::filesystem::path norm = std::filesystem::weakly_canonical(path, ec);
  if (ec) norm = path.lexically_normal();
  std::string generic = norm.generic_string();
  if (generic.empty()) return {};
#if defined(_WIN32)
  if (generic.size() >= 2 && generic[1] == ':') {
    return "file:///" + generic;
  }
#endif
  if (generic[0] == '/') {
    return "file://" + generic;
  }
  return "file:///" + generic;
}

inline std::optional<std::filesystem::path> FileUriToLocalPath(std::string_view uri) {
  if (uri.empty()) return std::nullopt;
  if (!uri.starts_with("file://")) {
    return std::filesystem::path(uri);
  }
  std::string_view rest = uri.substr(7);
  // Percent-decode basic %XX escapes.
  std::string decoded;
  decoded.reserve(rest.size());
  auto hex = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
  };
  for (std::size_t i = 0; i < rest.size(); ++i) {
    if (rest[i] == '%' && i + 2 < rest.size()) {
      const int hi = hex(rest[i + 1]);
      const int lo = hex(rest[i + 2]);
      if (hi >= 0 && lo >= 0) {
        decoded.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
    }
    decoded.push_back(rest[i]);
  }
#if defined(_WIN32)
  if (decoded.size() >= 3 && decoded[0] == '/' && std::isalpha(static_cast<unsigned char>(decoded[1])) &&
      decoded[2] == ':') {
    decoded.erase(decoded.begin());
  }
#endif
  return std::filesystem::path(decoded);
}

inline std::vector<std::string> SplitWhitespaceArgs(std::string_view input) {
  std::vector<std::string> args;
  std::string cur;
  bool in_quotes = false;
  char quote_char = '\0';
  for (char c : input) {
    if (in_quotes) {
      if (c == quote_char) {
        in_quotes = false;
      } else {
        cur.push_back(c);
      }
    } else if (c == '"' || c == '\'') {
      in_quotes = true;
      quote_char = c;
    } else if (std::isspace(static_cast<unsigned char>(c))) {
      if (!cur.empty()) {
        args.push_back(std::move(cur));
        cur.clear();
      }
    } else {
      cur.push_back(c);
    }
  }
  if (!cur.empty()) args.push_back(std::move(cur));
  return args;
}

struct GradleModuleInfo {
  std::string gradle_path; // e.g. ":app"
  std::string name;        // e.g. "app"
  std::filesystem::path directory;
  bool is_android_app = false;
  bool is_android_lib = false;
  std::string application_id;
  std::string namespace_name;
  std::string launcher_activity;
  std::string compile_sdk;
  std::vector<std::string> build_types;
  std::vector<std::string> flavors;
};

struct GradleProjectLayout {
  std::filesystem::path gradle_root;
  std::string project_name;
  std::vector<std::filesystem::path> marker_files;
  bool is_nested_huxerui_android = false;
};

inline std::optional<GradleProjectLayout> DetectGradleLayout(const std::filesystem::path& workspace_root) {
  std::error_code ec;
  auto check_root = [&](const std::filesystem::path& candidate, bool nested) -> std::optional<GradleProjectLayout> {
    std::vector<std::filesystem::path> markers;
    for (const char* name : {"settings.gradle.kts", "settings.gradle", "build.gradle.kts", "build.gradle"}) {
      const auto p = candidate / name;
      if (std::filesystem::is_regular_file(p, ec)) {
        markers.push_back(p);
      }
    }
    if (markers.empty()) return std::nullopt;

    // Require either a settings.gradle(.kts) or Android-specific markers so non-Gradle folders never false-positive.
    const bool has_settings = std::filesystem::is_regular_file(candidate / "settings.gradle.kts", ec) ||
                              std::filesystem::is_regular_file(candidate / "settings.gradle", ec);
    bool looks_android = false;
    for (const auto& m : markers) {
      if (auto text = ReadTextFile(m)) {
        if (text->find("android") != std::string::npos || text->find("Android") != std::string::npos ||
            text->find("include(") != std::string::npos || text->find("include ") != std::string::npos) {
          looks_android = true;
        }
      }
    }
    if (!looks_android && std::filesystem::is_regular_file(candidate / "app" / "src" / "main" / "AndroidManifest.xml", ec)) {
      looks_android = true;
    }
    if (!has_settings && !looks_android) return std::nullopt;

    GradleProjectLayout layout;
    layout.gradle_root = candidate;
    layout.marker_files = std::move(markers);
    layout.is_nested_huxerui_android = nested;
    layout.project_name = candidate.filename().string();

    for (const char* settings_name : {"settings.gradle.kts", "settings.gradle"}) {
      if (auto text = ReadTextFile(candidate / settings_name)) {
        static const std::regex kRootNameRe(R"(rootProject\.name\s*=\s*["']([^"']+)["'])");
        std::smatch m;
        if (std::regex_search(*text, m, kRootNameRe) && m.size() > 1) {
          layout.project_name = m[1].str();
        }
        break;
      }
    }
    if (nested && layout.project_name == "android") {
      layout.project_name = workspace_root.filename().string() + " (Android)";
    }
    return layout;
  };

  if (auto direct = check_root(workspace_root, false)) {
    return direct;
  }
  const auto nested = workspace_root / "platform" / "android";
  if (std::filesystem::is_directory(nested, ec)) {
    if (auto found = check_root(nested, true)) {
      return found;
    }
  }
  return std::nullopt;
}

inline std::vector<std::string> ParseIncludedModules(const std::filesystem::path& gradle_root) {
  std::set<std::string> seen;
  std::vector<std::string> modules;

  for (const char* name : {"settings.gradle.kts", "settings.gradle"}) {
    const auto text = ReadTextFile(gradle_root / name);
    if (!text) continue;

    // Match `include(":app")`, `include ":app", ":core"`, `include(':app', ':lib')`.
    static const std::regex kIncludeLineRe(R"(\binclude\s*(?:\(([^)]*)\)|([^\r\n;]+)))");
    static const std::regex kQuotedModuleRe(R"(["'](:?[A-Za-z0-9_.\-:]+)["'])");
    for (std::sregex_iterator it(text->begin(), text->end(), kIncludeLineRe), end; it != end; ++it) {
      const std::string arg_list = (*it)[1].matched ? (*it)[1].str() : (*it)[2].str();
      for (std::sregex_iterator qit(arg_list.begin(), arg_list.end(), kQuotedModuleRe); qit != end; ++qit) {
        std::string mod = (*qit)[1].str();
        if (mod.empty()) continue;
        if (mod.front() != ':') mod.insert(mod.begin(), ':');
        // Skip dynamic HuxerUI library placeholders like `:HuxerUI` if the directory isn't inside gradle_root.
        std::string rel = mod.substr(1);
        std::replace(rel.begin(), rel.end(), ':', '/');
        std::error_code ec;
        if (!std::filesystem::is_directory(gradle_root / rel, ec)) {
          continue;
        }
        if (seen.insert(mod).second) {
          modules.push_back(std::move(mod));
        }
      }
    }
    break;
  }

  std::error_code ec;
  if (modules.empty() && std::filesystem::is_directory(gradle_root / "app", ec) &&
      (std::filesystem::is_regular_file(gradle_root / "app" / "build.gradle", ec) ||
       std::filesystem::is_regular_file(gradle_root / "app" / "build.gradle.kts", ec))) {
    modules.push_back(":app");
  }
  return modules;
}

inline std::string ParseLauncherActivity(const std::filesystem::path& manifest_path, const std::string& ns) {
  const auto text = ReadTextFile(manifest_path);
  if (!text) return {};

  // Find `<activity ... android:name="..." ...> ... LAUNCHER ... </activity>` blocks.
  std::size_t pos = 0;
  while ((pos = text->find("<activity", pos)) != std::string::npos) {
    const std::size_t close = text->find("</activity>", pos);
    const std::size_t end = close == std::string::npos ? text->size() : close;
    const std::string_view block(text->data() + pos, end - pos);
    if (block.find("android.intent.category.LAUNCHER") != std::string_view::npos) {
      static const std::regex kNameRe(R"(android:name\s*=\s*["']([^"']+)["'])");
      std::smatch m;
      const std::string block_str(block);
      if (std::regex_search(block_str, m, kNameRe) && m.size() > 1) {
        std::string act = m[1].str();
        if (!act.empty() && act.front() == '.' && !ns.empty()) {
          return ns + act;
        }
        if (act.find('.') == std::string::npos && !ns.empty()) {
          return ns + "." + act;
        }
        return act;
      }
    }
    pos = end;
  }
  return {};
}

inline GradleModuleInfo InspectGradleModule(const std::filesystem::path& gradle_root, const std::string& gradle_path) {
  GradleModuleInfo info;
  info.gradle_path = gradle_path;
  info.name = gradle_path.starts_with(':') ? gradle_path.substr(1) : gradle_path;
  std::string rel = info.name;
  std::replace(rel.begin(), rel.end(), ':', '/');
  info.directory = gradle_root / rel;

  std::string build_text;
  for (const char* name : {"build.gradle.kts", "build.gradle"}) {
    if (auto t = ReadTextFile(info.directory / name)) {
      build_text = std::move(*t);
      break;
    }
  }

  if (!build_text.empty()) {
    info.is_android_app =
        build_text.find("com.android.application") != std::string::npos ||
        build_text.find("android.application") != std::string::npos ||
        build_text.find("applicationId") != std::string::npos;
    info.is_android_lib =
        !info.is_android_app &&
        (build_text.find("com.android.library") != std::string::npos ||
         build_text.find("android.library") != std::string::npos);

    static const std::regex kAppIdRe(R"(applicationId\s*(?:=|\s)\s*["']([^"']+)["'])");
    static const std::regex kNsRe(R"(namespace\s*(?:=|\s)\s*["']([^"']+)["'])");
    static const std::regex kCompileSdkRe(R"(compileSdk(?:Version)?\s*(?:=|\s)\s*([0-9]+))");
    std::smatch m;
    if (std::regex_search(build_text, m, kAppIdRe) && m.size() > 1) info.application_id = m[1].str();
    if (std::regex_search(build_text, m, kNsRe) && m.size() > 1) info.namespace_name = m[1].str();
    if (std::regex_search(build_text, m, kCompileSdkRe) && m.size() > 1) info.compile_sdk = m[1].str();

    if (info.application_id.empty() && info.is_android_app) {
      info.application_id = info.namespace_name;
    }

    // Parse simple buildTypes blocks (always keep debug & release for Android modules).
    if (info.is_android_app || info.is_android_lib) {
      info.build_types = {"debug", "release"};
    }
  }

  const auto manifest = info.directory / "src" / "main" / "AndroidManifest.xml";
  const std::string pkg_base = !info.namespace_name.empty() ? info.namespace_name : info.application_id;
  info.launcher_activity = ParseLauncherActivity(manifest, pkg_base);
  if (info.application_id.empty() && !info.launcher_activity.empty()) {
    const std::size_t dot = info.launcher_activity.rfind('.');
    if (dot != std::string::npos) {
      info.application_id = info.launcher_activity.substr(0, dot);
    }
  }

  return info;
}

inline std::optional<std::string> ReadLocalPropertiesSdkDir(const std::filesystem::path& gradle_root) {
  const auto text = ReadTextFile(gradle_root / "local.properties");
  if (!text) return std::nullopt;
  std::istringstream iss(*text);
  std::string line;
  while (std::getline(iss, line)) {
    const std::string trimmed = Trim(line);
    if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == '!') continue;
    if (trimmed.starts_with("sdk.dir=")) {
      std::string raw = trimmed.substr(8);
      // Unescape Java .properties `\:` and `\\` sequences.
      std::string unescaped;
      unescaped.reserve(raw.size());
      for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\\' && i + 1 < raw.size()) {
          unescaped.push_back(raw[++i]);
        } else {
          unescaped.push_back(raw[i]);
        }
      }
      if (!unescaped.empty()) return unescaped;
    }
  }
  return std::nullopt;
}

inline std::vector<sdk::TargetDevice> ParseAdbDevicesOutput(std::string_view stdout_text) {
  std::vector<sdk::TargetDevice> devices;
  std::istringstream iss{std::string(stdout_text)};
  std::string line;
  while (std::getline(iss, line)) {
    const std::string trimmed = Trim(line);
    if (trimmed.empty() || trimmed.starts_with("List of devices") || trimmed.starts_with("* daemon")) {
      continue;
    }
    std::istringstream ls(trimmed);
    std::string serial;
    std::string state;
    if (!(ls >> serial >> state)) continue;

    std::string model;
    std::string device_code;
    std::string token;
    while (ls >> token) {
      if (token.starts_with("model:")) {
        model = token.substr(6);
        std::replace(model.begin(), model.end(), '_', ' ');
      } else if (token.starts_with("device:")) {
        device_code = token.substr(7);
      }
    }

    std::string display = !model.empty() ? model : (!device_code.empty() ? device_code : serial);
    if (display != serial) {
      display += " (" + serial + ")";
    }
    if (state != "device") {
      display += " [" + state + "]";
    }

    devices.push_back(sdk::TargetDevice{
        .id = serial,
        .name = std::move(display),
        .platform = "android",
        .online = (state == "device"),
    });
  }
  return devices;
}

/// Parses javac, kotlinc, and Gradle build-script error/warning lines into structured `sdk::BuildDiagnostic`.
inline std::optional<sdk::BuildDiagnostic> ParseGradleDiagnosticLine(
    std::string_view raw_line,
    const std::filesystem::path& gradle_root
) {
  const std::string line = Trim(raw_line);
  if (line.empty()) return std::nullopt;

  auto make_uri = [&](const std::string& path_str) -> std::string {
    if (path_str.starts_with("file://")) return path_str;
    std::filesystem::path p(path_str);
    if (p.is_relative()) p = gradle_root / p;
    return LocalPathToFileUri(p);
  };

  // 1. Kotlinc modern format: `e: file:///path/Foo.kt:42:10 Unresolved reference`
  static const std::regex kKotlinUriRe(R"(^([ew]):\s*(file://.+?):(\d+):(\d+)\s+(.+)$)");
  std::smatch m;
  if (std::regex_match(line, m, kKotlinUriRe)) {
    const std::uint32_t ln = static_cast<std::uint32_t>(std::max<long>(0, std::strtol(m[3].str().c_str(), nullptr, 10) - 1));
    const std::uint32_t col = static_cast<std::uint32_t>(std::max<long>(0, std::strtol(m[4].str().c_str(), nullptr, 10) - 1));
    return sdk::BuildDiagnostic{
        .uri = m[2].str(),
        .line = ln,
        .column = col,
        .severity = m[1].str() == "e" ? sdk::DiagnosticSeverity::Error : sdk::DiagnosticSeverity::Warning,
        .message = m[5].str(),
    };
  }

  // 2. Kotlinc classic format: `e: C:\path\Foo.kt: (42, 10): message`
  static const std::regex kKotlinClassicRe(R"(^([ew]):\s*(.+?):\s*\((\d+),\s*(\d+)\):\s*(.+)$)");
  if (std::regex_match(line, m, kKotlinClassicRe)) {
    const std::uint32_t ln = static_cast<std::uint32_t>(std::max<long>(0, std::strtol(m[3].str().c_str(), nullptr, 10) - 1));
    const std::uint32_t col = static_cast<std::uint32_t>(std::max<long>(0, std::strtol(m[4].str().c_str(), nullptr, 10) - 1));
    return sdk::BuildDiagnostic{
        .uri = make_uri(m[2].str()),
        .line = ln,
        .column = col,
        .severity = m[1].str() == "e" ? sdk::DiagnosticSeverity::Error : sdk::DiagnosticSeverity::Warning,
        .message = m[5].str(),
    };
  }

  // 3. Javac format: `C:\path\Main.java:42: error: cannot find symbol`
  static const std::regex kJavacRe(R"(^(.+?\.(?:java|kt|kts|xml|gradle)):(\d+):\s*(error|warning):\s*(.+)$)");
  if (std::regex_match(line, m, kJavacRe)) {
    const std::uint32_t ln = static_cast<std::uint32_t>(std::max<long>(0, std::strtol(m[2].str().c_str(), nullptr, 10) - 1));
    return sdk::BuildDiagnostic{
        .uri = make_uri(m[1].str()),
        .line = ln,
        .column = 0,
        .severity = m[3].str() == "error" ? sdk::DiagnosticSeverity::Error : sdk::DiagnosticSeverity::Warning,
        .message = m[4].str(),
    };
  }

  // 4. Gradle build script error: `Build file 'C:\path\build.gradle' line: 42`
  static const std::regex kGradleScriptRe(R"(^Build file '(.+?)' line:\s*(\d+))");
  if (std::regex_search(line, m, kGradleScriptRe)) {
    const std::uint32_t ln = static_cast<std::uint32_t>(std::max<long>(0, std::strtol(m[2].str().c_str(), nullptr, 10) - 1));
    return sdk::BuildDiagnostic{
        .uri = make_uri(m[1].str()),
        .line = ln,
        .column = 0,
        .severity = sdk::DiagnosticSeverity::Error,
        .message = line,
    };
  }

  return std::nullopt;
}

inline std::optional<std::filesystem::path> FindBuiltApk(
    const std::filesystem::path& module_dir,
    std::string_view variant_id
) {
  std::error_code ec;
  const auto apk_root = module_dir / "build" / "outputs" / "apk";
  if (!std::filesystem::is_directory(apk_root, ec)) return std::nullopt;

  std::string variant_lower(variant_id);
  std::transform(variant_lower.begin(), variant_lower.end(), variant_lower.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

  std::optional<std::filesystem::path> fallback;
  std::optional<std::filesystem::path> best;
  std::filesystem::file_time_type best_time{};

  for (const auto& entry : std::filesystem::recursive_directory_iterator(apk_root, ec)) {
    if (!entry.is_regular_file(ec)) continue;
    if (entry.path().extension() != ".apk") continue;
    std::string name_lower = entry.path().filename().string();
    std::transform(name_lower.begin(), name_lower.end(), name_lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (name_lower.find("unsigned") != std::string::npos || name_lower.find("androidtest") != std::string::npos) {
      if (!fallback) fallback = entry.path();
      continue;
    }
    std::string full_lower = entry.path().generic_string();
    std::transform(full_lower.begin(), full_lower.end(), full_lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const auto mtime = entry.last_write_time(ec);
    const bool matches_variant = variant_lower.empty() || full_lower.find(variant_lower) != std::string::npos;
    if (matches_variant && (!best || mtime > best_time)) {
      best = entry.path();
      best_time = mtime;
    } else if (!fallback) {
      fallback = entry.path();
    }
  }
  return best ? best : fallback;
}

} // namespace android_gradle
