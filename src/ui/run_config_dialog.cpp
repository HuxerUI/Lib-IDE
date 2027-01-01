#include "ui/internal_ui.h"

#include "core/run_config_internal.h"
#include "core/runtime_internal.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include <huxerui/huxerui.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace huxerui::ide::ui {
namespace {

struct EnvRowDraft final {
  std::uint64_t row_id = 0;
  TextEditingValue key;
  TextEditingValue value;
};

struct RunConfigDialogDraft final {
  std::vector<RunConfiguration> initial_configs;
  std::vector<RunConfiguration> configs;
  std::string selected_id;
  std::uint64_t next_user_seq = 1;
  std::uint64_t next_env_row_id = 1;
  bool advanced_expanded = false;

  bool IsDirty() const { return configs != initial_configs; }

  // Per-selection form buffers so typing preserves caret and selection smoothly.
  std::string loaded_for_id;
  TextEditingValue name_val;
  TextEditingValue program_val;
  TextEditingValue args_val;
  TextEditingValue cwd_val;
  TextEditingValue pid_val;
  TextEditingValue process_name_val;
  TextEditingValue extra_dap_val;
  std::vector<EnvRowDraft> env_rows;

  RunConfiguration* FindSelected() {
    for (auto& cfg : configs) {
      if (cfg.id == selected_id) {
        return &cfg;
      }
    }
    return nullptr;
  }

  const RunConfiguration* FindSelected() const {
    for (const auto& cfg : configs) {
      if (cfg.id == selected_id) {
        return &cfg;
      }
    }
    return nullptr;
  }

  void LoadFieldsFromSelected() {
    loaded_for_id = selected_id;
    name_val = {};
    program_val = {};
    args_val = {};
    cwd_val = {};
    pid_val = {};
    process_name_val = {};
    extra_dap_val = {};
    env_rows.clear();

    const RunConfiguration* cfg = FindSelected();
    if (!cfg) {
      return;
    }
    name_val.text = cfg->name;
    extra_dap_val.text = cfg->extra_dap_json;

    auto load_env = [&](const std::map<std::string, std::string, std::less<>>& env) {
      for (const auto& [k, v] : env) {
        env_rows.push_back(EnvRowDraft{
            .row_id = next_env_row_id++,
            .key = TextEditingValue{.text = k},
            .value = TextEditingValue{.text = v},
        });
      }
    };

    if (const auto* t = std::get_if<ProjectTargetLaunch>(&cfg->launch)) {
      args_val.text = detail::JoinShellArguments(t->args);
      cwd_val.text = t->cwd;
      load_env(t->env);
    } else if (const auto* e = std::get_if<ExecutableLaunch>(&cfg->launch)) {
      program_val.text = e->program;
      args_val.text = detail::JoinShellArguments(e->args);
      cwd_val.text = e->cwd;
      load_env(e->env);
    } else if (const auto* a = std::get_if<AttachLaunch>(&cfg->launch)) {
      if (a->pid > 0) {
        pid_val.text = std::to_string(a->pid);
      }
      process_name_val.text = a->process_name;
    }
  }

  void MarkSelectedModifiedIfAuto() {
    if (RunConfiguration* cfg = FindSelected(); cfg && cfg->origin == RunConfigOrigin::AutoDetected) {
      cfg->origin = RunConfigOrigin::Modified;
    }
  }

  void FlushEnvRowsToSelected() {
    RunConfiguration* cfg = FindSelected();
    if (!cfg) {
      return;
    }
    std::map<std::string, std::string, std::less<>> rebuilt;
    for (const auto& row : env_rows) {
      if (!row.key.text.empty()) {
        rebuilt[row.key.text] = row.value.text;
      }
    }
    if (auto* t = std::get_if<ProjectTargetLaunch>(&cfg->launch)) {
      t->env = std::move(rebuilt);
    } else if (auto* e = std::get_if<ExecutableLaunch>(&cfg->launch)) {
      e->env = std::move(rebuilt);
    }
    MarkSelectedModifiedIfAuto();
  }
};

std::optional<std::int64_t> TryParseOptionalPositivePid(std::string_view raw) {
  std::size_t start = 0;
  while (start < raw.size() && std::isspace(static_cast<unsigned char>(raw[start]))) {
    ++start;
  }
  std::size_t end = raw.size();
  while (end > start && std::isspace(static_cast<unsigned char>(raw[end - 1]))) {
    --end;
  }
  const std::string_view trimmed = raw.substr(start, end - start);
  if (trimmed.empty()) {
    return std::int64_t{0};
  }
  std::int64_t value = 0;
  for (char c : trimmed) {
    if (c < '0' || c > '9') {
      return std::nullopt;
    }
    if (value > 900000000000000000LL) {
      return std::nullopt;
    }
    value = value * 10 + (c - '0');
  }
  if (value <= 0) {
    return std::nullopt;
  }
  return value;
}

const char* IconForRunConfig(const RunConfiguration& cfg) {
  if (cfg.IsAttach()) {
    return "bug";
  }
  if (cfg.IsExecutable()) {
    return "terminal";
  }
  if (const auto* t = std::get_if<ProjectTargetLaunch>(&cfg.launch)) {
    if (t->target_kind == "test") return "circle_check";
    if (t->target_kind == "service") return "globe";
  }
  return "play";
}

[[huxerui::composable]]
View FormFieldBlock(std::string label, View control) {
  const ThemeSpec& theme = UseTheme();
  return Column {
    Text(std::move(label))
        .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::Medium),
                         .foreground = theme.colors.on_surface_variant})
        .LineLimit(1),
    std::move(control),
  }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View DropdownTriggerButton(std::string label, ViewHandle anchor, std::function<void()> on_click, std::string key = {}) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const auto chev = ResolveIdeIcon("chevron_down", 12.0F);

  View btn = Row {
    Text(std::move(label))
        .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Grow()),
    chev ? View(Image(*chev).Tint(pal.muted_text).With(Frame{.width = 12.0F, .height = 12.0F})) : View{},
  }.With(
      anchor,
      Frame{.height = 30.0F},
      Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
      Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{static_cast<bool>(hovered) ? pal.hover_bg : pal.input_bg},
      Border(pal.strong_border, 1.0F),
      CornerRadius(is_m3 ? 8.0F : (is_flat ? 4.0F : 6.0F)),
      PointerCursor(PointerCursorKind::Hand)
  )
      .OnClick(std::move(on_click))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
  if (!key.empty()) {
    btn = std::move(btn).Key(std::move(key));
  }
  return btn;
}

