#include <huxerui/ide/workbench.h>

#include "core/runtime_internal.h"
#include <huxerui/ide/vfs.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <ctime>
#include <iomanip>
#include <map>
#include <mutex>
#include <sstream>
#include <utility>

namespace huxerui::ide {
namespace {

std::string ToLowerAscii(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (const char ch : input) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

} // namespace

// ---------------------------------------------------------------------------
// PanelRegistry
// ---------------------------------------------------------------------------

struct PanelRegistry::Impl final {
  mutable std::mutex mutex;
  std::vector<PanelRegistration> panels;
  detail::ReactiveCell<std::uint64_t> revision{1};

  void BumpRevision() {
    revision.Set(revision.Get() + 1);
  }
};

PanelRegistry::PanelRegistry() : impl_(std::make_shared<Impl>()) {}
PanelRegistry::~PanelRegistry() = default;

void PanelRegistry::RegisterPanel(PanelDescriptor descriptor,
                                  PanelViewFactory factory,
                                  std::optional<ImageVariant> icon) {
  if (descriptor.id.empty() || !factory) {
    return;
  }
  {
    std::lock_guard lock(impl_->mutex);
    bool updated = false;
    for (auto& existing : impl_->panels) {
      if (existing.descriptor.id == descriptor.id) {
        existing.descriptor = std::move(descriptor);
        existing.factory = std::move(factory);
        existing.icon = std::move(icon);
        updated = true;
        break;
      }
    }
    if (!updated) {
      impl_->panels.push_back(PanelRegistration{
          .descriptor = std::move(descriptor),
          .factory = std::move(factory),
          .icon = std::move(icon),
      });
    }
    std::sort(impl_->panels.begin(), impl_->panels.end(),
              [](const PanelRegistration& a, const PanelRegistration& b) {
                if (a.descriptor.order != b.descriptor.order) {
                  return a.descriptor.order < b.descriptor.order;
                }
                return a.descriptor.id < b.descriptor.id;
              });
  }
  impl_->BumpRevision();
}

bool PanelRegistry::UpdatePanelPresentation(std::string_view panel_id,
                                            std::string title,
                                            std::optional<ImageVariant> icon) {
  bool found = false;
  {
    std::lock_guard lock(impl_->mutex);
    for (auto& existing : impl_->panels) {
      if (existing.descriptor.id == panel_id) {
        if (!title.empty()) {
          existing.descriptor.title = std::move(title);
        }
        existing.icon = std::move(icon);
        found = true;
        break;
      }
    }
  }
  if (found) {
    impl_->BumpRevision();
  }
  return found;
}

bool PanelRegistry::UnregisterPanel(std::string_view panel_id) {
  bool removed = false;
  {
    std::lock_guard lock(impl_->mutex);
    const auto before = impl_->panels.size();
    std::erase_if(impl_->panels, [&](const PanelRegistration& p) { return p.descriptor.id == panel_id; });
    removed = impl_->panels.size() != before;
  }
  if (removed) {
    impl_->BumpRevision();
  }
  return removed;
}

std::optional<PanelRegistration> PanelRegistry::Find(std::string_view panel_id) const {
  std::lock_guard lock(impl_->mutex);
  for (const auto& p : impl_->panels) {
    if (p.descriptor.id == panel_id) {
      return p;
    }
  }
  return std::nullopt;
}

std::vector<PanelRegistration> PanelRegistry::AllPanels() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->panels;
}

std::vector<PanelRegistration> PanelRegistry::PanelsInZone(PanelZone zone) const {
  std::lock_guard lock(impl_->mutex);
  std::vector<PanelRegistration> out;
  for (const auto& p : impl_->panels) {
    if (p.descriptor.preferred_zone == zone) {
      out.push_back(p);
    }
  }
  return out;
}

State<std::uint64_t> PanelRegistry::ObservableRevision() const {
  return impl_->revision.Observable();
}

// ---------------------------------------------------------------------------
// DocumentViewRegistry
// ---------------------------------------------------------------------------

struct DocumentViewRegistry::Impl final {
  mutable std::mutex mutex;
  std::vector<DocumentViewRegistration> views;
  detail::ReactiveCell<std::uint64_t> revision{1};

