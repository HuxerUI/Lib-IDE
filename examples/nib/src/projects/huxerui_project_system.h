#pragma once

/// @file
/// @brief Built-in HuxerUI CLI ProjectSystem for Nib (`HuxerUIProject.cmake` + `huxerui` CLI).
///
/// Detects both HuxerUI App and Library repositories (including automatic discovery of all
/// `examples/*` apps), enumerates real connected Android/iOS/Desktop/Web devices via
/// `huxerui devices`, and runs `huxerui build` / `huxerui run` / `huxerui package` / `huxerui doctor`.

#include "projects/project_helpers.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nib::projects {

class HuxerUIProjectSystem final : public huxerui::ide::sdk::ProjectSystem {
public:
  explicit HuxerUIProjectSystem(std::weak_ptr<huxerui::ide::ProjectManager> projects)
      : projects_(std::move(projects)) {}

  huxerui::Task<huxerui::ide::sdk::ProjectProbeResult> ProbeAsync(std::string directory_uri) override {
    using namespace huxerui::ide;
    const auto local_opt = VfsRegistry::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return sdk::ProjectProbeResult{};
    }
    const std::filesystem::path plan_path = std::filesystem::path(*local_opt) / "HuxerUIProject.cmake";
    const auto plan = ParseHuxerProjectFile(plan_path);
    if (!plan) {
      co_return sdk::ProjectProbeResult{};
    }
    co_return sdk::ProjectProbeResult{
        .detected = true,
        .project_name = plan->name.empty() ? std::filesystem::path(*local_opt).filename().string() : plan->name,
        .confidence = 95,
        .marker_uris = {VfsRegistry::LocalPathToUri(plan_path.string())},
    };
  }

  huxerui::Task<huxerui::ide::ProjectSnapshot> SyncAsync(
      std::string directory_uri,
      std::optional<std::string> requested_variant_id,
      std::shared_ptr<huxerui::ide::sdk::OutputSink> output
  ) override {
    using namespace huxerui::ide;
    const auto local_opt = VfsRegistry::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return ProjectSnapshot{};
    }
    const std::filesystem::path root(*local_opt);
    const auto plan = ParseHuxerProjectFile(root / "HuxerUIProject.cmake");
    if (!plan) {
      co_return ProjectSnapshot{};
    }

    std::string active_variant = requested_variant_id.value_or(std::string{});
    {
      std::lock_guard lock(mutex_);
      if (active_variant.empty()) {
        if (const auto it = active_variants_.find(directory_uri); it != active_variants_.end()) {
          active_variant = it->second;
        } else {
          active_variant = "debug";
        }
      }
      if (active_variant != "debug" && active_variant != "release") {
        active_variant = "debug";
      }
      active_variants_[directory_uri] = active_variant;
    }

    const std::string host_plat = HostDesktopPlatform();
    const std::string default_plat = host_plat.empty() ? std::string("web") : host_plat;
    const std::string proj_name = plan->name.empty() ? root.filename().string() : plan->name;

    ProjectSnapshot snap;
    snap.system_id = "huxerui";
    snap.root_uri = VfsRegistry::NormalizeUri(directory_uri);
    snap.name = proj_name;
    snap.variants = {
        sdk::BuildVariant{.id = "debug", .name = "Debug", .target_platform = default_plat},
        sdk::BuildVariant{.id = "release", .name = "Release", .target_platform = default_plat},
    };
    snap.active_variant_id = active_variant;

    // Discover main module and (for library repos) all example app modules under examples/*.
    snap.modules.push_back(sdk::ProjectModule{
        .id = plan->target.empty() ? proj_name : plan->target,
        .name = proj_name,
        .root_uri = snap.root_uri,
        .languages = {"cpp", "cmake"},
        .source_root_uris = {VfsRegistry::LocalPathToUri((root / "src").string())},
    });

    std::vector<ExampleEntry> examples;
    if (plan->kind == "library") {
      examples = DiscoverExamples(root);
      for (const auto& ex : examples) {
        snap.modules.push_back(sdk::ProjectModule{
            .id = "example:" + ex.dir_name,
            .name = ex.display_name,
            .root_uri = VfsRegistry::LocalPathToUri(ex.dir_path.string()),
            .languages = {"cpp", "cmake"},
            .source_root_uris = {VfsRegistry::LocalPathToUri((ex.dir_path / "src").string())},
        });
      }
    }

    if (plan->kind == "app") {
      snap.tasks.push_back(sdk::ProjectTask{
          .id = "huxerui:build:selected",
          .name = "Build " + proj_name,
          .module_id = snap.modules.front().id,
          .category = "build",
      });
      snap.tasks.push_back(sdk::ProjectTask{
          .id = "huxerui:build:web",
          .name = "Build " + proj_name + " (Web)",
          .module_id = snap.modules.front().id,
          .category = "build",
      });
      snap.tasks.push_back(sdk::ProjectTask{
          .id = "huxerui:package:selected",
          .name = "Package " + proj_name,
          .module_id = snap.modules.front().id,
          .category = "package",
      });
      snap.run_configs.push_back(sdk::RunConfig{
          .id = "huxerui:run:app",
          .name = proj_name,
          .module_id = snap.modules.front().id,
          .build_task_id = "huxerui:build:selected",
          .kind = "app",
          .supports_debug = !host_plat.empty(),
      });
    } else {
      // Library project: expose Build Library + Build/Run for each example app.
      for (const auto& ex : examples) {
        const std::string build_id = "huxerui:build:example:" + ex.dir_name;
        snap.tasks.push_back(sdk::ProjectTask{
            .id = build_id,
            .name = "Build " + ex.display_name,
            .module_id = "example:" + ex.dir_name,
            .category = "build",
        });
        snap.tasks.push_back(sdk::ProjectTask{
            .id = "huxerui:build:web:example:" + ex.dir_name,
            .name = "Build " + ex.display_name + " (Web)",
            .module_id = "example:" + ex.dir_name,
            .category = "build",
        });
        snap.tasks.push_back(sdk::ProjectTask{
            .id = "huxerui:package:example:" + ex.dir_name,
            .name = "Package " + ex.display_name,
            .module_id = "example:" + ex.dir_name,
            .category = "package",
        });
        snap.run_configs.push_back(sdk::RunConfig{
            .id = "huxerui:run:example:" + ex.dir_name,
            .name = ex.display_name,
            .module_id = "example:" + ex.dir_name,
            .build_task_id = build_id,
            .kind = "app",
            .supports_debug = !host_plat.empty(),
        });
      }
      snap.tasks.push_back(sdk::ProjectTask{
          .id = "huxerui:build:library",
          .name = "Build Library (" + proj_name + ")",
          .module_id = snap.modules.front().id,
          .category = "build",
      });
    }

    snap.tasks.push_back(sdk::ProjectTask{
        .id = "huxerui:doctor",
        .name = "HuxerUI Doctor",
        .module_id = snap.modules.front().id,
        .category = "test",
    });

    // Expose HuxerUI compile_commands.json (when built) and SDK/project fallback include paths
    // so C/C++ LSP servers resolve <huxerui/huxerui.h> even before the first build finishes.
    const auto cc_dir = FindExistingCompileCommandsDir(root, examples, default_plat, active_variant);
    const auto sdk_home = ResolveHuxeruiSdkHome();
    if (cc_dir || sdk_home) {
      sdk::LanguageWorkspaceEnv env;
      env.workspace_root_uri = snap.root_uri;
      env.language_id = "cpp";
      if (cc_dir && !cc_dir->empty()) {
        env.properties["cpp.compile_commands_dir"] = *cc_dir;
      }
      env.toolchain_root = sdk_home;

      std::error_code ec;
      const bool modules_only =
          std::filesystem::is_regular_file(root / "mcpp.toml", ec) &&
          !std::filesystem::is_regular_file(root / "CMakeLists.txt", ec);
      env.properties["cpp.standard"] = modules_only ? "c++23" : "c++20";
      env.properties["cpp.extra_flags"] = "-Wno-unknown-attributes";

      if (sdk_home) {
        const std::filesystem::path sdk_inc = std::filesystem::path(*sdk_home) / "include";
        if (std::filesystem::is_directory(sdk_inc, ec)) {
          env.properties["cpp.system_include_dirs"] = sdk_inc.string();
        }
      }

      std::string include_dirs;
      auto append_inc_dir = [&](const std::filesystem::path& dir) {
        if (std::filesystem::is_directory(dir, ec)) {
          if (!include_dirs.empty()) {
            include_dirs.push_back('\n');
          }
          include_dirs.append(dir.string());
        }
      };
      append_inc_dir(root / "include");
      append_inc_dir(root / "src");
      if (cc_dir) {
        const std::filesystem::path res_root = std::filesystem::path(*cc_dir) / "huxerui-resources";
        if (std::filesystem::is_directory(res_root, ec)) {
          for (const auto& entry : std::filesystem::directory_iterator(res_root, ec)) {
            if (entry.is_directory(ec)) {
              append_inc_dir(entry.path() / "include");
            }
          }
        }
      }
      if (!include_dirs.empty()) {
        env.properties["cpp.include_dirs"] = std::move(include_dirs);
      }

      snap.language_envs.push_back(std::move(env));
    }

    if (output) {
      co_await output->OnOutputAsync(
          "Synced HuxerUI " + plan->kind + " project '" + proj_name + "' (" +
              std::to_string(snap.run_configs.size()) + " run config(s), variant=" + active_variant + ")\n",
          false
      );
    }

    co_return snap;
  }

  huxerui::Task<huxerui::ide::sdk::Subscription<>> SubscribeEventsAsync(
      std::string,
      std::shared_ptr<huxerui::ide::sdk::ProjectEventSink>
  ) override {
    co_return huxerui::ide::sdk::Subscription<>{};
  }

  huxerui::Task<std::int32_t> RunTaskAsync(
      std::string directory_uri,
      std::string task_id,
      std::optional<std::string> device_id,
      std::shared_ptr<huxerui::ide::sdk::OutputSink> output
  ) override {
    using namespace huxerui::ide;
    const auto local_opt = VfsRegistry::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return 1;
    }
    const std::string variant = ActiveVariantFor(directory_uri);
    const auto [platform, cli_device] = ResolveTargetPlatformAndDevice(device_id);

    IdeProcessSpec spec;
    spec.executable = "huxerui";
    spec.working_directory = *local_opt;

    if (task_id == "huxerui:doctor") {
      spec.arguments = {"doctor", platform};
    } else if (task_id == "huxerui:build:library") {
      spec.arguments = {"build", platform, "--config", variant};
    } else if (task_id == "huxerui:build:selected") {
      spec.arguments = {"build", platform, "--config", variant};
      if (!cli_device.empty()) {
        spec.arguments.push_back("--device");
        spec.arguments.push_back(cli_device);
      }
    } else if (task_id == "huxerui:build:web") {
      spec.arguments = {"build", "web", "--config", variant};
    } else if (task_id == "huxerui:package:selected") {
      spec.arguments = {"package", platform, "--config", "release"};
    } else if (task_id.starts_with("huxerui:package:example:")) {
      const std::string ex = task_id.substr(std::string_view("huxerui:package:example:").size());
      spec.arguments = {"package", platform, "--config", "release", "-e", ex};
    } else if (task_id.starts_with("huxerui:build:web:example:")) {
      const std::string ex = task_id.substr(std::string_view("huxerui:build:web:example:").size());
      spec.arguments = {"build", "web", "--config", variant, "-e", ex};
    } else if (task_id.starts_with("huxerui:build:example:")) {
      const std::string ex = task_id.substr(std::string_view("huxerui:build:example:").size());
      spec.arguments = {"build", platform, "--config", variant, "-e", ex};
      if (!cli_device.empty()) {
        spec.arguments.push_back("--device");
        spec.arguments.push_back(cli_device);
      }
    } else {
      spec.arguments = {"build", platform, "--config", variant};
    }

    co_return co_await EmitCommandAndRunAsync(projects_, std::move(spec), std::move(output));
  }

  huxerui::Task<std::int32_t> RunConfigurationAsync(
      std::string directory_uri,
      std::string run_config_id,
      std::optional<std::string> device_id,
      std::shared_ptr<huxerui::ide::sdk::OutputSink> output
  ) override {
    using namespace huxerui::ide;
    const auto local_opt = VfsRegistry::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return 1;
    }
    const std::string variant = ActiveVariantFor(directory_uri);
    const auto [platform, cli_device] = ResolveTargetPlatformAndDevice(device_id);

    IdeProcessSpec spec;
    spec.executable = "huxerui";
    spec.working_directory = *local_opt;
    spec.arguments = {"run", platform, "--config", variant};

    if (run_config_id.starts_with("huxerui:run:example:")) {
      const std::string ex = run_config_id.substr(std::string_view("huxerui:run:example:").size());
      spec.arguments.push_back("-e");
      spec.arguments.push_back(ex);
    }
    if (!cli_device.empty()) {
      spec.arguments.push_back("--device");
      spec.arguments.push_back(cli_device);
    }

    co_return co_await EmitCommandAndRunAsync(projects_, std::move(spec), std::move(output));
  }

  huxerui::Task<std::vector<huxerui::ide::sdk::TargetDevice>> ListDevicesAsync(std::string directory_uri) override {
    using namespace huxerui::ide;
    std::vector<sdk::TargetDevice> devices;
    const std::string host_plat = HostDesktopPlatform();
    if (!host_plat.empty()) {
      devices.push_back(sdk::TargetDevice{
          .id = "host:" + host_plat,
          .name = HostDesktopDisplayName(),
          .platform = host_plat,
          .online = true,
      });
    }
    devices.push_back(sdk::TargetDevice{
        .id = "host:web",
        .name = "Web Browser (WASM)",
        .platform = "web",
        .online = true,
    });

    if (IsSubprocessSupported()) {
      IdeProcessSpec spec;
      spec.executable = "huxerui";
      spec.arguments = {"devices"};
      if (const auto local = VfsRegistry::UriToLocalPath(directory_uri)) {
        spec.working_directory = *local;
      }
      spec.timeout_ms = 6000;
      auto cap = co_await RunProcessCaptureAsync(std::move(spec));
      if (cap.Succeeded()) {
        AppendParsedCliDevices(cap.Value(), devices);
      }
    }

    {
      std::lock_guard lock(mutex_);
      device_platform_map_.clear();
      for (const auto& d : devices) {
        device_platform_map_[d.id] = d.platform;
      }
    }
    co_return devices;
  }

  huxerui::Task<std::optional<huxerui::ide::sdk::DapLaunchSpec>> PrepareDebugAsync(
      std::string directory_uri,
      std::string run_config_id,
      std::optional<std::string> device_id
  ) override {
    using namespace huxerui::ide;
    const auto local_opt = VfsRegistry::UriToLocalPath(directory_uri);
    const std::string host_plat = HostDesktopPlatform();
    if (!local_opt || host_plat.empty()) {
      co_return std::nullopt;
    }
    const auto [platform, cli_device] = ResolveTargetPlatformAndDevice(device_id);
    (void)cli_device;
    if (platform != host_plat) {
      co_return std::nullopt;
    }

    const std::filesystem::path root(*local_opt);
    std::filesystem::path project_dir = root;
    std::string target_name;
    if (run_config_id.starts_with("huxerui:run:example:")) {
      const std::string ex_dir = run_config_id.substr(std::string_view("huxerui:run:example:").size());
      project_dir = root / "examples" / ex_dir;
      if (const auto ex_plan = ParseHuxerProjectFile(project_dir / "HuxerUIProject.cmake")) {
        target_name = ex_plan->target.empty() ? ex_dir : ex_plan->target;
      } else {
        target_name = ex_dir;
      }
    } else if (const auto root_plan = ParseHuxerProjectFile(root / "HuxerUIProject.cmake")) {
      target_name = root_plan->target.empty() ? root.filename().string() : root_plan->target;
    }

    const std::string variant = ActiveVariantFor(directory_uri);
    const auto exe_path = LocateBuiltDesktopExecutable(project_dir, platform, variant, target_name);
    if (!exe_path) {
      co_return std::nullopt;
    }

    co_return sdk::DapLaunchSpec{
        .adapter_id = "lldb-dap",
        .adapter_executable = {},
        .adapter_arguments = {},
        .remote_endpoint = std::nullopt,
        .launch_arguments_json =
            "{\"program\":\"" + EscapeJsonString(exe_path->string()) +
            "\",\"cwd\":\"" + EscapeJsonString(project_dir.string()) + "\"}",
    };
  }