[[huxerui::composable]]
View ConfigSidebarRow(const RunConfiguration& cfg, bool selected, std::string badge_text,
    std::function<void()> on_select) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;

  const Color bg = selected
                       ? (is_m3 ? theme.colors.secondary_container : pal.active_bg)
                       : (static_cast<bool>(hovered) ? pal.hover_bg : Color::Transparent());
  const Color fg = (selected && is_m3) ? theme.colors.on_secondary_container : theme.colors.on_surface;
  const Color icon_tint = selected ? (is_m3 ? fg : theme.colors.primary) : pal.muted_text;
  const auto icon = ResolveIdeIcon(IconForRunConfig(cfg), 13.0F);

  const std::string cfg_display = cfg.name.empty() ? cfg.id : cfg.name;
  return Row {
    icon ? View(Image(*icon).Tint(icon_tint).With(Frame{.width = 13.0F, .height = 13.0F})) : View{},
    Text(cfg_display)
        .Style(TextStyle{.font = Font::System(12.0F).WithWeight(selected ? FontWeight::SemiBold : FontWeight::Regular),
                         .foreground = fg})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Grow()),
    !badge_text.empty()
        ? View(Text(std::move(badge_text))
                   .Style(TextStyle{.font = Font::System(9.5F).WithWeight(FontWeight::Medium),
                                    .foreground = selected ? theme.colors.primary : pal.muted_text})
                   .LineLimit(1)
                   .With(Padding(EdgeInsets::Symmetric(5.0F, 1.0F)),
                         Background{WithAlpha(selected ? theme.colors.primary : theme.colors.on_surface,
                                              dark ? 0.16F : 0.08F)},
                         CornerRadius(4.0F)))
        : View{},
  }.With(
      Frame{.height = 28.0F},
      Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
      Spacing(7.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      CornerRadius(is_m3 ? 8.0F : (is_flat ? 4.0F : 6.0F)),
      PointerCursor(PointerCursorKind::Hand),
      Tooltip(cfg_display)
  )
      .Key("run-cfg-list-" + cfg.id)
      .OnClick(std::move(on_select))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

[[huxerui::composable]]
View RunConfigurationsDialogBody(std::shared_ptr<IdeRuntime> runtime, std::string initial_config_id,
    DialogContext ctx, std::shared_ptr<std::function<void()>> dismiss_hook) {
  namespace s = ::huxerui_ide::strings;
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const bool compact = UseViewportClass() == ViewportClass::Compact;
  const float card_radius = is_m3 ? 16.0F : (is_flat ? 6.0F : 12.0F);
  const float btn_radius = is_m3 ? 14.0F : (is_flat ? 4.0F : 6.0F);

  const ProjectServiceSnapshot snap = runtime->Projects()->Snapshot();
  const auto providers = runtime->Debug()->RegisteredProviders();

  auto draft_holder = UseState<std::shared_ptr<RunConfigDialogDraft>>(nullptr);
  auto rev = UseState<std::uint64_t>(0);
  auto sidebar_width = UseState(232.0F);
  auto form_scroll = UseScrollController();
  const auto menu = UseMenu();
  const auto confirm_dialog = UseDialog();
  const auto add_anchor = UseViewHandle();
  const auto compact_sel_anchor = UseViewHandle();
  const auto before_launch_anchor = UseViewHandle();
  const auto adapter_anchor = UseViewHandle();

  if (!draft_holder.Get()) {
    auto d = std::make_shared<RunConfigDialogDraft>();
    d->initial_configs = snap.run_configs;
    d->configs = snap.run_configs;
    for (const auto& c : d->configs) {
      if (const std::uint64_t seq = detail::ParseUserRunConfigSeq(c.id); seq >= d->next_user_seq) {
        d->next_user_seq = seq + 1;
      }
    }
    std::string initial = !initial_config_id.empty() ? initial_config_id : snap.active_run_config_id;
    bool found_initial = false;
    for (const auto& c : d->configs) {
      if (c.id == initial) {
        found_initial = true;
        break;
      }
    }
    if (found_initial) {
      d->selected_id = std::move(initial);
    } else if (!d->configs.empty()) {
      d->selected_id = d->configs.front().id;
    }
    d->LoadFieldsFromSelected();
    draft_holder = d;
  }

  const auto draft = draft_holder.Get();
  const std::uint64_t cur_rev = rev;
  (void)cur_rev;
  if (draft->loaded_for_id != draft->selected_id) {
    draft->LoadFieldsFromSelected();
  }
  auto bump = [rev] { rev = static_cast<std::uint64_t>(rev) + 1; };

  Lifecycle(
      [form_scroll, expanded = draft->advanced_expanded] {
        if (expanded && form_scroll.IsConnected()) {
          (void)form_scroll.ScrollTo(form_scroll.MaxOffset());
        }
      },
      draft->advanced_expanded
  );

  // Resolve localized UI strings once per render.
  const std::string dlg_title = UseIdeString(s::run_cfg_dialog_title, "Run / Debug Configurations");
  const std::string lbl_kind_target = UseIdeString(s::run_cfg_kind_target, "Project Target");
  const std::string lbl_kind_exec = UseIdeString(s::run_cfg_kind_executable, "Executable");
  const std::string lbl_kind_attach = UseIdeString(s::run_cfg_kind_attach, "Attach Debugger");
  const std::string lbl_add_tip = UseIdeString(s::run_cfg_add_tooltip, "Add Configuration");
  const std::string lbl_add_exec = UseIdeString(s::run_cfg_add_executable, "Custom Executable");
  const std::string lbl_add_attach = UseIdeString(s::run_cfg_add_attach, "Attach to Process");
  const std::string lbl_add_dup_target = UseIdeString(s::run_cfg_add_duplicate_target, "Duplicate Project Target");
  const std::string lbl_dup_tip = UseIdeString(s::run_cfg_duplicate_tooltip, "Duplicate Selected Configuration");
  const std::string lbl_del_tip = UseIdeString(s::run_cfg_delete_tooltip, "Delete Configuration");
  const std::string lbl_reset_tip = UseIdeString(s::run_cfg_reset_tooltip, "Reset to Project Default");
  const std::string lbl_reset_btn = UseIdeString(s::run_cfg_reset_btn, "Reset to Default");
  const std::string lbl_group_custom = UseIdeString(s::run_cfg_group_custom, "CUSTOM / MODIFIED");
  const std::string lbl_group_auto = UseIdeString(s::run_cfg_group_auto, "AUTO-DETECTED");
  const std::string lbl_badge_custom = UseIdeString(s::run_cfg_badge_custom, "Custom");
  const std::string lbl_badge_modified = UseIdeString(s::run_cfg_badge_modified, "Modified");
  const std::string lbl_badge_attach = UseIdeString(s::run_cfg_badge_attach, "Attach");
  const std::string lbl_empty_title = UseIdeString(s::run_cfg_empty_title, "No run configurations yet");
  const std::string lbl_empty_desc = UseIdeString(
      s::run_cfg_empty_desc,
      "Create a custom executable or process attach configuration to run and debug in any folder.");
  const std::string lbl_name = UseIdeString(s::run_cfg_field_name, "Name");
  const std::string ph_name = UseIdeString(s::run_cfg_field_name_placeholder, "Configuration name");
  const std::string lbl_base_target = UseIdeString(s::run_cfg_field_base_target, "Base Target");
  const std::string lbl_program = UseIdeString(s::run_cfg_field_program, "Program");
  const std::string ph_program =
      UseIdeString(s::run_cfg_field_program_placeholder, "Path to executable (e.g. ${workspaceFolder}/build/app)");
  const std::string lbl_before_launch = UseIdeString(s::run_cfg_field_before_launch, "Before Launch");
  const std::string lbl_bl_default = UseIdeString(s::run_cfg_before_launch_default, "Default");
  const std::string lbl_bl_none = UseIdeString(s::run_cfg_before_launch_none, "None (Skip Build)");
  const std::string lbl_args = UseIdeString(s::run_cfg_field_args, "Program Arguments");
  const std::string ph_args =
      UseIdeString(s::run_cfg_field_args_placeholder, "e.g. --port 8080 --msg \"hello world\"");
  const std::string lbl_cwd = UseIdeString(s::run_cfg_field_cwd, "Working Directory");
  const std::string ph_cwd = UseIdeString(s::run_cfg_field_cwd_placeholder, "${workspaceFolder}");
  const std::string lbl_env = UseIdeString(s::run_cfg_field_env, "Environment Variables");
  const std::string ph_env_k = UseIdeString(s::run_cfg_env_key_placeholder, "NAME");
  const std::string ph_env_v = UseIdeString(s::run_cfg_env_val_placeholder, "VALUE");
  const std::string lbl_env_add = UseIdeString(s::run_cfg_env_add, "Add Variable");
  const std::string lbl_stop_entry = UseIdeString(s::run_cfg_field_stop_on_entry, "Stop on Entry");
  const std::string lbl_pid = UseIdeString(s::run_cfg_field_pid, "Process ID (PID)");
  const std::string ph_pid = UseIdeString(s::run_cfg_field_pid_placeholder, "Optional numeric PID (e.g. 12345)");
  const std::string lbl_proc_name = UseIdeString(s::run_cfg_field_process_name, "Process Name / Program");
  const std::string ph_proc_name =
      UseIdeString(s::run_cfg_field_process_name_placeholder, "Optional executable or process name");
  const std::string lbl_wait_for = UseIdeString(s::run_cfg_field_wait_for, "Wait for Process");
  const std::string lbl_advanced = UseIdeString(s::run_cfg_section_advanced, "Advanced");
  const std::string lbl_adapter = UseIdeString(s::run_cfg_field_adapter, "Debug Adapter");
  const std::string lbl_adapter_auto = UseIdeString(s::run_cfg_adapter_auto, "Auto (Default)");
  const std::string lbl_extra_dap = UseIdeString(s::run_cfg_field_extra_dap, "Extra DAP JSON");
  const std::string ph_extra_dap = UseIdeString(
      s::run_cfg_extra_dap_placeholder,
      "Optional JSON object merged into DAP args, e.g. {\"initCommands\": []}");
  const std::string err_invalid_json =
      UseIdeString(s::run_cfg_err_invalid_json, "Extra DAP JSON must be a valid JSON object ({...})");
  const std::string err_invalid_pid =
      UseIdeString(s::run_cfg_err_invalid_pid, "Process ID must be a positive integer");
  const std::string lbl_var_hint =
      UseIdeString(s::run_cfg_var_hint, "Variables: ${workspaceFolder}, ${workspaceFolderBasename}, ${env:NAME}");
  const std::string lbl_cancel = UseIdeString(s::common_cancel, "Cancel");
  const std::string lbl_save = UseIdeString(s::common_save, "Save");
  const std::string lbl_saved_msg = UseIdeString(s::run_cfg_saved_msg, "Run configurations saved");
  const std::string def_exec_name = UseIdeString(s::run_cfg_default_exec_name, "Custom Executable");
  const std::string def_attach_name = UseIdeString(s::run_cfg_default_attach_name, "Attach to Process");

  // Validate all draft entries (plus live PID buffer for the selected attach config).
  std::string validation_error;
  if (const RunConfiguration* sel_now = draft->FindSelected(); sel_now && sel_now->IsAttach()) {
    if (!TryParseOptionalPositivePid(draft->pid_val.text).has_value()) {
      validation_error = err_invalid_pid;
    }
  }
  if (validation_error.empty()) {
    for (const auto& c : draft->configs) {
      if (!detail::IsValidOptionalJsonObject(c.extra_dap_json)) {
        validation_error = err_invalid_json;
        break;
      }
    }
  }

  // Collect registered debug adapter IDs (unique, priority-ordered).
  std::vector<std::pair<std::string, std::string>> adapter_options;
  {
    std::set<std::string, std::less<>> seen;
    for (const auto& prov : providers) {
      for (const auto& aid : prov.adapter_ids) {
        if (!aid.empty() && seen.insert(aid).second) {
          adapter_options.emplace_back(aid, prov.display_name.empty() ? aid : (aid + " (" + prov.display_name + ")"));
        }
      }
    }
  }

  // Actions shared between Desktop sidebar toolbar and Compact header toolbar.
  auto add_executable = [draft, bump, def_exec_name] {
    RunConfiguration cfg;
    cfg.id = "user:" + std::to_string(draft->next_user_seq++);
    cfg.name = def_exec_name;
    cfg.origin = RunConfigOrigin::UserCreated;
    cfg.launch = ExecutableLaunch{.cwd = "${workspaceFolder}"};
    cfg.supports_debug = true;
    draft->configs.insert(draft->configs.begin(), std::move(cfg));
    draft->selected_id = draft->configs.front().id;
    draft->LoadFieldsFromSelected();
    bump();
  };

  auto add_attach = [draft, bump, def_attach_name] {
    RunConfiguration cfg;
    cfg.id = "user:" + std::to_string(draft->next_user_seq++);
    cfg.name = def_attach_name;
    cfg.origin = RunConfigOrigin::UserCreated;
    cfg.launch = AttachLaunch{};
    cfg.supports_debug = true;
    draft->configs.insert(draft->configs.begin(), std::move(cfg));
    draft->selected_id = draft->configs.front().id;
    draft->LoadFieldsFromSelected();
    bump();
  };

  auto duplicate_config = [draft, bump](const RunConfiguration& src) {
    RunConfiguration copy = src;
    copy.id = "user:" + std::to_string(draft->next_user_seq++);
    copy.origin = RunConfigOrigin::UserCreated;
    copy.name = (src.name.empty() ? src.id : src.name) + " (Copy)";
    draft->configs.insert(draft->configs.begin(), std::move(copy));
    draft->selected_id = draft->configs.front().id;
    draft->LoadFieldsFromSelected();
    bump();
  };

  auto duplicate_selected = [draft, duplicate_config] {
    if (const RunConfiguration* sel = draft->FindSelected()) {
      RunConfiguration copy_src = *sel;
      duplicate_config(copy_src);
    }
  };

  auto reset_or_delete_selected = [draft, snap, bump] {
    RunConfiguration* sel = draft->FindSelected();
    if (!sel) {
      return;
    }
    if (sel->origin == RunConfigOrigin::UserCreated) {
      const std::string doomed = sel->id;
      std::erase_if(draft->configs, [&](const RunConfiguration& c) { return c.id == doomed; });
      draft->selected_id = draft->configs.empty() ? std::string{} : draft->configs.front().id;
      draft->LoadFieldsFromSelected();
      bump();
      return;
    }
    if (sel->origin == RunConfigOrigin::Modified && sel->IsProjectTarget()) {
      const auto& old_t = std::get<ProjectTargetLaunch>(sel->launch);
      std::string orig_name = sel->name;
      std::string orig_build = old_t.default_build_task_id;
      std::string orig_kind = old_t.target_kind;
      bool orig_dbg = sel->supports_debug;
      for (std::size_t i = 0; i < snap.projects.size() && i < snap.project_keys.size(); ++i) {
        if (snap.project_keys[i] != old_t.project_key) continue;
        for (const auto& rt : snap.projects[i].run_targets) {
          if (rt.id == old_t.target_id) {
            orig_name = rt.name;
            orig_build = rt.build_task_id;
            orig_kind = rt.kind;
            orig_dbg = rt.supports_debug;
            break;
          }
        }
      }
      sel->name = std::move(orig_name);
      sel->origin = RunConfigOrigin::AutoDetected;
      sel->supports_debug = orig_dbg;
      sel->debug_adapter_id.clear();
      sel->extra_dap_json.clear();
      sel->launch = ProjectTargetLaunch{
          .project_key = old_t.project_key,
          .target_id = old_t.target_id,
          .target_kind = std::move(orig_kind),
          .default_build_task_id = std::move(orig_build),
      };
      draft->LoadFieldsFromSelected();
      bump();
    }
  };

  auto open_add_menu = [menu, add_anchor, draft, lbl_add_exec, lbl_add_attach, lbl_add_dup_target, add_executable,
                        add_attach, duplicate_config] {
    std::vector<MenuEntry> entries;
    entries.push_back(MakeIdeMenuItem("terminal", lbl_add_exec, add_executable));
    entries.push_back(MakeIdeMenuItem("bug", lbl_add_attach, add_attach));
    std::vector<RunConfiguration> target_templates;
    for (const auto& c : draft->configs) {
      if (c.IsProjectTarget() && c.origin != RunConfigOrigin::UserCreated) {
        target_templates.push_back(c);
      }
    }
    if (!target_templates.empty()) {
      entries.push_back(MenuSection{});
      for (const auto& tmpl : target_templates) {
        entries.push_back(MakeIdeMenuItem("copy", lbl_add_dup_target + ": " + tmpl.name,
                                          [duplicate_config, tmpl] { duplicate_config(tmpl); }));
      }
    }
    menu.Show(add_anchor, std::move(entries),
              MenuOptions{.placement = AnchorPlacement{AnchorSide::Below, AnchorAlignment::Start}});
  };

  const RunConfiguration* selected = draft->FindSelected();
  const bool can_dup = (selected != nullptr);
  const bool can_del_or_reset = (selected != nullptr && selected->origin != RunConfigOrigin::AutoDetected);
  const bool selected_is_modified = (selected != nullptr && selected->origin == RunConfigOrigin::Modified);

  const auto plus_icon = ResolveIdeIcon("plus", 13.5F);
  const auto dup_icon = ResolveIdeIcon("copy", 13.0F);
  const auto del_icon = ResolveIdeIcon(selected_is_modified ? "rotate_ccw" : "trash", 13.0F);
  const auto close_icon = ResolveIdeIcon("close", 14.0F);

  auto badge_for = [&](const RunConfiguration& c) -> std::string {
    if (c.IsAttach()) return lbl_badge_attach;
    if (c.origin == RunConfigOrigin::Modified) return lbl_badge_modified;
    if (c.origin == RunConfigOrigin::UserCreated) return lbl_badge_custom;
    return {};
  };

  // Build right-pane detail form.
  View detail_pane;
  if (!selected) {
    detail_pane = Column {
      Spacer(),
      Text(lbl_empty_title)
          .Style(TextStyle{.font = Font::System(13.5F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface}),
      Text(lbl_empty_desc)
          .Align(TextAlign::Center)
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = pal.muted_text})
          .With(Frame{.max_width = 340.0F}),
      Row {
        Button(lbl_add_exec)
            .With(
                Frame{.height = 30.0F},
                Background{theme.colors.primary},
                Foreground(theme.colors.on_primary),
                Border(Color::Transparent(), 0.0F),
                CornerRadius(btn_radius)
            )
            .OnClick(add_executable)
            .Key("run-cfg-empty-add-exec"),
        Button(lbl_add_attach)
            .With(Frame{.height = 30.0F}, CornerRadius(btn_radius))
            .OnClick(add_attach)
            .Key("run-cfg-empty-add-attach"),
      }.With(Spacing(8.0F), Padding(EdgeInsets{.top = 6.0F})),
      Spacer(),
    }.With(Grow(), Padding(24.0F), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
  } else {
    const std::string kind_text =
        selected->IsAttach() ? lbl_kind_attach : (selected->IsExecutable() ? lbl_kind_exec : lbl_kind_target);

    std::vector<View> form_items;

    // Name + Kind badge + optional Reset button.
    form_items.push_back(
        FormFieldBlock(
            lbl_name,
            Row {
              TextField(draft->name_val)
                  .Placeholder(ph_name)
                  .OnChanged([draft, bump](const TextEditingValue& val) {
                    draft->name_val = val;
                    if (RunConfiguration* cfg = draft->FindSelected()) {
                      cfg->name = val.text;
                      draft->MarkSelectedModifiedIfAuto();
                    }
                    bump();
                  })
                  .With(Grow())
                  .Key("run-cfg-name-field"),
              Text(kind_text)
                  .Style(TextStyle{.font = Font::System(10.5F).WithWeight(FontWeight::Medium),
                                   .foreground = theme.colors.primary})
                  .LineLimit(1)
                  .With(Padding(EdgeInsets::Symmetric(8.0F, 4.0F)),
                        Background{WithAlpha(theme.colors.primary, dark ? 0.18F : 0.10F)},
                        CornerRadius(5.0F)),
              selected_is_modified
                  ? View(Button(lbl_reset_btn)
                             .With(Frame{.height = 28.0F}, CornerRadius(btn_radius))
                             .OnClick(reset_or_delete_selected)
                             .Key("run-cfg-reset-inline"))
                  : View{},
            }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center))
        )
    );

    // Helper for Environment Variables KV editor shared by ProjectTarget & Executable.
    auto build_env_editor = [&]() -> View {
      std::vector<View> env_views;
      const auto rm_icon = ResolveIdeIcon("close", 12.0F);
      for (std::size_t idx = 0; idx < draft->env_rows.size(); ++idx) {
        const auto row_id = draft->env_rows[idx].row_id;
        env_views.push_back(
            Row {
              TextField(draft->env_rows[idx].key)
                  .Placeholder(ph_env_k)
                  .OnChanged([draft, idx, bump](const TextEditingValue& val) {
                    if (idx < draft->env_rows.size()) {
                      draft->env_rows[idx].key = val;
                      draft->FlushEnvRowsToSelected();
                      bump();
                    }
                  })
                  .With(Grow(0.42F))
                  .Key("run-cfg-env-k-" + std::to_string(row_id)),
              Text("=")
                  .Style(TextStyle{.font = Font::Monospace(12.0F), .foreground = pal.muted_text}),
              TextField(draft->env_rows[idx].value)
                  .Placeholder(ph_env_v)
                  .OnChanged([draft, idx, bump](const TextEditingValue& val) {
                    if (idx < draft->env_rows.size()) {
                      draft->env_rows[idx].value = val;
                      draft->FlushEnvRowsToSelected();
                      bump();
                    }
                  })
                  .With(Grow(0.58F))
                  .Key("run-cfg-env-v-" + std::to_string(row_id)),
              rm_icon ? View(IconButton(*rm_icon, "Remove")
                                 .OnClick([draft, idx, bump] {
                                   if (idx < draft->env_rows.size()) {
                                     draft->env_rows.erase(draft->env_rows.begin() + static_cast<std::ptrdiff_t>(idx));
                                     draft->FlushEnvRowsToSelected();
                                     bump();
                                   }
                                 })
                                 .Key("run-cfg-env-rm-" + std::to_string(row_id)))
                      : View{},
            }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center))
                .Key("run-cfg-env-row-" + std::to_string(row_id))
        );
      }
      env_views.push_back(
          Row {
            Button("+ " + lbl_env_add)
                .With(Frame{.height = 26.0F}, CornerRadius(btn_radius))
                .OnClick([draft, bump] {
                  draft->env_rows.push_back(EnvRowDraft{.row_id = draft->next_env_row_id++});
                  bump();
                })
                .Key("run-cfg-env-add-btn"),
            Spacer().With(Grow()),
          }
      );
      return FormFieldBlock(lbl_env, Column(std::move(env_views)).With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)));
    };

    // Helper for Debug Adapter dropdown (used in main form for Attach and in Advanced for launch configs).
    auto build_adapter_selector = [&]() -> View {
      const std::string cur_adapter = selected->debug_adapter_id;
      std::string display = cur_adapter.empty() ? lbl_adapter_auto : cur_adapter;
      for (const auto& [aid, label] : adapter_options) {
        if (aid == cur_adapter) {
          display = label;
          break;
        }
      }
      return FormFieldBlock(
          lbl_adapter,
          DropdownTriggerButton(
              std::move(display),
              adapter_anchor,
              [menu, adapter_anchor, draft, bump, lbl_adapter_auto, adapter_options, cur_adapter] {
                std::vector<MenuEntry> entries;
                entries.push_back(MenuItem(lbl_adapter_auto, [draft, bump] {
                                    if (RunConfiguration* cfg = draft->FindSelected()) {
                                      cfg->debug_adapter_id.clear();
                                      draft->MarkSelectedModifiedIfAuto();
                                      bump();
                                    }
                                  }).Checked(cur_adapter.empty()));
                if (!adapter_options.empty()) {
                  entries.push_back(MenuSection{});
                }
                for (const auto& [aid, label] : adapter_options) {
                  entries.push_back(MenuItem(label, [draft, bump, aid] {
                                      if (RunConfiguration* cfg = draft->FindSelected()) {
                                        cfg->debug_adapter_id = aid;
                                        draft->MarkSelectedModifiedIfAuto();
                                        bump();
                                      }
                                    }).Checked(cur_adapter == aid));
                }
                menu.Show(adapter_anchor, std::move(entries),
                          MenuOptions{.placement = AnchorPlacement{AnchorSide::Below, AnchorAlignment::Start}});
              },
              "run-cfg-adapter-btn"
          )
      );
    };

    if (const auto* t = std::get_if<ProjectTargetLaunch>(&selected->launch)) {
      // Base Target summary pill.
      std::string proj_name = t->project_key;
      const ProjectSnapshot* owning_proj = nullptr;
      for (std::size_t i = 0; i < snap.projects.size() && i < snap.project_keys.size(); ++i) {
        if (snap.project_keys[i] == t->project_key) {
          owning_proj = &snap.projects[i];
          proj_name = owning_proj->name + " (" + owning_proj->system_id + ")";
          break;
        }
      }
      form_items.push_back(
          FormFieldBlock(
              lbl_base_target,
              Row {
                Text(proj_name + "  ·  " + t->target_id)
                    .Style(TextStyle{.font = Font::Monospace(11.5F), .foreground = theme.colors.on_surface_variant})
                    .LineLimit(1)
                    .Overflow(TextOverflow::Ellipsis)
                    .With(Grow()),
              }.With(
                  Frame{.height = 28.0F},
                  Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
                  CrossAlign(CrossAxisAlignment::Center),
                  Background{pal.chrome_bg},
                  Border(pal.hairline, 1.0F),
                  CornerRadius(6.0F)
              )
          )
      );

      // Before Launch dropdown.
      auto task_name_for = [&](std::string_view tid) -> std::string {
        if (owning_proj) {
          for (const auto& task : owning_proj->tasks) {
            if (task.id == tid) return task.name.empty() ? task.id : task.name;
          }
        }
        return std::string(tid);
      };
      std::string bl_display = lbl_bl_default;
      if (!t->default_build_task_id.empty()) {
        bl_display += " (" + task_name_for(t->default_build_task_id) + ")";
      }
      if (t->build_task_id.has_value()) {
        bl_display = t->build_task_id->empty() ? lbl_bl_none : task_name_for(*t->build_task_id);
      }
      const std::optional<std::string> cur_bl = t->build_task_id;
      const std::vector<sdk::ProjectTask> proj_tasks = owning_proj ? owning_proj->tasks : std::vector<sdk::ProjectTask>{};
      form_items.push_back(
          FormFieldBlock(
              lbl_before_launch,
              DropdownTriggerButton(
                  std::move(bl_display),
                  before_launch_anchor,
                  [menu, before_launch_anchor, draft, bump, lbl_bl_default, lbl_bl_none, cur_bl, proj_tasks] {
                    std::vector<MenuEntry> entries;
                    entries.push_back(MenuItem(lbl_bl_default, [draft, bump] {
                                        if (RunConfiguration* cfg = draft->FindSelected()) {
                                          if (auto* tl = std::get_if<ProjectTargetLaunch>(&cfg->launch)) {
                                            tl->build_task_id.reset();
                                            draft->MarkSelectedModifiedIfAuto();
                                            bump();
                                          }
                                        }
                                      }).Checked(!cur_bl.has_value()));
                    entries.push_back(MenuItem(lbl_bl_none, [draft, bump] {
                                        if (RunConfiguration* cfg = draft->FindSelected()) {
                                          if (auto* tl = std::get_if<ProjectTargetLaunch>(&cfg->launch)) {
                                            tl->build_task_id = std::string{};
                                            draft->MarkSelectedModifiedIfAuto();
                                            bump();
                                          }
                                        }
                                      }).Checked(cur_bl.has_value() && cur_bl->empty()));
                    if (!proj_tasks.empty()) {
                      entries.push_back(MenuSection{});
                      for (const auto& task : proj_tasks) {
                        const std::string tid = task.id;
                        entries.push_back(MenuItem(task.name.empty() ? tid : task.name, [draft, bump, tid] {
                                            if (RunConfiguration* cfg = draft->FindSelected()) {
                                              if (auto* tl = std::get_if<ProjectTargetLaunch>(&cfg->launch)) {
                                                tl->build_task_id = tid;
                                                draft->MarkSelectedModifiedIfAuto();
                                                bump();
                                              }
                                            }
                                          }).Checked(cur_bl.has_value() && *cur_bl == tid));
                      }
                    }
                    menu.Show(before_launch_anchor, std::move(entries),
                              MenuOptions{.placement = AnchorPlacement{AnchorSide::Below, AnchorAlignment::Start}});
                  },
                  "run-cfg-before-launch-btn"
              )
          )
      );

      // Arguments, Working Directory, Environment, Stop on Entry.
      form_items.push_back(
          FormFieldBlock(
              lbl_args,
              TextField(draft->args_val)
                  .Placeholder(ph_args)
                  .OnChanged([draft, bump](const TextEditingValue& val) {
                    draft->args_val = val;
                    if (RunConfiguration* cfg = draft->FindSelected()) {
                      if (auto* tl = std::get_if<ProjectTargetLaunch>(&cfg->launch)) {
                        tl->args = detail::SplitShellArguments(val.text);
                        draft->MarkSelectedModifiedIfAuto();
                      }
                    }
                    bump();
                  })
                  .Key("run-cfg-args-field")
          )
      );
      form_items.push_back(
          FormFieldBlock(
              lbl_cwd,
              TextField(draft->cwd_val)
                  .Placeholder(ph_cwd)
                  .OnChanged([draft, bump](const TextEditingValue& val) {
                    draft->cwd_val = val;
                    if (RunConfiguration* cfg = draft->FindSelected()) {
                      if (auto* tl = std::get_if<ProjectTargetLaunch>(&cfg->launch)) {
                        tl->cwd = val.text;
                        draft->MarkSelectedModifiedIfAuto();
                      }
                    }
                    bump();
                  })
                  .Key("run-cfg-cwd-field")
          )
      );
      form_items.push_back(build_env_editor());
      form_items.push_back(
          Row {
            Text(lbl_stop_entry)
                .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface})
                .With(Grow()),
            Switch(t->stop_on_entry).OnChanged([draft, bump](bool checked) {
              if (RunConfiguration* cfg = draft->FindSelected()) {
                if (auto* tl = std::get_if<ProjectTargetLaunch>(&cfg->launch)) {
                  tl->stop_on_entry = checked;
                  draft->MarkSelectedModifiedIfAuto();
                  bump();
                }
              }
            }),
          }.With(CrossAlign(CrossAxisAlignment::Center))
      );
    } else if (const auto* e = std::get_if<ExecutableLaunch>(&selected->launch)) {
      form_items.push_back(
          FormFieldBlock(
              lbl_program,
              TextField(draft->program_val)
                  .Placeholder(ph_program)
                  .OnChanged([draft, bump](const TextEditingValue& val) {
                    draft->program_val = val;
                    if (RunConfiguration* cfg = draft->FindSelected()) {
                      if (auto* ex = std::get_if<ExecutableLaunch>(&cfg->launch)) {
                        ex->program = val.text;
                      }
                    }
                    bump();
                  })
                  .Key("run-cfg-program-field")
          )
      );

      if (!snap.projects.empty()) {
        std::string bl_display = lbl_bl_none;
        if (!e->build_task_id.empty()) {
          bl_display = e->build_task_id;
          for (std::size_t i = 0; i < snap.projects.size() && i < snap.project_keys.size(); ++i) {
            if (snap.project_keys[i] != e->project_key) continue;
            for (const auto& task : snap.projects[i].tasks) {
              if (task.id == e->build_task_id) {
                bl_display = snap.projects[i].name + " · " + (task.name.empty() ? task.id : task.name);
                break;
              }
            }
          }
        }
        const std::string cur_pk = e->project_key;
        const std::string cur_tid = e->build_task_id;
        form_items.push_back(
            FormFieldBlock(
                lbl_before_launch,
                DropdownTriggerButton(
                    std::move(bl_display),
                    before_launch_anchor,
                    [menu, before_launch_anchor, draft, snap, bump, lbl_bl_none, cur_pk, cur_tid] {
                      std::vector<MenuEntry> entries;
                      entries.push_back(MenuItem(lbl_bl_none, [draft, bump] {
                                          if (RunConfiguration* cfg = draft->FindSelected()) {
                                            if (auto* ex = std::get_if<ExecutableLaunch>(&cfg->launch)) {
                                              ex->project_key.clear();
                                              ex->build_task_id.clear();
                                              bump();
                                            }
                                          }
                                        }).Checked(cur_tid.empty()));
                      for (std::size_t i = 0; i < snap.projects.size() && i < snap.project_keys.size(); ++i) {
                        if (snap.projects[i].tasks.empty()) continue;
                        entries.push_back(MenuSection{});
                        const std::string pk = snap.project_keys[i];
                        const std::string pname = snap.projects[i].name;
                        for (const auto& task : snap.projects[i].tasks) {
                          const std::string tid = task.id;
                          const std::string label =
                              snap.projects.size() > 1 ? (pname + " · " + task.name) : task.name;
                          entries.push_back(MenuItem(label, [draft, bump, pk, tid] {
                                              if (RunConfiguration* cfg = draft->FindSelected()) {
                                                if (auto* ex = std::get_if<ExecutableLaunch>(&cfg->launch)) {
                                                  ex->project_key = pk;
                                                  ex->build_task_id = tid;
                                                  bump();
                                                }
                                              }
                                            }).Checked(cur_pk == pk && cur_tid == tid));
                        }
                      }
                      menu.Show(before_launch_anchor, std::move(entries),
                                MenuOptions{.placement = AnchorPlacement{AnchorSide::Below, AnchorAlignment::Start}});
                    },
                    "run-cfg-before-launch-btn"
                )
            )
        );
      }

      form_items.push_back(
          FormFieldBlock(
              lbl_args,
              TextField(draft->args_val)
                  .Placeholder(ph_args)
                  .OnChanged([draft, bump](const TextEditingValue& val) {
                    draft->args_val = val;
                    if (RunConfiguration* cfg = draft->FindSelected()) {
                      if (auto* ex = std::get_if<ExecutableLaunch>(&cfg->launch)) {
                        ex->args = detail::SplitShellArguments(val.text);
                      }
                    }
                    bump();
                  })
                  .Key("run-cfg-args-field")
          )
      );
      form_items.push_back(
          FormFieldBlock(
              lbl_cwd,
              TextField(draft->cwd_val)
                  .Placeholder(ph_cwd)
                  .OnChanged([draft, bump](const TextEditingValue& val) {
                    draft->cwd_val = val;
                    if (RunConfiguration* cfg = draft->FindSelected()) {
                      if (auto* ex = std::get_if<ExecutableLaunch>(&cfg->launch)) {
                        ex->cwd = val.text;
                      }
                    }
                    bump();
                  })
                  .Key("run-cfg-cwd-field")
          )
      );
      form_items.push_back(build_env_editor());
      form_items.push_back(
          Row {
            Text(lbl_stop_entry)
                .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface})
                .With(Grow()),
            Switch(e->stop_on_entry).OnChanged([draft, bump](bool checked) {
              if (RunConfiguration* cfg = draft->FindSelected()) {
                if (auto* ex = std::get_if<ExecutableLaunch>(&cfg->launch)) {
                  ex->stop_on_entry = checked;
                  bump();
                }
              }
            }),
          }.With(CrossAlign(CrossAxisAlignment::Center))
      );
    } else if (const auto* a = std::get_if<AttachLaunch>(&selected->launch)) {
      form_items.push_back(build_adapter_selector());
      form_items.push_back(
          FormFieldBlock(
              lbl_pid,
              TextField(draft->pid_val)
                  .Placeholder(ph_pid)
                  .OnChanged([draft, bump](const TextEditingValue& val) {
                    draft->pid_val = val;
                    if (const auto parsed = TryParseOptionalPositivePid(val.text)) {
                      if (RunConfiguration* cfg = draft->FindSelected()) {
                        if (auto* at = std::get_if<AttachLaunch>(&cfg->launch)) {
                          at->pid = *parsed;
                        }
                      }
                    }
                    bump();
                  })
                  .Key("run-cfg-pid-field")
          )
      );
      form_items.push_back(
          FormFieldBlock(
              lbl_proc_name,
              TextField(draft->process_name_val)
                  .Placeholder(ph_proc_name)
                  .OnChanged([draft, bump](const TextEditingValue& val) {
                    draft->process_name_val = val;
                    if (RunConfiguration* cfg = draft->FindSelected()) {
                      if (auto* at = std::get_if<AttachLaunch>(&cfg->launch)) {
                        at->process_name = val.text;
                      }
                    }
                    bump();
                  })
                  .Key("run-cfg-proc-name-field")
          )
      );
      form_items.push_back(
          Row {
            Text(lbl_wait_for)
                .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface})
                .With(Grow()),
            Switch(a->wait_for_process).OnChanged([draft, bump](bool checked) {
              if (RunConfiguration* cfg = draft->FindSelected()) {
                if (auto* at = std::get_if<AttachLaunch>(&cfg->launch)) {
                  at->wait_for_process = checked;
                  bump();
                }
              }
            }),
          }.With(CrossAlign(CrossAxisAlignment::Center))
      );
    }

    // Collapsible Advanced section (Debug Adapter for launch configs + Extra DAP JSON).
    const bool has_advanced_values =
        (!selected->IsAttach() && !selected->debug_adapter_id.empty()) || !selected->extra_dap_json.empty();
    const auto adv_chev = ResolveIdeIcon(draft->advanced_expanded ? "chevron_down" : "chevron_right", 12.0F);
    const bool cur_json_valid = detail::IsValidOptionalJsonObject(selected->extra_dap_json);

    std::vector<View> adv_body;
    if (draft->advanced_expanded) {
      if (!selected->IsAttach()) {
        adv_body.push_back(build_adapter_selector());
      }
      adv_body.push_back(
          FormFieldBlock(
              lbl_extra_dap,
              Column {
                TextField(draft->extra_dap_val)
                    .Placeholder(ph_extra_dap)
                    .OnChanged([draft, bump](const TextEditingValue& val) {
                      draft->extra_dap_val = val;
                      if (RunConfiguration* cfg = draft->FindSelected()) {
                        cfg->extra_dap_json = val.text;
                        draft->MarkSelectedModifiedIfAuto();
                      }
                      bump();
                    })
                    .Key("run-cfg-extra-dap-field"),
                cur_json_valid
                    ? View{}
                    : View(Text(err_invalid_json)
                               .Style(TextStyle{.font = Font::System(11.0F), .foreground = theme.colors.error})),
              }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch))
          )
      );
    }

    form_items.push_back(Divider());
    form_items.push_back(
        Column {
          Row {
            adv_chev ? View(Image(*adv_chev).Tint(pal.muted_text).With(Frame{.width = 12.0F, .height = 12.0F}))
                     : View{},
            Text(lbl_advanced)
                .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::SemiBold),
                                 .foreground = theme.colors.on_surface}),
            has_advanced_values
                ? View(Column {}.With(Frame{.width = 6.0F, .height = 6.0F},
                                      Background{theme.colors.primary},
                                      CornerRadius(3.0F)))
                : View{},
            Spacer().With(Grow()),
          }.With(
              Frame{.height = 26.0F},
              Spacing(6.0F),
              CrossAlign(CrossAxisAlignment::Center),
              PointerCursor(PointerCursorKind::Hand)
          )
              .Key("run-cfg-advanced-toggle")
              .OnClick([draft, bump] {
                draft->advanced_expanded = !draft->advanced_expanded;
                bump();
              }),
          adv_body.empty()
              ? View{}
              : View(Column(std::move(adv_body))
                         .With(Padding(EdgeInsets{.top = 6.0F}), Spacing(10.0F),
                               CrossAlign(CrossAxisAlignment::Stretch))),
        }.With(CrossAlign(CrossAxisAlignment::Stretch))
    );

    detail_pane = ScrollView(
                      Column(std::move(form_items))
                          .With(Padding(EdgeInsets::All(16.0F)), Spacing(12.0F),
                                CrossAlign(CrossAxisAlignment::Stretch)))
                      .Controller(form_scroll)
                      .With(Grow())
                      .Key("run-cfg-form-scroll");
  }

  // Mini toolbar buttons (+, Duplicate, Delete/Reset).
  auto build_action_toolbar = [&]() -> View {
    return Row {
      plus_icon ? View(IconButton(*plus_icon, lbl_add_tip)
                           .With(add_anchor, Tooltip(lbl_add_tip))
                           .OnClick(open_add_menu)
                           .Key("run-cfg-add-btn"))
                : View(Button("+").With(add_anchor).OnClick(open_add_menu).Key("run-cfg-add-btn")),
      dup_icon ? View(IconButton(*dup_icon, lbl_dup_tip)
                          .With(Enabled(can_dup), Tooltip(lbl_dup_tip))
                          .OnClick(duplicate_selected)
                          .Key("run-cfg-dup-btn"))
               : View{},
      del_icon ? View(IconButton(*del_icon, selected_is_modified ? lbl_reset_tip : lbl_del_tip)
                          .With(Enabled(can_del_or_reset), Tooltip(selected_is_modified ? lbl_reset_tip : lbl_del_tip))
                          .OnClick(reset_or_delete_selected)
                          .Key("run-cfg-del-btn"))
               : View{},
    }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center));
  };

  // Assemble adaptive body (two-pane on Desktop/Medium, single-column on Compact).
  View body_view;
  if (compact) {
    const std::string cur_sel_name =
        selected ? (selected->name.empty() ? selected->id : selected->name) : lbl_empty_title;
    body_view = Column {
      Row {
        DropdownTriggerButton(
            cur_sel_name,
            compact_sel_anchor,
            [menu, compact_sel_anchor, draft, bump] {
              std::vector<MenuEntry> entries;
              for (const auto& c : draft->configs) {
                const std::string cid = c.id;
                entries.push_back(MenuItem(c.name.empty() ? cid : c.name, [draft, bump, cid] {
                                    draft->selected_id = cid;
                                    draft->LoadFieldsFromSelected();
                                    bump();
                                  }).Checked(draft->selected_id == cid));
              }
              if (!entries.empty()) {
                menu.Show(compact_sel_anchor, std::move(entries),
                          MenuOptions{.placement = AnchorPlacement{AnchorSide::Below, AnchorAlignment::Start}});
              }
            },
            "run-cfg-compact-selector"
        )
            .With(Grow()),
        build_action_toolbar(),
      }.With(
          Padding(EdgeInsets::Symmetric(12.0F, 8.0F)),
          Spacing(8.0F),
          CrossAlign(CrossAxisAlignment::Center),
          Background{pal.sidebar_bg}
      ),
      Divider(),
      std::move(detail_pane),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
  } else {
    std::vector<View> custom_rows;
    std::vector<View> auto_rows;
    for (const auto& cfg : draft->configs) {
      const std::string cid = cfg.id;
      View row = ConfigSidebarRow(cfg, cid == draft->selected_id, badge_for(cfg), [draft, bump, cid] {
        draft->selected_id = cid;
        draft->LoadFieldsFromSelected();
        bump();
      });
      if (cfg.origin == RunConfigOrigin::AutoDetected) {
        auto_rows.push_back(std::move(row));
      } else {
        custom_rows.push_back(std::move(row));
      }
    }

    std::vector<View> list_sections;
    if (!custom_rows.empty()) {
      list_sections.push_back(
          Text(lbl_group_custom)
              .Style(TextStyle{.font = Font::System(10.0F).WithWeight(FontWeight::SemiBold),
                               .foreground = pal.muted_text})
              .With(Padding(EdgeInsets{.top = 6.0F, .right = 8.0F, .bottom = 2.0F, .left = 8.0F}))
      );
      for (auto& r : custom_rows) list_sections.push_back(std::move(r));
    }
    if (!auto_rows.empty()) {
      list_sections.push_back(
          Text(lbl_group_auto)
              .Style(TextStyle{.font = Font::System(10.0F).WithWeight(FontWeight::SemiBold),
                               .foreground = pal.muted_text})
              .With(Padding(EdgeInsets{.top = custom_rows.empty() ? 6.0F : 10.0F, .right = 8.0F, .bottom = 2.0F, .left = 8.0F}))
      );
      for (auto& r : auto_rows) list_sections.push_back(std::move(r));
    }

    const float list_w = std::clamp(static_cast<float>(sidebar_width), 170.0F, 340.0F);
    View left_pane = Column {
      Row {
        build_action_toolbar(),
        Spacer().With(Grow()),
      }.With(
          Frame{.height = 34.0F},
          Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
          CrossAlign(CrossAxisAlignment::Center)
      ),
      Divider(),
      ScrollView(Column(std::move(list_sections))
                     .With(Padding(EdgeInsets::All(6.0F)), Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)))
          .With(Grow(), ScrollBar()),
    }.With(
        Frame{.width = list_w, .min_width = 170.0F, .max_width = 340.0F},
        CrossAlign(CrossAxisAlignment::Stretch),
        Background{pal.sidebar_bg}
    ).Key("run-cfg-left-pane");

    body_view = SplitLayout {
      std::move(left_pane),
      Column { std::move(detail_pane) }
          .With(Grow(), CrossAlign(CrossAxisAlignment::Stretch))
          .Key("run-cfg-detail-pane"),
    }
        .Orientation(Axis::Horizontal)
        .ShowSeparators(true)
        .OnChanged([sidebar_width](const std::vector<SplitChange>& changes) {
          for (const auto& ch : changes) {
            if (ch.index == 0U && ch.frame.width.has_value()) {
              sidebar_width = std::clamp(*ch.frame.width, 170.0F, 340.0F);
            }
          }
        })
        .With(Grow());
  }

  const std::string discard_title = UseIdeString(s::run_cfg_discard_title, "Discard Unsaved Changes?");
  const std::string discard_body =
      UseIdeString(s::run_cfg_discard_body, "You have unsaved changes to run configurations. Discard them?");
  const std::string discard_confirm = UseIdeString(s::run_cfg_discard_confirm, "Discard");
  auto request_dismiss = [draft, ctx, confirm_dialog, discard_title, discard_body, discard_confirm, lbl_cancel] {
    if (!draft->IsDirty()) {
      (void)ctx.Dismiss();
      return;
    }
    confirm_dialog.Show(
        discard_title,
        discard_body,
        discard_confirm,
        lbl_cancel,
        [ctx] { (void)ctx.Dismiss(); },
        [] {}
    );
  };
  if (dismiss_hook) {
    *dismiss_hook = request_dismiss;
  }

  const bool can_save = validation_error.empty();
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
      Text(can_save ? lbl_var_hint : validation_error)
          .Style(TextStyle{.font = Font::System(11.0F),
                           .foreground = can_save ? pal.muted_text : theme.colors.error})
          .LineLimit(1)
          .Overflow(TextOverflow::Ellipsis)
          .With(Grow(), Tooltip(can_save ? lbl_var_hint : validation_error)),
      Button(lbl_cancel)
          .With(Frame{.height = 30.0F}, CornerRadius(btn_radius))
          .OnClick(request_dismiss)
          .Key("run-cfg-cancel-btn"),
      Button(lbl_save)
          .With(
              Frame{.height = 30.0F},
              Enabled(can_save),
              Background{can_save ? theme.colors.primary : pal.hover_bg},
              Foreground(can_save ? theme.colors.on_primary : pal.muted_text),
              Border(Color::Transparent(), 0.0F),
              CornerRadius(btn_radius)
          )
          .OnClick([runtime, draft, ctx, lbl_saved_msg] {
            runtime->Projects()->ReplaceRunConfigurations(draft->configs, draft->selected_id);
            runtime->Workbench()->SetStatusMessage(lbl_saved_msg, false);
            (void)ctx.Dismiss();
          })
          .Key("run-cfg-save-btn"),
    }.With(
        Frame{.height = 50.0F},
        Padding(EdgeInsets::Symmetric(16.0F, 0.0F)),
        Spacing(8.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg}
    ),
  }.With(
      compact ? Frame{.width = 344.0F, .height = 520.0F} : Frame{.width = 740.0F, .height = 540.0F},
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
  ).Key("run-configs-dialog");
}

} // namespace

void ShowRunConfigurationsDialog(const DialogHandle& dialog, std::shared_ptr<IdeRuntime> runtime,
    std::string initial_config_id) {
  auto layer_id = std::make_shared<LayerId>();
  auto dismiss_hook = std::make_shared<std::function<void()>>();
  *layer_id = dialog.Show(
      DialogFactory([runtime = std::move(runtime), initial_config_id = std::move(initial_config_id),
                     dismiss_hook](DialogContext ctx) -> View {
        return RunConfigurationsDialogBody(runtime, initial_config_id, std::move(ctx), dismiss_hook);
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
