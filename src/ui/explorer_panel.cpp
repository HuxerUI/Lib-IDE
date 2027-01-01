#include "ui/internal_ui.h"
#include "core/runtime_internal.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <huxerui/huxerui.h>

namespace huxerui::ide::ui {
namespace {

struct ExplorerNode final {
  std::string uri;
  std::string name;
  std::string rel_path;
  bool is_directory = false;
  std::shared_ptr<VirtualFile> file;
  std::vector<std::shared_ptr<ExplorerNode>> children;
  bool loaded = false;
  bool loading = false;
};

struct ExplorerController final {
  std::shared_ptr<VirtualFile> root_file;
  std::string root_uri;
  bool root_loaded = false;
  std::vector<std::shared_ptr<ExplorerNode>> roots;
  std::map<std::string, std::shared_ptr<ExplorerNode>, std::less<>> nodes_by_uri;
  std::set<std::string, std::less<>> expanded_uris;
  std::string selected_uri;
  std::uint64_t last_revealed_revision = 0;
  std::string clipboard_uri;
  bool clipboard_cut = false;
  IdeSubscription watch_subscription;
  TaskHandle pending_refresh;
  TaskHandle pending_reveal;
};

std::string LowerAscii(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (const char ch : input) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

std::string ExtractRelativePath(std::string_view root_uri, std::string_view child_uri) {
  if (root_uri.empty() || child_uri.size() <= root_uri.size()) {
    return {};
  }
  bool prefix_match = child_uri.starts_with(root_uri);
#if defined(_WIN32)
  if (!prefix_match && root_uri.starts_with("file://")) {
    prefix_match = (LowerAscii(child_uri.substr(0, root_uri.size())) == LowerAscii(root_uri));
  }
#endif
  if (!prefix_match) {
    return {};
  }
  std::size_t offset = root_uri.size();
  if (root_uri.back() != '/') {
    if (child_uri[offset] != '/') {
      return {};
    }
    ++offset;
  }
  return std::string(child_uri.substr(offset));
}

std::string BasenameOfUri(std::string_view uri) {
  const std::size_t slash = uri.find_last_of('/');
  return slash == std::string_view::npos ? std::string(uri) : std::string(uri.substr(slash + 1));
}

std::string ParentUriOf(std::string_view uri) {
  const std::string norm = NormalizeUri(uri);
  const std::size_t slash = norm.rfind('/');
  if (slash == std::string::npos || slash <= 7U) {
    return {};
  }
  return NormalizeUri(norm.substr(0, slash));
}

bool CanDropExplorerPayloadIntoDir(const ExplorerDragPayload& payload, std::string_view target_dir_uri) {
  if (payload.uri.empty() || target_dir_uri.empty()) {
    return false;
  }
  const std::string src = NormalizeUri(payload.uri);
  const std::string dst = NormalizeUri(target_dir_uri);
  if (src == dst) {
    return false;
  }
  if (payload.is_directory) {
    const std::string prefix = src.back() == '/' ? src : (src + "/");
    if (dst.starts_with(prefix)) {
      return false;
    }
  }
  return ParentUriOf(src) != dst;
}

bool IsPathGitIgnored(std::string_view rel_path, const std::vector<std::string>& ignored_paths) {
  if (rel_path.empty() || ignored_paths.empty()) {
    return false;
  }
  for (const auto& ig : ignored_paths) {
    if (ig.empty()) {
      continue;
    }
    if (rel_path == ig) {
      return true;
    }
    if (rel_path.size() > ig.size() && rel_path.starts_with(ig) && rel_path[ig.size()] == '/') {
      return true;
    }
  }
  return false;
}

Task<std::string> ComputeUniqueCopyNameAsync(std::shared_ptr<VirtualFile> target_dir, std::string original_name,
    bool is_directory) {
  std::set<std::string, std::less<>> existing;
  if (target_dir) {
    if (auto listed = co_await target_dir->ListChildrenAsync(); listed.Succeeded()) {
      for (const auto& child : listed.Value()) {
        if (child) {
          existing.insert(LowerAscii(child->Name()));
        }
      }
    }
  }
  if (!existing.contains(LowerAscii(original_name))) {
    co_return original_name;
  }
  std::string stem = original_name;
  std::string ext;
  if (!is_directory) {
    const std::size_t dot = original_name.rfind('.');
    if (dot != std::string::npos && dot > 0) {
      stem = original_name.substr(0, dot);
      ext = original_name.substr(dot);
    }
  }
  std::string first = stem + " copy" + ext;
  if (!existing.contains(LowerAscii(first))) {
    co_return first;
  }
  for (int idx = 2; idx < 1000; ++idx) {
    std::string candidate = stem + " copy " + std::to_string(idx) + ext;
    if (!existing.contains(LowerAscii(candidate))) {
      co_return candidate;
    }
  }
  co_return stem + " copy" + ext;
}

Task<IoResult<std::shared_ptr<VirtualFile>>> ResolveOrCreateRelativeDirectoryAsync(
    std::shared_ptr<VirtualFile> root_dir, std::string rel_path) {
  if (!root_dir || root_dir->Kind() != VirtualFileKind::Directory) {
    co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
        {IoErrorCode::NotDirectory, "Workspace root is not a directory"});
  }
  std::replace(rel_path.begin(), rel_path.end(), '\\', '/');
  std::vector<std::string> segments;
  std::size_t pos = 0;
  while (pos < rel_path.size()) {
    const std::size_t slash = rel_path.find('/', pos);
    const std::string seg =
        (slash == std::string::npos) ? rel_path.substr(pos) : rel_path.substr(pos, slash - pos);
    if (!seg.empty() && seg != ".") {
      if (seg == "..") {
        co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
            {IoErrorCode::InvalidEncoding, "Target folder cannot escape workspace root"});
      }
      segments.push_back(seg);
    }
    if (slash == std::string::npos) {
      break;
    }
    pos = slash + 1;
  }
  std::shared_ptr<VirtualFile> current = std::move(root_dir);
  for (const auto& seg : segments) {
    std::shared_ptr<VirtualFile> found;
    if (auto listed = co_await current->ListChildrenAsync(); listed.Succeeded()) {
      for (const auto& child : listed.Value()) {
        if (child && child->Name() == seg) {
          found = child;
          break;
        }
      }
    }
    if (found) {
      if (found->Kind() != VirtualFileKind::Directory) {
        co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
            {IoErrorCode::NotDirectory, "Target path segment is a file: " + seg});
      }
      current = std::move(found);
    } else {
      auto created = co_await current->CreateChildDirectoryAsync(seg);
      if (!created.Succeeded()) {
        co_return created;
      }
      current = std::move(created).Value();
    }
  }
  co_return IoResult<std::shared_ptr<VirtualFile>>::Success(std::move(current));
}

std::vector<std::shared_ptr<ExplorerNode>> BuildChildNodes(const std::vector<std::shared_ptr<VirtualFile>>& files,
    ExplorerController& ctrl) {
  std::vector<std::shared_ptr<ExplorerNode>> result;
  result.reserve(files.size());
  for (const auto& vf : files) {
    if (!vf) {
      continue;
    }
    const std::string uri = NormalizeUri(vf->Uri());
    auto node = std::make_shared<ExplorerNode>();
    node->uri = uri;
    node->name = std::string(vf->Name());
    node->rel_path = ExtractRelativePath(ctrl.root_uri, uri);
    node->is_directory = (vf->Kind() == VirtualFileKind::Directory);
    node->file = vf;
    if (const auto existing = ctrl.nodes_by_uri.find(uri); existing != ctrl.nodes_by_uri.end()) {
      node->children = existing->second->children;
      node->loaded = existing->second->loaded;
    }
    ctrl.nodes_by_uri[uri] = node;
    result.push_back(std::move(node));
  }
  // Standard IDE ordering: directories first, then files, case-insensitive alphabetical.
  std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
    if (a->is_directory != b->is_directory) {
      return a->is_directory;
    }
    const std::string la = LowerAscii(a->name);
    const std::string lb = LowerAscii(b->name);
    if (la != lb) {
      return la < lb;
    }
    return a->name < b->name;
  });
  return result;
}

Task<void> ReloadNodeChildrenAsync(std::shared_ptr<ExplorerController> ctrl, std::shared_ptr<ExplorerNode> node,
    State<std::uint64_t> revision) {
  if (!ctrl || !node || !node->file || !node->is_directory) {
    co_return;
  }
  node->loading = true;
  auto listed = co_await node->file->ListChildrenAsync();
  node->loading = false;
  if (listed.Succeeded()) {
    node->children = BuildChildNodes(listed.Value(), *ctrl);
    node->loaded = true;
    revision = static_cast<std::uint64_t>(revision) + 1;
  }
}

Task<void> ReloadRootAsync(std::shared_ptr<IdeRuntime> runtime, std::shared_ptr<ExplorerController> ctrl,
    std::string folder_uri, State<std::uint64_t> revision) {
  if (folder_uri.empty()) {
    ctrl->root_file.reset();
    ctrl->root_uri.clear();
    ctrl->root_loaded = false;
    ctrl->roots.clear();
    ctrl->nodes_by_uri.clear();
    revision = static_cast<std::uint64_t>(revision) + 1;
    co_return;
  }
  auto resolved = co_await runtime->Vfs()->ResolveAsync(folder_uri);
  if (!resolved.Succeeded()) {
    co_return;
  }
  ctrl->root_file = resolved.Value();
  ctrl->root_uri = NormalizeUri(folder_uri);
  auto listed = co_await ctrl->root_file->ListChildrenAsync();
  if (listed.Succeeded()) {
    ctrl->roots = BuildChildNodes(listed.Value(), *ctrl);
    ctrl->root_loaded = true;
    std::vector<std::string> ordered_expanded(ctrl->expanded_uris.begin(), ctrl->expanded_uris.end());
    std::sort(ordered_expanded.begin(), ordered_expanded.end(),
              [](const std::string& a, const std::string& b) { return a.size() < b.size(); });
    for (const auto& exp_uri : ordered_expanded) {
      if (const auto it = ctrl->nodes_by_uri.find(exp_uri); it != ctrl->nodes_by_uri.end()) {
        co_await ReloadNodeChildrenAsync(ctrl, it->second, revision);
      }
    }
    revision = static_cast<std::uint64_t>(revision) + 1;
  }
}

