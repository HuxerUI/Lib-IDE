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

void PanelRegistry::RegisterPanel(PanelDescriptor descriptor, PanelViewFactory factory) {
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
        updated = true;
        break;
      }
    }
    if (!updated) {
      impl_->panels.push_back({std::move(descriptor), std::move(factory)});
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
};

DocumentViewRegistry::DocumentViewRegistry() : impl_(std::make_shared<Impl>()) {}
DocumentViewRegistry::~DocumentViewRegistry() = default;

void DocumentViewRegistry::RegisterView(DocumentViewDescriptor descriptor, DocumentViewFactory factory) {
  if (descriptor.id.empty() || !factory) {
    return;
  }
  for (auto& ext : descriptor.extensions) {
    ext = ToLowerAscii(ext);
  }
  for (auto& scheme : descriptor.schemes) {
    scheme = ToLowerAscii(scheme);
  }
  std::lock_guard lock(impl_->mutex);
  for (auto& existing : impl_->views) {
    if (existing.descriptor.id == descriptor.id) {
      existing.descriptor = std::move(descriptor);
      existing.factory = std::move(factory);
      return;
    }
  }
  impl_->views.push_back({std::move(descriptor), std::move(factory)});
}

bool DocumentViewRegistry::UnregisterView(std::string_view view_id) {
  std::lock_guard lock(impl_->mutex);
  const auto before = impl_->views.size();
  std::erase_if(impl_->views, [&](const DocumentViewRegistration& v) { return v.descriptor.id == view_id; });
  return impl_->views.size() != before;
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

  detail::ReactiveCell<bool> dark_theme{false};
  detail::ReactiveCell<TextPosition> active_cursor{};
  detail::ReactiveCell<std::string> status_message{};
  detail::ReactiveCell<bool> status_is_error{false};
  detail::ReactiveCell<std::uint64_t> view_mode_revision{1};
  detail::ReactiveCell<std::uint64_t> layout_revision{1};

  detail::ReactiveCell<bool> word_wrap{false};
  detail::ReactiveCell<std::uint32_t> tab_size{2};
  detail::ReactiveCell<bool> insert_spaces{true};
  detail::ReactiveCell<bool> find_bar_visible{false};
  detail::ReactiveCell<bool> find_bar_replace_mode{false};
  detail::ReactiveCell<bool> goto_line_visible{false};
  detail::ReactiveCell<std::string> reveal_explorer_uri{};
  detail::ReactiveCell<float> editor_font_size{13.5F};
  detail::ReactiveCell<bool> show_whitespace{false};
  detail::ReactiveCell<bool> show_line_numbers{true};
  detail::ReactiveCell<bool> diff_aligned_default{true};
  detail::ReactiveCell<bool> settings_visible{false};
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

bool WorkbenchController::IsDarkTheme() const { return impl_->dark_theme.Get(); }
void WorkbenchController::SetDarkTheme(bool dark) { impl_->dark_theme.Set(dark); }

bool WorkbenchController::IsQuickOpenVisible() const { return impl_->quick_open_visible.Get(); }
void WorkbenchController::SetQuickOpenVisible(bool visible) {
  if (visible) {
    impl_->command_palette_visible.Set(false);
    impl_->goto_line_visible.Set(false);
    impl_->settings_visible.Set(false);
  }
  impl_->quick_open_visible.Set(visible);
}

bool WorkbenchController::IsCommandPaletteVisible() const { return impl_->command_palette_visible.Get(); }
void WorkbenchController::SetCommandPaletteVisible(bool visible) {
  if (visible) {
    impl_->quick_open_visible.Set(false);
    impl_->goto_line_visible.Set(false);
    impl_->settings_visible.Set(false);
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

bool WorkbenchController::IsWordWrapEnabled() const { return impl_->word_wrap.Get(); }
void WorkbenchController::SetWordWrapEnabled(bool enabled) { impl_->word_wrap.Set(enabled); }

std::uint32_t WorkbenchController::TabSize() const { return impl_->tab_size.Get(); }
void WorkbenchController::SetTabSize(std::uint32_t spaces) {
  impl_->tab_size.Set(std::clamp<std::uint32_t>(spaces, 1U, 16U));
}

bool WorkbenchController::InsertSpaces() const { return impl_->insert_spaces.Get(); }
void WorkbenchController::SetInsertSpaces(bool insert_spaces) { impl_->insert_spaces.Set(insert_spaces); }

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
    impl_->settings_visible.Set(false);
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

float WorkbenchController::EditorFontSize() const { return impl_->editor_font_size.Get(); }
void WorkbenchController::SetEditorFontSize(float size_dp) {
  impl_->editor_font_size.Set(std::clamp(size_dp, 9.0F, 28.0F));
}

bool WorkbenchController::ShowWhitespace() const { return impl_->show_whitespace.Get(); }
void WorkbenchController::SetShowWhitespace(bool show) { impl_->show_whitespace.Set(show); }

bool WorkbenchController::ShowLineNumbers() const { return impl_->show_line_numbers.Get(); }
void WorkbenchController::SetShowLineNumbers(bool show) { impl_->show_line_numbers.Set(show); }

bool WorkbenchController::IsDiffAlignedByDefault() const { return impl_->diff_aligned_default.Get(); }
void WorkbenchController::SetDiffAlignedByDefault(bool aligned) { impl_->diff_aligned_default.Set(aligned); }

bool WorkbenchController::IsSettingsVisible() const { return impl_->settings_visible.Get(); }
void WorkbenchController::SetSettingsVisible(bool visible) {
  if (visible) {
    impl_->quick_open_visible.Set(false);
    impl_->command_palette_visible.Set(false);
    impl_->goto_line_visible.Set(false);
  }
  impl_->settings_visible.Set(visible);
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

State<bool> WorkbenchController::ObservableDarkTheme() const { return impl_->dark_theme.Observable(); }
State<TextPosition> WorkbenchController::ObservableActiveCursor() const { return impl_->active_cursor.Observable(); }
State<std::string> WorkbenchController::ObservableStatusMessage() const { return impl_->status_message.Observable(); }
State<bool> WorkbenchController::ObservableStatusIsError() const { return impl_->status_is_error.Observable(); }
State<std::uint64_t> WorkbenchController::ObservableViewModeRevision() const {
  return impl_->view_mode_revision.Observable();
}
State<bool> WorkbenchController::ObservableWordWrap() const { return impl_->word_wrap.Observable(); }
State<std::uint32_t> WorkbenchController::ObservableTabSize() const { return impl_->tab_size.Observable(); }
State<bool> WorkbenchController::ObservableInsertSpaces() const { return impl_->insert_spaces.Observable(); }
State<bool> WorkbenchController::ObservableFindBarVisible() const { return impl_->find_bar_visible.Observable(); }
State<bool> WorkbenchController::ObservableFindBarReplaceMode() const {
  return impl_->find_bar_replace_mode.Observable();
}
State<bool> WorkbenchController::ObservableGotoLineVisible() const { return impl_->goto_line_visible.Observable(); }
State<std::string> WorkbenchController::ObservableRevealExplorerUri() const {
  return impl_->reveal_explorer_uri.Observable();
}
State<float> WorkbenchController::ObservableEditorFontSize() const { return impl_->editor_font_size.Observable(); }
State<bool> WorkbenchController::ObservableShowWhitespace() const { return impl_->show_whitespace.Observable(); }
State<bool> WorkbenchController::ObservableShowLineNumbers() const { return impl_->show_line_numbers.Observable(); }
State<bool> WorkbenchController::ObservableDiffAlignedByDefault() const {
  return impl_->diff_aligned_default.Observable();
}
State<bool> WorkbenchController::ObservableSettingsVisible() const { return impl_->settings_visible.Observable(); }
State<std::vector<OutputLogEntry>> WorkbenchController::ObservableOutputLogs() const {
  return impl_->output_logs.Observable();
}

} // namespace huxerui::ide
