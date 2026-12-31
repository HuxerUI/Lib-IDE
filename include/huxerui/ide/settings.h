#pragma once

/// @file
/// @brief Extensible, categorized, hierarchical Settings schema registry and persistence engine for `HuxerUI::IDE`.
///
/// Both built-in workbench subsystems (`Appearance`, `Editor`, `Diff Viewer`, `Source Control`, `Workbench`)
/// and external `Lib-PluginKit` plugins register typed `SettingDescriptor` entries into `SettingsRegistry`.
/// Registered settings automatically appear in the searchable, two-pane hierarchical Settings editor tab
/// (`settings://preferences`), persist to `IdeStateStore`, track modified-from-default state, and broadcast
/// live change notifications to subscribers.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <huxerui/ide/storage.h>
#include <huxerui/ide/subscription.h>
#include <huxerui/resource.h>
#include <huxerui/state.h>
#include <huxerui/task.h>

namespace huxerui::ide {

namespace detail {
struct SettingsInternal;
} // namespace detail

/// @brief Value widget kind determining validation and editor control rendered in the Settings UI.
enum class SettingKind : std::uint8_t {
  /// Boolean toggle switch.
  Bool = 0,
  /// Bounded 64-bit integer stepper.
  Int = 1,
  /// Bounded floating-point stepper.
  Float = 2,
  /// String value chosen from a curated list of `SettingEnumOption` choices.
  Enum = 3,
  /// Free-form single-line UTF-8 string input.
  String = 4,
};

/// @brief Declares which setting scopes permit overrides for a `SettingDescriptor`.
enum class SettingScope : std::uint8_t {
  /// May be overridden in both global User and per-workspace scopes (default).
  Resource = 0,
  /// Restricted to the global User scope (for example UI language or keymap preset).
  Application = 1,
};

/// @brief Storage scope targeted when reading, writing, or resetting a setting override.
enum class SettingTarget : std::uint8_t {
  /// Global per-user override persisted in `IdeStateStore`.
  User = 0,
  /// Workspace-local override persisted in `<workspace>/<config_dir>/settings.json`.
  Workspace = 1,
};

/// @brief Runtime value held by a registered setting.
using SettingValue = std::variant<bool, std::int64_t, double, std::string>;

/// @brief Single selectable option for `SettingKind::Enum` descriptors.
struct SettingEnumOption {
  /// Canonical serialized string value stored when selected.
  std::string value;
  /// Concise user-facing label shown in the Settings control (literal string or `StringResource`).
  StringVariant label;
  /// Optional short helper caption explaining the option (literal string or `StringResource`).
  StringVariant description;

  bool operator==(const SettingEnumOption&) const = default;
};

/// @brief Metadata for a top-level Settings category (ordering, icon, and localized display title).
///
/// Built-in categories (`"Appearance"`, `"Keymap"`, `"Editor"`, etc.) are registered automatically.
/// Host applications may register custom categories via `SettingsRegistry::RegisterCategory()`.
/// Unregistered category identifiers referenced by `SettingDescriptor::category` still appear
/// automatically using their identifier as the fallback title and a default `"sliders"` icon.
struct SettingCategoryDescriptor {
  /// Stable canonical category identifier referenced by `SettingDescriptor::category` and `OpenSettingsTab()`.
  std::string id;
  /// User-facing category title shown in the Settings navigation rail (literal string or `StringResource`).
  StringVariant title;
  /// Optional logical icon identifier resolved by `IdeRuntime::ResolveIcon()` (defaults to `"sliders"` when empty).
  std::string icon_id;
  /// Relative ordering weight in the Settings navigation rail (lower appears first; default `200`).
  std::int32_t order = 200;

