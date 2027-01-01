#pragma once

/// @file
/// @brief Domain-agnostic project template registry and creation service (`ProjectTemplateManager`).
///
/// Aggregates `sdk::ProjectTemplateProvider` contributions (host-registered or loaded via
/// `Lib-PluginKit` plugins), resolves localized template schemas, streams creation output logs,
/// supports cooperative cancellation, and exposes reactive state for the New Project Wizard UI.
///
/// @see huxerui/ide/contracts.h
/// @see huxerui/ide/extension_points.h
/// @see huxerui/ide/app.h

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <huxerui/ide/contracts.h>
#include <huxerui/ide/types.h>
#include <huxerui/resource.h>
#include <huxerui/state.h>
#include <huxerui/task.h>

namespace huxerui::ide {

namespace detail {
struct ProjectTemplateInternal;
}

/// @brief Static metadata describing a registered `sdk::ProjectTemplateProvider`.
struct ProjectTemplateProviderDescriptor {
  /// Stable unique provider identifier (for example `"nib.mcpp.templates"`, `"nib.huxerui.templates"`).
  std::string provider_id;
  /// User-facing provider display name.
  std::string display_name;
  /// Priority ordering used as tie-breaker across providers (higher appears first).
  std::int32_t priority = 50;
  /// Optional owning plugin identifier enabling bulk cleanup via `UnregisterPlugin()`.
  std::string plugin_id;
  /// Optional packaged brand icon resolved from the owning plugin manifest (`ImageAsset` or `VectorAsset`).
  std::optional<ImageVariant> plugin_icon;

  bool operator==(const ProjectTemplateProviderDescriptor&) const = default;
};

/// @brief Aggregated template entry surfaced to the New Project Wizard UI.
struct ResolvedProjectTemplate {
  /// Provider-qualified unique template key (`"<provider_id>::<descriptor.id>"`).
  std::string key;
  /// Originating `ProjectTemplateProviderDescriptor::provider_id`.
  std::string provider_id;
  /// Originating `ProjectTemplateProviderDescriptor::display_name`.
  std::string provider_display_name;
  /// Optional owning plugin identifier.
  std::string plugin_id;
  /// Optional owning plugin brand icon asset.
  std::optional<ImageVariant> plugin_icon;
  /// Provider priority used for secondary sorting.
  std::int32_t provider_priority = 50;
  /// Template metadata and dynamic option schema returned by the provider.
  sdk::ProjectTemplateDescriptor descriptor;

  bool operator==(const ResolvedProjectTemplate&) const = default;
};

/// @brief Immutable observable snapshot published by `ProjectTemplateManager` for the New Project Wizard.
struct ProjectTemplateManagerSnapshot {
  /// `true` when at least one `ProjectTemplateProvider` is registered (controls UI entry visibility).
  bool has_providers = false;
  /// `true` while `RefreshTemplatesAsync()` is querying registered providers.
  bool loading = false;
  /// `true` while `CreateProjectAsync()` is generating a new project.
  bool creating = false;
  /// Locale tag used for the latest `RefreshTemplatesAsync()` call.
  std::string loaded_locale_tag;
  /// Ordered list of discovered templates across all registered providers.
  std::vector<ResolvedProjectTemplate> templates;
  /// Streaming stdout/stderr output lines from the active or most recent creation run.
  std::vector<std::string> log_lines;
  /// Concise latest status or error summary.
  std::string status_message;
  /// Last creation result when available.
  std::optional<sdk::CreateProjectResult> last_result;
  /// Monotonic snapshot revision counter.
  std::uint64_t revision = 0;

  bool operator==(const ProjectTemplateManagerSnapshot&) const = default;
};

/// @brief Coordinates `sdk::ProjectTemplateProvider` discovery, creation streaming, and cancellation.
class ProjectTemplateManager final {
public:
  ProjectTemplateManager();
  ProjectTemplateManager(const ProjectTemplateManager&) = delete;
  ProjectTemplateManager& operator=(const ProjectTemplateManager&) = delete;
  ~ProjectTemplateManager();

  // Provider Registration

  /// @brief Registers or replaces a `sdk::ProjectTemplateProvider` keyed by `descriptor.provider_id`.
  /// @param descriptor Provider metadata and optional owning plugin ID / icon.
  /// @param provider Shared `sdk::ProjectTemplateProvider` implementation (ignored when null).
  void RegisterProvider(ProjectTemplateProviderDescriptor descriptor,
      std::shared_ptr<sdk::ProjectTemplateProvider> provider);

  /// @brief Unregisters a provider by `provider_id` and removes its cached templates.
  /// @param provider_id Stable provider identifier.
  /// @return `true` if a provider was removed.
  bool UnregisterProvider(std::string_view provider_id);

  /// @brief Unregisters all providers owned by `plugin_id`.
  /// @param plugin_id Owning plugin identifier.
  /// @return Number of providers removed.
  std::size_t UnregisterPlugin(std::string_view plugin_id);

  /// @brief Returns metadata for all registered providers sorted by descending priority.
  std::vector<ProjectTemplateProviderDescriptor> RegisteredProviders() const;

  /// @brief Reports whether at least one provider is currently registered.
  bool HasProviders() const;

  // Template Discovery & Project Creation

  /// @brief Queries all registered providers to list localized project templates.
  /// @param locale_tag BCP-47 locale tag (for example `"zh-CN"` or `"en"`).
  /// @return Lazy `Task` resolving to the updated `ProjectTemplateManagerSnapshot`.
  Task<ProjectTemplateManagerSnapshot> RefreshTemplatesAsync(std::string locale_tag = {});

  /// @brief Invokes the provider owning `template_key` to generate a new project with streaming logs.
  /// @param template_key Provider-qualified `ResolvedProjectTemplate::key` (`"<provider_id>::<template_id>"`).
  /// @param request Creation parameters (if `request.template_id` is empty, extracted from `template_key`).
  /// @return Lazy `Task` resolving to `sdk::CreateProjectResult`.
  Task<sdk::CreateProjectResult> CreateProjectAsync(std::string template_key, sdk::CreateProjectRequest request);

  /// @brief Requests cooperative cancellation of the currently running project creation, if any.
  void StopActiveCreation();

  /// @brief Clears captured creation log lines and `last_result`.
  void ClearCreationLog();

  // Reactive Snapshot Queries

  /// @brief Returns a thread-safe copy of the latest `ProjectTemplateManagerSnapshot`.
  ProjectTemplateManagerSnapshot Snapshot() const;

  /// @brief Returns the reactive `State<ProjectTemplateManagerSnapshot>` observed by workbench UI.
  State<ProjectTemplateManagerSnapshot> ObservableSnapshot() const;

private:
  friend struct detail::ProjectTemplateInternal;
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

} // namespace huxerui::ide
