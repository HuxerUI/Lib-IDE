#include "ui/internal_ui.h"
#include "core/runtime_internal.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include <algorithm>
#include <cctype>
#include <huxerui/huxerui.h>

namespace huxerui::ide::ui {
namespace {

bool ZoneAllowed(const PanelDescriptor& desc, PanelZone target) {
  if (desc.allowed_zones.empty()) {
    return true;
  }
  return std::find(desc.allowed_zones.begin(), desc.allowed_zones.end(), target) != desc.allowed_zones.end();
}

struct PanelPositionLabels {
  std::string move_left;
  std::string move_right;
  std::string move_bottom;
  std::string hide_panel;
};

PanelPositionLabels UsePanelPositionLabels() {
  namespace s = ::huxerui_ide::strings;
  return PanelPositionLabels{
      .move_left = UseIdeString(s::dock_move_left, "Move to Left Sidebar"),
      .move_right = UseIdeString(s::dock_move_right, "Move to Right Sidebar"),
      .move_bottom = UseIdeString(s::dock_move_bottom, "Move to Bottom Panel"),
      .hide_panel = UseIdeString(s::dock_hide_panel, "Hide Panel"),
  };
}

std::vector<MenuEntry> BuildPanelPositionMenu(const std::shared_ptr<WorkbenchController>& wb,
    const PanelRegistration& reg, PanelZone fallback_zone, const PanelPositionLabels& labels) {
  std::vector<MenuEntry> entries;
  const std::string id = reg.descriptor.id;
  const PanelZone current_zone = wb ? wb->EffectiveZone(id) : fallback_zone;
  if (ZoneAllowed(reg.descriptor, PanelZone::Left)) {
    entries.push_back(MakeIdeMenuItem("panel_left", labels.move_left,
                                      [wb, id] { (void)wb->MovePanelToZone(id, PanelZone::Left); },
                                      current_zone != PanelZone::Left)
                          .Checked(current_zone == PanelZone::Left));
  }
  if (ZoneAllowed(reg.descriptor, PanelZone::Right)) {
    entries.push_back(MakeIdeMenuItem("panel_right", labels.move_right,
                                      [wb, id] { (void)wb->MovePanelToZone(id, PanelZone::Right); },
                                      current_zone != PanelZone::Right)
                          .Checked(current_zone == PanelZone::Right));
  }
  if (ZoneAllowed(reg.descriptor, PanelZone::Bottom)) {
    entries.push_back(MakeIdeMenuItem("panel_bottom", labels.move_bottom,
                                      [wb, id] { (void)wb->MovePanelToZone(id, PanelZone::Bottom); },
                                      current_zone != PanelZone::Bottom)
                          .Checked(current_zone == PanelZone::Bottom));
  }
  entries.push_back(MenuSection{});
  entries.push_back(MakeIdeMenuItem("close", labels.hide_panel, [wb, current_zone] { wb->HideZone(current_zone); }));
  return entries;
}

View BuildInsetAccentRailTile(View icon_view, float rail_w, PanelZone zone, bool selected, bool is_hover, bool dark,
    const ThemeSpec& theme, const IdePalette& pal) {
  // Modern Classic IDE Activity Bar: subtle rounded tile with inset 3x16dp accent pill + dead-center icon.
  const float tile_w = std::min(36.0F, std::max(28.0F, rail_w - 10.0F));
  const Color tile_bg = selected ? WithAlpha(theme.colors.on_surface, dark ? 0.085F : 0.065F)
                                 : (is_hover ? pal.hover_bg : Color::Transparent());
  const HorizontalAlignment pill_side =
      (zone == PanelZone::Right) ? HorizontalAlignment::End : HorizontalAlignment::Start;

  View pill_layer = selected
      ? View(Stack {
          Column {}.With(
              Frame{.width = 3.0F, .height = 16.0F},
              Background{theme.colors.primary},
              CornerRadius(1.5F)
          ),
        }.With(Align(pill_side, VerticalAlignment::Center)))
      : View{};
  View icon_layer = Stack {
    std::move(icon_view),
  }.With(Align(HorizontalAlignment::Center, VerticalAlignment::Center));

  return Stack {
    std::move(icon_layer),
    std::move(pill_layer),
  }.With(
      Frame{.width = tile_w, .height = 34.0F},
      Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch),
      Background{tile_bg},
      CornerRadius(6.0F)
  );
}

[[huxerui::composable]]
View ActivityRailItem(std::shared_ptr<IdeRuntime> runtime, PanelRegistration reg, PanelZone zone, bool selected,
    std::size_t badge_count) {
  const auto wb = runtime->Workbench();
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto menu = UseMenu();
  const std::string panel_title = UseIdePanelTitle(reg);
  const auto icon = reg.descriptor.icon ? std::nullopt : runtime->ResolveIcon(reg.descriptor.icon_id, 17.0F);
  const bool is_hover = static_cast<bool>(hovered);
  const std::string id = reg.descriptor.id;
  const float rail_w = std::max(38.0F, wb_style.activity_rail_width);

  Color tint = (selected || is_hover) ? theme.colors.on_surface : theme.colors.on_surface_variant;
  if (wb_style.rail_chrome == IdeRailChrome::MaterialPill && selected) {
    tint = theme.colors.on_secondary_container;
  }

  View icon_core;
  if (reg.descriptor.icon) {
    // Render plugin-supplied brand vector/raster artwork untinted so gradients & strokes stay authentic.
    icon_core = Image(*reg.descriptor.icon).Fit(ImageFit::Contain).With(Frame{.width = 18.0F, .height = 18.0F});
  } else if (icon) {
    icon_core = Image(*icon).Tint(tint).With(Frame{.width = 17.0F, .height = 17.0F});
  } else {
    std::string monogram;
    if (!panel_title.empty()) {
      const auto first = static_cast<unsigned char>(panel_title[0]);
      if ((first & 0x80U) == 0U) {
        monogram = panel_title.substr(0, std::min<std::size_t>(2, panel_title.size()));
      } else {
        std::size_t len = 1;
        while (len < panel_title.size() && (static_cast<unsigned char>(panel_title[len]) & 0xC0U) == 0x80U) {
          ++len;
        }
        monogram = panel_title.substr(0, len);
      }
    }
    icon_core = Text(std::move(monogram))
                    .Style(TextStyle{.font = Font::System(11.0F).WithWeight(FontWeight::SemiBold), .foreground = tint});
  }

  View tile_body;
  if (wb_style.rail_chrome == IdeRailChrome::MaterialPill) {
    // True Material 3 NavigationRail indicator: compact 36x26dp stadium capsule centered inside the rail.
    // Note: store as View so the outer Row does not invoke Row(Row&&) move-elision!
    const Color pill_bg =
        selected ? theme.colors.secondary_container
                 : (is_hover ? WithAlpha(theme.colors.on_surface, dark ? 0.08F : 0.06F) : Color::Transparent());
    View pill = Row { std::move(icon_core) }.With(
        Frame{.width = 36.0F, .height = 26.0F},
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pill_bg},
        CornerRadius(13.0F)
    );
    tile_body = Row { std::move(pill) }.With(MainAlign(MainAxisAlignment::Center), CrossAlign(CrossAxisAlignment::Center));
  } else if (wb_style.rail_chrome == IdeRailChrome::EdgeAccentBar) {
    tile_body = Row {
      BuildInsetAccentRailTile(std::move(icon_core), rail_w, zone, selected, is_hover, dark, theme, pal),
    }.With(MainAlign(MainAxisAlignment::Center), CrossAlign(CrossAxisAlignment::Center));
  } else {
    // Studio / Floating Islands Neutral Elevated Silent Card.
    const Color pill_bg = selected ? pal.elevated_bg : (is_hover ? pal.hover_bg : Color::Transparent());
    const Color pill_border = selected ? pal.hairline : Color::Transparent();
    View pill = Row { std::move(icon_core) }.With(
        Frame{.width = 32.0F, .height = 32.0F},
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pill_bg},
        Border(pill_border, selected ? 1.0F : 0.0F),
        CornerRadius(8.0F)
    );
    if (selected) {
      pill = std::move(pill).With(Shadow{
          .color = dark ? Color::Rgb(0, 0, 0, 0.34F) : Color::Rgb(15, 23, 42, 0.08F),
          .offset = {0.0F, 1.0F},
          .blur_radius = dark ? 4.0F : 3.0F,
      });
    }
    tile_body = Row { std::move(pill) }.With(MainAlign(MainAxisAlignment::Center), CrossAlign(CrossAxisAlignment::Center));
  }

  View badge_overlay;
  if (badge_count > 0) {
    badge_overlay = Stack {
      Text(badge_count > 99 ? "99+" : std::to_string(badge_count))
          .Style(TextStyle{.font = Font::System(8.5F).WithWeight(FontWeight::Bold),
                           .foreground = theme.colors.on_primary})
          .LineLimit(1)
          .With(Padding(EdgeInsets::Symmetric(4.0F, 0.5F)),
                Background{theme.colors.primary},
                CornerRadius(7.0F)),
    }.With(
        Align(HorizontalAlignment::End, VerticalAlignment::End),
        Padding(EdgeInsets{.top = 0.0F, .right = 5.0F, .bottom = 2.0F, .left = 0.0F})
    );
  }

  const PanelPositionLabels pos_labels = UsePanelPositionLabels();

  View tile = Stack {
    std::move(tile_body),
    std::move(badge_overlay),
  }.With(
      Frame{.width = rail_w, .height = 38.0F},
      Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch),
      Indication{},
      PointerCursor(PointerCursorKind::Hand),
      Tooltip(panel_title)
  );

  return std::move(tile)
      .OnClick([wb, id] { wb->ShowPanel(id, true); })
      .On<ViewEvents::ContextMenuRequested>([menu, wb, reg, zone, pos_labels](Point pt) {
        menu.ShowAt(pt, BuildPanelPositionMenu(wb, reg, zone, pos_labels));
      })
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

