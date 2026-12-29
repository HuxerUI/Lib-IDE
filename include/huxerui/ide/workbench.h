#pragma once

/// @file
/// @brief Workbench UI registries (`PanelRegistry`, `DocumentViewRegistry`), `WorkbenchController`, and `IdeWorkbench()`.
///
/// Provides the declarative, six-platform adaptive workbench layer:
/// - `PanelRegistry`: dockable `Left` / `Right` / `Bottom` / `Float` tool panels with lazy
///   mounting and strict zero-footprint collapse on empty edges.
/// - `DocumentViewRegistry`: extension- and scheme-matched custom document viewers (Markdown
///   split preview, side-by-side Diff editor, Diagram, PDF, or `RemoteRender` previews).
/// - `WorkbenchController`: thread-safe getters/setters paired with fine-grained `State<T>`
///   observables so UI panels, tabs, overlays, and status bar recompose independently.
/// - `IdeWorkbench()`: adaptive root composable adapting automatically across Expanded (Desktop),
///   Medium (Tablet), and Compact (Mobile) viewport classes.
///
/// @see huxerui/ide/app.h
/// @see huxerui/ide/types.h
/// @see huxerui/ide/ui_contracts.h

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <huxerui/ide/types.h>
#include <huxerui/resource.h>
#include <huxerui/state.h>
#include <huxerui/view.h>

namespace huxerui::ide {

class IdeRuntime;

/// @brief Display mode for documents providing both source editing and a custom `DocumentViewRegistry` viewer.
enum class DocumentViewMode : std::uint8_t {
  /// Plain source code editor only.
  Source = 0,
  /// Side-by-side split view showing the source editor alongside the custom preview.
  Split = 1,
  /// Custom preview view only.
  Preview = 2,
};

/// @brief Input specification for opening or updating a two-way Diff document tab (`diff://` scheme).
struct DiffSessionRequest {
  /// Optional stable synthetic URI (for example `"diff://git/src/main.cpp"`); auto-generated when empty.
  std::string uri;
  /// Display tab title (for example `"main.cpp (HEAD <-> Working Tree)"`).
  std::string title;
  /// Canonical lowercase language identifier used for syntax highlighting in both panes.
  std::string language_id = "plaintext";
  /// Left (baseline / original) UTF-8 document text.
  std::string original_text;
  /// Right (modified / target) UTF-8 document text.
  std::string modified_text;
  /// Optional canonical URI of the editable backing file when saving edits from the modified pane.
  std::string modified_target_uri;
  /// `true` to keep the modified pane read-only; `false` to permit editing the right-hand buffer.
  bool modified_read_only = true;
};

/// @brief Docking edge or floating region hosting tool panel contributions.
enum class PanelZone : std::uint8_t {
  /// Primary left sidebar (maps to `StartDrawer` on Compact/Medium viewports).
  Left = 0,
  /// Secondary right sidebar (occupies strictly 0 dp when no panels are assigned).
  Right = 1,
  /// Bottom panel region (maps to a bottom tool sheet on Compact mobile viewports).
  Bottom = 2,
  /// Floating utility window or overlay (degrades to Bottom when unsupported).
  Float = 3,
};

/// @brief Logical grouping section within a vertical desktop Activity Rail.
enum class PanelRailSection : std::uint8_t {
  /// High-frequency workspace panels pinned at the top of the Activity Rail (Explorer, Search, Git, Outline).
  Primary = 0,
  /// Secondary utility or host management panels pinned to the bottom of the Left Activity Rail (e.g. Extensions).
  Utility = 1,
};

/// @brief Metadata describing a dockable tool panel registered in `PanelRegistry`.
struct PanelDescriptor {
  /// Stable unique panel identifier (for example `"ide.explorer"`, `"ide.terminal"`, `"ide.git"`).
  std::string id;
  /// User-facing panel title displayed in headers, tabs, and tooltips (literal string or `StringResource`).
  StringVariant title;
  /// Logical icon identifier resolved by the host icon registry (for example `"explorer"`, `"search"`).
  std::string icon_id;
  /// Optional packaged raster/vector icon asset overriding `icon_id` (rendered untinted in the Activity Rail).
  std::optional<ImageVariant> icon;
  /// Preferred docking zone when first registered.
  PanelZone preferred_zone = PanelZone::Left;
  /// Permitted docking zones the user may relocate this panel into at runtime.
  std::vector<PanelZone> allowed_zones = {PanelZone::Left, PanelZone::Right, PanelZone::Bottom};
  /// Whether the panel opens automatically in a fresh workspace (`false` by default to keep empty edges 0 dp).
  bool default_visible = false;
  /// Preferred initial panel extent in logical dp (width for Left/Right, height for Bottom).
  std::int32_t preferred_extent_dp = 260;
  /// Display ordering key within a zone (lower values appear earlier; ties break by `id`).
  std::int32_t order = 100;
  /// Vertical Activity Rail placement section when docked in `PanelZone::Left`.
  PanelRailSection rail_section = PanelRailSection::Primary;