  void BumpRevision() {
    revision.Set(revision.Get() + 1);
  }
};

DocumentViewRegistry::DocumentViewRegistry() : impl_(std::make_shared<Impl>()) {}
DocumentViewRegistry::~DocumentViewRegistry() = default;

void DocumentViewRegistry::RegisterView(DocumentViewDescriptor descriptor,
                                        DocumentViewFactory factory,
                                        std::optional<ImageVariant> icon) {
  if (descriptor.id.empty() || !factory) {
    return;
  }
  for (auto& ext : descriptor.extensions) {
    ext = ToLowerAscii(ext);
  }
  for (auto& scheme : descriptor.schemes) {
    scheme = ToLowerAscii(scheme);
  }
  {
    std::lock_guard lock(impl_->mutex);
    bool updated = false;
    for (auto& existing : impl_->views) {
      if (existing.descriptor.id == descriptor.id) {
        existing.descriptor = std::move(descriptor);
        existing.factory = std::move(factory);
        existing.icon = std::move(icon);
        updated = true;
        break;
      }
    }
    if (!updated) {
      impl_->views.push_back(DocumentViewRegistration{
          .descriptor = std::move(descriptor),
          .factory = std::move(factory),
          .icon = std::move(icon),
      });
    }
  }
  impl_->BumpRevision();
}

bool DocumentViewRegistry::UpdateViewPresentation(std::string_view view_id,
                                                  std::string title,
                                                  std::optional<ImageVariant> icon) {
  bool found = false;
  {
    std::lock_guard lock(impl_->mutex);
    for (auto& existing : impl_->views) {
      if (existing.descriptor.id == view_id) {
        if (!title.empty()) {
          existing.descriptor.title = std::move(title);
        }
        existing.icon = std::move(icon);
        found = true;
        break;
      }
    }
  }
  if (found) {
    impl_->BumpRevision();
  }
  return found;
}

bool DocumentViewRegistry::UnregisterView(std::string_view view_id) {
  bool removed = false;
  {
    std::lock_guard lock(impl_->mutex);
    const auto before = impl_->views.size();
    std::erase_if(impl_->views, [&](const DocumentViewRegistration& v) { return v.descriptor.id == view_id; });
    removed = impl_->views.size() != before;
  }
  if (removed) {
    impl_->BumpRevision();
  }
  return removed;
}

std::optional<DocumentViewRegistration> DocumentViewRegistry::MatchDocument(
    std::string_view uri,
    std::string_view extension
) const {
  const std::string scheme = VfsRegistry::ExtractScheme(uri);
  const std::string ext = ToLowerAscii(extension);

  std::lock_guard lock(impl_->mutex);
  const DocumentViewRegistration* best = nullptr;
  for (const auto& reg : impl_->views) {
    bool matched = false;
    if (!reg.descriptor.schemes.empty() &&
        std::find(reg.descriptor.schemes.begin(), reg.descriptor.schemes.end(), scheme) !=
            reg.descriptor.schemes.end()) {
      matched = true;
    }
    if (!matched && !ext.empty() && !reg.descriptor.extensions.empty() &&
        std::find(reg.descriptor.extensions.begin(), reg.descriptor.extensions.end(), ext) !=
            reg.descriptor.extensions.end()) {
      matched = true;
    }
    if (matched && (!best || reg.descriptor.priority > best->descriptor.priority)) {
      best = &reg;
    }
  }
  if (!best) {
    return std::nullopt;
  }
  return *best;
}

std::vector<DocumentViewRegistration> DocumentViewRegistry::AllViews() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->views;
}

State<std::uint64_t> DocumentViewRegistry::ObservableRevision() const {
  return impl_->revision.Observable();
}

// ---------------------------------------------------------------------------
// MenuRegistry
// ---------------------------------------------------------------------------