[[huxerui::composable]]
View ActivityRailSettingsItem(std::shared_ptr<IdeRuntime> runtime, bool selected) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto settings_icon = ResolveIdeIcon("settings", 16.5F);
  if (!settings_icon) {
    return View{};
  }

  const bool is_hover = static_cast<bool>(hovered);
  Color tint = (selected || is_hover) ? theme.colors.on_surface : theme.colors.on_surface_variant;
  if (wb_style.rail_chrome == IdeRailChrome::MaterialPill && selected) {
    tint = theme.colors.on_secondary_container;
  }
  const float rail_w = std::max(38.0F, wb_style.activity_rail_width);
  View icon_view = Image(*settings_icon).Tint(tint).With(Frame{.width = 16.5F, .height = 16.5F});

  View inner;
  if (wb_style.rail_chrome == IdeRailChrome::MaterialPill) {
    const Color pill_bg =
        selected ? theme.colors.secondary_container
                 : (is_hover ? WithAlpha(theme.colors.on_surface, dark ? 0.08F : 0.06F) : Color::Transparent());
    inner = Row { std::move(icon_view) }.With(
        Frame{.width = 36.0F, .height = 26.0F},
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pill_bg},
        CornerRadius(13.0F)
    );
  } else if (wb_style.rail_chrome == IdeRailChrome::EdgeAccentBar) {
    inner = BuildInsetAccentRailTile(std::move(icon_view), rail_w, PanelZone::Left, selected, is_hover, dark, theme, pal);
  } else {
    const Color pill_bg = selected ? pal.elevated_bg : (is_hover ? pal.hover_bg : Color::Transparent());
    const Color pill_border = selected ? pal.hairline : Color::Transparent();
    View pill = Row { std::move(icon_view) }.With(
        Frame{.width = 32.0F, .height = 32.0F},
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pill_bg},
        Border(pill_border, selected ? 1.0F : 0.0F),
        CornerRadius(8.0F)
    );
    if (selected) {
      pill = std::move(pill).With(Shadow{
          .color = dark ? Color::Rgb(0, 0, 0, 0.34F) : Color::Rgb(15, 23, 42, 0.08F),
          .offset = {0.0F, 1.0F},
          .blur_radius = dark ? 4.0F : 3.0F,
      });
    }
    inner = std::move(pill);
  }

  return Row {
    std::move(inner),
  }.With(
      Frame{.width = rail_w, .height = 38.0F},
      MainAlign(MainAxisAlignment::Center),
      CrossAlign(CrossAxisAlignment::Center),
      Indication{},
      PointerCursor(PointerCursorKind::Hand),
      Tooltip(UseIdeString(::huxerui_ide::strings::common_settings, "Settings"))
  )
      .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.view.settings"); })
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

