#include "ui/internal_ui.h"

#include "core/runtime_internal.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include <huxerui/huxerui.h>
#include <huxerui/ide/uri.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace huxerui::ide::ui {
namespace {

constexpr const char* kLastParentDirPrefKey = "new_project.last_parent_dir";

std::string LowerAscii(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (const char ch : sv) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

std::string TrimWhitespace(std::string_view sv) {
  std::size_t b = 0;
  while (b < sv.size() && std::isspace(static_cast<unsigned char>(sv[b])) != 0) {
    ++b;
  }
  std::size_t e = sv.size();
  while (e > b && std::isspace(static_cast<unsigned char>(sv[e - 1])) != 0) {
    --e;
  }
  return std::string(sv.substr(b, e - b));
}

bool IsValidProjectFolderName(std::string_view name) {
  if (name.empty() || name == "." || name == "..") {
    return false;
  }
  for (const char ch : name) {
    if (ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' ||
        ch == '|' || static_cast<unsigned char>(ch) < 0x20U) {
      return false;
    }
  }
  return true;
}

std::set<std::string, std::less<>> SplitCommaSet(std::string_view csv) {
  std::set<std::string, std::less<>> out;
  std::size_t pos = 0;
  while (pos <= csv.size()) {
    const std::size_t comma = csv.find(',', pos);
    const std::string item = TrimWhitespace(
        comma == std::string_view::npos ? csv.substr(pos) : csv.substr(pos, comma - pos));
    if (!item.empty()) {
      out.insert(item);
    }
    if (comma == std::string_view::npos) {
      break;
    }
    pos = comma + 1U;
  }
  return out;
}

std::string JoinOrderedSelection(const std::vector<sdk::ProjectTemplateOptionChoice>& choices,
    const std::set<std::string, std::less<>>& selected) {
  std::string out;
  for (const auto& ch : choices) {
    if (selected.contains(ch.value)) {
      if (!out.empty()) {
        out.push_back(',');
      }
      out += ch.value;
    }
  }
  return out;
}

bool ParseBoolValue(std::string_view raw) {
  const std::string low = LowerAscii(TrimWhitespace(raw));
  return low == "true" || low == "1" || low == "yes" || low == "on";
}

std::string ResolveActiveLocaleTag(const IdeRuntime* runtime) {
  if (const auto configured = ResolveConfiguredLocale(runtime)) {
    return std::string(configured->LanguageTag());
  }
  try {
    if (const auto resources = UseService<Resources>()) {
      return std::string(resources->Configuration().locale.LanguageTag());
    }
  } catch (...) {
  }
  return "en";
}

std::string FallbackDefaultParentDirectory(const std::shared_ptr<IdeRuntime>& runtime) {
  if (runtime && runtime->Workspace()) {
    const std::string ws_uri = runtime->Workspace()->Snapshot().active_folder_uri;
    if (const auto local = UriToLocalPath(ws_uri)) {
      const std::filesystem::path parent = std::filesystem::path(*local).parent_path();
      if (!parent.empty()) {
        return parent.generic_string();
      }
    }
  }
#if defined(_WIN32)
  char* raw = nullptr;
  std::size_t len = 0;
  if (_dupenv_s(&raw, &len, "USERPROFILE") == 0 && raw && *raw != '\0') {
    std::string home(raw);
    std::free(raw);
    return std::filesystem::path(home).generic_string();
  }
  if (raw) {
    std::free(raw);
  }
#else
  if (const char* home = std::getenv("HOME"); home && *home != '\0') {
    return std::filesystem::path(home).generic_string();
  }
#endif
  return {};
}

struct NewProjectWizardDraft final {
  std::string selected_key;
  TextEditingValue search_val;
  TextEditingValue name_val;
  TextEditingValue location_val;
  bool name_user_edited = false;
  bool location_loaded = false;
  bool advanced_expanded = false;
  bool showing_log = false;

  // Per-template option values (keyed by template_key -> option_id -> value).
  std::map<std::string, std::map<std::string, TextEditingValue, std::less<>>, std::less<>> text_options;
  std::map<std::string, std::map<std::string, std::string, std::less<>>, std::less<>> scalar_options;

  void EnsureTemplateInitialized(const ResolvedProjectTemplate& tmpl) {
    auto& texts = text_options[tmpl.key];
    auto& scalars = scalar_options[tmpl.key];
    for (const auto& opt : tmpl.descriptor.options) {
      if (opt.kind == sdk::ProjectTemplateOptionKind::Text) {
        if (texts.find(opt.id) == texts.end()) {
          texts[opt.id] = TextEditingValue{.text = opt.default_value};
        }
      } else {
        if (scalars.find(opt.id) == scalars.end()) {
          scalars[opt.id] = opt.default_value;
        }
      }
    }
  }

  void SelectTemplate(const ResolvedProjectTemplate& tmpl) {
    selected_key = tmpl.key;
    EnsureTemplateInitialized(tmpl);
    if (!name_user_edited) {
      const std::string suggested =
          !tmpl.descriptor.default_project_name.empty() ? tmpl.descriptor.default_project_name : "my_project";
      name_val = TextEditingValue{.text = suggested};
    }
  }

  std::string OptionValue(const std::string& tmpl_key, const sdk::ProjectTemplateOption& opt) const {
    if (opt.kind == sdk::ProjectTemplateOptionKind::Text) {
      if (const auto tit = text_options.find(tmpl_key); tit != text_options.end()) {
        if (const auto oit = tit->second.find(opt.id); oit != tit->second.end()) {
          return oit->second.text;
        }
      }
      return opt.default_value;
    }
    if (const auto sit = scalar_options.find(tmpl_key); sit != scalar_options.end()) {
      if (const auto oit = sit->second.find(opt.id); oit != sit->second.end()) {
        return oit->second;
      }
    }
    return opt.default_value;
  }

  std::map<std::string, std::string> CollectOptionValues(const ResolvedProjectTemplate& tmpl) const {
    std::map<std::string, std::string> out;
    for (const auto& opt : tmpl.descriptor.options) {
      out[opt.id] = TrimWhitespace(OptionValue(tmpl.key, opt));
    }
    return out;
  }
};

[[huxerui::composable]]
View TemplateChoiceDropdown(std::string current_value, std::vector<sdk::ProjectTemplateOptionChoice> choices,
    std::function<void(std::string)> on_select) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto menu = UseMenu();
  const auto anchor = UseViewHandle();
  const auto chev_down = ResolveIdeIcon("chevron_down", 12.0F);

  std::string cur_label = current_value;
  for (const auto& ch : choices) {
    if (ch.value == current_value) {
      cur_label = ch.label.empty() ? ch.value : ch.label;
      break;
    }
  }

  return Row {
    Text(cur_label)
        .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface})
        .LineLimit(1)
        .With(Grow()),
    chev_down ? View(Image(*chev_down).Tint(pal.muted_text).With(Frame{.width = 12.0F, .height = 12.0F})) : View{},
  }.With(
      anchor,
      Frame{.height = 28.0F},
      Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
      Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{pal.sidebar_bg},
      Border(pal.hairline, 1.0F),
      CornerRadius(6.0F),
      PointerCursor(PointerCursorKind::Hand)
  ).OnClick([menu, anchor, choices = std::move(choices), current_value, on_select = std::move(on_select)] {
    std::vector<MenuEntry> entries;
    for (const auto& ch : choices) {
      entries.push_back(MenuItem(ch.label.empty() ? ch.value : ch.label,
                                 [on_select, val = ch.value] {
                                   if (on_select) {
                                     on_select(val);
                                   }
                                 })
                            .Checked(current_value == ch.value));
    }
    menu.Show(anchor, std::move(entries));
  });
}

