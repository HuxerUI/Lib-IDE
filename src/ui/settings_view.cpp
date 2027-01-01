#include "core/runtime_internal.h"
#include "ui/internal_ui.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include <cctype>
#include <cmath>
#include <iomanip>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <huxerui/huxerui.h>

namespace huxerui::ide::ui {
namespace {

std::string FormatRangeTooltip(const SettingDescriptor& desc) {
  if (!std::isfinite(desc.min_value) || !std::isfinite(desc.max_value) || desc.max_value <= desc.min_value) {
    return {};
  }
  auto fmt_num = [&](double v) {
    std::ostringstream oss;
    if (desc.kind == SettingKind::Int || std::abs(v - std::round(v)) < 1e-4) {
      oss << static_cast<std::int64_t>(std::llround(v));
    } else {
      oss << std::fixed << std::setprecision(desc.step < 0.1 ? 2 : 1) << v;
    }
    return oss.str();
  };
  std::string tip = fmt_num(desc.min_value) + " – " + fmt_num(desc.max_value);
  if (!desc.unit.empty()) {
    tip += " " + desc.unit;
  }
  return tip;
}

[[huxerui::composable]]
View SettingsToolbarButton(std::string label, bool active, std::string tooltip, std::function<void()> on_click) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const float radius = is_m3 ? 14.0F : (is_flat ? 4.0F : 6.0F);

  const Color bg = active
                       ? (is_m3 ? theme.colors.secondary_container
                                : WithAlpha(theme.colors.primary, dark ? 0.20F : 0.11F))
                       : (static_cast<bool>(hovered) ? pal.hover_bg : (is_m3 ? Color::Transparent() : pal.elevated_bg));
  const Color border_c = active
                             ? (is_m3 ? Color::Transparent() : WithAlpha(theme.colors.primary, dark ? 0.45F : 0.35F))
                             : pal.strong_border;
  const Color fg = active
                       ? (is_m3 ? theme.colors.on_secondary_container : theme.colors.primary)
                       : theme.colors.on_surface;

  View btn = Row {
    Text(std::move(label))
        .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium), .foreground = fg})
        .LineLimit(1),
  }.With(
      Frame{.height = 28.0F},
      Padding(EdgeInsets::Symmetric(is_m3 ? 12.0F : 10.0F, 0.0F)),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      Border(border_c, (is_m3 && active) ? 0.0F : 1.0F),
      CornerRadius(radius),
      PointerCursor(PointerCursorKind::Hand)
  );
  if (!tooltip.empty()) {
    btn = std::move(btn).With(Tooltip(std::move(tooltip)));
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

[[huxerui::composable]]
View SettingsToolbarIconButton(VectorAsset icon, std::string tooltip, std::function<void()> on_click) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const Color fg = static_cast<bool>(hovered) ? theme.colors.on_surface : theme.colors.on_surface_variant;
  const Color bg = static_cast<bool>(hovered) ? pal.hover_bg : (is_m3 ? Color::Transparent() : pal.elevated_bg);

  return Row {
    Image(std::move(icon)).Tint(fg).With(Frame{.width = 13.5F, .height = 13.5F}),
  }.With(
      Frame{.width = 28.0F, .height = 28.0F},
      MainAlign(MainAxisAlignment::Center),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      Border(pal.strong_border, 1.0F),
      CornerRadius(is_m3 ? 14.0F : (is_flat ? 4.0F : 6.0F)),
      PointerCursor(PointerCursorKind::Hand),
      Tooltip(std::move(tooltip))
  )
      .OnClick(std::move(on_click))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

struct SettingsNavNode final {
  std::string key;
  std::string label;
  std::string category;
  std::optional<StringVariant> subcategory;
  std::string icon_id;
  std::size_t count = 0;
  std::size_t modified_count = 0;
  bool is_subcategory = false;
  std::vector<std::shared_ptr<SettingsNavNode>> children;
};

[[huxerui::composable]]
View SettingsNavRow(const std::shared_ptr<SettingsNavNode>& node, bool selected) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const auto icon = !node->icon_id.empty() ? ResolveIdeIcon(node->icon_id, 13.5F) : std::nullopt;

  const Color icon_fg = selected
                            ? (is_m3 ? theme.colors.on_secondary_container : theme.colors.primary)
                            : theme.colors.on_surface_variant;
  const Color text_fg = selected
                            ? (is_m3 ? theme.colors.on_secondary_container : theme.colors.on_surface)
                            : theme.colors.on_surface_variant;

  return Row {
    icon ? View(Image(*icon).Tint(icon_fg).With(Frame{.width = 13.5F, .height = 13.5F})) : View{},
    Text(node->label)
        .Style(TextStyle{.font = Font::System(node->is_subcategory ? 11.5F : 12.0F)
                                     .WithWeight(selected ? FontWeight::SemiBold : FontWeight::Regular),
                         .foreground = text_fg})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Grow()),
    node->modified_count > 0
        ? View(Column {}.With(Frame{.width = 6.0F, .height = 6.0F},
                              Background{theme.colors.primary},
                              CornerRadius(3.0F)))
        : View{},
    node->count > 0
        ? View(Text(std::to_string(node->count))
                   .Style(TextStyle{.font = Font::Monospace(10.0F), .foreground = pal.muted_text})
                   .LineLimit(1))
        : View{},
  }.With(
      Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Center)
  );
}