private:
  struct HuxerPlan final {
    std::string kind = "app";
    std::string name;
    std::string target;
  };

  struct ExampleEntry final {
    std::string dir_name;
    std::string display_name;
    std::filesystem::path dir_path;
  };

  static std::optional<HuxerPlan> ParseHuxerProjectFile(const std::filesystem::path& file_path) {
    const auto text = ReadLocalFileText(file_path);
    if (!text) {
      return std::nullopt;
    }
    // Extract embedded JSON inside `[=[ ... ]=]` in HuxerUIProject.cmake.
    const std::size_t open = text->find("[=[");
    const std::size_t close = open == std::string::npos ? std::string::npos : text->find("]=]", open + 3);
    HuxerPlan plan;
    if (open != std::string::npos && close != std::string::npos) {
      if (const auto json = ParseJson(std::string_view(*text).substr(open + 3, close - (open + 3)))) {
        plan.kind = json->GetString("kind", "app");
        plan.name = json->GetString("name", "");
        plan.target = json->GetString("target", "");
      }
    }
    return plan;
  }

  static std::vector<ExampleEntry> DiscoverExamples(const std::filesystem::path& root) {
    std::vector<ExampleEntry> out;
    const std::filesystem::path examples_dir = root / "examples";
    std::error_code ec;
    if (!std::filesystem::is_directory(examples_dir, ec)) {
      return out;
    }
    for (const auto& entry : std::filesystem::directory_iterator(examples_dir, ec)) {
      if (!entry.is_directory(ec)) {
        continue;
      }
      const auto plan = ParseHuxerProjectFile(entry.path() / "HuxerUIProject.cmake");
      if (!plan) {
        continue;
      }
      const std::string dir_name = entry.path().filename().string();
      out.push_back(ExampleEntry{
          .dir_name = dir_name,
          .display_name = plan->name.empty() ? dir_name : plan->name,
          .dir_path = entry.path(),
      });
    }
    std::sort(out.begin(), out.end(), [](const ExampleEntry& a, const ExampleEntry& b) {
      return a.dir_name < b.dir_name;
    });
    return out;
  }

  static std::optional<std::filesystem::path> LocateBuiltDesktopExecutable(
      const std::filesystem::path& project_dir,
      const std::string& platform,
      const std::string& variant,
      const std::string& target_name
  ) {
    const std::filesystem::path hux_build = project_dir / ".huxerui" / "build";
    std::error_code ec;
    if (!std::filesystem::is_directory(hux_build, ec)) {
      return std::nullopt;
    }
    for (const auto& home_dir : std::filesystem::directory_iterator(hux_build, ec)) {
      if (!home_dir.is_directory(ec)) {
        continue;
      }
      const std::filesystem::path out_dir = home_dir.path() / platform / variant;
      if (!std::filesystem::is_directory(out_dir, ec)) {
        continue;
      }
      if (platform == "macos") {
        if (!target_name.empty()) {
          const std::filesystem::path bundle_bin = out_dir / (target_name + ".app") / "Contents" / "MacOS" / target_name;
          if (std::filesystem::is_regular_file(bundle_bin, ec)) {
            return bundle_bin;
          }
        }
        for (const auto& entry : std::filesystem::directory_iterator(out_dir, ec)) {
          if (entry.is_directory(ec) && entry.path().extension() == ".app") {
            const std::string stem = entry.path().stem().string();
            const std::filesystem::path cand = entry.path() / "Contents" / "MacOS" / stem;
            if (std::filesystem::is_regular_file(cand, ec)) {
              return cand;
            }
          }
        }
      } else if (platform == "windows") {
        if (!target_name.empty()) {
          const std::filesystem::path exe = out_dir / (target_name + ".exe");
          if (std::filesystem::is_regular_file(exe, ec)) {
            return exe;
          }
        }
      } else {
        if (!target_name.empty()) {
          const std::filesystem::path bin = out_dir / target_name;
          if (std::filesystem::is_regular_file(bin, ec)) {
            return bin;
          }
        }
      }
    }
    return std::nullopt;
  }

  static std::optional<std::string> ResolveHuxeruiSdkHome() {
    std::error_code ec;
    auto is_valid_sdk = [&](const std::filesystem::path& dir) -> bool {
      return !dir.empty() && std::filesystem::is_regular_file(dir / "include" / "huxerui" / "huxerui.h", ec);
    };

    if (const char* env_home = std::getenv("HUXERUI_HOME"); env_home && *env_home != '\0') {
      const std::filesystem::path p(env_home);
      if (is_valid_sdk(p)) {
        return p.string();
      }
    }

    std::vector<std::filesystem::path> candidates;
#if defined(__APPLE__)
    if (const char* home = std::getenv("HOME"); home && *home != '\0') {
      candidates.push_back(std::filesystem::path(home) / "Library" / "Developer" / "HuxerUI");
    }
#elif defined(_WIN32)
    if (const char* local_app = std::getenv("LOCALAPPDATA"); local_app && *local_app != '\0') {
      candidates.push_back(std::filesystem::path(local_app) / "HuxerUI");
    }
    candidates.push_back(std::filesystem::path("C:\\HuxerUI"));
#elif defined(__linux__)
    if (const char* home = std::getenv("HOME"); home && *home != '\0') {
      candidates.push_back(std::filesystem::path(home) / ".local" / "share" / "huxerui");
    }
    candidates.push_back(std::filesystem::path("/usr/local/share/huxerui"));
#endif
    for (const auto& cand : candidates) {
      if (is_valid_sdk(cand)) {
        return cand.string();
      }
    }
    return std::nullopt;
  }

  static std::optional<std::string> FindExistingCompileCommandsDir(
      const std::filesystem::path& root,
      const std::vector<ExampleEntry>& examples,
      const std::string& platform,
      const std::string& variant
  ) {
    auto probe_base = [&](const std::filesystem::path& project_dir) -> std::optional<std::string> {
      std::error_code ec;
      const std::filesystem::path hux_build = project_dir / ".huxerui" / "build";
      if (std::filesystem::is_directory(hux_build, ec)) {
        auto find_newest = [&](const std::string& plat, const std::string& var) -> std::optional<std::string> {
          std::optional<std::filesystem::path> best;
          std::filesystem::file_time_type best_time{};
          for (const auto& home_dir : std::filesystem::directory_iterator(hux_build, ec)) {
            if (!home_dir.is_directory(ec)) {
              continue;
            }
            const std::filesystem::path cand = home_dir.path() / plat / var;
            const std::filesystem::path cc = cand / "compile_commands.json";
            if (!std::filesystem::is_regular_file(cc, ec)) {
              continue;
            }
            const auto mtime = std::filesystem::last_write_time(cc, ec);
            if (!best || (!ec && mtime > best_time)) {
              best = cand;
              best_time = mtime;
            }
          }
          return best ? std::optional<std::string>(best->string()) : std::nullopt;
        };

        if (auto exact = find_newest(platform, variant)) {
          return exact;
        }
        const std::string alt_variant = (variant == "debug") ? "release" : "debug";
        if (auto alt = find_newest(platform, alt_variant)) {
          return alt;
        }
        for (const char* fallback_plat : {"macos", "linux", "windows", "web"}) {
          if (platform == fallback_plat) {
            continue;
          }
          if (auto any = find_newest(fallback_plat, variant)) {
            return any;
          }
          if (auto any_alt = find_newest(fallback_plat, alt_variant)) {
            return any_alt;
          }
        }
      }

      for (const auto& fallback_dir : {project_dir, project_dir / "build"}) {
        if (std::filesystem::is_regular_file(fallback_dir / "compile_commands.json", ec)) {
          return fallback_dir.string();
        }
      }
      return std::nullopt;
    };

    if (auto found = probe_base(root)) {
      return found;
    }
    for (const auto& ex : examples) {
      if (auto found = probe_base(ex.dir_path)) {
        return found;
      }
    }
    return std::nullopt;
  }

  static void AppendParsedCliDevices(std::string_view stdout_text,
                                     std::vector<huxerui::ide::sdk::TargetDevice>& out) {
    std::string current_platform;
    std::vector<huxerui::ide::sdk::TargetDevice> ready;
    std::vector<huxerui::ide::sdk::TargetDevice> offline;

    std::size_t pos = 0;
    while (pos < stdout_text.size()) {
      const std::size_t nl = stdout_text.find('\n', pos);
      std::string_view line =
          nl == std::string_view::npos ? stdout_text.substr(pos) : stdout_text.substr(pos, nl - pos);
      if (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
      }
      pos = (nl == std::string_view::npos) ? stdout_text.size() : (nl + 1);

      if (line.starts_with("Platform ")) {
        std::string_view plat = line.substr(9);
        if (!plat.empty() && plat.back() == ':') {
          plat.remove_suffix(1);
        }
        current_platform = std::string(plat);
        continue;
      }
      if (current_platform.empty()) {
        continue;
      }
      while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) {
        line.remove_prefix(1);
      }
      if (!line.starts_with("[")) {
        continue;
      }
      const std::size_t close_br = line.find(']');
      if (close_br == std::string_view::npos) {
        continue;
      }
      const std::string_view state_str = line.substr(1, close_br - 1);
      if (state_str == "unavailable") {
        continue;
      }
      std::string_view rest = line.substr(close_br + 1);
      while (!rest.empty() && rest.front() == ' ') {
        rest.remove_prefix(1);
      }
      if (rest.empty()) {
        continue;
      }
      std::string dev_id;
      std::string dev_name;
      const std::size_t paren = rest.find(" (");
      if (paren != std::string_view::npos && rest.back() == ')') {
        dev_id = std::string(rest.substr(0, paren));
        dev_name = std::string(rest.substr(paren + 2, rest.size() - paren - 3));
      } else {
        dev_id = std::string(rest);
        dev_name = dev_id;
      }
      huxerui::ide::sdk::TargetDevice dev{
          .id = current_platform + ":" + dev_id,
          .name = dev_name + " (" + current_platform + ")",
          .platform = current_platform,
          .online = (state_str == "ready"),
      };
      if (dev.online) {
        ready.push_back(std::move(dev));
      } else {
        offline.push_back(std::move(dev));
      }
    }

    for (auto& d : ready) {
      out.push_back(std::move(d));
    }
    // Keep up to 6 most recent simulators from the end (huxerui devices lists newest iOS runtimes last).
    const std::size_t max_offline = 6;
    const std::size_t start_idx = offline.size() > max_offline ? (offline.size() - max_offline) : 0;
    for (std::size_t i = offline.size(); i > start_idx; --i) {
      out.push_back(std::move(offline[i - 1]));
    }
  }

  std::string ActiveVariantFor(const std::string& directory_uri) const {
    std::lock_guard lock(mutex_);
    if (const auto it = active_variants_.find(directory_uri); it != active_variants_.end()) {
      return it->second;
    }
    return "debug";
  }

  std::pair<std::string, std::string> ResolveTargetPlatformAndDevice(const std::optional<std::string>& device_id) const {
    const std::string host_plat = HostDesktopPlatform();
    const std::string fallback_plat = host_plat.empty() ? std::string("web") : host_plat;
    if (!device_id || device_id->empty()) {
      return {fallback_plat, {}};
    }
    if (device_id->starts_with("host:")) {
      return {device_id->substr(5), {}};
    }
    const std::size_t colon = device_id->find(':');
    if (colon != std::string::npos) {
      return {device_id->substr(0, colon), device_id->substr(colon + 1)};
    }
    std::lock_guard lock(mutex_);
    if (const auto it = device_platform_map_.find(*device_id); it != device_platform_map_.end()) {
      return {it->second, *device_id};
    }
    return {fallback_plat, *device_id};
  }

  std::weak_ptr<huxerui::ide::ProjectManager> projects_;
  mutable std::mutex mutex_;
  std::map<std::string, std::string, std::less<>> active_variants_;
  std::map<std::string, std::string, std::less<>> device_platform_map_;
};

} // namespace nib::projects