  bool operator==(const PanelDescriptor&) const = default;
};

/// @brief Matching rules and metadata describing a custom document viewer in `DocumentViewRegistry`.
struct DocumentViewDescriptor {
  /// Stable unique view provider identifier (for example `"ide.markdown.preview"`, `"ide.diff.viewer"`).
  std::string id;
  /// User-facing view title (literal string or `StringResource`); used for synthetic tabs with empty `display_name`.
  StringVariant title;
  /// Optional logical icon identifier used for synthetic document tabs (empty uses default file icons).
  std::string icon_id;
  /// Optional packaged raster/vector icon asset overriding `icon_id` in synthetic document tabs.
  std::optional<ImageVariant> icon;
  /// Matched lowercase file extensions without leading dot (for example `"md"`, `"markdown"`).
  std::vector<std::string> extensions;
  /// Matched lowercase URI schemes (for example `"diff"`, `"git"`).
  std::vector<std::string> schemes;
  /// `true` when this viewer supports side-by-side split display alongside source editing.
  bool supports_split = true;
  /// Selection priority when multiple providers match the same document (higher wins).
  std::int32_t priority = 0;

  bool operator==(const DocumentViewDescriptor&) const = default;
};

/// @brief Lazy composable factory creating a tool panel's `View` only when the panel is active and visible.
using PanelViewFactory = std::function<View(const std::shared_ptr<IdeRuntime>&)>;

/// @brief Registered tool panel metadata and lazy view factory stored in `PanelRegistry`.
struct PanelRegistration {
  /// Panel metadata (ID, localized title, icon, preferred/allowed zones, `default_visible`, extent, order).
  PanelDescriptor descriptor;
  /// Lazy `View` factory invoked only when the panel is mounted and visible.
  PanelViewFactory factory;
};

/// @brief Lazy composable factory creating a custom document viewer `View` for a matched document URI.
using DocumentViewFactory =
    std::function<View(const std::shared_ptr<IdeRuntime>&, const std::string& uri)>;

/// @brief Registered custom document viewer metadata and lazy factory stored in `DocumentViewRegistry`.
struct DocumentViewRegistration {
  /// Matching rules, localized title, icon, and capabilities (extensions, schemes, `supports_split`, priority).
  DocumentViewDescriptor descriptor;
  /// Lazy `View` factory invoked for documents matching `descriptor`.
  DocumentViewFactory factory;
};

/// @brief Thread-safe registry of dockable workbench tool panels (`Left`, `Right`, `Bottom`, `Float`).
///
/// Emits revision bumps on `ObservableRevision()` whenever panels are added or removed so
/// activity rails and edge docks recompose automatically.
class PanelRegistry final {
public:
  /// @brief Constructs an empty tool panel registry.
  PanelRegistry();
  PanelRegistry(const PanelRegistry&) = delete;
  PanelRegistry& operator=(const PanelRegistry&) = delete;
  ~PanelRegistry();

  /// @brief Registers or replaces a tool panel contribution keyed by `descriptor.id`.
  /// @param descriptor Panel metadata (including localized `title` and optional custom `icon`).
  /// @param factory Lazy view builder called when the panel becomes active and visible.
  void RegisterPanel(PanelDescriptor descriptor, PanelViewFactory factory);

  /// @brief Updates the display title and optional custom icon of a registered panel in-place without unmounting it.
  /// @param panel_id Unique panel identifier.
  /// @param title Updated panel title (ignored when empty).
  /// @param icon Updated custom icon asset (replaces any previous custom icon).
  /// @return `true` if a matching panel was updated, `false` if not found.
  bool UpdatePanelPresentation(std::string_view panel_id, StringVariant title, std::optional<ImageVariant> icon);

  /// @brief Removes a registered panel by identifier.
  /// @param panel_id Unique panel identifier.
  /// @return `true` if a panel was removed, `false` if not found.
  bool UnregisterPanel(std::string_view panel_id);

  /// @brief Looks up a registered panel by identifier.
  /// @param panel_id Unique panel identifier.
  /// @return Matching `PanelRegistration`, or `std::nullopt` if unregistered.
  std::optional<PanelRegistration> Find(std::string_view panel_id) const;

  /// @brief Returns all registered panels sorted by ascending `PanelDescriptor::order`, then `id`.
  /// @return Sorted snapshot vector of all registrations.
  std::vector<PanelRegistration> AllPanels() const;