[[huxerui::composable]]
View SettingRowCardImpl(std::shared_ptr<SettingsRegistry> registry, SettingDescriptor desc, bool show_plugin_badge,
    SettingTarget target) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const auto menu = UseMenu();
  const auto enum_anchor = UseViewHandle();

  const std::optional<SettingValue> current_opt = registry->Get(desc.id, target);
  const SettingValue current = current_opt.value_or(desc.default_value);
  const bool modified = registry->IsModified(desc.id, target);
  const bool also_in_workspace =
      target == SettingTarget::User && registry->HasWorkspaceScope() &&
      registry->HasOverride(desc.id, SettingTarget::Workspace);
  const bool inherited_from_user =
      target == SettingTarget::Workspace && !modified && registry->HasOverride(desc.id, SettingTarget::User);
  const std::string id = desc.id;

  // Build type-appropriate native control.
  View control;
  switch (desc.kind) {
    case SettingKind::Bool: {
      const bool checked = std::holds_alternative<bool>(current) ? std::get<bool>(current) : false;
      control = Switch(checked).OnChanged([registry, id, target](bool next) {
        (void)registry->Set(id, SettingValue{next}, target);
      });
      break;
    }
    case SettingKind::Int:
    case SettingKind::Float: {
      const bool is_int = (desc.kind == SettingKind::Int);
      double val = 0.0;
      if (is_int) {
        val = std::holds_alternative<std::int64_t>(current) ? static_cast<double>(std::get<std::int64_t>(current))
                                                            : 0.0;
      } else {
        val = std::holds_alternative<double>(current) ? std::get<double>(current) : 0.0;
      }
      if (!std::isfinite(val)) {
        val = 0.0;
      }
      const double step = (std::isfinite(desc.step) && desc.step > 0.0) ? desc.step : 1.0;
      unsigned int decimals = 0U;
      if (!is_int) {
        const double frac = std::abs(step - std::round(step));
        decimals = (frac < 1e-6) ? 1U : ((std::abs(step * 10.0 - std::round(step * 10.0)) < 1e-6) ? 1U : 2U);
      }
      SpinBox spin = SpinBox(val)
                         .Step(step)
                         .Decimals(decimals)
                         .Align(TextAlign::Trailing)
                         .ButtonPlacement(SpinBoxButtonPlacement::Compact)
                         .OnChanged([registry, id, target, is_int](double next) {
                           if (!std::isfinite(next)) {
                             return;
                           }
                           if (is_int) {
                             (void)registry->Set(id, SettingValue{static_cast<std::int64_t>(std::llround(next))},
                                                 target);
                           } else {
                             const double rounded = std::round(next * 1000.0) / 1000.0;
                             (void)registry->Set(id, SettingValue{rounded}, target);
                           }
                         });
      if (std::isfinite(desc.min_value) && std::isfinite(desc.max_value) && desc.max_value > desc.min_value) {
        spin = std::move(spin).Range(desc.min_value, desc.max_value);
      }
      if (!desc.unit.empty()) {
        spin = std::move(spin).Suffix(" " + desc.unit);
      }
      control = WithOptionalTooltip(std::move(spin).With(Frame{.width = 136.0F}), FormatRangeTooltip(desc));
      break;
    }
    case SettingKind::Enum: {
      const std::string cur_val = std::holds_alternative<std::string>(current) ? std::get<std::string>(current) : std::string{};
      struct ResolvedEnumOption {
        std::string value;
        std::string label;
      };
      std::vector<ResolvedEnumOption> localized_opts;
      localized_opts.reserve(desc.enum_options.size());
      for (const auto& opt : desc.enum_options) {
        localized_opts.push_back(ResolvedEnumOption{
            .value = opt.value,
            .label = UseIdeText(opt.label, opt.value),
        });
      }
      if (localized_opts.size() <= 3 && !localized_opts.empty()) {
        std::vector<View> opts;
        for (const auto& opt : localized_opts) {
          const bool active = (opt.value == cur_val);
          const std::string v = opt.value;
          opts.push_back(
              Chip(opt.label, active)
                  .OnChanged([registry, id, target, v](bool) { (void)registry->Set(id, SettingValue{v}, target); })
                  .Key("enum-" + id + "-" + opt.value)
          );
        }
        control = Row(std::move(opts)).With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center));
      } else {
        std::string cur_label = cur_val;
        for (const auto& opt : localized_opts) {
          if (opt.value == cur_val) {
            cur_label = opt.label;
            break;
          }
        }
        const auto chev = ResolveIdeIcon("chevron_down", 12.0F);
        control = Row {
          Text(cur_label)
              .Style(TextStyle{.font = Font::System(11.5F), .foreground = theme.colors.on_surface})
              .LineLimit(1),
          chev ? View(Image(*chev).Tint(pal.muted_text).With(Frame{.width = 12.0F, .height = 12.0F})) : View{},
        }.With(
            enum_anchor,
            Frame{.width = 204.0F, .height = 26.0F},
            Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
            Spacing(8.0F),
            MainAlign(MainAxisAlignment::SpaceBetween),
            CrossAlign(CrossAxisAlignment::Center),
            Background{pal.input_bg},
            Border(pal.strong_border, 1.0F),
            CornerRadius(is_m3 ? 13.0F : (is_flat ? 4.0F : 5.0F)),
            PointerCursor(PointerCursorKind::Hand)
        ).OnClick([registry, id, target, options = std::move(localized_opts), cur_val, menu, enum_anchor] {
          std::vector<MenuEntry> entries;
          for (const auto& opt : options) {
            const std::string v = opt.value;
            entries.push_back(
                MenuItem(opt.label, [registry, id, target, v] { (void)registry->Set(id, SettingValue{v}, target); })
                    .Checked(opt.value == cur_val));
          }
          menu.Show(enum_anchor, std::move(entries),
                    MenuOptions{.placement = AnchorPlacement{AnchorSide::Below, AnchorAlignment::End}});
        });
      }
      break;
    }
    case SettingKind::String: {
      const std::string cur_str = std::holds_alternative<std::string>(current) ? std::get<std::string>(current) : std::string{};
      auto val_state = UseState(TextEditingValue{.text = cur_str});
      if (val_state->text != cur_str) {
        val_state = TextEditingValue{.text = cur_str};
      }
      control = TextField(val_state)
                    .OnChanged([val_state, registry, id, target](const TextEditingValue& next) {
                      val_state = next;
                      (void)registry->Set(id, SettingValue{next.text}, target);
                    })
                    .With(Frame{.width = 210.0F});
      break;
    }
  }

  const auto reset_icon = ResolveIdeIcon("rotate_ccw", 12.5F);
  const std::string reset_tip = UseIdeString(::huxerui_ide::strings::settings_reset_to_default, "Reset to Default");
  const std::string loc_title = UseIdeText(desc.title, desc.id);
  const std::string loc_desc = UseIdeText(desc.description);
  const std::string also_ws_label =
      also_in_workspace ? UseIdeString(::huxerui_ide::strings::settings_also_in_workspace, "Also modified in Workspace")
                        : std::string{};
  const std::string inherited_label =
      inherited_from_user ? UseIdeString(::huxerui_ide::strings::settings_inherited_from_user, "Modified in User")
                          : std::string{};
  View reset_btn;
  if (modified && reset_icon) {
    reset_btn = IconButton(*reset_icon, reset_tip)
                    .With(Tooltip(reset_tip))
                    .OnClick([registry, id, target] { (void)registry->Reset(id, target); });
  } else {
    reset_btn = Column {}.With(Frame{.width = 24.0F, .height = 1.0F});
  }

  const auto clipboard = TryUseClipboard();
  std::shared_ptr<IdeRuntime> runtime_service;
  try {
    runtime_service = UseService<IdeRuntime>();
  } catch (...) {
  }

  return Row {
    // Subtle 2dp vertical modified indicator along left edge (VS Code / JetBrains convention).
    Column {}.With(
        Frame{.width = 2.0F, .height = 34.0F},
        Background{modified ? theme.colors.primary : Color::Transparent()},
        CornerRadius(1.0F)
    ),
    Column {
      Row {
        Text(loc_title)
            .Style(TextStyle{.font = Font::System(12.5F).WithWeight(FontWeight::Medium),
                             .foreground = theme.colors.on_surface})
            .LineLimit(1),
        show_plugin_badge && !desc.plugin_id.empty()
            ? View(Text("Plugin · " + desc.plugin_id)
                       .Style(TextStyle{.font = Font::System(10.0F).WithWeight(FontWeight::Medium),
                                        .foreground = theme.colors.primary})
                       .With(Padding(EdgeInsets::Symmetric(6.0F, 1.0F)),
                             Background{WithAlpha(theme.colors.primary, dark ? 0.16F : 0.10F)},
                             CornerRadius(4.0F)))
            : View{},
        also_in_workspace
            ? View(Text(also_ws_label)
                       .Style(TextStyle{.font = Font::System(10.0F).WithWeight(FontWeight::Medium),
                                        .foreground = pal.git_warning})
                       .With(Padding(EdgeInsets::Symmetric(6.0F, 1.0F)),
                             Background{WithAlpha(pal.git_warning, dark ? 0.16F : 0.10F)},
                             CornerRadius(4.0F))
                       .Key("ws-override-badge"))
            : View{},
        inherited_from_user
            ? View(Text(inherited_label)
                       .Style(TextStyle{.font = Font::System(10.0F).WithWeight(FontWeight::Medium),
                                        .foreground = pal.muted_text})
                       .With(Padding(EdgeInsets::Symmetric(6.0F, 1.0F)),
                             Background{pal.hover_bg},
                             CornerRadius(4.0F)))
            : View{},
        Text(desc.id)
            .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
            .LineLimit(1),
      }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
      !loc_desc.empty()
          ? View(Text(loc_desc)
                     .Style(TextStyle{.font = Font::System(11.5F), .foreground = theme.colors.on_surface_variant})
                     .LineLimit(2)
                     .Overflow(TextOverflow::Ellipsis)
                     .With(Tooltip(loc_desc)))
          : View{},
    }.With(Spacing(3.0F), Grow()),
    std::move(control),
    std::move(reset_btn),
  }.With(
      Padding(EdgeInsets{.top = 10.0F, .right = 12.0F, .bottom = 10.0F, .left = 8.0F}),
      Spacing(10.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{static_cast<bool>(hovered)
                     ? (dark ? Color::Rgb(255, 255, 255, 0.035F) : Color::Rgb(15, 23, 42, 0.028F))
                     : Color::Transparent()},
      CornerRadius(7.0F)
  ).On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
    if (ev.type == HoverEventType::Enter) {
      hovered = true;
    } else if (ev.type == HoverEventType::Leave) {
      hovered = false;
    }
  }).On<ViewEvents::ContextMenuRequested>([runtime_service, registry, menu, clipboard, id, target, modified,
                                           reset_tip](Point pt) {
    namespace s = ::huxerui_ide::strings;
    std::vector<MenuEntry> entries;
    entries.push_back(MakeIdeMenuItem(
        "copy",
        GetIdeString(runtime_service.get(), s::settings_copy_id, "Copy Setting ID"),
        [runtime_service, clipboard, id] { CopyTextWithFeedback(runtime_service, clipboard, id, "setting ID"); }));
    if (modified) {
      entries.push_back(MenuSection{});
      entries.push_back(MakeIdeMenuItem("rotate_ccw", reset_tip,
                                        [registry, id, target] { (void)registry->Reset(id, target); }));
    }
    menu.ShowAt(pt, std::move(entries));
  });
}

} // namespace