std::shared_ptr<ExplorerNode> FindChildBySegment(const std::vector<std::shared_ptr<ExplorerNode>>& nodes,
    std::string_view seg) {
  for (const auto& node : nodes) {
    if (node && node->name == seg) {
      return node;
    }
  }
#if defined(_WIN32)
  const std::string lower_seg = LowerAscii(seg);
  for (const auto& node : nodes) {
    if (node && LowerAscii(node->name) == lower_seg) {
      return node;
    }
  }
#endif
  return nullptr;
}

Task<void> RevealUriInTreeAsync(std::shared_ptr<ExplorerController> ctrl, std::string target_uri,
    State<std::uint64_t> revision, State<std::string> pending_scroll_uri, State<std::uint64_t> pending_scroll_rev) {
  const std::string norm = NormalizeUri(target_uri);
  const std::string rel = ExtractRelativePath(ctrl->root_uri, norm);
  if (rel.empty()) {
    co_return;
  }
  // Walk each segment top-down, loading unloaded ancestor directories before descending to deeper segments.
  std::shared_ptr<ExplorerNode> current;
  std::size_t pos = 0;
  while (pos < rel.size()) {
    const std::size_t slash = rel.find('/', pos);
    const bool is_dir_seg = (slash != std::string::npos);
    const std::string_view seg =
        is_dir_seg ? std::string_view(rel).substr(pos, slash - pos) : std::string_view(rel).substr(pos);
    const auto& search_list = current ? current->children : ctrl->roots;
    auto matched = FindChildBySegment(search_list, seg);
    if (!matched && current && !current->loaded) {
      co_await ReloadNodeChildrenAsync(ctrl, current, revision);
      matched = FindChildBySegment(current->children, seg);
    }
    if (!matched) {
      break;
    }
    current = std::move(matched);
    if (is_dir_seg) {
      ctrl->expanded_uris.insert(current->uri);
      if (current->is_directory && !current->loaded) {
        co_await ReloadNodeChildrenAsync(ctrl, current, revision);
      }
      pos = slash + 1;
    } else {
      break;
    }
  }
  const std::string canonical_target = current ? current->uri : norm;
  ctrl->selected_uri = canonical_target;
  revision = static_cast<std::uint64_t>(revision) + 1U;
  pending_scroll_uri = canonical_target;
  pending_scroll_rev = static_cast<std::uint64_t>(pending_scroll_rev) + 1U;
}

Task<void> ApplyFileChangesToPathIndexAsync(std::shared_ptr<IdeRuntime> runtime, std::shared_ptr<VirtualFile> root_file,
    std::string root_uri, std::vector<WorkspaceFileChange> changes) {
  bool needs_rescan = false;
  for (const auto& ch : changes) {
    if (ch.kind == "rescan") {
      needs_rescan = true;
      break;
    }
  }
  if (needs_rescan) {
    if (root_file) {
      (void)co_await runtime->Paths()->IndexDirectoryAsync(root_file, runtime->Workspace()->IgnoredDirectories());
    }
    co_return;
  }
  for (const auto& ch : changes) {
    const std::string norm = NormalizeUri(ch.uri);
    if (ch.kind == "removed") {
      runtime->Paths()->RemoveByUri(norm);
    } else if (ch.kind == "created" || ch.kind == "renamed") {
      const std::string rel = ExtractRelativePath(root_uri, norm);
      if (rel.empty() || runtime->Workspace()->IsPathIgnored(rel)) {
        continue;
      }
      auto resolved = co_await runtime->Vfs()->ResolveAsync(norm);
      if (!resolved.Succeeded()) {
        runtime->Paths()->RemoveByUri(norm);
        continue;
      }
      auto st = co_await resolved.Value()->StatAsync();
      if (st.Succeeded() && st->kind == VirtualFileKind::File) {
        runtime->Paths()->Upsert(IndexedFileEntry{
            .uri = norm,
            .relative_path = rel,
            .file_name = BasenameOfUri(norm),
        });
      }
    }
  }
}

struct GitDecoration {
  std::string letter;
  Color color;
};

bool NodeMatchesFilter(const std::shared_ptr<ExplorerNode>& node, std::string_view lower_filter) {
  if (lower_filter.empty()) {
    return true;
  }
  if (LowerAscii(node->name).find(lower_filter) != std::string::npos) {
    return true;
  }
  for (const auto& ch : node->children) {
    if (NodeMatchesFilter(ch, lower_filter)) {
      return true;
    }
  }
  return false;
}

std::vector<std::shared_ptr<ExplorerNode>> FilterNodes(const std::vector<std::shared_ptr<ExplorerNode>>& input,
    std::string_view lower_filter) {
  if (lower_filter.empty()) {
    return input;
  }
  std::vector<std::shared_ptr<ExplorerNode>> out;
  for (const auto& node : input) {
    if (NodeMatchesFilter(node, lower_filter)) {
      out.push_back(node);
    }
  }
  return out;
}

std::optional<std::size_t> FindVisibleRowIndex(const std::vector<std::shared_ptr<ExplorerNode>>& roots,
    const std::set<std::string, std::less<>>& expanded_uris, std::string_view lower_filter,
    std::string_view target_uri) {
  std::size_t index = 0;
  std::function<std::optional<std::size_t>(const std::vector<std::shared_ptr<ExplorerNode>>&)> walk =
      [&](const std::vector<std::shared_ptr<ExplorerNode>>& nodes) -> std::optional<std::size_t> {
    for (const auto& node : nodes) {
      if (!node) {
        continue;
      }
      const std::size_t cur_idx = index++;
      if (node->uri == target_uri) {
        return cur_idx;
      }
      if (node->is_directory && expanded_uris.count(node->uri) > 0U) {
        const auto children = FilterNodes(node->children, lower_filter);
        if (auto found = walk(children)) {
          return found;
        }
      }
    }
    return std::nullopt;
  };
  return walk(roots);
}

[[huxerui::composable]]
View ExplorerRow(const std::shared_ptr<ExplorerNode>& node, bool expanded, std::optional<GitDecoration> git_deco,
    bool dimmed_ignored, bool cut_pending, bool can_drop_here, bool is_drop_target,
    std::function<void(Point)> on_context_menu, std::function<void(const ExplorerDragPayload&)> on_drop_item,
    std::function<void(bool)> on_drop_hover) {
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = UseIdePalette(theme);
  const auto icon = ResolveFileIcon(node->name, node->is_directory, expanded, 14.0F);
  Color icon_tint = ResolveFileIconTint(node->name, node->is_directory, pal, theme.colors);
  Color name_color = git_deco ? git_deco->color : theme.colors.on_surface;
  if (cut_pending) {
    icon_tint = WithAlpha(icon_tint, 0.42F);
    name_color = WithAlpha(name_color, 0.45F);
  } else if (dimmed_ignored) {
    icon_tint = WithAlpha(icon_tint, 0.50F);
    name_color = WithAlpha(theme.colors.on_surface_variant, 0.56F);
  }

  ExplorerDragPayload drag_payload{
      .uri = node->uri,
      .name = node->name,
      .is_directory = node->is_directory,
  };
  auto drag_preview = [icon, icon_tint, name = node->name, pal, theme, dark]() -> View {
    return Row {
      icon ? View(Image(*icon).Tint(icon_tint).With(Frame{.width = 14.0F, .height = 14.0F})) : View{},
      Text(name)
          .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium),
                           .foreground = theme.colors.on_surface})
          .LineLimit(1),
    }.With(
        Padding(EdgeInsets::Symmetric(10.0F, 5.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.elevated_bg},
        Border(theme.colors.primary, 1.0F),
        CornerRadius(6.0F),
        Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.45F : 0.18F), .offset = {0.0F, 4.0F}, .blur_radius = 12.0F}
    );
  };

  View row = Row {
    icon ? View(Image(*icon).Tint(icon_tint).With(Frame{.width = 14.0F, .height = 14.0F})) : View{},
    Text(node->name)
        .Style(TextStyle{.font = Font::System(12.5F), .foreground = name_color})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Grow()),
    git_deco
        ? View(Text(git_deco->letter)
                   .Style(TextStyle{.font = Font::Monospace(10.5F).WithWeight(FontWeight::SemiBold),
                                    .foreground = cut_pending ? WithAlpha(git_deco->color, 0.45F) : git_deco->color})
                   .With(Padding(EdgeInsets::Symmetric(4.0F, 0.0F))))
        : View{},
  }.With(
      Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{is_drop_target ? WithAlpha(theme.colors.primary, dark ? 0.22F : 0.12F) : Color::Transparent()},
      Border(is_drop_target ? theme.colors.primary : Color::Transparent(), is_drop_target ? 1.0F : 0.0F),
      CornerRadius(4.0F),
      DragSource(std::move(drag_payload), std::move(drag_preview))
  ).On<ViewEvents::ContextMenuRequested>(std::move(on_context_menu));

  if (node->is_directory && can_drop_here) {
    const std::string target_uri = node->uri;
    row = std::move(row)
              .With(DropTarget::Accepts<ExplorerDragPayload>(
                  [target_uri](const ExplorerDragPayload& payload) {
                    return CanDropExplorerPayloadIntoDir(payload, target_uri);
                  }))
              .On<DropEvents<ExplorerDragPayload>::Entered>(
                  [on_drop_hover](const ExplorerDragPayload&, const DropEvent&) {
                    if (on_drop_hover) on_drop_hover(true);
                  })
              .On<DropEvents<ExplorerDragPayload>::Exited>(
                  [on_drop_hover](const ExplorerDragPayload&, const DropEvent&) {
                    if (on_drop_hover) on_drop_hover(false);
                  })
              .On<DropEvents<ExplorerDragPayload>::Dropped>(
                  [on_drop_hover, on_drop_item](const ExplorerDragPayload& payload, const DropEvent&) {
                    if (on_drop_hover) on_drop_hover(false);
                    if (on_drop_item) on_drop_item(payload);
                  });
  }
  return row;
}

enum class ExplorerPromptKind : std::uint8_t {
  NewFile = 1,
  NewFolder = 2,
  Rename = 3,
  Move = 4,
};

struct ExplorerPromptRequest final {
  ExplorerPromptKind kind = ExplorerPromptKind::NewFile;
  std::string target_uri;
  std::string context_label;
  std::string item_name;
  std::string initial_text;
  bool is_directory = false;
  std::vector<std::string> workspace_folders;
};