  bool operator==(const SettingCategoryDescriptor&) const = default;
};

/// @brief Schema descriptor for one built-in or plugin-contributed IDE setting.
///
/// Settings are organized hierarchically into `category` (top-level canonical navigation key,
/// such as `"Editor"` or `"Extensions"`) and `subcategory` (second-level section header,
/// literal string or `StringResource`, empty for the category's default general section).
///
/// @code{.cpp}
/// runtime->Settings()->Register(SettingDescriptor{
///     .id = "plugin.clice.inlayHints",
///     .category = "Extensions",
///     .subcategory = "Clice C++",
///     .title = "Inlay Type Hints",
///     .description = "Render deduced parameter and variable types inline.",
///     .kind = SettingKind::Bool,
///     .default_value = true,
///     .plugin_id = "clice",
/// });
/// @endcode
struct SettingDescriptor {
  /// Globally unique dot-separated identifier (for example `"editor.fontSize"`).
  std::string id;
  /// Top-level canonical category identifier (for example `"Editor"`, `"Keymap"`, `"Extensions"`).
  std::string category;
  /// Second-level grouping header inside `category` (literal string or `StringResource`; empty = default section).
  StringVariant subcategory;
  /// Human-readable setting label (literal string or localized `StringResource`).
  StringVariant title;
  /// Multi-word explanation displayed beneath `title` (literal string or localized `StringResource`).
  StringVariant description;
  /// Additional search keywords improving Settings search recall.
  std::vector<std::string> keywords;
  /// Value kind and corresponding Settings UI control.
  SettingKind kind = SettingKind::Bool;
  /// Default value restored by `SettingsRegistry::Reset()`.
  SettingValue default_value = false;
  /// Inclusive lower bound for `Int` / `Float` settings (when `max_value > min_value`).
  double min_value = 0.0;
  /// Inclusive upper bound for `Int` / `Float` settings (when `max_value > min_value`).
  double max_value = 0.0;
  /// Step increment for `Int` / `Float` stepper controls (default `1.0`).
  double step = 1.0;
  /// Optional display unit suffix for numeric controls (for example `"px"`, `"x"`, `"ms"`).
  std::string unit;
  /// Allowed options when `kind == SettingKind::Enum`.
  std::vector<SettingEnumOption> enum_options;
  /// Owning plugin identifier (`""` for built-in core settings).
  std::string plugin_id;
  /// Permitted override scopes (`Resource` allows both User and Workspace; `Application` is User-only).
  SettingScope scope = SettingScope::Resource;
  /// Relative ordering weight within the same `(category, subcategory)` group (lower appears first).
  std::int32_t order = 100;

  bool operator==(const SettingDescriptor&) const = default;
};

/// @brief Hierarchical summary of a top-level Settings category for left-rail navigation rendering.
struct SettingCategoryInfo {
  /// Canonical category identifier (for example `"Editor"`, `"Diff Viewer"`, `"Extensions"`).
  std::string id;
  /// User-facing category title (from `SettingCategoryDescriptor::title`, falling back to `id`).
  StringVariant title;
  /// Logical icon identifier for the navigation rail (defaults to `"sliders"`).
  std::string icon_id;
  /// Ordered distinct subcategory titles inside this category (`StringVariant{}` represents the default section).
  std::vector<StringVariant> subcategories;
  /// Total number of settings registered under this category.
  std::size_t total_count = 0;
  /// Number of settings in this category currently modified away from their defaults.
  std::size_t modified_count = 0;
  /// `true` when every setting in this category was contributed by external plugins.
  bool is_plugin_category = false;

  bool operator==(const SettingCategoryInfo&) const = default;
};

/// @brief Thread-safe, reactive, persistent registry of categorized built-in and plugin IDE settings.
///
/// Built-in workbench services and external plugins register typed `SettingDescriptor` schemas here.
/// Mutations validate/clamp values, notify matching subscribers, increment `ObservableRevision()`,
/// and asynchronously persist overrides to the attached `IdeStateStore` when bound.
class SettingsRegistry final {
public:
  /// @brief Constructs a settings registry with optional persistent storage and async write scope.
  /// @param store Optional shared `IdeStateStore` used to persist and hydrate setting overrides.
  /// @param task_scope Optional `TaskScope` used to launch background preference writes.
  explicit SettingsRegistry(std::shared_ptr<IdeStateStore> store = nullptr,
      std::optional<TaskScope> task_scope = std::nullopt);
  SettingsRegistry(const SettingsRegistry&) = delete;
  SettingsRegistry& operator=(const SettingsRegistry&) = delete;
  ~SettingsRegistry();