[[huxerui::composable]]
View BottomPanelTab(std::shared_ptr<WorkbenchController> wb, PanelRegistration reg, bool is_active) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto menu = UseMenu();
  const bool is_hover = static_cast<bool>(hovered);
  const std::string id = reg.descriptor.id;
  const std::string panel_title = UseIdePanelTitle(reg);
  const PanelPositionLabels pos_labels = UsePanelPositionLabels();

  View tab_view;
  if (wb_style.tab_chrome == IdeTabChrome::MaterialIndicator) {
    const Color fg = is_active ? theme.colors.primary : (is_hover ? theme.colors.on_surface : theme.colors.on_surface_variant);
    const Color bg = is_hover ? WithAlpha(theme.colors.primary, dark ? 0.10F : 0.07F) : Color::Transparent();
    tab_view = Column {
      Row {
        Text(panel_title)
            .Style(TextStyle{.font = Font::System(12.0F).WithWeight(is_active ? FontWeight::Medium : FontWeight::Regular),
                             .foreground = fg})
            .LineLimit(1),
      }.With(
          Grow(),
          Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
          CrossAlign(CrossAxisAlignment::Center)
      ),
      Stack {
        Column {}.With(
            Frame{.height = 2.5F},
            Background{is_active ? theme.colors.primary : Color::Transparent()},
            CornerRadius(1.25F)
        ),
      }.With(
          Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
          Align(HorizontalAlignment::Stretch, VerticalAlignment::Center)
      ),
    }.With(
        Frame{.height = 30.0F},
        CrossAlign(CrossAxisAlignment::Stretch),
        Background{bg},
        CornerRadius(4.0F),
        PointerCursor(PointerCursorKind::Hand)
    );
  } else if (wb_style.tab_chrome == IdeTabChrome::AttachedTopAccent) {
    const Color fg = (is_active || is_hover) ? theme.colors.on_surface : theme.colors.on_surface_variant;
    tab_view = Column {
      Row {
        Text(panel_title)
            .Style(TextStyle{.font = Font::System(12.0F).WithWeight(is_active ? FontWeight::SemiBold : FontWeight::Regular),
                             .foreground = fg})
            .LineLimit(1),
      }.With(
          Grow(),
          Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
          CrossAlign(CrossAxisAlignment::Center)
      ),
      Column {}.With(
          Frame{.height = 2.0F},
          Background{is_active ? theme.colors.primary : Color::Transparent()}
      ),
    }.With(
        Frame{.height = 30.0F},
        CrossAlign(CrossAxisAlignment::Stretch),
        Background{is_hover && !is_active ? pal.hover_bg : Color::Transparent()},
        PointerCursor(PointerCursorKind::Hand)
    );
  } else {
    const Color text_color = is_active ? theme.colors.on_surface
                                       : (is_hover ? theme.colors.on_surface : theme.colors.on_surface_variant);
    const Color pill_bg = is_active ? pal.elevated_bg : (is_hover ? pal.hover_bg : Color::Transparent());
    const Color pill_border = is_active ? pal.hairline : Color::Transparent();
    View pill = Row {
      Text(panel_title)
          .Style(TextStyle{.font = Font::System(12.0F).WithWeight(is_active ? FontWeight::SemiBold : FontWeight::Medium),
                           .foreground = text_color})
          .LineLimit(1),
    }.With(
        Frame{.height = 24.0F},
        Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pill_bg},
        Border(pill_border, is_active ? 1.0F : 0.0F),
        CornerRadius(6.0F),
        PointerCursor(PointerCursorKind::Hand)
    );
    if (is_active) {
      pill = std::move(pill).With(Shadow{
          .color = dark ? Color::Rgb(0, 0, 0, 0.24F) : Color::Rgb(15, 23, 42, 0.06F),
          .offset = {0.0F, 1.0F},
          .blur_radius = 2.0F,
      });
    }
    tab_view = std::move(pill);
  }

  return std::move(tab_view)
      .OnClick([wb, id] { wb->ShowPanel(id, false); })
      .On<ViewEvents::ContextMenuRequested>([menu, wb, reg, pos_labels](Point pt) {
        menu.ShowAt(pt, BuildPanelPositionMenu(wb, reg, PanelZone::Bottom, pos_labels));
      })
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

} // namespace