  /// @brief Returns all registered panels whose `preferred_zone` matches `zone`, sorted by order.
  /// @param zone Target docking edge.
  /// @return Sorted snapshot vector of matching registrations.
  std::vector<PanelRegistration> PanelsInZone(PanelZone zone) const;

  /// @brief Returns the reactive revision counter incremented on every registration or removal.
  /// @return Observable `State<std::uint64_t>` for UI dependency tracking.
  State<std::uint64_t> ObservableRevision() const;

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

/// @brief Thread-safe registry of custom document viewers matched by URI scheme or file extension.
///
/// Built-in viewers include Markdown live preview (`.md`, `.markdown`, `.mdx`) and the
/// side-by-side Diff editor (`diff://`). Host applications and plugins may register additional
/// viewers (such as Diagram, PDF, Image, or `Lib-RemoteRender` previews).
class DocumentViewRegistry final {
public:
  /// @brief Constructs an empty document view registry.
  DocumentViewRegistry();
  DocumentViewRegistry(const DocumentViewRegistry&) = delete;
  DocumentViewRegistry& operator=(const DocumentViewRegistry&) = delete;
  ~DocumentViewRegistry();

  /// @brief Registers or replaces a custom document viewer keyed by `descriptor.id`.
  /// @param descriptor Matching rules, localized `title`, optional custom `icon`, split support, and priority.
  /// @param factory Lazy view builder invoked for matching documents.
  void RegisterView(DocumentViewDescriptor descriptor, DocumentViewFactory factory);

  /// @brief Updates the display title and optional custom icon of a registered document view in-place.
  /// @param view_id Unique view provider identifier.
  /// @param title Updated view title (ignored when empty).
  /// @param icon Updated custom icon asset.
  /// @return `true` if a matching view was updated, `false` if not found.
  bool UpdateViewPresentation(std::string_view view_id, StringVariant title, std::optional<ImageVariant> icon);

  /// @brief Removes a registered custom document viewer by identifier.
  /// @param view_id Unique view provider identifier.
  /// @return `true` if a viewer was removed, `false` if not found.
  bool UnregisterView(std::string_view view_id);

  /// @brief Resolves the highest-priority custom viewer matching `uri` and lowercase `extension`.
  /// @param uri Canonical document URI (scheme checked case-insensitively).
  /// @param extension Lowercase file extension without leading dot.
  /// @return Highest-priority matching `DocumentViewRegistration`, or `std::nullopt` for plain code editing.
  std::optional<DocumentViewRegistration> MatchDocument(std::string_view uri, std::string_view extension) const;

  /// @brief Returns all registered custom document view providers ordered by descending priority.
  /// @return Snapshot vector of registered viewers.
  std::vector<DocumentViewRegistration> AllViews() const;

  /// @brief Returns the reactive revision counter incremented on every registration, update, or removal.
  /// @return Observable `State<std::uint64_t>` for UI dependency tracking.
  State<std::uint64_t> ObservableRevision() const;

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

/// @brief Top-level desktop menu specification registered in `MenuRegistry`.
struct MenuDescriptor {
  /// Stable lowercase menu identifier (for example `"file"`, `"edit"`, `"view"`, `"run"`, `"help"`).
  std::string id;
  /// User-facing menu title rendered in the desktop menu bar (literal string or `StringResource`).
  StringVariant title;
  /// Horizontal sort order in the desktop menu bar (ascending: File=10, Edit=20, View=30, Run=40, Help=90).
  std::int32_t order = 50;

  bool operator==(const MenuDescriptor&) const = default;
};

/// @brief Single item contributed to a top-level desktop menu via `MenuRegistry`.
struct MenuItemContribution {
  /// Optional unique item identifier within its menu (used for replacement or unregistration).
  std::string id;
  /// User-facing display label shown in the menu (literal string or `StringResource`).
  StringVariant label;
  /// Optional `CommandRegistry` command identifier executed on click (also binds its keyboard shortcut).
  std::string command_id;
  /// Optional custom action invoked when `command_id` is empty.
  std::function<void()> action;
  /// Logical section group key; adjacent items in different groups are separated automatically by dividers.
  std::string group;
  /// Sort order within `group` (ascending).
  std::int32_t order = 100;
  /// Optional `when` context expression evaluated via `CommandContext::EvaluateWhen()` (empty = always shown).
  std::string when;
  /// Optional owning plugin identifier enabling bulk cleanup via `UnregisterPlugin()`.
  std::string plugin_id;
};

/// @brief Thread-safe registry of top-level desktop menus and grouped menu items.
///
/// Built-in core and feature menus populate this registry during `IdeRuntime::Initialize()`.
/// Host applications and plugins may add custom menus (such as `"help"`) or inject items into
/// existing menus cleanly without patching `Lib-IDE` chrome sources.
class MenuRegistry final {
public:
  /// @brief Constructs an empty menu registry.
  MenuRegistry();
  MenuRegistry(const MenuRegistry&) = delete;
  MenuRegistry& operator=(const MenuRegistry&) = delete;
  ~MenuRegistry();

