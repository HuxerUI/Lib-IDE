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
  std::vector<std::shared_ptr<ExplorerNode>> roots;
  std::map<std::string, std::shared_ptr<ExplorerNode>, std::less<>> nodes_by_uri;
  std::set<std::string, std::less<>> expanded_uris;
  std::string selected_uri;
  std::string last_revealed_uri;
  std::string clipboard_uri;
  bool clipboard_cut = false;
  IdeSubscription watch_subscription;
  TaskHandle pending_refresh;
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
  if (!child_uri.starts_with(root_uri) || child_uri.size() <= root_uri.size()) {
    return {};
  }
  std::size_t offset = root_uri.size();
  if (child_uri[offset] == '/') {
    ++offset;
  }
  return std::string(child_uri.substr(offset));
}

std::string BasenameOfUri(std::string_view uri) {
  const std::size_t slash = uri.find_last_of('/');
  return slash == std::string_view::npos ? std::string(uri) : std::string(uri.substr(slash + 1));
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
    std::vector<std::shared_ptr<ExplorerNode>> to_refresh;
    for (const auto& exp_uri : ctrl->expanded_uris) {
      if (const auto it = ctrl->nodes_by_uri.find(exp_uri); it != ctrl->nodes_by_uri.end()) {
        to_refresh.push_back(it->second);
      }
    }
    for (const auto& dir_node : to_refresh) {
      co_await ReloadNodeChildrenAsync(ctrl, dir_node, revision);
    }
    revision = static_cast<std::uint64_t>(revision) + 1;
  }
}