[[huxerui::composable]]
View TemplateListRow(std::shared_ptr<IdeRuntime> runtime, ResolvedProjectTemplate tmpl, bool selected,
    std::function<void()> on_select) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);

  const bool lit = selected || static_cast<bool>(hovered);
  const Color bg = selected ? pal.active_bg : (static_cast<bool>(hovered) ? pal.hover_bg : Color::Transparent());
  const Color fg = selected ? theme.colors.on_surface
                            : (lit ? theme.colors.on_surface : theme.colors.on_surface_variant);

  View icon_view;
  if (tmpl.plugin_icon) {
    icon_view = Image(*tmpl.plugin_icon).Fit(ImageFit::Contain).With(Frame{.width = 20.0F, .height = 20.0F});
  } else {
    const std::string icon_id = !tmpl.descriptor.icon_id.empty() ? tmpl.descriptor.icon_id : "folder_plus";
    if (const auto vec = runtime->ResolveIcon(icon_id, 18.0F)) {
      icon_view = Image(*vec)
                      .Tint(selected ? theme.colors.primary : theme.colors.on_surface_variant)
                      .With(Frame{.width = 18.0F, .height = 18.0F});
    }
  }

  std::vector<View> tag_pills;
  for (std::size_t i = 0; i < tmpl.descriptor.tags.size() && i < 2U; ++i) {
    tag_pills.push_back(
        Text(tmpl.descriptor.tags[i])
            .Style(TextStyle{.font = Font::System(9.5F).WithWeight(FontWeight::Medium),
                             .foreground = selected ? theme.colors.primary : pal.muted_text})
            .With(
                Padding(EdgeInsets::Symmetric(5.0F, 1.0F)),
                Background{selected ? WithAlpha(theme.colors.primary, dark ? 0.18F : 0.10F) : pal.hover_bg},
                CornerRadius(4.0F)
            )
    );
  }

  return Row {
    Row {
      std::move(icon_view),
    }.With(
        Frame{.width = 26.0F, .height = 26.0F},
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center),
        Background{selected ? WithAlpha(theme.colors.primary, dark ? 0.16F : 0.10F) : pal.hover_bg},
        CornerRadius(6.0F)
    ),
    Column {
      Text(tmpl.descriptor.name)
          .Style(TextStyle{.font = Font::System(12.5F).WithWeight(selected ? FontWeight::SemiBold : FontWeight::Medium),
                           .foreground = fg})
          .LineLimit(1)
          .Overflow(TextOverflow::Ellipsis),
      tag_pills.empty()
          ? View(Text(tmpl.descriptor.category.empty() ? tmpl.provider_display_name : tmpl.descriptor.category)
                     .Style(TextStyle{.font = Font::System(10.5F), .foreground = pal.muted_text})
                     .LineLimit(1))
          : View(Row(std::move(tag_pills)).With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center))),
    }.With(Grow(), Spacing(3.0F), CrossAlign(CrossAxisAlignment::Stretch)),
  }.With(
      Padding(EdgeInsets::Symmetric(8.0F, 7.0F)),
      Spacing(9.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      Border(selected ? WithAlpha(theme.colors.primary, dark ? 0.45F : 0.30F) : Color::Transparent(), 1.0F),
      CornerRadius(7.0F),
      PointerCursor(PointerCursorKind::Hand)
  )
      .OnClick(std::move(on_select))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      })
      .Key("new-proj-tmpl-" + tmpl.key);
}

