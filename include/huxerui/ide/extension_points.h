#pragma once
#ifndef HUXERUI_IDE_EXTENSION_POINTS_H
#define HUXERUI_IDE_EXTENSION_POINTS_H

/// @file
/// @brief Unified compile-time `ExtensionPoint<T>` declarations and namespace customization helper.
///
/// Centralizes all seven `Lib-IDE` extension point identifiers (`ProjectSystems`, `LanguageProviders`,
/// `LspServerProviders`, `DebugProviders`, `TestProviders`, `DocumentViewProviders`, and
/// `ToolPanelProviders`) using forward-declared contract interfaces so both headless-only plugins
/// (`<huxerui/ide/contracts.bindings.h>`) and UI plugins (`<huxerui/ide/ui_contracts.bindings.h>`)
/// share one header without pulling `<huxerui/view.h>` into headless targets.
///
/// Upper-layer hosts that configure `IdeOptions::plugin_extension_namespace` (for example `"nib"`)
/// can expose branded extension points to their plugins via `sdk::ExtensionPointsFor<"nib">`.
///
/// @see huxerui/ide/contracts.h
/// @see huxerui/ide/ui_contracts.h

#include <array>
#include <cstddef>
#include <string_view>

#include <huxerui/ide/detail/contract_macros.h>

namespace huxerui::ide::sdk {

class LanguageProvider;
class LspServerProvider;
class ProjectSystem;
class DebugProvider;
class TestProvider;
class ProjectTemplateProvider;
class DocumentViewProvider;
class ToolPanelProvider;

/// @brief Default reverse-DNS namespace prefix for `Lib-IDE` extension points (`"huxerui.ide"`).
inline constexpr std::string_view kDefaultExtensionPointNamespace = "huxerui.ide";

namespace detail {

/// @brief Compile-time fixed string literal enabling non-type template parameter namespace prefixes.
template <std::size_t N>
struct FixedExtensionNamespace {
  static_assert(N >= 2, "Extension point namespace prefix must be non-empty");
  char data[N]{};
  static constexpr std::size_t size = N - 1;

  constexpr FixedExtensionNamespace(const char (&str)[N]) noexcept {
    for (std::size_t i = 0; i < N; ++i) {
      data[i] = str[i];
    }
  }
};

/// @brief Produces static-storage null-terminated `"<Prefix>.<Suffix>"` extension point identifiers.
template <FixedExtensionNamespace Prefix, FixedExtensionNamespace Suffix>
struct JoinedExtensionPointId {
  static constexpr std::size_t kTrimmedPrefix =
      (Prefix.size > 0 && Prefix.data[Prefix.size - 1] == '.') ? (Prefix.size - 1) : Prefix.size;
  static constexpr std::size_t kLength = kTrimmedPrefix + 1 + Suffix.size;
  static constexpr auto kStorage = []() constexpr {
    std::array<char, kLength + 1> buf{};
    for (std::size_t i = 0; i < kTrimmedPrefix; ++i) {
      buf[i] = Prefix.data[i];
    }
    buf[kTrimmedPrefix] = '.';
    for (std::size_t i = 0; i < Suffix.size; ++i) {
      buf[kTrimmedPrefix + 1 + i] = Suffix.data[i];
    }
    buf[kLength] = '\0';
    return buf;
  }();
  static constexpr std::string_view kView{kStorage.data(), kLength};
};

} // namespace detail

/// @brief Unified compile-time extension point table for any host-defined namespace prefix.
///
/// Upper-layer hosts that configure `IdeOptions::plugin_extension_namespace` (for example `"nib"`)
/// expose branded extension points to both headless and UI plugins from this single template:
/// @code{.cpp}
/// using NibPoints = huxerui::ide::sdk::ExtensionPointsFor<"nib">;
/// // NibPoints::ProjectSystems.id     == "nib.project-systems"
/// // NibPoints::ToolPanelProviders.id == "nib.tool-panel-providers"
/// @endcode
template <detail::FixedExtensionNamespace Prefix>
struct ExtensionPointsFor {
  static constexpr ExtensionPoint<LanguageProvider> LanguageProviders{
      detail::JoinedExtensionPointId<Prefix, "language-providers">::kView};
  static constexpr ExtensionPoint<LspServerProvider> LspServerProviders{
      detail::JoinedExtensionPointId<Prefix, "lsp-server-providers">::kView};
  static constexpr ExtensionPoint<ProjectSystem> ProjectSystems{
      detail::JoinedExtensionPointId<Prefix, "project-systems">::kView};
  static constexpr ExtensionPoint<DebugProvider> DebugProviders{
      detail::JoinedExtensionPointId<Prefix, "debug-providers">::kView};
  static constexpr ExtensionPoint<TestProvider> TestProviders{
      detail::JoinedExtensionPointId<Prefix, "test-providers">::kView};
  static constexpr ExtensionPoint<ProjectTemplateProvider> ProjectTemplateProviders{
      detail::JoinedExtensionPointId<Prefix, "project-template-providers">::kView};
  static constexpr ExtensionPoint<DocumentViewProvider> DocumentViewProviders{
      detail::JoinedExtensionPointId<Prefix, "document-view-providers">::kView};
  static constexpr ExtensionPoint<ToolPanelProvider> ToolPanelProviders{
      detail::JoinedExtensionPointId<Prefix, "tool-panel-providers">::kView};
};

/// @brief Default extension point identifier for registering `LanguageProvider` contributions.
inline constexpr ExtensionPoint<LanguageProvider> LanguageProviders =
    ExtensionPointsFor<"huxerui.ide">::LanguageProviders;

/// @brief Default extension point identifier for registering `LspServerProvider` contributions.
inline constexpr ExtensionPoint<LspServerProvider> LspServerProviders =
    ExtensionPointsFor<"huxerui.ide">::LspServerProviders;

/// @brief Default extension point identifier for registering `ProjectSystem` contributions.
inline constexpr ExtensionPoint<ProjectSystem> ProjectSystems =
    ExtensionPointsFor<"huxerui.ide">::ProjectSystems;

/// @brief Default extension point identifier for registering `DebugProvider` contributions.
inline constexpr ExtensionPoint<DebugProvider> DebugProviders =
    ExtensionPointsFor<"huxerui.ide">::DebugProviders;

/// @brief Default extension point identifier for registering `TestProvider` contributions.
inline constexpr ExtensionPoint<TestProvider> TestProviders =
    ExtensionPointsFor<"huxerui.ide">::TestProviders;

/// @brief Default extension point identifier for registering `ProjectTemplateProvider` contributions.
inline constexpr ExtensionPoint<ProjectTemplateProvider> ProjectTemplateProviders =
    ExtensionPointsFor<"huxerui.ide">::ProjectTemplateProviders;

/// @brief Default extension point identifier for registering `DocumentViewProvider` contributions.
inline constexpr ExtensionPoint<DocumentViewProvider> DocumentViewProviders =
    ExtensionPointsFor<"huxerui.ide">::DocumentViewProviders;

/// @brief Default extension point identifier for registering `ToolPanelProvider` contributions.
inline constexpr ExtensionPoint<ToolPanelProvider> ToolPanelProviders =
    ExtensionPointsFor<"huxerui.ide">::ToolPanelProviders;

} // namespace huxerui::ide::sdk

#endif // HUXERUI_IDE_EXTENSION_POINTS_H
