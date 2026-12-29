#pragma once

/// @file
/// @brief Centralized HuxerUI string resource localization helpers for `Lib-IDE`.
///
/// Uses `UseString()` inside composable UI scopes (reacting automatically to `Locale` overrides
/// from `ProvideEnvironment()` or OS locale changes) and `Resources::GetString()` outside
/// composition, with safe fallback in bare non-packaged unit tests.

#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <huxerui/app.h>
#include <huxerui/ide/app.h>
#include <huxerui/resource.h>
#include <huxerui_ide_resources.h>

namespace huxerui::ide::ui {

/// Returns an explicit `Locale` override when `appearance.language` is not `"auto"`.
inline std::optional<Locale> ResolveConfiguredLocale(const IdeRuntime* runtime) {
  if (!runtime || !runtime->Settings()) {
    return std::nullopt;
  }
  const std::string lang = runtime->Settings()->GetString("appearance.language", "auto");
  if (lang.empty() || lang == "auto") {
    return std::nullopt;
  }
  try {
    return Locale::FromLanguageTag(lang);
  } catch (...) {
    return std::nullopt;
  }
}

/// Resolves a packaged string resource inside a `[[huxerui::composable]]` function.
inline std::string UseIdeString(StringResource resource, std::string_view fallback_en) {
  try {
    return UseString(resource);
  } catch (...) {
    return std::string(fallback_en);
  }
}

/// Resolves a formatted `StringVariant` inside a `[[huxerui::composable]]` function.
inline std::string UseIdeFormat(StringVariant value, std::string_view fallback_en) {
  try {
    return UseString(std::move(value));
  } catch (...) {
    return std::string(fallback_en);
  }
}

/// Resolves any descriptor `StringVariant` (literal string or `StringResource`) inside composition,
/// falling back to `fallback` when the resource package is unavailable.
inline std::string UseIdeText(const StringVariant& value, std::string_view fallback = {}) {
  if (value == StringVariant{}) {
    return std::string(fallback);
  }
  try {
    return UseString(value);
  } catch (...) {
    return std::string(fallback);
  }
}

/// Resolves the default-locale (`en`) text of a `StringVariant` for bilingual search matching.
inline std::string GetIdeDefaultText(const StringVariant& value) {
  if (value == StringVariant{}) {
    return {};
  }
  try {
    if (const auto resources = UseService<Resources>()) {
      ResourceConfiguration cfg = resources->Configuration();
      cfg.locale = Locale::Default();
      return resources->GetString(value, cfg);
    }
  } catch (...) {
  }
  return {};
}

/// Resolves a packaged string resource outside composition (status messages, command handlers).
inline std::string GetIdeString(const IdeRuntime* runtime, StringResource resource, std::string_view fallback_en) {
  try {
    if (const auto resources = UseService<Resources>()) {
      if (const auto loc = ResolveConfiguredLocale(runtime)) {
        ResourceConfiguration cfg = resources->Configuration();
        cfg.locale = *loc;
        return resources->GetString(resource, cfg);
      }
      return resources->GetString(resource);
    }
  } catch (...) {
  }
  return std::string(fallback_en);
}

/// Resolves a formatted `StringVariant` outside composition (status messages, command handlers).
inline std::string GetIdeFormat(const IdeRuntime* runtime, StringVariant value, std::string_view fallback_en) {
  try {
    if (const auto resources = UseService<Resources>()) {
      if (const auto loc = ResolveConfiguredLocale(runtime)) {
        ResourceConfiguration cfg = resources->Configuration();
        cfg.locale = *loc;
        return resources->GetString(value, cfg);
      }
      return resources->GetString(value);
    }
  } catch (...) {
  }
  return std::string(fallback_en);
}

/// Resolves a registered panel's display title from `PanelDescriptor::title`.
inline std::string UseIdePanelTitle(const PanelRegistration& reg) {
  return UseIdeText(reg.descriptor.title, reg.descriptor.id);
}

} // namespace huxerui::ide::ui
