#include "ui/internal_ui.h"
#include "core/runtime_internal.h"
#include "ui/ide_i18n.h"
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

// Compacted Directory Tree Model (VS Code / JetBrains style folder compaction)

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

// Unified SDK TreeView Model for Source Control (Sections, Folders, Files, Commits)

enum class GitScmItemKind : std::uint8_t {
  Section,
  Folder,
  ChangeFile,
  ConflictFile,
  EmptyHint,
  Commit,
  CommitFolder,
  CommitFile,
};

struct GitScmItem final {
  GitScmItemKind kind = GitScmItemKind::Section;
  std::string key;
  std::string label;
  std::string secondary;
  std::string tooltip;
  std::string rel_path;
  std::string commit_id;
  std::string commit_short_id;
  std::string status_letter;
  Color status_color = Color::Transparent();
  bool staged = false;
  bool is_flat_view = false;
  std::size_t count = 0;
  std::vector<std::string> batch_paths;
  std::vector<std::shared_ptr<GitScmItem>> children;
};

[[huxerui::composable]]
View GitSectionRow(std::string title, std::size_t count, bool show_count, bool staged_section,
    std::function<void()> on_stage_all, std::function<void()> on_discard_all,
    std::optional<Color> title_color_override = std::nullopt) {
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto plus_icon = ResolveIdeIcon("plus", 13.0F);
  const auto minus_icon = ResolveIdeIcon("minus", 13.0F);
  const auto discard_icon = ResolveIdeIcon("discard", 12.5F);

  namespace s = ::huxerui_ide::strings;
  const std::string discard_all_label = UseIdeString(s::git_discard_all, "Discard All Changes");
  const std::string stage_label =
      staged_section ? UseIdeString(s::git_unstage_all, "Unstage All Changes")
                     : UseIdeString(s::git_stage_all, "Stage All Changes");

  return Row {
    Text(std::move(title))
        .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::SemiBold),
                         .foreground = title_color_override.value_or(theme.colors.on_surface_variant)})
        .LineLimit(1)
        .With(Grow()),
    !staged_section && count > 0 && discard_icon && on_discard_all
        ? View(IconButton(*discard_icon, discard_all_label)
                   .With(Tooltip(discard_all_label))
                   .OnClick(std::move(on_discard_all)))
        : View{},
    count > 0 && on_stage_all && (staged_section ? minus_icon.has_value() : plus_icon.has_value())
        ? View(IconButton(staged_section ? *minus_icon : *plus_icon, stage_label)
                   .With(Tooltip(stage_label))
                   .OnClick(std::move(on_stage_all)))
        : View{},
    show_count
        ? View(Text(std::to_string(count))
                   .Style(TextStyle{.font = Font::Monospace(10.5F),
                                    .foreground = title_color_override.value_or(theme.colors.on_surface_variant)})
                   .With(Padding(EdgeInsets::Symmetric(6.0F, 1.0F)), Background{pal.hover_bg}, CornerRadius(8.0F)))
        : View{},
  }.With(
      Spacing(4.0F),
      CrossAlign(CrossAxisAlignment::Center)
  );
}