struct MenuRegistry::Impl final {
  mutable std::mutex mutex;
  std::vector<MenuDescriptor> menus;
  std::map<std::string, std::vector<MenuItemContribution>, std::less<>> items_by_menu;
  std::uint64_t next_anon_id = 1;
  detail::ReactiveCell<std::uint64_t> revision{1};

  void BumpRevision() {
    revision.Set(revision.Get() + 1);
  }
};

MenuRegistry::MenuRegistry() : impl_(std::make_shared<Impl>()) {}
MenuRegistry::~MenuRegistry() = default;

void MenuRegistry::RegisterMenu(MenuDescriptor menu) {
  if (menu.id.empty() || menu.title.empty()) {
    return;
  }
  {
    std::lock_guard lock(impl_->mutex);
    bool updated = false;
    for (auto& existing : impl_->menus) {
      if (existing.id == menu.id) {
        existing = std::move(menu);
        updated = true;
        break;
      }
    }
    if (!updated) {
      impl_->menus.push_back(std::move(menu));
    }
    std::sort(impl_->menus.begin(), impl_->menus.end(),
              [](const MenuDescriptor& a, const MenuDescriptor& b) {
                if (a.order != b.order) {
                  return a.order < b.order;
                }
                return a.id < b.id;
              });
  }
  impl_->BumpRevision();
}

bool MenuRegistry::UnregisterMenu(std::string_view menu_id) {
  bool removed = false;
  {
    std::lock_guard lock(impl_->mutex);
    const auto before = impl_->menus.size();
    std::erase_if(impl_->menus, [&](const MenuDescriptor& m) { return m.id == menu_id; });
    if (const auto it = impl_->items_by_menu.find(menu_id); it != impl_->items_by_menu.end()) {
      impl_->items_by_menu.erase(it);
    }
    removed = impl_->menus.size() != before;
  }
  if (removed) {
    impl_->BumpRevision();
  }
  return removed;
}

void MenuRegistry::RegisterItem(std::string menu_id, MenuItemContribution item) {
  if (menu_id.empty() || item.label.empty() || (item.command_id.empty() && !item.action)) {
    return;
  }
  {
    std::lock_guard lock(impl_->mutex);
    if (item.id.empty()) {
      item.id = !item.command_id.empty()
                    ? item.command_id
                    : ("item." + std::to_string(impl_->next_anon_id++));
    }
    auto& list = impl_->items_by_menu[menu_id];
    bool updated = false;
    for (auto& existing : list) {
      if (existing.id == item.id) {
        existing = std::move(item);
        updated = true;
        break;
      }
    }
    if (!updated) {
      list.push_back(std::move(item));
    }
    std::sort(list.begin(), list.end(),
              [](const MenuItemContribution& a, const MenuItemContribution& b) {
                if (a.group != b.group) {
                  return a.group < b.group;
                }
                if (a.order != b.order) {
                  return a.order < b.order;
                }
                return a.id < b.id;
              });
  }
  impl_->BumpRevision();
}

bool MenuRegistry::UnregisterItem(std::string_view menu_id, std::string_view item_id) {
  bool removed = false;
  {
    std::lock_guard lock(impl_->mutex);
    if (const auto it = impl_->items_by_menu.find(menu_id); it != impl_->items_by_menu.end()) {
      const auto before = it->second.size();
      std::erase_if(it->second, [&](const MenuItemContribution& item) { return item.id == item_id; });
      removed = it->second.size() != before;
    }
  }
  if (removed) {
    impl_->BumpRevision();
  }
  return removed;
}

std::size_t MenuRegistry::UnregisterPlugin(std::string_view plugin_id) {
  if (plugin_id.empty()) {
    return 0;
  }
  std::size_t removed = 0;
  {
    std::lock_guard lock(impl_->mutex);
    for (auto& [_, list] : impl_->items_by_menu) {
      const auto before = list.size();
      std::erase_if(list, [&](const MenuItemContribution& item) { return item.plugin_id == plugin_id; });
      removed += before - list.size();
    }
  }
  if (removed > 0) {
    impl_->BumpRevision();
  }
  return removed;
}