  /// @brief Registers or replaces a top-level menu header keyed by `menu.id`.
  void RegisterMenu(MenuDescriptor menu);

  /// @brief Removes a top-level menu header and its contributed items.
  /// @return `true` if a matching menu existed and was removed.
  bool UnregisterMenu(std::string_view menu_id);

  /// @brief Registers or replaces a menu item inside `menu_id` (creating `menu_id` only if already registered).
  void RegisterItem(std::string menu_id, MenuItemContribution item);

  /// @brief Removes a single contributed item by `item_id` from `menu_id`.
  /// @return `true` if a matching item was removed.
  bool UnregisterItem(std::string_view menu_id, std::string_view item_id);

  /// @brief Removes every menu item contributed by `plugin_id`.
  /// @return Number of removed menu items.
  std::size_t UnregisterPlugin(std::string_view plugin_id);

  /// @brief Returns all registered top-level menus sorted by ascending `order`, then `id`.
  std::vector<MenuDescriptor> AllMenus() const;

  /// @brief Returns all items registered under `menu_id` sorted by `group`, then ascending `order`, then `id`.
  std::vector<MenuItemContribution> ItemsInMenu(std::string_view menu_id) const;

  /// @brief Returns the reactive revision counter incremented whenever menus or items change.
  State<std::uint64_t> ObservableRevision() const;

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

/// @brief Structured log entry displayed in the built-in Output bottom tool panel.
struct OutputLogEntry {
  /// Monotonic sequence identifier assigned when appended.
  std::uint64_t id = 0;
  /// Local wall-clock time string (`HH:MM:SS`).
  std::string timestamp;
  /// Logical subsystem source (`"Workbench"`, `"Git"`, `"Search"`, `"File"`, etc.).
  std::string source;
  /// Human-readable log message.
  std::string message;
  /// `true` when the entry represents a warning or error condition.
  bool is_error = false;

  bool operator==(const OutputLogEntry&) const = default;
};

/// @brief Direction used when splitting an editor group into an adjacent sibling pane.
enum class EditorSplitDirection : std::uint8_t {
  Left = 0,
  Right = 1,
  Up = 2,
  Down = 3,
};

/// @brief Whether splitting duplicates the source document or moves the tab into the new group.
enum class EditorSplitMode : std::uint8_t {
  /// Opens a synchronized second view of the same document in the new split group.
  Duplicate = 0,
  /// Moves the tab into the new split group when sibling tabs remain in the source group.
  Move = 1,
};

/// @brief One recorded document coordinate entry in the workbench Back / Forward navigation stack.
struct NavigationLocation {
  /// Canonical `VirtualFile` URI of the visited document.
  std::string uri;
  /// Zero-based logical line and UTF-16 column coordinate.
  TextPosition position{};

  bool operator==(const NavigationLocation&) const = default;
};

/// @brief Active mode of the interactive symbol jump overlay.
enum class SymbolPickerMode : std::uint8_t {
  /// Symbol picker overlay is closed.
  Hidden = 0,
  /// Lists and filters symbols in the active document (`Cmd+Shift+O` / `Ctrl+Shift+O`).
  Document = 1,
  /// Searches symbols across the entire workspace via LSP `workspace/symbol` (`Cmd+T` / `Ctrl+T`).
  Workspace = 2,
};

/// @brief Single open tab instance inside an `EditorGroupSnapshot`.
struct EditorTab {
  /// Stable unique tab instance identifier within the workbench editor layout.
  std::string id;
  /// Canonical document URI displayed by this tab.
  std::string uri;

  bool operator==(const EditorTab&) const = default;
};

/// @brief Read-only snapshot of one leaf editor tab group in the workbench center area.
struct EditorGroupSnapshot {
  /// Ordered open tabs in this group.
  std::vector<EditorTab> tabs;
  /// Selected tab inside this group (empty `id` when unset).
  EditorTab active_tab;
  /// `true` when this group currently holds workbench editor focus.
  bool is_active = false;

  bool operator==(const EditorGroupSnapshot&) const = default;
};

namespace detail {
struct WorkbenchInternal;
} // namespace detail

/// @brief Reactive fine-grained UI state controller driving the six-platform adaptive `IdeWorkbench()`.
///
/// Every property exposes synchronous getters and setters backed by atomic reactive cells so
/// composable UI scopes and headless queries stay strictly consistent. Empty docking zones
/// never report visible and occupy strictly 0 dp.
class WorkbenchController final {
public:
  /// @brief Constructs a workbench controller linked to `panels`.
  /// @param panels Shared `PanelRegistry` inspected when validating panel visibility and zone moves.
  explicit WorkbenchController(std::shared_ptr<PanelRegistry> panels);
  WorkbenchController(const WorkbenchController&) = delete;
  WorkbenchController& operator=(const WorkbenchController&) = delete;
  ~WorkbenchController();

