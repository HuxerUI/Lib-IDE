#include "ui/internal_ui.h"

#include "core/runtime_internal.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include <huxerui/huxerui.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace huxerui::ide::ui {
namespace {

struct LifecycleGuardState final {
  bool close_prompt_active = false;
  bool bypass_window_close = false;
};

std::string RelativePathOrName(const std::shared_ptr<IdeRuntime>& runtime, const std::shared_ptr<DocumentModel>& doc) {
  if (!doc) {
    return {};
  }
  if (doc->is_untitled) {
    return {};
  }
  const WorkspaceSnapshot ws = runtime->Workspace()->Snapshot();
  if (!ws.active_folder_uri.empty() && doc->uri.starts_with(ws.active_folder_uri)) {
    std::string_view rel = std::string_view(doc->uri).substr(ws.active_folder_uri.size());
    while (!rel.empty() && rel.front() == '/') {
      rel.remove_prefix(1);
    }
    if (!rel.empty() && rel != doc->display_name) {
      return std::string(rel);
    }
  }
  const std::string disp = DisplayPathForUri(doc->uri);
  return disp == doc->display_name ? std::string{} : disp;
}

bool ValidateWorkspaceRelativePath(std::string_view raw, std::vector<std::string>& out_segments) {
  out_segments.clear();
  std::string trimmed(raw);
  while (!trimmed.empty() && (trimmed.front() == ' ' || trimmed.front() == '\t')) {
    trimmed.erase(trimmed.begin());
  }
  while (!trimmed.empty() && (trimmed.back() == ' ' || trimmed.back() == '\t')) {
    trimmed.pop_back();
  }
  if (trimmed.empty() || trimmed.front() == '/' || trimmed.front() == '\\' || trimmed.back() == '/' ||
      trimmed.back() == '\\') {
    return false;
  }
  if (trimmed.find(':') != std::string::npos) {
    return false;
  }
  std::size_t pos = 0;
  while (pos < trimmed.size()) {
    std::size_t sep = trimmed.find_first_of("/\\", pos);
    const std::string seg =
        (sep == std::string::npos) ? trimmed.substr(pos) : trimmed.substr(pos, sep - pos);
    if (seg.empty() || seg == "." || seg == "..") {
      return false;
    }
    out_segments.push_back(seg);
    if (sep == std::string::npos) {
      break;
    }
    pos = sep + 1;
  }
  return !out_segments.empty();
}

Task<IoResult<std::shared_ptr<VirtualFile>>> EnsureWorkspaceTargetFileAsync(const std::shared_ptr<IdeRuntime>& runtime,
    const std::vector<std::string>& segments) {
  const WorkspaceSnapshot ws = runtime->Workspace()->Snapshot();
  if (ws.active_folder_uri.empty() || segments.empty()) {
    co_return IoResult<std::shared_ptr<VirtualFile>>::Failure({IoErrorCode::Unsupported, "No active workspace"});
  }
  auto root_res = co_await runtime->Vfs()->ResolveAsync(ws.active_folder_uri);
  if (!root_res.Succeeded() || !root_res.Value()) {
    co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(root_res.Error());
  }
  std::shared_ptr<VirtualFile> dir = std::move(root_res).Value();
  for (std::size_t i = 0; i + 1 < segments.size(); ++i) {
    auto created = co_await dir->CreateChildDirectoryAsync(segments[i]);
    if (created.Succeeded() && created.Value()) {
      dir = std::move(created).Value();
      continue;
    }
    std::string child_uri = dir->Uri();
    if (!child_uri.empty() && child_uri.back() != '/') {
      child_uri.push_back('/');
    }
    child_uri += segments[i];
    auto existing = co_await runtime->Vfs()->ResolveAsync(child_uri);
    if (!existing.Succeeded() || !existing.Value()) {
      co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
          created.Succeeded() ? existing.Error() : created.Error());
    }
    dir = std::move(existing).Value();
  }

  const std::string& filename = segments.back();
  std::string file_uri = dir->Uri();
  if (!file_uri.empty() && file_uri.back() != '/') {
    file_uri.push_back('/');
  }
  file_uri += filename;
  if (auto existing_file = co_await runtime->Vfs()->ResolveAsync(file_uri);
      existing_file.Succeeded() && existing_file.Value()) {
    co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
        {IoErrorCode::AlreadyExists, "A file or folder with that path already exists"});
  }
  co_return co_await dir->CreateChildFileAsync(filename);
}