std::vector<PanelRegistration> PanelsForEffectiveZone(const std::shared_ptr<IdeRuntime>& runtime, PanelZone zone) {
  std::vector<PanelRegistration> out;
  if (!runtime) {
    return out;
  }
  const auto workbench = runtime->Workbench();
  for (auto& reg : runtime->Panels()->AllPanels()) {
    if (workbench->EffectiveZone(reg.descriptor.id) == zone) {
      out.push_back(std::move(reg));
    }
  }
  return out;
}

[[huxerui::composable]]
View LazyPanelSlot(std::shared_ptr<IdeRuntime> runtime, std::string panel_id, bool is_visible) {
  if (!runtime || !is_visible || panel_id.empty()) {
    return View{};
  }
  const auto reg = runtime->Panels()->Find(panel_id);
  if (!reg || !reg->factory) {
    return View{};
  }
  return reg->factory(runtime);
}

[[huxerui::composable]]
View ZoneActivityRail(std::shared_ptr<IdeRuntime> runtime, PanelZone zone) {
  const auto wb = runtime->Workbench();
  const std::uint64_t rev = runtime->Panels()->ObservableRevision();
  const std::uint64_t layout_rev = detail::WorkbenchInternal::ObservableLayoutRevision(*wb);
  (void)rev;
  (void)layout_rev;

  const auto panels = PanelsForEffectiveZone(runtime, zone);
  if (panels.empty()) {
    // Empty edge occupies strictly 0 px.
    return View{};
  }

  const bool visible = zone == PanelZone::Left
                           ? static_cast<bool>(detail::WorkbenchInternal::ObservableLeftVisible(*wb))
                           : (zone == PanelZone::Right ? static_cast<bool>(detail::WorkbenchInternal::ObservableRightVisible(*wb))
                                                       : static_cast<bool>(detail::WorkbenchInternal::ObservableBottomVisible(*wb)));
  const std::string active_id =
      zone == PanelZone::Left
          ? static_cast<std::string>(detail::WorkbenchInternal::ObservableActiveLeftPanel(*wb))
          : (zone == PanelZone::Right ? static_cast<std::string>(detail::WorkbenchInternal::ObservableActiveRightPanel(*wb))
                                      : static_cast<std::string>(detail::WorkbenchInternal::ObservableActiveBottomPanel(*wb)));
  const GitRepositorySummary git_status = runtime->Git()->ObservableStatus();
  const std::size_t git_dirty_count = git_status.is_repository ? git_status.changes.size() : 0U;

  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const float rail_w = std::max(36.0F, wb_style.activity_rail_width);

  std::vector<View> items;
  std::vector<View> bottom_utility_items;
  items.reserve(panels.size() + 3);
  for (const auto& reg : panels) {
    const bool selected = visible && active_id == reg.descriptor.id;
    const std::size_t badge = (reg.descriptor.id == "ide.git") ? git_dirty_count : 0U;
    View item = ActivityRailItem(runtime, reg, zone, selected, badge).Key("rail-" + reg.descriptor.id);
    if (zone == PanelZone::Left && reg.descriptor.rail_section == PanelRailSection::Utility) {
      bottom_utility_items.push_back(std::move(item));
    } else {
      items.push_back(std::move(item));
    }
  }

  if (zone == PanelZone::Left) {
    items.push_back(Spacer().With(Grow()));
    for (auto& util_item : bottom_utility_items) {
      items.push_back(std::move(util_item));
    }
    const std::string active_doc = runtime->Documents()->ObservableActiveUri();
    const bool settings_active = active_doc.starts_with("settings://");
    items.push_back(ActivityRailSettingsItem(runtime, settings_active).Key("rail-settings"));
  }

  View rail = Column(std::move(items)).With(
      Frame{.width = rail_w},
      Padding(EdgeInsets::Symmetric(0.0F, 4.0F)),
      Spacing(4.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{pal.rail_bg}
  );
  if (!wb_style.show_chrome_dividers) {
    return rail;
  }
  if (zone == PanelZone::Right) {
    return Row {
      Divider(Axis::Vertical),
      std::move(rail),
    }.With(CrossAlign(CrossAxisAlignment::Stretch));
  }
  return Row {
    std::move(rail),
    Divider(Axis::Vertical),
  }.With(CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View DockedPanelContainer(std::shared_ptr<IdeRuntime> runtime, PanelZone zone) {
  const auto wb = runtime->Workbench();
  const std::uint64_t rev = runtime->Panels()->ObservableRevision();
  const std::uint64_t layout_rev = detail::WorkbenchInternal::ObservableLayoutRevision(*wb);
  (void)rev;
  (void)layout_rev;

  const auto panels = PanelsForEffectiveZone(runtime, zone);
  if (panels.empty()) {
    return View{};
  }

  const bool visible = zone == PanelZone::Left
                           ? static_cast<bool>(detail::WorkbenchInternal::ObservableLeftVisible(*wb))
                           : (zone == PanelZone::Right ? static_cast<bool>(detail::WorkbenchInternal::ObservableRightVisible(*wb))
                                                       : static_cast<bool>(detail::WorkbenchInternal::ObservableBottomVisible(*wb)));
  if (!visible) {
    return View{};
  }

  std::string active_id =
      zone == PanelZone::Left
          ? static_cast<std::string>(detail::WorkbenchInternal::ObservableActiveLeftPanel(*wb))
          : (zone == PanelZone::Right ? static_cast<std::string>(detail::WorkbenchInternal::ObservableActiveRightPanel(*wb))
                                      : static_cast<std::string>(detail::WorkbenchInternal::ObservableActiveBottomPanel(*wb)));
  const PanelRegistration* active_reg = &panels.front();
  for (const auto& reg : panels) {
    if (reg.descriptor.id == active_id) {
      active_reg = &reg;
      break;
    }
  }
  active_id = active_reg->descriptor.id;
  const PanelRegistration active_copy = *active_reg;

  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto menu = UseMenu();
  const auto more_anchor = UseViewHandle();
  const auto more_icon = ResolveIdeIcon("ellipsis", 14.0F);
  const auto close_icon = ResolveIdeIcon("close", 14.0F);

  const bool is_bottom = (zone == PanelZone::Bottom);
  const float bottom_h = is_bottom ? static_cast<float>(detail::WorkbenchInternal::ObservableBottomHeightDp(*wb)) : 0.0F;
  const auto restored_bottom_h = UseState(220.0F);
  const auto vp = UseViewportClass();
  float max_bottom_h = (vp == ViewportClass::Medium) ? 420.0F : 480.0F;
  try {
    const float win_h = UseWindow().ClientSize().height;
    if (win_h > 300.0F) {
      const float cap = (vp == ViewportClass::Medium) ? 440.0F : 540.0F;
      max_bottom_h = std::clamp(win_h * 0.58F, 300.0F, cap);
    }
  } catch (...) {
  }
  const bool bottom_maximized = is_bottom && bottom_h >= max_bottom_h - 32.0F;
  const auto max_icon = ResolveIdeIcon(bottom_maximized ? "minimize" : "maximize", 13.5F);

  const PanelPositionLabels pos_labels = UsePanelPositionLabels();
  View max_btn;
  if (is_bottom && max_icon) {
    const std::string max_label =
        bottom_maximized ? UseIdeString(::huxerui_ide::strings::dock_restore_size, "Restore Panel Size")
                         : UseIdeString(::huxerui_ide::strings::dock_maximize_size, "Maximize Panel Size");
    max_btn = IconButton(*max_icon, max_label)
                  .With(Tooltip(max_label))
                  .OnClick([wb, bottom_maximized, bottom_h, restored_bottom_h, max_bottom_h] {
                    if (bottom_maximized) {
                      const float target = std::clamp(static_cast<float>(restored_bottom_h), 140.0F, max_bottom_h - 60.0F);
                      wb->SetZoneExtentDp(PanelZone::Bottom, target);
                    } else {
                      if (bottom_h >= 120.0F && bottom_h < max_bottom_h - 32.0F) {
                        restored_bottom_h = bottom_h;
                      }
                      wb->SetZoneExtentDp(PanelZone::Bottom, max_bottom_h);
                    }
                  });
  }

  const std::string more_key = zone == PanelZone::Left
                                   ? "panel-more-left"
                                   : (zone == PanelZone::Right ? "panel-more-right" : "panel-more-bottom");
  View more_btn;
  if (more_icon) {
    more_btn = IconButton(*more_icon, UseIdeString(::huxerui_ide::strings::dock_panel_position, "Panel Position"))
                   .With(more_anchor,
                         Tooltip(UseIdeString(::huxerui_ide::strings::dock_panel_position_options,
                                              "Panel Position & Options")))
                   .OnClick([menu, more_anchor, wb, active_copy, zone, pos_labels] {
                     menu.Show(more_anchor, BuildPanelPositionMenu(wb, active_copy, zone, pos_labels),
                               MenuOptions{.placement = AnchorPlacement{AnchorSide::Below, AnchorAlignment::End}});
                   })
                   .Key(more_key);
  }

  const std::string hide_label = UseIdeString(::huxerui_ide::strings::dock_hide_panel, "Hide Panel");
  View close_btn = close_icon
                       ? View(IconButton(*close_icon, hide_label)
                                  .With(Tooltip(hide_label))
                                  .OnClick([wb, zone] { wb->HideZone(zone); }))
                       : View(Button("×").OnClick([wb, zone] { wb->HideZone(zone); }));

  View header_left;
  if (is_bottom) {
    std::vector<View> tabs;
    tabs.reserve(panels.size());
    for (const auto& reg : panels) {
      tabs.push_back(BottomPanelTab(wb, reg, reg.descriptor.id == active_id).Key("tab-" + reg.descriptor.id));
    }
    header_left = Row(std::move(tabs)).With(Spacing(4.0F), Grow(), CrossAlign(CrossAxisAlignment::Center));
  } else {
    header_left = Text(UseIdePanelTitle(active_copy))
                      .Style(TextStyle{.font = Font::System(12.5F).WithWeight(FontWeight::SemiBold),
                                       .foreground = theme.colors.on_surface})
                      .LineLimit(1)
                      .With(Grow());
  }

  // Panel surface adapts cleanly between classic flat (radius 0) and Floating Islands (radius > 0).
  View panel = Column {
    Row {
      std::move(header_left),
      std::move(max_btn),
      std::move(more_btn),
      std::move(close_btn),
    }.With(
        Frame{.height = is_bottom ? 34.0F : 36.0F},
        Padding(EdgeInsets{.top = 0.0F, .right = 8.0F, .bottom = 0.0F, .left = 12.0F}),
        Spacing(2.0F),
        CrossAlign(CrossAxisAlignment::Center)
    ).On<ViewEvents::ContextMenuRequested>([menu, wb, active_copy, zone, pos_labels](Point pt) {
      menu.ShowAt(pt, BuildPanelPositionMenu(wb, active_copy, zone, pos_labels));
    }),
    Divider(),
    Column {
      LazyPanelSlot(runtime, active_id, true).Key("panel-content-" + active_id),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
  }.With(
      Grow(),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.sidebar_bg}
  );

  if (wb_style.panel_corner_radius > 0.0F) {
    panel = std::move(panel).With(
        CornerRadius(wb_style.panel_corner_radius),
        ClipChildren()
    );
    if (wb_style.control_chrome != IdeControlChrome::MaterialTonal) {
      panel = std::move(panel).With(IdeCardOutline{
          .color = pal.hairline,
          .width = 1.0F,
          .radius = wb_style.panel_corner_radius,
      });
    }
  }
  if (wb_style.panel_shadow.has_value()) {
    panel = std::move(panel).With(*wb_style.panel_shadow);
  }
  return panel;
}

[[huxerui::composable]]
View MobileDrawerContent(std::shared_ptr<IdeRuntime> runtime) {
  const auto wb = runtime->Workbench();
  const std::uint64_t panel_rev = runtime->Panels()->ObservableRevision();
  const std::uint64_t layout_rev = detail::WorkbenchInternal::ObservableLayoutRevision(*wb);
  (void)panel_rev;
  (void)layout_rev;
  const bool open = detail::WorkbenchInternal::ObservableCompactDrawerOpen(*wb);
  if (!open) {
    return View{};
  }
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto all_panels = runtime->Panels()->AllPanels();
  std::string active_id = static_cast<std::string>(detail::WorkbenchInternal::ObservableActiveLeftPanel(*wb));
  if (active_id.empty() && !all_panels.empty()) {
    active_id = all_panels.front().descriptor.id;
  }

  std::vector<View> selector;
  for (const auto& reg : all_panels) {
    if (wb->EffectiveZone(reg.descriptor.id) == PanelZone::Bottom) {
      continue;
    }
    const std::string id = reg.descriptor.id;
    const bool selected = (id == active_id);
    selector.push_back(
        Chip(UseIdePanelTitle(reg), selected)
            .OnChanged([wb, id](bool) { wb->SetActivePanelInZone(PanelZone::Left, id); })
            .Key("drawer-chip-" + id)
    );
  }

  const auto close_icon = ResolveIdeIcon("close", 15.0F);

  return Column {
    Row {
      Text(runtime->Options().app_name)
          .Style(TextStyle{.font = Font::System(14.0F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface})
          .With(Grow()),
      close_icon ? View(IconButton(*close_icon, UseIdeString(::huxerui_ide::strings::dock_close_drawer, "Close Drawer"))
                            .OnClick([wb] { wb->SetCompactDrawerOpen(false); }))
                 : View(Button(UseIdeString(::huxerui_ide::strings::common_close, "Close"))
                            .OnClick([wb] { wb->SetCompactDrawerOpen(false); })),
    }.With(
        Frame{.height = 42.0F},
        Padding(EdgeInsets::Symmetric(12.0F, 0.0F)),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg}
    ),
    Divider(),
    selector.empty()
        ? View{}
        : View(Flow(std::move(selector))
                   .With(Padding(EdgeInsets::Symmetric(10.0F, 8.0F)), Spacing(6.0F))),
    selector.empty() ? View{} : View(Divider()),
    active_id.empty()
        ? View(Column {
            Text(UseIdeString(::huxerui_ide::strings::dock_no_side_panels, "No side panels registered yet."))
                .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant}),
          }.With(Padding(theme.spacing.medium)))
        : View(Column {
            LazyPanelSlot(runtime, active_id, true).Key("drawer-slot-" + active_id),
          }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch))),
  }.With(
      SafeAreaPadding(),
      Grow(),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.sidebar_bg}
  );
}

} // namespace huxerui::ide::ui
