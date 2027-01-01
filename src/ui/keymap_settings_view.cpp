#include "core/runtime_internal.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"
#include "ui/internal_ui.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <huxerui/huxerui.h>

namespace huxerui::ide::ui {
namespace {

bool IsModifierOnlyKey(Key key) noexcept {
  return key == Key::ShiftLeft || key == Key::ShiftRight || key == Key::ControlLeft || key == Key::ControlRight ||
         key == Key::AltLeft || key == Key::AltRight || key == Key::MetaLeft || key == Key::MetaRight;
}

std::string LowerAscii(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (unsigned char ch : input) {
    out.push_back(static_cast<char>(std::tolower(ch)));
  }
  return out;
}

[[huxerui::composable]]
View KeymapActionPill(std::string label, bool accent, bool danger, std::string tooltip,
    std::function<void()> on_click, std::string key_id = {}) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const auto wb_style = UseIdeWorkbenchStyle();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;

  const Color fg = danger ? pal.git_deleted
                          : (accent ? theme.colors.primary : theme.colors.on_surface);
  const Color bg = danger
                       ? WithAlpha(pal.git_deleted, static_cast<bool>(hovered) ? 0.22F : 0.12F)
                       : (accent ? WithAlpha(theme.colors.primary, static_cast<bool>(hovered) ? 0.24F : 0.14F)
                                 : (static_cast<bool>(hovered) ? pal.hover_bg : pal.elevated_bg));
  const Color border_c = danger ? WithAlpha(pal.git_deleted, 0.40F)
                                : (accent ? WithAlpha(theme.colors.primary, dark ? 0.45F : 0.35F) : pal.strong_border);

  View pill = Row {
    Text(std::move(label))
        .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::Medium), .foreground = fg})
        .LineLimit(1),
  }.With(
      Frame{.height = 24.0F},
      Padding(EdgeInsets::Symmetric(9.0F, 0.0F)),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      Border(border_c, 1.0F),
      CornerRadius(is_m3 ? 12.0F : (is_flat ? 4.0F : 6.0F)),
      PointerCursor(PointerCursorKind::Hand)
  );
  if (!tooltip.empty()) {
    pill = std::move(pill).With(Tooltip(std::move(tooltip)));
  }
  pill = std::move(pill)
             .OnClick(std::move(on_click))
             .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
               if (ev.type == HoverEventType::Enter) hovered = true;
               else if (ev.type == HoverEventType::Leave) hovered = false;
             });
  if (!key_id.empty()) {
    pill = std::move(pill).Key(std::move(key_id));
  }
  return pill;
}