[[huxerui::composable]]
View NewProjectDialogBody(std::shared_ptr<IdeRuntime> runtime, DialogContext ctx,
    std::shared_ptr<std::function<void()>> dismiss_hook) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool compact = UseViewportClass() == ViewportClass::Compact;
  const auto tasks = UseTaskScope();
  const auto name_focus = UseViewHandle();

  std::shared_ptr<FilePicker> picker;
  try {
    picker = UseService<FilePicker>();
  } catch (...) {
  }

  const auto draft = UseState(std::make_shared<NewProjectWizardDraft>()).Get();
  auto rev = UseState<std::uint64_t>(0);
  (void)static_cast<std::uint64_t>(rev);
  auto bump = [rev] { rev = static_cast<std::uint64_t>(rev) + 1U; };

  const auto tmpl_snap = runtime->ProjectTemplates()->ObservableSnapshot().Get();
  const std::string active_locale = ResolveActiveLocaleTag(runtime.get());

  // Refresh localized templates on open (and whenever locale changes) and load persisted parent directory.
  Lifecycle(
      [runtime, tasks, draft, bump, active_locale, name_focus] {
        runtime->ProjectTemplates()->ClearCreationLog();
        tasks.Launch([runtime, active_locale]() -> Task<void> {
          (void)co_await runtime->ProjectTemplates()->RefreshTemplatesAsync(active_locale);
        });
        if (!draft->location_loaded) {
          draft->location_loaded = true;
          const std::string fallback_dir = FallbackDefaultParentDirectory(runtime);
          if (draft->location_val.text.empty() && !fallback_dir.empty()) {
            draft->location_val = TextEditingValue{.text = fallback_dir};
            bump();
          }
          if (auto store = runtime->StateStore()) {
            tasks.Launch([store, draft, bump]() -> Task<void> {
              auto saved = co_await store->GetPreferenceAsync(kLastParentDirPrefKey);
              if (saved.Succeeded() && saved.Value().has_value() && !saved.Value()->empty()) {
                draft->location_val = TextEditingValue{.text = *saved.Value()};
                bump();
              }
            });
          }
        }
        name_focus.RequestFocus();
      },
      active_locale
  );

  // Ensure a valid initial template selection once templates arrive.
  const ResolvedProjectTemplate* selected_tmpl = nullptr;
  for (const auto& t : tmpl_snap.templates) {
    if (t.key == draft->selected_key) {
      selected_tmpl = &t;
      break;
    }
  }
  if (!selected_tmpl && !tmpl_snap.templates.empty()) {
    draft->SelectTemplate(tmpl_snap.templates.front());
    selected_tmpl = &tmpl_snap.templates.front();
  } else if (selected_tmpl) {
    draft->EnsureTemplateInitialized(*selected_tmpl);
  }

  namespace s = ::huxerui_ide::strings;
  const std::string dlg_title = UseIdeString(s::new_proj_title, "New Project");
  const std::string search_ph = UseIdeString(s::new_proj_search_placeholder, "Search templates...");
  const std::string lbl_loading = UseIdeString(s::new_proj_loading, "Loading templates...");
  const std::string lbl_empty = UseIdeString(s::new_proj_empty, "No project templates available.");
  const std::string lbl_no_matches = UseIdeString(s::new_proj_no_matches, "No templates match your search.");
  const std::string lbl_name = UseIdeString(s::new_proj_name_label, "Project Name");
  const std::string lbl_name_ph = UseIdeString(s::new_proj_name_placeholder, "my_project");
  const std::string lbl_loc = UseIdeString(s::new_proj_location_label, "Location");
  const std::string lbl_loc_ph = UseIdeString(s::new_proj_location_placeholder, "Choose parent folder");
  const std::string lbl_browse = UseIdeString(s::new_proj_browse, "Browse...");
  const std::string lbl_advanced = UseIdeString(s::new_proj_advanced_options, "Advanced Options");
  const std::string lbl_create = UseIdeString(s::new_proj_create, "Create");
  const std::string lbl_creating = UseIdeString(s::new_proj_creating, "Creating project...");
  const std::string lbl_stop = UseIdeString(s::new_proj_cancel_creation, "Stop");
  const std::string lbl_back = UseIdeString(s::new_proj_back_to_form, "Back");
  const std::string lbl_cancel = UseIdeString(s::common_cancel, "Cancel");

  const auto close_icon = ResolveIdeIcon("close", 13.0F);
  const auto chev_down = ResolveIdeIcon("chevron_down", 12.0F);
  const auto chev_right = ResolveIdeIcon("chevron_right", 12.0F);

  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const float card_radius = is_m3 ? 16.0F : (is_flat ? 8.0F : 12.0F);
  const float btn_radius = is_m3 ? 15.0F : (is_flat ? 5.0F : 7.0F);

  // Compute live target path & form validation.
  const std::string trimmed_name = TrimWhitespace(draft->name_val.text);
  const std::string trimmed_loc = TrimWhitespace(draft->location_val.text);
  std::string target_dir_display;
  if (!trimmed_loc.empty() && !trimmed_name.empty()) {
    target_dir_display = (std::filesystem::path(trimmed_loc) / trimmed_name).lexically_normal().generic_string();
  }

  std::string validation_error;
  if (!selected_tmpl) {
    validation_error = tmpl_snap.loading ? lbl_loading : lbl_empty;
  } else if (trimmed_name.empty()) {
    validation_error = UseIdeString(s::new_proj_err_name_empty, "Project name cannot be empty");
  } else if (!IsValidProjectFolderName(trimmed_name)) {
    validation_error =
        UseIdeString(s::new_proj_err_name_invalid, "Project name cannot contain path separators, ':', or '.' / '..'");
  } else if (trimmed_loc.empty()) {
    validation_error = UseIdeString(s::new_proj_err_location_empty, "Parent folder cannot be empty");
  } else {
    std::error_code ec;
    const std::filesystem::path candidate = std::filesystem::path(trimmed_loc) / trimmed_name;
    if (std::filesystem::exists(candidate, ec)) {
      if (!std::filesystem::is_directory(candidate, ec) || !std::filesystem::is_empty(candidate, ec)) {
        validation_error =
            UseIdeString(s::new_proj_err_target_exists, "Target folder already exists and is not empty");
      }
    }
    if (validation_error.empty()) {
      for (const auto& opt : selected_tmpl->descriptor.options) {
        if (opt.required && TrimWhitespace(draft->OptionValue(selected_tmpl->key, opt)).empty()) {
          validation_error = UseIdeFormat(StringVariant::Format(s::new_proj_err_required_fmt, opt.label),
                                          opt.label + " is required");
          break;
        }
      }
    }
  }

  auto request_dismiss = [runtime, ctx, creating = tmpl_snap.creating] {
    if (creating) {
      runtime->ProjectTemplates()->StopActiveCreation();
    }
    (void)ctx.Dismiss();
  };
  if (dismiss_hook) {
    *dismiss_hook = request_dismiss;
  }

  // Filter template list by search box.
  const std::string q_lower = LowerAscii(TrimWhitespace(draft->search_val.text));
  std::vector<const ResolvedProjectTemplate*> filtered;
  filtered.reserve(tmpl_snap.templates.size());
  for (const auto& t : tmpl_snap.templates) {
    if (!q_lower.empty()) {
      bool matched = LowerAscii(t.descriptor.name).find(q_lower) != std::string::npos ||
                     LowerAscii(t.descriptor.category).find(q_lower) != std::string::npos ||
                     LowerAscii(t.descriptor.description).find(q_lower) != std::string::npos ||
                     LowerAscii(t.provider_display_name).find(q_lower) != std::string::npos;
      if (!matched) {
        for (const auto& tag : t.descriptor.tags) {
          if (LowerAscii(tag).find(q_lower) != std::string::npos) {
            matched = true;
            break;
          }
        }
      }
      if (!matched) {
        continue;
      }
    }
    filtered.push_back(&t);
  }

  // Left pane: search + template list.
  std::vector<View> list_rows;
  if (tmpl_snap.loading && tmpl_snap.templates.empty()) {
    list_rows.push_back(
        Row {
          ProgressCircle().With(Frame{.width = 14.0F, .height = 14.0F}),
          Text(lbl_loading).Style(TextStyle{.font = Font::System(12.0F), .foreground = pal.muted_text}),
        }.With(Padding(EdgeInsets::Symmetric(10.0F, 14.0F)), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center))
    );
  } else if (filtered.empty()) {
    list_rows.push_back(
        Text(tmpl_snap.templates.empty() ? lbl_empty : lbl_no_matches)
            .Style(TextStyle{.font = Font::System(12.0F), .foreground = pal.muted_text})
            .With(Padding(EdgeInsets::Symmetric(10.0F, 14.0F)))
    );
  } else {
    for (const auto* t : filtered) {
      const bool is_sel = selected_tmpl && selected_tmpl->key == t->key;
      ResolvedProjectTemplate copy = *t;
      list_rows.push_back(TemplateListRow(runtime, std::move(copy), is_sel, [draft, bump, chosen = *t, creating = tmpl_snap.creating] {
        if (creating) {
          return;
        }
        draft->SelectTemplate(chosen);
        draft->showing_log = false;
        bump();
      }));
    }
  }

  View left_pane = Column {
    Row {
      TextField(draft->search_val)
          .Placeholder(search_ph)
          .OnChanged([draft, bump](const TextEditingValue& v) {
            draft->search_val = v;
            bump();
          })
          .With(Frame{.height = 28.0F}, Grow(), Enabled(!tmpl_snap.creating))
          .Key("new-proj-search"),
    }.With(Padding(EdgeInsets{.top = 10.0F, .right = 10.0F, .bottom = 6.0F, .left = 10.0F})),
    ScrollView(
        Column(std::move(list_rows))
            .With(Padding(EdgeInsets{.top = 2.0F, .right = 8.0F, .bottom = 10.0F, .left = 8.0F}), Spacing(3.0F),
                  CrossAlign(CrossAxisAlignment::Stretch))
    )
        .ScrollAxis(Axis::Vertical)
        .FillViewport()
        .With(Grow()),
  }.With(
      compact ? Frame{.height = 148.0F} : Frame{.width = 244.0F},
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.sidebar_bg}
  );

  // Helper rendering one dynamic ProjectTemplateOption control.
  auto render_option = [&](const ResolvedProjectTemplate& tmpl, const sdk::ProjectTemplateOption& opt) -> View {
    const std::string tkey = tmpl.key;
    const std::string oid = opt.id;
    const std::string cur_val = draft->OptionValue(tkey, opt);
    const std::string label_text = opt.required ? (opt.label + " *") : opt.label;

    switch (opt.kind) {
      case sdk::ProjectTemplateOptionKind::Bool: {
        const bool checked = ParseBoolValue(cur_val);
        return Row {
          Column {
            Text(label_text)
                .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium),
                                 .foreground = theme.colors.on_surface}),
            !opt.description.empty()
                ? View(Text(opt.description)
                           .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text}))
                : View{},
          }.With(Grow(), Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
          Switch(checked)
              .OnChanged([draft, bump, tkey, oid](bool next) {
                draft->scalar_options[tkey][oid] = next ? "true" : "false";
                bump();
              })
              .Key("new-proj-opt-" + oid),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center));
      }

      case sdk::ProjectTemplateOptionKind::Choice: {
        View ctrl;
        if (opt.choices.size() <= 3U && !opt.choices.empty()) {
          std::vector<View> chips;
          for (const auto& ch : opt.choices) {
            const bool active = (cur_val == ch.value);
            chips.push_back(
                Chip(ch.label.empty() ? ch.value : ch.label, active)
                    .OnChanged([draft, bump, tkey, oid, val = ch.value](bool) {
                      draft->scalar_options[tkey][oid] = val;
                      bump();
                    })
                    .Key("new-proj-opt-" + oid + "-" + ch.value)
            );
          }
          ctrl = Row(std::move(chips)).With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center));
        } else {
          ctrl = TemplateChoiceDropdown(cur_val, opt.choices, [draft, bump, tkey, oid](std::string val) {
                   draft->scalar_options[tkey][oid] = std::move(val);
                   bump();
                 }).Key("new-proj-opt-" + oid);
        }
        return Column {
          Text(label_text)
              .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::Medium),
                               .foreground = theme.colors.on_surface_variant}),
          std::move(ctrl),
          !opt.description.empty()
              ? View(Text(opt.description)
                         .Style(TextStyle{.font = Font::System(10.5F), .foreground = pal.muted_text}))
              : View{},
        }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch));
      }

      case sdk::ProjectTemplateOptionKind::MultiChoice: {
        const auto selected_set = SplitCommaSet(cur_val);
        std::vector<View> chips;
        for (const auto& ch : opt.choices) {
          const bool active = selected_set.contains(ch.value);
          chips.push_back(
              Chip(ch.label.empty() ? ch.value : ch.label, active)
                  .OnChanged([draft, bump, tkey, oid, choices = opt.choices, val = ch.value](bool next) {
                    auto cur_set = SplitCommaSet(draft->scalar_options[tkey][oid]);
                    if (next) {
                      cur_set.insert(val);
                    } else {
                      cur_set.erase(val);
                    }
                    draft->scalar_options[tkey][oid] = JoinOrderedSelection(choices, cur_set);
                    bump();
                  })
                  .Key("new-proj-opt-" + oid + "-" + ch.value)
          );
        }
        return Column {
          Text(label_text)
              .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::Medium),
                               .foreground = theme.colors.on_surface_variant}),
          Flow(std::move(chips)).With(Spacing(6.0F)),
          !opt.description.empty()
              ? View(Text(opt.description)
                         .Style(TextStyle{.font = Font::System(10.5F), .foreground = pal.muted_text}))
              : View{},
        }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Stretch));
      }

      case sdk::ProjectTemplateOptionKind::Text:
      default: {
        const TextEditingValue tv = draft->text_options[tkey][oid];
        return Column {
          Text(label_text)
              .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::Medium),
                               .foreground = theme.colors.on_surface_variant}),
          TextField(tv)
              .Placeholder(opt.description)
              .OnChanged([draft, bump, tkey, oid](const TextEditingValue& v) {
                draft->text_options[tkey][oid] = v;
                bump();
              })
              .With(Frame{.height = 28.0F})
              .Key("new-proj-opt-" + oid),
        }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch));
      }
    }
  };

  // Right pane: either streaming creation log or template configuration form.
  View right_pane;
  const bool in_log_mode = tmpl_snap.creating || draft->showing_log;
  if (in_log_mode) {
    std::string combined_log;
    for (std::size_t i = 0; i < tmpl_snap.log_lines.size(); ++i) {
      if (i > 0U) {
        combined_log.push_back('\n');
      }
      combined_log += tmpl_snap.log_lines[i];
    }
    if (combined_log.empty()) {
      combined_log = tmpl_snap.creating ? lbl_creating : tmpl_snap.status_message;
    }

    const bool failed = !tmpl_snap.creating && tmpl_snap.last_result && !tmpl_snap.last_result->succeeded;
    right_pane = Column {
      Row {
        tmpl_snap.creating ? View(ProgressCircle().With(Frame{.width = 14.0F, .height = 14.0F})) : View{},
        Text(tmpl_snap.creating
                 ? lbl_creating
                 : (failed ? UseIdeFormat(StringVariant::Format(s::new_proj_failed_msg_fmt,
                                                                tmpl_snap.last_result->error_message),
                                          "Failed: " + tmpl_snap.last_result->error_message)
                           : dlg_title))
            .Style(TextStyle{.font = Font::System(12.5F).WithWeight(FontWeight::SemiBold),
                             .foreground = failed ? theme.colors.error : theme.colors.on_surface})
            .LineLimit(2)
            .With(Grow()),
      }.With(Padding(EdgeInsets{.top = 14.0F, .right = 16.0F, .bottom = 10.0F, .left = 16.0F}), Spacing(8.0F),
             CrossAlign(CrossAxisAlignment::Center)),
      Divider(),
      SelectionArea(
          ScrollView(
              Text(std::move(combined_log))
                  .Style(TextStyle{.font = Font::Monospace(11.5F), .foreground = theme.colors.on_surface})
                  .With(Padding(EdgeInsets::All(14.0F)))
          )
              .ScrollAxis(Axis::Vertical)
              .FillViewport()
              .With(Grow())
      )
          .With(Grow(), Background{pal.sidebar_bg})
          .Key("new-proj-log-view"),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
  } else if (!selected_tmpl) {
    right_pane = Column {
      Spacer(),
      Text(tmpl_snap.loading ? lbl_loading : lbl_empty)
          .Style(TextStyle{.font = Font::System(12.5F), .foreground = pal.muted_text}),
      Spacer(),
    }.With(Grow(), Padding(20.0F), CrossAlign(CrossAxisAlignment::Center));
  } else {
    const auto& tmpl = *selected_tmpl;

    View header_icon;
    if (tmpl.plugin_icon) {
      header_icon = Image(*tmpl.plugin_icon).Fit(ImageFit::Contain).With(Frame{.width = 24.0F, .height = 24.0F});
    } else if (const auto vec = runtime->ResolveIcon(
                   !tmpl.descriptor.icon_id.empty() ? tmpl.descriptor.icon_id : "folder_plus", 20.0F)) {
      header_icon = Image(*vec).Tint(theme.colors.primary).With(Frame{.width = 20.0F, .height = 20.0F});
    }

    std::vector<View> basic_opts;
    std::vector<View> advanced_opts;
    for (const auto& opt : tmpl.descriptor.options) {
      if (opt.advanced) {
        advanced_opts.push_back(render_option(tmpl, opt));
      } else {
        basic_opts.push_back(render_option(tmpl, opt));
      }
    }

    View advanced_section;
    if (!advanced_opts.empty()) {
      const auto& disclosure = draft->advanced_expanded ? chev_down : chev_right;
      advanced_section = Column {
        Row {
          disclosure ? View(Image(*disclosure).Tint(pal.muted_text).With(Frame{.width = 12.0F, .height = 12.0F}))
                     : View{},
          Text(lbl_advanced)
              .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::SemiBold),
                               .foreground = theme.colors.on_surface_variant}),
          Spacer().With(Grow()),
        }.With(
            Frame{.height = 26.0F},
            Spacing(5.0F),
            CrossAlign(CrossAxisAlignment::Center),
            PointerCursor(PointerCursorKind::Hand)
        )
            .OnClick([draft, bump] {
              draft->advanced_expanded = !draft->advanced_expanded;
              bump();
            })
            .Key("new-proj-advanced-toggle"),
        draft->advanced_expanded
            ? View(Column(std::move(advanced_opts))
                       .With(Padding(EdgeInsets{.top = 6.0F, .right = 0.0F, .bottom = 2.0F, .left = 10.0F}),
                             Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)))
            : View{},
      }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch));
    }

    const std::string preview_line =
        !target_dir_display.empty()
            ? UseIdeFormat(StringVariant::Format(s::new_proj_target_preview_fmt, target_dir_display),
                           "Will create: " + target_dir_display)
            : std::string{};

    right_pane = ScrollView(
        Column {
          // Template summary header.
          Row {
            Row {
              std::move(header_icon),
            }.With(
                Frame{.width = 34.0F, .height = 34.0F},
                MainAlign(MainAxisAlignment::Center),
                CrossAlign(CrossAxisAlignment::Center),
                Background{WithAlpha(theme.colors.primary, dark ? 0.16F : 0.10F)},
                CornerRadius(8.0F)
            ),
            Column {
              Text(tmpl.descriptor.name)
                  .Style(TextStyle{.font = Font::System(14.0F).WithWeight(FontWeight::SemiBold),
                                   .foreground = theme.colors.on_surface})
                  .LineLimit(1),
              !tmpl.descriptor.description.empty()
                  ? View(Text(tmpl.descriptor.description)
                             .Style(TextStyle{.font = Font::System(11.5F), .foreground = pal.muted_text}))
                  : View{},
            }.With(Grow(), Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
          }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
          Divider(),
          // Project name.
          Column {
            Text(lbl_name)
                .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::Medium),
                                 .foreground = theme.colors.on_surface_variant}),
            TextField(draft->name_val)
                .Placeholder(lbl_name_ph)
                .OnChanged([draft, bump](const TextEditingValue& v) {
                  draft->name_val = v;
                  draft->name_user_edited = true;
                  bump();
                })
                .With(name_focus, Frame{.height = 30.0F})
                .Key("new-proj-name-input"),
          }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)),
          // Parent location + Browse button.
          Column {
            Text(lbl_loc)
                .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::Medium),
                                 .foreground = theme.colors.on_surface_variant}),
            Row {
              TextField(draft->location_val)
                  .Placeholder(lbl_loc_ph)
                  .OnChanged([draft, bump](const TextEditingValue& v) {
                    draft->location_val = v;
                    bump();
                  })
                  .With(Frame{.height = 30.0F}, Grow())
                  .Key("new-proj-location-input"),
              picker
                  ? View(Button(lbl_browse)
                             .With(Frame{.height = 30.0F}, CornerRadius(btn_radius))
                             .OnClick([picker, tasks, draft, bump] {
                               tasks.Launch([picker, draft, bump]() -> Task<void> {
                                 auto picked = co_await picker->OpenDirectoryAsync(false);
                                 if (picked.has_value()) {
                                   if (const auto as_file = picked->AsFile()) {
                                     draft->location_val = TextEditingValue{
                                         .text = std::filesystem::path(as_file->Path()).generic_string(),
                                     };
                                     bump();
                                   }
                                 }
                               });
                             })
                             .Key("new-proj-browse-btn"))
                  : View{},
            }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
            !preview_line.empty()
                ? View(Text(preview_line)
                           .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                           .LineLimit(1)
                           .Overflow(TextOverflow::MiddleEllipsis))
                : View{},
          }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)),
          !basic_opts.empty() ? Divider() : View{},
          !basic_opts.empty()
              ? View(Column(std::move(basic_opts)).With(Spacing(11.0F), CrossAlign(CrossAxisAlignment::Stretch)))
              : View{},
          std::move(advanced_section),
        }.With(Padding(EdgeInsets::Symmetric(18.0F, 14.0F)), Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch))
    )
        .ScrollAxis(Axis::Vertical)
        .FillViewport()
        .With(Grow());
  }

  View body_view;
  if (compact) {
    body_view = Column {
      std::move(left_pane),
      Divider(),
      std::move(right_pane),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
  } else {
    body_view = Row {
      std::move(left_pane),
      Divider().With(Frame{.width = 1.0F}),
      std::move(right_pane),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
  }

  const bool can_create = !tmpl_snap.creating && selected_tmpl != nullptr && validation_error.empty();
  auto start_create = [runtime, draft, bump, ctx, trimmed_name, trimmed_loc,
                       chosen_tmpl = selected_tmpl ? std::optional<ResolvedProjectTemplate>(*selected_tmpl)
                                                   : std::nullopt]() {
    if (!chosen_tmpl) {
      return;
    }
    const auto app_scope = detail::RuntimeInternal::AppTaskScope(*runtime);
    if (!app_scope) {
      return;
    }
    draft->showing_log = true;
    bump();

    sdk::CreateProjectRequest req;
    req.template_id = chosen_tmpl->descriptor.id;
    req.project_name = trimmed_name;
    req.parent_directory_uri = LocalPathToUri(std::filesystem::path(trimmed_loc).lexically_normal().string());
    req.option_values = draft->CollectOptionValues(*chosen_tmpl);

    const std::string tmpl_key = chosen_tmpl->key;
    const std::string parent_saved = trimmed_loc;
    app_scope->Launch([runtime, ctx, tmpl_key, req = std::move(req), parent_saved]() mutable -> Task<void> {
      const auto res = co_await runtime->ProjectTemplates()->CreateProjectAsync(tmpl_key, std::move(req));
      if (!res.succeeded) {
        co_return;
      }
      if (auto store = runtime->StateStore(); store && !parent_saved.empty()) {
        (void)co_await store->SetPreferenceAsync(kLastParentDirPrefKey, parent_saved);
      }
      (void)ctx.Dismiss();

      const std::string created_uri = res.created_directory_uri;
      const auto created_path_opt = UriToLocalPath(created_uri);
      const std::vector<std::string> open_uris = res.open_file_uris;
      const std::string proj_name = req.project_name;

      detail::RuntimeInternal::RequestWorkspaceSwitchGuard(*runtime, [runtime, created_uri, created_path_opt, open_uris,
                                                                      proj_name] {
        if (auto scope = detail::RuntimeInternal::AppTaskScope(*runtime)) {
          scope->Launch([runtime, created_uri, created_path_opt, open_uris, proj_name]() -> Task<void> {
            bool opened = false;
            if (created_path_opt) {
              auto r = co_await runtime->OpenLocalDirectoryAsync(*created_path_opt);
              opened = r.Succeeded();
            } else if (!created_uri.empty()) {
              auto resolved = co_await runtime->Vfs()->ResolveAsync(created_uri);
              if (resolved.Succeeded() && resolved.Value()) {
                auto r = co_await runtime->OpenWorkspaceFolderAsync(resolved.Value());
                opened = r.Succeeded();
              }
            }
            if (opened) {
              for (const auto& furi : open_uris) {
                if (!furi.empty()) {
                  (void)co_await runtime->Documents()->OpenUriAsync(furi);
                }
              }
              runtime->Workbench()->SetStatusMessage(
                  StringVariant::Format(::huxerui_ide::strings::new_proj_created_msg_fmt, proj_name), false);
            }
          });
        }
      });
    });
  };

  View footer_actions;
  if (tmpl_snap.creating) {
    footer_actions = Row {
      Button(lbl_stop)
          .With(Frame{.height = 30.0F}, CornerRadius(btn_radius))
          .OnClick([runtime] { runtime->ProjectTemplates()->StopActiveCreation(); })
          .Key("new-proj-stop-btn"),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
  } else if (draft->showing_log) {
    footer_actions = Row {
      Button(lbl_back)
          .With(Frame{.height = 30.0F}, CornerRadius(btn_radius))
          .OnClick([draft, bump] {
            draft->showing_log = false;
            bump();
          })
          .Key("new-proj-back-btn"),
      Button(lbl_cancel)
          .With(Frame{.height = 30.0F}, CornerRadius(btn_radius))
          .OnClick(request_dismiss)
          .Key("new-proj-cancel-btn"),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
  } else {
    footer_actions = Row {
      Button(lbl_cancel)
          .With(Frame{.height = 30.0F}, CornerRadius(btn_radius))
          .OnClick(request_dismiss)
          .Key("new-proj-cancel-btn"),
      Button(lbl_create)
          .With(
              Frame{.height = 30.0F},
              Enabled(can_create),
              Background{can_create ? theme.colors.primary : pal.hover_bg},
              Foreground(can_create ? theme.colors.on_primary : pal.muted_text),
              Border(Color::Transparent(), 0.0F),
              CornerRadius(btn_radius)
          )
          .OnClick(std::move(start_create))
          .Key("new-proj-create-btn"),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
  }

  return Column {
    // Modal header.
    Row {
      Text(dlg_title)
          .Style(TextStyle{.font = Font::System(14.0F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface})
          .With(Grow()),
      close_icon ? View(IconButton(*close_icon, lbl_cancel).OnClick(request_dismiss)) : View{},
    }.With(
        Frame{.height = 44.0F},
        Padding(EdgeInsets::Symmetric(16.0F, 0.0F)),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg}
    ),
    Divider(),
    std::move(body_view),
    Divider(),
    // Modal footer.
    Row {
      Text(in_log_mode ? std::string{} : validation_error)
          .Style(TextStyle{.font = Font::System(11.0F), .foreground = theme.colors.error})
          .LineLimit(1)
          .Overflow(TextOverflow::Ellipsis)
          .With(Grow()),
      std::move(footer_actions),
    }.With(
        Frame{.height = 50.0F},
        Padding(EdgeInsets::Symmetric(16.0F, 0.0F)),
        Spacing(8.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg}
    ),
  }.With(
      compact ? Frame{.width = 344.0F, .height = 520.0F} : Frame{.width = 760.0F, .height = 540.0F},
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.editor_bg},
      CornerRadius(card_radius),
      ClipChildren(),
      IdeCardOutline{
          .color = is_m3 ? pal.hairline : pal.strong_border,
          .width = 1.0F,
          .radius = card_radius,
      },
      Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.50F : 0.18F), .offset = {0.0F, 10.0F}, .blur_radius = 28.0F}
  ).Key("new-project-dialog");
}

} // namespace

void ShowNewProjectDialog(const DialogHandle& dialog, std::shared_ptr<IdeRuntime> runtime) {
  auto layer_id = std::make_shared<LayerId>();
  auto dismiss_hook = std::make_shared<std::function<void()>>();
  *layer_id = dialog.Show(
      DialogFactory([runtime = std::move(runtime), dismiss_hook](DialogContext ctx) -> View {
        return NewProjectDialogBody(runtime, std::move(ctx), dismiss_hook);
      }),
      DialogOptions{
          .dismiss_on_outside_press = true,
          .dismiss_on_cancel = true,
          .on_dismiss_request = [dialog, layer_id, dismiss_hook] {
            if (dismiss_hook && *dismiss_hook) {
              (*dismiss_hook)();
            } else {
              (void)dialog.Dismiss(*layer_id);
            }
          },
      }
  );
}

} // namespace huxerui::ide::ui