  // Schema Registration (Core & Plugin Extensibility)

  /// @brief Registers or replaces metadata (localized title, icon, sort order) for a top-level Settings category.
  /// @param descriptor Category metadata keyed by `descriptor.id` (must be non-empty).
  void RegisterCategory(SettingCategoryDescriptor descriptor);

  /// @brief Removes explicit metadata for `category_id` (existing settings keep appearing under fallback defaults).
  /// @param category_id Canonical category identifier.
  /// @return `true` if explicit metadata for `category_id` existed and was removed.
  bool UnregisterCategory(std::string_view category_id);

  /// @brief Registers or replaces a setting schema descriptor.
  /// @param descriptor Complete schema definition (`id` must be non-empty).
  void Register(SettingDescriptor descriptor);

  /// @brief Unregisters a single setting descriptor by identifier (preserves stored override if re-registered).
  /// @param id Canonical setting identifier.
  /// @return `true` if a descriptor with `id` existed and was removed.
  bool Unregister(std::string_view id);

  /// @brief Unregisters every setting contributed by `plugin_id` (invoked on plugin unload).
  /// @param plugin_id Non-empty plugin identifier matching `SettingDescriptor::plugin_id`.
  /// @return Number of descriptors removed.
  std::size_t UnregisterPlugin(std::string_view plugin_id);

  /// @brief Looks up a registered schema descriptor by identifier.
  /// @param id Canonical setting identifier.
  /// @return Copy of the descriptor, or `std::nullopt` if unregistered.
  std::optional<SettingDescriptor> FindDescriptor(std::string_view id) const;

  /// @brief Returns all registered setting descriptors ordered by category, subcategory, and `order`.
  /// @return Ordered descriptor list.
  std::vector<SettingDescriptor> AllDescriptors() const;

  /// @brief Computes the ordered hierarchy of top-level categories and subcategories with live counts.
  /// @param target Optional scope used for `modified_count` and scope filtering (`std::nullopt` = merged effective state).
  /// @return Ordered list of `SettingCategoryInfo`.
  std::vector<SettingCategoryInfo> Categories(std::optional<SettingTarget> target = std::nullopt) const;

  /// @brief Filters registered descriptors by case-insensitive substring query and optional modified-only flag.
  /// @param query Search string matched against title, description, id, category, subcategory, plugin_id, and keywords.
  /// @param modified_only When `true`, returns only settings modified in `target` (or overall when `target` is omitted).
  /// @param target Optional scope restricting scope eligibility and modified filtering.
  /// @return Matching descriptors in stable display order.
  std::vector<SettingDescriptor> Search(std::string_view query, bool modified_only = false,
      std::optional<SettingTarget> target = std::nullopt) const;

  // Typed Value Read / Write / Reset

  /// @brief Reports whether a workspace folder is currently bound for workspace-scoped overrides.
  /// @return `true` when `SettingTarget::Workspace` writes are enabled.
  bool HasWorkspaceScope() const;

  /// @brief Returns the active value of `id` for `target` (default `std::nullopt` = merged Workspace > User > Default).
  ///
  /// Passing `SettingTarget::User` returns `User > Default` (ignoring Workspace overrides).
  /// Passing `SettingTarget::Workspace` returns `Workspace > User > Default`.
  ///
  /// @param id Canonical setting identifier.
  /// @param target Optional evaluation scope (`std::nullopt` = effective merged value).
  /// @return Active `SettingValue`, or `std::nullopt` if `id` is unregistered.
  std::optional<SettingValue> Get(std::string_view id, std::optional<SettingTarget> target = std::nullopt) const;