[[huxerui::composable]]
View KeymapRecorderBanner(std::shared_ptr<IdeRuntime> runtime, std::string command_id, std::string command_title,
    std::function<void()> on_done) {
  const ThemeSpec& theme = UseTheme();
  const auto wb_style = UseIdeWorkbenchStyle();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;

  auto captured = UseState<std::optional<KeyBinding>>(std::nullopt);
  auto focus = UseViewHandle();

  // Suppress global shortcut dispatch while the recorder is mounted so any pressed chord is captured cleanly.
  Lifecycle([runtime, focus]() -> std::function<void()> {
    detail::CommandInternal::SetShortcutDispatchSuppressed(*runtime->Commands(), true);
    focus.RequestFocus();
    return [runtime] { detail::CommandInternal::SetShortcutDispatchSuppressed(*runtime->Commands(), false); };
  }, command_id);

  const std::optional<KeyBinding> current = captured;
  std::string preview_text;
  std::vector<std::string> preview_conflicts;
  if (current && !current->IsEmpty()) {
    preview_text = CommandRegistry::FormatBinding(*current);
    for (const auto& entry : runtime->Commands()->AllResolvedShortcuts()) {
      if (entry.command_id == command_id) {
        continue;
      }
      if (std::find(entry.bindings.begin(), entry.bindings.end(), *current) != entry.bindings.end()) {
        if (auto desc = runtime->Commands()->Find(entry.command_id)) {
          preview_conflicts.push_back(UseIdeText(desc->title, desc->id));
        } else {
          preview_conflicts.push_back(entry.command_id);
        }
      }
    }
  }

  namespace s = ::huxerui_ide::strings;
  auto commit_binding = [runtime, command_id, captured, on_done] {
    const std::optional<KeyBinding> val = captured;
    if (!val || val->IsEmpty()) {
      return;
    }
    runtime->Commands()->SetUserBindings(command_id, {*val});
    on_done();
  };

  std::string conflict_summary;
  for (std::size_t i = 0; i < preview_conflicts.size(); ++i) {
    if (i > 0) conflict_summary += ", ";
    conflict_summary += preview_conflicts[i];
  }

  const auto kb_icon = ResolveIdeIcon("keyboard", 14.0F);
  return Column {
    Row {
      kb_icon ? View(Image(*kb_icon).Tint(theme.colors.primary).With(Frame{.width = 14.0F, .height = 14.0F})) : View{},
      Text(UseIdeFormat(StringVariant::Format(s::keymap_recorder_title_fmt, command_title),
                        "Recording shortcut for: " + command_title))
          .Style(TextStyle{.font = Font::System(12.5F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface})
          .LineLimit(1)
          .Overflow(TextOverflow::Ellipsis)
          .With(Grow()),
      KeymapActionPill(
          UseIdeString(s::keymap_recorder_double_shift, "Double Shift"),
          current.has_value() && current->IsDoubleTap() && current->first.key == Key::ShiftLeft,
          false,
          {},
          [captured, focus] {
            captured = KeyBinding::DoubleTap(Key::ShiftLeft);
            focus.RequestFocus();
          },
          "keymap-recorder-double-shift"
      ),
      current.has_value()
          ? KeymapActionPill(
                UseIdeString(s::common_clear, "Clear"),
                false,
                false,
                {},
                [captured, focus] {
                  captured = std::nullopt;
                  focus.RequestFocus();
                },
                "keymap-recorder-clear"
            )
          : View{},
      KeymapActionPill(
          UseIdeString(s::keymap_recorder_save, "Save"),
          true,
          false,
          {},
          commit_binding,
          "keymap-recorder-save"
      ),
      KeymapActionPill(
          UseIdeString(s::common_cancel, "Cancel"),
          false,
          false,
          {},
          on_done,
          "keymap-recorder-cancel"
      ),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
    Text(UseIdeString(s::keymap_recorder_hint,
                      "Press any key combination (press a second chord to record a two-step sequence), or use Double Shift."))
        .Style(TextStyle{.font = Font::System(11.5F), .foreground = theme.colors.on_surface_variant})
        .LineLimit(2),
    Row {
      Row {
        Text(preview_text.empty() ? UseIdeString(s::keymap_recorder_waiting, "Press keys...") : preview_text)
            .Style(TextStyle{.font = Font::Monospace(12.5F).WithWeight(FontWeight::SemiBold),
                             .foreground = preview_text.empty() ? pal.muted_text : theme.colors.primary})
            .LineLimit(1),
      }.With(
          Frame{.height = 28.0F, .min_width = 160.0F},
          Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
          MainAlign(MainAxisAlignment::Center),
          CrossAlign(CrossAxisAlignment::Center),
          Background{pal.input_bg},
          Border(WithAlpha(theme.colors.primary, 0.55F), 1.5F),
          CornerRadius(is_m3 ? 10.0F : (is_flat ? 4.0F : 6.0F))
      ).Key("keymap-recorder-preview"),
      !conflict_summary.empty()
          ? View(Text(UseIdeFormat(StringVariant::Format(s::keymap_recorder_conflict_fmt, conflict_summary),
                                   "Conflicts with: " + conflict_summary))
                     .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::Medium),
                                      .foreground = pal.git_deleted})
                     .LineLimit(1)
                     .Overflow(TextOverflow::Ellipsis)
                     .With(Grow()))
          : View{},
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
  }.With(
      focus,
      Focusable(),
      Padding(EdgeInsets::All(12.0F)),
      Spacing(8.0F),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{WithAlpha(theme.colors.primary, dark ? 0.12F : 0.06F)},
      Border(WithAlpha(theme.colors.primary, dark ? 0.45F : 0.32F), 1.0F),
      CornerRadius(is_m3 ? 12.0F : (is_flat ? 4.0F : 8.0F))
  )
      .On<ViewEvents::KeyIntercept>([captured, commit_binding, on_done](const KeyEvent& ev) {
        if (ev.type != KeyEventType::Down || ev.repeat) {
          return false;
        }
        if (ev.key == Key::Escape && !ev.modifiers.shift && !ev.modifiers.control && !ev.modifiers.alt &&
            !ev.modifiers.meta) {
          on_done();
          return true;
        }
        if (ev.key == Key::Enter && !ev.modifiers.shift && !ev.modifiers.control && !ev.modifiers.alt &&
            !ev.modifiers.meta) {
          const std::optional<KeyBinding> pending = captured;
          if (pending.has_value()) {
            commit_binding();
            return true;
          }
          return true;
        }
        if (IsModifierOnlyKey(ev.key) || ev.key == Key::Unknown) {
          return true;
        }
        const KeyChord pressed{ev.key, ev.modifiers};
        const std::optional<KeyBinding> cur = captured;
        if (cur && cur->IsSingleChord()) {
          captured = KeyBinding::Sequence(cur->first, pressed);
        } else {
          captured = KeyBinding::Chord(pressed.key, pressed.modifiers);
        }
        return true;
      })
      .Key("keymap-recorder-banner");
}