bool ValidateExplorerPathInput(std::string_view raw, bool allow_empty, bool allow_nested,
    std::vector<std::string>& out_segments) {
  out_segments.clear();
  std::string trimmed(raw);
  while (!trimmed.empty() && (trimmed.front() == ' ' || trimmed.front() == '\t')) {
    trimmed.erase(trimmed.begin());
  }
  while (!trimmed.empty() && (trimmed.back() == ' ' || trimmed.back() == '\t')) {
    trimmed.pop_back();
  }
  if (trimmed.empty()) {
    return allow_empty;
  }
  std::replace(trimmed.begin(), trimmed.end(), '\\', '/');
  if (trimmed.front() == '/' || trimmed.back() == '/') {
    return false;
  }
  if (trimmed.find_first_of(":*?\"<>|") != std::string::npos) {
    return false;
  }
  if (!allow_nested && trimmed.find('/') != std::string::npos) {
    return false;
  }
  std::size_t pos = 0;
  while (pos < trimmed.size()) {
    const std::size_t sep = trimmed.find('/', pos);
    const std::string seg =
        (sep == std::string::npos) ? trimmed.substr(pos) : trimmed.substr(pos, sep - pos);
    if (seg.empty() || seg == "." || seg == "..") {
      return false;
    }
    out_segments.push_back(seg);
    if (sep == std::string::npos) {
      break;
    }
    pos = sep + 1U;
  }
  return !out_segments.empty();
}

std::vector<std::string> CollectWorkspaceRelativeFolders(const std::shared_ptr<IdeRuntime>& runtime,
    const std::shared_ptr<ExplorerController>& ctrl, std::string_view exclude_subtree_rel) {
  std::set<std::string, std::less<>> unique_dirs;
  unique_dirs.insert(std::string{}); // Workspace root

  auto add_dir_and_ancestors = [&](std::string_view rel) {
    std::string cur(rel);
    while (!cur.empty() && cur.back() == '/') {
      cur.pop_back();
    }
    while (!cur.empty()) {
      if (!exclude_subtree_rel.empty() &&
          (cur == exclude_subtree_rel ||
           (cur.size() > exclude_subtree_rel.size() && cur.starts_with(exclude_subtree_rel) &&
            cur[exclude_subtree_rel.size()] == '/'))) {
        const std::size_t slash = cur.rfind('/');
        if (slash == std::string::npos) {
          break;
        }
        cur.resize(slash);
        continue;
      }
      unique_dirs.insert(cur);
      const std::size_t slash = cur.rfind('/');
      if (slash == std::string::npos) {
        break;
      }
      cur.resize(slash);
    }
  };

  if (ctrl) {
    for (const auto& [_, node] : ctrl->nodes_by_uri) {
      if (node && node->is_directory && !node->rel_path.empty()) {
        add_dir_and_ancestors(node->rel_path);
      }
    }
  }
  if (runtime && runtime->Paths()) {
    for (const auto& entry : runtime->Paths()->AllFiles()) {
      const std::size_t slash = entry.relative_path.rfind('/');
      if (slash != std::string::npos && slash > 0U) {
        add_dir_and_ancestors(std::string_view(entry.relative_path).substr(0, slash));
      }
    }
  }
  return std::vector<std::string>(unique_dirs.begin(), unique_dirs.end());
}

[[huxerui::composable]]
View ExplorerFileActionDialogBody(ExplorerPromptRequest req, DialogContext ctx,
    std::function<Task<IoResult<void>>(std::string input_text)> on_execute) {
  namespace s = ::huxerui_ide::strings;
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto tasks = UseTaskScope();
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const float card_radius = is_m3 ? 16.0F : (is_flat ? 6.0F : 12.0F);
  const float btn_radius = is_m3 ? 14.0F : (is_flat ? 4.0F : 6.0F);

  const bool is_move = (req.kind == ExplorerPromptKind::Move);
  const bool is_rename = (req.kind == ExplorerPromptKind::Rename);
  const bool is_new = (req.kind == ExplorerPromptKind::NewFile || req.kind == ExplorerPromptKind::NewFolder);

  const auto input = UseState<TextEditingValue>(
      is_rename ? TextEditingValueSelectStem(req.initial_text, req.is_directory)
                : (is_move ? TextEditingValueSelectAll(req.initial_text) : TextEditingValue{})
  );
  const auto error_msg = UseState(std::string{});
  const auto busy = UseState(false);
  const auto highlighted_idx = UseState<std::size_t>(0U);
  const auto focus = UseViewHandle();

  Lifecycle([focus] { focus.RequestFocus(); });

  const char* icon_id = "file_plus";
  std::string title;
  std::string placeholder;
  std::string confirm_lbl;
  switch (req.kind) {
    case ExplorerPromptKind::NewFile:
      icon_id = "file_plus";
      title = UseIdeString(s::explorer_dialog_new_file_title, "New File");
      placeholder = UseIdeString(s::explorer_new_file_placeholder, "File name...");
      confirm_lbl = UseIdeString(s::common_create, "Create");
      break;
    case ExplorerPromptKind::NewFolder:
      icon_id = "folder_plus";
      title = UseIdeString(s::explorer_dialog_new_folder_title, "New Folder");
      placeholder = UseIdeString(s::explorer_new_folder_placeholder, "Folder name...");
      confirm_lbl = UseIdeString(s::common_create, "Create");
      break;
    case ExplorerPromptKind::Rename:
      icon_id = "rename";
      title = UseIdeString(s::explorer_dialog_rename_title, "Rename");
      placeholder = UseIdeString(s::explorer_rename_placeholder, "New name...");
      confirm_lbl = UseIdeString(s::common_confirm, "Confirm");
      break;
    case ExplorerPromptKind::Move:
      icon_id = "folder_open";
      title = UseIdeString(s::explorer_dialog_move_title, "Move Item");
      placeholder = UseIdeString(s::explorer_move_placeholder, "Target folder (relative path, empty for root)...");
      confirm_lbl = UseIdeString(s::explorer_dialog_move_btn, "Move");
      break;
  }

  const std::string root_label = UseIdeString(s::explorer_dialog_workspace_root, "(Workspace Root)");
  const std::string cancel_lbl = UseIdeString(s::common_cancel, "Cancel");
  const std::string invalid_msg =
      UseIdeString(s::explorer_dialog_invalid_name, "Enter a valid name without '..' or leading/trailing slashes");
  const auto title_icon = ResolveIdeIcon(icon_id, 15.0F);
  const auto folder_icon = ResolveIdeIcon("folder", 13.0F);

  std::string subtitle;
  if (is_new) {
    const std::string folder_disp = req.context_label.empty() ? root_label : req.context_label;
    subtitle = UseIdeFormat(StringVariant::Format(s::explorer_dialog_parent_fmt, folder_disp),
                            "Target folder: " + folder_disp);
  } else if (is_rename) {
    subtitle = req.context_label.empty() ? req.item_name : req.context_label;
  } else {
    subtitle = UseIdeFormat(StringVariant::Format(s::explorer_dialog_moving_fmt, req.item_name),
                            "Move \"" + req.item_name + "\" to folder:");
  }

  std::vector<std::string> filtered_folders;
  bool exact_folder_exists = false;
  if (is_move) {
    const std::string q_lower = LowerAscii(input->text);
    for (const auto& dir : req.workspace_folders) {
      if (dir == input->text) {
        exact_folder_exists = true;
      }
      if (q_lower.empty() || LowerAscii(dir).find(q_lower) != std::string::npos ||
          (dir.empty() && LowerAscii(root_label).find(q_lower) != std::string::npos)) {
        filtered_folders.push_back(dir);
      }
    }
  }

  auto submit = [input, error_msg, busy, invalid_msg, is_move, is_rename, ctx, tasks, on_execute] {
    if (static_cast<bool>(busy)) {
      return;
    }
    std::vector<std::string> segs;
    if (!ValidateExplorerPathInput(input->text, is_move, !is_rename, segs)) {
      error_msg = invalid_msg;
      return;
    }
    std::string normalized;
    for (std::size_t i = 0; i < segs.size(); ++i) {
      if (i > 0U) normalized.push_back('/');
      normalized += segs[i];
    }
    busy = true;
    error_msg = std::string{};
    tasks.Launch([normalized, busy, error_msg, ctx, on_execute]() -> Task<void> {
      auto res = co_await on_execute(normalized);
      busy = false;
      if (res.Succeeded()) {
        (void)ctx.Dismiss();
      } else {
        error_msg = res.Error().message.empty() ? std::string("Operation failed") : res.Error().message;
      }
    });
  };

  View folder_picker_section;
  if (is_move) {
    const std::size_t cur_hi =
        filtered_folders.empty() ? 0U : std::min(static_cast<std::size_t>(highlighted_idx), filtered_folders.size() - 1U);
    std::vector<View> rows;
    rows.reserve(filtered_folders.size());
    for (std::size_t i = 0; i < filtered_folders.size(); ++i) {
      const std::string dir = filtered_folders[i];
      const bool active = (i == cur_hi);
      const std::string label = dir.empty() ? root_label : dir;
      rows.push_back(
          Row {
            folder_icon ? View(Image(*folder_icon)
                                   .Tint(active ? theme.colors.primary : pal.muted_text)
                                   .With(Frame{.width = 13.0F, .height = 13.0F}))
                        : View{},
            Text(label)
                .Style(TextStyle{
                    .font = dir.empty() ? Font::System(12.0F).WithWeight(FontWeight::Medium) : Font::Monospace(11.5F),
                    .foreground = active ? theme.colors.primary : theme.colors.on_surface,
                })
                .LineLimit(1)
                .Overflow(TextOverflow::StartEllipsis)
                .With(Grow()),
          }.With(
              Frame{.height = 26.0F},
              Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
              Spacing(7.0F),
              CrossAlign(CrossAxisAlignment::Center),
              Background{active ? pal.active_bg : Color::Transparent()},
              CornerRadius(5.0F),
              PointerCursor(PointerCursorKind::Hand),
              Tooltip(label)
          )
              .Key("exp-move-dir-" + std::to_string(i))
              .OnClick([input, highlighted_idx, error_msg, i, dir] {
                highlighted_idx = i;
                input = TextEditingValueCaretAtEnd(dir);
                error_msg = std::string{};
              })
      );
    }

    View create_hint;
    std::vector<std::string> preview_segs;
    if (!input->text.empty() && !exact_folder_exists &&
        ValidateExplorerPathInput(input->text, false, true, preview_segs)) {
      std::string joined;
      for (std::size_t i = 0; i < preview_segs.size(); ++i) {
        if (i > 0U) joined.push_back('/');
        joined += preview_segs[i];
      }
      create_hint = Text(UseIdeFormat(StringVariant::Format(s::explorer_dialog_will_create_fmt, joined),
                                      "Will create folder: " + joined))
                        .Style(TextStyle{.font = Font::System(11.0F), .foreground = theme.colors.primary})
                        .LineLimit(1)
                        .Overflow(TextOverflow::Ellipsis);
    }

    folder_picker_section = Column {
      !rows.empty()
          ? View(ScrollView(Column(std::move(rows))
                                .With(Padding(EdgeInsets::All(4.0F)), Spacing(1.0F),
                                      CrossAlign(CrossAxisAlignment::Stretch)))
                     .With(
                         Frame{.max_height = 172.0F},
                         ScrollBar(),
                         Background{pal.sidebar_bg},
                         Border(pal.hairline, 1.0F),
                         CornerRadius(6.0F)
                     ))
          : View{},
      std::move(create_hint),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
  }

  const std::string err = static_cast<std::string>(error_msg);
  const bool is_busy = static_cast<bool>(busy);
  const std::string hint =
      is_move ? UseIdeString(s::explorer_dialog_move_hint,
                             "Pick an existing folder below or enter a new relative path (empty for root)")
              : (is_new ? UseIdeString(s::explorer_dialog_new_hint, "Supports nested paths such as src/utils/helper.h")
                        : std::string{});

  return Column {
    Row {
      title_icon ? View(Image(*title_icon).Tint(theme.colors.primary).With(Frame{.width = 15.0F, .height = 15.0F}))
                 : View{},
      Text(title)
          .Style(TextStyle{.font = Font::System(14.0F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface})
          .With(Grow()),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
    WithOptionalTooltip(
        Text(subtitle)
            .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant})
            .LineLimit(1)
            .Overflow(TextOverflow::MiddleEllipsis),
        subtitle),
    TextField(input)
        .Placeholder(placeholder)
        .OnChanged([input, error_msg, highlighted_idx](const TextEditingValue& val) {
          input = val;
          error_msg = std::string{};
          highlighted_idx = std::size_t{0U};
        })
        .OnSubmitted(submit)
        .With(focus, Enabled(!is_busy))
        .On<ViewEvents::KeyIntercept>([is_move, filtered_folders, highlighted_idx, input, error_msg,
                                       ctx](const KeyEvent& ev) {
          if (ev.type != KeyEventType::Down) {
            return false;
          }
          if (ev.key == Key::Escape) {
            (void)ctx.Dismiss();
            return true;
          }
          if (is_move && !filtered_folders.empty()) {
            const std::size_t count = filtered_folders.size();
            const std::size_t cur = std::min(static_cast<std::size_t>(highlighted_idx), count - 1U);
            if (ev.key == Key::ArrowDown) {
              const std::size_t next = (cur + 1U) % count;
              highlighted_idx = next;
              input = TextEditingValueCaretAtEnd(filtered_folders[next]);
              error_msg = std::string{};
              return true;
            }
            if (ev.key == Key::ArrowUp) {
              const std::size_t next = (cur == 0U) ? (count - 1U) : (cur - 1U);
              highlighted_idx = next;
              input = TextEditingValueCaretAtEnd(filtered_folders[next]);
              error_msg = std::string{};
              return true;
            }
          }
          return false;
        })
        .Key("explorer-action-input"),
    std::move(folder_picker_section),
    !hint.empty() && err.empty()
        ? View(Text(hint).Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text}))
        : View{},
    err.empty()
        ? View{}
        : View(Text(err).Style(TextStyle{.font = Font::System(11.5F), .foreground = theme.colors.error})),
    Row {
      Spacer().With(Grow()),
      Button(cancel_lbl)
          .With(Frame{.height = 30.0F}, Enabled(!is_busy), CornerRadius(btn_radius))
          .OnClick([ctx] { (void)ctx.Dismiss(); })
          .Key("explorer-action-cancel"),
      Button(confirm_lbl)
          .With(
              Frame{.height = 30.0F},
              Enabled(!is_busy),
              Background{theme.colors.primary},
              Foreground(theme.colors.on_primary),
              Border(Color::Transparent(), 0.0F),
              CornerRadius(btn_radius)
          )
          .OnClick(submit)
          .Key("explorer-action-confirm"),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
  }.With(
      Frame{.width = is_move ? 450.0F : 420.0F, .max_width = 480.0F},
      Padding(EdgeInsets::All(18.0F)),
      Spacing(10.0F),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.elevated_bg},
      Border(is_m3 ? pal.hairline : pal.strong_border, 1.0F),
      CornerRadius(card_radius),
      Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.50F : 0.18F), .offset = {0.0F, 10.0F}, .blur_radius = 28.0F}
  ).Key("explorer-action-dialog");
}