[[huxerui::composable]]
View DirtyCloseDialogBody(std::shared_ptr<IdeRuntime> runtime, std::vector<std::shared_ptr<DocumentModel>> dirty_docs,
    DialogContext ctx, std::function<void()> on_save, std::function<void()> on_dont_save,
    std::function<void()> on_cancel) {
  namespace s = ::huxerui_ide::strings;
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const float card_radius = is_m3 ? 16.0F : (is_flat ? 6.0F : 12.0F);
  const float btn_radius = is_m3 ? 14.0F : (is_flat ? 4.0F : 6.0F);

  const bool single = dirty_docs.size() == 1U;
  const std::string title =
      single ? UseIdeFormat(StringVariant::Format(s::dirty_close_single_title_fmt, dirty_docs.front()->display_name),
                            "Do you want to save the changes you made to " + dirty_docs.front()->display_name + "?")
             : UseIdeFormat(StringVariant::Format(s::dirty_close_multi_title_fmt, dirty_docs.size()),
                            "Do you want to save the changes to " + std::to_string(dirty_docs.size()) + " files?");
  const std::string body = UseIdeString(s::dirty_close_body, "Your changes will be lost if you don't save them.");
  const std::string dont_save_lbl = UseIdeString(s::dirty_close_dont_save, "Don't Save");
  const std::string cancel_lbl = UseIdeString(s::common_cancel, "Cancel");
  const std::string save_lbl =
      single ? UseIdeString(s::common_save, "Save") : UseIdeString(s::dirty_close_save_all, "Save All");
  const std::string untitled_lbl = UseIdeString(s::dirty_badge_untitled, "Untitled");
  const auto warn_icon = ResolveIdeIcon("warning", 18.0F);

  View file_list;
  if (!single) {
    std::vector<View> rows;
    rows.reserve(dirty_docs.size());
    for (std::size_t i = 0; i < dirty_docs.size(); ++i) {
      const auto& doc = dirty_docs[i];
      const auto icon = ResolveFileIcon(doc->display_name, false, false, 13.5F);
      const Color tint = ResolveFileIconTint(doc->display_name, false, pal, theme.colors);
      const std::string sub = RelativePathOrName(runtime, doc);
      rows.push_back(
          Row {
            icon ? View(Image(*icon).Tint(tint).With(Frame{.width = 13.5F, .height = 13.5F})) : View{},
            Text(doc->display_name)
                .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium),
                                 .foreground = theme.colors.on_surface})
                .LineLimit(1)
                .Overflow(TextOverflow::Ellipsis),
            doc->is_untitled
                ? View(Text(untitled_lbl)
                           .Style(TextStyle{.font = Font::System(10.0F).WithWeight(FontWeight::Medium),
                                            .foreground = pal.git_warning})
                           .With(Padding(EdgeInsets::Symmetric(5.0F, 1.0F)),
                                 Background{WithAlpha(pal.git_warning, 0.14F)},
                                 CornerRadius(4.0F)))
                : (!sub.empty()
                       ? View(Text(sub)
                                  .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})
                                  .LineLimit(1)
                                  .Overflow(TextOverflow::Ellipsis)
                                  .With(Grow()))
                       : View{}),
          }.With(
              Padding(EdgeInsets::Symmetric(8.0F, 5.0F)),
              Spacing(6.0F),
              CrossAlign(CrossAxisAlignment::Center)
          ).Key("dirty-doc-" + std::to_string(i))
      );
    }
    file_list = ScrollView(Column(std::move(rows)).With(Spacing(1.0F), CrossAlign(CrossAxisAlignment::Stretch)))
                    .With(
                        Frame{.max_height = 180.0F},
                        Padding(EdgeInsets::All(4.0F)),
                        Background{pal.sidebar_bg},
                        Border(pal.hairline, 1.0F),
                        CornerRadius(6.0F)
                    );
  }

  return Column {
    Row {
      warn_icon ? View(Row {
                      Image(*warn_icon).Tint(pal.git_warning).With(Frame{.width = 18.0F, .height = 18.0F}),
                  }.With(
                      Frame{.width = 32.0F, .height = 32.0F},
                      MainAlign(MainAxisAlignment::Center),
                      CrossAlign(CrossAxisAlignment::Center),
                      Background{WithAlpha(pal.git_warning, dark ? 0.18F : 0.12F)},
                      CornerRadius(8.0F)
                  ))
                : View{},
      Column {
        Text(title)
            .Style(TextStyle{.font = Font::System(14.0F).WithWeight(FontWeight::SemiBold),
                             .foreground = theme.colors.on_surface}),
        Text(body)
            .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant}),
      }.With(Spacing(4.0F), Grow()),
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Start)),
    std::move(file_list),
    Row {
      Button(dont_save_lbl)
          .With(
              Frame{.height = 30.0F},
              Background{WithAlpha(theme.colors.error, dark ? 0.14F : 0.08F)},
              Foreground(theme.colors.error),
              Border(WithAlpha(theme.colors.error, 0.30F), 1.0F),
              CornerRadius(btn_radius)
          )
          .OnClick([ctx, on_dont_save] {
            (void)ctx.Dismiss();
            if (on_dont_save) on_dont_save();
          }),
      Spacer().With(Grow()),
      Button(cancel_lbl)
          .With(Frame{.height = 30.0F}, CornerRadius(btn_radius))
          .OnClick([ctx, on_cancel] {
            (void)ctx.Dismiss();
            if (on_cancel) on_cancel();
          }),
      Button(save_lbl)
          .With(
              Frame{.height = 30.0F},
              Background{theme.colors.primary},
              Foreground(theme.colors.on_primary),
              Border(Color::Transparent(), 0.0F),
              CornerRadius(btn_radius)
          )
          .OnClick([ctx, on_save] {
            (void)ctx.Dismiss();
            if (on_save) on_save();
          }),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
  }.With(
      Frame{.width = 450.0F, .max_width = 480.0F},
      Padding(EdgeInsets::All(18.0F)),
      Spacing(14.0F),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.elevated_bg},
      Border(is_m3 ? pal.hairline : pal.strong_border, 1.0F),
      CornerRadius(card_radius),
      Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.50F : 0.18F), .offset = {0.0F, 10.0F}, .blur_radius = 28.0F}
  );
}