  /// @brief Reports whether an explicit override is stored in `target` for `id`.
  /// @param id Canonical setting identifier.
  /// @param target Scope to inspect (`User` or `Workspace`).
  /// @return `true` when `target` holds an explicit override entry for `id`.
  bool HasOverride(std::string_view id, SettingTarget target) const;

  /// @brief Reads a boolean setting value, returning `fallback` when absent or of a different type.
  bool GetBool(std::string_view id, bool fallback = false) const;
  /// @brief Reads an integer setting value, returning `fallback` when absent or of a different type.
  std::int64_t GetInt(std::string_view id, std::int64_t fallback = 0) const;
  /// @brief Reads a floating-point setting value, returning `fallback` when absent or of a different type.
  double GetFloat(std::string_view id, double fallback = 0.0) const;
  /// @brief Reads a string or enum setting value, returning `fallback` when absent or of a different type.
  std::string GetString(std::string_view id, std::string fallback = {}) const;

  /// @brief Updates `id` to `value` in `target` (clamping numeric bounds and validating enum options), persists, and notifies listeners.
  ///
  /// Writing to `SettingTarget::Workspace` returns `false` when no workspace is open or the descriptor has
  /// `SettingScope::Application`.
  ///
  /// @param id Canonical setting identifier.
  /// @param value Target value matching the registered `SettingKind`.
  /// @param target Scope to modify (`User` by default, or `Workspace`).
  /// @return `true` if `id` is registered, permitted in `target`, and `value` matched its kind.
  bool Set(std::string_view id, SettingValue value, SettingTarget target = SettingTarget::User);

  /// @brief Clears the override for `id` in `target` and notifies listeners if the effective value changed.
  /// @param id Canonical setting identifier.
  /// @param target Scope to reset (`User` by default, or `Workspace`).
  /// @return `true` if an override existed in `target` and was cleared.
  bool Reset(std::string_view id, SettingTarget target = SettingTarget::User);

  /// @brief Resets all modified settings belonging to `category` in `target`.
  /// @param category Top-level category identifier.
  /// @param target Scope to reset (`User` by default, or `Workspace`).
  /// @return Number of settings reset.
  std::size_t ResetCategory(std::string_view category, SettingTarget target = SettingTarget::User);

  /// @brief Resets every modified setting across all categories in `target`.
  /// @param target Scope to reset (`User` by default, or `Workspace`).
  /// @return Number of settings reset.
  std::size_t ResetAll(SettingTarget target = SettingTarget::User);

  /// @brief Reports whether `id` is modified in `target` (or overall when `target` is omitted).
  /// @param id Canonical setting identifier.
  /// @param target Optional scope to check (`std::nullopt` = effective value differs from default or overridden in workspace).
  /// @return `true` when modified.
  bool IsModified(std::string_view id, std::optional<SettingTarget> target = std::nullopt) const;

  /// @brief Returns the total number of settings modified in `target` (or overall when `target` is omitted).
  /// @param target Optional scope to count.
  /// @return Count of modified settings.
  std::size_t ModifiedCount(std::optional<SettingTarget> target = std::nullopt) const;

  // Persistence & Change Subscriptions

  /// @brief Hydrates all registered settings from the configured `IdeStateStore` asynchronously.
  /// @return Lazy `Task` completing once stored overrides have been applied and listeners notified.
  Task<void> LoadFromStoreAsync();

  /// @brief Subscribes to value changes for a single setting `id`, or all settings when `id` is empty.
  /// @param id Target setting identifier, or empty `""` for wildcard subscription.
  /// @param listener Callback invoked synchronously with `(id, new_value)`.
  /// @return Move-only `IdeSubscription` controlling listener lifetime.
  IdeSubscription Subscribe(std::string id, std::function<void(const std::string&, const SettingValue&)> listener);

  /// @brief Observable revision counter bumped on every schema registration or value mutation.
  /// @return Reactive `State<std::uint64_t>` for Settings UI recomposition.
  State<std::uint64_t> ObservableRevision() const;

private:
  friend struct detail::SettingsInternal;
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

} // namespace huxerui::ide