/// Keyed by active folder URI so switching folders cleanly remounts Lifecycle without
/// ever launching tasks during composition.
[[huxerui::composable]]
View ExplorerTreeBody(std::shared_ptr<IdeRuntime> runtime, std::string folder_uri, std::string workspace_title) {
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto tasks = UseTaskScope();
  const auto menu = UseMenu();
  const auto dialog = UseDialog();
  const auto clipboard = TryUseClipboard();
  const auto application = TryUseApplication();

  auto revision = UseState<std::uint64_t>(0);
  auto filter_open = UseState(false);
  auto filter_query = UseState(TextEditingValue{});
  auto filter_focus = UseViewHandle();
  auto tree_scroll = UseScrollController();
  auto pending_scroll_uri = UseState(std::string{});
  auto pending_scroll_rev = UseState<std::uint64_t>(0);
  auto drop_target_uri = UseState(std::string{});
  (void)static_cast<std::uint64_t>(runtime->Settings()->ObservableRevision());
  const bool dim_ignored_enabled = runtime->Settings()->GetBool("explorer.dimIgnoredFiles", true);

  Lifecycle(
      [filter_focus, open = static_cast<bool>(filter_open)] {
        if (open) {
          filter_focus.RequestFocus();
        }
      },
      static_cast<bool>(filter_open)
  );

  auto ctrl_state = UseState<std::shared_ptr<ExplorerController>>(nullptr);
  if (!ctrl_state.Get()) {
    ctrl_state = std::make_shared<ExplorerController>();
  }
  const auto ctrl = ctrl_state.Get();

  Lifecycle([runtime, ctrl, tasks, revision, folder_uri] {
    ctrl->pending_refresh.Cancel();
    ctrl->pending_refresh = tasks.Launch([runtime, ctrl, folder_uri, revision]() -> Task<void> {
      co_await ReloadRootAsync(runtime, ctrl, folder_uri, revision);
    });

    ctrl->watch_subscription = runtime->Workspace()->SubscribeFileChanges(
        [runtime, ctrl, tasks, folder_uri, revision](std::vector<WorkspaceFileChange> changes) {
          ctrl->pending_refresh.Cancel();
          ctrl->pending_refresh = tasks.Launch(
              [runtime, ctrl, folder_uri, revision, batch = std::move(changes)]() mutable -> Task<void> {
                co_await ReloadRootAsync(runtime, ctrl, folder_uri, revision);
                co_await ApplyFileChangesToPathIndexAsync(runtime, ctrl->root_file, folder_uri, std::move(batch));
              }
          );
        }
    );

    return [ctrl] {
      ctrl->pending_refresh.Cancel();
      ctrl->pending_reveal.Cancel();
      ctrl->watch_subscription.Reset();
    };
  });

  // React to RevealInExplorer requests via Lifecycle so unexpanded ancestor folders load asynchronously,
  // re-revealing the same file works reliably, and the tree scrolls the revealed item into view.
  const std::string reveal_uri = detail::WorkbenchInternal::ObservableRevealExplorerUri(*runtime->Workbench());
  const std::uint64_t reveal_rev = detail::WorkbenchInternal::ObservableRevealExplorerRevision(*runtime->Workbench());
  const bool root_loaded = ctrl->root_loaded;
  Lifecycle(
      [ctrl, tasks, revision, reveal_uri, reveal_rev, root_loaded, filter_open, filter_query, pending_scroll_uri,
       pending_scroll_rev] {
        if (reveal_rev == 0U || reveal_rev == ctrl->last_revealed_revision || reveal_uri.empty() || !root_loaded) {
          return;
        }
        ctrl->last_revealed_revision = reveal_rev;
        if (!filter_query->text.empty()) {
          const std::string base_lower = LowerAscii(BasenameOfUri(reveal_uri));
          if (base_lower.find(LowerAscii(filter_query->text)) == std::string::npos) {
            filter_query = TextEditingValue{};
            filter_open = false;
          }
        }
        ctrl->pending_reveal.Cancel();
        ctrl->pending_reveal = tasks.Launch([ctrl, reveal_uri, revision, pending_scroll_uri,
                                             pending_scroll_rev]() -> Task<void> {
          co_await RevealUriInTreeAsync(ctrl, reveal_uri, revision, pending_scroll_uri, pending_scroll_rev);
        });
      },
      reveal_rev,
      reveal_uri,
      root_loaded
  );

  // Build Git status decoration lookup map from reactive Git status.
  const GitRepositorySummary git_summary = runtime->Git()->ObservableStatus();
  std::map<std::string, GitDecoration, std::less<>> git_decos;
  if (git_summary.is_repository) {
    for (const auto& ch : git_summary.changes) {
      if (ch.conflicted) {
        git_decos[ch.path] = {"C", pal.git_warning};
      } else if (ch.deleted) {
        git_decos[ch.path] = {"D", pal.git_deleted};
      } else if (ch.untracked) {
        git_decos[ch.path] = {"U", pal.git_added};
      } else if (ch.staged || ch.unstaged) {
        git_decos[ch.path] = {"M", pal.git_modified};
      }
    }
  }

  const std::uint64_t rev = revision;
  (void)rev;

  const bool can_create = ctrl->root_file && ctrl->root_file->Capabilities().can_create_children;
  const auto file_plus_icon = ResolveIdeIcon("file_plus", 14.0F);
  const auto folder_plus_icon = ResolveIdeIcon("folder_plus", 14.0F);
  const auto collapse_icon = ResolveIdeIcon("collapse_all", 14.0F);
  const auto refresh_icon = ResolveIdeIcon("refresh", 14.0F);
  const auto close_icon = ResolveIdeIcon("close", 13.0F);

  auto show_file_action_dialog = [dialog](ExplorerPromptRequest req,
                                          std::function<Task<IoResult<void>>(std::string)> on_execute) {
    auto layer_id = std::make_shared<LayerId>();
    *layer_id = dialog.Show(
        DialogFactory([req = std::move(req), on_execute = std::move(on_execute)](DialogContext ctx) -> View {
          return ExplorerFileActionDialogBody(req, std::move(ctx), on_execute);
        }),
        DialogOptions{
            .dismiss_on_outside_press = true,
            .dismiss_on_cancel = true,
            .on_dismiss_request = [dialog, layer_id] { (void)dialog.Dismiss(*layer_id); },
        }
    );
  };

  auto begin_create = [runtime, ctrl, folder_uri, revision, show_file_action_dialog](int mode, std::string dir_uri) {
    const bool is_dir = (mode == 2);
    std::shared_ptr<VirtualFile> base_dir = ctrl->root_file;
    std::string context_rel;
    if (!dir_uri.empty() && dir_uri != ctrl->root_uri) {
      if (const auto it = ctrl->nodes_by_uri.find(dir_uri); it != ctrl->nodes_by_uri.end() && it->second->is_directory) {
        base_dir = it->second->file;
        context_rel = it->second->rel_path;
      }
    }
    if (!base_dir) {
      return;
    }
    ExplorerPromptRequest req{
        .kind = is_dir ? ExplorerPromptKind::NewFolder : ExplorerPromptKind::NewFile,
        .target_uri = dir_uri,
        .context_label = context_rel,
    };
    show_file_action_dialog(
        std::move(req),
        [runtime, ctrl, folder_uri, revision, base_dir, dir_uri, is_dir](std::string rel_input) -> Task<IoResult<void>> {
          std::vector<std::string> segs;
          if (!ValidateExplorerPathInput(rel_input, false, true, segs)) {
            co_return IoResult<void>::Failure({IoErrorCode::InvalidEncoding, "Invalid name"});
          }
          std::shared_ptr<VirtualFile> parent_dir = base_dir;
          if (segs.size() > 1U) {
            std::string nested_dirs;
            for (std::size_t i = 0; i + 1U < segs.size(); ++i) {
              if (i > 0U) nested_dirs.push_back('/');
              nested_dirs += segs[i];
            }
            auto resolved_dir = co_await ResolveOrCreateRelativeDirectoryAsync(base_dir, nested_dirs);
            if (!resolved_dir.Succeeded()) {
              co_return IoResult<void>::Failure(resolved_dir.Error());
            }
            parent_dir = std::move(resolved_dir).Value();
          }
          const std::string& leaf_name = segs.back();
          auto created = is_dir ? co_await parent_dir->CreateChildDirectoryAsync(leaf_name)
                                : co_await parent_dir->CreateChildFileAsync(leaf_name);
          if (!created.Succeeded()) {
            co_return IoResult<void>::Failure(created.Error());
          }
          if (!dir_uri.empty()) {
            ctrl->expanded_uris.insert(NormalizeUri(dir_uri));
          }
          ctrl->expanded_uris.insert(NormalizeUri(parent_dir->Uri()));
          const std::string child_uri = NormalizeUri(created.Value()->Uri());
          ctrl->selected_uri = child_uri;
          co_await ReloadRootAsync(runtime, ctrl, folder_uri, revision);
          if (!is_dir) {
            const std::string rel = ExtractRelativePath(folder_uri, child_uri);
            if (!rel.empty()) {
              runtime->Paths()->Upsert(IndexedFileEntry{
                  .uri = child_uri,
                  .relative_path = rel,
                  .file_name = std::string(created.Value()->Name()),
              });
            }
            (void)co_await runtime->Documents()->OpenFileAsync(created.Value());
          }
          if (IdeGitService::IsSupported()) {
            (void)co_await runtime->Git()->RefreshStatusAsync();
          }
          co_return IoResult<void>::Success();
        }
    );
  };

  auto begin_rename = [runtime, ctrl, folder_uri, revision, show_file_action_dialog](std::string node_uri,
      std::string current_name) {
    std::shared_ptr<ExplorerNode> target_node;
    if (const auto it = ctrl->nodes_by_uri.find(node_uri); it != ctrl->nodes_by_uri.end()) {
      target_node = it->second;
    }
    if (!target_node || !target_node->file) {
      return;
    }
    ExplorerPromptRequest req{
        .kind = ExplorerPromptKind::Rename,
        .target_uri = node_uri,
        .context_label = target_node->rel_path,
        .item_name = current_name,
        .initial_text = current_name,
        .is_directory = target_node->is_directory,
    };
    show_file_action_dialog(
        std::move(req),
        [runtime, ctrl, folder_uri, revision, target_node](std::string new_name) -> Task<IoResult<void>> {
          if (new_name == target_node->name) {
            co_return IoResult<void>::Success();
          }
          const std::string old_uri = target_node->uri;
          auto renamed = co_await target_node->file->RenameAsync(new_name);
          if (!renamed.Succeeded()) {
            co_return IoResult<void>::Failure(renamed.Error());
          }
          (void)runtime->Documents()->NotifyFileRenamed(old_uri, renamed.Value());
          runtime->Paths()->RemoveByUri(old_uri);
          const std::string new_uri = NormalizeUri(renamed.Value()->Uri());
          const std::string rel = ExtractRelativePath(folder_uri, new_uri);
          if (!target_node->is_directory && !rel.empty()) {
            runtime->Paths()->Upsert(IndexedFileEntry{
                .uri = new_uri,
                .relative_path = rel,
                .file_name = std::string(renamed.Value()->Name()),
            });
          }
          ctrl->selected_uri = new_uri;
          co_await ReloadRootAsync(runtime, ctrl, folder_uri, revision);
          if (IdeGitService::IsSupported()) {
            (void)co_await runtime->Git()->RefreshStatusAsync();
          }
          runtime->Workbench()->SetStatusMessage("Renamed to " + new_name, false);
          co_return IoResult<void>::Success();
        }
    );
  };

  auto begin_move = [runtime, ctrl, folder_uri, revision, show_file_action_dialog](std::string node_uri,
      std::string current_parent_rel) {
    std::shared_ptr<ExplorerNode> target_node;
    if (const auto it = ctrl->nodes_by_uri.find(node_uri); it != ctrl->nodes_by_uri.end()) {
      target_node = it->second;
    }
    if (!target_node || !target_node->file || !ctrl->root_file) {
      return;
    }
    const std::string exclude_rel = target_node->is_directory ? target_node->rel_path : std::string{};
    ExplorerPromptRequest req{
        .kind = ExplorerPromptKind::Move,
        .target_uri = node_uri,
        .context_label = target_node->rel_path,
        .item_name = target_node->name,
        .initial_text = std::move(current_parent_rel),
        .is_directory = target_node->is_directory,
        .workspace_folders = CollectWorkspaceRelativeFolders(runtime, ctrl, exclude_rel),
    };
    show_file_action_dialog(
        std::move(req),
        [runtime, ctrl, folder_uri, revision, target_node](std::string rel_dest) -> Task<IoResult<void>> {
          auto dest_dir_res = co_await ResolveOrCreateRelativeDirectoryAsync(ctrl->root_file, rel_dest);
          if (!dest_dir_res.Succeeded()) {
            co_return IoResult<void>::Failure(dest_dir_res.Error());
          }
          const std::string old_uri = target_node->uri;
          auto moved = co_await target_node->file->MoveToAsync(dest_dir_res.Value(), target_node->name);
          if (!moved.Succeeded()) {
            co_return IoResult<void>::Failure(moved.Error());
          }
          (void)runtime->Documents()->NotifyFileRenamed(old_uri, moved.Value());
          runtime->Paths()->RemoveByUri(old_uri);
          const std::string new_uri = NormalizeUri(moved.Value()->Uri());
          const std::string rel = ExtractRelativePath(folder_uri, new_uri);
          if (!target_node->is_directory && !rel.empty()) {
            runtime->Paths()->Upsert(IndexedFileEntry{
                .uri = new_uri,
                .relative_path = rel,
                .file_name = std::string(moved.Value()->Name()),
            });
          }
          ctrl->expanded_uris.insert(NormalizeUri(dest_dir_res.Value()->Uri()));
          ctrl->selected_uri = new_uri;
          co_await ReloadRootAsync(runtime, ctrl, folder_uri, revision);
          if (IdeGitService::IsSupported()) {
            (void)co_await runtime->Git()->RefreshStatusAsync();
          }
          runtime->Workbench()->SetStatusMessage("Moved to " + (rel.empty() ? target_node->name : rel), false);
          co_return IoResult<void>::Success();
        }
    );
  };

  auto paste_into_dir = [runtime, ctrl, tasks, folder_uri, revision](std::shared_ptr<VirtualFile> target_dir) {
    if (!target_dir || ctrl->clipboard_uri.empty()) {
      return;
    }
    const std::string src_uri = ctrl->clipboard_uri;
    const bool is_cut = ctrl->clipboard_cut;
    tasks.Launch([runtime, ctrl, folder_uri, revision, target_dir, src_uri, is_cut]() -> Task<void> {
      auto resolved = co_await runtime->Vfs()->ResolveAsync(src_uri);
      if (!resolved.Succeeded() || !resolved.Value()) {
        runtime->Workbench()->SetStatusMessage("Paste failed: source no longer exists", true);
        ctrl->clipboard_uri.clear();
        ctrl->clipboard_cut = false;
        revision = static_cast<std::uint64_t>(revision) + 1;
        co_return;
      }
      auto src_file = resolved.Value();
      const bool is_dir = (src_file->Kind() == VirtualFileKind::Directory);
      std::string dest_name = std::string(src_file->Name());
      if (!is_cut) {
        dest_name = co_await ComputeUniqueCopyNameAsync(target_dir, dest_name, is_dir);
      }
      auto res = is_cut ? co_await src_file->MoveToAsync(target_dir, dest_name)
                        : co_await src_file->CopyToAsync(target_dir, dest_name);
      if (!res.Succeeded()) {
        runtime->Workbench()->SetStatusMessage(
            (is_cut ? "Move failed: " : "Paste failed: ") + res.Error().message, true);
        co_return;
      }
      const std::string new_uri = NormalizeUri(res.Value()->Uri());
      if (is_cut) {
        (void)runtime->Documents()->NotifyFileRenamed(src_uri, res.Value());
        runtime->Paths()->RemoveByUri(src_uri);
        ctrl->clipboard_uri.clear();
        ctrl->clipboard_cut = false;
      }
      const std::string rel = ExtractRelativePath(folder_uri, new_uri);
      if (!is_dir && !rel.empty()) {
        runtime->Paths()->Upsert(IndexedFileEntry{
            .uri = new_uri,
            .relative_path = rel,
            .file_name = std::string(res.Value()->Name()),
        });
      }
      ctrl->expanded_uris.insert(NormalizeUri(target_dir->Uri()));
      ctrl->selected_uri = new_uri;
      co_await ReloadRootAsync(runtime, ctrl, folder_uri, revision);
      if (IdeGitService::IsSupported()) {
        (void)co_await runtime->Git()->RefreshStatusAsync();
      }
      runtime->Workbench()->SetStatusMessage(
          (is_cut ? "Moved " : "Copied ") + std::string(res.Value()->Name()), false);
    });
  };

  auto move_uri_into_dir = [runtime, ctrl, tasks, folder_uri, revision](std::string src_uri,
      std::shared_ptr<VirtualFile> target_dir) {
    if (!target_dir || src_uri.empty()) {
      return;
    }
    tasks.Launch([runtime, ctrl, folder_uri, revision, src_uri = std::move(src_uri),
                  target_dir = std::move(target_dir)]() -> Task<void> {
      const std::string norm_src = NormalizeUri(src_uri);
      std::shared_ptr<VirtualFile> src_file;
      if (const auto it = ctrl->nodes_by_uri.find(norm_src); it != ctrl->nodes_by_uri.end() && it->second) {
        src_file = it->second->file;
      }
      if (!src_file) {
        if (auto resolved = co_await runtime->Vfs()->ResolveAsync(norm_src); resolved.Succeeded()) {
          src_file = resolved.Value();
        }
      }
      if (!src_file || !src_file->Capabilities().can_mutate_tree || !target_dir->Capabilities().can_create_children) {
        co_return;
      }
      const bool is_dir = (src_file->Kind() == VirtualFileKind::Directory);
      const std::string dest_name = std::string(src_file->Name());
      auto moved = co_await src_file->MoveToAsync(target_dir, dest_name);
      if (!moved.Succeeded()) {
        runtime->Workbench()->SetStatusMessage("Move failed: " + moved.Error().message, true);
        co_return;
      }
      const std::string new_uri = NormalizeUri(moved.Value()->Uri());
      (void)runtime->Documents()->NotifyFileRenamed(norm_src, moved.Value());
      runtime->Paths()->RemoveByUri(norm_src);
      const std::string rel = ExtractRelativePath(folder_uri, new_uri);
      if (!is_dir && !rel.empty()) {
        runtime->Paths()->Upsert(IndexedFileEntry{
            .uri = new_uri,
            .relative_path = rel,
            .file_name = std::string(moved.Value()->Name()),
        });
      }
      ctrl->expanded_uris.insert(NormalizeUri(target_dir->Uri()));
      ctrl->selected_uri = new_uri;
      co_await ReloadRootAsync(runtime, ctrl, folder_uri, revision);
      if (is_dir && ctrl->root_file) {
        (void)co_await runtime->Paths()->IndexDirectoryAsync(
            ctrl->root_file, runtime->Workspace()->IgnoredDirectories());
      }
      if (IdeGitService::IsSupported()) {
        (void)co_await runtime->Git()->RefreshStatusAsync();
      }
      runtime->Workbench()->SetStatusMessage("Moved to " + (rel.empty() ? dest_name : rel), false);
    });
  };

  auto duplicate_node = [runtime, ctrl, tasks, folder_uri, revision](std::shared_ptr<ExplorerNode> node) {
    if (!node || !node->file) {
      return;
    }
    tasks.Launch([runtime, ctrl, folder_uri, revision, node]() -> Task<void> {
      auto parent_res = co_await node->file->ParentAsync();
      std::shared_ptr<VirtualFile> target_dir =
          (parent_res.Succeeded() && parent_res.Value().has_value()) ? *parent_res.Value() : ctrl->root_file;
      if (!target_dir) {
        co_return;
      }
      const std::string copy_name = co_await ComputeUniqueCopyNameAsync(target_dir, node->name, node->is_directory);
      auto copied = co_await node->file->CopyToAsync(target_dir, copy_name);
      if (!copied.Succeeded()) {
        runtime->Workbench()->SetStatusMessage("Duplicate failed: " + copied.Error().message, true);
        co_return;
      }
      const std::string new_uri = NormalizeUri(copied.Value()->Uri());
      const std::string rel = ExtractRelativePath(folder_uri, new_uri);
      if (!node->is_directory && !rel.empty()) {
        runtime->Paths()->Upsert(IndexedFileEntry{
            .uri = new_uri,
            .relative_path = rel,
            .file_name = std::string(copied.Value()->Name()),
        });
      }
      ctrl->selected_uri = new_uri;
      co_await ReloadRootAsync(runtime, ctrl, folder_uri, revision);
      if (IdeGitService::IsSupported()) {
        (void)co_await runtime->Git()->RefreshStatusAsync();
      }
      runtime->Workbench()->SetStatusMessage("Duplicated as " + copy_name, false);
    });
  };

  auto confirm_delete = [runtime, ctrl, tasks, dialog, folder_uri, revision](std::shared_ptr<ExplorerNode> node) {
    if (!node || !node->file) {
      return;
    }
    namespace s = ::huxerui_ide::strings;
    const std::string title = GetIdeString(runtime.get(), s::explorer_delete_title, "Delete Item?");
    const std::string msg = GetIdeFormat(runtime.get(),
        StringVariant::Format(s::explorer_delete_body_fmt, node->rel_path.empty() ? node->name : node->rel_path),
        "Permanently delete \"" + (node->rel_path.empty() ? node->name : node->rel_path) + "\"?");
    dialog.Show(
        title,
        msg,
        GetIdeString(runtime.get(), s::common_delete, "Delete"),
        GetIdeString(runtime.get(), s::common_cancel, "Cancel"),
        [runtime, ctrl, tasks, folder_uri, revision, node] {
          tasks.Launch([runtime, ctrl, folder_uri, revision, node]() -> Task<void> {
            auto del = co_await node->file->DeleteAsync();
            if (del.Succeeded()) {
              (void)runtime->Documents()->Close(node->uri);
              runtime->Paths()->RemoveByUri(node->uri);
              co_await ReloadRootAsync(runtime, ctrl, folder_uri, revision);
              if (IdeGitService::IsSupported()) {
                (void)co_await runtime->Git()->RefreshStatusAsync();
              }
              runtime->Workbench()->SetStatusMessage("Deleted " + node->name, false);
            } else {
              runtime->Workbench()->SetStatusMessage("Delete failed: " + del.Error().message, true);
            }
          });
        },
        [] {}
    );
  };

  auto open_node_context_menu = [runtime, ctrl, tasks, menu, clipboard, application, folder_uri, revision, git_summary,
                                 begin_create, begin_rename, begin_move, paste_into_dir, duplicate_node,
                                 confirm_delete](const std::shared_ptr<ExplorerNode>& node, Point pt) {
    if (!node || !node->file) {
      return;
    }
    namespace s = ::huxerui_ide::strings;
    const auto caps = node->file->Capabilities();
    std::vector<MenuEntry> entries;
    if (node->is_directory) {
      if (caps.can_create_children) {
        entries.push_back(MakeIdeMenuItem("file_plus", GetIdeString(runtime.get(), s::explorer_ctx_new_file, "New File..."),
                                          [begin_create, u = node->uri] { begin_create(1, u); }));
        entries.push_back(MakeIdeMenuItem("folder_plus", GetIdeString(runtime.get(), s::explorer_ctx_new_folder, "New Folder..."),
                                          [begin_create, u = node->uri] { begin_create(2, u); }));
        entries.push_back(MenuSection{});
      }
    } else {
      entries.push_back(MakeIdeMenuItem("file", GetIdeString(runtime.get(), s::explorer_ctx_open, "Open"), [runtime, tasks, vf = node->file] {
        tasks.Launch([runtime, vf]() -> Task<void> { (void)co_await runtime->Documents()->OpenFileAsync(vf); });
      }));
      if (git_summary.is_repository && !node->rel_path.empty()) {
        entries.push_back(MakeIdeMenuItem("file_diff", GetIdeString(runtime.get(), s::git_open_diff, "Open Changes (Diff)"),
                                          [runtime, tasks, node] {
                                            tasks.Launch([runtime, node]() -> Task<void> {
                                              auto head = co_await runtime->Git()->ReadHeadFileTextAsync(node->rel_path);
                                              auto curr = co_await node->file->ReadTextAsync();
                                              runtime->OpenDiffView(DiffSessionRequest{
                                                  .uri = "diff://git/" + node->rel_path,
                                                  .title = node->name + " (HEAD ↔ Working Tree)",
                                                  .language_id = runtime->Documents()->DetectLanguageForPath(node->name),
                                                  .original_text = head.Succeeded() ? head.Value() : std::string{},
                                                  .modified_text = curr.Succeeded() ? curr.Value() : std::string{},
                                                  .modified_target_uri = node->uri,
                                                  .modified_read_only = true,
                                              });
                                            });
                                          }));
      }
      entries.push_back(MenuSection{});
    }

    // Clipboard & file tree operations (Cut / Copy / Paste / Duplicate / Move To / Rename / Delete).
    if (caps.can_mutate_tree || caps.can_read) {
      if (caps.can_mutate_tree) {
        entries.push_back(MakeIdeMenuItem("cut", GetIdeString(runtime.get(), s::explorer_ctx_cut, "Cut"),
                                          [ctrl, revision, u = node->uri] {
                                            ctrl->clipboard_uri = u;
                                            ctrl->clipboard_cut = true;
                                            revision = static_cast<std::uint64_t>(revision) + 1;
                                          }));
      }
      entries.push_back(MakeIdeMenuItem("copy", GetIdeString(runtime.get(), s::explorer_ctx_copy, "Copy"),
                                        [ctrl, revision, u = node->uri] {
                                          ctrl->clipboard_uri = u;
                                          ctrl->clipboard_cut = false;
                                          revision = static_cast<std::uint64_t>(revision) + 1;
                                        }));
      if (!ctrl->clipboard_uri.empty()) {
        entries.push_back(MakeIdeMenuItem("paste", GetIdeString(runtime.get(), s::explorer_ctx_paste, "Paste"),
                                          [tasks, node, ctrl, paste_into_dir] {
                                            if (node->is_directory) {
                                              paste_into_dir(node->file);
                                            } else {
                                              tasks.Launch([node, ctrl, paste_into_dir]() -> Task<void> {
                                                auto parent = co_await node->file->ParentAsync();
                                                auto dest = (parent.Succeeded() && parent.Value().has_value())
                                                                ? *parent.Value()
                                                                : ctrl->root_file;
                                                if (dest) {
                                                  paste_into_dir(std::move(dest));
                                                }
                                              });
                                            }
                                          }));
      }
      if (caps.can_mutate_tree) {
        entries.push_back(MakeIdeMenuItem("copy", GetIdeString(runtime.get(), s::explorer_ctx_duplicate, "Duplicate"),
                                          [duplicate_node, node] { duplicate_node(node); }));
        std::string cur_parent_rel;
        if (const std::size_t slash = node->rel_path.rfind('/'); slash != std::string::npos) {
          cur_parent_rel = node->rel_path.substr(0, slash);
        }
        entries.push_back(MakeIdeMenuItem("folder_open", GetIdeString(runtime.get(), s::explorer_ctx_move_to, "Move To..."),
                                          [begin_move, u = node->uri, cur_parent_rel] { begin_move(u, cur_parent_rel); }));
        entries.push_back(MakeIdeMenuItem("rename", GetIdeString(runtime.get(), s::explorer_ctx_rename, "Rename..."),
                                          [begin_rename, u = node->uri, n = node->name] { begin_rename(u, n); }));
        entries.push_back(MakeIdeMenuItem("delete", GetIdeString(runtime.get(), s::explorer_ctx_delete, "Delete..."),
                                          [confirm_delete, node] { confirm_delete(node); }));
      }
      entries.push_back(MenuSection{});
    }

    bool added_external_section = false;
    if (CanRevealInFileManager(application) && node->file->TryLocalFile().has_value()) {
      entries.push_back(MakeIdeMenuItem("external_link", RevealInFileManagerLabel(runtime.get()),
                                        [runtime, application, u = node->uri] {
                                          RevealUriInFileManagerWithFeedback(runtime, application, u);
                                        }));
      added_external_section = true;
    }
#if defined(HUXERUI_IDE_HAS_TERMINAL)
    if (const auto local_f = node->file->TryLocalFile()) {
      const std::filesystem::path p(local_f->Path());
      const std::string term_dir = node->is_directory ? p.string() : p.parent_path().string();
      entries.push_back(MakeIdeMenuItem("terminal",
                                        GetIdeString(runtime.get(), s::explorer_ctx_open_terminal,
                                                     "Open in Integrated Terminal"),
                                        [runtime, term_dir] {
                                          detail::RuntimeInternal::RequestOpenTerminalInDirectory(*runtime, term_dir);
                                        }));
      added_external_section = true;
    }
#endif
    if (added_external_section) {
      entries.push_back(MenuSection{});
    }

    entries.push_back(MakeIdeMenuItem("copy", GetIdeString(runtime.get(), s::explorer_ctx_copy_path, "Copy Path"), [runtime, clipboard, u = node->uri] {
      CopyTextWithFeedback(runtime, clipboard, DisplayPathForUri(u), "path");
    }));
    entries.push_back(MenuItem(GetIdeString(runtime.get(), s::explorer_ctx_copy_rel_path, "Copy Relative Path"), [runtime, clipboard, rel = node->rel_path] {
      CopyTextWithFeedback(runtime, clipboard, rel, "relative path");
    }));

    if (node->is_directory) {
      entries.push_back(MenuSection{});
      entries.push_back(MakeIdeMenuItem("collapse_all", GetIdeString(runtime.get(), s::explorer_collapse_all_tooltip, "Collapse All Folders"), [ctrl, revision] {
        ctrl->expanded_uris.clear();
        revision = static_cast<std::uint64_t>(revision) + 1;
      }));
      entries.push_back(MakeIdeMenuItem("refresh", GetIdeString(runtime.get(), s::common_refresh, "Refresh"), [runtime, ctrl, tasks, folder_uri, revision] {
        tasks.Launch([runtime, ctrl, folder_uri, revision]() -> Task<void> {
          co_await ReloadRootAsync(runtime, ctrl, folder_uri, revision);
        });
      }));
    }

    menu.ShowAt(pt, std::move(entries));
  };

  auto resolve_selected_dir_uri = [ctrl]() -> std::string {
    if (!ctrl->selected_uri.empty()) {
      if (const auto it = ctrl->nodes_by_uri.find(ctrl->selected_uri); it != ctrl->nodes_by_uri.end()) {
        if (it->second->is_directory) {
          return it->second->uri;
        }
        // When a file is selected, create beside it in its parent directory.
        const std::size_t slash = it->second->uri.rfind('/');
        if (slash != std::string::npos) {
          const std::string parent_uri = NormalizeUri(it->second->uri.substr(0, slash));
          if (ctrl->nodes_by_uri.contains(parent_uri)) {
            return parent_uri;
          }
        }
      }
    }
    return ctrl->root_uri;
  };

  namespace s = ::huxerui_ide::strings;
  View filter_bar;
  if (static_cast<bool>(filter_open)) {
    filter_bar = Row {
      TextField(filter_query)
          .Placeholder(UseIdeString(s::explorer_filter_placeholder, "Filter files..."))
          .OnChanged([filter_query](const TextEditingValue& v) { filter_query = v; })
          .With(filter_focus, Grow()),
      close_icon ? View(IconButton(*close_icon, UseIdeString(s::explorer_close_filter, "Close Filter"))
                            .OnClick([filter_open, filter_query] {
                              filter_open = false;
                              filter_query = TextEditingValue{};
                            }))
                 : View{},
    }.With(
        Padding(EdgeInsets::Symmetric(8.0F, 4.0F)),
        Spacing(4.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg}
    ).On<ViewEvents::KeyIntercept>([filter_open, filter_query](const KeyEvent& ev) {
      if (ev.type == KeyEventType::Down && ev.key == Key::Escape) {
        filter_open = false;
        filter_query = TextEditingValue{};
        return true;
      }
      return false;
    });
  }

  const std::string lower_filter = LowerAscii(filter_query->text);
  const auto visible_roots = FilterNodes(ctrl->roots, lower_filter);

  const std::string scroll_target = pending_scroll_uri;
  const std::uint64_t scroll_rev = pending_scroll_rev;
  const std::optional<std::size_t> reveal_row_idx =
      scroll_target.empty() ? std::nullopt
                            : FindVisibleRowIndex(visible_roots, ctrl->expanded_uris, lower_filter, scroll_target);
  Lifecycle(
      [tasks, tree_scroll, pending_scroll_uri, reveal_row_idx] {
        if (reveal_row_idx.has_value()) {
          const std::size_t target_idx = *reveal_row_idx;
          if (!tree_scroll.ScrollToItem(target_idx, ScrollAlignment::Center)) {
            tasks.Post([tree_scroll, target_idx] {
              (void)tree_scroll.ScrollToItem(target_idx, ScrollAlignment::Center);
            });
          }
          pending_scroll_uri = std::string{};
        }
      },
      scroll_rev,
      reveal_row_idx.has_value(),
      reveal_row_idx.value_or(0U)
  );

  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const std::string active_drop_uri = static_cast<std::string>(drop_target_uri);
  const bool root_drop_active = (!ctrl->root_uri.empty() && active_drop_uri == ctrl->root_uri);
  View root_header = Row {
    Text(workspace_title)
        .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::SemiBold),
                         .foreground = theme.colors.on_surface})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Grow()),
    can_create && file_plus_icon
        ? View(IconButton(*file_plus_icon, UseIdeString(s::common_new_file, "New File"))
                   .With(Tooltip(UseIdeString(s::common_new_file, "New File")))
                   .OnClick([begin_create, resolve_selected_dir_uri] { begin_create(1, resolve_selected_dir_uri()); })
                   .Key("explorer-new-file-btn"))
        : View{},
    can_create && folder_plus_icon
        ? View(IconButton(*folder_plus_icon, UseIdeString(s::common_new_folder, "New Folder"))
                   .With(Tooltip(UseIdeString(s::common_new_folder, "New Folder")))
                   .OnClick([begin_create, resolve_selected_dir_uri] { begin_create(2, resolve_selected_dir_uri()); })
                   .Key("explorer-new-folder-btn"))
        : View{},
    IdeIconToggle(
        "filter",
        static_cast<bool>(filter_open),
        UseIdeString(s::explorer_filter_tooltip, "Filter Explorer Files"),
        [filter_open, filter_query] {
          const bool next = !static_cast<bool>(filter_open);
          filter_open = next;
          if (!next) {
            filter_query = TextEditingValue{};
          }
        },
        13.5F
    ),
    collapse_icon
        ? View(IconButton(*collapse_icon, UseIdeString(s::explorer_collapse_all, "Collapse All"))
                   .With(Tooltip(UseIdeString(s::explorer_collapse_all_tooltip, "Collapse All Folders")))
                   .OnClick([ctrl, revision] {
                     ctrl->expanded_uris.clear();
                     revision = static_cast<std::uint64_t>(revision) + 1;
                   })
                   .Key("explorer-collapse-all-btn"))
        : View{},
    refresh_icon
        ? View(IconButton(*refresh_icon, UseIdeString(s::explorer_refresh_tooltip, "Refresh Explorer"))
                   .With(Tooltip(UseIdeString(s::explorer_refresh_tooltip, "Refresh Explorer")))
                   .OnClick([runtime, ctrl, tasks, folder_uri, revision] {
                     tasks.Launch([runtime, ctrl, folder_uri, revision]() -> Task<void> {
                       co_await ReloadRootAsync(runtime, ctrl, folder_uri, revision);
                     });
                   }))
        : View{},
  }.With(
      Frame{.height = 28.0F},
      Padding(EdgeInsets{.top = 0.0F, .right = 8.0F, .bottom = 0.0F, .left = 12.0F}),
      Spacing(2.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{root_drop_active ? WithAlpha(theme.colors.primary, dark ? 0.22F : 0.12F) : Color::Transparent()},
      Border(root_drop_active ? theme.colors.primary : Color::Transparent(), root_drop_active ? 1.0F : 0.0F),
      CornerRadius(4.0F)
  ).Key("explorer-root-header");

  if (can_create && ctrl->root_file && !ctrl->root_uri.empty()) {
    const std::string root_uri_copy = ctrl->root_uri;
    root_header = std::move(root_header)
                      .With(DropTarget::Accepts<ExplorerDragPayload>(
                          [root_uri_copy](const ExplorerDragPayload& payload) {
                            return CanDropExplorerPayloadIntoDir(payload, root_uri_copy);
                          }))
                      .On<DropEvents<ExplorerDragPayload>::Entered>(
                          [drop_target_uri, root_uri_copy](const ExplorerDragPayload&, const DropEvent&) {
                            drop_target_uri = root_uri_copy;
                          })
                      .On<DropEvents<ExplorerDragPayload>::Exited>(
                          [drop_target_uri, root_uri_copy](const ExplorerDragPayload&, const DropEvent&) {
                            if (static_cast<std::string>(drop_target_uri) == root_uri_copy) {
                              drop_target_uri = std::string{};
                            }
                          })
                      .On<DropEvents<ExplorerDragPayload>::Dropped>(
                          [drop_target_uri, move_uri_into_dir, root_file = ctrl->root_file](
                              const ExplorerDragPayload& payload, const DropEvent&) {
                            drop_target_uri = std::string{};
                            move_uri_into_dir(payload.uri, root_file);
                          });
  }

  return Column {
    std::move(root_header),
    std::move(filter_bar),
    TreeView<std::shared_ptr<ExplorerNode>>(
        visible_roots,
        [ctrl, git_decos, ignored_paths = git_summary.ignored_paths, dim_ignored_enabled,
         open_node_context_menu, move_uri_into_dir, drop_target_uri, active_drop_uri](
            const std::shared_ptr<ExplorerNode>& node) {
          const bool exp = ctrl->expanded_uris.count(node->uri) > 0;
          const bool is_ignored = dim_ignored_enabled && IsPathGitIgnored(node->rel_path, ignored_paths);
          const bool is_cut = ctrl->clipboard_cut && !ctrl->clipboard_uri.empty() && ctrl->clipboard_uri == node->uri;
          std::optional<GitDecoration> deco;
          if (!node->rel_path.empty()) {
            if (!node->is_directory) {
              if (const auto it = git_decos.find(node->rel_path); it != git_decos.end()) {
                deco = it->second;
              }
            } else {
              // Propagate subtle dot indicator onto ancestor folders containing modified/untracked files.
              const std::string prefix = node->rel_path + "/";
              for (const auto& [path, d] : git_decos) {
                if (path.starts_with(prefix)) {
                  deco = GitDecoration{.letter = "•", .color = d.color};
                  break;
                }
              }
            }
          }
          const bool can_drop_here =
              node->is_directory && node->file && node->file->Capabilities().can_create_children;
          const bool is_drop_target = can_drop_here && (active_drop_uri == node->uri);
          return ExplorerRow(
                     node, exp, std::move(deco), is_ignored, is_cut, can_drop_here, is_drop_target,
                     [open_node_context_menu, node](Point pt) { open_node_context_menu(node, pt); },
                     [move_uri_into_dir, dir_file = node->file](const ExplorerDragPayload& payload) {
                       move_uri_into_dir(payload.uri, dir_file);
                     },
                     [drop_target_uri, dir_uri = node->uri](bool entering) {
                       if (entering) {
                         drop_target_uri = dir_uri;
                       } else if (static_cast<std::string>(drop_target_uri) == dir_uri) {
                         drop_target_uri = std::string{};
                       }
                     })
              .Key("exp-node-" + node->uri);
        },
        [ctrl](const std::shared_ptr<ExplorerNode>& node) {
          return TreeItemInfo{
              .label = node->name,
              .expandable = node->is_directory,
              .expanded = node->is_directory && (ctrl->expanded_uris.count(node->uri) > 0),
              .selected = (ctrl->selected_uri == node->uri),
          };
        }
    )
        .Children([lower_filter](const std::shared_ptr<ExplorerNode>& node) {
          return FilterNodes(node->children, lower_filter);
        })
        .OnExpandedChanged([ctrl, tasks, revision](const std::shared_ptr<ExplorerNode>& node, bool expanded) {
          if (!node || !node->is_directory) {
            return;
          }
          if (expanded) {
            ctrl->expanded_uris.insert(node->uri);
            if (!node->loaded && !node->loading) {
              tasks.Launch([ctrl, node, revision]() -> Task<void> {
                co_await ReloadNodeChildrenAsync(ctrl, node, revision);
              });
            }
          } else {
            ctrl->expanded_uris.erase(node->uri);
          }
          revision = static_cast<std::uint64_t>(revision) + 1;
        })
        .OnSelectionChanged([runtime, ctrl, tasks, revision](const std::shared_ptr<ExplorerNode>& node, bool selected) {
          if (!node || !selected) {
            return;
          }
          ctrl->selected_uri = node->uri;
          revision = static_cast<std::uint64_t>(revision) + 1;
          if (!node->is_directory && node->file) {
            tasks.Launch([runtime, vf = node->file]() -> Task<void> {
              (void)co_await runtime->Documents()->OpenFileAsync(vf);
            });
          }
        })
        .OnActivated([runtime, tasks](const std::shared_ptr<ExplorerNode>& node) {
          if (node && !node->is_directory && node->file) {
            tasks.Launch([runtime, vf = node->file]() -> Task<void> {
              (void)co_await runtime->Documents()->OpenFileAsync(vf);
            });
          }
        })
        .ShowFocusIndicator(false)
        .ShowIndentGuides(true)
        .ExpandOnSingleClick(true)
        .Controller(tree_scroll)
        .Label("Workspace Explorer")
        .With(Grow())
        .On<ViewEvents::KeyIntercept>([ctrl, tasks, revision, begin_rename, confirm_delete,
                                       paste_into_dir](const KeyEvent& ev) {
          if (ev.type != KeyEventType::Down) {
            return false;
          }
          std::shared_ptr<ExplorerNode> sel;
          if (!ctrl->selected_uri.empty()) {
            if (const auto it = ctrl->nodes_by_uri.find(ctrl->selected_uri); it != ctrl->nodes_by_uri.end()) {
              sel = it->second;
            }
          }
          const KeyModifiers primary = CommandRegistry::PrimaryModifier();
          const bool primary_only = ev.modifiers == primary;
          const bool no_mods = ev.modifiers == KeyModifiers{};

          if (ev.key == Key::F2 && no_mods && sel && sel->file && sel->file->Capabilities().can_mutate_tree) {
            begin_rename(sel->uri, sel->name);
            return true;
          }
          if (ev.key == Key::Delete && no_mods && sel && sel->file && sel->file->Capabilities().can_mutate_tree) {
            confirm_delete(sel);
            return true;
          }
          if (primary_only && ev.key == Key::C && sel && sel->file) {
            ctrl->clipboard_uri = sel->uri;
            ctrl->clipboard_cut = false;
            revision = static_cast<std::uint64_t>(revision) + 1;
            return true;
          }
          if (primary_only && ev.key == Key::X && sel && sel->file && sel->file->Capabilities().can_mutate_tree) {
            ctrl->clipboard_uri = sel->uri;
            ctrl->clipboard_cut = true;
            revision = static_cast<std::uint64_t>(revision) + 1;
            return true;
          }
          if (primary_only && ev.key == Key::V && !ctrl->clipboard_uri.empty()) {
            if (sel && sel->is_directory && sel->file) {
              paste_into_dir(sel->file);
            } else if (sel && sel->file) {
              tasks.Launch([sel, ctrl, paste_into_dir]() -> Task<void> {
                auto parent = co_await sel->file->ParentAsync();
                auto dest = (parent.Succeeded() && parent.Value().has_value()) ? *parent.Value() : ctrl->root_file;
                if (dest) {
                  paste_into_dir(std::move(dest));
                }
              });
            } else if (ctrl->root_file) {
              paste_into_dir(ctrl->root_file);
            }
            return true;
          }
          return false;
        }),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
}

} // namespace

