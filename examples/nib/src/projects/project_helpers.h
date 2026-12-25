#pragma once

/// @file
/// @brief Shared self-contained JSON reader and streaming subprocess helpers for Nib's built-in ProjectSystems.
///
/// Consumes strictly `<huxerui/ide.h>` public APIs with zero private Lib-IDE or third-party dependencies.

#include <huxerui/ide.h>

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace nib::projects {

inline std::string EscapeJsonString(std::string_view input) {
  std::string out;
  out.reserve(input.size() + 8);
  for (unsigned char c : input) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20U) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
          out += buf;
        } else {
          out.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  return out;
}

// ---------------------------------------------------------------------------
// Minimal Self-Contained JSON Value & Parser (for CMake File API & HuxerUI Plan)
// ---------------------------------------------------------------------------

struct JsonValue {
  using Array = std::vector<JsonValue>;
  using Object = std::map<std::string, JsonValue, std::less<>>;

  std::variant<std::nullptr_t, bool, double, std::string, Array, Object> data{nullptr};

  bool IsObject() const noexcept { return std::holds_alternative<Object>(data); }
  bool IsArray() const noexcept { return std::holds_alternative<Array>(data); }
  bool IsString() const noexcept { return std::holds_alternative<std::string>(data); }

  const Object* AsObject() const noexcept { return std::get_if<Object>(&data); }
  const Array* AsArray() const noexcept { return std::get_if<Array>(&data); }
  const std::string* AsString() const noexcept { return std::get_if<std::string>(&data); }

  const JsonValue* Find(std::string_view key) const noexcept {
    const auto* obj = AsObject();
    if (!obj) {
      return nullptr;
    }
    const auto it = obj->find(key);
    return it == obj->end() ? nullptr : &it->second;
  }

  std::string GetString(std::string_view key, std::string fallback = {}) const {
    if (const auto* val = Find(key); val && val->IsString()) {
      return *val->AsString();
    }
    return fallback;
  }
};

class JsonParser final {
public:
  explicit JsonParser(std::string_view src) : src_(src) {}

  std::optional<JsonValue> Parse() {
    SkipWs();
    auto val = ParseValue();
    if (!val) {
      return std::nullopt;
    }
    return val;
  }

private:
  void SkipWs() noexcept {
    while (pos_ < src_.size() && std::isspace(static_cast<unsigned char>(src_[pos_]))) {
      ++pos_;
    }
  }

  bool Consume(char expected) noexcept {
    SkipWs();
    if (pos_ < src_.size() && src_[pos_] == expected) {
      ++pos_;
      return true;
    }
    return false;
  }

  std::optional<std::string> ParseString() {
    SkipWs();
    if (pos_ >= src_.size() || src_[pos_] != '"') {
      return std::nullopt;
    }
    ++pos_;
    std::string out;
    while (pos_ < src_.size()) {
      const char ch = src_[pos_++];
      if (ch == '"') {
        return out;
      }
      if (ch == '\\' && pos_ < src_.size()) {
        const char esc = src_[pos_++];
        switch (esc) {
          case '"': out.push_back('"'); break;
          case '\\': out.push_back('\\'); break;
          case '/': out.push_back('/'); break;
          case 'b': out.push_back('\b'); break;
          case 'f': out.push_back('\f'); break;
          case 'n': out.push_back('\n'); break;
          case 'r': out.push_back('\r'); break;
          case 't': out.push_back('\t'); break;
          case 'u': {
            if (pos_ + 4 <= src_.size()) {
              unsigned int cp = 0;
              for (int k = 0; k < 4; ++k) {
                const char h = src_[pos_++];
                cp <<= 4;
                if (h >= '0' && h <= '9') cp |= static_cast<unsigned int>(h - '0');
                else if (h >= 'a' && h <= 'f') cp |= static_cast<unsigned int>(h - 'a' + 10);
                else if (h >= 'A' && h <= 'F') cp |= static_cast<unsigned int>(h - 'A' + 10);
              }
              if (cp < 0x80U) {
                out.push_back(static_cast<char>(cp));
              } else if (cp < 0x800U) {
                out.push_back(static_cast<char>(0xC0U | (cp >> 6)));
                out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
              } else {
                out.push_back(static_cast<char>(0xE0U | (cp >> 12)));
                out.push_back(static_cast<char>(0x80U | ((cp >> 6) & 0x3FU)));
                out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
              }
            }
            break;
          }
          default: out.push_back(esc); break;
        }
      } else {
        out.push_back(ch);
      }
    }
    return std::nullopt;
  }