[[huxerui::composable]]
View KeymapShortcutRow(std::shared_ptr<IdeRuntime> runtime, CommandDescriptor desc, ResolvedCommandShortcut resolved,
    bool is_recording, std::function<void()> on_start_record) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const auto wb_style = UseIdeWorkbenchStyle();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;

  namespace s = ::huxerui_ide::strings;
  const std::string title = UseIdeText(desc.title, desc.id);
  const bool is_user = (resolved.source == KeyBindingSource::User);
  const bool has_conflict = !resolved.conflicting_command_ids.empty();

  std::string conflict_names;
  for (std::size_t i = 0; i < resolved.conflicting_command_ids.size(); ++i) {
    if (i > 0) conflict_names += ", ";
    const auto& cid = resolved.conflicting_command_ids[i];
    if (auto other = runtime->Commands()->Find(cid)) {
      conflict_names += UseIdeText(other->title, other->id);
    } else {
      conflict_names += cid;
    }
  }

  std::vector<View> binding_chips;
  if (resolved.bindings.empty()) {
    binding_chips.push_back(
        Row {
          Text(UseIdeString(s::keymap_not_bound, "Not bound"))
              .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})
              .LineLimit(1),
        }.With(
            Frame{.height = 22.0F},
            Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
            CrossAlign(CrossAxisAlignment::Center),
            Background{pal.hover_bg},
            Border(pal.hairline, 1.0F),
            CornerRadius(is_m3 ? 8.0F : 4.0F),
            PointerCursor(PointerCursorKind::Hand),
            Tooltip(UseIdeString(s::keymap_click_to_record_tooltip, "Click to record a new keyboard shortcut"))
        ).OnClick(on_start_record).Key("chip-empty")
    );
  } else {
    for (std::size_t i = 0; i < resolved.bindings.size(); ++i) {
      const std::string text = CommandRegistry::FormatBinding(resolved.bindings[i]);
      if (text.empty()) {
        continue;
      }
      const Color chip_fg = has_conflict ? pal.git_deleted
                                         : (is_user ? theme.colors.primary : theme.colors.on_surface);
      const Color chip_bg = has_conflict
                                ? WithAlpha(pal.git_deleted, dark ? 0.18F : 0.10F)
                                : (is_user ? WithAlpha(theme.colors.primary, dark ? 0.18F : 0.10F) : pal.elevated_bg);
      const Color chip_border = has_conflict ? WithAlpha(pal.git_deleted, 0.45F)
                                             : (is_user ? WithAlpha(theme.colors.primary, 0.42F) : pal.strong_border);
      binding_chips.push_back(
          Row {
            Text(text)
                .Style(TextStyle{.font = Font::Monospace(11.0F).WithWeight(FontWeight::Medium),
                                 .foreground = chip_fg})
                .LineLimit(1),
          }.With(
              Frame{.height = 22.0F},
              Padding(EdgeInsets::Symmetric(7.0F, 0.0F)),
              CrossAlign(CrossAxisAlignment::Center),
              Background{chip_bg},
              Border(chip_border, 1.0F),
              CornerRadius(is_m3 ? 8.0F : 4.0F),
              PointerCursor(PointerCursorKind::Hand),
              Tooltip(UseIdeString(s::keymap_click_to_record_tooltip, "Click to record a new keyboard shortcut"))
          ).OnClick(on_start_record).Key("chip-" + std::to_string(i))
      );
    }
  }

  const auto clear_icon = ResolveIdeIcon("close", 12.0F);
  const auto reset_icon = ResolveIdeIcon("rotate_ccw", 12.0F);
  const std::string cmd_id = desc.id;
  const bool show_actions = static_cast<bool>(hovered) || is_user || is_recording;

  return Row {
    Column {
      Row {
        Text(title)
            .Style(TextStyle{.font = Font::System(12.5F).WithWeight(FontWeight::Medium),
                             .foreground = theme.colors.on_surface})
            .LineLimit(1)
            .Overflow(TextOverflow::Ellipsis),
        is_user
            ? View(Text(UseIdeString(s::keymap_source_user, "Custom"))
                       .Style(TextStyle{.font = Font::System(10.0F).WithWeight(FontWeight::Medium),
                                        .foreground = theme.colors.primary})
                       .With(Padding(EdgeInsets::Symmetric(5.0F, 1.0F)),
                             Background{WithAlpha(theme.colors.primary, dark ? 0.20F : 0.11F)},
                             CornerRadius(4.0F)))
            : View{},
        has_conflict
            ? View(Text(UseIdeString(s::keymap_conflict_badge, "Conflict"))
                       .Style(TextStyle{.font = Font::System(10.0F).WithWeight(FontWeight::SemiBold),
                                        .foreground = pal.git_deleted})
                       .With(Padding(EdgeInsets::Symmetric(5.0F, 1.0F)),
                             Background{WithAlpha(pal.git_deleted, dark ? 0.20F : 0.12F)},
                             CornerRadius(4.0F),
                             Tooltip(UseIdeFormat(StringVariant::Format(s::keymap_conflict_tooltip_fmt, conflict_names),
                                                  "Conflicts with: " + conflict_names))))
            : View{},
      }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
      Text(desc.id)
          .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
          .LineLimit(1)
          .Overflow(TextOverflow::Ellipsis),
    }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch), Grow()),
    Row(std::move(binding_chips)).With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Center)),
    show_actions && !resolved.bindings.empty() && clear_icon
        ? View(IconButton(*clear_icon, UseIdeString(s::keymap_clear_binding_tooltip, "Remove shortcut (unbind)"))
                   .With(Tooltip(UseIdeString(s::keymap_clear_binding_tooltip, "Remove shortcut (unbind)")))
                   .OnClick([runtime, cmd_id] { runtime->Commands()->SetUserBindings(cmd_id, {}); })
                   .Key("keymap-clear-" + cmd_id))
        : View{},
    is_user && reset_icon
        ? View(IconButton(*reset_icon, UseIdeString(s::keymap_reset_binding_tooltip, "Reset to preset default"))
                   .With(Tooltip(UseIdeString(s::keymap_reset_binding_tooltip, "Reset to preset default")))
                   .OnClick([runtime, cmd_id] { (void)runtime->Commands()->ResetUserBindings(cmd_id); })
                   .Key("keymap-reset-" + cmd_id))
        : View{},
  }.With(
      Padding(EdgeInsets::Symmetric(10.0F, 7.0F)),
      Spacing(8.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{is_recording ? WithAlpha(theme.colors.primary, dark ? 0.14F : 0.07F)
                              : (static_cast<bool>(hovered) ? pal.hover_bg : Color::Transparent())},
      CornerRadius(is_m3 ? 10.0F : (is_flat ? 4.0F : 6.0F))
  )
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) hovered = true;
        else if (ev.type == HoverEventType::Leave) hovered = false;
      });
}

} // namespace

