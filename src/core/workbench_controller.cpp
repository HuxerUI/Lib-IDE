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
#include <set>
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
      impl_->panels.push_back(PanelRegistration{
          .descriptor = std::move(descriptor),
          .factory = std::move(factory),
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

bool detail::WorkbenchInternal::UpdatePanelPresentation(PanelRegistry& panels, std::string_view panel_id,
    StringVariant title, std::optional<ImageVariant> icon) {
  auto& impl_ = panels.impl_;
  bool found = false;
  {
    std::lock_guard lock(impl_->mutex);
    for (auto& existing : impl_->panels) {
      if (existing.descriptor.id == panel_id) {
        if (title != StringVariant{}) {
          existing.descriptor.title = std::move(title);
        }
        existing.descriptor.icon = std::move(icon);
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
  {
    std::lock_guard lock(impl_->mutex);
    bool updated = false;
    for (auto& existing : impl_->views) {
      if (existing.descriptor.id == descriptor.id) {
        existing.descriptor = std::move(descriptor);
        existing.factory = std::move(factory);
        updated = true;
        break;
      }
    }
    if (!updated) {
      impl_->views.push_back(DocumentViewRegistration{
          .descriptor = std::move(descriptor),
          .factory = std::move(factory),
      });
    }
  }
  impl_->BumpRevision();
}

bool detail::WorkbenchInternal::UpdateViewPresentation(DocumentViewRegistry& views, std::string_view view_id,
    StringVariant title, std::optional<ImageVariant> icon) {
  auto& impl_ = views.impl_;
  bool found = false;
  {
    std::lock_guard lock(impl_->mutex);
    for (auto& existing : impl_->views) {
      if (existing.descriptor.id == view_id) {
        if (title != StringVariant{}) {
          existing.descriptor.title = std::move(title);
        }
        existing.descriptor.icon = std::move(icon);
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

std::optional<DocumentViewRegistration> DocumentViewRegistry::MatchDocument(std::string_view uri,
    std::string_view extension) const {
  const std::string scheme = ExtractScheme(uri);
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
  if (menu.id.empty() || menu.title == StringVariant{}) {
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
  if (menu_id.empty() || item.label == StringVariant{} || (item.command_id.empty() && !item.action)) {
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
  detail::ReactiveCell<StringVariant> status_message{};
  detail::ReactiveCell<bool> status_is_error{false};
  detail::ReactiveCell<StringVariant> status_action_label{};
  std::function<void()> status_action_callback;
  std::function<std::string(const StringVariant&)> status_text_resolver;
  detail::ReactiveCell<std::uint64_t> view_mode_revision{1};
  detail::ReactiveCell<std::uint64_t> layout_revision{1};
  detail::ReactiveCell<std::uint64_t> editor_layout_revision{1};

  // Multi-group editor layout state backed by HuxerUI's immutable DockTree.
  std::weak_ptr<DocumentManager> documents;
  std::function<void(std::size_t)> on_group_count_changed;
  DockTree editor_tree;
  std::map<std::string, std::string, std::less<>> tab_uris;
  std::string active_tab_id;
  std::uint64_t next_tab_seq = 1;
  std::atomic<int> suppress_doc_activate{0};
  std::atomic<int> suppress_doc_close{0};

  struct LeafGroupInfo {
    std::vector<std::string> tab_ids;
    std::string selected_id;
  };

  static DockTree CopyNodeSizing(const DockTree& src, DockTree dst) {
    dst = std::move(dst).With(src.GetFrame());
    if (src.GetGrow().factor > 0.0F) {
      dst = std::move(dst).With(src.GetGrow());
    }
    return dst;
  }

  static void CollectLeaves(const DockTree& node, std::vector<LeafGroupInfo>& out) {
    if (node.Empty()) {
      return;
    }
    if (node.SplitAxis().has_value()) {
      for (const auto& child : node.Children()) {
        CollectLeaves(child, out);
      }
      return;
    }
    LeafGroupInfo info;
    const auto panels = node.Panels();
    info.tab_ids.assign(panels.begin(), panels.end());
    info.selected_id = std::string(node.Selected());
    if (!info.tab_ids.empty()) {
      out.push_back(std::move(info));
    }
  }

  static std::size_t CountLeaves(const DockTree& node) {
    if (node.Empty()) {
      return 0;
    }
    if (node.SplitAxis().has_value()) {
      std::size_t total = 0;
      for (const auto& child : node.Children()) {
        total += CountLeaves(child);
      }
      return total;
    }
    return node.Panels().empty() ? 0U : 1U;
  }

  static void CollectTreeIds(const DockTree& node, std::set<std::string, std::less<>>& out) {
    if (node.Empty()) {
      return;
    }
    if (node.SplitAxis().has_value()) {
      for (const auto& child : node.Children()) {
        CollectTreeIds(child, out);
      }
      return;
    }
    for (const auto& id : node.Panels()) {
      out.insert(id);
    }
  }

  // Normalizes a DockTree: drops unknown IDs, deduplicates same-URI tabs within each leaf group,
  // keeps pinned tabs ordered at the leading edge of their group, and collapses 1-child splits.
  static DockTree NormalizeTreeNode(const DockTree& node,
      const std::map<std::string, std::string, std::less<>>& uri_map,
      const std::set<std::string, std::less<>>& pinned_uris, std::string_view preferred_keep_id,
      std::vector<std::string>& dropped_ids) {
    if (node.Empty()) {
      return {};
    }
    if (const auto axis = node.SplitAxis()) {
      std::vector<DockTree> norm_children;
      norm_children.reserve(node.Children().size());
      for (const auto& child : node.Children()) {
        DockTree norm = NormalizeTreeNode(child, uri_map, pinned_uris, preferred_keep_id, dropped_ids);
        if (!norm.Empty()) {
          norm_children.push_back(std::move(norm));
        }
      }
      if (norm_children.empty()) {
        return {};
      }
      if (norm_children.size() == 1U) {
        return CopyNodeSizing(node, std::move(norm_children.front()));
      }
      return CopyNodeSizing(node, DockTree::Split(*axis, std::move(norm_children)));
    }

    const auto raw_panels = node.Panels();
    const std::string_view raw_selected = node.Selected();
    std::vector<std::string> valid;
    valid.reserve(raw_panels.size());
    for (const auto& id : raw_panels) {
      if (uri_map.contains(id)) {
        valid.push_back(id);
      }
    }
    if (valid.empty()) {
      return {};
    }

    // Deduplicate same-URI tabs inside this single leaf group (preferring `preferred_keep_id`, then `raw_selected`).
    std::map<std::string, std::string, std::less<>> winner_for_uri;
    for (const auto& id : valid) {
      const std::string& uri = uri_map.at(id);
      auto [it, inserted] = winner_for_uri.emplace(uri, id);
      if (!inserted) {
        if (id == preferred_keep_id || (it->second != preferred_keep_id && id == raw_selected)) {
          dropped_ids.push_back(it->second);
          it->second = id;
        } else {
          dropped_ids.push_back(id);
        }
      }
    }

    std::vector<std::string> kept;
    kept.reserve(winner_for_uri.size());
    for (const auto& id : valid) {
      const std::string& uri = uri_map.at(id);
      if (winner_for_uri[uri] == id) {
        kept.push_back(id);
      }
    }
    if (kept.empty()) {
      return {};
    }

    // Keep pinned tabs grouped at the front of the tab strip while preserving manual order within each partition.
    if (!pinned_uris.empty()) {
      std::stable_partition(kept.begin(), kept.end(), [&](const std::string& id) {
        const auto it = uri_map.find(id);
        return it != uri_map.end() && pinned_uris.contains(it->second);
      });
    }

    std::string selected;
    if (!raw_selected.empty() && std::find(kept.begin(), kept.end(), raw_selected) != kept.end()) {
      selected = std::string(raw_selected);
    } else if (const auto it = uri_map.find(raw_selected); it != uri_map.end()) {
      if (const auto win = winner_for_uri.find(it->second); win != winner_for_uri.end()) {
        selected = win->second;
      }
    }
    if (selected.empty()) {
      selected = kept.front();
    }
    return CopyNodeSizing(node, DockTree::Tabs(std::move(kept), std::move(selected)));
  }

  std::set<std::string, std::less<>> SnapshotPinnedUris(const std::shared_ptr<DocumentManager>& docs) const {
    std::set<std::string, std::less<>> pinned;
    if (!docs) {
      return pinned;
    }
    for (const auto& doc : docs->OpenDocuments()) {
      if (doc && doc->is_pinned) {
        pinned.insert(doc->uri);
      }
    }
    return pinned;
  }

  std::string AllocateTabIdLocked(std::string uri) {
    std::string id = uri;
    if (id.empty() || tab_uris.contains(id)) {
      do {
        id = uri + "#split-" + std::to_string(next_tab_seq++);
      } while (tab_uris.contains(id));
    }
    tab_uris.emplace(id, std::move(uri));
    return id;
  }

  bool HasRemainingTabForUriLocked(std::string_view canonical_uri) const {
    for (const auto& [_, u] : tab_uris) {
      if (u == canonical_uri) {
        return true;
      }
    }
    return false;
  }

  std::string PickFallbackActiveTabLocked() const {
    std::vector<LeafGroupInfo> leaves;
    CollectLeaves(editor_tree, leaves);
    if (leaves.empty()) {
      return {};
    }
    if (!leaves.front().selected_id.empty()) {
      return leaves.front().selected_id;
    }
    return leaves.front().tab_ids.empty() ? std::string{} : leaves.front().tab_ids.front();
  }

  void PruneOrphanedTabUrisLocked() {
    std::set<std::string, std::less<>> live;
    CollectTreeIds(editor_tree, live);
    for (auto it = tab_uris.begin(); it != tab_uris.end();) {
      if (!live.contains(it->first)) {
        it = tab_uris.erase(it);
      } else {
        ++it;
      }
    }
  }

  void NotifyLayoutAndSyncDocs(const std::shared_ptr<DocumentManager>& docs, std::size_t group_count,
      const std::string& sync_active_uri, const std::vector<std::string>& close_uris) {
    if (docs) {
      if (!close_uris.empty()) {
        suppress_doc_close.fetch_add(1, std::memory_order_relaxed);
        for (const auto& u : close_uris) {
          (void)docs->Close(u);
        }
        suppress_doc_close.fetch_sub(1, std::memory_order_relaxed);
      }
      if (!sync_active_uri.empty() && docs->ActiveUri() != sync_active_uri) {
        suppress_doc_activate.fetch_add(1, std::memory_order_relaxed);
        (void)docs->SetActive(sync_active_uri);
        suppress_doc_activate.fetch_sub(1, std::memory_order_relaxed);
      }
    }
    std::function<void(std::size_t)> cb;
    {
      std::lock_guard lock(mutex);
      cb = on_group_count_changed;
    }
    if (cb) {
      cb(group_count);
    }
    editor_layout_revision.Set(editor_layout_revision.Get() + 1);
  }

  static EditorLayoutNode ExportNodeLocked(const DockTree& node,
      const std::map<std::string, std::string, std::less<>>& uri_map, const DocumentManager& docs,
      std::string_view active_tab) {
    EditorLayoutNode out;
    out.weight = node.GetGrow().factor > 0.0F ? node.GetGrow().factor : 1.0F;
    if (const auto axis = node.SplitAxis()) {
      out.kind =
          (*axis == Axis::Vertical) ? EditorLayoutNodeKind::VerticalSplit : EditorLayoutNodeKind::HorizontalSplit;
      for (const auto& child : node.Children()) {
        auto exported = ExportNodeLocked(child, uri_map, docs, active_tab);
        const bool non_empty = (exported.kind == EditorLayoutNodeKind::Group) ? !exported.tab_uris.empty()
                                                                              : !exported.children.empty();
        if (non_empty) {
          out.children.push_back(std::move(exported));
        }
      }
      if (out.children.size() == 1U) {
        auto single = std::move(out.children.front());
        single.weight = out.weight;
        return single;
      }
      return out;
    }

    out.kind = EditorLayoutNodeKind::Group;
    const std::string_view selected_id = node.Selected();
    for (const auto& tid : node.Panels()) {
      if (tid == active_tab) {
        out.is_active_group = true;
      }
      const auto it = uri_map.find(tid);
      if (it == uri_map.end()) {
        continue;
      }
      const auto doc = docs.Find(it->second);
      if (!doc || doc->is_untitled || doc->is_synthetic || ExtractScheme(doc->uri) == "memory") {
        continue;
      }
      if (std::find(out.tab_uris.begin(), out.tab_uris.end(), doc->uri) == out.tab_uris.end()) {
        out.tab_uris.push_back(doc->uri);
      }
      if (tid == selected_id) {
        out.active_uri = doc->uri;
      }
    }
    if (out.active_uri.empty() && !out.tab_uris.empty()) {
      out.active_uri = out.tab_uris.front();
    }
    return out;
  }

  DockTree RestoreNodeLocked(const EditorLayoutNode& session_node, const DocumentManager& docs,
      std::string& out_active_tab) {
    if (session_node.kind != EditorLayoutNodeKind::Group) {
      std::vector<DockTree> children;
      for (const auto& ch : session_node.children) {
        DockTree built = RestoreNodeLocked(ch, docs, out_active_tab);
        if (!built.Empty()) {
          children.push_back(std::move(built));
        }
      }
      if (children.empty()) {
        return {};
      }
      if (children.size() == 1U) {
        DockTree single = std::move(children.front());
        if (session_node.weight > 0.0F) {
          single = std::move(single).With(Grow(session_node.weight));
        }
        return single;
      }
      const Axis axis =
          (session_node.kind == EditorLayoutNodeKind::VerticalSplit) ? Axis::Vertical : Axis::Horizontal;
      DockTree split = DockTree::Split(axis, std::move(children));
      if (session_node.weight > 0.0F) {
        split = std::move(split).With(Grow(session_node.weight));
      }
      return split;
    }

    std::vector<std::string> ids;
    std::string selected_id;
    std::set<std::string, std::less<>> seen_uris;
    for (const auto& raw_uri : session_node.tab_uris) {
      const std::string norm = NormalizeUri(raw_uri);
      if (!docs.Find(norm) || !seen_uris.insert(norm).second) {
        continue;
      }
      const std::string tid = AllocateTabIdLocked(norm);
      if (norm == NormalizeUri(session_node.active_uri)) {
        selected_id = tid;
      }
      ids.push_back(tid);
    }
    if (ids.empty()) {
      return {};
    }
    if (selected_id.empty()) {
      selected_id = ids.front();
    }
    if (session_node.is_active_group && out_active_tab.empty()) {
      out_active_tab = selected_id;
    }
    DockTree leaf = DockTree::Tabs(std::move(ids), selected_id);
    if (session_node.weight > 0.0F) {
      leaf = std::move(leaf).With(Grow(session_node.weight));
    }
    return leaf;
  }

  detail::ReactiveCell<bool> find_bar_visible{false};
  detail::ReactiveCell<bool> find_bar_replace_mode{false};
  detail::ReactiveCell<std::uint64_t> find_bar_focus_rev{0};
  detail::ReactiveCell<bool> goto_line_visible{false};
  detail::ReactiveCell<SymbolPickerMode> symbol_picker_mode{SymbolPickerMode::Hidden};
  detail::ReactiveCell<bool> recent_picker_visible{false};
  detail::ReactiveCell<std::uint64_t> nav_revision{1};
  detail::ReactiveCell<std::uint64_t> git_diff_revision{1};
  detail::ReactiveCell<std::string> reveal_explorer_uri{};
  detail::ReactiveCell<std::uint64_t> reveal_explorer_revision{0};
  detail::ReactiveCell<std::vector<OutputLogEntry>> output_logs{};
  std::atomic<std::uint64_t> next_log_id{1};

  // Cross-tab Back/Forward cursor navigation stacks (protected by mutex).
  static constexpr std::size_t kMaxNavigationHistory = 64;
  static constexpr std::uint32_t kNavigationCoalesceLineDistance = 10;
  std::vector<NavigationLocation> nav_back;
  std::vector<NavigationLocation> nav_forward;
  std::optional<NavigationLocation> nav_current;
  std::atomic<int> nav_suppress{0};

  // Per-URI Git working-tree diff summary published by active CodeEditor surfaces (protected by mutex).
  std::map<std::string, detail::EditorGitDiffStats, std::less<>> git_diff_stats;

  static bool IsNavigableUri(std::string_view uri) noexcept {
    if (uri.empty()) {
      return false;
    }
    return !uri.starts_with("settings://") && !uri.starts_with("extension://") && !uri.starts_with("diff://");
  }

  void DismissAllModalOverlaysExcept(int keep) {
    if (keep != 1) quick_open_visible.Set(false);
    if (keep != 2) command_palette_visible.Set(false);
    if (keep != 3) goto_line_visible.Set(false);
    if (keep != 4) symbol_picker_mode.Set(SymbolPickerMode::Hidden);
    if (keep != 5) recent_picker_visible.Set(false);
  }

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
    impl_->doc_view_modes[NormalizeUri(uri)] = mode;
  }
  impl_->view_mode_revision.Set(impl_->view_mode_revision.Get() + 1);
}

DocumentViewMode WorkbenchController::DocumentViewModeFor(std::string_view uri, DocumentViewMode fallback) const {
  std::lock_guard lock(impl_->mutex);
  const auto it = impl_->doc_view_modes.find(NormalizeUri(uri));
  return it != impl_->doc_view_modes.end() ? it->second : fallback;
}

std::vector<EditorGroupSnapshot> WorkbenchController::EditorGroups() const {
  std::lock_guard lock(impl_->mutex);
  std::vector<Impl::LeafGroupInfo> leaves;
  Impl::CollectLeaves(impl_->editor_tree, leaves);
  std::vector<EditorGroupSnapshot> out;
  out.reserve(leaves.size());
  for (const auto& leaf : leaves) {
    EditorGroupSnapshot snap;
    snap.tabs.reserve(leaf.tab_ids.size());
    for (const auto& tid : leaf.tab_ids) {
      const auto it = impl_->tab_uris.find(tid);
      const std::string uri = it != impl_->tab_uris.end() ? it->second : std::string{};
      if (tid == impl_->active_tab_id) {
        snap.is_active = true;
      }
      if (tid == leaf.selected_id) {
        snap.active_tab = EditorTab{.id = tid, .uri = uri};
      }
      snap.tabs.push_back(EditorTab{.id = tid, .uri = uri});
    }
    if (snap.active_tab.id.empty() && !snap.tabs.empty()) {
      snap.active_tab = snap.tabs.front();
    }
    out.push_back(std::move(snap));
  }
  return out;
}

std::size_t WorkbenchController::EditorGroupCount() const {
  std::lock_guard lock(impl_->mutex);
  return Impl::CountLeaves(impl_->editor_tree);
}

std::optional<std::size_t> WorkbenchController::ActiveEditorGroupIndex() const {
  const auto groups = EditorGroups();
  for (std::size_t i = 0; i < groups.size(); ++i) {
    if (groups[i].is_active) {
      return i;
    }
  }
  return std::nullopt;
}

std::string WorkbenchController::ActiveEditorTabId() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->active_tab_id;
}

std::string WorkbenchController::EditorTabUri(std::string_view tab_id) const {
  std::lock_guard lock(impl_->mutex);
  if (const auto it = impl_->tab_uris.find(tab_id); it != impl_->tab_uris.end()) {
    return it->second;
  }
  return {};
}

bool WorkbenchController::ActivateEditorTab(std::string_view tab_id) {
  std::shared_ptr<DocumentManager> docs;
  std::string sync_uri;
  std::size_t group_count = 0;
  bool changed = false;

  {
    std::lock_guard lock(impl_->mutex);
    const auto it = impl_->tab_uris.find(tab_id);
    if (it == impl_->tab_uris.end() || !impl_->editor_tree.Contains(tab_id)) {
      return false;
    }
    sync_uri = it->second;
    DockTree updated = impl_->editor_tree.Select(tab_id);
    if (updated != impl_->editor_tree || impl_->active_tab_id != tab_id) {
      impl_->editor_tree = std::move(updated);
      impl_->active_tab_id = std::string(tab_id);
      changed = true;
    }
    docs = impl_->documents.lock();
    group_count = Impl::CountLeaves(impl_->editor_tree);
  }

  if (changed) {
    impl_->NotifyLayoutAndSyncDocs(docs, group_count, sync_uri, {});
  } else if (docs && !sync_uri.empty() && docs->ActiveUri() != sync_uri) {
    impl_->suppress_doc_activate.fetch_add(1, std::memory_order_relaxed);
    (void)docs->SetActive(sync_uri);
    impl_->suppress_doc_activate.fetch_sub(1, std::memory_order_relaxed);
  }
  return true;
}

bool WorkbenchController::FocusEditorGroup(std::size_t group_index) {
  std::string target_tab;
  {
    std::lock_guard lock(impl_->mutex);
    std::vector<Impl::LeafGroupInfo> leaves;
    Impl::CollectLeaves(impl_->editor_tree, leaves);
    if (group_index >= leaves.size()) {
      return false;
    }
    target_tab = leaves[group_index].selected_id;
    if (target_tab.empty() && !leaves[group_index].tab_ids.empty()) {
      target_tab = leaves[group_index].tab_ids.front();
    }
  }
  return !target_tab.empty() && ActivateEditorTab(target_tab);
}

std::string WorkbenchController::SplitEditor(EditorSplitDirection direction, std::string_view source_tab_id,
    EditorSplitMode mode) {
  DockPlacement placement = DockPlacement::Right;
  switch (direction) {
    case EditorSplitDirection::Left:
      placement = DockPlacement::Left;
      break;
    case EditorSplitDirection::Right:
      placement = DockPlacement::Right;
      break;
    case EditorSplitDirection::Up:
      placement = DockPlacement::Top;
      break;
    case EditorSplitDirection::Down:
      placement = DockPlacement::Bottom;
      break;
  }

  std::shared_ptr<DocumentManager> docs;
  std::string result_tab;
  std::string sync_uri;
  std::size_t group_count = 0;

  {
    std::lock_guard lock(impl_->mutex);
    const std::string src_id = source_tab_id.empty() ? impl_->active_tab_id : std::string(source_tab_id);
    const auto it = impl_->tab_uris.find(src_id);
    if (src_id.empty() || it == impl_->tab_uris.end() || !impl_->editor_tree.Contains(src_id)) {
      return {};
    }
    sync_uri = it->second;

    bool did_move = false;
    if (mode == EditorSplitMode::Move) {
      std::vector<Impl::LeafGroupInfo> leaves;
      Impl::CollectLeaves(impl_->editor_tree, leaves);
      for (const auto& leaf : leaves) {
        if (std::find(leaf.tab_ids.begin(), leaf.tab_ids.end(), src_id) != leaf.tab_ids.end()) {
          if (leaf.tab_ids.size() >= 2U) {
            std::string sibling;
            for (const auto& cand : leaf.tab_ids) {
              if (cand != src_id) {
                sibling = cand;
                break;
              }
            }
            if (!sibling.empty()) {
              impl_->editor_tree = impl_->editor_tree.Dock(src_id, sibling, placement);
              impl_->active_tab_id = src_id;
              result_tab = src_id;
              did_move = true;
            }
          }
          break;
        }
      }
    }

    if (!did_move) {
      const std::string new_id = impl_->AllocateTabIdLocked(sync_uri);
      impl_->editor_tree = impl_->editor_tree.Dock(new_id, src_id, placement);
      impl_->active_tab_id = new_id;
      result_tab = new_id;
    }

    docs = impl_->documents.lock();
    group_count = Impl::CountLeaves(impl_->editor_tree);
  }

  impl_->NotifyLayoutAndSyncDocs(docs, group_count, sync_uri, {});
  return result_tab;
}

bool WorkbenchController::MoveEditorTabToGroup(std::string_view tab_id, std::size_t target_group_index) {
  std::shared_ptr<DocumentManager> docs;
  {
    std::lock_guard lock(impl_->mutex);
    docs = impl_->documents.lock();
  }
  const auto pinned_uris = impl_->SnapshotPinnedUris(docs);

  std::string sync_uri;
  std::size_t group_count = 0;

  {
    std::lock_guard lock(impl_->mutex);
    const std::string src_id = tab_id.empty() ? impl_->active_tab_id : std::string(tab_id);
    if (src_id.empty() || !impl_->tab_uris.contains(src_id)) {
      return false;
    }
    std::vector<Impl::LeafGroupInfo> leaves;
    Impl::CollectLeaves(impl_->editor_tree, leaves);
    if (target_group_index >= leaves.size()) {
      return false;
    }
    for (std::size_t gi = 0; gi < leaves.size(); ++gi) {
      if (std::find(leaves[gi].tab_ids.begin(), leaves[gi].tab_ids.end(), src_id) != leaves[gi].tab_ids.end()) {
        if (gi == target_group_index) {
          return false;
        }
        break;
      }
    }
    const std::string anchor = !leaves[target_group_index].selected_id.empty()
                                   ? leaves[target_group_index].selected_id
                                   : leaves[target_group_index].tab_ids.back();

    DockTree proposed = impl_->editor_tree.Dock(src_id, anchor, DockPlacement::TabAfter);
    std::vector<std::string> dropped;
    impl_->editor_tree = Impl::NormalizeTreeNode(proposed, impl_->tab_uris, pinned_uris, src_id, dropped);
    impl_->PruneOrphanedTabUrisLocked();
    impl_->active_tab_id = impl_->tab_uris.contains(src_id) ? src_id : impl_->PickFallbackActiveTabLocked();
    if (const auto it = impl_->tab_uris.find(impl_->active_tab_id); it != impl_->tab_uris.end()) {
      sync_uri = it->second;
    }
    group_count = Impl::CountLeaves(impl_->editor_tree);
  }

  impl_->NotifyLayoutAndSyncDocs(docs, group_count, sync_uri, {});
  return true;
}

bool WorkbenchController::CloseEditorTab(std::string_view tab_id) {
  std::shared_ptr<DocumentManager> docs;
  std::string sync_uri;
  std::vector<std::string> close_uris;
  std::size_t group_count = 0;

  {
    std::lock_guard lock(impl_->mutex);
    const std::string target = tab_id.empty() ? impl_->active_tab_id : std::string(tab_id);
    const auto it = impl_->tab_uris.find(target);
    if (target.empty() || it == impl_->tab_uris.end() || !impl_->editor_tree.Contains(target)) {
      return false;
    }
    const std::string closed_uri = it->second;
    std::vector<Impl::LeafGroupInfo> leaves_before;
    Impl::CollectLeaves(impl_->editor_tree, leaves_before);

    // Remember a surviving neighbor in the same group so closing the active tab stays in that group.
    std::string preferred_neighbor;
    for (const auto& leaf : leaves_before) {
      const auto pos = std::find(leaf.tab_ids.begin(), leaf.tab_ids.end(), target);
      if (pos != leaf.tab_ids.end()) {
        const std::size_t idx = static_cast<std::size_t>(std::distance(leaf.tab_ids.begin(), pos));
        if (idx + 1U < leaf.tab_ids.size()) {
          preferred_neighbor = leaf.tab_ids[idx + 1U];
        } else if (idx > 0U) {
          preferred_neighbor = leaf.tab_ids[idx - 1U];
        }
        break;
      }
    }

    impl_->editor_tree = impl_->editor_tree.Remove(target);
    impl_->tab_uris.erase(it);
    impl_->PruneOrphanedTabUrisLocked();

    if (!impl_->HasRemainingTabForUriLocked(closed_uri)) {
      close_uris.push_back(closed_uri);
    }

    if (impl_->active_tab_id == target || !impl_->tab_uris.contains(impl_->active_tab_id)) {
      if (!preferred_neighbor.empty() && impl_->tab_uris.contains(preferred_neighbor)) {
        impl_->active_tab_id = preferred_neighbor;
      } else {
        impl_->active_tab_id = impl_->PickFallbackActiveTabLocked();
      }
    }

    if (const auto ait = impl_->tab_uris.find(impl_->active_tab_id); ait != impl_->tab_uris.end()) {
      sync_uri = ait->second;
    }
    docs = impl_->documents.lock();
    group_count = Impl::CountLeaves(impl_->editor_tree);
  }

  impl_->NotifyLayoutAndSyncDocs(docs, group_count, sync_uri, close_uris);
  return true;
}

bool WorkbenchController::CloseEditorGroup(std::size_t group_index) {
  std::vector<std::string> targets;
  {
    std::lock_guard lock(impl_->mutex);
    std::vector<Impl::LeafGroupInfo> leaves;
    Impl::CollectLeaves(impl_->editor_tree, leaves);
    if (group_index >= leaves.size()) {
      return false;
    }
    targets = leaves[group_index].tab_ids;
  }
  for (const auto& tid : targets) {
    (void)CloseEditorTab(tid);
  }
  return true;
}

bool WorkbenchController::JoinAllEditorGroups() {
  std::shared_ptr<DocumentManager> docs;
  {
    std::lock_guard lock(impl_->mutex);
    docs = impl_->documents.lock();
  }
  const auto pinned_uris = impl_->SnapshotPinnedUris(docs);

  std::string sync_uri;
  std::size_t group_count = 0;

  {
    std::lock_guard lock(impl_->mutex);
    std::vector<Impl::LeafGroupInfo> leaves;
    Impl::CollectLeaves(impl_->editor_tree, leaves);
    if (leaves.size() < 2U) {
      return false;
    }

    const std::string active_uri =
        impl_->tab_uris.contains(impl_->active_tab_id) ? impl_->tab_uris[impl_->active_tab_id] : std::string{};

    std::vector<std::string> merged;
    std::map<std::string, std::string, std::less<>> kept_for_uri;
    for (const auto& leaf : leaves) {
      for (const auto& tid : leaf.tab_ids) {
        const auto it = impl_->tab_uris.find(tid);
        if (it == impl_->tab_uris.end()) {
          continue;
        }
        const std::string& uri = it->second;
        if (auto [kit, inserted] = kept_for_uri.emplace(uri, tid); inserted) {
          merged.push_back(tid);
        } else if (tid == impl_->active_tab_id) {
          // Keep the currently focused tab instance when deduplicating across groups.
          std::replace(merged.begin(), merged.end(), kit->second, tid);
          kit->second = tid;
        }
      }
    }
    if (merged.empty()) {
      impl_->editor_tree = DockTree{};
      impl_->tab_uris.clear();
      impl_->active_tab_id.clear();
    } else {
      if (!pinned_uris.empty()) {
        std::stable_partition(merged.begin(), merged.end(), [&](const std::string& tid) {
          const auto it = impl_->tab_uris.find(tid);
          return it != impl_->tab_uris.end() && pinned_uris.contains(it->second);
        });
      }
      std::string selected = impl_->active_tab_id;
      if (std::find(merged.begin(), merged.end(), selected) == merged.end()) {
        if (!active_uri.empty() && kept_for_uri.contains(active_uri)) {
          selected = kept_for_uri[active_uri];
        } else {
          selected = merged.front();
        }
      }
      impl_->editor_tree = DockTree::Tabs(std::move(merged), selected);
      impl_->PruneOrphanedTabUrisLocked();
      impl_->active_tab_id = selected;
      if (const auto it = impl_->tab_uris.find(selected); it != impl_->tab_uris.end()) {
        sync_uri = it->second;
      }
    }
    group_count = Impl::CountLeaves(impl_->editor_tree);
  }

  impl_->NotifyLayoutAndSyncDocs(docs, group_count, sync_uri, {});
  return true;
}

bool WorkbenchController::IsQuickOpenVisible() const { return impl_->quick_open_visible.Get(); }
void WorkbenchController::SetQuickOpenVisible(bool visible) {
  if (visible) {
    impl_->DismissAllModalOverlaysExcept(1);
  }
  impl_->quick_open_visible.Set(visible);
}

bool WorkbenchController::IsCommandPaletteVisible() const { return impl_->command_palette_visible.Get(); }
void WorkbenchController::SetCommandPaletteVisible(bool visible) {
  if (visible) {
    impl_->DismissAllModalOverlaysExcept(2);
  }
  impl_->command_palette_visible.Set(visible);
}

bool WorkbenchController::IsCompactDrawerOpen() const { return impl_->compact_drawer_open.Get(); }
void WorkbenchController::SetCompactDrawerOpen(bool open) { impl_->compact_drawer_open.Set(open); }

bool WorkbenchController::IsCompactBottomSheetOpen() const { return impl_->compact_bottom_sheet_open.Get(); }
void WorkbenchController::SetCompactBottomSheetOpen(bool open) { impl_->compact_bottom_sheet_open.Set(open); }

TextPosition WorkbenchController::ActiveCursor() const { return impl_->active_cursor.Get(); }
void WorkbenchController::SetActiveCursor(TextPosition position) { impl_->active_cursor.Set(position); }

void WorkbenchController::SetStatusMessage(StringVariant message, bool is_error) {
  {
    std::lock_guard lock(impl_->mutex);
    impl_->status_action_callback = nullptr;
  }
  impl_->status_action_label.Set(StringVariant{});
  impl_->status_is_error.Set(is_error);
  if (message != StringVariant{}) {
    std::function<std::string(const StringVariant&)> resolver;
    {
      std::lock_guard lock(impl_->mutex);
      resolver = impl_->status_text_resolver;
    }
    if (resolver) {
      if (std::string resolved = resolver(message); !resolved.empty()) {
        AppendOutput("Workbench", std::move(resolved), is_error);
      }
    }
  }
  impl_->status_message.Set(std::move(message));
}

void WorkbenchController::SetStatusMessageWithAction(StringVariant message, StringVariant action_label,
    std::function<void()> action, bool is_error) {
  const bool has_action = (action_label != StringVariant{}) && static_cast<bool>(action);
  {
    std::lock_guard lock(impl_->mutex);
    impl_->status_action_callback = has_action ? std::move(action) : nullptr;
  }
  impl_->status_action_label.Set(has_action ? std::move(action_label) : StringVariant{});
  impl_->status_is_error.Set(is_error);
  if (message != StringVariant{}) {
    std::function<std::string(const StringVariant&)> resolver;
    {
      std::lock_guard lock(impl_->mutex);
      resolver = impl_->status_text_resolver;
    }
    if (resolver) {
      if (std::string resolved = resolver(message); !resolved.empty()) {
        AppendOutput("Workbench", std::move(resolved), is_error);
      }
    }
  }
  impl_->status_message.Set(std::move(message));
}

bool WorkbenchController::IsFindBarVisible() const { return impl_->find_bar_visible.Get(); }
bool WorkbenchController::IsFindBarReplaceMode() const { return impl_->find_bar_replace_mode.Get(); }
void WorkbenchController::SetFindBarVisible(bool visible, bool replace_mode) {
  impl_->find_bar_replace_mode.Set(visible && replace_mode);
  impl_->find_bar_visible.Set(visible);
  if (visible) {
    impl_->find_bar_focus_rev.Set(impl_->find_bar_focus_rev.Get() + 1U);
  }
}

bool WorkbenchController::IsGotoLineVisible() const { return impl_->goto_line_visible.Get(); }
void WorkbenchController::SetGotoLineVisible(bool visible) {
  if (visible) {
    impl_->DismissAllModalOverlaysExcept(3);
  }
  impl_->goto_line_visible.Set(visible);
}

SymbolPickerMode WorkbenchController::ActiveSymbolPickerMode() const { return impl_->symbol_picker_mode.Get(); }
void WorkbenchController::SetSymbolPickerMode(SymbolPickerMode mode) {
  if (mode != SymbolPickerMode::Hidden) {
    impl_->DismissAllModalOverlaysExcept(4);
  }
  impl_->symbol_picker_mode.Set(mode);
}

bool WorkbenchController::IsRecentPickerVisible() const { return impl_->recent_picker_visible.Get(); }
void WorkbenchController::SetRecentPickerVisible(bool visible) {
  if (visible) {
    impl_->DismissAllModalOverlaysExcept(5);
  }
  impl_->recent_picker_visible.Set(visible);
}

void WorkbenchController::RecordNavigationLocation(NavigationLocation location, bool force) {
  if (impl_->nav_suppress.load(std::memory_order_acquire) > 0) {
    return;
  }
  location.uri = NormalizeUri(location.uri);
  if (!Impl::IsNavigableUri(location.uri)) {
    return;
  }
  bool changed = false;
  {
    std::lock_guard lock(impl_->mutex);
    if (!impl_->nav_current) {
      impl_->nav_current = std::move(location);
      changed = true;
    } else if (*impl_->nav_current == location) {
      return;
    } else {
      const bool same_file = impl_->nav_current->uri == location.uri;
      const std::uint32_t line_diff =
          impl_->nav_current->position.line > location.position.line
              ? (impl_->nav_current->position.line - location.position.line)
              : (location.position.line - impl_->nav_current->position.line);
      if (same_file && !force && line_diff < Impl::kNavigationCoalesceLineDistance) {
        impl_->nav_current = std::move(location);
        return;
      }
      if (impl_->nav_back.empty() || impl_->nav_back.back() != *impl_->nav_current) {
        impl_->nav_back.push_back(*impl_->nav_current);
        if (impl_->nav_back.size() > Impl::kMaxNavigationHistory) {
          impl_->nav_back.erase(impl_->nav_back.begin());
        }
      }
      impl_->nav_current = std::move(location);
      impl_->nav_forward.clear();
      changed = true;
    }
  }
  if (changed) {
    impl_->nav_revision.Set(impl_->nav_revision.Get() + 1U);
  }
}

bool WorkbenchController::CanNavigateBack() const {
  std::lock_guard lock(impl_->mutex);
  return !impl_->nav_back.empty();
}

bool WorkbenchController::CanNavigateForward() const {
  std::lock_guard lock(impl_->mutex);
  return !impl_->nav_forward.empty();
}

void WorkbenchController::ClearNavigationHistory() {
  {
    std::lock_guard lock(impl_->mutex);
    impl_->nav_back.clear();
    impl_->nav_forward.clear();
    impl_->nav_current.reset();
  }
  impl_->nav_revision.Set(impl_->nav_revision.Get() + 1U);
}

void WorkbenchController::RevealInExplorer(std::string uri) {
  if (uri.empty()) {
    return;
  }
  impl_->reveal_explorer_uri.Set(NormalizeUri(uri));
  impl_->reveal_explorer_revision.Set(impl_->reveal_explorer_revision.Get() + 1U);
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

namespace detail {

State<bool> WorkbenchInternal::ObservableLeftVisible(const WorkbenchController& c) {
  return c.impl_->left_visible.Observable();
}
State<bool> WorkbenchInternal::ObservableRightVisible(const WorkbenchController& c) {
  return c.impl_->right_visible.Observable();
}
State<bool> WorkbenchInternal::ObservableBottomVisible(const WorkbenchController& c) {
  return c.impl_->bottom_visible.Observable();
}
State<std::string> WorkbenchInternal::ObservableActiveLeftPanel(const WorkbenchController& c) {
  return c.impl_->active_left_panel.Observable();
}
State<std::string> WorkbenchInternal::ObservableActiveRightPanel(const WorkbenchController& c) {
  return c.impl_->active_right_panel.Observable();
}
State<std::string> WorkbenchInternal::ObservableActiveBottomPanel(const WorkbenchController& c) {
  return c.impl_->active_bottom_panel.Observable();
}
State<float> WorkbenchInternal::ObservableLeftWidthDp(const WorkbenchController& c) {
  return c.impl_->left_width_dp.Observable();
}
State<float> WorkbenchInternal::ObservableRightWidthDp(const WorkbenchController& c) {
  return c.impl_->right_width_dp.Observable();
}
State<float> WorkbenchInternal::ObservableBottomHeightDp(const WorkbenchController& c) {
  return c.impl_->bottom_height_dp.Observable();
}
State<std::uint64_t> WorkbenchInternal::ObservableLayoutRevision(const WorkbenchController& c) {
  return c.impl_->layout_revision.Observable();
}
State<std::uint64_t> WorkbenchInternal::ObservableEditorLayoutRevision(const WorkbenchController& c) {
  return c.impl_->editor_layout_revision.Observable();
}
State<bool> WorkbenchInternal::ObservableCompactDrawerOpen(const WorkbenchController& c) {
  return c.impl_->compact_drawer_open.Observable();
}
State<bool> WorkbenchInternal::ObservableCompactBottomSheetOpen(const WorkbenchController& c) {
  return c.impl_->compact_bottom_sheet_open.Observable();
}
State<bool> WorkbenchInternal::ObservableQuickOpenVisible(const WorkbenchController& c) {
  return c.impl_->quick_open_visible.Observable();
}
State<bool> WorkbenchInternal::ObservableCommandPaletteVisible(const WorkbenchController& c) {
  return c.impl_->command_palette_visible.Observable();
}
State<TextPosition> WorkbenchInternal::ObservableActiveCursor(const WorkbenchController& c) {
  return c.impl_->active_cursor.Observable();
}
State<StringVariant> WorkbenchInternal::ObservableStatusMessage(const WorkbenchController& c) {
  return c.impl_->status_message.Observable();
}
State<bool> WorkbenchInternal::ObservableStatusIsError(const WorkbenchController& c) {
  return c.impl_->status_is_error.Observable();
}
State<StringVariant> WorkbenchInternal::ObservableStatusActionLabel(const WorkbenchController& c) {
  return c.impl_->status_action_label.Observable();
}
State<std::uint64_t> WorkbenchInternal::ObservableViewModeRevision(const WorkbenchController& c) {
  return c.impl_->view_mode_revision.Observable();
}
State<bool> WorkbenchInternal::ObservableFindBarVisible(const WorkbenchController& c) {
  return c.impl_->find_bar_visible.Observable();
}
State<bool> WorkbenchInternal::ObservableFindBarReplaceMode(const WorkbenchController& c) {
  return c.impl_->find_bar_replace_mode.Observable();
}
State<std::uint64_t> WorkbenchInternal::ObservableFindBarFocusRevision(const WorkbenchController& c) {
  return c.impl_->find_bar_focus_rev.Observable();
}
State<bool> WorkbenchInternal::ObservableGotoLineVisible(const WorkbenchController& c) {
  return c.impl_->goto_line_visible.Observable();
}
State<SymbolPickerMode> WorkbenchInternal::ObservableSymbolPickerMode(const WorkbenchController& c) {
  return c.impl_->symbol_picker_mode.Observable();
}
State<bool> WorkbenchInternal::ObservableRecentPickerVisible(const WorkbenchController& c) {
  return c.impl_->recent_picker_visible.Observable();
}
State<std::uint64_t> WorkbenchInternal::ObservableNavigationRevision(const WorkbenchController& c) {
  return c.impl_->nav_revision.Observable();
}
State<std::string> WorkbenchInternal::ObservableRevealExplorerUri(const WorkbenchController& c) {
  return c.impl_->reveal_explorer_uri.Observable();
}
State<std::uint64_t> WorkbenchInternal::ObservableRevealExplorerRevision(const WorkbenchController& c) {
  return c.impl_->reveal_explorer_revision.Observable();
}
State<std::vector<OutputLogEntry>> WorkbenchInternal::ObservableOutputLogs(const WorkbenchController& c) {
  return c.impl_->output_logs.Observable();
}

void WorkbenchInternal::BindDocuments(WorkbenchController& controller, std::shared_ptr<DocumentManager> documents,
    std::function<void(std::size_t)> on_group_count_changed) {
  std::lock_guard lock(controller.impl_->mutex);
  controller.impl_->documents = std::move(documents);
  controller.impl_->on_group_count_changed = std::move(on_group_count_changed);
}

DockTree WorkbenchInternal::EditorLayoutTree(const WorkbenchController& controller) {
  std::lock_guard lock(controller.impl_->mutex);
  return controller.impl_->editor_tree;
}

bool WorkbenchInternal::ApplyEditorDockTree(WorkbenchController& controller, DockTree proposed) {
  auto& impl = *controller.impl_;
  std::shared_ptr<DocumentManager> docs;
  {
    std::lock_guard lock(impl.mutex);
    docs = impl.documents.lock();
  }
  const auto pinned_uris = impl.SnapshotPinnedUris(docs);

  std::size_t group_count = 0;
  std::string sync_uri;
  std::vector<std::string> close_uris;

  {
    std::lock_guard lock(impl.mutex);
    std::vector<WorkbenchController::Impl::LeafGroupInfo> old_leaves;
    WorkbenchController::Impl::CollectLeaves(impl.editor_tree, old_leaves);
    std::map<std::string, std::size_t, std::less<>> old_group_of;
    std::set<std::string, std::less<>> old_selected;
    for (std::size_t gi = 0; gi < old_leaves.size(); ++gi) {
      old_selected.insert(old_leaves[gi].selected_id);
      for (const auto& tid : old_leaves[gi].tab_ids) {
        old_group_of[tid] = gi;
      }
    }

    // Identify any tab whose group membership changed or newly became selected in a group so we
    // prefer keeping it when deduplicating same-URI tabs dropped into another group.
    std::vector<WorkbenchController::Impl::LeafGroupInfo> raw_new_leaves;
    WorkbenchController::Impl::CollectLeaves(proposed, raw_new_leaves);
    std::string preferred_tab;
    for (std::size_t gi = 0; gi < raw_new_leaves.size(); ++gi) {
      const auto& leaf = raw_new_leaves[gi];
      if (leaf.tab_ids.size() == 1U && old_leaves.size() < raw_new_leaves.size()) {
        if (const auto it = old_group_of.find(leaf.tab_ids.front()); it != old_group_of.end()) {
          if (old_leaves[it->second].tab_ids.size() > 1U) {
            preferred_tab = leaf.tab_ids.front();
            break;
          }
        }
      }
      if (!leaf.selected_id.empty() && !old_selected.contains(leaf.selected_id)) {
        preferred_tab = leaf.selected_id;
      }
    }
    if (preferred_tab.empty()) {
      for (const auto& leaf : raw_new_leaves) {
        if (leaf.tab_ids.size() < 2U) {
          continue;
        }
        std::map<std::size_t, std::size_t> group_counts;
        for (const auto& tid : leaf.tab_ids) {
          if (const auto it = old_group_of.find(tid); it != old_group_of.end()) {
            ++group_counts[it->second];
          }
        }
        if (group_counts.size() > 1U) {
          for (const auto& tid : leaf.tab_ids) {
            if (const auto it = old_group_of.find(tid); it != old_group_of.end() && group_counts[it->second] == 1U) {
              preferred_tab = tid;
              break;
            }
          }
        }
      }
    }

    std::vector<std::string> dropped_dups;
    DockTree normalized = WorkbenchController::Impl::NormalizeTreeNode(
        proposed, impl.tab_uris, pinned_uris, preferred_tab, dropped_dups);

    std::set<std::string, std::less<>> new_live_ids;
    WorkbenchController::Impl::CollectTreeIds(normalized, new_live_ids);
    std::set<std::string, std::less<>> removed_uris;
    for (const auto& [tid, u] : impl.tab_uris) {
      if (!new_live_ids.contains(tid)) {
        removed_uris.insert(u);
      }
    }

    impl.editor_tree = std::move(normalized);
    impl.PruneOrphanedTabUrisLocked();

    for (const auto& u : removed_uris) {
      if (!impl.HasRemainingTabForUriLocked(u)) {
        close_uris.push_back(u);
      }
    }

    if (!preferred_tab.empty() && impl.tab_uris.contains(preferred_tab)) {
      impl.active_tab_id = preferred_tab;
    } else if (impl.active_tab_id.empty() || !impl.tab_uris.contains(impl.active_tab_id)) {
      impl.active_tab_id = impl.PickFallbackActiveTabLocked();
    } else {
      std::vector<WorkbenchController::Impl::LeafGroupInfo> final_leaves;
      WorkbenchController::Impl::CollectLeaves(impl.editor_tree, final_leaves);
      for (const auto& leaf : final_leaves) {
        if (std::find(leaf.tab_ids.begin(), leaf.tab_ids.end(), impl.active_tab_id) != leaf.tab_ids.end()) {
          if (!leaf.selected_id.empty() && leaf.selected_id != impl.active_tab_id) {
            impl.active_tab_id = leaf.selected_id;
          }
          break;
        }
      }
    }

    if (const auto it = impl.tab_uris.find(impl.active_tab_id); it != impl.tab_uris.end()) {
      sync_uri = it->second;
    }
    group_count = WorkbenchController::Impl::CountLeaves(impl.editor_tree);
  }

  impl.NotifyLayoutAndSyncDocs(docs, group_count, sync_uri, close_uris);
  return true;
}

void WorkbenchInternal::SyncTabPinnedOrder(WorkbenchController& controller) {
  auto& impl = *controller.impl_;
  std::shared_ptr<DocumentManager> docs;
  {
    std::lock_guard lock(impl.mutex);
    docs = impl.documents.lock();
  }
  const auto pinned_uris = impl.SnapshotPinnedUris(docs);

  bool changed = false;
  std::size_t group_count = 0;
  {
    std::lock_guard lock(impl.mutex);
    if (impl.editor_tree.Empty()) {
      return;
    }
    std::vector<std::string> dropped;
    DockTree normalized = WorkbenchController::Impl::NormalizeTreeNode(
        impl.editor_tree, impl.tab_uris, pinned_uris, impl.active_tab_id, dropped);
    if (normalized != impl.editor_tree) {
      impl.editor_tree = std::move(normalized);
      impl.PruneOrphanedTabUrisLocked();
      changed = true;
    }
    group_count = WorkbenchController::Impl::CountLeaves(impl.editor_tree);
  }
  if (changed) {
    impl.NotifyLayoutAndSyncDocs(docs, group_count, {}, {});
  }
}

void WorkbenchInternal::OnDocumentOpened(WorkbenchController& controller, std::string_view uri) {
  const std::string canonical = NormalizeUri(uri);
  if (canonical.empty()) {
    return;
  }
  std::shared_ptr<DocumentManager> docs;
  {
    std::lock_guard lock(controller.impl_->mutex);
    docs = controller.impl_->documents.lock();
  }
  const auto pinned_uris = controller.impl_->SnapshotPinnedUris(docs);

  std::size_t group_count = 0;
  {
    std::lock_guard lock(controller.impl_->mutex);
    auto& impl = *controller.impl_;

    // If the active group already contains this URI, simply select it without duplicating.
    std::vector<WorkbenchController::Impl::LeafGroupInfo> leaves;
    WorkbenchController::Impl::CollectLeaves(impl.editor_tree, leaves);
    std::string active_group_anchor;
    for (const auto& leaf : leaves) {
      if (std::find(leaf.tab_ids.begin(), leaf.tab_ids.end(), impl.active_tab_id) != leaf.tab_ids.end()) {
        for (const auto& tid : leaf.tab_ids) {
          if (const auto it = impl.tab_uris.find(tid); it != impl.tab_uris.end() && it->second == canonical) {
            impl.editor_tree = impl.editor_tree.Select(tid);
            impl.active_tab_id = tid;
            group_count = leaves.size();
            goto done;
          }
        }
        active_group_anchor = !leaf.tab_ids.empty() ? leaf.tab_ids.back() : std::string{};
        break;
      }
    }

    const std::string new_id = impl.AllocateTabIdLocked(canonical);
    if (impl.editor_tree.Empty()) {
      impl.editor_tree = DockTree::Tabs({new_id}, new_id);
    } else {
      if (active_group_anchor.empty() && !leaves.empty() && !leaves.front().tab_ids.empty()) {
        active_group_anchor = leaves.front().tab_ids.back();
      }
      impl.editor_tree = impl.editor_tree.Dock(new_id, active_group_anchor, DockPlacement::TabAfter);
      if (!pinned_uris.empty()) {
        std::vector<std::string> dropped;
        impl.editor_tree = WorkbenchController::Impl::NormalizeTreeNode(
            impl.editor_tree, impl.tab_uris, pinned_uris, new_id, dropped);
        impl.PruneOrphanedTabUrisLocked();
      }
    }
    impl.active_tab_id = new_id;
    group_count = WorkbenchController::Impl::CountLeaves(impl.editor_tree);
  }
done:
  controller.impl_->NotifyLayoutAndSyncDocs(nullptr, group_count, {}, {});
}

void WorkbenchInternal::OnDocumentActivated(WorkbenchController& controller, std::string_view uri) {
  if (controller.impl_->suppress_doc_activate.load(std::memory_order_relaxed) > 0) {
    return;
  }
  const std::string canonical = NormalizeUri(uri);
  if (canonical.empty()) {
    return;
  }

  std::size_t group_count = 0;
  bool changed = false;
  bool needs_open = false;

  {
    std::lock_guard lock(controller.impl_->mutex);
    auto& impl = *controller.impl_;

    // Already active? Nothing to change.
    if (const auto ait = impl.tab_uris.find(impl.active_tab_id);
        ait != impl.tab_uris.end() && ait->second == canonical && impl.editor_tree.Contains(impl.active_tab_id)) {
      return;
    }

    std::vector<WorkbenchController::Impl::LeafGroupInfo> leaves;
    WorkbenchController::Impl::CollectLeaves(impl.editor_tree, leaves);

    // 1. Prefer an existing tab for this URI inside the currently active group.
    std::string match_id;
    for (const auto& leaf : leaves) {
      if (std::find(leaf.tab_ids.begin(), leaf.tab_ids.end(), impl.active_tab_id) != leaf.tab_ids.end()) {
        for (const auto& tid : leaf.tab_ids) {
          if (const auto it = impl.tab_uris.find(tid); it != impl.tab_uris.end() && it->second == canonical) {
            match_id = tid;
            break;
          }
        }
        break;
      }
    }
    // 2. Otherwise focus the first split group that already has this URI open.
    if (match_id.empty()) {
      for (const auto& leaf : leaves) {
        for (const auto& tid : leaf.tab_ids) {
          if (const auto it = impl.tab_uris.find(tid); it != impl.tab_uris.end() && it->second == canonical) {
            match_id = tid;
            break;
          }
        }
        if (!match_id.empty()) {
          break;
        }
      }
    }

    if (!match_id.empty()) {
      impl.editor_tree = impl.editor_tree.Select(match_id);
      impl.active_tab_id = match_id;
      changed = true;
      group_count = leaves.size();
    } else {
      needs_open = true;
    }
  }

  if (needs_open) {
    OnDocumentOpened(controller, canonical);
    return;
  }
  if (changed) {
    controller.impl_->NotifyLayoutAndSyncDocs(nullptr, group_count, {}, {});
  }
}

void WorkbenchInternal::OnDocumentClosed(WorkbenchController& controller, std::string_view uri) {
  if (controller.impl_->suppress_doc_close.load(std::memory_order_relaxed) > 0) {
    return;
  }
  const std::string canonical = NormalizeUri(uri);
  if (canonical.empty()) {
    return;
  }

  std::shared_ptr<DocumentManager> docs;
  std::string sync_uri;
  std::size_t group_count = 0;
  bool changed = false;

  {
    std::lock_guard lock(controller.impl_->mutex);
    auto& impl = *controller.impl_;
    std::vector<std::string> doomed;
    for (const auto& [tid, u] : impl.tab_uris) {
      if (u == canonical) {
        doomed.push_back(tid);
      }
    }
    if (doomed.empty()) {
      return;
    }
    for (const auto& tid : doomed) {
      if (impl.editor_tree.Contains(tid)) {
        impl.editor_tree = impl.editor_tree.Remove(tid);
      }
      impl.tab_uris.erase(tid);
    }
    impl.PruneOrphanedTabUrisLocked();
    if (!impl.tab_uris.contains(impl.active_tab_id)) {
      impl.active_tab_id = impl.PickFallbackActiveTabLocked();
    }
    if (const auto it = impl.tab_uris.find(impl.active_tab_id); it != impl.tab_uris.end()) {
      sync_uri = it->second;
    }
    docs = impl.documents.lock();
    group_count = WorkbenchController::Impl::CountLeaves(impl.editor_tree);
    changed = true;
  }

  if (changed) {
    controller.impl_->NotifyLayoutAndSyncDocs(docs, group_count, sync_uri, {});
  }
}

bool WorkbenchInternal::FocusAdjacentEditorGroup(WorkbenchController& controller, EditorCycleDirection direction) {
  const auto groups = controller.EditorGroups();
  if (groups.size() < 2U) {
    return false;
  }
  const std::size_t cur = controller.ActiveEditorGroupIndex().value_or(0U);
  const std::ptrdiff_t delta = (direction == EditorCycleDirection::Next) ? 1 : -1;
  const std::ptrdiff_t n = static_cast<std::ptrdiff_t>(groups.size());
  const std::size_t next = static_cast<std::size_t>(((static_cast<std::ptrdiff_t>(cur) + delta) % n + n) % n);
  return controller.FocusEditorGroup(next);
}

bool WorkbenchInternal::ActivateAdjacentEditorTab(WorkbenchController& controller, EditorCycleDirection direction) {
  const std::ptrdiff_t delta = (direction == EditorCycleDirection::Next) ? 1 : -1;
  std::string next_tab;
  {
    std::lock_guard lock(controller.impl_->mutex);
    std::vector<WorkbenchController::Impl::LeafGroupInfo> leaves;
    WorkbenchController::Impl::CollectLeaves(controller.impl_->editor_tree, leaves);
    for (const auto& leaf : leaves) {
      const auto it = std::find(leaf.tab_ids.begin(), leaf.tab_ids.end(), controller.impl_->active_tab_id);
      if (it == leaf.tab_ids.end()) {
        continue;
      }
      if (leaf.tab_ids.size() < 2U) {
        return false;
      }
      const std::ptrdiff_t n = static_cast<std::ptrdiff_t>(leaf.tab_ids.size());
      const std::ptrdiff_t idx = std::distance(leaf.tab_ids.begin(), it);
      const std::size_t next_idx = static_cast<std::size_t>(((idx + delta) % n + n) % n);
      next_tab = leaf.tab_ids[next_idx];
      break;
    }
  }
  return !next_tab.empty() && controller.ActivateEditorTab(next_tab);
}

bool WorkbenchInternal::MoveEditorTabToAdjacentGroup(WorkbenchController& controller, std::string_view tab_id,
    EditorCycleDirection direction) {
  std::size_t dst_group = 0;
  {
    std::lock_guard lock(controller.impl_->mutex);
    const std::string src_id = tab_id.empty() ? controller.impl_->active_tab_id : std::string(tab_id);
    std::vector<WorkbenchController::Impl::LeafGroupInfo> leaves;
    WorkbenchController::Impl::CollectLeaves(controller.impl_->editor_tree, leaves);
    if (leaves.size() < 2U || src_id.empty()) {
      return false;
    }
    std::size_t src_group = leaves.size();
    for (std::size_t gi = 0; gi < leaves.size(); ++gi) {
      if (std::find(leaves[gi].tab_ids.begin(), leaves[gi].tab_ids.end(), src_id) != leaves[gi].tab_ids.end()) {
        src_group = gi;
        break;
      }
    }
    if (src_group >= leaves.size()) {
      return false;
    }
    const std::ptrdiff_t delta = (direction == EditorCycleDirection::Next) ? 1 : -1;
    const std::ptrdiff_t n = static_cast<std::ptrdiff_t>(leaves.size());
    dst_group = static_cast<std::size_t>(((static_cast<std::ptrdiff_t>(src_group) + delta) % n + n) % n);
  }
  return controller.MoveEditorTabToGroup(tab_id, dst_group);
}

std::size_t WorkbenchInternal::CloseOtherTabsInGroup(WorkbenchController& controller, std::string_view keep_tab_id) {
  std::shared_ptr<DocumentManager> docs;
  std::vector<std::string> targets;
  {
    std::lock_guard lock(controller.impl_->mutex);
    docs = controller.impl_->documents.lock();
    const std::string keep = keep_tab_id.empty() ? controller.impl_->active_tab_id : std::string(keep_tab_id);
    std::vector<WorkbenchController::Impl::LeafGroupInfo> leaves;
    WorkbenchController::Impl::CollectLeaves(controller.impl_->editor_tree, leaves);
    for (const auto& leaf : leaves) {
      if (std::find(leaf.tab_ids.begin(), leaf.tab_ids.end(), keep) == leaf.tab_ids.end()) {
        continue;
      }
      for (const auto& tid : leaf.tab_ids) {
        if (tid == keep) {
          continue;
        }
        const auto it = controller.impl_->tab_uris.find(tid);
        const auto doc = (docs && it != controller.impl_->tab_uris.end()) ? docs->Find(it->second) : nullptr;
        if (doc && doc->is_pinned) {
          continue;
        }
        targets.push_back(tid);
      }
      break;
    }
  }
  std::size_t closed = 0;
  for (const auto& tid : targets) {
    if (controller.CloseEditorTab(tid)) {
      ++closed;
    }
  }
  if (!keep_tab_id.empty()) {
    (void)controller.ActivateEditorTab(keep_tab_id);
  }
  return closed;
}

std::size_t WorkbenchInternal::CloseTabsToRightInGroup(WorkbenchController& controller,
    std::string_view anchor_tab_id) {
  std::shared_ptr<DocumentManager> docs;
  std::vector<std::string> targets;
  {
    std::lock_guard lock(controller.impl_->mutex);
    docs = controller.impl_->documents.lock();
    const std::string anchor = anchor_tab_id.empty() ? controller.impl_->active_tab_id : std::string(anchor_tab_id);
    std::vector<WorkbenchController::Impl::LeafGroupInfo> leaves;
    WorkbenchController::Impl::CollectLeaves(controller.impl_->editor_tree, leaves);
    for (const auto& leaf : leaves) {
      bool past = false;
      for (const auto& tid : leaf.tab_ids) {
        if (past) {
          const auto it = controller.impl_->tab_uris.find(tid);
          const auto doc = (docs && it != controller.impl_->tab_uris.end()) ? docs->Find(it->second) : nullptr;
          if (!doc || !doc->is_pinned) {
            targets.push_back(tid);
          }
        } else if (tid == anchor) {
          past = true;
        }
      }
      if (past) {
        break;
      }
    }
  }
  std::size_t closed = 0;
  for (const auto& tid : targets) {
    if (controller.CloseEditorTab(tid)) {
      ++closed;
    }
  }
  return closed;
}

std::size_t WorkbenchInternal::CloseSavedTabsInGroup(WorkbenchController& controller, std::size_t group_index) {
  std::shared_ptr<DocumentManager> docs;
  std::vector<std::string> targets;
  {
    std::lock_guard lock(controller.impl_->mutex);
    docs = controller.impl_->documents.lock();
    std::vector<WorkbenchController::Impl::LeafGroupInfo> leaves;
    WorkbenchController::Impl::CollectLeaves(controller.impl_->editor_tree, leaves);
    if (group_index >= leaves.size()) {
      return 0;
    }
    for (const auto& tid : leaves[group_index].tab_ids) {
      const auto it = controller.impl_->tab_uris.find(tid);
      const auto doc = (docs && it != controller.impl_->tab_uris.end()) ? docs->Find(it->second) : nullptr;
      if (!doc || (!doc->IsDirty() && !doc->is_pinned)) {
        targets.push_back(tid);
      }
    }
  }
  std::size_t closed = 0;
  for (const auto& tid : targets) {
    if (controller.CloseEditorTab(tid)) {
      ++closed;
    }
  }
  return closed;
}

std::optional<EditorLayoutNode> WorkbenchInternal::ExportEditorLayoutSession(
    const WorkbenchController& controller, const DocumentManager& documents) {
  std::lock_guard lock(controller.impl_->mutex);
  if (controller.impl_->editor_tree.Empty()) {
    return std::nullopt;
  }
  auto exported = WorkbenchController::Impl::ExportNodeLocked(
      controller.impl_->editor_tree, controller.impl_->tab_uris, documents, controller.impl_->active_tab_id);
  const bool empty = (exported.kind == EditorLayoutNodeKind::Group) ? exported.tab_uris.empty()
                                                                    : exported.children.empty();
  if (empty) {
    return std::nullopt;
  }
  return exported;
}

void WorkbenchInternal::RestoreEditorLayoutSession(WorkbenchController& controller, const DocumentManager& documents,
    const EditorLayoutNode& root) {
  std::shared_ptr<DocumentManager> docs;
  std::string sync_uri;
  std::size_t group_count = 0;

  {
    std::lock_guard lock(controller.impl_->mutex);
    auto& impl = *controller.impl_;
    docs = impl.documents.lock();
    impl.editor_tree = DockTree{};
    impl.tab_uris.clear();
    impl.active_tab_id.clear();

    std::string restored_active;
    DockTree built = impl.RestoreNodeLocked(root, documents, restored_active);
    if (!built.Empty()) {
      impl.editor_tree = std::move(built);
      impl.active_tab_id = !restored_active.empty() ? restored_active : impl.PickFallbackActiveTabLocked();
    } else {
      // Fall back to placing any already-open documents in a single group.
      std::vector<std::string> ids;
      std::string sel;
      const std::string active_doc = documents.ActiveUri();
      for (const auto& doc : documents.OpenDocuments()) {
        if (!doc) continue;
        const std::string tid = impl.AllocateTabIdLocked(doc->uri);
        if (doc->uri == active_doc) {
          sel = tid;
        }
        ids.push_back(tid);
      }
      if (!ids.empty()) {
        if (sel.empty()) sel = ids.front();
        impl.editor_tree = DockTree::Tabs(std::move(ids), sel);
        impl.active_tab_id = sel;
      }
    }
    if (const auto it = impl.tab_uris.find(impl.active_tab_id); it != impl.tab_uris.end()) {
      sync_uri = it->second;
    }
    group_count = WorkbenchController::Impl::CountLeaves(impl.editor_tree);
  }

  controller.impl_->NotifyLayoutAndSyncDocs(docs, group_count, sync_uri, {});
}

void WorkbenchInternal::SetEditorGitDiffStats(WorkbenchController& controller, std::string_view uri,
    EditorGitDiffStats stats) {
  const std::string key = NormalizeUri(uri);
  bool changed = false;
  {
    std::lock_guard lock(controller.impl_->mutex);
    const auto it = controller.impl_->git_diff_stats.find(key);
    if (it == controller.impl_->git_diff_stats.end() || it->second != stats) {
      controller.impl_->git_diff_stats[key] = stats;
      changed = true;
    }
  }
  if (changed) {
    controller.impl_->git_diff_revision.Set(controller.impl_->git_diff_revision.Get() + 1U);
  }
}

void WorkbenchInternal::ClearEditorGitDiffStats(WorkbenchController& controller, std::string_view uri) {
  const std::string key = NormalizeUri(uri);
  bool changed = false;
  {
    std::lock_guard lock(controller.impl_->mutex);
    changed = controller.impl_->git_diff_stats.erase(key) > 0;
  }
  if (changed) {
    controller.impl_->git_diff_revision.Set(controller.impl_->git_diff_revision.Get() + 1U);
  }
}

EditorGitDiffStats WorkbenchInternal::GetEditorGitDiffStats(const WorkbenchController& controller,
    std::string_view uri) {
  const std::string key = NormalizeUri(uri);
  std::lock_guard lock(controller.impl_->mutex);
  if (const auto it = controller.impl_->git_diff_stats.find(key); it != controller.impl_->git_diff_stats.end()) {
    return it->second;
  }
  return {};
}

State<std::uint64_t> WorkbenchInternal::ObservableGitDiffRevision(const WorkbenchController& controller) {
  return controller.impl_->git_diff_revision.Observable();
}

std::optional<NavigationLocation> WorkbenchInternal::StepNavigateBack(WorkbenchController& controller,
    std::optional<NavigationLocation> current) {
  std::optional<NavigationLocation> target;
  {
    std::lock_guard lock(controller.impl_->mutex);
    if (controller.impl_->nav_back.empty()) {
      return std::nullopt;
    }
    std::optional<NavigationLocation> departure = controller.impl_->nav_current;
    if (current) {
      current->uri = NormalizeUri(current->uri);
      if (WorkbenchController::Impl::IsNavigableUri(current->uri)) {
        departure = std::move(current);
      }
    }
    target = std::move(controller.impl_->nav_back.back());
    controller.impl_->nav_back.pop_back();
    if (departure && *departure != *target) {
      if (controller.impl_->nav_forward.empty() || controller.impl_->nav_forward.back() != *departure) {
        controller.impl_->nav_forward.push_back(std::move(*departure));
        if (controller.impl_->nav_forward.size() > WorkbenchController::Impl::kMaxNavigationHistory) {
          controller.impl_->nav_forward.erase(controller.impl_->nav_forward.begin());
        }
      }
    }
    controller.impl_->nav_current = *target;
  }
  controller.impl_->nav_revision.Set(controller.impl_->nav_revision.Get() + 1U);
  return target;
}

std::optional<NavigationLocation> WorkbenchInternal::StepNavigateForward(WorkbenchController& controller,
    std::optional<NavigationLocation> current) {
  std::optional<NavigationLocation> target;
  {
    std::lock_guard lock(controller.impl_->mutex);
    if (controller.impl_->nav_forward.empty()) {
      return std::nullopt;
    }
    std::optional<NavigationLocation> departure = controller.impl_->nav_current;
    if (current) {
      current->uri = NormalizeUri(current->uri);
      if (WorkbenchController::Impl::IsNavigableUri(current->uri)) {
        departure = std::move(current);
      }
    }
    target = std::move(controller.impl_->nav_forward.back());
    controller.impl_->nav_forward.pop_back();
    if (departure && *departure != *target) {
      if (controller.impl_->nav_back.empty() || controller.impl_->nav_back.back() != *departure) {
        controller.impl_->nav_back.push_back(std::move(*departure));
        if (controller.impl_->nav_back.size() > WorkbenchController::Impl::kMaxNavigationHistory) {
          controller.impl_->nav_back.erase(controller.impl_->nav_back.begin());
        }
      }
    }
    controller.impl_->nav_current = *target;
  }
  controller.impl_->nav_revision.Set(controller.impl_->nav_revision.Get() + 1U);
  return target;
}

void WorkbenchInternal::SetNavigationSuppress(WorkbenchController& controller, bool suppress) {
  if (suppress) {
    controller.impl_->nav_suppress.fetch_add(1, std::memory_order_acq_rel);
  } else {
    controller.impl_->nav_suppress.fetch_sub(1, std::memory_order_acq_rel);
  }
}

void WorkbenchInternal::OnDocumentUriChanged(WorkbenchController& controller, std::string_view old_uri,
    std::string_view new_uri) {
  const std::string norm_old = NormalizeUri(old_uri);
  const std::string norm_new = NormalizeUri(new_uri);
  if (norm_old.empty() || norm_new.empty() || norm_old == norm_new) {
    return;
  }
  bool changed = false;
  bool view_mode_changed = false;
  bool git_stats_changed = false;
  {
    std::lock_guard lock(controller.impl_->mutex);
    auto& impl = *controller.impl_;
    for (auto& [tid, u] : impl.tab_uris) {
      if (u == norm_old) {
        u = norm_new;
        changed = true;
      }
    }
    if (const auto vm_it = impl.doc_view_modes.find(norm_old); vm_it != impl.doc_view_modes.end()) {
      const auto mode = vm_it->second;
      impl.doc_view_modes.erase(vm_it);
      impl.doc_view_modes[norm_new] = mode;
      view_mode_changed = true;
    }
    if (const auto gs_it = impl.git_diff_stats.find(norm_old); gs_it != impl.git_diff_stats.end()) {
      const auto stats = gs_it->second;
      impl.git_diff_stats.erase(gs_it);
      impl.git_diff_stats[norm_new] = stats;
      git_stats_changed = true;
    }
  }
  if (view_mode_changed) {
    controller.impl_->view_mode_revision.Set(controller.impl_->view_mode_revision.Get() + 1U);
  }
  if (git_stats_changed) {
    controller.impl_->git_diff_revision.Set(controller.impl_->git_diff_revision.Get() + 1U);
  }
  if (changed) {
    controller.impl_->editor_layout_revision.Set(controller.impl_->editor_layout_revision.Get() + 1U);
  }
}

namespace {

std::vector<std::string> FilterTrulyClosingUrisLocked(
    const std::map<std::string, std::string, std::less<>>& tab_uris,
    const std::vector<std::string>& closing_tab_ids) {
  std::map<std::string, std::size_t, std::less<>> total_counts;
  for (const auto& [_, u] : tab_uris) {
    ++total_counts[u];
  }
  std::map<std::string, std::size_t, std::less<>> closing_counts;
  std::vector<std::string> ordered_uris;
  for (const auto& tid : closing_tab_ids) {
    const auto it = tab_uris.find(tid);
    if (it == tab_uris.end()) {
      continue;
    }
    if (++closing_counts[it->second] == 1U) {
      ordered_uris.push_back(it->second);
    }
  }
  std::vector<std::string> result;
  for (const auto& u : ordered_uris) {
    if (closing_counts[u] >= total_counts[u]) {
      result.push_back(u);
    }
  }
  return result;
}

} // namespace

std::vector<std::string> WorkbenchInternal::CollectClosingUrisForTab(const WorkbenchController& controller,
    std::string_view tab_id) {
  std::lock_guard lock(controller.impl_->mutex);
  const std::string target = tab_id.empty() ? controller.impl_->active_tab_id : std::string(tab_id);
  if (target.empty() || !controller.impl_->tab_uris.contains(target)) {
    return {};
  }
  return FilterTrulyClosingUrisLocked(controller.impl_->tab_uris, {target});
}

std::vector<std::string> WorkbenchInternal::CollectClosingUrisForOtherTabs(const WorkbenchController& controller,
    std::string_view keep_tab_id) {
  std::lock_guard lock(controller.impl_->mutex);
  const auto docs = controller.impl_->documents.lock();
  const std::string keep = keep_tab_id.empty() ? controller.impl_->active_tab_id : std::string(keep_tab_id);
  std::vector<WorkbenchController::Impl::LeafGroupInfo> leaves;
  WorkbenchController::Impl::CollectLeaves(controller.impl_->editor_tree, leaves);
  std::vector<std::string> closing_tabs;
  for (const auto& leaf : leaves) {
    if (std::find(leaf.tab_ids.begin(), leaf.tab_ids.end(), keep) == leaf.tab_ids.end()) {
      continue;
    }
    for (const auto& tid : leaf.tab_ids) {
      if (tid == keep) {
        continue;
      }
      const auto it = controller.impl_->tab_uris.find(tid);
      const auto doc = (docs && it != controller.impl_->tab_uris.end()) ? docs->Find(it->second) : nullptr;
      if (doc && doc->is_pinned) {
        continue;
      }
      closing_tabs.push_back(tid);
    }
    break;
  }
  return FilterTrulyClosingUrisLocked(controller.impl_->tab_uris, closing_tabs);
}

std::vector<std::string> WorkbenchInternal::CollectClosingUrisForTabsToRight(const WorkbenchController& controller,
    std::string_view anchor_tab_id) {
  std::lock_guard lock(controller.impl_->mutex);
  const auto docs = controller.impl_->documents.lock();
  const std::string anchor = anchor_tab_id.empty() ? controller.impl_->active_tab_id : std::string(anchor_tab_id);
  std::vector<WorkbenchController::Impl::LeafGroupInfo> leaves;
  WorkbenchController::Impl::CollectLeaves(controller.impl_->editor_tree, leaves);
  std::vector<std::string> closing_tabs;
  for (const auto& leaf : leaves) {
    bool past = false;
    for (const auto& tid : leaf.tab_ids) {
      if (past) {
        const auto it = controller.impl_->tab_uris.find(tid);
        const auto doc = (docs && it != controller.impl_->tab_uris.end()) ? docs->Find(it->second) : nullptr;
        if (!doc || !doc->is_pinned) {
          closing_tabs.push_back(tid);
        }
      } else if (tid == anchor) {
        past = true;
      }
    }
    if (past) {
      break;
    }
  }
  return FilterTrulyClosingUrisLocked(controller.impl_->tab_uris, closing_tabs);
}

std::vector<std::string> WorkbenchInternal::CollectClosingUrisForGroup(const WorkbenchController& controller,
    std::size_t group_index) {
  std::lock_guard lock(controller.impl_->mutex);
  std::vector<WorkbenchController::Impl::LeafGroupInfo> leaves;
  WorkbenchController::Impl::CollectLeaves(controller.impl_->editor_tree, leaves);
  if (group_index >= leaves.size()) {
    return {};
  }
  return FilterTrulyClosingUrisLocked(controller.impl_->tab_uris, leaves[group_index].tab_ids);
}

void WorkbenchInternal::SetStatusTextResolver(WorkbenchController& controller,
    std::function<std::string(const StringVariant&)> resolver) {
  std::lock_guard lock(controller.impl_->mutex);
  controller.impl_->status_text_resolver = std::move(resolver);
}

void WorkbenchInternal::TriggerStatusAction(WorkbenchController& controller) {
  std::function<void()> cb;
  {
    std::lock_guard lock(controller.impl_->mutex);
    cb = std::move(controller.impl_->status_action_callback);
    controller.impl_->status_action_callback = nullptr;
  }
  controller.impl_->status_action_label.Set(StringVariant{});
  if (cb) {
    cb();
  }
}

} // namespace detail

} // namespace huxerui::ide