  // Docking Zones & Panels

  /// @brief Activates and reveals a registered tool panel in its effective docking zone.
  /// @param panel_id Unique identifier of a registered panel.
  /// @param toggle_if_active When `true` and `panel_id` is already active and visible, collapses its zone instead.
  void ShowPanel(std::string_view panel_id, bool toggle_if_active = false);

  /// @brief Collapses the specified docking zone to zero logical extent.
  /// @param zone Docking edge to hide.
  void HideZone(PanelZone zone);

  /// @brief Toggles visibility of the specified docking zone (no-op if no panels exist in `zone`).
  /// @param zone Docking edge to toggle.
  void ToggleZone(PanelZone zone);

  /// @brief Relocates a panel into another zone permitted by `PanelDescriptor::allowed_zones`.
  /// @param panel_id Unique identifier of the registered panel.
  /// @param target_zone Destination docking edge.
  /// @return `true` if the panel exists, permits `target_zone`, and was relocated; `false` otherwise.
  bool MovePanelToZone(std::string_view panel_id, PanelZone target_zone);

  /// @brief Returns the active docking zone currently assigned to `panel_id`.
  /// @param panel_id Unique panel identifier.
  /// @return Overridden zone if moved, otherwise `PanelDescriptor::preferred_zone` (or `PanelZone::Left`).
  PanelZone EffectiveZone(std::string_view panel_id) const;

  /// @brief Reports whether `zone` is currently visible and hosts at least one registered panel.
  /// @param zone Docking edge to inspect.
  /// @return `true` when visible and non-empty; always `false` for empty edges.
  bool IsZoneVisible(PanelZone zone) const;

  /// @brief Returns the identifier of the currently active panel inside `zone`.
  /// @param zone Docking edge to inspect.
  /// @return Active panel ID, or empty string if none is selected.
  std::string ActivePanelInZone(PanelZone zone) const;

  /// @brief Selects the active panel inside `zone` without altering desktop zone visibility.
  /// @param zone Target docking edge.
  /// @param panel_id Panel identifier to mark active.
  void SetActivePanelInZone(PanelZone zone, std::string panel_id);

  /// @brief Returns the current logical extent for `zone` (width for Left/Right, height for Bottom).
  /// @param zone Target docking edge.
  /// @return Extent in logical dp.
  float ZoneExtentDp(PanelZone zone) const;

  /// @brief Updates the logical extent for `zone`, clamped to sensible workbench bounds.
  /// @param zone Target docking edge.
  /// @param extent_dp Desired width (Left/Right) or height (Bottom) in logical dp.
  void SetZoneExtentDp(PanelZone zone, float extent_dp);

  // Document View Modes

  /// @brief Sets the display mode (`Source`, `Split`, or `Preview`) for a specific document URI.
  /// @param uri Canonical document URI.
  /// @param mode Desired `DocumentViewMode`.
  void SetDocumentViewMode(std::string_view uri, DocumentViewMode mode);

  /// @brief Reads the active display mode for a document URI.
  /// @param uri Canonical document URI.
  /// @param fallback Default mode returned when no explicit override was set for `uri`.
  /// @return Effective `DocumentViewMode`.
  DocumentViewMode GetDocumentViewMode(std::string_view uri,
      DocumentViewMode fallback = DocumentViewMode::Source) const;

  // Multi-Group Editor Splits & Tab Ordering

  /// @brief Returns ordered snapshots of all leaf editor groups (left-to-right, top-to-bottom).
  std::vector<EditorGroupSnapshot> EditorGroups() const;

  /// @brief Returns the current number of leaf editor groups (`0` when no tabs are open).
  std::size_t EditorGroupCount() const;

  /// @brief Returns the zero-based index of the focused group inside `EditorGroups()`, or `std::nullopt` when empty.
  std::optional<std::size_t> ActiveEditorGroupIndex() const;

  /// @brief Returns the tab instance ID currently holding workbench editor focus.
  /// @return Active tab instance ID, or empty string when no tabs are open.
  std::string ActiveEditorTabId() const;

  /// @brief Resolves a tab instance ID from `EditorGroups()` to its canonical document URI.
  /// @param tab_id Tab instance identifier.
  /// @return Canonical document URI, or empty string if unknown.
  std::string EditorTabUri(std::string_view tab_id) const;