[[huxerui::composable]]
View GitConflictRow(std::shared_ptr<IdeRuntime> runtime, std::string work_uri, std::string rel_path,
    std::function<void()> on_open_file, std::function<void()> on_accept_ours,
    std::function<void()> on_accept_theirs, std::function<void()> on_mark_resolved) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto menu = UseMenu();
  const auto clipboard = TryUseClipboard();
  const auto application = TryUseApplication();

  const std::size_t slash = rel_path.rfind('/');
  const std::string fname = slash == std::string::npos ? rel_path : rel_path.substr(slash + 1);
  const std::string dir = slash == std::string::npos ? std::string{} : rel_path.substr(0, slash);
  const auto file_icon = ResolveFileIcon(fname, false, false, 13.5F);
  const auto ours_icon = ResolveIdeIcon("check", 12.5F);
  const auto theirs_icon = ResolveIdeIcon("download", 12.5F);
  const auto resolved_icon = ResolveIdeIcon("circle_check", 12.5F);

  std::string file_uri = work_uri;
  if (!file_uri.empty() && file_uri.back() != '/') {
    file_uri.push_back('/');
  }
  file_uri += rel_path;

  namespace s = ::huxerui_ide::strings;
  const std::string lbl_open = UseIdeString(s::git_open_file, "Open File");
  const std::string lbl_ours = UseIdeString(s::git_accept_current, "Accept Current");
  const std::string lbl_theirs = UseIdeString(s::git_accept_incoming, "Accept Incoming");
  const std::string lbl_resolved = UseIdeString(s::git_mark_resolved, "Mark Resolved");

  return Row {
    file_icon ? View(Image(*file_icon).Tint(pal.git_warning).With(Frame{.width = 13.5F, .height = 13.5F})) : View{},
    Text(fname)
        .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium),
                         .foreground = theme.colors.on_surface})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis),
    dir.empty()
        ? Spacer().With(Grow())
        : View(Text(dir)
                   .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})
                   .LineLimit(1)
                   .Overflow(TextOverflow::StartEllipsis)
                   .With(Grow())),
    static_cast<bool>(hovered) && ours_icon
        ? View(IconButton(*ours_icon, lbl_ours)
                   .With(Tooltip(lbl_ours))
                   .OnClick(on_accept_ours)
                   .Key("git-conflict-ours-" + rel_path))
        : View{},
    static_cast<bool>(hovered) && theirs_icon
        ? View(IconButton(*theirs_icon, lbl_theirs)
                   .With(Tooltip(lbl_theirs))
                   .OnClick(on_accept_theirs)
                   .Key("git-conflict-theirs-" + rel_path))
        : View{},
    static_cast<bool>(hovered) && resolved_icon
        ? View(IconButton(*resolved_icon, lbl_resolved)
                   .With(Tooltip(lbl_resolved))
                   .OnClick(on_mark_resolved)
                   .Key("git-conflict-resolved-" + rel_path))
        : View{},
    Text("C")
        .Style(TextStyle{.font = Font::Monospace(11.0F).WithWeight(FontWeight::SemiBold), .foreground = pal.git_warning})
        .With(Frame{.min_width = 14.0F}),
  }.With(
      Spacing(5.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Tooltip(rel_path)
  )
      .On<ViewEvents::ContextMenuRequested>(
          [runtime, menu, clipboard, application, file_uri, rel_path, lbl_open, lbl_ours, lbl_theirs, lbl_resolved,
           on_open_file, on_accept_ours, on_accept_theirs, on_mark_resolved](Point pt) {
            namespace s = ::huxerui_ide::strings;
            std::vector<MenuEntry> entries;
            entries.push_back(MakeIdeMenuItem("external_link", lbl_open, on_open_file));
            entries.push_back(MenuSection{});
            entries.push_back(MakeIdeMenuItem("check", lbl_ours, on_accept_ours));
            entries.push_back(MakeIdeMenuItem("download", lbl_theirs, on_accept_theirs));
            entries.push_back(MakeIdeMenuItem("circle_check", lbl_resolved, on_mark_resolved));
            entries.push_back(MenuSection{});
            entries.push_back(MakeIdeMenuItem("copy", GetIdeString(runtime.get(), s::git_copy_rel_path, "Copy Relative Path"),
                                              [runtime, clipboard, rel_path] {
                                                CopyTextWithFeedback(runtime, clipboard, rel_path, "relative path");
                                              }));
            entries.push_back(MakeIdeMenuItem(
                "folder_tree", GetIdeString(runtime.get(), s::git_reveal_explorer, "Reveal in Explorer View"),
                [runtime, file_uri] { runtime->Workbench()->RevealInExplorer(file_uri); }));
            if (CanRevealInFileManager(application)) {
              entries.push_back(MakeIdeMenuItem(
                  "external_link", RevealInFileManagerLabel(runtime.get()),
                  [runtime, application, file_uri] {
                    RevealUriInFileManagerWithFeedback(runtime, application, file_uri);
                  },
                  CanRevealUriInFileManager(application, file_uri)));
            }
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
View GitOperationBanner(GitRepositorySummary summary,
    std::function<void()> on_continue, std::function<void()> on_skip, std::function<void()> on_abort) {
  namespace s = ::huxerui_ide::strings;
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = UseIdePalette(theme);

  std::string title;
  switch (summary.active_operation) {
    case GitOperationKind::Merge: title = UseIdeString(s::git_op_merge, "Merge in progress"); break;
    case GitOperationKind::Rebase: title = UseIdeString(s::git_op_rebase, "Rebase in progress"); break;
    case GitOperationKind::CherryPick: title = UseIdeString(s::git_op_cherry_pick, "Cherry-pick in progress"); break;
    case GitOperationKind::Revert: title = UseIdeString(s::git_op_revert, "Revert in progress"); break;
    default: title = UseIdeString(s::git_op_other, "Git operation in progress"); break;
  }

  const bool has_conflicts = summary.conflict_count > 0;
  const std::string subtitle =
      has_conflicts
          ? UseIdeFormat(StringVariant::Format(s::git_op_conflicts_remaining_fmt, summary.conflict_count),
                         std::to_string(summary.conflict_count) + " unresolved conflict(s)")
          : UseIdeString(s::git_op_ready_continue, "All conflicts resolved — ready to continue");

  const Color accent = has_conflicts ? pal.git_warning : pal.git_added;
  const auto banner_icon = ResolveIdeIcon(has_conflicts ? "warning" : "circle_check", 13.5F);
  const bool can_continue = summary.can_continue_operation && !has_conflicts;

  const std::string lbl_continue = UseIdeString(s::git_op_continue, "Continue");
  const std::string lbl_skip = UseIdeString(s::git_op_skip, "Skip");
  const std::string lbl_abort = UseIdeString(s::git_op_abort, "Abort");

  return Column {
    Row {
      banner_icon ? View(Image(*banner_icon).Tint(accent).With(Frame{.width = 13.5F, .height = 13.5F})) : View{},
      Column {
        Text(std::move(title))
            .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::SemiBold),
                             .foreground = theme.colors.on_surface})
            .LineLimit(1),
        Text(std::move(subtitle))
            .Style(TextStyle{.font = Font::System(10.5F), .foreground = theme.colors.on_surface_variant})
            .LineLimit(1)
            .Overflow(TextOverflow::Ellipsis),
      }.With(Spacing(1.0F), Grow()),
    }.With(Spacing(7.0F), CrossAlign(CrossAxisAlignment::Center)),
    Row {
      Button(lbl_continue)
          .With(
              Frame{.height = 24.0F},
              Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
              Background{can_continue ? theme.colors.primary : pal.hover_bg},
              Foreground(can_continue ? theme.colors.on_primary : pal.muted_text),
              Border(Color::Transparent(), 0.0F),
              CornerRadius(5.0F),
              Enabled(can_continue)
          )
          .OnClick(std::move(on_continue))
          .Key("git-op-continue"),
      summary.can_skip_operation
          ? View(Button(lbl_skip)
                     .With(
                         Frame{.height = 24.0F},
                         Padding(EdgeInsets::Symmetric(9.0F, 0.0F)),
                         CornerRadius(5.0F)
                     )
                     .OnClick(std::move(on_skip))
                     .Key("git-op-skip"))
          : View{},
      Spacer().With(Grow()),
      summary.can_abort_operation
          ? View(Button(lbl_abort)
                     .With(
                         Frame{.height = 24.0F},
                         Padding(EdgeInsets::Symmetric(9.0F, 0.0F)),
                         Foreground(theme.colors.error),
                         Border(WithAlpha(theme.colors.error, 0.35F), 1.0F),
                         CornerRadius(5.0F)
                     )
                     .OnClick(std::move(on_abort))
                     .Key("git-op-abort"))
          : View{},
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
  }.With(
      Padding(EdgeInsets::Symmetric(10.0F, 8.0F)),
      Spacing(7.0F),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{WithAlpha(accent, dark ? 0.14F : 0.09F)},
      Border(WithAlpha(accent, dark ? 0.36F : 0.28F), 1.0F),
      CornerRadius(6.0F)
  ).Key("git-operation-banner");
}

[[huxerui::composable]]
View GitChangeRow(std::shared_ptr<IdeRuntime> runtime, std::string work_uri, std::string rel_path, std::string letter,
    Color badge_color, bool staged, bool flat_view, std::function<void()> on_open_diff,
    std::function<void()> on_open_file, std::function<void()> on_toggle_stage, std::function<void()> on_discard) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto menu = UseMenu();
  const auto clipboard = TryUseClipboard();
  const auto application = TryUseApplication();

  const std::size_t slash = rel_path.rfind('/');
  const std::string fname = slash == std::string::npos ? rel_path : rel_path.substr(slash + 1);
  const std::string dir = (!flat_view || slash == std::string::npos) ? std::string{} : rel_path.substr(0, slash);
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

  namespace s = ::huxerui_ide::strings;
  const std::string open_file_label = UseIdeString(s::common_open_file, "Open File");
  const std::string discard_label = UseIdeString(s::git_discard_changes, "Discard Changes");
  const std::string toggle_stage_label =
      staged ? UseIdeString(s::git_unstage, "Unstage Changes") : UseIdeString(s::git_stage, "Stage Changes");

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
        ? View(IconButton(*open_icon, open_file_label).With(Tooltip(open_file_label)).OnClick(on_open_file))
        : View{},
    static_cast<bool>(hovered) && !staged && discard_icon && on_discard
        ? View(IconButton(*discard_icon, discard_label)
                   .With(Tooltip(discard_label))
                   .OnClick(on_discard))
        : View{},
    static_cast<bool>(hovered) && stage_icon
        ? View(IconButton(*stage_icon, toggle_stage_label)
                   .With(Tooltip(toggle_stage_label))
                   .OnClick(on_toggle_stage))
        : View{},
    Text(std::move(letter))
        .Style(TextStyle{.font = Font::Monospace(11.0F).WithWeight(FontWeight::SemiBold), .foreground = badge_color})
        .With(Frame{.min_width = 14.0F}),
  }.With(
      Spacing(5.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Tooltip(rel_path)
  )
      .On<ViewEvents::ContextMenuRequested>(
          [runtime, menu, clipboard, application, file_uri, rel_path, staged, on_open_diff, on_open_file, on_toggle_stage,
           on_discard](Point pt) {
            namespace s = ::huxerui_ide::strings;
            std::vector<MenuEntry> entries;
            entries.push_back(MakeIdeMenuItem("file_diff", GetIdeString(runtime.get(), s::git_open_diff, "Open Changes (Diff)"), on_open_diff));
            entries.push_back(MakeIdeMenuItem("external_link", GetIdeString(runtime.get(), s::common_open_file, "Open File"), on_open_file));
            entries.push_back(MenuSection{});
            entries.push_back(MakeIdeMenuItem(staged ? "minus" : "plus",
                                              staged ? GetIdeString(runtime.get(), s::git_unstage, "Unstage Changes")
                                                     : GetIdeString(runtime.get(), s::git_stage, "Stage Changes"),
                                              on_toggle_stage));
            if (!staged && on_discard) {
              entries.push_back(MakeIdeMenuItem("discard", GetIdeString(runtime.get(), s::git_discard_changes_ellipsis, "Discard Changes..."), on_discard));
            }
            entries.push_back(MenuSection{});
            entries.push_back(MakeIdeMenuItem("copy", GetIdeString(runtime.get(), s::git_copy_rel_path, "Copy Relative Path"), [runtime, clipboard, rel_path] {
              CopyTextWithFeedback(runtime, clipboard, rel_path, "relative path");
            }));
            entries.push_back(MakeIdeMenuItem(
                "folder_tree", GetIdeString(runtime.get(), s::git_reveal_explorer, "Reveal in Explorer View"),
                [runtime, file_uri] { runtime->Workbench()->RevealInExplorer(file_uri); }));
            if (CanRevealInFileManager(application)) {
              entries.push_back(MakeIdeMenuItem(
                  "external_link", RevealInFileManagerLabel(runtime.get()),
                  [runtime, application, file_uri] {
                    RevealUriInFileManagerWithFeedback(runtime, application, file_uri);
                  },
                  CanRevealUriInFileManager(application, file_uri)));
            }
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
View GitFolderRow(std::string folder_label, std::string full_dir_path, std::size_t file_count, bool expanded,
    bool staged, std::function<void()> on_toggle_stage_folder, std::function<void()> on_discard_folder) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto menu = UseMenu();
  const auto folder_icon = ResolveIdeIcon(expanded ? "folder_open" : "folder", 13.5F);
  const auto stage_icon = ResolveIdeIcon(staged ? "minus" : "plus", 12.5F);
  const auto discard_icon = ResolveIdeIcon("discard", 12.0F);

  namespace s = ::huxerui_ide::strings;
  const std::string discard_folder_label = UseIdeString(s::git_discard_folder, "Discard Changes in Folder");
  const std::string discard_folder_ellipsis = UseIdeString(s::git_discard_folder_ellipsis, "Discard All in Folder...");
  const std::string stage_folder_label =
      staged ? UseIdeString(s::git_unstage, "Unstage Changes") : UseIdeString(s::git_stage, "Stage Changes");

  return Row {
    folder_icon ? View(Image(*folder_icon).Tint(theme.colors.on_surface_variant).With(Frame{.width = 13.5F, .height = 13.5F}))
                : View{},
    Text(std::move(folder_label))
        .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium),
                         .foreground = theme.colors.on_surface_variant})
        .LineLimit(1)
        .Overflow(TextOverflow::MiddleEllipsis)
        .With(Grow()),
    static_cast<bool>(hovered) && !staged && discard_icon && on_discard_folder
        ? View(IconButton(*discard_icon, discard_folder_label)
                   .With(Tooltip(discard_folder_label))
                   .OnClick(on_discard_folder))
        : View{},
    static_cast<bool>(hovered) && stage_icon && on_toggle_stage_folder
        ? View(IconButton(*stage_icon, stage_folder_label)
                   .With(Tooltip(stage_folder_label))
                   .OnClick(on_toggle_stage_folder))
        : View{},
    file_count > 0
        ? View(Text(std::to_string(file_count))
                   .Style(TextStyle{.font = Font::Monospace(10.0F), .foreground = pal.muted_text})
                   .With(Padding(EdgeInsets::Symmetric(5.0F, 0.5F)), Background{pal.hover_bg}, CornerRadius(7.0F)))
        : View{},
  }.With(
      Spacing(5.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Tooltip(full_dir_path)
  )
      .On<ViewEvents::ContextMenuRequested>(
          [menu, staged, on_toggle_stage_folder, on_discard_folder, stage_folder_label, discard_folder_ellipsis](Point pt) {
            std::vector<MenuEntry> entries;
            if (on_toggle_stage_folder) {
              entries.push_back(MakeIdeMenuItem(staged ? "minus" : "plus",
                                                stage_folder_label,
                                                on_toggle_stage_folder));
            }
            if (!staged && on_discard_folder) {
              entries.push_back(MakeIdeMenuItem("discard", discard_folder_ellipsis, on_discard_folder));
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
View GitCommitItemRow(std::shared_ptr<IdeRuntime> runtime, std::string commit_hash, std::string subject,
    std::string short_id, std::string tooltip) {
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto menu = UseMenu();
  const auto clipboard = TryUseClipboard();
  const auto commit_icon = ResolveIdeIcon("git_commit", 13.0F);
  return Row {
    commit_icon ? View(Image(*commit_icon).Tint(theme.colors.primary).With(Frame{.width = 13.0F, .height = 13.0F}))
                : View{},
    Text(subject)
        .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Grow()),
    Text(short_id)
        .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
        .With(Padding(EdgeInsets::Symmetric(5.0F, 1.0F)), Background{pal.hover_bg}, CornerRadius(4.0F)),
  }.With(
      Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Tooltip(std::move(tooltip))
  ).On<ViewEvents::ContextMenuRequested>([runtime, menu, clipboard, commit_hash, subject](Point pt) {
    namespace s = ::huxerui_ide::strings;
    std::vector<MenuEntry> entries;
    entries.push_back(MakeIdeMenuItem("copy", GetIdeString(runtime.get(), s::git_copy_commit_hash, "Copy Commit Hash"),
                                      [runtime, clipboard, commit_hash] {
                                        CopyTextWithFeedback(runtime, clipboard, commit_hash, "commit hash");
                                      }));
    entries.push_back(MakeIdeMenuItem("copy",
                                      GetIdeString(runtime.get(), s::git_copy_commit_msg, "Copy Commit Message"),
                                      [runtime, clipboard, subject] {
                                        CopyTextWithFeedback(runtime, clipboard, subject, "commit message");
                                      }));
    menu.ShowAt(pt, std::move(entries));
  });
}

[[huxerui::composable]]
View GitCommitFileRow(std::shared_ptr<IdeRuntime> runtime, std::string label, std::string secondary,
    std::string rel_path, std::string status_letter, Color status_color) {
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto menu = UseMenu();
  const auto clipboard = TryUseClipboard();
  const auto fi = ResolveFileIcon(label, false, false, 12.5F);
  const Color ftint = ResolveFileIconTint(label, false, pal, theme.colors);
  return Row {
    fi ? View(Image(*fi).Tint(ftint).With(Frame{.width = 12.5F, .height = 12.5F})) : View{},
    Text(std::move(label))
        .Style(TextStyle{.font = Font::System(11.5F), .foreground = theme.colors.on_surface_variant})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis),
    secondary.empty()
        ? Spacer().With(Grow())
        : View(Text(std::move(secondary))
                   .Style(TextStyle{.font = Font::System(10.5F), .foreground = pal.muted_text})
                   .LineLimit(1)
                   .Overflow(TextOverflow::StartEllipsis)
                   .With(Grow())),
    Text(std::move(status_letter))
        .Style(TextStyle{.font = Font::Monospace(10.5F).WithWeight(FontWeight::SemiBold), .foreground = status_color})
        .With(Frame{.min_width = 14.0F}),
  }.With(
      Spacing(5.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Tooltip(rel_path)
  ).On<ViewEvents::ContextMenuRequested>([runtime, menu, clipboard, rel_path](Point pt) {
    namespace s = ::huxerui_ide::strings;
    std::vector<MenuEntry> entries;
    entries.push_back(MakeIdeMenuItem("copy", GetIdeString(runtime.get(), s::git_copy_rel_path, "Copy Relative Path"),
                                      [runtime, clipboard, rel_path] {
                                        CopyTextWithFeedback(runtime, clipboard, rel_path, "relative path");
                                      }));
    menu.ShowAt(pt, std::move(entries));
  });
}

[[huxerui::composable]]
View GitAmendToggleButton(bool active, std::function<void()> on_toggle) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;

  const Color bg = active
                       ? (is_m3 ? theme.colors.secondary_container
                                : WithAlpha(theme.colors.primary, dark ? 0.20F : 0.11F))
                       : (static_cast<bool>(hovered) ? pal.hover_bg : (is_m3 ? Color::Transparent() : pal.elevated_bg));
  const Color border_c = active
                             ? (is_m3 ? Color::Transparent() : WithAlpha(theme.colors.primary, dark ? 0.48F : 0.36F))
                             : pal.strong_border;
  const Color fg = active
                       ? (is_m3 ? theme.colors.on_secondary_container : theme.colors.primary)
                       : (static_cast<bool>(hovered) ? theme.colors.on_surface : theme.colors.on_surface_variant);
  const float radius = is_m3 ? 14.0F : (is_flat ? 4.0F : 6.0F);

  namespace s = ::huxerui_ide::strings;
  return Row {
    Text(UseIdeString(s::git_amend, "Amend"))
        .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium), .foreground = fg})
        .LineLimit(1),
  }.With(
      Frame{.height = 28.0F},
      Padding(EdgeInsets::Symmetric(is_m3 ? 12.0F : 10.0F, 0.0F)),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      Border(border_c, (is_m3 && active) ? 0.0F : 1.0F),
      CornerRadius(radius),
      PointerCursor(PointerCursorKind::Hand),
      Tooltip(UseIdeString(s::git_amend_tooltip, "Amend Previous Commit"))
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
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const float radius = is_m3 ? 14.0F : (is_flat ? 4.0F : 6.0F);

  const Color bg = static_cast<bool>(hovered)
                       ? WithAlpha(theme.colors.primary, dark ? 0.86F : 0.88F)
                       : theme.colors.primary;

  View btn = Row {
    Text(std::move(label))
        .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium),
                         .foreground = theme.colors.on_primary})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis),
  }.With(
      Frame{.height = 28.0F},
      Padding(EdgeInsets::Symmetric(is_m3 ? 14.0F : 12.0F, 0.0F)),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      CornerRadius(radius),
      PointerCursor(PointerCursorKind::Hand)
  );
  if (wb_style.control_chrome == IdeControlChrome::ElevatedSoft) {
    btn = std::move(btn).With(Shadow{
        .color = WithAlpha(theme.colors.primary, dark ? 0.30F : 0.22F),
        .offset = {0.0F, 1.0F},
        .blur_radius = 2.0F,
    });
  }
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
  const auto pal = UseIdePalette(theme);
  const auto tasks = UseTaskScope();
  const auto menu = UseMenu();
  const auto popup = UsePopup();
  const auto dialog = UseDialog();
  const auto branch_anchor = UseViewHandle();
  const auto more_anchor = UseViewHandle();
  const auto create_branch_focus = UseViewHandle();
  const auto filter_focus = UseViewHandle();

  const GitRepositorySummary summary = runtime->Git()->ObservableStatus();
  const bool is_busy = runtime->Git()->ObservableBusy();
  const detail::GitTransferStatus transfer = detail::GitInternal::ObservableTransferStatus(*runtime->Git());
  const WorkspaceSnapshot ws = runtime->Workspace()->ObservableSnapshot();

  auto commit_message = UseState(TextEditingValue{});
  auto amend_mode = UseState(false);
  auto tree_view = UseState(runtime->Settings()->GetBool("git.defaultTreeView", true));
  auto filter_open = UseState(false);
  auto filter_query = UseState(TextEditingValue{});
  auto collapsed_dirs = UseState<std::set<std::string, std::less<>>>({});
  auto conflicts_open = UseState(true);
  auto staged_open = UseState(true);
  auto changes_open = UseState(true);
  auto commits_open = UseState(false);
  auto creating_branch = UseState(false);
  auto new_branch_name = UseState(TextEditingValue{});
  auto commits = UseState<std::vector<GitCommitEntry>>({});
  auto expanded_commit_id = UseState<std::string>(std::string{});
  auto expanded_commit_files = UseState<std::vector<GitCommitFileDelta>>({});
  auto selected_key = UseState<std::string>(std::string{});

  Lifecycle(
      [create_branch_focus, open = static_cast<bool>(creating_branch)] {
        if (open) {
          create_branch_focus.RequestFocus();
        }
      },
      static_cast<bool>(creating_branch)
  );
  Lifecycle(
      [filter_focus, open = static_cast<bool>(filter_open)] {
        if (open) {
          filter_focus.RequestFocus();
        }
      },
      static_cast<bool>(filter_open)
  );

  namespace s = ::huxerui_ide::strings;
  if (!IdeGitService::IsSupported()) {
    return Column {
      Spacer(),
      Text(UseIdeString(s::git_unavailable, "Git is unavailable on this platform."))
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant}),
      Spacer(),
    }.With(Grow(), Padding(theme.spacing.medium), CrossAlign(CrossAxisAlignment::Center));
  }

  if (!summary.is_repository) {
    if (is_busy) {
      return Column {
        Spacer(),
        ProgressCircle().Key("git-initial-scan-spinner"),
        Text(UseIdeString(s::git_scanning, "Scanning Git repository..."))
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
      Text(UseIdeString(s::git_not_repo, "Not a Git Repository"))
          .Style(TextStyle{.font = Font::System(13.0F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface}),
      ws.active_folder_uri.empty()
          ? View(Text(UseIdeString(s::git_not_repo_no_folder, "Open a folder to inspect changes or initialize Git."))
                     .Align(TextAlign::Center)
                     .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant}))
          : GitPrimaryActionButton(
                UseIdeString(s::git_init_repo, "Initialize Repository"),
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
          .language_id = runtime->Documents()->DetectLanguageForPath(rel_path),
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

  auto confirm_discard_paths = [runtime, tasks, dialog](std::vector<std::string> paths, std::string target_label) {
    if (paths.empty()) return;
    namespace s = ::huxerui_ide::strings;
    dialog.Show(
        GetIdeString(runtime.get(), s::git_discard_title, "Discard Changes?"),
        GetIdeFormat(runtime.get(), StringVariant::Format(s::git_discard_body_fmt, target_label),
                     "Discard all uncommitted changes in \"" + target_label + "\"? This cannot be undone."),
        GetIdeString(runtime.get(), s::git_discard_changes, "Discard Changes"),
        GetIdeString(runtime.get(), s::common_cancel, "Cancel"),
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
  std::vector<GitTreeLeaf> conflict_leaves;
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
    if (ch.conflicted) {
      conflict_leaves.push_back(std::move(leaf));
      continue;
    }
    if (ch.staged) {
      staged_leaves.push_back(leaf);
    }
    if (ch.unstaged || ch.untracked) {
      all_unstaged_paths.push_back(ch.path);
      unstaged_leaves.push_back(std::move(leaf));
    }
  }

  const bool is_tree = tree_view;
  const auto collapsed_set = static_cast<std::set<std::string, std::less<>>>(collapsed_dirs);
  const std::string active_selected_key = selected_key;
  const std::size_t conflict_count = conflict_leaves.size();
  const std::size_t staged_count = staged_leaves.size();
  const std::size_t unstaged_count = unstaged_leaves.size();
  const bool is_amend = amend_mode;

  auto resolve_conflict_path = [runtime, tasks, work_uri = summary.work_directory_uri](
                                   const std::string& rel_path, GitConflictResolution resolution) {
    tasks.Launch([runtime, work_uri, rel_path, resolution]() -> Task<void> {
      std::string file_uri = work_uri;
      if (!file_uri.empty() && file_uri.back() != '/') {
        file_uri.push_back('/');
      }
      file_uri += rel_path;
      if (resolution == GitConflictResolution::Worktree) {
        if (auto doc = runtime->Documents()->Find(file_uri); doc && doc->IsDirty()) {
          (void)co_await runtime->SaveDocumentAsync(file_uri, SaveDocumentOptions{
              .is_auto_save = false,
              .run_save_actions = false,
              .refresh_git = false,
          });
        }
      }
      auto res = co_await runtime->Git()->ResolveConflictAsync(rel_path, resolution);
      if (!res.Succeeded()) {
        runtime->Workbench()->SetStatusMessage(
            StringVariant::Format(s::msg_git_conflict_resolve_failed_fmt, res.Error().message), true);
        co_return;
      }
      if (resolution != GitConflictResolution::Worktree && runtime->Documents()->Find(file_uri)) {
        (void)co_await runtime->Documents()->ReloadFromDiskAsync(file_uri, true);
      }
      runtime->Workbench()->SetStatusMessage(
          StringVariant::Format(s::msg_git_conflict_resolved_fmt, rel_path), false);
    });
  };

  auto build_change_children = [&](const std::vector<GitTreeLeaf>& leaves,
      bool staged) -> std::vector<std::shared_ptr<GitScmItem>> {
    std::vector<std::shared_ptr<GitScmItem>> out;
    if (leaves.empty()) {
      return out;
    }
    const std::string key_prefix = staged ? "staged:" : "chg:";

    auto make_file_item = [&](const GitTreeLeaf& f, bool flat) {
      auto item = std::make_shared<GitScmItem>();
      item->kind = GitScmItemKind::ChangeFile;
      item->key = "file:" + key_prefix + f.rel_path;
      item->label = f.file_name.empty() ? f.rel_path : f.file_name;
      item->rel_path = f.rel_path;
      item->status_letter = f.status_letter;
      item->status_color = f.status_color;
      item->staged = staged;
      item->is_flat_view = flat;
      return item;
    };

    if (!is_tree) {
      out.reserve(leaves.size());
      for (const auto& f : leaves) {
        out.push_back(make_file_item(f, true));
      }
      return out;
    }

    auto root = BuildCompactedTree(leaves);
    auto convert = [&](auto& self, const GitTreeNode& node) -> std::vector<std::shared_ptr<GitScmItem>> {
      std::vector<std::shared_ptr<GitScmItem>> children;
      children.reserve(node.subdirs.size() + node.files.size());
      for (const auto& [_, sub] : node.subdirs) {
        auto dir_item = std::make_shared<GitScmItem>();
        dir_item->kind = GitScmItemKind::Folder;
        dir_item->key = "dir:" + key_prefix + sub->full_dir_path;
        dir_item->label = sub->segment.empty() ? sub->full_dir_path : sub->segment;
        dir_item->rel_path = sub->full_dir_path;
        dir_item->staged = staged;
        dir_item->count = sub->TotalFileCount();
        sub->CollectPaths(dir_item->batch_paths);
        dir_item->children = self(self, *sub);
        children.push_back(std::move(dir_item));
      }
      for (const auto& f : node.files) {
        children.push_back(make_file_item(f, false));
      }
      return children;
    };
    return convert(convert, *root);
  };

  auto open_commit_delta = [runtime, tasks](const std::string& cid, const std::string& short_id,
      const std::string& path) {
    tasks.Launch([runtime, cid, short_id, path]() -> Task<void> {
      auto before = co_await runtime->Git()->ReadCommitFileTextAsync(cid + "~1", path);
      auto after = co_await runtime->Git()->ReadCommitFileTextAsync(cid, path);
      const std::size_t slash = path.rfind('/');
      const std::string fname = slash == std::string::npos ? path : path.substr(slash + 1);
      runtime->OpenDiffView(DiffSessionRequest{
          .uri = "diff://commit/" + short_id + "/" + path,
          .title = fname + " (" + short_id + ")",
          .language_id = runtime->Documents()->DetectLanguageForPath(path),
          .original_text = before.Succeeded() ? before.Value() : std::string{},
          .modified_text = after.Succeeded() ? after.Value() : std::string{},
          .modified_read_only = true,
      });
    });
  };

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
          .Placeholder(UseIdeString(s::git_new_branch_placeholder, "New branch name..."))
          .OnChanged([new_branch_name](const TextEditingValue& v) { new_branch_name = v; })
          .OnSubmitted(do_create_branch)
          .With(create_branch_focus, Grow()),
      check_icon ? View(IconButton(*check_icon, UseIdeString(s::common_create, "Create")).OnClick(do_create_branch))
                 : View(Button(UseIdeString(s::common_create, "Create")).OnClick(do_create_branch)),
      close_icon ? View(IconButton(*close_icon, UseIdeString(s::common_cancel, "Cancel")).OnClick([creating_branch, new_branch_name] {
                     creating_branch = false;
                     new_branch_name = TextEditingValue{};
                   }))
                 : View{},
    }.With(
        Padding(EdgeInsets::Symmetric(8.0F, 4.0F)),
        Spacing(4.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg}
    ).On<ViewEvents::KeyIntercept>([creating_branch, new_branch_name](const KeyEvent& ev) {
      if (ev.type == KeyEventType::Down && ev.key == Key::Escape) {
        creating_branch = false;
        new_branch_name = TextEditingValue{};
        return true;
      }
      return false;
    });
  }

  View filter_bar;
  if (static_cast<bool>(filter_open)) {
    filter_bar = Row {
      TextField(filter_query)
          .Placeholder(UseIdeString(s::git_filter_placeholder, "Filter changed files..."))
          .OnChanged([filter_query](const TextEditingValue& v) { filter_query = v; })
          .With(filter_focus, Grow()),
      close_icon ? View(IconButton(*close_icon, UseIdeString(s::explorer_close_filter, "Close Filter")).OnClick([filter_open, filter_query] {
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

  // Assemble unified SCM TreeView roots: Merge Conflicts (when non-empty), Staged Changes, Changes, and Commits.
  std::vector<std::shared_ptr<GitScmItem>> scm_roots;
  if (conflict_count > 0) {
    auto sec = std::make_shared<GitScmItem>();
    sec->kind = GitScmItemKind::Section;
    sec->key = "sec:conflicts";
    sec->label = UseIdeString(s::git_merge_conflicts, "Merge Conflicts");
    sec->count = conflict_count;
    sec->children.reserve(conflict_leaves.size());
    for (const auto& leaf : conflict_leaves) {
      auto item = std::make_shared<GitScmItem>();
      item->kind = GitScmItemKind::ConflictFile;
      item->key = "conflict:" + leaf.rel_path;
      item->label = leaf.file_name.empty() ? leaf.rel_path : leaf.file_name;
      item->rel_path = leaf.rel_path;
      item->status_letter = "C";
      item->status_color = pal.git_warning;
      sec->children.push_back(std::move(item));
    }
    scm_roots.push_back(std::move(sec));
  }
  if (staged_count > 0) {
    auto sec = std::make_shared<GitScmItem>();
    sec->kind = GitScmItemKind::Section;
    sec->key = "sec:staged";
    sec->label = UseIdeString(s::git_staged_changes, "Staged Changes");
    sec->staged = true;
    sec->count = staged_count;
    sec->children = build_change_children(staged_leaves, true);
    scm_roots.push_back(std::move(sec));
  }
  {
    auto sec = std::make_shared<GitScmItem>();
    sec->kind = GitScmItemKind::Section;
    sec->key = "sec:changes";
    sec->label = UseIdeString(s::git_changes, "Changes");
    sec->staged = false;
    sec->count = unstaged_count;
    sec->batch_paths = all_unstaged_paths;
    sec->children = build_change_children(unstaged_leaves, false);
    if (sec->children.empty() && staged_count == 0 && conflict_count == 0) {
      auto hint = std::make_shared<GitScmItem>();
      hint->kind = GitScmItemKind::EmptyHint;
      hint->key = "hint:changes";
      hint->label = (!filter_lower.empty() && !summary.changes.empty())
                        ? UseIdeString(s::git_no_filter_matches, "No changed files match the current filter.")
                        : UseIdeString(s::git_clean_working_tree, "Working tree is clean.");
      sec->children.push_back(std::move(hint));
    }
    scm_roots.push_back(std::move(sec));
  }
  {
    const auto commit_list = static_cast<std::vector<GitCommitEntry>>(commits);
    const std::string exp_cid = expanded_commit_id;
    const auto exp_files = static_cast<std::vector<GitCommitFileDelta>>(expanded_commit_files);
    auto sec = std::make_shared<GitScmItem>();
    sec->kind = GitScmItemKind::Section;
    sec->key = "sec:commits";
    sec->label = UseIdeString(s::git_commits, "Commits");
    sec->count = commit_list.size();
    for (const auto& c : commit_list) {
      auto c_item = std::make_shared<GitScmItem>();
      c_item->kind = GitScmItemKind::Commit;
      c_item->key = "commit:" + c.id;
      c_item->label = c.subject.empty() ? c.short_id : c.subject;
      c_item->secondary = c.short_id;
      c_item->tooltip = c.short_id + " · " + c.author_name + "\n" + c.subject;
      c_item->commit_id = c.id;
      c_item->commit_short_id = c.short_id;
      if (c.id == exp_cid && !exp_files.empty()) {
        if (is_tree) {
          std::vector<GitTreeLeaf> leaves;
          leaves.reserve(exp_files.size());
          for (const auto& d : exp_files) {
            const std::size_t slash = d.path.rfind('/');
            leaves.push_back(GitTreeLeaf{
                .rel_path = d.path,
                .file_name = slash == std::string::npos ? d.path : d.path.substr(slash + 1),
                .status_letter = d.status_letter,
                .status_color = CommitDeltaColor(d.status_letter, pal),
            });
          }
          auto ctree = BuildCompactedTree(leaves);
          auto convert_commit = [&](auto& self, const GitTreeNode& node) -> std::vector<std::shared_ptr<GitScmItem>> {
            std::vector<std::shared_ptr<GitScmItem>> ch;
            for (const auto& [_, sub] : node.subdirs) {
              auto dir_item = std::make_shared<GitScmItem>();
              dir_item->kind = GitScmItemKind::CommitFolder;
              dir_item->key = "cdir:" + c.id + ":" + sub->full_dir_path;
              dir_item->label = sub->segment.empty() ? sub->full_dir_path : sub->segment;
              dir_item->rel_path = sub->full_dir_path;
              dir_item->commit_id = c.id;
              dir_item->count = sub->TotalFileCount();
              dir_item->children = self(self, *sub);
              ch.push_back(std::move(dir_item));
            }
            for (const auto& f : node.files) {
              auto cf = std::make_shared<GitScmItem>();
              cf->kind = GitScmItemKind::CommitFile;
              cf->key = "cfile:" + c.id + ":" + f.rel_path;
              cf->label = f.file_name.empty() ? f.rel_path : f.file_name;
              cf->rel_path = f.rel_path;
              cf->commit_id = c.id;
              cf->commit_short_id = c.short_id;
              cf->status_letter = f.status_letter;
              cf->status_color = f.status_color;
              ch.push_back(std::move(cf));
            }
            return ch;
          };
          c_item->children = convert_commit(convert_commit, *ctree);
        } else {
          for (const auto& delta : exp_files) {
            const std::size_t slash = delta.path.rfind('/');
            auto cf = std::make_shared<GitScmItem>();
            cf->kind = GitScmItemKind::CommitFile;
            cf->key = "cfile:" + c.id + ":" + delta.path;
            cf->label = slash == std::string::npos ? delta.path : delta.path.substr(slash + 1);
            cf->secondary = slash == std::string::npos ? std::string{} : delta.path.substr(0, slash);
            cf->rel_path = delta.path;
            cf->commit_id = c.id;
            cf->commit_short_id = c.short_id;
            cf->status_letter = delta.status_letter;
            cf->status_color = CommitDeltaColor(delta.status_letter, pal);
            c_item->children.push_back(std::move(cf));
          }
        }
      }
      sec->children.push_back(std::move(c_item));
    }
    scm_roots.push_back(std::move(sec));
  }

  std::string commit_btn_label =
      is_amend ? UseIdeString(s::git_amend_commit, "Amend Commit") : UseIdeString(s::git_commit, "Commit");
  if (!is_amend) {
    if (staged_count > 0) {
      commit_btn_label = UseIdeString(s::git_commit, "Commit") + " (" + std::to_string(staged_count) + ")";
    } else if (unstaged_count > 0) {
      commit_btn_label = UseIdeString(s::git_stage_all_commit, "Stage All & Commit");
    }
  }

  const std::string switch_branch_tip = UseIdeString(s::git_switch_branch, "Switch Branch");
  const std::string create_branch_label = UseIdeString(s::git_create_branch, "Create New Branch...");
  const std::string refresh_git_tip = UseIdeString(s::git_refresh_tooltip, "Refresh Git Status");
  const std::string scanning_git_tip = UseIdeString(s::status_scanning_git_tooltip, "Scanning Git status...");
  const std::string more_git_label = UseIdeString(s::git_more_actions, "More Git Actions");
  const std::string fetch_tip = UseIdeString(s::git_fetch, "Fetch");
  const std::string pull_tip =
      summary.behind > 0 ? (UseIdeString(s::git_pull, "Pull") + " (↓" + std::to_string(summary.behind) + ")")
                         : UseIdeString(s::git_pull, "Pull");
  const bool has_upstream = !summary.upstream_name.empty();
  const std::string push_tip =
      !has_upstream
          ? UseIdeString(s::git_publish_branch, "Publish Branch")
          : (summary.ahead > 0 ? (UseIdeString(s::git_push, "Push") + " (↑" + std::to_string(summary.ahead) + ")")
                               : UseIdeString(s::git_push, "Push"));
  const std::string cancel_transfer_tip = UseIdeString(s::git_cancel_transfer, "Cancel Transfer");

  const auto fetch_icon = ResolveIdeIcon("download", 13.0F);
  const auto pull_icon = ResolveIdeIcon("arrow_down", 13.0F);
  const auto push_icon = ResolveIdeIcon(has_upstream ? "arrow_up" : "cloud_upload", 13.0F);

  View operation_banner;
  if (summary.active_operation != GitOperationKind::None) {
    operation_banner = Column {
      GitOperationBanner(
          summary,
          [runtime, tasks, commits_open, load_commits] {
            tasks.Launch([runtime, commits_open, load_commits]() -> Task<void> {
              auto res = co_await runtime->Git()->ContinueOperationAsync();
              if (!res.Succeeded()) {
                runtime->Workbench()->SetStatusMessage(
                    StringVariant::Format(s::msg_git_op_continue_failed_fmt, res.Error().message),
                    true);
                co_return;
              }
              co_await detail::RuntimeInternal::ReloadCleanOpenDocumentsAsync(*runtime);
              if (res->has_conflicts) {
                runtime->Workbench()->SetStatusMessage(
                    StringVariant::Format(s::msg_git_op_continue_conflicts_fmt,
                                          res->summary.conflict_count),
                    true);
              } else {
                runtime->Workbench()->SetStatusMessage(s::msg_git_op_continued, false);
                if (static_cast<bool>(commits_open)) {
                  load_commits();
                }
              }
            });
          },
          [runtime, tasks, commits_open, load_commits] {
            tasks.Launch([runtime, commits_open, load_commits]() -> Task<void> {
              auto res = co_await runtime->Git()->SkipOperationAsync();
              if (!res.Succeeded()) {
                runtime->Workbench()->SetStatusMessage(
                    StringVariant::Format(s::msg_git_op_skip_failed_fmt, res.Error().message),
                    true);
                co_return;
              }
              co_await detail::RuntimeInternal::ReloadCleanOpenDocumentsAsync(*runtime);
              if (res->has_conflicts) {
                runtime->Workbench()->SetStatusMessage(
                    StringVariant::Format(s::msg_git_op_continue_conflicts_fmt,
                                          res->summary.conflict_count),
                    true);
              } else {
                runtime->Workbench()->SetStatusMessage(s::msg_git_op_skipped, false);
                if (static_cast<bool>(commits_open)) {
                  load_commits();
                }
              }
            });
          },
          [runtime, tasks, dialog] {
            dialog.Show(
                GetIdeString(runtime.get(), s::git_op_abort_title, "Abort Git Operation?"),
                GetIdeString(runtime.get(), s::git_op_abort_body,
                             "This will discard in-progress merge or rebase resolutions and "
                             "restore the branch to its previous state."),
                GetIdeString(runtime.get(), s::git_op_abort, "Abort"),
                GetIdeString(runtime.get(), s::common_cancel, "Cancel"),
                [runtime, tasks] {
                  tasks.Launch([runtime]() -> Task<void> {
                    auto res = co_await runtime->Git()->AbortOperationAsync();
                    if (!res.Succeeded()) {
                      runtime->Workbench()->SetStatusMessage(
                          StringVariant::Format(s::msg_git_op_abort_failed_fmt,
                                                res.Error().message),
                          true);
                      co_return;
                    }
                    co_await detail::RuntimeInternal::ReloadCleanOpenDocumentsAsync(*runtime);
                    runtime->Workbench()->SetStatusMessage(s::msg_git_op_aborted, false);
                  });
                },
                [] {}
            );
          }
      ),
    }.With(Padding(EdgeInsets{.top = 6.0F, .right = 8.0F, .bottom = 2.0F, .left = 8.0F}),
           CrossAlign(CrossAxisAlignment::Stretch));
  }

  return Column {
    // Interactive Branch Switcher & Remote Sync / View-Mode / Stash / Refresh Toolbar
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
          Tooltip(switch_branch_tip)
      ).OnClick([runtime, tasks, popup, branch_anchor, creating_branch, commits_open, load_commits, create_branch_label] {
        tasks.Launch([runtime, popup, branch_anchor, creating_branch, commits_open, load_commits, create_branch_label]() -> Task<void> {
          auto res = co_await runtime->Git()->ListBranchesAsync();
          std::vector<GitBranchInfo> branches;
          if (res.Succeeded()) {
            branches = std::move(res.Value());
          }
          ShowGitBranchPickerPopup(
              popup,
              branch_anchor,
              runtime,
              std::move(branches),
              AnchorPlacement{AnchorSide::Below, AnchorAlignment::Start},
              PickerFooterAction{
                  .icon_id = "plus",
                  .label = create_branch_label,
                  .on_click = [creating_branch] { creating_branch = true; },
              },
              [commits_open, load_commits](const std::string&) {
                if (static_cast<bool>(commits_open)) {
                  load_commits();
                }
              }
          );
        });
      }),
      Spacer().With(Grow()),
      transfer.active && close_icon
          ? View(IconButton(*close_icon, cancel_transfer_tip)
                     .With(Tooltip(cancel_transfer_tip))
                     .OnClick([runtime] {
                       if (runtime->Git()->CancelActiveTransfer()) {
                         runtime->Workbench()->SetStatusMessage(s::msg_git_transfer_cancelled, false);
                       }
                     })
                     .Key("git-cancel-transfer"))
          : View{},
      !transfer.active && summary.has_remote && fetch_icon
          ? View(IconButton(*fetch_icon, fetch_tip)
                     .With(Enabled(!is_busy), Tooltip(fetch_tip))
                     .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.git.fetch"); })
                     .Key("git-toolbar-fetch"))
          : View{},
      !transfer.active && summary.has_remote && has_upstream && pull_icon
          ? View(IconButton(*pull_icon, pull_tip)
                     .With(Enabled(!is_busy), Tooltip(pull_tip))
                     .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.git.pull"); })
                     .Key("git-toolbar-pull"))
          : View{},
      !transfer.active && summary.has_remote && !summary.detached && push_icon
          ? View(IconButton(*push_icon, push_tip)
                     .With(Enabled(!is_busy), Tooltip(push_tip))
                     .OnClick([runtime, has_upstream] {
                       (void)runtime->Commands()->Execute(has_upstream ? "ide.git.push" : "ide.git.publishBranch");
                     })
                     .Key("git-toolbar-push"))
          : View{},
      // Tree View vs List View toggle
      IdeIconToggle(
          is_tree ? "tree_view" : "list_view",
          is_tree,
          is_tree ? UseIdeString(s::git_view_list, "List View") : UseIdeString(s::git_view_tree, "Tree View"),
          [tree_view] { tree_view = !static_cast<bool>(tree_view); },
          13.5F
      ).Key("git-toggle-tree"),
      IdeIconToggle(
          "filter",
          static_cast<bool>(filter_open),
          UseIdeString(s::git_filter_placeholder, "Filter changed files..."),
          [filter_open, filter_query] {
            const bool next = !static_cast<bool>(filter_open);
            filter_open = next;
            if (!next) filter_query = TextEditingValue{};
          },
          13.5F
      ),
      refresh_icon ? View(IconButton(*refresh_icon, refresh_git_tip)
                              .With(Enabled(!is_busy),
                                    Tooltip(is_busy ? scanning_git_tip : refresh_git_tip))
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
          ? View(IconButton(*more_icon, more_git_label)
                     .With(more_anchor, Tooltip(more_git_label))
                     .OnClick([runtime, tasks, menu, more_anchor, creating_branch, tree_view, collapsed_dirs,
                               has_remote = summary.has_remote, has_upstream, detached = summary.detached] {
                       namespace s = ::huxerui_ide::strings;
                       std::vector<MenuEntry> entries;
                       if (has_remote) {
                         entries.push_back(MakeIdeMenuItem("download", GetIdeString(runtime.get(), s::git_fetch, "Fetch"),
                                                           [runtime] { (void)runtime->Commands()->Execute("ide.git.fetch"); }));
                         if (has_upstream) {
                           entries.push_back(MakeIdeMenuItem("arrow_down", GetIdeString(runtime.get(), s::git_pull, "Pull"),
                                                             [runtime] { (void)runtime->Commands()->Execute("ide.git.pull"); }));
                           entries.push_back(MakeIdeMenuItem("git_merge", GetIdeString(runtime.get(), s::git_pull_rebase, "Pull (Rebase)"),
                                                             [runtime] { (void)runtime->Commands()->Execute("ide.git.pullRebase"); }));
                           entries.push_back(MakeIdeMenuItem("arrow_up", GetIdeString(runtime.get(), s::git_push, "Push"),
                                                             [runtime] { (void)runtime->Commands()->Execute("ide.git.push"); }));
                         } else if (!detached) {
                           entries.push_back(MakeIdeMenuItem("cloud_upload", GetIdeString(runtime.get(), s::git_publish_branch, "Publish Branch"),
                                                             [runtime] { (void)runtime->Commands()->Execute("ide.git.publishBranch"); }));
                         }
                         entries.push_back(MenuSection{});
                       }
                       entries.push_back(MakeIdeMenuItem("plus", GetIdeString(runtime.get(), s::git_create_branch, "Create New Branch..."), [creating_branch] {
                         creating_branch = true;
                       }));
                       entries.push_back(MenuSection{});
                       entries.push_back(MakeIdeMenuItem("stash_save", GetIdeString(runtime.get(), s::git_stash_changes, "Stash Changes"), [runtime, tasks] {
                         tasks.Launch([runtime]() -> Task<void> {
                           auto res = co_await runtime->Git()->SaveStashAsync("WIP", false);
                           if (res.Succeeded()) {
                             runtime->Workbench()->SetStatusMessage("Stashed working changes", false);
                           } else {
                             runtime->Workbench()->SetStatusMessage("Stash failed: " + res.Error().message, true);
                           }
                         });
                       }));
                       entries.push_back(MakeIdeMenuItem("stash_save", GetIdeString(runtime.get(), s::git_stash_untracked, "Stash (Include Untracked)"), [runtime, tasks] {
                         tasks.Launch([runtime]() -> Task<void> {
                           auto res = co_await runtime->Git()->SaveStashAsync("WIP (untracked)", true);
                           if (res.Succeeded()) {
                             runtime->Workbench()->SetStatusMessage("Stashed changes + untracked files", false);
                           } else {
                             runtime->Workbench()->SetStatusMessage("Stash failed: " + res.Error().message, true);
                           }
                         });
                       }));
                       entries.push_back(MakeIdeMenuItem("stash_pop", GetIdeString(runtime.get(), s::git_pop_stash, "Pop Latest Stash"), [runtime, tasks] {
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
                       entries.push_back(MakeIdeMenuItem("plus", GetIdeString(runtime.get(), s::git_stage_all, "Stage All Changes"), [runtime, tasks] {
                         tasks.Launch([runtime]() -> Task<void> {
                           (void)co_await runtime->Git()->StageAllAsync();
                         });
                       }));
                       entries.push_back(MakeIdeMenuItem("minus", GetIdeString(runtime.get(), s::git_unstage_all, "Unstage All Changes"), [runtime, tasks] {
                         tasks.Launch([runtime]() -> Task<void> {
                           (void)co_await runtime->Git()->UnstageAllAsync();
                         });
                       }));
                       if (static_cast<bool>(tree_view)) {
                         entries.push_back(MenuSection{});
                         entries.push_back(MakeIdeMenuItem("expand_all", GetIdeString(runtime.get(), s::git_expand_all, "Expand All Folders"), [collapsed_dirs] {
                           collapsed_dirs = {};
                         }));
                       }
                       menu.Show(more_anchor, std::move(entries),
                                 MenuOptions{.placement = AnchorPlacement{AnchorSide::Below, AnchorAlignment::End}});
                     }))
          : View{},
    }.With(
        Frame{.height = 30.0F},
        Padding(EdgeInsets{.top = 0.0F, .right = 8.0F, .bottom = 0.0F, .left = 8.0F}),
        Spacing(2.0F),
        CrossAlign(CrossAxisAlignment::Center)
    ),
    // Fixed 2dp track slot prevents layout jitter when indeterminate scan progress appears/disappears.
    (is_busy || transfer.active) ? View(ProgressBar().With(Frame{.height = 2.0F}).Key("git-scan-progress"))
                                 : View(Column {}.With(Frame{.height = 2.0F})),
    std::move(create_branch_bar),
    std::move(filter_bar),
    std::move(operation_banner),
    // Commit Composer
    Column {
      TextField(commit_message)
          .LineLimits(TextFieldLineLimits::MultiLine(2, 5))
          .Placeholder(UseIdeString(s::git_commit_placeholder, "Message (Cmd/Ctrl+Enter to commit)"))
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
    // Unified virtualized SDK TreeView for Merge Conflicts, Staged Changes, Changes, and Commits.
    TreeView<std::shared_ptr<GitScmItem>>(
        std::move(scm_roots),
        [runtime, tasks, pal, work_uri = summary.work_directory_uri, collapsed_set, open_diff_for_path,
         open_file_for_path, confirm_discard_paths, resolve_conflict_path](const std::shared_ptr<GitScmItem>& item) -> View {
          switch (item->kind) {
            case GitScmItemKind::Section: {
              const bool is_conflicts = (item->key == "sec:conflicts");
              const bool is_staged = (item->key == "sec:staged");
              const bool is_changes = (item->key == "sec:changes");
              std::function<void()> stage_act;
              std::function<void()> discard_act;
              if (is_staged && item->count > 0) {
                stage_act = [runtime, tasks] {
                  tasks.Launch([runtime]() -> Task<void> {
                    auto res = co_await runtime->Git()->UnstageAllAsync();
                    if (!res.Succeeded()) {
                      runtime->Workbench()->SetStatusMessage(res.Error().message, true);
                    }
                  });
                };
              } else if (is_changes && item->count > 0) {
                stage_act = [runtime, tasks] {
                  tasks.Launch([runtime]() -> Task<void> {
                    auto res = co_await runtime->Git()->StageAllAsync();
                    if (!res.Succeeded()) {
                      runtime->Workbench()->SetStatusMessage(res.Error().message, true);
                    }
                  });
                };
                const auto paths = item->batch_paths;
                const std::string all_unstaged_lbl =
                    GetIdeString(runtime.get(), s::git_discard_all_unstaged_label, "all unstaged changes");
                discard_act = [confirm_discard_paths, paths, all_unstaged_lbl] {
                  confirm_discard_paths(paths, all_unstaged_lbl);
                };
              }
              return GitSectionRow(item->label, item->count, is_conflicts || is_staged || is_changes || item->count > 0,
                                   is_staged, std::move(stage_act), std::move(discard_act),
                                   is_conflicts ? std::optional<Color>(pal.git_warning) : std::nullopt)
                  .Key(item->key);
            }
            case GitScmItemKind::ConflictFile: {
              const std::string rel = item->rel_path;
              return GitConflictRow(
                         runtime,
                         work_uri,
                         rel,
                         [open_file_for_path, rel] { open_file_for_path(rel); },
                         [resolve_conflict_path, rel] { resolve_conflict_path(rel, GitConflictResolution::Ours); },
                         [resolve_conflict_path, rel] { resolve_conflict_path(rel, GitConflictResolution::Theirs); },
                         [resolve_conflict_path, rel] { resolve_conflict_path(rel, GitConflictResolution::Worktree); }
                     )
                  .Key(item->key);
            }
            case GitScmItemKind::Folder: {
              const bool expanded = !collapsed_set.contains(item->key);
              const bool staged = item->staged;
              const auto paths = item->batch_paths;
              const std::string full_dir = item->rel_path;
              return GitFolderRow(
                         item->label,
                         full_dir,
                         item->count,
                         expanded,
                         staged,
                         [runtime, tasks, staged, paths] {
                           tasks.Launch([runtime, staged, list = paths]() mutable -> Task<void> {
                             auto res = staged ? co_await runtime->Git()->UnstageFilesAsync(std::move(list))
                                               : co_await runtime->Git()->StageFilesAsync(std::move(list));
                             if (!res.Succeeded()) {
                               runtime->Workbench()->SetStatusMessage(res.Error().message, true);
                             }
                           });
                         },
                         staged ? std::function<void()>{}
                                : std::function<void()>([confirm_discard_paths, paths, full_dir] {
                                    confirm_discard_paths(paths, full_dir);
                                  })
                     )
                  .Key(item->key);
            }
            case GitScmItemKind::CommitFolder: {
              const bool expanded = !collapsed_set.contains(item->key);
              return GitFolderRow(item->label, item->rel_path, item->count, expanded, true, {}, {}).Key(item->key);
            }
            case GitScmItemKind::ChangeFile: {
              const std::string rel = item->rel_path;
              const bool staged = item->staged;
              return GitChangeRow(
                         runtime,
                         work_uri,
                         rel,
                         item->status_letter,
                         item->status_color,
                         staged,
                         item->is_flat_view,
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
                                    confirm_discard_paths({rel}, rel);
                                  })
                     )
                  .Key(item->key);
            }
            case GitScmItemKind::Commit:
              return GitCommitItemRow(runtime, item->commit_id, item->label, item->secondary, item->tooltip)
                  .Key(item->key);
            case GitScmItemKind::CommitFile:
              return GitCommitFileRow(runtime, item->label, item->secondary, item->rel_path,
                                      item->status_letter, item->status_color)
                  .Key(item->key);
            case GitScmItemKind::EmptyHint:
              return Row {
                Text(item->label)
                    .Style(TextStyle{.font = Font::System(11.5F), .foreground = pal.muted_text})
                    .LineLimit(1),
              }.With(CrossAlign(CrossAxisAlignment::Center)).Key(item->key);
          }
          return View{};
        },
        [conflicts_open, staged_open, changes_open, commits_open, collapsed_set,
         exp_cid = static_cast<std::string>(expanded_commit_id),
         active_selected_key](const std::shared_ptr<GitScmItem>& item) {
          bool expandable = false;
          bool expanded = false;
          bool enabled = (item->kind != GitScmItemKind::EmptyHint);
          if (item->kind == GitScmItemKind::Section) {
            if (item->key == "sec:commits") {
              expandable = true;
              expanded = static_cast<bool>(commits_open);
            } else if (item->key == "sec:conflicts") {
              expandable = !item->children.empty();
              expanded = expandable && static_cast<bool>(conflicts_open);
            } else {
              expandable = !item->children.empty();
              expanded = expandable && (item->key == "sec:staged" ? static_cast<bool>(staged_open)
                                                                  : static_cast<bool>(changes_open));
            }
          } else if (item->kind == GitScmItemKind::Folder || item->kind == GitScmItemKind::CommitFolder) {
            expandable = !item->children.empty();
            expanded = expandable && !collapsed_set.contains(item->key);
          } else if (item->kind == GitScmItemKind::Commit) {
            expandable = true;
            expanded = (item->commit_id == exp_cid);
          }
          return TreeItemInfo{
              .label = item->label,
              .enabled = enabled,
              .expandable = expandable,
              .expanded = expanded,
              .selected = enabled && (active_selected_key == item->key),
          };
        }
    )
        .Children([](const std::shared_ptr<GitScmItem>& item) { return item->children; })
        .OnExpandedChanged([runtime, tasks, conflicts_open, staged_open, changes_open, commits_open, collapsed_dirs,
                            load_commits, expanded_commit_id, expanded_commit_files](
                               const std::shared_ptr<GitScmItem>& item, bool expanded) {
          if (!item) {
            return;
          }
          if (item->kind == GitScmItemKind::Section) {
            if (item->key == "sec:conflicts") {
              conflicts_open = expanded;
            } else if (item->key == "sec:staged") {
              staged_open = expanded;
            } else if (item->key == "sec:changes") {
              changes_open = expanded;
            } else if (item->key == "sec:commits") {
              commits_open = expanded;
              if (expanded) {
                load_commits();
              }
            }
          } else if (item->kind == GitScmItemKind::Folder || item->kind == GitScmItemKind::CommitFolder) {
            auto next = static_cast<std::set<std::string, std::less<>>>(collapsed_dirs);
            if (expanded) {
              next.erase(item->key);
            } else {
              next.insert(item->key);
            }
            collapsed_dirs = std::move(next);
          } else if (item->kind == GitScmItemKind::Commit) {
            if (!expanded) {
              expanded_commit_id = std::string{};
              expanded_commit_files = {};
            } else {
              const std::string cid = item->commit_id;
              expanded_commit_id = cid;
              expanded_commit_files = {};
              tasks.Launch([runtime, expanded_commit_files, cid]() -> Task<void> {
                auto res = co_await runtime->Git()->CommitFilesAsync(cid);
                if (res.Succeeded()) {
                  expanded_commit_files = std::move(res).Value();
                }
              });
            }
          }
        })
        .OnSelectionChanged([selected_key, open_diff_for_path, open_file_for_path, open_commit_delta](
            const std::shared_ptr<GitScmItem>& item, bool selected) {
          if (!item || !selected) {
            return;
          }
          selected_key = item->key;
          if (item->kind == GitScmItemKind::ConflictFile) {
            open_file_for_path(item->rel_path);
          } else if (item->kind == GitScmItemKind::ChangeFile) {
            open_diff_for_path(item->rel_path);
          } else if (item->kind == GitScmItemKind::CommitFile) {
            open_commit_delta(item->commit_id, item->commit_short_id, item->rel_path);
          }
        })
        .OnActivated([open_diff_for_path, open_file_for_path, open_commit_delta](const std::shared_ptr<GitScmItem>& item) {
          if (!item) {
            return;
          }
          if (item->kind == GitScmItemKind::ConflictFile) {
            open_file_for_path(item->rel_path);
          } else if (item->kind == GitScmItemKind::ChangeFile) {
            open_diff_for_path(item->rel_path);
          } else if (item->kind == GitScmItemKind::CommitFile) {
            open_commit_delta(item->commit_id, item->commit_short_id, item->rel_path);
          }
        })
        .ShowFocusIndicator(false)
        .ShowIndentGuides(is_tree)
        .ExpandOnSingleClick(true)
        .ItemExtent(25.0F)
        .Label(UseIdeString(s::panel_git, "Source Control"))
        .With(Grow()),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
}

} // namespace huxerui::ide::ui