std::vector<MenuDescriptor> MenuRegistry::AllMenus() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->menus;
}

std::vector<MenuItemContribution> MenuRegistry::ItemsInMenu(std::string_view menu_id) const {
  std::lock_guard lock(impl_->mutex);
  if (const auto it = impl_->items_by_menu.find(menu_id); it != impl_->items_by_menu.end()) {
    return it->second;
  }
  return {};
}

State<std::uint64_t> MenuRegistry::ObservableRevision() const {
  return impl_->revision.Observable();
}

// ---------------------------------------------------------------------------
// WorkbenchController
// ---------------------------------------------------------------------------

struct WorkbenchController::Impl final {
  std::shared_ptr<PanelRegistry> panels;
  mutable std::mutex mutex;
  std::map<std::string, PanelZone, std::less<>> zone_overrides;
  std::map<std::string, DocumentViewMode, std::less<>> doc_view_modes;

  detail::ReactiveCell<bool> left_visible{false};
  detail::ReactiveCell<bool> right_visible{false};
  detail::ReactiveCell<bool> bottom_visible{false};
  detail::ReactiveCell<std::string> active_left_panel{};
  detail::ReactiveCell<std::string> active_right_panel{};
  detail::ReactiveCell<std::string> active_bottom_panel{};
  detail::ReactiveCell<float> left_width_dp{260.0F};
  detail::ReactiveCell<float> right_width_dp{300.0F};
  detail::ReactiveCell<float> bottom_height_dp{220.0F};

  detail::ReactiveCell<bool> compact_drawer_open{false};
  detail::ReactiveCell<bool> compact_bottom_sheet_open{false};
  detail::ReactiveCell<bool> quick_open_visible{false};
  detail::ReactiveCell<bool> command_palette_visible{false};

  detail::ReactiveCell<TextPosition> active_cursor{};
  detail::ReactiveCell<std::string> status_message{};
  detail::ReactiveCell<bool> status_is_error{false};
  detail::ReactiveCell<std::uint64_t> view_mode_revision{1};
  detail::ReactiveCell<std::uint64_t> layout_revision{1};

  detail::ReactiveCell<bool> find_bar_visible{false};
  detail::ReactiveCell<bool> find_bar_replace_mode{false};
  detail::ReactiveCell<bool> goto_line_visible{false};
  detail::ReactiveCell<std::string> reveal_explorer_uri{};
  detail::ReactiveCell<std::vector<OutputLogEntry>> output_logs{};
  std::atomic<std::uint64_t> next_log_id{1};

  std::string FirstPanelInZone(PanelZone zone) const {
    std::map<std::string, PanelZone, std::less<>> overrides_copy;
    {
      std::lock_guard lock(mutex);
      overrides_copy = zone_overrides;
    }
    for (const auto& reg : panels->AllPanels()) {
      PanelZone effective = reg.descriptor.preferred_zone;
      if (const auto it = overrides_copy.find(reg.descriptor.id); it != overrides_copy.end()) {
        effective = it->second;
      }
      if (effective == zone) {
        return reg.descriptor.id;
      }
    }
    return {};
  }

  detail::ReactiveCell<bool>& VisibleCell(PanelZone zone) {
    switch (zone) {
      case PanelZone::Left:
        return left_visible;
      case PanelZone::Right:
        return right_visible;
      case PanelZone::Bottom:
      case PanelZone::Float:
        return bottom_visible;
    }
    return left_visible;
  }

  detail::ReactiveCell<std::string>& ActivePanelCell(PanelZone zone) {
    switch (zone) {
      case PanelZone::Left:
        return active_left_panel;
      case PanelZone::Right:
        return active_right_panel;
      case PanelZone::Bottom:
      case PanelZone::Float:
        return active_bottom_panel;
    }
    return active_left_panel;
  }

  detail::ReactiveCell<float>& ExtentCell(PanelZone zone) {
    switch (zone) {
      case PanelZone::Left:
        return left_width_dp;
      case PanelZone::Right:
        return right_width_dp;
      case PanelZone::Bottom:
      case PanelZone::Float:
        return bottom_height_dp;
    }
    return left_width_dp;
  }
};