  std::optional<JsonValue> ParseValue() {
    SkipWs();
    if (pos_ >= src_.size()) {
      return std::nullopt;
    }
    const char ch = src_[pos_];
    if (ch == '"') {
      auto s = ParseString();
      if (!s) return std::nullopt;
      return JsonValue{std::move(*s)};
    }
    if (ch == '{') {
      ++pos_;
      JsonValue::Object obj;
      if (Consume('}')) {
        return JsonValue{std::move(obj)};
      }
      for (;;) {
        auto key = ParseString();
        if (!key || !Consume(':')) {
          return std::nullopt;
        }
        auto val = ParseValue();
        if (!val) {
          return std::nullopt;
        }
        obj.insert_or_assign(std::move(*key), std::move(*val));
        if (Consume('}')) {
          return JsonValue{std::move(obj)};
        }
        if (!Consume(',')) {
          return std::nullopt;
        }
      }
    }
    if (ch == '[') {
      ++pos_;
      JsonValue::Array arr;
      if (Consume(']')) {
        return JsonValue{std::move(arr)};
      }
      for (;;) {
        auto val = ParseValue();
        if (!val) {
          return std::nullopt;
        }
        arr.push_back(std::move(*val));
        if (Consume(']')) {
          return JsonValue{std::move(arr)};
        }
        if (!Consume(',')) {
          return std::nullopt;
        }
      }
    }
    if (src_.substr(pos_, 4) == "true") {
      pos_ += 4;
      return JsonValue{true};
    }
    if (src_.substr(pos_, 5) == "false") {
      pos_ += 5;
      return JsonValue{false};
    }
    if (src_.substr(pos_, 4) == "null") {
      pos_ += 4;
      return JsonValue{nullptr};
    }
    if (ch == '-' || std::isdigit(static_cast<unsigned char>(ch))) {
      const std::size_t start = pos_;
      if (src_[pos_] == '-') ++pos_;
      while (pos_ < src_.size() &&
             (std::isdigit(static_cast<unsigned char>(src_[pos_])) || src_[pos_] == '.' ||
              src_[pos_] == 'e' || src_[pos_] == 'E' || src_[pos_] == '+' || src_[pos_] == '-')) {
        ++pos_;
      }
      const std::string num_str(src_.substr(start, pos_ - start));
      return JsonValue{std::strtod(num_str.c_str(), nullptr)};
    }
    return std::nullopt;
  }

  std::string_view src_;
  std::size_t pos_ = 0;
};

inline std::optional<JsonValue> ParseJson(std::string_view text) {
  return JsonParser(text).Parse();
}

// ---------------------------------------------------------------------------
// Local File & Process Utilities
// ---------------------------------------------------------------------------

inline std::optional<std::string> ReadLocalFileText(const std::filesystem::path& path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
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

inline std::string HostDesktopPlatform() {
#if defined(__APPLE__)
#if TARGET_OS_IPHONE
  return {};
#else
  return "macos";
#endif
#elif defined(_WIN32)
  return "windows";
#elif defined(__linux__) && !defined(__ANDROID__)
  return "linux";
#else
  return {};
#endif
}

inline std::string HostDesktopDisplayName() {
#if defined(__APPLE__) && !TARGET_OS_IPHONE
  return "This Mac (macOS)";
#elif defined(_WIN32)
  return "This PC (Windows)";
#elif defined(__linux__) && !defined(__ANDROID__)
  return "This Machine (Linux)";
#else
  return "Local Host";
#endif
}

inline std::string FormatCommandBanner(const huxerui::ide::IdeProcessSpec& spec) {
  std::string line = "$ " + spec.executable;
  for (const auto& arg : spec.arguments) {
    line.push_back(' ');
    if (arg.find(' ') != std::string::npos) {
      line.push_back('"');
      line += arg;
      line.push_back('"');
    } else {
      line += arg;
    }
  }
  line.push_back('\n');
  return line;
}

inline huxerui::Task<std::int32_t> EmitCommandAndRunAsync(
    std::weak_ptr<huxerui::ide::ProjectManager> projects,
    huxerui::ide::IdeProcessSpec spec,
    std::shared_ptr<huxerui::ide::sdk::OutputSink> output
) {
  if (output) {
    co_await output->OnOutputAsync(FormatCommandBanner(spec), false);
  }
  std::shared_ptr<huxerui::ide::IdeProcessCancelToken> cancel;
  if (auto pm = projects.lock()) {
    cancel = pm->ActiveCancelToken();
  }
  auto res = co_await huxerui::ide::RunProcessStreamingAsync(std::move(spec), output, std::move(cancel));
  if (!res.Succeeded()) {
    if (output) {
      co_await output->OnOutputAsync("error: " + res.Error().message + "\n", true);
    }
    co_return 1;
  }
  co_return res.Value();
}

} // namespace nib::projects