[[huxerui::composable]]
View ExplorerPanelView(std::shared_ptr<IdeRuntime> runtime) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto tasks = UseTaskScope();
  const WorkspaceSnapshot ws = runtime->Workspace()->ObservableSnapshot();
  const float btn_radius = wb_style.control_chrome == IdeControlChrome::MaterialTonal
                               ? 14.0F
                               : (wb_style.control_chrome == IdeControlChrome::FlatCompact ? 4.0F : 6.0F);

  std::shared_ptr<FilePicker> picker;
  try {
    picker = UseService<FilePicker>();
  } catch (const std::logic_error&) {
  }

  namespace s = ::huxerui_ide::strings;
  if (ws.active_folder_uri.empty()) {
    const auto folder_icon = ResolveIdeIcon("folder_open", 24.0F);
    return Column {
      Spacer(),
      folder_icon ? View(Image(*folder_icon).Tint(theme.colors.on_surface_variant).With(Frame{.width = 24.0F, .height = 24.0F}))
                  : View{},
      Text(UseIdeString(s::explorer_no_folder, "No Folder Opened"))
          .Style(TextStyle{.font = Font::System(13.0F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface}),
      Text(UseIdeString(s::explorer_no_folder_desc, "Open a folder to browse files, search, and manage Git."))
          .Align(TextAlign::Center)
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant}),
      Button(UseIdeString(s::common_open_folder_ellipsis, "Open Folder..."))
          .With(Frame{.height = 28.0F},
                Background{theme.colors.primary},
                Foreground(theme.colors.on_primary),
                Border(Color::Transparent(), 0.0F),
                CornerRadius(btn_radius))
          .OnClick([runtime, tasks, picker] {
            if (!picker) {
              return;
            }
            tasks.Launch([runtime, picker]() -> Task<void> {
              auto picked = co_await picker->OpenDirectoryAsync(false);
              if (picked.has_value()) {
                auto ref_holder = std::make_shared<FileReference>(std::move(*picked));
                detail::RuntimeInternal::RequestWorkspaceSwitchGuard(*runtime, [runtime, ref_holder] {
                  if (auto scope = detail::RuntimeInternal::AppTaskScope(*runtime)) {
                    scope->Launch([runtime, ref_holder]() -> Task<void> {
                      co_await runtime->OpenFileReferencesAsync({*ref_holder});
                    });
                  }
                });
              }
            });
          }),
      Spacer(),
    }.With(
        Grow(),
        Padding(theme.spacing.medium),
        Spacing(10.0F),
        CrossAlign(CrossAxisAlignment::Center)
    );
  }

  const std::string workspace_title = ws.folders.empty() ? std::string("Workspace") : ws.folders.front().name;
  return ExplorerTreeBody(runtime, ws.active_folder_uri, workspace_title).Key("exp-root-" + ws.active_folder_uri);
}

} // namespace huxerui::ide::ui