  /// @brief Selects `tab_id` within its group, focuses that group, and activates its document.
  /// @param tab_id Target tab instance identifier.
  /// @return `true` if `tab_id` exists in the current layout.
  bool ActivateEditorTab(std::string_view tab_id);

  /// @brief Focuses the editor group at zero-based `group_index` and activates its selected document.
  /// @param group_index Zero-based index into `EditorGroups()`.
  /// @return `true` if `group_index` was in range.
  bool FocusEditorGroup(std::size_t group_index);

  /// @brief Splits the active (or specified) editor tab into a new sibling group in `direction`.
  /// @param direction Edge placement for the new split group.
  /// @param source_tab_id Optional tab instance ID to split (empty uses `ActiveEditorTabId()`).
  /// @param mode Whether to duplicate the document side-by-side or move the tab into the new group.
  /// @return Tab instance ID active inside the newly created split group, or empty on failure.
  std::string SplitEditor(EditorSplitDirection direction = EditorSplitDirection::Right,
      std::string_view source_tab_id = {}, EditorSplitMode mode = EditorSplitMode::Duplicate);

  /// @brief Moves a tab instance into the editor group at zero-based `target_group_index`.
  /// @param tab_id Tab instance identifier (empty uses `ActiveEditorTabId()`).
  /// @param target_group_index Zero-based destination index into `EditorGroups()`.
  /// @return `true` if the tab was moved.
  bool MoveEditorTabToGroup(std::string_view tab_id, std::size_t target_group_index);

  /// @brief Closes a single tab instance in its group, closing the underlying document only when no other group holds it.
  /// @param tab_id Tab instance identifier to close (empty closes `ActiveEditorTabId()`).
  /// @return `true` if the tab existed and was closed.
  bool CloseEditorTab(std::string_view tab_id = {});

  /// @brief Closes all tabs inside the group at zero-based `group_index`, collapsing that split pane.
  /// @param group_index Zero-based index into `EditorGroups()`.
  /// @return `true` if the group existed and was closed.
  bool CloseEditorGroup(std::size_t group_index);

  /// @brief Merges all split editor groups into a single tab group without closing open documents.
  /// @return `true` if multiple groups were merged.
  bool JoinAllEditorGroups();

  // Overlays, Mobile Sheets, Cursor & Status

  /// @brief Reports whether the Quick Open file palette overlay is open.
  /// @return `true` when Quick Open is visible.
  bool IsQuickOpenVisible() const;

  /// @brief Shows or hides the Quick Open overlay (dismisses other modal overlays when shown).
  /// @param visible `true` to open, `false` to dismiss.
  void SetQuickOpenVisible(bool visible);

  /// @brief Reports whether the Command Palette overlay is open.
  /// @return `true` when Command Palette is visible.
  bool IsCommandPaletteVisible() const;

  /// @brief Shows or hides the Command Palette overlay (dismisses other modal overlays when shown).
  /// @param visible `true` to open, `false` to dismiss.
  void SetCommandPaletteVisible(bool visible);

  /// @brief Reports whether the Medium/Compact navigation drawer is currently open.
  /// @return `true` when the mobile/tablet side drawer is open.
  bool IsCompactDrawerOpen() const;

  /// @brief Opens or closes the Medium/Compact navigation drawer.
  /// @param open `true` to open the drawer, `false` to close it.
  void SetCompactDrawerOpen(bool open);

  /// @brief Reports whether the Compact mobile bottom tool sheet is currently open.
  /// @return `true` when the bottom tool sheet is open.
  bool IsCompactBottomSheetOpen() const;

  /// @brief Opens or closes the Compact mobile bottom tool sheet.
  /// @param open `true` to show the sheet, `false` to dismiss it.
  void SetCompactBottomSheetOpen(bool open);

  /// @brief Returns the last tracked cursor coordinate of the active editor.
  /// @return Zero-based line and UTF-16 column position.
  TextPosition ActiveCursor() const;

  /// @brief Updates the active editor cursor coordinate displayed in the status bar.
  /// @param position Latest zero-based line and UTF-16 column coordinate.
  void SetActiveCursor(TextPosition position);

  /// @brief Posts a transient status message displayed in the workbench status bar.
  /// @param message Status text (literal string, `StringResource`, or `StringVariant::Format()`; empty clears).
  /// @param is_error `true` to style the message as an error/warning accent.
  void SetStatusMessage(StringVariant message, bool is_error = false);

  /// @brief Posts a transient status message paired with an inline clickable action pill in the status bar.
  ///
  /// Cleared automatically when a subsequent status message is posted or once the action is invoked.
  ///
  /// @param message Status text rendered in the status bar.
  /// @param action_label Concise button label shown beside `message` (for example `"Undo"`).
  /// @param action Callback executed when the user clicks the inline status action.
  /// @param is_error `true` to style the message as an error/warning accent.
  void SetStatusMessageWithAction(StringVariant message, StringVariant action_label, std::function<void()> action,
      bool is_error = false);