[[huxerui::composable]]
View KeymapSettingsSectionView(std::shared_ptr<IdeRuntime> runtime, std::string filter_query, bool modified_only) {
  const std::uint64_t cmd_rev = runtime->Commands()->ObservableRevision();
  (void)cmd_rev;
  const ThemeSpec& theme = UseTheme();
  const auto wb_style = UseIdeWorkbenchStyle();
  const auto pal = ResolveIdePalette(wb_style, theme);

  auto recording_cmd_id = UseState<std::string>({});
  auto conflicts_only = UseState(false);

  const auto all_cmds = runtime->Commands()->AllCommands();
  const auto all_resolved = runtime->Commands()->AllResolvedShortcuts();
  std::map<std::string, ResolvedCommandShortcut, std::less<>> resolved_by_id;
  std::size_t conflict_count = 0;
  std::size_t user_override_count = runtime->Commands()->UserBindings().size();
  for (const auto& r : all_resolved) {
    if (!r.conflicting_command_ids.empty()) {
      ++conflict_count;
    }
    resolved_by_id[r.command_id] = r;
  }

  const std::string needle = LowerAscii(filter_query);
  const bool filter_conflicts = static_cast<bool>(conflicts_only) && conflict_count > 0;
  const std::string active_rec_id = static_cast<std::string>(recording_cmd_id);

  namespace s = ::huxerui_ide::strings;
  const std::string general_cat = UseIdeString(s::setting_sub_general, "General");

  // Group filtered commands by localized category in deterministic order.
  std::vector<std::string> category_order;
  std::map<std::string, std::vector<std::pair<CommandDescriptor, ResolvedCommandShortcut>>, std::less<>> grouped;
  std::size_t matched_count = 0;
  std::string recording_title;
  for (const auto& desc : all_cmds) {
    const auto it = resolved_by_id.find(desc.id);
    const ResolvedCommandShortcut res =
        it != resolved_by_id.end() ? it->second : ResolvedCommandShortcut{.command_id = desc.id};
    const std::string loc_title = UseIdeText(desc.title, desc.id);
    const std::string loc_cat = desc.category == StringVariant{} ? general_cat : UseIdeText(desc.category, general_cat);
    if (desc.id == active_rec_id) {
      recording_title = loc_title;
    }
    if (modified_only && res.source != KeyBindingSource::User) {
      continue;
    }
    if (filter_conflicts && res.conflicting_command_ids.empty()) {
      continue;
    }
    if (!needle.empty()) {
      const std::string def_title = GetIdeDefaultText(desc.title);
      const std::string def_cat = GetIdeDefaultText(desc.category);
      bool hit = LowerAscii(desc.id).find(needle) != std::string::npos ||
                 LowerAscii(def_title).find(needle) != std::string::npos ||
                 LowerAscii(loc_title).find(needle) != std::string::npos ||
                 LowerAscii(def_cat).find(needle) != std::string::npos ||
                 LowerAscii(loc_cat).find(needle) != std::string::npos ||
                 LowerAscii(res.primary_label).find(needle) != std::string::npos;
      if (!hit) {
        for (const auto& b : res.bindings) {
          if (LowerAscii(CommandRegistry::FormatBinding(b)).find(needle) != std::string::npos ||
              LowerAscii(CommandRegistry::SerializeBinding(b)).find(needle) != std::string::npos) {
            hit = true;
            break;
          }
        }
      }
      if (!hit) {
        continue;
      }
    }
    if (!grouped.contains(loc_cat)) {
      category_order.push_back(loc_cat);
    }
    grouped[loc_cat].emplace_back(desc, res);
    ++matched_count;
  }

  std::vector<View> items;

  items.push_back(
      Row {
        Text(UseIdeFormat(StringVariant::Format(s::keymap_shortcuts_header_fmt, matched_count),
                          "Keyboard Shortcuts (" + std::to_string(matched_count) + ")"))
            .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::SemiBold),
                             .foreground = theme.colors.on_surface})
            .With(Grow()),
        conflict_count > 0
            ? KeymapActionPill(
                  UseIdeFormat(StringVariant::Format(s::keymap_conflicts_filter_fmt, conflict_count),
                               "Conflicts (" + std::to_string(conflict_count) + ")"),
                  false,
                  true,
                  {},
                  [conflicts_only, filter_conflicts] { conflicts_only = !filter_conflicts; },
                  "keymap-filter-conflicts"
              )
            : View{},
        user_override_count > 0
            ? KeymapActionPill(
                  UseIdeString(s::keymap_reset_all_overrides, "Reset Shortcuts"),
                  false,
                  false,
                  UseIdeString(s::keymap_reset_all_overrides_tooltip,
                               "Reset all customized keyboard shortcuts back to the active preset"),
                  [runtime, recording_cmd_id] {
                    recording_cmd_id = std::string{};
                    runtime->Commands()->ResetAllUserBindings();
                  },
                  "keymap-reset-all"
              )
            : View{},
      }.With(Padding(EdgeInsets{.top = 14.0F, .right = 10.0F, .bottom = 6.0F, .left = 10.0F}),
             Spacing(8.0F),
             CrossAlign(CrossAxisAlignment::Center))
  );
  items.push_back(Divider());

  bool recorder_rendered_inline = false;
  for (std::size_t cat_idx = 0; cat_idx < category_order.size(); ++cat_idx) {
    const auto& cat = category_order[cat_idx];
    items.push_back(
        Row {
          Text(cat)
              .Style(TextStyle{.font = Font::System(11.0F).WithWeight(FontWeight::SemiBold),
                               .foreground = pal.muted_text}),
        }.With(Padding(EdgeInsets{.top = 12.0F, .right = 10.0F, .bottom = 4.0F, .left = 10.0F}))
         .Key("km-cat-" + std::to_string(cat_idx))
    );
    for (const auto& [desc, res] : grouped[cat]) {
      const std::string cid = desc.id;
      const bool row_recording = (active_rec_id == cid);
      items.push_back(
          KeymapShortcutRow(
              runtime,
              desc,
              res,
              row_recording,
              [recording_cmd_id, active_rec_id, cid] {
                recording_cmd_id = (active_rec_id == cid) ? std::string{} : cid;
              }
          ).Key("km-row-" + cid)
      );
      if (row_recording) {
        recorder_rendered_inline = true;
        items.push_back(
            Column {
              KeymapRecorderBanner(
                  runtime,
                  active_rec_id,
                  recording_title.empty() ? active_rec_id : recording_title,
                  [recording_cmd_id] { recording_cmd_id = std::string{}; }
              ),
            }.With(Padding(EdgeInsets{.top = 4.0F, .right = 6.0F, .bottom = 8.0F, .left = 6.0F}),
                   CrossAlign(CrossAxisAlignment::Stretch))
                .Key("km-rec-inline-" + cid)
        );
      }
    }
  }

  if (!active_rec_id.empty() && !recorder_rendered_inline) {
    items.insert(
        items.begin() + 2,
        Column {
          KeymapRecorderBanner(
              runtime,
              active_rec_id,
              recording_title.empty() ? active_rec_id : recording_title,
              [recording_cmd_id] { recording_cmd_id = std::string{}; }
          ),
        }.With(Padding(EdgeInsets::Symmetric(6.0F, 8.0F)), CrossAlign(CrossAxisAlignment::Stretch))
            .Key("km-rec-fallback")
    );
  }

  if (matched_count == 0) {
    items.push_back(
        Column {
          Text(UseIdeString(s::keymap_empty_filter, "No keyboard shortcuts match your filter."))
              .Style(TextStyle{.font = Font::System(12.5F), .foreground = theme.colors.on_surface_variant}),
        }.With(Padding(EdgeInsets::Symmetric(16.0F, 24.0F)), CrossAlign(CrossAxisAlignment::Center))
    );
  }

  return Column(std::move(items)).With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)).Key("keymap-settings-section");
}

} // namespace huxerui::ide::ui
