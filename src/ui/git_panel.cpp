#include "ui/internal_ui.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <huxerui/huxerui.h>

namespace huxerui::ide::ui {
namespace {

struct StatusInfo {
  const char* letter;
  Color color;
};

std::string LowerAscii(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (const char ch : input) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

StatusInfo ClassifyChange(const GitFileChange& ch, const IdePalette& pal) noexcept {
  if (ch.conflicted) {
    return {"C", pal.git_warning};
  }
  if (ch.untracked) {
    return {"U", pal.git_added};
  }
  if (ch.deleted) {
    return {"D", pal.git_deleted};
  }
  return {"M", pal.git_modified};
}

Color CommitDeltaColor(std::string_view letter, const IdePalette& pal) noexcept {
  if (letter == "A") return pal.git_added;
  if (letter == "D") return pal.git_deleted;
  if (letter == "R") return pal.icon_doc_violet;
  return pal.git_modified;
}

// ---------------------------------------------------------------------------
// Compacted Directory Tree Model (VS Code / JetBrains style folder compaction)
// ---------------------------------------------------------------------------

struct GitTreeLeaf {
  std::string rel_path;
  std::string file_name;
  std::string status_letter;
  Color status_color;
};

struct GitTreeNode {
  std::string segment;
  std::string full_dir_path;
  std::map<std::string, std::unique_ptr<GitTreeNode>, std::less<>> subdirs;
  std::vector<GitTreeLeaf> files;

  void CollectPaths(std::vector<std::string>& out) const {
    for (const auto& f : files) {
      out.push_back(f.rel_path);
    }
    for (const auto& [_, child] : subdirs) {
      child->CollectPaths(out);
    }
  }

  std::size_t TotalFileCount() const {
    std::size_t n = files.size();
    for (const auto& [_, child] : subdirs) {
      n += child->TotalFileCount();
    }
    return n;
  }
};

std::unique_ptr<GitTreeNode> BuildCompactedTree(const std::vector<GitTreeLeaf>& leaves) {
  auto root = std::make_unique<GitTreeNode>();
  for (const auto& leaf : leaves) {
    GitTreeNode* cur = root.get();
    std::size_t pos = 0;
    std::string dir_accum;
    while (true) {
      const std::size_t slash = leaf.rel_path.find('/', pos);
      if (slash == std::string::npos) {
        cur->files.push_back(leaf);
        break;
      }
      const std::string seg = leaf.rel_path.substr(pos, slash - pos);
      if (!dir_accum.empty()) dir_accum.push_back('/');
      dir_accum += seg;
      auto& slot = cur->subdirs[seg];
      if (!slot) {
        slot = std::make_unique<GitTreeNode>();
        slot->segment = seg;
        slot->full_dir_path = dir_accum;
      }
      cur = slot.get();
      pos = slash + 1;
    }
  }

  // Sort files alphabetically within each directory and compact single-child folder chains.
  auto compact = [](auto& self, GitTreeNode& node, bool is_root) -> void {
    std::sort(node.files.begin(), node.files.end(), [](const GitTreeLeaf& a, const GitTreeLeaf& b) {
      return LowerAscii(a.file_name) < LowerAscii(b.file_name);
    });
    for (auto& [_, child] : node.subdirs) {
      self(self, *child, false);
    }
    if (!is_root) {
      while (node.files.empty() && node.subdirs.size() == 1) {
        auto only_it = node.subdirs.begin();
        auto only = std::move(only_it->second);
        node.segment = node.segment + "/" + only->segment;
        node.full_dir_path = only->full_dir_path;
        node.files = std::move(only->files);
        node.subdirs = std::move(only->subdirs);
      }
    }
  };
  compact(compact, *root, true);
  return root;
}

// ---------------------------------------------------------------------------
// File & Folder Row Components
// ---------------------------------------------------------------------------

[[huxerui::composable]]
View GitChangeRow(std::shared_ptr<IdeRuntime> runtime,
                  std::string work_uri,
                  std::string rel_path,
                  std::string letter,
                  Color badge_color,
                  bool staged,
                  int tree_depth,
                  std::function<void()> on_open_diff,
                  std::function<void()> on_open_file,
                  std::function<void()> on_toggle_stage,
                  std::function<void()> on_discard) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const auto pal = GetIdePalette(theme.brightness == ThemeBrightness::Dark);
  const auto menu = UseMenu();
  const auto clipboard = TryUseClipboard();

  const std::size_t slash = rel_path.rfind('/');
  const std::string fname = slash == std::string::npos ? rel_path : rel_path.substr(slash + 1);
  const std::string dir = (tree_depth >= 0 || slash == std::string::npos) ? std::string{} : rel_path.substr(0, slash);
  const auto file_icon = ResolveFileIcon(fname, false, false, 13.5F);
  const Color file_tint = ResolveFileIconTint(fname, false, pal, theme.colors);
  const auto open_icon = ResolveIdeIcon("external_link", 12.5F);
  const auto discard_icon = ResolveIdeIcon("discard", 12.5F);
  const auto stage_icon = ResolveIdeIcon(staged ? "minus" : "plus", 13.0F);

  std::string file_uri = work_uri;
  if (!file_uri.empty() && file_uri.back() != '/') {
    file_uri.push_back('/');
  }
  file_uri += rel_path;

  const float left_pad = tree_depth >= 0 ? (10.0F + static_cast<float>(tree_depth) * 14.0F) : 6.0F;

  return Row {
    file_icon ? View(Image(*file_icon).Tint(file_tint).With(Frame{.width = 13.5F, .height = 13.5F})) : View{},
    Text(fname)
        .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis),
    dir.empty()
        ? Spacer().With(Grow())
        : View(Text(dir)
                   .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})
                   .LineLimit(1)
                   .Overflow(TextOverflow::StartEllipsis)
                   .With(Grow())),
    static_cast<bool>(hovered) && open_icon
        ? View(IconButton(*open_icon, "Open File").With(Tooltip("Open File")).OnClick(on_open_file))
        : View{},
    static_cast<bool>(hovered) && !staged && discard_icon && on_discard
        ? View(IconButton(*discard_icon, "Discard Changes")
                   .With(Tooltip("Discard Changes"))
                   .OnClick(on_discard))
        : View{},
    static_cast<bool>(hovered) && stage_icon
        ? View(IconButton(*stage_icon, staged ? "Unstage File" : "Stage File")
                   .With(Tooltip(staged ? "Unstage Changes" : "Stage Changes"))
                   .OnClick(on_toggle_stage))
        : View{},
    Text(std::move(letter))
        .Style(TextStyle{.font = Font::Monospace(11.0F).WithWeight(FontWeight::SemiBold), .foreground = badge_color})
        .With(Frame{.min_width = 14.0F}),
  }.With(
      Frame{.height = 24.0F},
      Padding(EdgeInsets{.top = 0.0F, .right = 6.0F, .bottom = 0.0F, .left = left_pad}),
      Spacing(5.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{static_cast<bool>(hovered) ? pal.hover_bg : Color::Transparent()},
      CornerRadius(4.0F),
      PointerCursor(PointerCursorKind::Hand),
      Tooltip(rel_path)
  )
      .OnClick(on_open_diff)
      .On<ViewEvents::ContextMenuRequested>(
          [runtime, menu, clipboard, file_uri, rel_path, staged, on_open_diff, on_open_file, on_toggle_stage,
           on_discard](Point pt) {
            std::vector<MenuEntry> entries;
            entries.push_back(MakeIdeMenuItem("file_diff", "Open Changes (Diff)", on_open_diff));
            entries.push_back(MakeIdeMenuItem("external_link", "Open File", on_open_file));
            entries.push_back(MenuSection{});
            entries.push_back(MakeIdeMenuItem(staged ? "minus" : "plus",
                                              staged ? "Unstage Changes" : "Stage Changes", on_toggle_stage));
            if (!staged && on_discard) {
              entries.push_back(MakeIdeMenuItem("discard", "Discard Changes...", on_discard));
            }
            entries.push_back(MenuSection{});
            entries.push_back(MakeIdeMenuItem("copy", "Copy Relative Path", [runtime, clipboard, rel_path] {
              CopyTextWithFeedback(runtime, clipboard, rel_path, "relative path");
            }));
            entries.push_back(MakeIdeMenuItem("folder_tree", "Reveal in Explorer", [runtime, file_uri] {
              runtime->Workbench()->RevealInExplorer(file_uri);
            }));
            menu.ShowAt(pt, std::move(entries));
          }
      )
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

[[huxerui::composable]]
View GitFolderRow(std::string folder_label,
                  std::string full_dir_path,
                  std::size_t file_count,
                  int depth,
                  bool collapsed,
                  bool staged,
                  std::function<void()> on_toggle_collapse,
                  std::function<void()> on_toggle_stage_folder,
                  std::function<void()> on_discard_folder) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const auto pal = GetIdePalette(theme.brightness == ThemeBrightness::Dark);
  const auto menu = UseMenu();
  const auto chev = ResolveIdeIcon(collapsed ? "chevron_right" : "chevron_down", 11.5F);
  const auto folder_icon = ResolveIdeIcon(collapsed ? "folder" : "folder_open", 13.5F);
  const auto stage_icon = ResolveIdeIcon(staged ? "minus" : "plus", 12.5F);
  const auto discard_icon = ResolveIdeIcon("discard", 12.0F);
  const float left_pad = 6.0F + static_cast<float>(depth) * 14.0F;

  return Row {
    chev ? View(Image(*chev).Tint(pal.muted_text).With(Frame{.width = 11.5F, .height = 11.5F})) : View{},
    folder_icon ? View(Image(*folder_icon).Tint(theme.colors.on_surface_variant).With(Frame{.width = 13.5F, .height = 13.5F}))
                : View{},
    Text(std::move(folder_label))
        .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium),
                         .foreground = theme.colors.on_surface_variant})
        .LineLimit(1)
        .Overflow(TextOverflow::MiddleEllipsis)
        .With(Grow()),
    static_cast<bool>(hovered) && !staged && discard_icon && on_discard_folder
        ? View(IconButton(*discard_icon, "Discard Folder Changes")
                   .With(Tooltip("Discard Changes in Folder"))
                   .OnClick(on_discard_folder))
        : View{},
    static_cast<bool>(hovered) && stage_icon && on_toggle_stage_folder
        ? View(IconButton(*stage_icon, staged ? "Unstage Folder" : "Stage Folder")
                   .With(Tooltip(staged ? "Unstage Folder" : "Stage Folder"))
                   .OnClick(on_toggle_stage_folder))
        : View{},
    Text(std::to_string(file_count))
        .Style(TextStyle{.font = Font::Monospace(10.0F), .foreground = pal.muted_text})
        .With(Padding(EdgeInsets::Symmetric(5.0F, 0.5F)), Background{pal.hover_bg}, CornerRadius(7.0F)),
  }.With(
      Frame{.height = 24.0F},
      Padding(EdgeInsets{.top = 0.0F, .right = 6.0F, .bottom = 0.0F, .left = left_pad}),
      Spacing(5.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{static_cast<bool>(hovered) ? pal.hover_bg : Color::Transparent()},
      CornerRadius(4.0F),
      PointerCursor(PointerCursorKind::Hand),
      Tooltip(full_dir_path)
  )
      .OnClick(on_toggle_collapse)
      .On<ViewEvents::ContextMenuRequested>(
          [menu, staged, on_toggle_stage_folder, on_discard_folder](Point pt) {
            std::vector<MenuEntry> entries;
            if (on_toggle_stage_folder) {
              entries.push_back(MakeIdeMenuItem(staged ? "minus" : "plus",
                                                staged ? "Unstage All in Folder" : "Stage All in Folder",
                                                on_toggle_stage_folder));
            }
            if (!staged && on_discard_folder) {
              entries.push_back(MakeIdeMenuItem("discard", "Discard All in Folder...", on_discard_folder));
            }
            if (!entries.empty()) {
              menu.ShowAt(pt, std::move(entries));
            }
          }
      )
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

[[huxerui::composable]]
View GitCommitRow(std::shared_ptr<IdeRuntime> runtime,
                  GitCommitEntry entry,
                  bool expanded,
                  bool tree_view,
                  std::vector<GitCommitFileDelta> files,
                  std::function<void()> on_toggle) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const auto pal = GetIdePalette(theme.brightness == ThemeBrightness::Dark);
  auto tasks = UseTaskScope();
  const auto chev = ResolveIdeIcon(expanded ? "chevron_down" : "chevron_right", 11.5F);
  const auto commit_icon = ResolveIdeIcon("git_commit", 13.0F);

  auto open_commit_delta = [runtime, tasks, cid = entry.id, short_id = entry.short_id](const std::string& path) {
    tasks.Launch([runtime, cid, short_id, path]() -> Task<void> {
      auto before = co_await runtime->Git()->ReadCommitFileTextAsync(cid + "~1", path);
      auto after = co_await runtime->Git()->ReadCommitFileTextAsync(cid, path);
      const std::size_t slash = path.rfind('/');
      const std::string fname = slash == std::string::npos ? path : path.substr(slash + 1);
      runtime->OpenDiffView(DiffSessionRequest{
          .uri = "diff://commit/" + short_id + "/" + path,
          .title = fname + " (" + short_id + ")",
          .language_id = DocumentManager::DetectLanguageId(path),
          .original_text = before.Succeeded() ? before.Value() : std::string{},
          .modified_text = after.Succeeded() ? after.Value() : std::string{},
          .modified_read_only = true,
      });
    });
  };

  std::vector<View> child_rows;
  if (expanded) {
    if (tree_view && !files.empty()) {
      std::vector<GitTreeLeaf> leaves;
      leaves.reserve(files.size());
      for (const auto& d : files) {
        const std::size_t slash = d.path.rfind('/');
        leaves.push_back(GitTreeLeaf{
            .rel_path = d.path,
            .file_name = slash == std::string::npos ? d.path : d.path.substr(slash + 1),
            .status_letter = d.status_letter,
            .status_color = CommitDeltaColor(d.status_letter, pal),
        });
      }
      auto tree = BuildCompactedTree(leaves);
      auto emit = [&](auto& self, const GitTreeNode& node, int depth) -> void {
        for (const auto& [_, sub] : node.subdirs) {
          const auto fi = ResolveIdeIcon("folder_open", 12.5F);
          child_rows.push_back(
              Row {
                fi ? View(Image(*fi).Tint(pal.muted_text).With(Frame{.width = 12.5F, .height = 12.5F})) : View{},
                Text(sub->segment)
                    .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})
                    .LineLimit(1)
                    .Overflow(TextOverflow::MiddleEllipsis)
                    .With(Grow()),
              }.With(
                  Frame{.height = 20.0F},
                  Padding(EdgeInsets{.top = 0.0F, .right = 8.0F, .bottom = 0.0F,
                                     .left = 20.0F + static_cast<float>(depth) * 12.0F}),
                  Spacing(4.0F),
                  CrossAlign(CrossAxisAlignment::Center)
              ).Key("cdir-" + entry.id + "-" + sub->full_dir_path)
          );
          self(self, *sub, depth + 1);
        }
        for (const auto& f : node.files) {
          const auto fi = ResolveFileIcon(f.file_name, false, false, 12.5F);
          const Color ftint = ResolveFileIconTint(f.file_name, false, pal, theme.colors);
          child_rows.push_back(
              Row {
                fi ? View(Image(*fi).Tint(ftint).With(Frame{.width = 12.5F, .height = 12.5F})) : View{},
                Text(f.file_name)
                    .Style(TextStyle{.font = Font::System(11.5F), .foreground = theme.colors.on_surface_variant})
                    .LineLimit(1)
                    .Overflow(TextOverflow::Ellipsis)
                    .With(Grow()),
                Text(f.status_letter)
                    .Style(TextStyle{.font = Font::Monospace(10.5F).WithWeight(FontWeight::SemiBold),
                                     .foreground = f.status_color})
                    .With(Frame{.min_width = 14.0F}),
              }.With(
                  Frame{.height = 22.0F},
                  Padding(EdgeInsets{.top = 0.0F, .right = 8.0F, .bottom = 0.0F,
                                     .left = 22.0F + static_cast<float>(depth) * 12.0F}),
                  Spacing(5.0F),
                  CrossAlign(CrossAxisAlignment::Center),
                  PointerCursor(PointerCursorKind::Hand),
                  Tooltip(f.rel_path)
              )
                  .OnClick([open_commit_delta, p = f.rel_path] { open_commit_delta(p); })
                  .Key("cfile-" + entry.id + "-" + f.rel_path)
          );
        }
      };
      emit(emit, *tree, 0);
    } else {
      for (const auto& delta : files) {
        const Color col = CommitDeltaColor(delta.status_letter, pal);
        child_rows.push_back(
            Row {
              Text(delta.path)
                  .Style(TextStyle{.font = Font::Monospace(11.0F), .foreground = theme.colors.on_surface_variant})
                  .LineLimit(1)
                  .Overflow(TextOverflow::StartEllipsis)
                  .With(Grow()),
              Text(delta.status_letter)
                  .Style(TextStyle{.font = Font::Monospace(10.5F).WithWeight(FontWeight::SemiBold), .foreground = col})
                  .With(Frame{.min_width = 14.0F}),
            }.With(
                Frame{.height = 22.0F},
                Padding(EdgeInsets{.top = 0.0F, .right = 8.0F, .bottom = 0.0F, .left = 24.0F}),
                Spacing(6.0F),
                CrossAlign(CrossAxisAlignment::Center),
                PointerCursor(PointerCursorKind::Hand)
            )
                .OnClick([open_commit_delta, p = delta.path] { open_commit_delta(p); })
                .Key("commit-file-" + entry.id + "-" + delta.path)
        );
      }
    }
  }

  return Column {
    Row {
      chev ? View(Image(*chev).Tint(pal.muted_text).With(Frame{.width = 11.5F, .height = 11.5F})) : View{},
      commit_icon ? View(Image(*commit_icon).Tint(theme.colors.primary).With(Frame{.width = 13.0F, .height = 13.0F}))
                  : View{},
      Text(entry.subject)
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface})
          .LineLimit(1)
          .Overflow(TextOverflow::Ellipsis)
          .With(Grow()),
      Text(entry.short_id)
          .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
          .With(Padding(EdgeInsets::Symmetric(5.0F, 1.0F)), Background{pal.hover_bg}, CornerRadius(4.0F)),
    }.With(
        Frame{.height = 26.0F},
        Padding(EdgeInsets::Symmetric(6.0F, 0.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{static_cast<bool>(hovered) ? pal.hover_bg : Color::Transparent()},
        CornerRadius(4.0F),
        PointerCursor(PointerCursorKind::Hand),
        Tooltip(entry.short_id + " · " + entry.author_name + "\n" + entry.subject)
    )
        .OnClick(std::move(on_toggle))
        .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
          if (ev.type == HoverEventType::Enter) {
            hovered = true;
          } else if (ev.type == HoverEventType::Leave) {
            hovered = false;
          }
        }),
    child_rows.empty()
        ? View{}
        : View(Column(std::move(child_rows)).With(Spacing(1.0F), CrossAlign(CrossAxisAlignment::Stretch))),
  }.With(CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View GitAmendToggleButton(bool active, std::function<void()> on_toggle) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = GetIdePalette(dark);

  const Color bg = active
                       ? WithAlpha(theme.colors.primary, dark ? 0.20F : 0.11F)
                       : (static_cast<bool>(hovered)
                              ? pal.hover_bg
                              : (dark ? Color::Rgb(34, 34, 42) : Color::White()));
  const Color border_c = active
                             ? WithAlpha(theme.colors.primary, dark ? 0.48F : 0.36F)
                             : pal.strong_border;
  const Color fg = active
                       ? theme.colors.primary
                       : (static_cast<bool>(hovered) ? theme.colors.on_surface : theme.colors.on_surface_variant);

  return Row {
    Text("Amend")
        .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium), .foreground = fg})
        .LineLimit(1),
  }.With(
      Frame{.height = 28.0F},
      Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      Border{.color = border_c, .width = 1.0F},
      CornerRadius(6.0F),
      PointerCursor(PointerCursorKind::Hand),
      Tooltip("Amend Previous Commit")
  )
      .OnClick(std::move(on_toggle))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

