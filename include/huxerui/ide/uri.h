#pragma once
#ifndef HUXERUI_IDE_URI_H
#define HUXERUI_IDE_URI_H

/// @file
/// @brief Pure header-only canonical URI utilities shared by `Lib-IDE` hosts and plugins.
///
/// Matches the canonical URI representation used across `VfsRegistry` and `Lib-PluginKit`
/// extension contracts (`file://`, `ref://`, `memory://`, `git://`, etc.) without pulling
/// in host runtime or filesystem service dependencies.
///
/// @see huxerui/ide/vfs.h
/// @see huxerui/ide/contracts.h

#include <algorithm>
#include <cctype>
#include <optional>
#include <string>
#include <string_view>

namespace huxerui::ide {

namespace detail {

inline std::string ToLowerAsciiUri(std::string_view text) {
  std::string lowered;
  lowered.reserve(text.size());
  for (const char ch : text) {
    lowered.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return lowered;
}

inline std::string BasenameOfUri(std::string_view uri_or_path) {
  std::string_view s = uri_or_path;
  while (s.size() > 1 && (s.back() == '/' || s.back() == '\\')) {
    s.remove_suffix(1);
  }
  const std::size_t slash = s.find_last_of("/\\");
  if (slash == std::string_view::npos) {
    return std::string(s);
  }
  return std::string(s.substr(slash + 1));
}

} // namespace detail

inline std::string LocalPathToUri(std::string_view local_path);

/// @brief Extracts the lowercase scheme prefix preceding `://`.
/// @param uri Raw or canonical URI text.
/// @return Lowercase scheme string, or empty string when `://` is absent.
inline std::string ExtractScheme(std::string_view uri) {
  const std::size_t pos = uri.find("://");
  if (pos == std::string_view::npos || pos == 0) {
    return {};
  }
  return detail::ToLowerAsciiUri(uri.substr(0, pos));
}

/// @brief Extracts the lowercase file extension (without leading dot) from a filename or URI.
///
/// Handles dot-files (for example `.gitignore` returns an empty string).
///
/// @param name_or_uri Basename, path, or URI.
/// @return Lowercase extension without `.`, or empty string when none is present.
inline std::string ExtractExtension(std::string_view name_or_uri) {
  const std::string base = detail::BasenameOfUri(name_or_uri);
  const std::size_t dot = base.rfind('.');
  if (dot == std::string::npos || dot == 0 || dot + 1 >= base.size()) {
    return {};
  }
  return detail::ToLowerAsciiUri(std::string_view(base).substr(dot + 1));
}

/// @brief Normalizes a URI string into a canonical lookup key.
///
/// Lowercases the scheme, collapses redundant path slashes, normalizes Windows drive letters,
/// and strips trailing slashes except at root paths. Bare paths without `://` are converted
/// via `LocalPathToUri()`.
///
/// @param uri Raw URI text or local path.
/// @return Canonicalized URI string.
inline std::string NormalizeUri(std::string_view uri) {
  const std::size_t pos = uri.find("://");
  if (pos == std::string_view::npos) {
    return LocalPathToUri(uri);
  }
  const std::string scheme = detail::ToLowerAsciiUri(uri.substr(0, pos));
  std::string rest(uri.substr(pos + 3));
  std::replace(rest.begin(), rest.end(), '\\', '/');

  // Split query/fragment so path normalization does not touch them.
  std::string suffix;
  const std::size_t q = rest.find_first_of("?#");
  if (q != std::string::npos) {
    suffix = rest.substr(q);
    rest.resize(q);
  }

  // Collapse repeated slashes in path part (keeping leading slash for file:/// and memory:///).
  std::string norm_rest;
  norm_rest.reserve(rest.size());
  bool prev_slash = false;
  for (const char ch : rest) {
    if (ch == '/') {
      if (!prev_slash) {
        norm_rest.push_back(ch);
      }
      prev_slash = true;
    } else {
      norm_rest.push_back(ch);
      prev_slash = false;
    }
  }

  // Canonicalize Windows drive letters `/c:/...` -> `/C:/...` inside file:// URIs.
  if (scheme == "file" && norm_rest.size() >= 3 && norm_rest[0] == '/' &&
      std::isalpha(static_cast<unsigned char>(norm_rest[1])) != 0 && norm_rest[2] == ':') {
    norm_rest[1] = static_cast<char>(std::toupper(static_cast<unsigned char>(norm_rest[1])));
  }

  while (norm_rest.size() > 1 && norm_rest.back() == '/') {
    // Keep root slash `/` or `/C:/`.
    if (norm_rest.size() == 4 && norm_rest[0] == '/' && norm_rest[2] == ':') {
      break;
    }
    norm_rest.pop_back();
  }

  return scheme + "://" + norm_rest + suffix;
}

/// @brief Converts a local filesystem path into a canonical `file://` URI.
/// @param local_path Native POSIX or Windows path.
/// @return Canonical `file://` URI string.
inline std::string LocalPathToUri(std::string_view local_path) {
  std::string p(local_path);
  std::replace(p.begin(), p.end(), '\\', '/');
  if (p.empty()) {
    return "file:///";
  }
  if (p.size() >= 2 && std::isalpha(static_cast<unsigned char>(p[0])) != 0 && p[1] == ':') {
    p[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(p[0])));
    return NormalizeUri("file:///" + p);
  }
  if (p.front() == '/') {
    return NormalizeUri("file://" + p);
  }
  return NormalizeUri("file:///" + p);
}

/// @brief Converts a `file://` URI back into a native local filesystem path.
/// @param uri Canonical or raw URI string.
/// @return Native local path, or `std::nullopt` for non-`file://` schemes.
inline std::optional<std::string> UriToLocalPath(std::string_view uri) {
  const std::string norm = NormalizeUri(uri);
  constexpr std::string_view kPrefix = "file://";
  if (!norm.starts_with(kPrefix)) {
    return std::nullopt;
  }
  std::string path = norm.substr(kPrefix.size());
  const std::size_t q = path.find_first_of("?#");
  if (q != std::string::npos) {
    path.resize(q);
  }
  if (path.size() >= 3 && path[0] == '/' && std::isalpha(static_cast<unsigned char>(path[1])) != 0 &&
      path[2] == ':') {
    path.erase(path.begin());
  }
  return path;
}

} // namespace huxerui::ide

#endif // HUXERUI_IDE_URI_H