[[huxerui::composable]]
View SaveUntitledDialogBody(std::string initial_path, DialogContext ctx,
    std::function<Task<IoResult<void>>(std::vector<std::string> segments)> on_commit, std::function<void()> on_cancel) {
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

  const auto input = UseState(TextEditingValueSelectStem(std::move(initial_path), false));
  const auto error_msg = UseState(std::string{});
  const auto saving = UseState(false);
  const auto focus = UseViewHandle();
  Lifecycle([focus] { focus.RequestFocus(); });

  const std::string title = UseIdeString(s::save_untitled_title, "Save Untitled File");
  const std::string desc =
      UseIdeString(s::save_untitled_body_workspace, "Enter a file path relative to the active workspace folder.");
  const std::string placeholder = UseIdeString(s::save_untitled_path_placeholder, "e.g. src/untitled.txt");
  const std::string invalid_msg =
      UseIdeString(s::save_untitled_invalid_path, "Enter a valid relative file path inside the workspace");
  const std::string cancel_lbl = UseIdeString(s::common_cancel, "Cancel");
  const std::string save_lbl = UseIdeString(s::common_save, "Save");

  auto submit = [input, error_msg, saving, invalid_msg, ctx, tasks, on_commit] {
    if (static_cast<bool>(saving)) {
      return;
    }
    std::vector<std::string> segs;
    if (!ValidateWorkspaceRelativePath(input->text, segs)) {
      error_msg = invalid_msg;
      return;
    }
    if (!on_commit) {
      (void)ctx.Dismiss();
      return;
    }
    saving = true;
    error_msg = std::string{};
    tasks.Launch([segs = std::move(segs), saving, error_msg, ctx, on_commit]() mutable -> Task<void> {
      auto res = co_await on_commit(std::move(segs));
      saving = false;
      if (res.Succeeded()) {
        (void)ctx.Dismiss();
      } else {
        error_msg = res.Error().message.empty() ? std::string("Save failed") : res.Error().message;
      }
    });
  };

  const std::string err = static_cast<std::string>(error_msg);
  const bool is_saving = static_cast<bool>(saving);
  return Column {
    Text(title)
        .Style(TextStyle{.font = Font::System(14.0F).WithWeight(FontWeight::SemiBold),
                         .foreground = theme.colors.on_surface}),
    Text(desc).Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant}),
    TextField(input)
        .Placeholder(placeholder)
        .OnChanged([input, error_msg](const TextEditingValue& val) {
          input = val;
          error_msg = std::string{};
        })
        .OnSubmitted(submit)
        .With(focus, Enabled(!is_saving)),
    err.empty()
        ? View{}
        : View(Text(err).Style(TextStyle{.font = Font::System(11.5F), .foreground = theme.colors.error})),
    Row {
      Spacer().With(Grow()),
      Button(cancel_lbl)
          .With(Frame{.height = 30.0F}, Enabled(!is_saving), CornerRadius(btn_radius))
          .OnClick([ctx, on_cancel] {
            (void)ctx.Dismiss();
            if (on_cancel) on_cancel();
          }),
      Button(save_lbl)
          .With(
              Frame{.height = 30.0F},
              Enabled(!is_saving),
              Background{theme.colors.primary},
              Foreground(theme.colors.on_primary),
              Border(Color::Transparent(), 0.0F),
              CornerRadius(btn_radius)
          )
          .OnClick(submit),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
  }.With(
      Frame{.width = 430.0F, .max_width = 460.0F},
      Padding(EdgeInsets::All(18.0F)),
      Spacing(12.0F),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.elevated_bg},
      Border(is_m3 ? pal.hairline : pal.strong_border, 1.0F),
      CornerRadius(card_radius),
      Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.50F : 0.18F), .offset = {0.0F, 10.0F}, .blur_radius = 28.0F}
  );
}

[[huxerui::composable]]
View GitCredentialsDialogBody(detail::GitAuthPrompt prompt, DialogContext ctx,
    std::function<void(std::optional<detail::GitAuthCredentials>)> deliver) {
  namespace s = ::huxerui_ide::strings;
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const float card_radius = is_m3 ? 16.0F : (is_flat ? 6.0F : 12.0F);
  const float btn_radius = is_m3 ? 14.0F : (is_flat ? 4.0F : 6.0F);

  const auto username = UseState(TextEditingValue{.text = prompt.suggested_username});
  const auto password = UseState(TextEditingValue{});
  const auto user_focus = UseViewHandle();
  const auto pass_focus = UseViewHandle();
  const bool has_suggested = !prompt.suggested_username.empty();
  Lifecycle([user_focus, pass_focus, has_suggested] {
    if (has_suggested) {
      pass_focus.RequestFocus();
    } else {
      user_focus.RequestFocus();
    }
  });

  const std::string title = UseIdeString(s::git_auth_title, "Git Authentication");
  const std::string desc = UseIdeFormat(StringVariant::Format(s::git_auth_desc_fmt, prompt.endpoint),
                                        "Enter credentials for " + prompt.endpoint);
  const std::string rejected_msg =
      UseIdeString(s::git_auth_rejected, "Previous credentials were rejected. Please try again.");
  const std::string user_lbl = UseIdeString(s::git_auth_username, "Username");
  const std::string user_ph = UseIdeString(s::git_auth_username_placeholder, "Username or email");
  const std::string pass_lbl = UseIdeString(s::git_auth_password, "Password / Personal Access Token");
  const std::string pass_ph = UseIdeString(s::git_auth_password_placeholder, "Token or password");
  const std::string hint = UseIdeString(
      s::git_auth_ephemeral_hint,
      "Credentials stay in memory for this transfer only and are never saved in plaintext.");
  const std::string cancel_lbl = UseIdeString(s::common_cancel, "Cancel");
  const std::string sign_in_lbl = UseIdeString(s::git_auth_sign_in, "Sign In");

  auto submit = [username, password, ctx, deliver] {
    detail::GitAuthCredentials creds{
        .username = username->text,
        .password = password->text,
    };
    (void)ctx.Dismiss();
    if (deliver) deliver(std::move(creds));
  };

  auto lock_icon = ResolveIdeIcon("lock", 15.0F);
  return Column {
    Row {
      lock_icon ? View(Image(*lock_icon).Tint(theme.colors.primary).With(Frame{.width = 15.0F, .height = 15.0F}))
                : View{},
      Text(title)
          .Style(TextStyle{.font = Font::System(14.0F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface}),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
    Text(desc).Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant}),
    prompt.rejected
        ? View(
              Column {
                Text(rejected_msg)
                    .Style(TextStyle{.font = Font::System(11.5F), .foreground = theme.colors.error}),
              }.With(
                  Padding(EdgeInsets::Symmetric(10.0F, 7.0F)),
                  Background{WithAlpha(theme.colors.error, dark ? 0.16F : 0.10F)},
                  Border(WithAlpha(theme.colors.error, 0.35F), 1.0F),
                  CornerRadius(6.0F)
              )
          )
        : View{},
    Column {
      Text(user_lbl)
          .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::Medium),
                           .foreground = theme.colors.on_surface_variant}),
      TextField(username)
          .Placeholder(user_ph)
          .OnChanged([username](const TextEditingValue& val) { username = val; })
          .OnSubmitted([pass_focus] { pass_focus.RequestFocus(); })
          .With(user_focus),
    }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    Column {
      Text(pass_lbl)
          .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::Medium),
                           .foreground = theme.colors.on_surface_variant}),
      TextField(password)
          .Placeholder(pass_ph)
          .Secure(true)
          .OnChanged([password](const TextEditingValue& val) { password = val; })
          .OnSubmitted(submit)
          .With(pass_focus),
    }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    Text(hint).Style(TextStyle{.font = Font::System(10.5F), .foreground = pal.muted_text}),
    Row {
      Spacer().With(Grow()),
      Button(cancel_lbl)
          .With(Frame{.height = 30.0F}, CornerRadius(btn_radius))
          .OnClick([ctx, deliver] {
            (void)ctx.Dismiss();
            if (deliver) deliver(std::nullopt);
          }),
      Button(sign_in_lbl)
          .With(
              Frame{.height = 30.0F},
              Background{theme.colors.primary},
              Foreground(theme.colors.on_primary),
              Border(Color::Transparent(), 0.0F),
              CornerRadius(btn_radius)
          )
          .OnClick(submit),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
  }.With(
      Frame{.width = 430.0F, .max_width = 460.0F},
      Padding(EdgeInsets::All(18.0F)),
      Spacing(12.0F),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.elevated_bg},
      Border(is_m3 ? pal.hairline : pal.strong_border, 1.0F),
      CornerRadius(card_radius),
      Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.50F : 0.18F), .offset = {0.0F, 10.0F}, .blur_radius = 28.0F}
  );
}