[[huxerui::composable]]
View GitPrimaryActionButton(std::string label, std::function<void()> on_click, bool grow = false) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;

  const Color bg = static_cast<bool>(hovered)
                       ? (dark ? Color::Rgb(108, 154, 252) : Color::Rgb(29, 78, 216))
                       : theme.colors.primary;

  View btn = Row {
    Text(std::move(label))
        .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium),
                         .foreground = theme.colors.on_primary})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis),
  }.With(
      Frame{.height = 28.0F},
      Padding(EdgeInsets::Symmetric(12.0F, 0.0F)),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      CornerRadius(6.0F),
      Shadow{
          .color = WithAlpha(theme.colors.primary, dark ? 0.30F : 0.22F),
          .offset = {0.0F, 1.0F},
          .blur_radius = 2.0F,
      },
      PointerCursor(PointerCursorKind::Hand)
  );
  if (grow) {
    btn = std::move(btn).With(Grow(), MainAlign(MainAxisAlignment::Center));
  }
  return std::move(btn)
      .OnClick(std::move(on_click))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

} // namespace

[[huxerui::composable]]
View GitPanelView(std::shared_ptr<IdeRuntime> runtime) {
  const ThemeSpec& theme = UseTheme();
  const auto pal = GetIdePalette(theme.brightness == ThemeBrightness::Dark);
  const auto tasks = UseTaskScope();
  const auto menu = UseMenu();
  const auto dialog = UseDialog();
  const auto branch_anchor = UseViewHandle();
  const auto more_anchor = UseViewHandle();

  const GitRepositorySummary summary = runtime->Git()->ObservableStatus();
  const bool is_busy = runtime->Git()->ObservableBusy();
  const WorkspaceSnapshot ws = runtime->Workspace()->ObservableSnapshot();

  auto commit_message = UseState(TextEditingValue{});
  auto amend_mode = UseState(false);
  auto tree_view = UseState(runtime->Settings()->GetBool("git.defaultTreeView", true));
  auto filter_open = UseState(false);
  auto filter_query = UseState(TextEditingValue{});
  auto collapsed_dirs = UseState<std::set<std::string, std::less<>>>({});
  auto staged_open = UseState(true);
  auto changes_open = UseState(true);
  auto commits_open = UseState(false);
  auto creating_branch = UseState(false);
  auto new_branch_name = UseState(TextEditingValue{});
  auto commits = UseState<std::vector<GitCommitEntry>>({});
  auto expanded_commit_id = UseState<std::string>(std::string{});
  auto expanded_commit_files = UseState<std::vector<GitCommitFileDelta>>({});

  if (!IdeGitService::IsSupported()) {
    return Column {
      Spacer(),
      Text("Git is unavailable on this platform.")
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant}),
      Spacer(),
    }.With(Grow(), Padding(theme.spacing.medium), CrossAlign(CrossAxisAlignment::Center));
  }

  if (!summary.is_repository) {
    if (is_busy) {
      return Column {
        Spacer(),
        ProgressCircle().Key("git-initial-scan-spinner"),
        Text("Scanning Git repository...")
            .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant}),
        Spacer(),
      }.With(
          Grow(),
          Padding(theme.spacing.medium),
          Spacing(10.0F),
          CrossAlign(CrossAxisAlignment::Center)
      );
    }
    const auto git_icon = ResolveIdeIcon("git_branch", 24.0F);
    return Column {
      Spacer(),
      git_icon ? View(Image(*git_icon).Tint(theme.colors.on_surface_variant).With(Frame{.width = 24.0F, .height = 24.0F}))
               : View{},
      Text("Not a Git Repository")
          .Style(TextStyle{.font = Font::System(13.0F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface}),
      ws.active_folder_uri.empty()
          ? View(Text("Open a folder to inspect changes or initialize Git.")
                     .Align(TextAlign::Center)
                     .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant}))
          : GitPrimaryActionButton(
                "Initialize Repository",
                [runtime, tasks, folder_uri = ws.active_folder_uri] {
                  tasks.Launch([runtime, folder_uri]() -> Task<void> {
                    auto resolved = co_await runtime->Vfs()->ResolveAsync(folder_uri);
                    if (resolved.Succeeded() && resolved.Value()->TryLocalFile()) {
                      auto init = co_await runtime->Git()->InitRepositoryAsync(*resolved.Value()->TryLocalFile());
                      if (init.Succeeded()) {
                        runtime->Workbench()->SetStatusMessage("Initialized Git repository", false);
                      } else {
                        runtime->Workbench()->SetStatusMessage("Git init failed: " + init.Error().message, true);
                      }
                    }
                  });
                }
            ),
      Spacer(),
    }.With(
        Grow(),
        Padding(theme.spacing.medium),
        Spacing(10.0F),
        CrossAlign(CrossAxisAlignment::Center)
    );
  }

  auto load_commits = [runtime, tasks, commits] {
    tasks.Launch([runtime, commits]() -> Task<void> {
      auto res = co_await runtime->Git()->RecentCommitsAsync(20);
      if (res.Succeeded()) {
        commits = std::move(res).Value();
      }
    });
  };

  auto open_diff_for_path = [runtime, tasks, work_uri = summary.work_directory_uri](const std::string& rel_path) {
    tasks.Launch([runtime, work_uri, rel_path]() -> Task<void> {
      auto head_res = co_await runtime->Git()->ReadHeadFileTextAsync(rel_path);
      const std::string original = head_res.Succeeded() ? head_res.Value() : std::string{};
      std::string modified;
      std::string work_file_uri = work_uri;
      if (!work_file_uri.empty() && work_file_uri.back() != '/') {
        work_file_uri.push_back('/');
      }
      work_file_uri += rel_path;
      auto resolved = co_await runtime->Vfs()->ResolveAsync(work_file_uri);
      if (resolved.Succeeded()) {
        auto text_res = co_await resolved.Value()->ReadTextAsync();
        if (text_res.Succeeded()) {
          modified = std::move(text_res).Value();
        }
      }
      const std::size_t slash = rel_path.rfind('/');
      const std::string fname = slash == std::string::npos ? rel_path : rel_path.substr(slash + 1);
      runtime->OpenDiffView(DiffSessionRequest{
          .uri = "diff://git/" + rel_path,
          .title = fname + " (HEAD ↔ Working Tree)",
          .language_id = DocumentManager::DetectLanguageId(rel_path),
          .original_text = original,
          .modified_text = std::move(modified),
          .modified_target_uri = work_file_uri,
          .modified_read_only = true,
      });
    });
  };

  auto open_file_for_path = [runtime, tasks, work_uri = summary.work_directory_uri](const std::string& rel_path) {
    std::string file_uri = work_uri;
    if (!file_uri.empty() && file_uri.back() != '/') {
      file_uri.push_back('/');
    }
    file_uri += rel_path;
    tasks.Launch([runtime, file_uri]() -> Task<void> { (void)co_await runtime->Documents()->OpenUriAsync(file_uri); });
  };

  auto confirm_discard_paths = [runtime, tasks, dialog](std::vector<std::string> paths, std::string title) {
    if (paths.empty()) return;
    dialog.Show(
        std::move(title),
        "This permanently reverts working-tree edits or removes untracked files for " +
            std::to_string(paths.size()) + " path(s).",
        "Discard",
        "Cancel",
        [runtime, tasks, list = std::move(paths)]() mutable {
          tasks.Launch([runtime, targets = std::move(list)]() mutable -> Task<void> {
            auto res = co_await runtime->Git()->DiscardFilesAsync(std::move(targets));
            if (res.Succeeded()) {
              runtime->Workbench()->SetStatusMessage("Discarded working-tree changes", false);
            } else {
              runtime->Workbench()->SetStatusMessage("Discard failed: " + res.Error().message, true);
            }
          });
        },
        [] {}
    );
  };

  const std::string filter_lower = LowerAscii(filter_query->text);
  std::vector<GitTreeLeaf> staged_leaves;
  std::vector<GitTreeLeaf> unstaged_leaves;
  std::vector<std::string> all_unstaged_paths;

  for (const auto& ch : summary.changes) {
    if (!filter_lower.empty() && LowerAscii(ch.path).find(filter_lower) == std::string::npos) {
      continue;
    }
    const StatusInfo info = ClassifyChange(ch, pal);
    const std::size_t slash = ch.path.rfind('/');
    GitTreeLeaf leaf{
        .rel_path = ch.path,
        .file_name = slash == std::string::npos ? ch.path : ch.path.substr(slash + 1),
        .status_letter = info.letter,
        .status_color = info.color,
    };
    if (ch.staged) {
      staged_leaves.push_back(leaf);
    }
    if (ch.unstaged || ch.untracked || ch.conflicted) {
      all_unstaged_paths.push_back(ch.path);
      unstaged_leaves.push_back(std::move(leaf));
    }
  }

  const bool is_tree = tree_view;
  const auto collapsed_set = static_cast<std::set<std::string, std::less<>>>(collapsed_dirs);

  auto render_change_section = [&](const std::vector<GitTreeLeaf>& leaves, bool staged) -> std::vector<View> {
    std::vector<View> out;
    if (leaves.empty()) {
      return out;
    }
    const std::string key_prefix = staged ? "staged-" : "chg-";

    auto make_leaf_row = [&](const GitTreeLeaf& f, int depth) {
      const std::string rel = f.rel_path;
      return GitChangeRow(
                 runtime,
                 summary.work_directory_uri,
                 rel,
                 f.status_letter,
                 f.status_color,
                 staged,
                 depth,
                 [open_diff_for_path, rel] { open_diff_for_path(rel); },
                 [open_file_for_path, rel] { open_file_for_path(rel); },
                 [runtime, tasks, staged, rel] {
                   tasks.Launch([runtime, staged, rel]() -> Task<void> {
                     auto res = staged ? co_await runtime->Git()->UnstageFilesAsync({rel})
                                       : co_await runtime->Git()->StageFilesAsync({rel});
                     if (!res.Succeeded()) {
                       runtime->Workbench()->SetStatusMessage(res.Error().message, true);
                     }
                   });
                 },
                 staged ? std::function<void()>{}
                        : std::function<void()>([confirm_discard_paths, rel] {
                            confirm_discard_paths({rel}, "Discard changes in \"" + rel + "\"?");
                          })
             )
          .Key("git-" + key_prefix + rel);
    };

    if (!is_tree) {
      out.reserve(leaves.size());
      for (const auto& f : leaves) {
        out.push_back(make_leaf_row(f, -1));
      }
      return out;
    }

    auto root = BuildCompactedTree(leaves);
    auto emit_tree = [&](auto& self, const GitTreeNode& node, int depth) -> void {
      for (const auto& [_, sub] : node.subdirs) {
        const std::string dir_key = key_prefix + sub->full_dir_path;
        const bool is_collapsed = collapsed_set.contains(dir_key);
        std::vector<std::string> dir_paths;
        sub->CollectPaths(dir_paths);
        const std::string seg_label = sub->segment;
        const std::string full_dir = sub->full_dir_path;

        out.push_back(
            GitFolderRow(
                seg_label,
                full_dir,
                sub->TotalFileCount(),
                depth,
                is_collapsed,
                staged,
                [collapsed_dirs, dir_key] {
                  auto next = static_cast<std::set<std::string, std::less<>>>(collapsed_dirs);
                  if (next.contains(dir_key)) {
                    next.erase(dir_key);
                  } else {
                    next.insert(dir_key);
                  }
                  collapsed_dirs = std::move(next);
                },
                [runtime, tasks, staged, dir_paths] {
                  tasks.Launch([runtime, staged, paths = dir_paths]() mutable -> Task<void> {
                    auto res = staged ? co_await runtime->Git()->UnstageFilesAsync(std::move(paths))
                                      : co_await runtime->Git()->StageFilesAsync(std::move(paths));
                    if (!res.Succeeded()) {
                      runtime->Workbench()->SetStatusMessage(res.Error().message, true);
                    }
                  });
                },
                staged ? std::function<void()>{}
                       : std::function<void()>([confirm_discard_paths, dir_paths, full_dir] {
                           confirm_discard_paths(dir_paths, "Discard all changes in \"" + full_dir + "\"?");
                         })
            ).Key("git-dir-" + dir_key)
        );
        if (!is_collapsed) {
          self(self, *sub, depth + 1);
        }
      }
      for (const auto& f : node.files) {
        out.push_back(make_leaf_row(f, depth));
      }
    };
    emit_tree(emit_tree, *root, 0);
    return out;
  };

  std::vector<View> staged_rows = render_change_section(staged_leaves, true);
  std::vector<View> unstaged_rows = render_change_section(unstaged_leaves, false);
  const std::size_t staged_count = staged_leaves.size();
  const std::size_t unstaged_count = unstaged_leaves.size();
  const bool is_amend = amend_mode;

  auto run_commit = [runtime, tasks, commit_message, is_amend, staged_count, unstaged_count, commits_open,
                     load_commits] {
    const std::string msg = commit_message->text;
    if (msg.empty()) {
      runtime->Workbench()->SetStatusMessage("Enter a commit message first", true);
      return;
    }
    tasks.Launch([runtime, commit_message, msg, is_amend, staged_count, unstaged_count, commits_open,
                  load_commits]() -> Task<void> {
      if (staged_count == 0 && unstaged_count > 0 && !is_amend &&
          runtime->Settings()->GetBool("git.autoStageOnCommit", true)) {
        auto st = co_await runtime->Git()->StageAllAsync();
        if (!st.Succeeded()) {
          runtime->Workbench()->SetStatusMessage("Stage failed: " + st.Error().message, true);
          co_return;
        }
      }
      auto res = co_await runtime->Git()->CommitAsync(msg, is_amend);
      if (res.Succeeded()) {
        commit_message = TextEditingValue{};
        runtime->Workbench()->SetStatusMessage(
            (is_amend ? "Amended " : "Committed ") + res.Value().substr(0, 7),
            false
        );
        if (static_cast<bool>(commits_open)) {
          load_commits();
        }
      } else {
        runtime->Workbench()->SetStatusMessage("Commit failed: " + res.Error().message, true);
      }
    });
  };

  const auto branch_icon = ResolveIdeIcon("git_branch", 13.5F);
  const auto chev_down_icon = ResolveIdeIcon("chevron_down", 12.0F);
  const auto plus_icon = ResolveIdeIcon("plus", 13.5F);
  const auto minus_icon = ResolveIdeIcon("minus", 13.5F);
  const auto discard_icon = ResolveIdeIcon("discard", 13.0F);
  const auto refresh_icon = ResolveIdeIcon("refresh", 13.5F);
  const auto check_icon = ResolveIdeIcon("check", 13.5F);
  const auto close_icon = ResolveIdeIcon("close", 13.0F);
  const auto more_icon = ResolveIdeIcon("ellipsis", 13.5F);

  View create_branch_bar;
  if (static_cast<bool>(creating_branch)) {
    auto do_create_branch = [runtime, tasks, creating_branch, new_branch_name] {
      const std::string name = new_branch_name->text;
      creating_branch = false;
      new_branch_name = TextEditingValue{};
      if (name.empty()) return;
      tasks.Launch([runtime, name]() -> Task<void> {
        auto res = co_await runtime->Git()->CreateBranchAsync(name, true);
        if (res.Succeeded()) {
          runtime->Workbench()->SetStatusMessage("Created & switched to " + name, false);
        } else {
          runtime->Workbench()->SetStatusMessage("Branch failed: " + res.Error().message, true);
        }
      });
    };
    create_branch_bar = Row {
      TextField(new_branch_name)
          .Placeholder("New branch name...")
          .OnChanged([new_branch_name](const TextEditingValue& v) { new_branch_name = v; })
          .OnSubmitted(do_create_branch)
          .With(Grow()),
      check_icon ? View(IconButton(*check_icon, "Create Branch").OnClick(do_create_branch))
                 : View(Button("Create").OnClick(do_create_branch)),
      close_icon ? View(IconButton(*close_icon, "Cancel").OnClick([creating_branch, new_branch_name] {
                     creating_branch = false;
                     new_branch_name = TextEditingValue{};
                   }))
                 : View{},
    }.With(
        Padding(EdgeInsets::Symmetric(8.0F, 4.0F)),
        Spacing(4.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg}
    );
  }

  View filter_bar;
  if (static_cast<bool>(filter_open)) {
    filter_bar = Row {
      TextField(filter_query)
          .Placeholder("Filter changed files...")
          .OnChanged([filter_query](const TextEditingValue& v) { filter_query = v; })
          .With(Grow()),
      close_icon ? View(IconButton(*close_icon, "Close Filter").OnClick([filter_open, filter_query] {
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

  auto make_section_header = [&](const std::string& title, std::size_t count, State<bool> open_state,
                                 std::vector<View> actions, std::function<void(bool)> on_toggled = {}) {
    const bool is_open = open_state;
    const auto chev = ResolveIdeIcon(is_open ? "chevron_down" : "chevron_right", 11.5F);
    std::vector<View> row_items;
    row_items.push_back(chev ? View(Image(*chev).Tint(pal.muted_text).With(Frame{.width = 11.5F, .height = 11.5F}))
                             : View{});
    row_items.push_back(Text(title)
                            .Style(TextStyle{.font = Font::System(10.5F).WithWeight(FontWeight::SemiBold),
                                             .foreground = theme.colors.on_surface_variant})
                            .With(Grow()));
    for (auto& act : actions) {
      row_items.push_back(std::move(act));
    }
    row_items.push_back(
        Text(std::to_string(count))
            .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = theme.colors.on_surface_variant})
            .With(Padding(EdgeInsets::Symmetric(6.0F, 1.0F)), Background{pal.hover_bg}, CornerRadius(8.0F))
    );
    return Row(std::move(row_items))
        .With(
            Frame{.height = 26.0F},
            Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
            Spacing(4.0F),
            CrossAlign(CrossAxisAlignment::Center),
            PointerCursor(PointerCursorKind::Hand)
        )
        .OnClick([open_state, on_toggled = std::move(on_toggled)] {
          const bool next = !static_cast<bool>(open_state);
          open_state = next;
          if (on_toggled) on_toggled(next);
        });
  };

  std::vector<View> staged_actions;
  if (staged_count > 0 && minus_icon) {
    staged_actions.push_back(IconButton(*minus_icon, "Unstage All")
                                 .With(Tooltip("Unstage All Changes"))
                                 .OnClick([runtime, tasks] {
                                   tasks.Launch([runtime]() -> Task<void> {
                                     auto res = co_await runtime->Git()->UnstageAllAsync();
                                     if (!res.Succeeded()) {
                                       runtime->Workbench()->SetStatusMessage(res.Error().message, true);
                                     }
                                   });
                                 }));
  }

  std::vector<View> unstaged_actions;
  if (unstaged_count > 0 && discard_icon) {
    unstaged_actions.push_back(IconButton(*discard_icon, "Discard All Changes")
                                   .With(Tooltip("Discard All Changes"))
                                   .OnClick([confirm_discard_paths, all_unstaged_paths] {
                                     confirm_discard_paths(all_unstaged_paths, "Discard All Unstaged Changes?");
                                   }));
  }
  if (unstaged_count > 0 && plus_icon) {
    unstaged_actions.push_back(IconButton(*plus_icon, "Stage All")
                                   .With(Tooltip("Stage All Changes"))
                                   .OnClick([runtime, tasks] {
                                     tasks.Launch([runtime]() -> Task<void> {
                                       auto res = co_await runtime->Git()->StageAllAsync();
                                       if (!res.Succeeded()) {
                                         runtime->Workbench()->SetStatusMessage(res.Error().message, true);
                                       }
                                     });
                                   }));
  }

  const auto commit_list = static_cast<std::vector<GitCommitEntry>>(commits);
  const std::string exp_cid = expanded_commit_id;
  const auto exp_files = static_cast<std::vector<GitCommitFileDelta>>(expanded_commit_files);
  std::vector<View> commit_rows;
  if (static_cast<bool>(commits_open)) {
    for (const auto& c : commit_list) {
      const bool is_exp = (c.id == exp_cid);
      const std::string cid = c.id;
      commit_rows.push_back(GitCommitRow(
                                runtime,
                                c,
                                is_exp,
                                is_tree,
                                is_exp ? exp_files : std::vector<GitCommitFileDelta>{},
                                [runtime, tasks, expanded_commit_id, expanded_commit_files, cid, is_exp] {
                                  if (is_exp) {
                                    expanded_commit_id = std::string{};
                                    expanded_commit_files = {};
                                    return;
                                  }
                                  expanded_commit_id = cid;
                                  expanded_commit_files = {};
                                  tasks.Launch([runtime, expanded_commit_files, cid]() -> Task<void> {
                                    auto res = co_await runtime->Git()->CommitFilesAsync(cid);
                                    if (res.Succeeded()) {
                                      expanded_commit_files = std::move(res).Value();
                                    }
                                  });
                                }
                            ).Key("commit-" + c.id));
    }
  }

  std::string commit_btn_label = is_amend ? "Amend Commit" : "Commit";
  if (!is_amend) {
    if (staged_count > 0) {
      commit_btn_label = "Commit (" + std::to_string(staged_count) + " Staged)";
    } else if (unstaged_count > 0) {
      commit_btn_label = "Stage All & Commit";
    }
  }

  return Column {
    // Interactive Branch Switcher & View-Mode / Stash / Refresh Toolbar
    Row {
      Row {
        branch_icon ? View(Image(*branch_icon).Tint(theme.colors.primary).With(Frame{.width = 13.5F, .height = 13.5F}))
                    : View{},
        Text(summary.branch_name)
            .Style(TextStyle{.font = Font::Monospace(11.5F).WithWeight(FontWeight::Medium),
                             .foreground = theme.colors.on_surface})
            .LineLimit(1)
            .Overflow(TextOverflow::Ellipsis),
        chev_down_icon ? View(Image(*chev_down_icon).Tint(pal.muted_text).With(Frame{.width = 11.5F, .height = 11.5F}))
                       : View{},
      }.With(
          branch_anchor,
          Padding(EdgeInsets::Symmetric(6.0F, 3.0F)),
          Spacing(4.0F),
          CrossAlign(CrossAxisAlignment::Center),
          CornerRadius(4.0F),
          PointerCursor(PointerCursorKind::Hand),
          Tooltip("Switch Branch")
      ).OnClick([runtime, tasks, menu, branch_anchor, creating_branch, commits_open, load_commits] {
        tasks.Launch([runtime, tasks, menu, branch_anchor, creating_branch, commits_open, load_commits]() -> Task<void> {
          auto res = co_await runtime->Git()->ListBranchesAsync();
          std::vector<MenuEntry> entries;
          if (res.Succeeded()) {
            for (const auto& b : res.Value()) {
              if (b.is_remote) continue;
              const std::string name = b.name;
              entries.push_back(MakeIdeMenuItem("git_branch", name,
                                                [runtime, tasks, name, commits_open, load_commits] {
                                                  tasks.Launch([runtime, name, commits_open, load_commits]() -> Task<void> {
                                                    auto sw = co_await runtime->Git()->SwitchBranchAsync(name);
                                                    if (sw.Succeeded()) {
                                                      runtime->Workbench()->SetStatusMessage("Switched to " + name);
                                                      if (static_cast<bool>(commits_open)) load_commits();
                                                    } else {
                                                      runtime->Workbench()->SetStatusMessage(sw.Error().message, true);
                                                    }
                                                  });
                                                },
                                                !b.is_current)
                                    .Checked(b.is_current));
            }
            entries.push_back(MenuSection{});
          }
          entries.push_back(MakeIdeMenuItem("plus", "Create New Branch...", [creating_branch] {
            creating_branch = true;
          }));
          menu.Show(branch_anchor, std::move(entries));
        });
      }),
      Spacer().With(Grow()),
      // Tree View vs List View toggle
      IdeIconToggle(
          is_tree ? "tree_view" : "list_view",
          is_tree,
          is_tree ? "View as Flat List" : "View as Directory Tree",
          [tree_view] { tree_view = !static_cast<bool>(tree_view); },
          13.5F
      ).Key("git-toggle-tree"),
      IdeIconToggle(
          "filter",
          static_cast<bool>(filter_open),
          "Filter Changed Files",
          [filter_open, filter_query] {
            const bool next = !static_cast<bool>(filter_open);
            filter_open = next;
            if (!next) filter_query = TextEditingValue{};
          },
          13.5F
      ),
      refresh_icon ? View(IconButton(*refresh_icon, "Refresh Git Status")
                              .With(Enabled(!is_busy),
                                    Tooltip(is_busy ? "Scanning Git status..." : "Refresh Status"))
                              .OnClick([runtime, tasks, commits_open, load_commits] {
                                tasks.Launch([runtime]() -> Task<void> {
                                  (void)co_await runtime->Git()->RefreshStatusAsync();
                                });
                                if (static_cast<bool>(commits_open)) {
                                  load_commits();
                                }
                              }))
                   : View{},
      more_icon
          ? View(IconButton(*more_icon, "More Git Actions")
                     .With(more_anchor, Tooltip("More Git Actions"))
                     .OnClick([runtime, tasks, menu, more_anchor, creating_branch, tree_view, collapsed_dirs] {
                       std::vector<MenuEntry> entries;
                       entries.push_back(MakeIdeMenuItem("plus", "Create New Branch...", [creating_branch] {
                         creating_branch = true;
                       }));
                       entries.push_back(MenuSection{});
                       entries.push_back(MakeIdeMenuItem("stash_save", "Stash Changes", [runtime, tasks] {
                         tasks.Launch([runtime]() -> Task<void> {
                           auto res = co_await runtime->Git()->SaveStashAsync("WIP", false);
                           if (res.Succeeded()) {
                             runtime->Workbench()->SetStatusMessage("Stashed working changes", false);
                           } else {
                             runtime->Workbench()->SetStatusMessage("Stash failed: " + res.Error().message, true);
                           }
                         });
                       }));
                       entries.push_back(MakeIdeMenuItem("stash_save", "Stash (Include Untracked)", [runtime, tasks] {
                         tasks.Launch([runtime]() -> Task<void> {
                           auto res = co_await runtime->Git()->SaveStashAsync("WIP (untracked)", true);
                           if (res.Succeeded()) {
                             runtime->Workbench()->SetStatusMessage("Stashed changes + untracked files", false);
                           } else {
                             runtime->Workbench()->SetStatusMessage("Stash failed: " + res.Error().message, true);
                           }
                         });
                       }));
                       entries.push_back(MakeIdeMenuItem("stash_pop", "Pop Latest Stash", [runtime, tasks] {
                         tasks.Launch([runtime]() -> Task<void> {
                           auto res = co_await runtime->Git()->PopLatestStashAsync();
                           if (res.Succeeded()) {
                             runtime->Workbench()->SetStatusMessage("Popped latest stash", false);
                           } else {
                             runtime->Workbench()->SetStatusMessage("Pop stash failed: " + res.Error().message, true);
                           }
                         });
                       }));
                       entries.push_back(MenuSection{});
                       entries.push_back(MakeIdeMenuItem("plus", "Stage All Changes", [runtime, tasks] {
                         tasks.Launch([runtime]() -> Task<void> {
                           (void)co_await runtime->Git()->StageAllAsync();
                         });
                       }));
                       entries.push_back(MakeIdeMenuItem("minus", "Unstage All Changes", [runtime, tasks] {
                         tasks.Launch([runtime]() -> Task<void> {
                           (void)co_await runtime->Git()->UnstageAllAsync();
                         });
                       }));
                       if (static_cast<bool>(tree_view)) {
                         entries.push_back(MenuSection{});
                         entries.push_back(MakeIdeMenuItem("expand_all", "Expand All Folders", [collapsed_dirs] {
                           collapsed_dirs = {};
                         }));
                       }
                       menu.Show(more_anchor, std::move(entries),
                                 MenuOptions{.placement = AnchorPlacement{AnchorSide::Below, AnchorAlignment::End}});
                     }))
          : View{},
    }.With(
        Frame{.height = 30.0F},
        Padding(EdgeInsets{.top = 0.0F, .right = 6.0F, .bottom = 0.0F, .left = 6.0F}),
        Spacing(2.0F),
        CrossAlign(CrossAxisAlignment::Center)
    ),
    // Fixed 2dp track slot prevents layout jitter when indeterminate scan progress appears/disappears.
    is_busy ? View(ProgressBar().With(Frame{.height = 2.0F}).Key("git-scan-progress"))
            : View(Column {}.With(Frame{.height = 2.0F})),
    std::move(create_branch_bar),
    std::move(filter_bar),
    // Commit Composer
    Column {
      TextField(commit_message)
          .LineLimits(TextFieldLineLimits::MultiLine(2, 5))
          .Placeholder("Message (Cmd/Ctrl+Enter to commit)")
          .OnChanged([commit_message](const TextEditingValue& v) { commit_message = v; })
          .On<ViewEvents::KeyIntercept>([run_commit](const KeyEvent& ev) {
            if (ev.type == KeyEventType::Down && ev.key == Key::Enter &&
                (ev.modifiers.meta || ev.modifiers.control)) {
              run_commit();
              return true;
            }
            return false;
          }),
      Row {
        GitAmendToggleButton(is_amend, [amend_mode, is_amend] { amend_mode = !is_amend; }).Key("git-amend-toggle"),
        GitPrimaryActionButton(commit_btn_label, run_commit, true).Key("git-commit-button"),
      }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
    }.With(Padding(EdgeInsets::Symmetric(8.0F, 6.0F)), Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    Divider(),
    // Staged, Unstaged & Recent Commits Scrollable Tree/List
    ScrollView(
        Column {
          make_section_header("STAGED CHANGES", staged_count, staged_open, std::move(staged_actions)),
          static_cast<bool>(staged_open) && !staged_rows.empty()
              ? View(Column(std::move(staged_rows))
                         .With(Padding(EdgeInsets::Symmetric(4.0F, 2.0F)),
                               Spacing(1.0F),
                               CrossAlign(CrossAxisAlignment::Stretch)))
              : View{},
          make_section_header("CHANGES", unstaged_count, changes_open, std::move(unstaged_actions)),
          static_cast<bool>(changes_open) && !unstaged_rows.empty()
              ? View(Column(std::move(unstaged_rows))
                         .With(Padding(EdgeInsets::Symmetric(4.0F, 2.0F)),
                               Spacing(1.0F),
                               CrossAlign(CrossAxisAlignment::Stretch)))
              : View{},
          (staged_count == 0 && unstaged_count == 0)
              ? View(Text(filter_lower.empty() ? "Working tree clean" : "No matching changed files")
                         .Style(TextStyle{.font = Font::System(11.5F), .foreground = pal.muted_text})
                         .With(Padding(EdgeInsets::Symmetric(14.0F, 6.0F))))
              : View{},
          Divider(),
          make_section_header("COMMITS", commit_list.size(), commits_open, {},
                              [load_commits](bool opened) {
                                if (opened) load_commits();
                              }),
          static_cast<bool>(commits_open) && !commit_rows.empty()
              ? View(Column(std::move(commit_rows))
                         .With(Padding(EdgeInsets::Symmetric(4.0F, 2.0F)),
                               Spacing(1.0F),
                               CrossAlign(CrossAxisAlignment::Stretch)))
              : View{},
        }.With(CrossAlign(CrossAxisAlignment::Stretch))
    ).With(Grow(), ScrollBar()),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
}

} // namespace huxerui::ide::ui