  // Find/Replace, Go-to-Line, Explorer Reveal & Output Log

  /// @brief Reports whether the floating in-editor Find / Replace bar is visible.
  /// @return `true` when open.
  bool IsFindBarVisible() const;

  /// @brief Reports whether the in-editor Find bar has its Replace row expanded.
  /// @return `true` when Replace controls are expanded.
  bool IsFindBarReplaceMode() const;

  /// @brief Shows or hides the floating in-editor Find / Replace bar.
  /// @param visible `true` to display the bar, `false` to dismiss it.
  /// @param replace_mode When `true`, expands the Replace input row alongside Find.
  void SetFindBarVisible(bool visible, bool replace_mode = false);

  /// @brief Reports whether the Go-to-Line overlay (`Ctrl+G`) is open.
  /// @return `true` when visible.
  bool IsGotoLineVisible() const;

  /// @brief Shows or hides the Go-to-Line overlay (dismisses other modal overlays when shown).
  /// @param visible `true` to display Go-to-Line, `false` to dismiss it.
  void SetGotoLineVisible(bool visible);

  /// @brief Returns the active mode of the Go-to-Symbol / Workspace-Symbol picker overlay.
  /// @return Current `SymbolPickerMode` (`Hidden` when closed).
  SymbolPickerMode GetSymbolPickerMode() const;

  /// @brief Opens or closes the Go-to-Symbol / Workspace-Symbol picker overlay (dismisses other modal overlays when opened).
  /// @param mode Desired `SymbolPickerMode`.
  void SetSymbolPickerMode(SymbolPickerMode mode);

  /// @brief Reports whether the Open Recent workspace/file picker overlay (`Ctrl+R`) is visible.
  /// @return `true` when visible.
  bool IsRecentPickerVisible() const;

  /// @brief Shows or hides the Open Recent picker overlay (dismisses other modal overlays when shown).
  /// @param visible `true` to display, `false` to dismiss.
  void SetRecentPickerVisible(bool visible);

  // Navigation History (Back / Forward)

  /// @brief Records a visited editor location in the cross-tab navigation history stack.
  ///
  /// Consecutive non-forced updates within the same file and fewer than 10 lines apart coalesce
  /// into the current entry so arrow-key browsing does not flood history. Synthetic URIs
  /// (`diff://`, `settings://`, `extension://`, `untitled://`) are ignored automatically.
  ///
  /// @param location Document URI and cursor coordinate.
  /// @param force When `true`, always checkpoints the previous location before moving (used by Go to Definition, etc.).
  void RecordNavigationLocation(NavigationLocation location, bool force = false);

  /// @brief Reports whether at least one previous location is available for Navigate Back.
  /// @return `true` when `IdeRuntime::NavigateBackAsync()` can step backward.
  bool CanNavigateBack() const;

  /// @brief Reports whether at least one forward location is available for Navigate Forward.
  /// @return `true` when `IdeRuntime::NavigateForwardAsync()` can step forward.
  bool CanNavigateForward() const;

  /// @brief Clears both back and forward navigation history stacks (called on workspace switch).
  void ClearNavigationHistory();

  /// @brief Focuses the Explorer panel and requests that `uri` be expanded and selected in the tree.
  /// @param uri Canonical `VirtualFile` URI to reveal.
  void RevealInExplorer(std::string uri);

  /// @brief Appends a timestamped entry to the workbench Output log panel (keeps latest 250 entries).
  /// @param source Subsystem label (for example `"Git"`, `"Search"`, `"Workbench"`).
  /// @param message Human-readable log message.
  /// @param is_error `true` for error/warning severity styling.
  void AppendOutput(std::string source, std::string message, bool is_error = false);

  /// @brief Clears all entries currently recorded in the Output log panel.
  void ClearOutput();

  // Fine-Grained Reactive Observables (for composable UI scopes)