WorkbenchController::WorkbenchController(std::shared_ptr<PanelRegistry> panels) : impl_(std::make_shared<Impl>()) {
  impl_->panels = std::move(panels);
}

WorkbenchController::~WorkbenchController() = default;

void WorkbenchController::ShowPanel(std::string_view panel_id, bool toggle_if_active) {
  const auto reg = impl_->panels->Find(panel_id);
  if (!reg) {
    return;
  }
  const PanelZone zone = EffectiveZone(panel_id);
  const std::string id(panel_id);
  auto& vis = impl_->VisibleCell(zone);
  auto& active = impl_->ActivePanelCell(zone);

  if (toggle_if_active && vis.Get() && active.Get() == id) {
    vis.Set(false);
  } else {
    active.Set(id);
    vis.Set(true);
  }
}

void WorkbenchController::HideZone(PanelZone zone) {
  impl_->VisibleCell(zone).Set(false);
}

void WorkbenchController::ToggleZone(PanelZone zone) {
  auto& vis = impl_->VisibleCell(zone);
  auto& active = impl_->ActivePanelCell(zone);
  if (vis.Get()) {
    vis.Set(false);
    return;
  }
  const PanelZone normalized = (zone == PanelZone::Float) ? PanelZone::Bottom : zone;
  const std::string cur = active.Get();
  if (cur.empty() || !impl_->panels->Find(cur) || EffectiveZone(cur) != normalized) {
    active.Set(impl_->FirstPanelInZone(normalized));
  }
  if (!active.Get().empty()) {
    vis.Set(true);
  }
}

bool WorkbenchController::MovePanelToZone(std::string_view panel_id, PanelZone target_zone) {
  const auto reg = impl_->panels->Find(panel_id);
  if (!reg) {
    return false;
  }
  const auto& allowed = reg->descriptor.allowed_zones;
  if (!allowed.empty() && std::find(allowed.begin(), allowed.end(), target_zone) == allowed.end()) {
    return false;
  }

  const PanelZone previous_zone = EffectiveZone(panel_id);
  if (previous_zone == target_zone) {
    ShowPanel(panel_id, false);
    return true;
  }

  const std::string id(panel_id);
  {
    std::lock_guard lock(impl_->mutex);
    impl_->zone_overrides[id] = target_zone;
  }

  // Update the source zone cleanly: collapse when empty, or promote the next remaining panel if active.
  const PanelZone normalized_prev = (previous_zone == PanelZone::Float) ? PanelZone::Bottom : previous_zone;
  const std::string remaining_in_prev = impl_->FirstPanelInZone(normalized_prev);
  if (remaining_in_prev.empty()) {
    impl_->ActivePanelCell(previous_zone).Set(std::string{});
    impl_->VisibleCell(previous_zone).Set(false);
  } else if (impl_->ActivePanelCell(previous_zone).Get() == id) {
    impl_->ActivePanelCell(previous_zone).Set(remaining_in_prev);
  }

  // Activate and reveal the relocated panel in its destination zone.
  impl_->ActivePanelCell(target_zone).Set(id);
  impl_->VisibleCell(target_zone).Set(true);

  // Trigger recomposition for all rails, docked containers, titlebar toggles, and split layouts.
  impl_->layout_revision.Set(impl_->layout_revision.Get() + 1);
  return true;
}

PanelZone WorkbenchController::EffectiveZone(std::string_view panel_id) const {
  {
    std::lock_guard lock(impl_->mutex);
    const auto it = impl_->zone_overrides.find(panel_id);
    if (it != impl_->zone_overrides.end()) {
      return it->second;
    }
  }
  if (const auto reg = impl_->panels->Find(panel_id)) {
    return reg->descriptor.preferred_zone;
  }
  return PanelZone::Left;
}

bool WorkbenchController::IsZoneVisible(PanelZone zone) const {
  if (impl_->FirstPanelInZone(zone).empty()) {
    return false;
  }
  return impl_->VisibleCell(zone).Get();
}

