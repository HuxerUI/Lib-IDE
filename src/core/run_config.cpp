#include "core/run_config_internal.h"

#include <nlohmann/json.hpp>

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace huxerui::ide {
namespace {

using Json = nlohmann::json;

std::string PathBasename(std::string_view path) {
  while (!path.empty() && (path.back() == '/' || path.back() == '\\')) {
    path.remove_suffix(1);
  }
  const std::size_t slash = path.find_last_of("/\\");
  return slash == std::string_view::npos ? std::string(path) : std::string(path.substr(slash + 1));
}

bool HasPathSeparator(std::string_view text) noexcept {
  return text.find('/') != std::string_view::npos || text.find('\\') != std::string_view::npos;
}

void MergeExtraDapJson(Json& target, std::string_view extra_json) {
  if (extra_json.empty()) {
    return;
  }
  const Json parsed = Json::parse(extra_json, nullptr, false);
  if (!parsed.is_object()) {
    return;
  }
  for (auto it = parsed.begin(); it != parsed.end(); ++it) {
    target[it.key()] = it.value();
  }
}

void MergeEnvIntoLaunchJson(Json& launch, const std::map<std::string, std::string, std::less<>>& env) {
  if (env.empty()) {
    return;
  }
  if (launch.contains("env") && launch["env"].is_array()) {
    std::map<std::string, std::string, std::less<>> merged;
    for (const auto& entry : launch["env"]) {
      if (!entry.is_string()) {
        continue;
      }
      const std::string& s = entry.get_ref<const std::string&>();
      if (const std::size_t eq = s.find('='); eq != std::string::npos) {
        merged[s.substr(0, eq)] = s.substr(eq + 1);
      }
    }
    for (const auto& [k, v] : env) {
      merged[k] = v;
    }
    Json arr = Json::array();
    for (const auto& [k, v] : merged) {
      arr.push_back(k + "=" + v);
    }
    launch["env"] = std::move(arr);
    return;
  }
  if (!launch.contains("env") || !launch["env"].is_object()) {
    launch["env"] = Json::object();
  }
  for (const auto& [k, v] : env) {
    launch["env"][k] = v;
  }
}

std::string_view OriginToString(RunConfigOrigin origin) noexcept {
  switch (origin) {
    case RunConfigOrigin::AutoDetected:
      return "auto";
    case RunConfigOrigin::Modified:
      return "modified";
    case RunConfigOrigin::UserCreated:
      return "user";
  }
  return "user";
}

RunConfigOrigin OriginFromString(std::string_view s) noexcept {
  if (s == "modified") {
    return RunConfigOrigin::Modified;
  }
  if (s == "auto") {
    return RunConfigOrigin::AutoDetected;
  }
  return RunConfigOrigin::UserCreated;
}

} // namespace

std::string ProjectManager::MakeRunConfigId(std::string_view project_key, std::string_view target_id) {
  std::string out;
  out.reserve(7 + project_key.size() + 1 + target_id.size());
  out.append("target|");
  out.append(project_key);
  out.push_back('|');
  out.append(target_id);
  return out;
}

namespace detail {

std::vector<std::string> SplitShellArguments(std::string_view input) {
  std::vector<std::string> args;
  std::string current;
  bool in_token = false;
  bool in_single = false;
  bool in_double = false;

  for (std::size_t i = 0; i < input.size(); ++i) {
    const char c = input[i];
    if (in_single) {
      if (c == '\'') {
        in_single = false;
      } else {
        current.push_back(c);
      }
      continue;
    }
    if (in_double) {
      if (c == '"') {
        in_double = false;
      } else if (c == '\\' && i + 1 < input.size() && (input[i + 1] == '"' || input[i + 1] == '\\')) {
        current.push_back(input[++i]);
      } else {
        current.push_back(c);
      }
      continue;
    }

    if (std::isspace(static_cast<unsigned char>(c))) {
      if (in_token) {
        args.push_back(std::move(current));
        current.clear();
        in_token = false;
      }
    } else if (c == '\'') {
      in_single = true;
      in_token = true;
    } else if (c == '"') {
      in_double = true;
      in_token = true;
    } else if (c == '\\' && i + 1 < input.size()) {
      current.push_back(input[++i]);
      in_token = true;
    } else {
      current.push_back(c);
      in_token = true;
    }
  }
  if (in_token) {
    args.push_back(std::move(current));
  }
  return args;
}

std::string JoinShellArguments(const std::vector<std::string>& args) {
  std::string out;
  for (std::size_t i = 0; i < args.size(); ++i) {
    if (i > 0) {
      out.push_back(' ');
    }
    const std::string& arg = args[i];
    if (arg.empty()) {
      out.append("\"\"");
      continue;
    }
    bool needs_quote = false;
    for (char c : arg) {
      if (std::isspace(static_cast<unsigned char>(c)) || c == '"' || c == '\'' || c == '\\') {
        needs_quote = true;
        break;
      }
    }
    if (!needs_quote) {
      out.append(arg);
      continue;
    }
    out.push_back('"');
    for (char c : arg) {
      if (c == '"' || c == '\\') {
        out.push_back('\\');
      }
      out.push_back(c);
    }
    out.push_back('"');
  }
  return out;
}

std::string ExpandLaunchVariables(std::string_view input, std::string_view workspace_dir) {
  std::string out;
  out.reserve(input.size());
  std::size_t pos = 0;
  while (pos < input.size()) {
    const std::size_t open = input.find("${", pos);
    if (open == std::string_view::npos) {
      out.append(input.substr(pos));
      break;
    }
    out.append(input.substr(pos, open - pos));
    const std::size_t close = input.find('}', open + 2);
    if (close == std::string_view::npos) {
      out.append(input.substr(open));
      break;
    }
    const std::string_view token = input.substr(open + 2, close - (open + 2));
    if (token == "workspaceFolder") {
      out.append(workspace_dir);
    } else if (token == "workspaceFolderBasename") {
      out.append(PathBasename(workspace_dir));
    } else if (token.starts_with("env:") && token.size() > 4) {
      const std::string env_name(token.substr(4));
      if (const char* val = std::getenv(env_name.c_str())) {
        out.append(val);
      }
    } else {
      out.append(input.substr(open, close - open + 1));
    }
    pos = close + 1;
  }
  return out;
}

std::uint64_t ParseUserRunConfigSeq(std::string_view id) noexcept {
  constexpr std::string_view kPrefix = "user:";
  if (!id.starts_with(kPrefix) || id.size() <= kPrefix.size()) {
    return 0;
  }
  std::uint64_t val = 0;
  for (char c : id.substr(kPrefix.size())) {
    if (c < '0' || c > '9') {
      return 0;
    }
    val = val * 10 + static_cast<std::uint64_t>(c - '0');
  }
  return val;
}

std::string SerializeSavedRunConfigs(const std::vector<RunConfiguration>& saved_configs,
    std::string_view active_config_id) {
  Json arr = Json::array();
  for (const auto& cfg : saved_configs) {
    if (cfg.origin == RunConfigOrigin::AutoDetected) {
      continue;
    }
    Json item{
        {"id", cfg.id},
        {"name", cfg.name},
        {"origin", OriginToString(cfg.origin)},
        {"debugAdapterId", cfg.debug_adapter_id},
        {"extraDapJson", cfg.extra_dap_json},
    };
    if (const auto* t = std::get_if<ProjectTargetLaunch>(&cfg.launch)) {
      Json env_obj = Json::object();
      for (const auto& [k, v] : t->env) {
        env_obj[k] = v;
      }
      item["kind"] = "projectTarget";
      item["projectKey"] = t->project_key;
      item["targetId"] = t->target_id;
      item["args"] = t->args;
      item["cwd"] = t->cwd;
      item["env"] = std::move(env_obj);
      item["stopOnEntry"] = t->stop_on_entry;
      if (t->build_task_id.has_value()) {
        item["buildTaskId"] = *t->build_task_id;
      } else {
        item["buildTaskId"] = nullptr;
      }
    } else if (const auto* e = std::get_if<ExecutableLaunch>(&cfg.launch)) {
      Json env_obj = Json::object();
      for (const auto& [k, v] : e->env) {
        env_obj[k] = v;
      }
      item["kind"] = "executable";
      item["program"] = e->program;
      item["args"] = e->args;
      item["cwd"] = e->cwd;
      item["env"] = std::move(env_obj);
      item["projectKey"] = e->project_key;
      item["buildTaskId"] = e->build_task_id;
      item["stopOnEntry"] = e->stop_on_entry;
    } else if (const auto* a = std::get_if<AttachLaunch>(&cfg.launch)) {
      item["kind"] = "attach";
      item["pid"] = a->pid;
      item["processName"] = a->process_name;
      item["waitForProcess"] = a->wait_for_process;
    }
    arr.push_back(std::move(item));
  }
  Json root{
      {"version", 2},
      {"activeRunConfigId", std::string(active_config_id)},
      {"configs", std::move(arr)},
  };
  return root.dump();
}

bool ParseSavedRunConfigs(std::string_view raw, std::vector<RunConfiguration>& out_configs,
    std::string& out_active_id) {
  const Json root = Json::parse(raw, nullptr, false);
  if (!root.is_object()) {
    return false;
  }
  out_configs.clear();
  out_active_id = root.value("activeRunConfigId", std::string{});
  if (!root.contains("configs") || !root["configs"].is_array()) {
    return true;
  }
  auto read_args = [](const Json& item) {
    std::vector<std::string> res;
    if (item.contains("args") && item["args"].is_array()) {
      for (const auto& a : item["args"]) {
        if (a.is_string()) {
          res.push_back(a.get<std::string>());
        }
      }
    }
    return res;
  };
  auto read_env = [](const Json& item) {
    std::map<std::string, std::string, std::less<>> res;
    if (item.contains("env") && item["env"].is_object()) {
      for (auto it = item["env"].begin(); it != item["env"].end(); ++it) {
        if (it.value().is_string()) {
          res[it.key()] = it.value().get<std::string>();
        }
      }
    }
    return res;
  };

  for (const auto& item : root["configs"]) {
    if (!item.is_object()) {
      continue;
    }
    RunConfiguration cfg;
    cfg.id = item.value("id", std::string{});
    cfg.name = item.value("name", std::string{});
    cfg.origin = OriginFromString(item.value("origin", std::string("user")));
    if (cfg.origin == RunConfigOrigin::AutoDetected) {
      cfg.origin = RunConfigOrigin::Modified;
    }
    cfg.debug_adapter_id = item.value("debugAdapterId", std::string{});
    cfg.extra_dap_json = item.value("extraDapJson", std::string{});

    const std::string kind = item.value("kind", std::string("executable"));
    if (kind == "projectTarget") {
      ProjectTargetLaunch t;
      t.project_key = item.value("projectKey", std::string{});
      t.target_id = item.value("targetId", std::string{});
      t.args = read_args(item);
      t.cwd = item.value("cwd", std::string{});
      t.env = read_env(item);
      if (item.contains("buildTaskId") && item["buildTaskId"].is_string()) {
        t.build_task_id = item["buildTaskId"].get<std::string>();
      }
      t.stop_on_entry = item.value("stopOnEntry", false);
      cfg.launch = std::move(t);
    } else if (kind == "attach") {
      AttachLaunch a;
      a.pid = item.value("pid", std::int64_t{0});
      a.process_name = item.value("processName", std::string{});
      a.wait_for_process = item.value("waitForProcess", false);
      cfg.launch = std::move(a);
      cfg.supports_debug = true;
    } else {
      ExecutableLaunch e;
      e.program = item.value("program", std::string{});
      e.args = read_args(item);
      e.cwd = item.value("cwd", std::string{});
      e.env = read_env(item);
      e.project_key = item.value("projectKey", std::string{});
      e.build_task_id = item.value("buildTaskId", std::string{});
      e.stop_on_entry = item.value("stopOnEntry", false);
      cfg.launch = std::move(e);
      cfg.supports_debug = true;
    }
    out_configs.push_back(std::move(cfg));
  }
  return true;
}

sdk::RunTargetOptions BuildCustomRunTargetOptions(const ProjectTargetLaunch& target, std::string_view workspace_dir) {
  sdk::RunTargetOptions opts;
  opts.args.reserve(target.args.size());
  for (const auto& a : target.args) {
    opts.args.push_back(ExpandLaunchVariables(a, workspace_dir));
  }
  if (!target.cwd.empty()) {
    opts.cwd = ExpandLaunchVariables(target.cwd, workspace_dir);
  }
  for (const auto& [k, v] : target.env) {
    if (!k.empty()) {
      opts.env[k] = ExpandLaunchVariables(v, workspace_dir);
    }
  }
  return opts;
}

IoResult<IdeProcessSpec> BuildLocalRunProcessSpec(const RunConfiguration& config,
    const std::optional<sdk::LaunchPlan>& target_plan, std::string_view workspace_dir) {
  if (const auto* exec = std::get_if<ExecutableLaunch>(&config.launch)) {
    const std::string program = ExpandLaunchVariables(exec->program, workspace_dir);
    if (program.empty()) {
      return IoResult<IdeProcessSpec>::Failure({IoErrorCode::NotFound, "Executable path is empty"});
    }
    IdeProcessSpec spec;
    spec.executable = program;
    spec.arguments.reserve(exec->args.size());
    for (const auto& a : exec->args) {
      spec.arguments.push_back(ExpandLaunchVariables(a, workspace_dir));
    }
    const std::string cwd = ExpandLaunchVariables(exec->cwd, workspace_dir);
    if (!cwd.empty()) {
      spec.working_directory = cwd;
    } else if (!workspace_dir.empty()) {
      spec.working_directory = std::string(workspace_dir);
    }
    for (const auto& [k, v] : exec->env) {
      if (!k.empty()) {
        spec.environment[k] = ExpandLaunchVariables(v, workspace_dir);
      }
    }
    return IoResult<IdeProcessSpec>::Success(std::move(spec));
  }

  if (const auto* target = std::get_if<ProjectTargetLaunch>(&config.launch)) {
    if (!target_plan || target_plan->mode != sdk::LaunchMode::LocalExecutable || target_plan->program.empty()) {
      return IoResult<IdeProcessSpec>::Failure(
          {IoErrorCode::NotFound, "Target executable could not be resolved. Build or sync the project first."});
    }
    if (HasPathSeparator(target_plan->program)) {
      std::error_code ec;
      if (!std::filesystem::exists(target_plan->program, ec)) {
        return IoResult<IdeProcessSpec>::Failure(
            {IoErrorCode::NotFound, "Executable not found: " + target_plan->program});
      }
    }
    IdeProcessSpec spec;
    spec.executable = target_plan->program;
    spec.arguments = target_plan->args;
    spec.arguments.reserve(spec.arguments.size() + target->args.size());
    for (const auto& a : target->args) {
      spec.arguments.push_back(ExpandLaunchVariables(a, workspace_dir));
    }
    const std::string user_cwd = ExpandLaunchVariables(target->cwd, workspace_dir);
    if (!user_cwd.empty()) {
      spec.working_directory = user_cwd;
    } else if (!target_plan->cwd.empty()) {
      spec.working_directory = target_plan->cwd;
    } else if (!workspace_dir.empty()) {
      spec.working_directory = std::string(workspace_dir);
    }
    spec.environment = target_plan->env;
    for (const auto& [k, v] : target->env) {
      if (!k.empty()) {
        spec.environment[k] = ExpandLaunchVariables(v, workspace_dir);
      }
    }
    return IoResult<IdeProcessSpec>::Success(std::move(spec));
  }

  return IoResult<IdeProcessSpec>::Failure(
      {IoErrorCode::Unsupported, "Attach configuration only supports debugging"});
}

IoResult<sdk::DapLaunchSpec> BuildDapLaunchSpec(const RunConfiguration& config,
    const std::optional<sdk::LaunchPlan>& target_plan, std::string_view workspace_dir) {
  if (const auto* exec = std::get_if<ExecutableLaunch>(&config.launch)) {
    const std::string program = ExpandLaunchVariables(exec->program, workspace_dir);
    if (program.empty()) {
      return IoResult<sdk::DapLaunchSpec>::Failure({IoErrorCode::NotFound, "Executable path is empty"});
    }
    Json launch{
        {"request", "launch"},
        {"program", program},
    };
    if (!exec->args.empty()) {
      Json arr = Json::array();
      for (const auto& a : exec->args) {
        arr.push_back(ExpandLaunchVariables(a, workspace_dir));
      }
      launch["args"] = std::move(arr);
    }
    const std::string cwd = !exec->cwd.empty() ? ExpandLaunchVariables(exec->cwd, workspace_dir)
                                               : std::string(workspace_dir);
    if (!cwd.empty()) {
      launch["cwd"] = cwd;
    }
    if (!exec->env.empty()) {
      std::map<std::string, std::string, std::less<>> expanded;
      for (const auto& [k, v] : exec->env) {
        if (!k.empty()) {
          expanded[k] = ExpandLaunchVariables(v, workspace_dir);
        }
      }
      MergeEnvIntoLaunchJson(launch, expanded);
    }
    if (exec->stop_on_entry) {
      launch["stopOnEntry"] = true;
    }
    MergeExtraDapJson(launch, config.extra_dap_json);
    return IoResult<sdk::DapLaunchSpec>::Success(sdk::DapLaunchSpec{
        .adapter_id = config.debug_adapter_id,
        .launch_arguments_json = launch.dump(),
    });
  }

  if (const auto* attach = std::get_if<AttachLaunch>(&config.launch)) {
    const std::string proc = ExpandLaunchVariables(attach->process_name, workspace_dir);
    if (attach->pid <= 0 && proc.empty() && config.extra_dap_json.empty()) {
      return IoResult<sdk::DapLaunchSpec>::Failure(
          {IoErrorCode::NotFound, "Attach configuration requires a process ID or process name"});
    }
    Json args{{"request", "attach"}};
    if (attach->pid > 0) {
      args["pid"] = attach->pid;
    }
    if (!proc.empty()) {
      args["program"] = proc;
    }
    if (attach->wait_for_process) {
      args["waitFor"] = true;
    }
    MergeExtraDapJson(args, config.extra_dap_json);
    return IoResult<sdk::DapLaunchSpec>::Success(sdk::DapLaunchSpec{
        .adapter_id = config.debug_adapter_id,
        .launch_arguments_json = args.dump(),
    });
  }

  if (const auto* target = std::get_if<ProjectTargetLaunch>(&config.launch)) {
    if (!target_plan) {
      return IoResult<sdk::DapLaunchSpec>::Failure(
          {IoErrorCode::Unsupported, "Selected run configuration does not support debugging on this target"});
    }

    if (target_plan->custom_debug_spec) {
      sdk::DapLaunchSpec spec = *target_plan->custom_debug_spec;
      if (!config.debug_adapter_id.empty()) {
        spec.adapter_id = config.debug_adapter_id;
        spec.adapter_executable.clear();
      }
      Json launch = Json::object();
      if (!spec.launch_arguments_json.empty()) {
        Json parsed = Json::parse(spec.launch_arguments_json, nullptr, false);
        if (parsed.is_object()) {
          launch = std::move(parsed);
        }
      }
      if (!target->args.empty()) {
        Json arr = (launch.contains("args") && launch["args"].is_array()) ? launch["args"] : Json::array();
        for (const auto& a : target->args) {
          arr.push_back(ExpandLaunchVariables(a, workspace_dir));
        }
        launch["args"] = std::move(arr);
      }
      if (!target->cwd.empty()) {
        launch["cwd"] = ExpandLaunchVariables(target->cwd, workspace_dir);
      }
      if (!target->env.empty()) {
        std::map<std::string, std::string, std::less<>> expanded;
        for (const auto& [k, v] : target->env) {
          if (!k.empty()) {
            expanded[k] = ExpandLaunchVariables(v, workspace_dir);
          }
        }
        MergeEnvIntoLaunchJson(launch, expanded);
      }
      if (target->stop_on_entry) {
        launch["stopOnEntry"] = true;
      }
      MergeExtraDapJson(launch, config.extra_dap_json);
      spec.launch_arguments_json = launch.dump();
      return IoResult<sdk::DapLaunchSpec>::Success(std::move(spec));
    }

    if (target_plan->mode != sdk::LaunchMode::LocalExecutable || target_plan->program.empty()) {
      return IoResult<sdk::DapLaunchSpec>::Failure(
          {IoErrorCode::Unsupported, "Selected run configuration does not support debugging on this target"});
    }

    Json launch{
        {"request", "launch"},
        {"program", target_plan->program},
    };
    Json all_args = Json::array();
    for (const auto& a : target_plan->args) {
      all_args.push_back(a);
    }
    for (const auto& a : target->args) {
      all_args.push_back(ExpandLaunchVariables(a, workspace_dir));
    }
    if (!all_args.empty()) {
      launch["args"] = std::move(all_args);
    }
    const std::string user_cwd = ExpandLaunchVariables(target->cwd, workspace_dir);
    const std::string eff_cwd = !user_cwd.empty()
                                    ? user_cwd
                                    : (!target_plan->cwd.empty() ? target_plan->cwd : std::string(workspace_dir));
    if (!eff_cwd.empty()) {
      launch["cwd"] = eff_cwd;
    }
    std::map<std::string, std::string, std::less<>> merged_env(target_plan->env.begin(), target_plan->env.end());
    for (const auto& [k, v] : target->env) {
      if (!k.empty()) {
        merged_env[k] = ExpandLaunchVariables(v, workspace_dir);
      }
    }
    if (!merged_env.empty()) {
      MergeEnvIntoLaunchJson(launch, merged_env);
    }
    if (target->stop_on_entry) {
      launch["stopOnEntry"] = true;
    }
    MergeExtraDapJson(launch, config.extra_dap_json);
    return IoResult<sdk::DapLaunchSpec>::Success(sdk::DapLaunchSpec{
        .adapter_id = !config.debug_adapter_id.empty() ? config.debug_adapter_id : target_plan->debug_adapter_id,
        .launch_arguments_json = launch.dump(),
    });
  }

  return IoResult<sdk::DapLaunchSpec>::Failure({IoErrorCode::Unsupported, "Unsupported run configuration"});
}

bool IsValidOptionalJsonObject(std::string_view json_text) {
  std::size_t start = 0;
  while (start < json_text.size() && std::isspace(static_cast<unsigned char>(json_text[start]))) {
    ++start;
  }
  if (start == json_text.size()) {
    return true;
  }
  const Json parsed = Json::parse(json_text, nullptr, false);
  return parsed.is_object();
}

} // namespace detail
} // namespace huxerui::ide