[[huxerui::composable]]
View WorkspaceEditPreviewDialogBody(WorkspaceEditPreview preview, DialogContext ctx, std::function<void()> on_apply,
    std::function<void()> on_cancel) {
  namespace s = ::huxerui_ide::strings;
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const float card_radius = is_m3 ? 16.0F : (is_flat ? 6.0F : 12.0F);
  const float btn_radius = is_m3 ? 14.0F : (is_flat ? 4.0F : 6.0F);

  const std::string title =
      preview.title.empty()
          ? UseIdeString(s::workspace_edit_preview_default_title, "Preview Multi-File Changes")
          : UseIdeFormat(StringVariant::Format(s::workspace_edit_preview_title_fmt, preview.title),
                         "Preview Changes: " + preview.title);
  const std::string summary =
      UseIdeFormat(StringVariant::Format(s::workspace_edit_preview_summary_fmt, preview.files.size(),
                                         preview.total_edits),
                   std::to_string(preview.files.size()) + " file(s) · " + std::to_string(preview.total_edits) +
                       " edit(s)");
  const std::string closed_note =
      preview.closed_file_count > 0
          ? UseIdeFormat(StringVariant::Format(s::workspace_edit_preview_closed_note_fmt, preview.closed_file_count),
                         std::to_string(preview.closed_file_count) + " closed file(s) will be modified on disk")
          : std::string{};
  const std::string closed_badge = UseIdeString(s::workspace_edit_badge_closed, "Closed");
  const std::string ro_badge = UseIdeString(s::workspace_edit_badge_readonly, "Read-only (skipped)");
  const std::string cancel_lbl = UseIdeString(s::common_cancel, "Cancel");
  const std::string apply_lbl = UseIdeString(s::workspace_edit_apply, "Apply Changes");

  std::vector<View> file_cards;
  file_cards.reserve(preview.files.size());
  for (std::size_t fi = 0; fi < preview.files.size(); ++fi) {
    const auto& f = preview.files[fi];
    const auto slash = f.display_path.rfind('/');
    const std::string fname = slash == std::string::npos ? f.display_path : f.display_path.substr(slash + 1);
    const auto icon = ResolveFileIcon(fname, false, false, 13.5F);
    const Color tint = ResolveFileIconTint(fname, false, pal, theme.colors);

    std::vector<View> hunk_rows;
    hunk_rows.reserve(f.hunks.size() + 1);
    for (std::size_t hi = 0; hi < f.hunks.size(); ++hi) {
      const auto& h = f.hunks[hi];
      const std::string ln = std::to_string(h.line + 1);
      std::string before_disp = h.before_text;
      if (h.before_extra_lines > 0) {
        before_disp += " " + UseIdeFormat(StringVariant::Format(s::workspace_edit_extra_lines_fmt, h.before_extra_lines),
                                          "(+" + std::to_string(h.before_extra_lines) + " lines)");
      }
      std::string after_disp = h.after_text;
      if (h.after_extra_lines > 0) {
        after_disp += " " + UseIdeFormat(StringVariant::Format(s::workspace_edit_extra_lines_fmt, h.after_extra_lines),
                                         "(+" + std::to_string(h.after_extra_lines) + " lines)");
      }
      hunk_rows.push_back(
          Column {
            Row {
              Text(ln)
                  .Align(TextAlign::Trailing)
                  .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                  .With(Frame{.width = 34.0F}),
              Text("- " + before_disp)
                  .Style(TextStyle{.font = Font::Monospace(11.0F), .foreground = theme.colors.error})
                  .LineLimit(1)
                  .Overflow(TextOverflow::Ellipsis)
                  .With(Grow()),
            }.With(
                Padding(EdgeInsets::Symmetric(6.0F, 2.0F)),
                Spacing(8.0F),
                CrossAlign(CrossAxisAlignment::Center),
                Background{WithAlpha(theme.colors.error, dark ? 0.14F : 0.08F)}
            ),
            Row {
              Text(ln)
                  .Align(TextAlign::Trailing)
                  .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                  .With(Frame{.width = 34.0F}),
              Text("+ " + after_disp)
                  .Style(TextStyle{.font = Font::Monospace(11.0F), .foreground = pal.git_added})
                  .LineLimit(1)
                  .Overflow(TextOverflow::Ellipsis)
                  .With(Grow()),
            }.With(
                Padding(EdgeInsets::Symmetric(6.0F, 2.0F)),
                Spacing(8.0F),
                CrossAlign(CrossAxisAlignment::Center),
                Background{WithAlpha(pal.git_added, dark ? 0.16F : 0.10F)}
            ),
          }.With(CrossAlign(CrossAxisAlignment::Stretch))
              .Key("hunk-" + std::to_string(fi) + "-" + std::to_string(hi))
      );
    }
    if (f.edit_count > f.hunks.size() && !f.is_read_only) {
      const std::size_t rem = f.edit_count - f.hunks.size();
      hunk_rows.push_back(
          Text(UseIdeFormat(StringVariant::Format(s::workspace_edit_more_hunks_fmt, rem),
                            "... and " + std::to_string(rem) + " more edit(s) in this file"))
              .Style(TextStyle{.font = Font::System(10.5F), .foreground = pal.muted_text})
              .With(Padding(EdgeInsets::Symmetric(8.0F, 4.0F)))
      );
    }

    file_cards.push_back(
        Column {
          Row {
            icon ? View(Image(*icon).Tint(tint).With(Frame{.width = 13.5F, .height = 13.5F})) : View{},
            Text(f.display_path)
                .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::SemiBold),
                                 .foreground = theme.colors.on_surface})
                .LineLimit(1)
                .Overflow(TextOverflow::Ellipsis)
                .With(Grow()),
            !f.is_open && !f.is_read_only
                ? View(Text(closed_badge)
                           .Style(TextStyle{.font = Font::System(10.0F).WithWeight(FontWeight::Medium),
                                            .foreground = pal.git_warning})
                           .With(Padding(EdgeInsets::Symmetric(5.0F, 1.0F)),
                                 Background{WithAlpha(pal.git_warning, 0.14F)},
                                 CornerRadius(4.0F)))
                : View{},
            f.is_read_only
                ? View(Text(ro_badge)
                           .Style(TextStyle{.font = Font::System(10.0F), .foreground = pal.muted_text})
                           .With(Padding(EdgeInsets::Symmetric(5.0F, 1.0F)),
                                 Background{pal.hover_bg},
                                 CornerRadius(4.0F)))
                : View(Text(std::to_string(f.edit_count))
                           .Style(TextStyle{.font = Font::Monospace(10.5F).WithWeight(FontWeight::Medium),
                                            .foreground = theme.colors.primary})
                           .With(Padding(EdgeInsets::Symmetric(6.0F, 1.0F)),
                                 Background{WithAlpha(theme.colors.primary, dark ? 0.20F : 0.10F)},
                                 CornerRadius(8.0F))),
          }.With(
              Padding(EdgeInsets::Symmetric(10.0F, 7.0F)),
              Spacing(6.0F),
              CrossAlign(CrossAxisAlignment::Center),
              Background{pal.chrome_bg}
          ),
          hunk_rows.empty() ? View{} : View(Divider()),
          hunk_rows.empty() ? View{} : View(Column(std::move(hunk_rows)).With(Spacing(1.0F), CrossAlign(CrossAxisAlignment::Stretch))),
        }.With(
            CrossAlign(CrossAxisAlignment::Stretch),
            Background{pal.editor_bg},
            Border(pal.hairline, 1.0F),
            CornerRadius(7.0F)
        ).Key("preview-file-" + std::to_string(fi))
    );
  }

  return Column {
    Column {
      Text(title)
          .Style(TextStyle{.font = Font::System(14.0F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface}),
      Row {
        Text(summary).Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant}),
        closed_note.empty()
            ? View{}
            : View(Text(closed_note)
                       .Style(TextStyle{.font = Font::System(11.0F).WithWeight(FontWeight::Medium),
                                        .foreground = pal.git_warning})
                       .With(Padding(EdgeInsets::Symmetric(6.0F, 1.5F)),
                             Background{WithAlpha(pal.git_warning, dark ? 0.18F : 0.12F)},
                             CornerRadius(4.0F))),
      }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
    }.With(Spacing(4.0F)),
    ScrollView(Column(std::move(file_cards)).With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)))
        .With(Frame{.max_height = 360.0F}),
    Row {
      Spacer().With(Grow()),
      Button(cancel_lbl)
          .With(Frame{.height = 30.0F}, CornerRadius(btn_radius))
          .OnClick([ctx, on_cancel] {
            (void)ctx.Dismiss();
            if (on_cancel) on_cancel();
          }),
      Button(apply_lbl)
          .With(
              Frame{.height = 30.0F},
              Background{theme.colors.primary},
              Foreground(theme.colors.on_primary),
              Border(Color::Transparent(), 0.0F),
              CornerRadius(btn_radius)
          )
          .OnClick([ctx, on_apply] {
            (void)ctx.Dismiss();
            if (on_apply) on_apply();
          }),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
  }.With(
      Frame{.width = 580.0F, .max_width = 640.0F},
      Padding(EdgeInsets::All(18.0F)),
      Spacing(14.0F),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.elevated_bg},
      Border(is_m3 ? pal.hairline : pal.strong_border, 1.0F),
      CornerRadius(card_radius),
      Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.50F : 0.18F), .offset = {0.0F, 10.0F}, .blur_radius = 28.0F}
  );
}

} // namespace