std::string WorkbenchController::ActivePanelInZone(PanelZone zone) const {
  return impl_->ActivePanelCell(zone).Get();
}

void WorkbenchController::SetActivePanelInZone(PanelZone zone, std::string panel_id) {
  impl_->ActivePanelCell(zone).Set(std::move(panel_id));
}

float WorkbenchController::ZoneExtentDp(PanelZone zone) const {
  return impl_->ExtentCell(zone).Get();
}

void WorkbenchController::SetZoneExtentDp(PanelZone zone, float extent_dp) {
  impl_->ExtentCell(zone).Set(extent_dp);
}

void WorkbenchController::SetDocumentViewMode(std::string_view uri, DocumentViewMode mode) {
  {
    std::lock_guard lock(impl_->mutex);
    impl_->doc_view_modes[VfsRegistry::NormalizeUri(uri)] = mode;
  }
  impl_->view_mode_revision.Set(impl_->view_mode_revision.Get() + 1);
}

DocumentViewMode WorkbenchController::GetDocumentViewMode(std::string_view uri, DocumentViewMode fallback) const {
  std::lock_guard lock(impl_->mutex);
  const auto it = impl_->doc_view_modes.find(VfsRegistry::NormalizeUri(uri));
  return it != impl_->doc_view_modes.end() ? it->second : fallback;
}

bool WorkbenchController::IsQuickOpenVisible() const { return impl_->quick_open_visible.Get(); }
void WorkbenchController::SetQuickOpenVisible(bool visible) {
  if (visible) {
    impl_->command_palette_visible.Set(false);
    impl_->goto_line_visible.Set(false);
  }
  impl_->quick_open_visible.Set(visible);
}

bool WorkbenchController::IsCommandPaletteVisible() const { return impl_->command_palette_visible.Get(); }
void WorkbenchController::SetCommandPaletteVisible(bool visible) {
  if (visible) {
    impl_->quick_open_visible.Set(false);
    impl_->goto_line_visible.Set(false);
  }
  impl_->command_palette_visible.Set(visible);
}

bool WorkbenchController::IsCompactDrawerOpen() const { return impl_->compact_drawer_open.Get(); }
void WorkbenchController::SetCompactDrawerOpen(bool open) { impl_->compact_drawer_open.Set(open); }

bool WorkbenchController::IsCompactBottomSheetOpen() const { return impl_->compact_bottom_sheet_open.Get(); }
void WorkbenchController::SetCompactBottomSheetOpen(bool open) { impl_->compact_bottom_sheet_open.Set(open); }

TextPosition WorkbenchController::ActiveCursor() const { return impl_->active_cursor.Get(); }
void WorkbenchController::SetActiveCursor(TextPosition position) { impl_->active_cursor.Set(position); }

void WorkbenchController::SetStatusMessage(std::string message, bool is_error) {
  impl_->status_is_error.Set(is_error);
  if (!message.empty()) {
    AppendOutput("Workbench", message, is_error);
  }
  impl_->status_message.Set(std::move(message));
}

bool WorkbenchController::IsFindBarVisible() const { return impl_->find_bar_visible.Get(); }
bool WorkbenchController::IsFindBarReplaceMode() const { return impl_->find_bar_replace_mode.Get(); }
void WorkbenchController::SetFindBarVisible(bool visible, bool replace_mode) {
  impl_->find_bar_replace_mode.Set(visible && replace_mode);
  impl_->find_bar_visible.Set(visible);
}

bool WorkbenchController::IsGotoLineVisible() const { return impl_->goto_line_visible.Get(); }
void WorkbenchController::SetGotoLineVisible(bool visible) {
  if (visible) {
    impl_->quick_open_visible.Set(false);
    impl_->command_palette_visible.Set(false);
  }
  impl_->goto_line_visible.Set(visible);
}

void WorkbenchController::RevealInExplorer(std::string uri) {
  if (uri.empty()) {
    return;
  }
  impl_->reveal_explorer_uri.Set(VfsRegistry::NormalizeUri(uri));
  ShowPanel("ide.explorer", false);
}