Task<void> RevealUriInTreeAsync(std::shared_ptr<ExplorerController> ctrl, std::string target_uri,
    State<std::uint64_t> revision) {
  const std::string norm = NormalizeUri(target_uri);
  const std::string rel = ExtractRelativePath(ctrl->root_uri, norm);
  if (rel.empty()) {
    co_return;
  }
  // Walk each ancestor directory segment, loading and expanding along the way.
  std::string accum_uri = ctrl->root_uri;
  std::size_t pos = 0;
  while (pos < rel.size()) {
    const std::size_t slash = rel.find('/', pos);
    if (slash == std::string::npos) {
      break;
    }
    if (!accum_uri.empty() && accum_uri.back() != '/') {
      accum_uri.push_back('/');
    }
    accum_uri.append(rel, pos, slash - pos);
    const std::string dir_uri = NormalizeUri(accum_uri);
    ctrl->expanded_uris.insert(dir_uri);
    if (const auto it = ctrl->nodes_by_uri.find(dir_uri); it != ctrl->nodes_by_uri.end()) {
      if (!it->second->loaded) {
        co_await ReloadNodeChildrenAsync(ctrl, it->second, revision);
      }
    }
    pos = slash + 1;
  }
  ctrl->selected_uri = norm;
  revision = static_cast<std::uint64_t>(revision) + 1;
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

[[huxerui::composable]]
View ExplorerRow(const std::shared_ptr<ExplorerNode>& node, bool expanded, std::optional<GitDecoration> git_deco,
    bool dimmed_ignored, bool cut_pending, std::function<void(Point)> on_context_menu) {
  const ThemeSpec& theme = UseTheme();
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

  return Row {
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
      CrossAlign(CrossAxisAlignment::Center)
  ).On<ViewEvents::ContextMenuRequested>(std::move(on_context_menu));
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

  auto revision = UseState<std::uint64_t>(0);
  // Inline editor bar mode: 0 = none, 1 = new file, 2 = new folder, 3 = rename, 4 = move to folder
  auto inline_mode = UseState(0);
  auto inline_target_uri = UseState<std::string>(std::string{});
  auto inline_input = UseState(TextEditingValue{});
  auto filter_open = UseState(false);
  auto filter_query = UseState(TextEditingValue{});
  auto inline_focus = UseViewHandle();
  (void)static_cast<std::uint64_t>(runtime->Settings()->ObservableRevision());
  const bool dim_ignored_enabled = runtime->Settings()->GetBool("explorer.dimIgnoredFiles", true);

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
      ctrl->watch_subscription.Reset();
    };
  });

  // React to RevealInExplorer requests cleanly via side-effect state tracking (not launching in composition directly
  // except deferred via reveal_target check).
  const std::string reveal_uri = detail::WorkbenchInternal::ObservableRevealExplorerUri(*runtime->Workbench());
  if (!reveal_uri.empty() && reveal_uri != ctrl->last_revealed_uri && !ctrl->root_uri.empty()) {
    ctrl->last_revealed_uri = reveal_uri;
    ctrl->selected_uri = reveal_uri;
    // Expand known loaded ancestors synchronously; full async reload happens on expand click or next refresh.
    const std::string rel = ExtractRelativePath(ctrl->root_uri, reveal_uri);
    std::string accum_uri = ctrl->root_uri;
    std::size_t pos = 0;
    while (pos < rel.size()) {
      const std::size_t slash = rel.find('/', pos);
      if (slash == std::string::npos) break;
      if (!accum_uri.empty() && accum_uri.back() != '/') accum_uri.push_back('/');
      accum_uri.append(rel, pos, slash - pos);
      ctrl->expanded_uris.insert(NormalizeUri(accum_uri));
      pos = slash + 1;
    }
  }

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
  const auto check_icon = ResolveIdeIcon("check", 13.5F);

  auto begin_create = [inline_mode, inline_target_uri, inline_input, inline_focus](int mode, std::string dir_uri) {
    inline_target_uri = std::move(dir_uri);
    inline_input = TextEditingValue{};
    inline_mode = mode;
    inline_focus.RequestFocus();
  };

  auto begin_rename = [inline_mode, inline_target_uri, inline_input, inline_focus](std::string node_uri,
      std::string current_name) {
    inline_target_uri = std::move(node_uri);
    inline_input = TextEditingValue{.text = std::move(current_name)};
    inline_mode = 3;
    inline_focus.RequestFocus();
  };

  auto begin_move = [inline_mode, inline_target_uri, inline_input, inline_focus](std::string node_uri,
      std::string current_parent_rel) {
    inline_target_uri = std::move(node_uri);
    inline_input = TextEditingValue{.text = std::move(current_parent_rel)};
    inline_mode = 4;
    inline_focus.RequestFocus();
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

  auto commit_inline = [runtime, ctrl, tasks, folder_uri, revision, inline_mode, inline_target_uri, inline_input] {
    const int mode = inline_mode;
    const std::string target_uri = inline_target_uri;
    const std::string name = inline_input->text;
    inline_mode = 0;
    inline_input = TextEditingValue{};
    if (mode == 0 || (name.empty() && mode != 4)) {
      return;
    }
    if (mode == 4) {
      std::shared_ptr<ExplorerNode> target_node;
      if (const auto it = ctrl->nodes_by_uri.find(target_uri); it != ctrl->nodes_by_uri.end()) {
        target_node = it->second;
      }
      if (!target_node || !target_node->file || !ctrl->root_file) {
        return;
      }
      tasks.Launch([runtime, ctrl, folder_uri, revision, target_node, rel_dest = name]() -> Task<void> {
        auto dest_dir_res = co_await ResolveOrCreateRelativeDirectoryAsync(ctrl->root_file, rel_dest);
        if (!dest_dir_res.Succeeded()) {
          runtime->Workbench()->SetStatusMessage("Move failed: " + dest_dir_res.Error().message, true);
          co_return;
        }
        const std::string old_uri = target_node->uri;
        auto moved = co_await target_node->file->MoveToAsync(dest_dir_res.Value(), target_node->name);
        if (!moved.Succeeded()) {
          runtime->Workbench()->SetStatusMessage("Move failed: " + moved.Error().message, true);
          co_return;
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
      });
      return;
    }
    if (mode == 3) {
      // Rename existing file or folder.
      std::shared_ptr<ExplorerNode> target_node;
      if (const auto it = ctrl->nodes_by_uri.find(target_uri); it != ctrl->nodes_by_uri.end()) {
        target_node = it->second;
      }
      if (!target_node || !target_node->file || name == target_node->name) {
        return;
      }
      tasks.Launch([runtime, ctrl, folder_uri, revision, target_node, name]() -> Task<void> {
        const std::string old_uri = target_node->uri;
        auto renamed = co_await target_node->file->RenameAsync(name);
        if (renamed.Succeeded()) {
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
          runtime->Workbench()->SetStatusMessage("Renamed to " + name, false);
        } else {
          runtime->Workbench()->SetStatusMessage("Rename failed: " + renamed.Error().message, true);
        }
      });
      return;
    }

    // Create child file (1) or directory (2).
    const bool is_dir = (mode == 2);
    std::shared_ptr<VirtualFile> target_dir = ctrl->root_file;
    if (!target_uri.empty()) {
      if (const auto it = ctrl->nodes_by_uri.find(target_uri); it != ctrl->nodes_by_uri.end() && it->second->is_directory) {
        target_dir = it->second->file;
        ctrl->expanded_uris.insert(it->second->uri);
      }
    }
    if (!target_dir) {
      return;
    }
    tasks.Launch([runtime, ctrl, folder_uri, revision, target_dir, name, is_dir]() -> Task<void> {
      auto res = is_dir ? co_await target_dir->CreateChildDirectoryAsync(name)
                        : co_await target_dir->CreateChildFileAsync(name);
      if (res.Succeeded()) {
        co_await ReloadRootAsync(runtime, ctrl, folder_uri, revision);
        if (!is_dir) {
          const std::string child_uri = NormalizeUri(res.Value()->Uri());
          const std::string rel = ExtractRelativePath(folder_uri, child_uri);
          if (!rel.empty()) {
            runtime->Paths()->Upsert(IndexedFileEntry{
                .uri = child_uri,
                .relative_path = rel,
                .file_name = std::string(res.Value()->Name()),
            });
          }
          ctrl->selected_uri = child_uri;
          (void)co_await runtime->Documents()->OpenFileAsync(res.Value());
        }
      } else {
        runtime->Workbench()->SetStatusMessage("Create failed: " + res.Error().message, true);
      }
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

  auto open_node_context_menu = [runtime, ctrl, tasks, menu, clipboard, folder_uri, revision, git_summary,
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
      entries.push_back(MenuSection{});
    }
#endif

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
      }
    }
    return ctrl->root_uri;
  };

  namespace s = ::huxerui_ide::strings;
  View inline_bar;
  if (static_cast<int>(inline_mode) != 0) {
    const int mode = inline_mode;
    const std::string placeholder =
        mode == 4 ? UseIdeString(s::explorer_move_placeholder, "Target folder (relative path, empty for root)...")
                  : (mode == 3 ? UseIdeString(s::explorer_rename_placeholder, "New name...")
                               : (mode == 2 ? UseIdeString(s::explorer_new_folder_placeholder, "Folder name...")
                                            : UseIdeString(s::explorer_new_file_placeholder, "File name...")));
    inline_bar = Row {
      TextField(inline_input)
          .Placeholder(placeholder)
          .OnChanged([inline_input](const TextEditingValue& v) { inline_input = v; })
          .OnSubmitted(commit_inline)
          .With(inline_focus, Grow()),
      check_icon ? View(IconButton(*check_icon, UseIdeString(s::common_confirm, "Confirm"))
                            .With(Tooltip(UseIdeString(s::explorer_confirm_tooltip, "Confirm (Enter)")))
                            .OnClick(commit_inline))
                 : View(Button(UseIdeString(s::common_ok, "OK")).OnClick(commit_inline)),
      close_icon ? View(IconButton(*close_icon, UseIdeString(s::common_cancel, "Cancel"))
                            .With(Tooltip(UseIdeString(s::explorer_cancel_tooltip, "Cancel (Esc)")))
                            .OnClick([inline_mode, inline_input] {
                              inline_mode = 0;
                              inline_input = TextEditingValue{};
                            }))
                 : View{},
    }.With(
        Padding(EdgeInsets::Symmetric(8.0F, 5.0F)),
        Spacing(4.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg}
    ).On<ViewEvents::KeyIntercept>([inline_mode, inline_input](const KeyEvent& ev) {
      if (ev.type == KeyEventType::Down && ev.key == Key::Escape) {
        inline_mode = 0;
        inline_input = TextEditingValue{};
        return true;
      }
      return false;
    });
  }

  View filter_bar;
  if (static_cast<bool>(filter_open)) {
    filter_bar = Row {
      TextField(filter_query)
          .Placeholder(UseIdeString(s::explorer_filter_placeholder, "Filter files..."))
          .OnChanged([filter_query](const TextEditingValue& v) { filter_query = v; })
          .With(Grow()),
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
    );
  }

  const std::string lower_filter = LowerAscii(filter_query->text);
  const auto visible_roots = FilterNodes(ctrl->roots, lower_filter);

  return Column {
    Row {
      Text(workspace_title)
          .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface})
          .LineLimit(1)
          .Overflow(TextOverflow::Ellipsis)
          .With(Grow()),
      can_create && file_plus_icon
          ? View(IconButton(*file_plus_icon, UseIdeString(s::common_new_file, "New File"))
                     .With(Tooltip(UseIdeString(s::common_new_file, "New File")))
                     .OnClick([begin_create, resolve_selected_dir_uri] { begin_create(1, resolve_selected_dir_uri()); }))
          : View{},
      can_create && folder_plus_icon
          ? View(IconButton(*folder_plus_icon, UseIdeString(s::common_new_folder, "New Folder"))
                     .With(Tooltip(UseIdeString(s::common_new_folder, "New Folder")))
                     .OnClick([begin_create, resolve_selected_dir_uri] { begin_create(2, resolve_selected_dir_uri()); }))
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
                     }))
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
        CrossAlign(CrossAxisAlignment::Center)
    ),
    std::move(filter_bar),
    std::move(inline_bar),
    TreeView<std::shared_ptr<ExplorerNode>>(
        visible_roots,
        [ctrl, git_decos, ignored_paths = git_summary.ignored_paths, dim_ignored_enabled,
         open_node_context_menu](const std::shared_ptr<ExplorerNode>& node) {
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
          return ExplorerRow(node, exp, std::move(deco), is_ignored, is_cut, [open_node_context_menu, node](Point pt) {
                   open_node_context_menu(node, pt);
                 }).Key("exp-node-" + node->uri);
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
        .Label("Workspace Explorer")
        .With(Grow()),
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