[[huxerui::composable]]
View WorkbenchLifecycleHost(std::shared_ptr<IdeRuntime> runtime) {
  const auto window = UseWindow();
  const auto dialog = UseDialog();
  const auto tasks = UseTaskScope();
  std::shared_ptr<FilePicker> picker;
  try {
    picker = UseService<FilePicker>();
  } catch (...) {
  }
  std::optional<File> cache_dir;
  try {
    cache_dir = UseApplication().Directories().cache_directory;
  } catch (...) {
  }
  const auto guard = UseState(std::make_shared<LifecycleGuardState>()).Get();

  auto save_untitled_presenter = [runtime, dialog, tasks, picker, cache_dir](
                                     std::string uri, std::function<void(bool saved)> on_done) {
    namespace s = ::huxerui_ide::strings;
    const auto doc = runtime->Documents()->Find(uri);
    if (!doc) {
      if (on_done) on_done(false);
      return;
    }

    const WorkspaceSnapshot ws = runtime->Workspace()->Snapshot();
    if (!ws.active_folder_uri.empty()) {
      std::string suggested = doc->display_name.empty() ? std::string("untitled.txt") : doc->display_name;
      if (suggested.find('.') == std::string::npos) {
        suggested += ".txt";
      }
      auto settled = std::make_shared<bool>(false);
      auto finish = [settled, cb = std::move(on_done)](bool ok) {
        if (*settled) return;
        *settled = true;
        if (cb) cb(ok);
      };
      auto layer_id = std::make_shared<LayerId>();
      *layer_id = dialog.Show(
          DialogFactory([runtime, uri, suggested, finish](DialogContext ctx) -> View {
            return SaveUntitledDialogBody(
                suggested, ctx,
                [runtime, uri, finish](std::vector<std::string> segments) -> Task<IoResult<void>> {
                  auto target = co_await EnsureWorkspaceTargetFileAsync(runtime, segments);
                  if (!target.Succeeded() || !target.Value()) {
                    if (target.Error().code == IoErrorCode::AlreadyExists) {
                      co_return IoResult<void>::Failure({
                          IoErrorCode::AlreadyExists,
                          GetIdeString(runtime.get(), s::save_untitled_already_exists,
                                       "A file with that name already exists"),
                      });
                    }
                    co_return IoResult<void>::Failure(target.Error());
                  }
                  auto live_text = detail::RuntimeInternal::ReadLiveEditorText(*runtime, uri);
                  auto saved = co_await runtime->Documents()->SaveAsAsync(uri, target.Value(), std::move(live_text));
                  if (!saved.Succeeded()) {
                    co_return IoResult<void>::Failure(saved.Error());
                  }
                  const std::string final_uri = saved.Value()->uri;
                  const std::string ws_uri = runtime->Workspace()->Snapshot().active_folder_uri;
                  if (!ws_uri.empty() && final_uri.starts_with(ws_uri)) {
                    std::string_view rel = std::string_view(final_uri).substr(ws_uri.size());
                    while (!rel.empty() && rel.front() == '/') rel.remove_prefix(1);
                    runtime->Paths()->Upsert(IndexedFileEntry{
                        .uri = final_uri,
                        .relative_path = std::string(rel),
                        .file_name = saved.Value()->display_name,
                    });
                  }
                  runtime->Workbench()->SetStatusMessage(s::msg_saved, false);
                  if (IdeGitService::IsSupported()) {
                    (void)co_await runtime->Git()->RefreshStatusAsync();
                  }
                  finish(true);
                  co_return IoResult<void>::Success();
                },
                [finish] { finish(false); }
            );
          }),
          DialogOptions{
              .dismiss_on_outside_press = true,
              .dismiss_on_cancel = true,
              .on_dismiss_request =
                  [dialog, layer_id, finish] {
                    (void)dialog.Dismiss(*layer_id);
                    finish(false);
                  },
          }
      );
      return;
    }

    if (picker && picker->CanSaveFiles()) {
      const std::string suggested = doc->display_name.empty() ? std::string("untitled.txt") : doc->display_name;
      const auto live_text = detail::RuntimeInternal::ReadLiveEditorText(*runtime, uri);
      const std::string payload = live_text ? *live_text : doc->text;
      tasks.Launch([runtime, picker, cache_dir, uri, suggested, payload, on_done = std::move(on_done)]() -> Task<void> {
        File base_dir = cache_dir ? *cache_dir : File(std::filesystem::temp_directory_path().string());
        const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        const File tmp = base_dir.Child("ide-export-" + std::to_string(nonce) + "-" + suggested);
        auto writer = co_await tmp.OpenWriteAsync(FileWriteMode::Truncate);
        if (!writer.Succeeded()) {
          runtime->Workbench()->SetStatusMessage(
              StringVariant::Format(s::msg_save_failed_fmt, writer.Error().message), true);
          if (on_done) on_done(false);
          co_return;
        }
        Bytes raw(payload.size());
        if (!payload.empty()) {
          std::memcpy(raw.data(), payload.data(), payload.size());
          auto w = co_await writer->WriteAsync(std::move(raw));
          if (!w.Succeeded()) {
            (void)co_await tmp.DeleteAsync();
            runtime->Workbench()->SetStatusMessage(StringVariant::Format(s::msg_save_failed_fmt, w.Error().message),
                                                   true);
            if (on_done) on_done(false);
            co_return;
          }
        }
        (void)co_await writer->CloseAsync();

        auto exported = co_await picker->SaveFileAsync(tmp, SaveFileOptions{.suggested_name = suggested});
        (void)co_await tmp.DeleteAsync();
        if (!exported.saved) {
          if (on_done) on_done(false);
          co_return;
        }
        if (exported.destination && exported.destination->CanWrite()) {
          auto vf = runtime->Vfs()->FromFileReference(*exported.destination);
          auto res = co_await runtime->Documents()->SaveAsAsync(uri, std::move(vf), payload);
          if (res.Succeeded()) {
            runtime->Workbench()->SetStatusMessage(s::msg_saved, false);
            if (on_done) on_done(true);
            co_return;
          }
        }
        runtime->Documents()->MarkClean(uri);
        runtime->Workbench()->SetStatusMessage(StringVariant::Format(s::msg_exported_fmt, suggested), false);
        if (on_done) on_done(true);
      });
      return;
    }

    runtime->Workbench()->SetStatusMessage(s::save_untitled_no_workspace_hint, true);
    if (on_done) on_done(false);
  };

  auto dirty_close_presenter = [runtime, dialog, tasks, guard, save_untitled_presenter](
                                   std::vector<std::shared_ptr<DocumentModel>> dirty_docs,
                                   std::function<void()> on_proceed) {
    namespace s = ::huxerui_ide::strings;
    if (dirty_docs.empty()) {
      if (on_proceed) on_proceed();
      return;
    }
    if (guard->close_prompt_active) {
      return;
    }
    guard->close_prompt_active = true;

    auto release = [guard]() { guard->close_prompt_active = false; };
    auto layer_id = std::make_shared<LayerId>();

    auto save_selected_and_proceed = [runtime, tasks, dirty_docs, release, on_proceed, save_untitled_presenter]() {
      std::vector<std::string> regular_uris;
      std::vector<std::string> untitled_uris;
      for (const auto& doc : dirty_docs) {
        if (!doc) continue;
        if (doc->is_untitled) {
          untitled_uris.push_back(doc->uri);
        } else {
          regular_uris.push_back(doc->uri);
        }
      }
      tasks.Launch([runtime, regular_uris = std::move(regular_uris), untitled_uris = std::move(untitled_uris),
                    release, on_proceed, save_untitled_presenter]() -> Task<void> {
        bool all_ok = true;
        std::size_t saved_count = 0;
        for (const auto& u : regular_uris) {
          auto res = co_await runtime->SaveDocumentAsync(u, SaveDocumentOptions{
              .is_auto_save = false,
              .run_save_actions = true,
              .refresh_git = false,
          });
          if (res.Succeeded()) {
            ++saved_count;
          } else {
            all_ok = false;
            runtime->Workbench()->SetStatusMessage(
                StringVariant::Format(s::msg_save_failed_fmt, res.Error().message), true);
            break;
          }
        }
        if (saved_count > 0 && IdeGitService::IsSupported()) {
          (void)co_await runtime->Git()->RefreshStatusAsync();
        }
        if (!all_ok) {
          release();
          co_return;
        }
        if (untitled_uris.empty()) {
          release();
          if (on_proceed) on_proceed();
          co_return;
        }

        auto queue = std::make_shared<std::vector<std::string>>(std::move(untitled_uris));
        auto idx = std::make_shared<std::size_t>(0);
        auto step = std::make_shared<std::function<void()>>();
        *step = [queue, idx, release, on_proceed, save_untitled_presenter, step]() {
          if (*idx >= queue->size()) {
            *step = nullptr;
            release();
            if (on_proceed) on_proceed();
            return;
          }
          const std::string target = (*queue)[(*idx)++];
          save_untitled_presenter(target, [release, step](bool saved) {
            if (saved) {
              (*step)();
            } else {
              *step = nullptr;
              release();
            }
          });
        };
        (*step)();
      });
    };

    *layer_id = dialog.Show(
        DialogFactory([runtime, dirty_docs, release, on_proceed, save_selected_and_proceed](DialogContext ctx) -> View {
          return DirtyCloseDialogBody(
              runtime, dirty_docs, ctx,
              [save_selected_and_proceed] { save_selected_and_proceed(); },
              [release, on_proceed] {
                release();
                if (on_proceed) on_proceed();
              },
              [release] { release(); }
          );
        }),
        DialogOptions{
            .dismiss_on_outside_press = true,
            .dismiss_on_cancel = true,
            .on_dismiss_request =
                [dialog, layer_id, release] {
                  release();
                  (void)dialog.Dismiss(*layer_id);
                },
        }
    );
  };

  auto workspace_edit_preview_presenter = [runtime, dialog, tasks](
                                              WorkspaceEditPreview preview, std::vector<sdk::FileTextEdits> edits,
                                              std::string description,
                                              std::function<void(std::size_t modified_files)> on_applied) {
    namespace s = ::huxerui_ide::strings;
    auto shared_edits = std::make_shared<std::vector<sdk::FileTextEdits>>(std::move(edits));
    auto layer_id = std::make_shared<LayerId>();
    *layer_id = dialog.Show(
        DialogFactory([runtime, tasks, preview = std::move(preview), shared_edits, description = std::move(description),
                       on_applied = std::move(on_applied)](DialogContext ctx) -> View {
          return WorkspaceEditPreviewDialogBody(
              preview, ctx,
              [runtime, tasks, shared_edits, description, on_applied] {
                tasks.Launch([runtime, edits_copy = *shared_edits, description, on_applied]() mutable -> Task<void> {
                  auto applied = co_await runtime->Languages()->ApplyWorkspaceEditsAsync(
                      std::move(edits_copy), description);
                  if (!applied.Succeeded()) {
                    runtime->Workbench()->SetStatusMessage(
                        StringVariant::Format(s::msg_rename_failed_fmt, applied.Error().message), true);
                    co_return;
                  }
                  const std::size_t count = applied.Value();
                  if (IdeGitService::IsSupported()) {
                    (void)co_await runtime->Git()->RefreshStatusAsync();
                  }
                  if (on_applied) {
                    on_applied(count);
                  } else if (count > 0) {
                    if (runtime->Languages()->CanUndoWorkspaceEdit()) {
                      runtime->Workbench()->SetStatusMessageWithAction(
                          StringVariant::Format(s::msg_workspace_edit_applied_fmt, count), s::status_action_undo,
                          [runtime] { detail::RuntimeInternal::RequestUndoWorkspaceEditInteractive(*runtime); }, false);
                    } else {
                      runtime->Workbench()->SetStatusMessage(
                          StringVariant::Format(s::msg_workspace_edit_applied_fmt, count), false);
                    }
                  }
                });
              },
              [] {}
          );
        }),
        DialogOptions{
            .dismiss_on_outside_press = true,
            .dismiss_on_cancel = true,
            .on_dismiss_request = [dialog, layer_id] { (void)dialog.Dismiss(*layer_id); },
        }
    );
  };

  auto workspace_edit_undo_conflict_presenter = [runtime, dialog](std::string conflict_summary,
                                                                  std::function<void()> on_force_undo) {
    namespace s = ::huxerui_ide::strings;
    dialog.Show(
        GetIdeString(runtime.get(), s::workspace_edit_undo_conflict_title, "Modified Files Detected"),
        GetIdeFormat(runtime.get(), StringVariant::Format(s::workspace_edit_undo_conflict_body_fmt, conflict_summary),
                     "Some files changed after the refactor (" + conflict_summary +
                         "). Force reverting will overwrite those later edits."),
        GetIdeString(runtime.get(), s::workspace_edit_undo_force, "Force Revert"),
        GetIdeString(runtime.get(), s::common_cancel, "Cancel"),
        std::move(on_force_undo),
        [] {}
    );
  };

  window.OnCloseRequest(
      [runtime, window, guard, dirty_close_presenter]() -> bool {
        if (guard->bypass_window_close) {
          guard->bypass_window_close = false;
          return false;
        }
        if (guard->close_prompt_active) {
          return true;
        }
        auto dirty = runtime->Documents()->DirtyDocuments();
        if (dirty.empty()) {
          return false;
        }
        dirty_close_presenter(std::move(dirty), [window, guard] {
          guard->bypass_window_close = true;
          window.Close();
        });
        return true;
      },
      runtime
  );

  window.OnLifecycleChanged(
      [runtime](WindowLifecycleState state) {
        if (state == WindowLifecycleState::Inactive || state == WindowLifecycleState::Background) {
          detail::RuntimeInternal::HandleWindowLifecycleInactive(*runtime);
        }
      },
      runtime
  );

  auto run_config_editor_presenter = [runtime, dialog](std::string initial_config_id) {
    ShowRunConfigurationsDialog(dialog, runtime, std::move(initial_config_id));
  };
  auto new_project_wizard_presenter = [runtime, dialog]() { ShowNewProjectDialog(dialog, runtime); };

  auto git_auth_challenger = [dialog](detail::GitAuthPrompt prompt,
                                      std::function<void(std::optional<detail::GitAuthCredentials>)> answer) {
    auto answered = std::make_shared<std::atomic<bool>>(false);
    auto deliver = [answered, answer = std::move(answer)](std::optional<detail::GitAuthCredentials> creds) {
      if (!answered->exchange(true) && answer) {
        answer(std::move(creds));
      }
    };
    auto layer_id = std::make_shared<LayerId>();
    *layer_id = dialog.Show(
        DialogFactory([prompt = std::move(prompt), deliver](DialogContext ctx) -> View {
          return GitCredentialsDialogBody(prompt, ctx, deliver);
        }),
        DialogOptions{
            .dismiss_on_outside_press = true,
            .dismiss_on_cancel = true,
            .on_dismiss_request =
                [dialog, layer_id, deliver] {
                  deliver(std::nullopt);
                  (void)dialog.Dismiss(*layer_id);
                },
        }
    );
  };

  Lifecycle(
      [runtime, dirty_close_presenter, save_untitled_presenter, workspace_edit_preview_presenter,
       workspace_edit_undo_conflict_presenter, run_config_editor_presenter, new_project_wizard_presenter,
       git_auth_challenger] {
        detail::RuntimeInternal::SetInteractivePresenters(*runtime, dirty_close_presenter, save_untitled_presenter,
            workspace_edit_preview_presenter, workspace_edit_undo_conflict_presenter, run_config_editor_presenter,
            new_project_wizard_presenter);
        if (runtime->Git()) {
          detail::GitInternal::SetAuthChallenger(*runtime->Git(), git_auth_challenger);
        }
        return [runtime] {
          detail::RuntimeInternal::ClearInteractivePresenters(*runtime);
          if (runtime->Git()) {
            detail::GitInternal::SetAuthChallenger(*runtime->Git(), {});
          }
        };
      },
      runtime
  );

  return View{};
}

} // namespace huxerui::ide::ui