void WorkbenchController::AppendOutput(std::string source, std::string message, bool is_error) {
  const std::time_t now = std::time(nullptr);
  std::tm local_tm{};
#if defined(_WIN32)
  localtime_s(&local_tm, &now);
#else
  localtime_r(&now, &local_tm);
#endif
  std::ostringstream ts;
  ts << std::setfill('0') << std::setw(2) << local_tm.tm_hour << ':' << std::setw(2) << local_tm.tm_min << ':'
     << std::setw(2) << local_tm.tm_sec;

  auto logs = impl_->output_logs.Get();
  logs.push_back(OutputLogEntry{
      .id = impl_->next_log_id.fetch_add(1, std::memory_order_relaxed),
      .timestamp = ts.str(),
      .source = std::move(source),
      .message = std::move(message),
      .is_error = is_error,
  });
  if (logs.size() > 250) {
    logs.erase(logs.begin(), logs.begin() + static_cast<std::ptrdiff_t>(logs.size() - 250));
  }
  impl_->output_logs.Set(std::move(logs));
}

void WorkbenchController::ClearOutput() { impl_->output_logs.Set({}); }

State<bool> WorkbenchController::ObservableLeftVisible() const { return impl_->left_visible.Observable(); }
State<bool> WorkbenchController::ObservableRightVisible() const { return impl_->right_visible.Observable(); }
State<bool> WorkbenchController::ObservableBottomVisible() const { return impl_->bottom_visible.Observable(); }
State<std::string> WorkbenchController::ObservableActiveLeftPanel() const {
  return impl_->active_left_panel.Observable();
}
State<std::string> WorkbenchController::ObservableActiveRightPanel() const {
  return impl_->active_right_panel.Observable();
}
State<std::string> WorkbenchController::ObservableActiveBottomPanel() const {
  return impl_->active_bottom_panel.Observable();
}
State<float> WorkbenchController::ObservableLeftWidthDp() const { return impl_->left_width_dp.Observable(); }
State<float> WorkbenchController::ObservableRightWidthDp() const { return impl_->right_width_dp.Observable(); }
State<float> WorkbenchController::ObservableBottomHeightDp() const { return impl_->bottom_height_dp.Observable(); }
State<std::uint64_t> WorkbenchController::ObservableLayoutRevision() const {
  return impl_->layout_revision.Observable();
}

State<bool> WorkbenchController::ObservableCompactDrawerOpen() const {
  return impl_->compact_drawer_open.Observable();
}
State<bool> WorkbenchController::ObservableCompactBottomSheetOpen() const {
  return impl_->compact_bottom_sheet_open.Observable();
}
State<bool> WorkbenchController::ObservableQuickOpenVisible() const { return impl_->quick_open_visible.Observable(); }
State<bool> WorkbenchController::ObservableCommandPaletteVisible() const {
  return impl_->command_palette_visible.Observable();
}

State<TextPosition> WorkbenchController::ObservableActiveCursor() const { return impl_->active_cursor.Observable(); }
State<std::string> WorkbenchController::ObservableStatusMessage() const { return impl_->status_message.Observable(); }
State<bool> WorkbenchController::ObservableStatusIsError() const { return impl_->status_is_error.Observable(); }
State<std::uint64_t> WorkbenchController::ObservableViewModeRevision() const {
  return impl_->view_mode_revision.Observable();
}
State<bool> WorkbenchController::ObservableFindBarVisible() const { return impl_->find_bar_visible.Observable(); }
State<bool> WorkbenchController::ObservableFindBarReplaceMode() const {
  return impl_->find_bar_replace_mode.Observable();
}
State<bool> WorkbenchController::ObservableGotoLineVisible() const { return impl_->goto_line_visible.Observable(); }
State<std::string> WorkbenchController::ObservableRevealExplorerUri() const {
  return impl_->reveal_explorer_uri.Observable();
}
State<std::vector<OutputLogEntry>> WorkbenchController::ObservableOutputLogs() const {
  return impl_->output_logs.Observable();
}

} // namespace huxerui::ide