[[huxerui::composable]]
View SettingDescriptorRowView(std::shared_ptr<SettingsRegistry> registry, SettingDescriptor desc,
    bool show_plugin_badge, SettingTarget target) {
  return SettingRowCardImpl(std::move(registry), std::move(desc), show_plugin_badge, target);
}

[[huxerui::composable]]
View SettingsDocumentView(std::shared_ptr<IdeRuntime> runtime, std::string uri) {
  (void)uri;
  const auto registry = runtime->Settings();
  const std::uint64_t rev = registry->ObservableRevision();
  (void)rev;

  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto dialog = UseDialog();
  const bool compact = UseViewportClass() == ViewportClass::Compact;

  const auto cat_req = static_cast<detail::SettingsCategoryRequest>(
      detail::RuntimeInternal::ObservableSettingsCategoryRequest(*runtime));

  auto query = UseState(TextEditingValue{});
  auto modified_only = UseState(false);
  auto scope_state = UseState<SettingTarget>(SettingTarget::User);
  auto selected_cat = UseState<std::string>(std::string(cat_req.category)); // empty = All Settings
  auto selected_sub = UseState<std::optional<StringVariant>>(std::nullopt);
  auto sidebar_width = UseState(216.0F);
  auto expanded_cats = UseState<std::set<std::string, std::less<>>>([&] {
    std::set<std::string, std::less<>> init;
    if (!cat_req.category.empty()) {
      init.insert(cat_req.category);
    }
    return init;
  }());
  auto applied_cat_seq = UseState<std::uint64_t>(std::uint64_t{cat_req.seq});

  Lifecycle(
      [cat_req, applied_cat_seq, selected_cat, selected_sub, expanded_cats, query, scope_state] {
        if (cat_req.seq != static_cast<std::uint64_t>(applied_cat_seq)) {
          applied_cat_seq = cat_req.seq;
          if (!cat_req.category.empty()) {
            if (cat_req.category == "Keymap") {
              scope_state = SettingTarget::User;
            }
            selected_cat = cat_req.category;
            selected_sub = std::nullopt;
            auto next_exp = static_cast<std::set<std::string, std::less<>>>(expanded_cats);
            next_exp.insert(cat_req.category);
            expanded_cats = std::move(next_exp);
            query = TextEditingValue{};
          }
        }
      },
      cat_req.seq
  );

  namespace s = ::huxerui_ide::strings;
  const bool has_workspace = registry->HasWorkspaceScope();
  const SettingTarget active_target = has_workspace ? scope_state.Get() : SettingTarget::User;
  const auto categories = registry->Categories(active_target);
  std::map<std::string, StringVariant, std::less<>> cat_title_by_id;
  std::size_t total_descriptors_in_scope = 0;
  for (const auto& cat : categories) {
    cat_title_by_id[cat.id] = cat.title;
    total_descriptors_in_scope += cat.total_count;
  }
  auto resolve_cat_label = [&](const std::string& cat_id) -> std::string {
    if (const auto it = cat_title_by_id.find(cat_id); it != cat_title_by_id.end()) {
      return UseIdeText(it->second, cat_id);
    }
    return cat_id;
  };
  auto resolve_cat_default = [&](const std::string& cat_id) -> std::string {
    if (const auto it = cat_title_by_id.find(cat_id); it != cat_title_by_id.end()) {
      return GetIdeDefaultText(it->second);
    }
    return {};
  };
  auto resolve_sub_label = [&](const StringVariant& sub) -> std::string {
    if (sub == StringVariant{}) {
      return UseIdeString(s::setting_sub_general, "General");
    }
    return UseIdeText(sub);
  };
  auto resolve_sub_default = [&](const StringVariant& sub) -> std::string {
    if (sub == StringVariant{}) {
      return "General";
    }
    return GetIdeDefaultText(sub);
  };

  const std::size_t total_modified = registry->ModifiedCount(active_target);
  const std::string q_text = query->text;
  const bool mod_filter = modified_only;
  const std::string cur_cat = selected_cat;
  const std::optional<StringVariant> cur_sub = selected_sub;

  // Compute filtered settings list (matches both canonical English and localized display text).
  auto matched = registry->Search("", mod_filter, active_target);
  std::vector<SettingDescriptor> visible;
  visible.reserve(matched.size());
  std::string q_lower;
  q_lower.reserve(q_text.size());
  for (unsigned char ch : q_text) {
    q_lower.push_back(static_cast<char>(std::tolower(ch)));
  }
  auto contains_ci = [&](std::string_view hay) -> bool {
    if (q_lower.empty()) return true;
    std::string h;
    h.reserve(hay.size());
    for (unsigned char ch : hay) h.push_back(static_cast<char>(std::tolower(ch)));
    return h.find(q_lower) != std::string::npos;
  };
  for (auto& d : matched) {
    if (cur_cat == "Keymap" && d.category != "Keymap") {
      continue;
    }
    if (q_text.empty()) {
      if (!cur_cat.empty()) {
        if (d.category != cur_cat) continue;
        if (cur_sub.has_value() && d.subcategory != *cur_sub) continue;
      }
    } else {
      bool hit = contains_ci(d.id) ||
                 contains_ci(UseIdeText(d.title, d.id)) ||
                 contains_ci(GetIdeDefaultText(d.title)) ||
                 contains_ci(UseIdeText(d.description)) ||
                 contains_ci(GetIdeDefaultText(d.description)) ||
                 contains_ci(d.category) || contains_ci(d.plugin_id) ||
                 contains_ci(resolve_cat_label(d.category)) ||
                 contains_ci(resolve_cat_default(d.category)) ||
                 contains_ci(resolve_sub_label(d.subcategory)) ||
                 contains_ci(resolve_sub_default(d.subcategory));
      if (!hit) {
        for (const auto& kw : d.keywords) {
          if (contains_ci(kw)) {
            hit = true;
            break;
          }
        }
      }
      if (!hit) continue;
    }
    visible.push_back(std::move(d));
  }

  // Group visible settings by (category, subcategory).
  std::vector<View> setting_sections;
  bool has_last_section = false;
  std::string last_cat;
  StringVariant last_sub;
  std::size_t section_idx = 0;
  for (const auto& desc : visible) {
    if (!has_last_section || desc.category != last_cat || desc.subcategory != last_sub) {
      has_last_section = true;
      last_cat = desc.category;
      last_sub = desc.subcategory;
      const std::string sub_key = resolve_sub_default(desc.subcategory);
      setting_sections.push_back(
          Row {
            Text(resolve_cat_label(desc.category) + "  ›  " + resolve_sub_label(desc.subcategory))
                .Style(TextStyle{.font = Font::System(11.0F).WithWeight(FontWeight::SemiBold),
                                 .foreground = pal.muted_text})
                .With(Grow()),
          }.With(
              Padding(EdgeInsets{.top = setting_sections.empty() ? 4.0F : 16.0F,
                                 .right = 10.0F,
                                 .bottom = 4.0F,
                                 .left = 10.0F})
          ).Key("sec-" + desc.category + "-" + (sub_key.empty() ? std::to_string(section_idx) : sub_key))
      );
      ++section_idx;
      setting_sections.push_back(Divider());
    }
    setting_sections.push_back(
        SettingDescriptorRowView(registry, desc, true, active_target).Key("set-" + desc.id));
  }

  if (cur_cat == "Keymap" && active_target == SettingTarget::User) {
    setting_sections.push_back(KeymapSettingsSectionView(runtime, q_text, mod_filter));
  }

  if (setting_sections.empty()) {
    setting_sections.push_back(
        Column {
          Text(mod_filter
                   ? UseIdeString(s::settings_empty_modified, "No modified settings match your filter.")
                   : UseIdeString(s::settings_empty_search, "No settings match your search."))
              .Style(TextStyle{.font = Font::System(12.5F), .foreground = theme.colors.on_surface_variant}),
        }.With(Padding(EdgeInsets::Symmetric(16.0F, 28.0F)), CrossAlign(CrossAxisAlignment::Center))
    );
  }

  // Build hierarchical category tree for left sidebar using SDK TreeView.
  const auto expanded_set = static_cast<std::set<std::string, std::less<>>>(expanded_cats);
  std::vector<std::shared_ptr<SettingsNavNode>> nav_roots;
  {
    auto all_node = std::make_shared<SettingsNavNode>();
    all_node->key = "cat-all";
    all_node->label = UseIdeString(s::settings_all, "All Settings");
    all_node->icon_id = "settings";
    all_node->count = total_descriptors_in_scope;
    all_node->modified_count = total_modified;
    nav_roots.push_back(std::move(all_node));
  }
  for (const auto& cat : categories) {
    auto cat_node = std::make_shared<SettingsNavNode>();
    cat_node->key = "cat-" + cat.id;
    cat_node->label = UseIdeText(cat.title, cat.id);
    cat_node->category = cat.id;
    cat_node->icon_id = cat.icon_id.empty() ? std::string("sliders") : cat.icon_id;
    cat_node->count = cat.total_count;
    cat_node->modified_count = cat.modified_count;

    const bool has_subs = cat.subcategories.size() > 1 ||
                          (cat.subcategories.size() == 1 && cat.subcategories.front() != StringVariant{});
    if (has_subs) {
      for (std::size_t sub_idx = 0; sub_idx < cat.subcategories.size(); ++sub_idx) {
        const auto& sub = cat.subcategories[sub_idx];
        auto sub_node = std::make_shared<SettingsNavNode>();
        sub_node->key = "sub-" + cat.id + "-" + std::to_string(sub_idx);
        sub_node->label = resolve_sub_label(sub);
        sub_node->category = cat.id;
        sub_node->subcategory = sub;
        sub_node->is_subcategory = true;
        cat_node->children.push_back(std::move(sub_node));
      }
    }
    nav_roots.push_back(std::move(cat_node));
  }

  const auto search_icon = ResolveIdeIcon("search", 14.0F);
  const auto reset_icon = ResolveIdeIcon("rotate_ccw", 13.5F);
  std::size_t current_cat_modified = 0;
  if (!cur_cat.empty()) {
    for (const auto& cat : categories) {
      if (cat.id == cur_cat) {
        current_cat_modified = cat.modified_count;
        break;
      }
    }
  }

  const auto wb_style = UseIdeWorkbenchStyle();
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const float search_radius = is_m3 ? 14.0F : (is_flat ? 4.0F : 6.0F);

  const auto close_icon = ResolveIdeIcon("close", 12.5F);
  TextField search_field =
      TextField(query)
          .Placeholder(UseIdeString(s::settings_search_placeholder,
                                    "Search settings by name, key, category, or plugin..."))
          .OnChanged([query](const TextEditingValue& v) { query = v; });
  if (search_icon) {
    search_field = std::move(search_field).LeadingIcon(*search_icon);
  }
  if (!query->text.empty() && close_icon) {
    search_field = std::move(search_field)
                       .TrailingIcon(*close_icon, UseIdeString(s::common_clear, "Clear"))
                       .OnTrailingIconClick([query] { query = TextEditingValue{}; });
  }

  View search_bar_view = std::move(search_field)
                             .With(Frame{.height = 28.0F}, Grow(), CornerRadius(search_radius))
                             .On<ViewEvents::KeyIntercept>([query](const KeyEvent& ev) {
                               if (ev.type == KeyEventType::Down && ev.key == Key::Escape && !query->text.empty()) {
                                 query = TextEditingValue{};
                                 return true;
                               }
                               return false;
                             })
                             .Key("settings-search-input");

  const bool show_cat_reset = (!cur_cat.empty() && current_cat_modified > 0 && reset_icon.has_value());
  const std::string reset_all_title = UseIdeString(s::settings_reset_all_title, "Reset All Settings?");
  const std::string reset_all_body = UseIdeFormat(StringVariant::Format(s::settings_reset_all_body_fmt, total_modified),
      "Restore " + std::to_string(total_modified) + " modified setting(s) back to defaults?");
  const std::string reset_all_label = UseIdeString(s::settings_reset_all, "Reset All");
  const std::string cancel_label = UseIdeString(s::common_cancel, "Cancel");

  const std::size_t ws_modified = has_workspace ? registry->ModifiedCount(SettingTarget::Workspace) : 0U;

  // Unified 28dp height & matching curvature across the entire settings toolbar row.
  View toolbar_row = Row {
    std::move(search_bar_view),
    SettingsToolbarButton(
        total_modified > 0
            ? UseIdeFormat(StringVariant::Format(s::settings_modified_count_fmt, total_modified),
                           "Modified (" + std::to_string(total_modified) + ")")
            : UseIdeString(s::settings_modified, "Modified"),
        mod_filter,
        UseIdeString(s::settings_show_modified_tooltip, "Show Only Modified Settings"),
        [modified_only, mod_filter] { modified_only = !mod_filter; }
    ).Key("settings-filter-modified"),
    total_modified > 0
        ? SettingsToolbarButton(
              reset_all_label,
              false,
              UseIdeString(s::settings_reset_all_tooltip, "Reset All Settings to Default"),
              [registry, active_target, dialog, reset_all_title, reset_all_body, reset_all_label, cancel_label] {
                dialog.Show(
                    reset_all_title,
                    reset_all_body,
                    reset_all_label,
                    cancel_label,
                    [registry, active_target] { (void)registry->ResetAll(active_target); },
                    [] {}
                );
              }
          ).Key("settings-reset-all")
        : View{},
    show_cat_reset ? View(Divider(Axis::Vertical).With(Frame{.height = 16.0F})) : View{},
    show_cat_reset
        ? SettingsToolbarIconButton(
              *reset_icon,
              UseIdeFormat(StringVariant::Format(s::settings_reset_category_tooltip_fmt,
                                                 resolve_cat_label(cur_cat),
                                                 current_cat_modified),
                           "Reset \"" + cur_cat + "\" (" + std::to_string(current_cat_modified) + ") to Defaults"),
              [registry, cur_cat, active_target] { (void)registry->ResetCategory(cur_cat, active_target); }
          ).Key("settings-reset-category")
        : View{},
  }.With(
      Frame{.height = 46.0F},
      Padding(EdgeInsets::Symmetric(14.0F, 0.0F)),
      Spacing(8.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{pal.chrome_bg}
  );
  if (is_m3) {
    // Authentic Material 3 Search Bar: full pill tonal fill with zero bottom underline.
    TextFieldStyle m3_search = UseEnvironment<TextFieldStyle>();
    m3_search.variant = TextFieldVariant::Outlined;
    m3_search.outlined.background = pal.input_bg;
    m3_search.outlined.border = Color::Transparent();
    m3_search.outlined.hovered_border = WithAlpha(theme.colors.outline, 0.36F);
    m3_search.outlined.focused_border = theme.colors.primary;
    m3_search.outlined.corner_radii = CornerRadii{14.0F};
    m3_search.padding = EdgeInsets::Symmetric(12.0F, 4.0F);
    ThemeDefinition search_theme;
    search_theme.Set(std::move(m3_search));
    toolbar_row = Theme(std::move(search_theme), std::move(toolbar_row));
  }

  View scope_tab_bar;
  if (has_workspace) {
    const std::string user_lbl = UseIdeString(s::settings_scope_user, "User");
    const std::string ws_base = UseIdeString(s::settings_scope_workspace, "Workspace");
    const std::string ws_lbl = ws_modified > 0 ? (ws_base + " (" + std::to_string(ws_modified) + ")") : ws_base;
    const std::size_t active_tab_idx = (active_target == SettingTarget::Workspace) ? 1U : 0U;
    const std::string cfg_dir = runtime->Options().workspace_config_dir;
    const std::string ws_path_hint = (!compact && active_target == SettingTarget::Workspace && !cfg_dir.empty())
                                         ? (cfg_dir + "/settings.json")
                                         : std::string{};

    TabsStyle scope_tabs_style = UseEnvironment<TabsStyle>();
    scope_tabs_style.background = Color::Transparent();
    scope_tabs_style.label_style =
        TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium),
                  .foreground = theme.colors.on_surface_variant};
    scope_tabs_style.selected_label = theme.colors.primary;
    scope_tabs_style.indicator_style = TabIndicatorStyle::Underline;
    scope_tabs_style.indicator = theme.colors.primary;
    scope_tabs_style.indicator_height = 2.0F;
    scope_tabs_style.indicator_corner_radius = 1.0F;
    scope_tabs_style.item_padding = EdgeInsets::Symmetric(12.0F, 6.0F);
    scope_tabs_style.minimum_item_width = 56.0F;
    scope_tabs_style.minimum_height = 32.0F;
    ThemeDefinition tabs_theme;
    tabs_theme.Set(std::move(scope_tabs_style));

    scope_tab_bar = Row {
      Theme(
          std::move(tabs_theme),
          Tabs({StringVariant(user_lbl), StringVariant(ws_lbl)}, active_tab_idx)
              .OnChanged([scope_state, selected_cat, selected_sub](std::size_t idx) {
                const SettingTarget next = (idx == 1U) ? SettingTarget::Workspace : SettingTarget::User;
                scope_state = next;
                if (next == SettingTarget::Workspace && static_cast<std::string>(selected_cat) == "Keymap") {
                  selected_cat = std::string{};
                  selected_sub = std::nullopt;
                }
              })
              .Key("settings-scope-tabs")
      ),
      Spacer().With(Grow()),
      !ws_path_hint.empty()
          ? View(Text(ws_path_hint)
                     .Style(TextStyle{.font = Font::Monospace(11.0F), .foreground = pal.muted_text})
                     .LineLimit(1)
                     .With(
                         Padding(EdgeInsets::Symmetric(6.0F, 2.0F)),
                         CornerRadius(4.0F),
                         PointerCursor(PointerCursorKind::Hand),
                         Tooltip(UseIdeString(s::settings_open_file, "Open Workspace Settings File"))
                     )
                     .OnClick([runtime, ws_path_hint] {
                       const std::string ws_uri = runtime->Workspace()->Snapshot().active_folder_uri;
                       if (!ws_uri.empty()) {
                         std::string target = ws_uri;
                         if (target.back() != '/') target.push_back('/');
                         target += ws_path_hint;
                         if (auto scope = detail::RuntimeInternal::AppTaskScope(*runtime)) {
                           scope->Launch([runtime, target]() -> Task<void> {
                             (void)co_await runtime->Documents()->OpenUriAsync(target);
                           });
                         }
                       }
                     })
                     .Key("settings-scope-path-hint"))
          : View{},
    }.With(
        Frame{.height = 32.0F},
        Padding(EdgeInsets::Symmetric(14.0F, 0.0F)),
        Spacing(8.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg}
    ).Key("settings-scope-bar");
  }

  View header_bar = Column {
    std::move(toolbar_row),
    std::move(scope_tab_bar),
    Divider(),
  }.With(CrossAlign(CrossAxisAlignment::Stretch));

  View content_scroll = ScrollView(
                            Column {
                              Column(std::move(setting_sections))
                                  .With(Frame{.max_width = 820.0F},
                                        Padding(EdgeInsets::Symmetric(20.0F, 12.0F)),
                                        Spacing(2.0F),
                                        CrossAlign(CrossAxisAlignment::Stretch)),
                            }.With(CrossAlign(CrossAxisAlignment::Start))
                        ).With(Grow(), ScrollBar(), Background{pal.editor_bg});

  if (compact) {
    std::vector<View> chips;
    chips.push_back(Chip(UseIdeString(s::common_all, "All"), cur_cat.empty()).OnChanged([selected_cat, selected_sub](bool) {
      selected_cat = std::string{};
      selected_sub = std::nullopt;
    }));
    for (const auto& cat : categories) {
      const std::string cid = cat.id;
      chips.push_back(Chip(UseIdeText(cat.title, cid), cur_cat == cid).OnChanged([selected_cat, selected_sub, cid](bool) {
        selected_cat = cid;
        selected_sub = std::nullopt;
      }));
    }
    return Column {
      std::move(header_bar),
      ScrollView(Row(std::move(chips)).With(Padding(EdgeInsets::Symmetric(10.0F, 6.0F)), Spacing(6.0F)))
          .ScrollAxis(Axis::Horizontal)
          .With(Background{pal.sidebar_bg}),
      Divider(),
      std::move(content_scroll),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), Background{pal.editor_bg}).Key("settings-view");
  }

  const float nav_w = std::clamp(static_cast<float>(sidebar_width), 160.0F, 360.0F);

  return Column {
    std::move(header_bar),
    SplitLayout {
      Column {
        TreeView<std::shared_ptr<SettingsNavNode>>(
            std::move(nav_roots),
            [cur_cat, cur_sub](const std::shared_ptr<SettingsNavNode>& node) {
              const bool sel = (cur_cat == node->category && cur_sub == node->subcategory);
              return SettingsNavRow(node, sel).Key(node->key);
            },
            [expanded_set, cur_cat, cur_sub](const std::shared_ptr<SettingsNavNode>& node) {
              const bool expandable = !node->children.empty();
              return TreeItemInfo{
                  .label = node->label,
                  .expandable = expandable,
                  .expanded = expandable && expanded_set.contains(node->category),
                  .selected = (cur_cat == node->category && cur_sub == node->subcategory),
              };
            }
        )
            .Children([](const std::shared_ptr<SettingsNavNode>& node) { return node->children; })
            .OnExpandedChanged([expanded_cats, selected_cat, selected_sub](
                const std::shared_ptr<SettingsNavNode>& node, bool expanded) {
              if (!node || node->children.empty()) {
                return;
              }
              auto next = static_cast<std::set<std::string, std::less<>>>(expanded_cats);
              if (expanded) {
                next.insert(node->category);
              } else {
                next.erase(node->category);
                if (static_cast<std::string>(selected_cat) == node->category &&
                    static_cast<std::optional<StringVariant>>(selected_sub).has_value()) {
                  selected_sub = std::nullopt;
                }
              }
              expanded_cats = std::move(next);
            })
            .OnSelectionChanged([selected_cat, selected_sub, expanded_cats](
                                    const std::shared_ptr<SettingsNavNode>& node, bool selected) {
              if (!node || !selected) {
                return;
              }
              selected_cat = node->category;
              selected_sub = node->subcategory;
              if (!node->children.empty()) {
                auto next = static_cast<std::set<std::string, std::less<>>>(expanded_cats);
                if (next.insert(node->category).second) {
                  expanded_cats = std::move(next);
                }
              }
            })
            .ShowFocusIndicator(false)
            .ShowIndentGuides(false)
            .ItemExtent(is_m3 ? 30.0F : 27.0F)
            .ItemSpacing(2.0F)
            .ItemInset(8.0F)
            .Label(UseIdeString(s::settings_categories_label, "Settings Categories"))
            .With(Grow()),
      }.With(Frame{.width = nav_w, .min_width = 160.0F, .max_width = 360.0F},
             Padding(EdgeInsets::Symmetric(0.0F, 6.0F)),
             CrossAlign(CrossAxisAlignment::Stretch),
             Background{pal.sidebar_bg})
          .Key("settings-nav-pane"),
      std::move(content_scroll).Key("settings-content-pane"),
    }
        .Orientation(Axis::Horizontal)
        .ShowSeparators(true)
        .OnChanged([sidebar_width](const std::vector<SplitChange>& changes) {
          for (const auto& ch : changes) {
            if (ch.index == 0U && ch.frame.width.has_value()) {
              sidebar_width = std::clamp(*ch.frame.width, 160.0F, 360.0F);
            }
          }
        })
        .With(Grow()),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), Background{pal.editor_bg}).Key("settings-view");
}

} // namespace huxerui::ide::ui
