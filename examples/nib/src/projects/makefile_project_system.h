#pragma once

/// @file
/// @brief Built-in Makefile ProjectSystem for Nib (`Makefile` / `GNUmakefile`).
///
/// Statically discovers common top-level targets without invoking `make` on folder open,
/// exposing clean Build / Test / Clean / Run tasks and configurations.

#include "projects/project_helpers.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nib::projects {

class MakefileProjectSystem final : public huxerui::ide::sdk::ProjectSystem {
public:
  explicit MakefileProjectSystem(std::weak_ptr<huxerui::ide::ProjectManager> projects)
      : projects_(std::move(projects)) {}

  huxerui::Task<huxerui::ide::sdk::ProjectProbeResult> ProbeAsync(std::string directory_uri) override {
    using namespace huxerui::ide;
    const auto local_opt = VfsRegistry::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return sdk::ProjectProbeResult{};
    }
    const auto makefile = FindMakefile(std::filesystem::path(*local_opt));
    if (!makefile) {
      co_return sdk::ProjectProbeResult{};
    }
    co_return sdk::ProjectProbeResult{
        .detected = true,
        .project_name = std::filesystem::path(*local_opt).filename().string(),
        .confidence = 50,
        .marker_uris = {VfsRegistry::LocalPathToUri(makefile->string())},
    };
  }

  huxerui::Task<huxerui::ide::ProjectSnapshot> SyncAsync(
      std::string directory_uri,
      std::optional<std::string>,
      std::shared_ptr<huxerui::ide::sdk::OutputSink>
  ) override {
    using namespace huxerui::ide;
    const auto local_opt = VfsRegistry::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return ProjectSnapshot{};
    }
    const std::filesystem::path root(*local_opt);
    const auto makefile = FindMakefile(root);
    if (!makefile) {
      co_return ProjectSnapshot{};
    }
    const std::string norm_uri = VfsRegistry::NormalizeUri(directory_uri);
    const std::string name = root.filename().string();

    ProjectSnapshot snap;
    snap.system_id = "makefile";
    snap.root_uri = norm_uri;
    snap.name = name;
    snap.modules.push_back(sdk::ProjectModule{
        .id = name,
        .name = name,
        .root_uri = norm_uri,
        .languages = {"makefile"},
    });

    const auto text = ReadLocalFileText(*makefile);
    const auto targets = text ? ExtractMakeTargets(*text) : std::vector<std::string>{};
    bool has_run = false;
    bool has_test = false;
    for (const auto& t : targets) {
      std::string cat = "build";
      if (t == "test" || t == "check") {
        cat = "test";
        has_test = true;
      } else if (t == "clean" || t == "distclean") {
        cat = "clean";
      } else if (t == "run") {
        has_run = true;
      }
      snap.tasks.push_back(sdk::ProjectTask{
          .id = "make:" + t,
          .name = "make " + t,
          .module_id = name,
          .category = cat,
      });
    }
    if (snap.tasks.empty()) {
      snap.tasks.push_back(sdk::ProjectTask{
          .id = "make:all",
          .name = "make",
          .module_id = name,
          .category = "build",
      });
    }
    if (has_run) {
      snap.run_configs.push_back(sdk::RunConfig{
          .id = "make:run",
          .name = "make run",
          .module_id = name,
          .build_task_id = "make:" + targets.front(),
          .kind = "app",
          .supports_debug = false,
      });
    } else if (has_test) {
      snap.run_configs.push_back(sdk::RunConfig{
          .id = "make:test",
          .name = "make test",
          .module_id = name,
          .build_task_id = "make:" + targets.front(),
          .kind = "test",
          .supports_debug = false,
      });
    } else {
      snap.run_configs.push_back(sdk::RunConfig{
          .id = snap.tasks.front().id,
          .name = snap.tasks.front().name,
          .module_id = name,
          .build_task_id = snap.tasks.front().id,
          .kind = "app",
          .supports_debug = false,
      });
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
      std::optional<std::string>,
      std::shared_ptr<huxerui::ide::sdk::OutputSink> output
  ) override {
    using namespace huxerui::ide;
    const auto local_opt = VfsRegistry::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return 1;
    }
    IdeProcessSpec spec;
    spec.executable = "make";
    spec.working_directory = *local_opt;
    if (task_id.starts_with("make:")) {
      const std::string tgt = task_id.substr(5);
      if (!tgt.empty()) {
        spec.arguments.push_back(tgt);
      }
    }
    co_return co_await EmitCommandAndRunAsync(projects_, std::move(spec), std::move(output));
  }

  huxerui::Task<std::int32_t> RunConfigurationAsync(
      std::string directory_uri,
      std::string run_config_id,
      std::optional<std::string> device_id,
      std::shared_ptr<huxerui::ide::sdk::OutputSink> output
  ) override {
    co_return co_await RunTaskAsync(
        std::move(directory_uri), std::move(run_config_id), std::move(device_id), std::move(output));
  }

  huxerui::Task<std::vector<huxerui::ide::sdk::TargetDevice>> ListDevicesAsync(std::string) override {
    const std::string host_plat = HostDesktopPlatform();
    if (host_plat.empty()) {
      co_return std::vector<huxerui::ide::sdk::TargetDevice>{};
    }
    co_return std::vector<huxerui::ide::sdk::TargetDevice>{
        huxerui::ide::sdk::TargetDevice{
            .id = "host:" + host_plat,
            .name = HostDesktopDisplayName(),
            .platform = host_plat,
            .online = true,
        },
    };
  }

  huxerui::Task<std::optional<huxerui::ide::sdk::DapLaunchSpec>> PrepareDebugAsync(
      std::string,
      std::string,
      std::optional<std::string>
  ) override {
    co_return std::nullopt;
  }

private:
  static std::optional<std::filesystem::path> FindMakefile(const std::filesystem::path& root) {
    std::error_code ec;
    for (const char* name : {"GNUmakefile", "Makefile", "makefile"}) {
      const std::filesystem::path p = root / name;
      if (std::filesystem::is_regular_file(p, ec)) {
        return p;
      }
    }
    return std::nullopt;
  }

  static std::vector<std::string> ExtractMakeTargets(std::string_view text) {
    std::vector<std::string> out;
    std::set<std::string, std::less<>> seen;
    std::size_t pos = 0;
    while (pos < text.size() && out.size() < 24) {
      const std::size_t nl = text.find('\n', pos);
      std::string_view line = nl == std::string_view::npos ? text.substr(pos) : text.substr(pos, nl - pos);
      pos = (nl == std::string_view::npos) ? text.size() : (nl + 1);
      if (line.empty() || std::isspace(static_cast<unsigned char>(line.front())) || line.front() == '#' ||
          line.front() == '.') {
        continue;
      }
      const std::size_t colon = line.find(':');
      if (colon == std::string_view::npos || colon == 0) {
        continue;
      }
      if (colon + 1 < line.size() && line[colon + 1] == '=') {
        continue; // Variable assignment `FOO := bar`.
      }
      const std::string_view name = line.substr(0, colon);
      if (name.find('=') != std::string_view::npos || name.find('%') != std::string_view::npos ||
          name.find('$') != std::string_view::npos || name.find(' ') != std::string_view::npos) {
        continue;
      }
      std::string target(name);
      if (seen.insert(target).second) {
        out.push_back(std::move(target));
      }
    }
    return out;
  }

  std::weak_ptr<huxerui::ide::ProjectManager> projects_;
};

} // namespace nib::projects