  /// @brief Observable desktop visibility flag for `PanelZone::Left`.
  State<bool> ObservableLeftVisible() const;
  /// @brief Observable desktop visibility flag for `PanelZone::Right`.
  State<bool> ObservableRightVisible() const;
  /// @brief Observable desktop visibility flag for `PanelZone::Bottom`.
  State<bool> ObservableBottomVisible() const;
  /// @brief Observable active panel identifier selected in `PanelZone::Left`.
  State<std::string> ObservableActiveLeftPanel() const;
  /// @brief Observable active panel identifier selected in `PanelZone::Right`.
  State<std::string> ObservableActiveRightPanel() const;
  /// @brief Observable active panel identifier selected in `PanelZone::Bottom`.
  State<std::string> ObservableActiveBottomPanel() const;
  /// @brief Observable logical width in dp of `PanelZone::Left`.
  State<float> ObservableLeftWidthDp() const;
  /// @brief Observable logical width in dp of `PanelZone::Right`.
  State<float> ObservableRightWidthDp() const;
  /// @brief Observable logical height in dp of `PanelZone::Bottom`.
  State<float> ObservableBottomHeightDp() const;
  /// @brief Observable revision counter incremented whenever a panel is moved between docking zones.
  State<std::uint64_t> ObservableLayoutRevision() const;
  /// @brief Observable revision counter incremented whenever editor groups, split ratios, or tab order change.
  State<std::uint64_t> ObservableEditorLayoutRevision() const;

  /// @brief Observable open state of the Medium/Compact navigation drawer.
  State<bool> ObservableCompactDrawerOpen() const;
  /// @brief Observable open state of the Compact mobile bottom tool sheet.
  State<bool> ObservableCompactBottomSheetOpen() const;
  /// @brief Observable visibility of the Quick Open overlay (`Cmd+P` / `Ctrl+P`).
  State<bool> ObservableQuickOpenVisible() const;
  /// @brief Observable visibility of the Command Palette overlay (`Cmd+Shift+P` / `Ctrl+Shift+P`).
  State<bool> ObservableCommandPaletteVisible() const;

  /// @brief Observable active editor cursor coordinate rendered in the status bar.
  State<TextPosition> ObservableActiveCursor() const;
  /// @brief Observable transient status bar message (`StringVariant` resolved live in the status bar).
  State<StringVariant> ObservableStatusMessage() const;
  /// @brief Observable error severity flag styling `ObservableStatusMessage()`.
  State<bool> ObservableStatusIsError() const;
  /// @brief Observable inline action label paired with `ObservableStatusMessage()` (empty when no action is attached).
  State<StringVariant> ObservableStatusActionLabel() const;
  /// @brief Observable revision counter incremented whenever any document's `DocumentViewMode` changes.
  State<std::uint64_t> ObservableViewModeRevision() const;

  /// @brief Observable visibility of the floating in-editor Find bar.
  State<bool> ObservableFindBarVisible() const;
  /// @brief Observable expansion state of the in-editor Replace row.
  State<bool> ObservableFindBarReplaceMode() const;
  /// @brief Observable visibility of the Go-to-Line overlay (`Ctrl+G`).
  State<bool> ObservableGotoLineVisible() const;
  /// @brief Observable mode of the Go-to-Symbol / Workspace-Symbol picker overlay.
  State<SymbolPickerMode> ObservableSymbolPickerMode() const;
  /// @brief Observable visibility of the Open Recent picker overlay (`Ctrl+R`).
  State<bool> ObservableRecentPickerVisible() const;
  /// @brief Observable revision counter incremented whenever the Back/Forward navigation stacks change.
  State<std::uint64_t> ObservableNavigationRevision() const;
  /// @brief Observable URI requested for expansion and selection in the Explorer tree.
  State<std::string> ObservableRevealExplorerUri() const;
  /// @brief Observable log entries displayed in the Output bottom panel.
  State<std::vector<OutputLogEntry>> ObservableOutputLogs() const;

private:
  friend struct detail::WorkbenchInternal;
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

/// @brief Renders the adaptive six-platform IDE workbench root `View`.
///
/// Automatically adapts layout by `UseViewportClass()`:
/// - **Expanded (Desktop)**: Integrated custom `WindowTitleBar` with Command Center pill,
///   resizable `SplitLayout` 3-edge docking (`Left` / `Right` / `Bottom`) with zero-footprint
///   empty edges, tabbed code/split/diff editor with breadcrumbs, and 24 dp status bar.
/// - **Medium (Tablet)**: Compact header, `StartDrawer` sidebar, and optional bottom panel.
/// - **Compact (Mobile)**: Mobile header, `StartDrawer`, editor with symbol accessory bar,
///   `SafeAreaPadding`, `AvoidKeyboard`, and slide-up bottom tool sheet.
///
/// @note Do not annotate this header declaration with `[[huxerui::composable]]`; its composable
///       implementation resides in `Lib-IDE` sources.
///
/// @param runtime Optional explicit `IdeRuntime`; when `nullptr`, resolves `UseService<IdeRuntime>()`.
/// @return Root workbench `View` suitable for returning directly from `App()`.
///
/// @code{.cpp}
/// View App() {
///   return huxerui::ide::IdeWorkbench();
/// }
/// @endcode
View IdeWorkbench(std::shared_ptr<IdeRuntime> runtime = nullptr);

} // namespace huxerui::ide
