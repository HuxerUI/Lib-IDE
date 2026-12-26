#pragma once

/// @file
/// @brief Built-in CMake ProjectSystem for Nib (CMake File API v1 codemodel-v2 + CTest + compile_commands.json).
///
/// Honors the non-destructive first-open policy: initial probe/sync inspects existing build directories
/// (`build-tests`, `build`, `cmake-build-debug`, `cmake-build-release`) and CMake File API replies
/// without creating a `build/` folder on browse. Explicit Sync or Build writes the File API v1 query,
/// configures with `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`, and imports targets/executables/CTest.

#include "projects/project_helpers.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nib::projects {

class CMakeProjectSystem final : public huxerui::ide::sdk::ProjectSystem {
public:
  explicit CMakeProjectSystem(std::weak_ptr<huxerui::ide::ProjectManager> projects)
      : projects_(std::move(projects)) {}

  huxerui::Task<huxerui::ide::sdk::ProjectProbeResult> ProbeAsync(std::string directory_uri) override {
    using namespace huxerui::ide;
    const auto local_opt = VfsRegistry::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return sdk::ProjectProbeResult{};
    }
    const std::filesystem::path cmakelists = std::filesystem::path(*local_opt) / "CMakeLists.txt";
    const auto text = ReadLocalFileText(cmakelists);
    if (!text) {
      co_return sdk::ProjectProbeResult{};
    }
    std::string proj_name = ParseCmakeProjectName(*text);
    if (proj_name.empty()) {
      proj_name = std::filesystem::path(*local_opt).filename().string();
    }
    co_return sdk::ProjectProbeResult{
        .detected = true,
        .project_name = std::move(proj_name),
        .confidence = 85,
        .marker_uris = {VfsRegistry::LocalPathToUri(cmakelists.string())},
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
    const std::string norm_uri = VfsRegistry::NormalizeUri(directory_uri);

    bool is_explicit_sync = requested_variant_id.has_value();
    std::string variant;
    {
      std::lock_guard lock(mutex_);
      if (initial_probed_roots_.contains(norm_uri)) {
        is_explicit_sync = true;
      } else {
        initial_probed_roots_.insert(norm_uri);
      }
      if (requested_variant_id && !requested_variant_id->empty()) {
        variant = *requested_variant_id;
      } else if (const auto it = active_variants_.find(norm_uri); it != active_variants_.end()) {
        variant = it->second;
      } else {
        variant = "Debug";
      }
      active_variants_[norm_uri] = variant;
    }

    std::filesystem::path build_dir = ResolveBuildDir(root, variant);
    std::error_code ec;
    const bool build_dir_exists = std::filesystem::is_regular_file(build_dir / "CMakeCache.txt", ec);

    // Only run `cmake -S -B` on explicit user Sync (never pollute user folders on passive initial open
    // or silent post-build snapshot refreshes where `output` is null).
    if (is_explicit_sync && output && IsSubprocessSupported()) {
      WriteFileApiQuery(build_dir);
      IdeProcessSpec spec;
      spec.executable = "cmake";
      spec.working_directory = root.string();
      spec.arguments = {
          "-S", root.string(),
          "-B", build_dir.string(),
          "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
          "-DCMAKE_BUILD_TYPE=" + variant,
      };
      const std::int32_t rc = co_await EmitCommandAndRunAsync(projects_, std::move(spec), output);
      if (rc != 0 && output) {
        co_await output->OnOutputAsync("CMake configure exited with code " + std::to_string(rc) + "\n", true);
      }
    }

    ProjectSnapshot snap = BuildSnapshotFromDisk(root, norm_uri, build_dir, variant, build_dir_exists || is_explicit_sync);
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
    const std::filesystem::path root(*local_opt);
    const std::string norm_uri = VfsRegistry::NormalizeUri(directory_uri);
    const std::string variant = ActiveVariantFor(norm_uri);
    const std::filesystem::path build_dir = ResolveBuildDir(root, variant);

    std::error_code ec;
    if (!std::filesystem::is_regular_file(build_dir / "CMakeCache.txt", ec) || task_id == "cmake:configure") {
      WriteFileApiQuery(build_dir);
      IdeProcessSpec cfg;
      cfg.executable = "cmake";
      cfg.working_directory = root.string();
      cfg.arguments = {
          "-S", root.string(),
          "-B", build_dir.string(),
          "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
          "-DCMAKE_BUILD_TYPE=" + variant,
      };
      const std::int32_t cfg_rc = co_await EmitCommandAndRunAsync(projects_, std::move(cfg), output);
      if (cfg_rc != 0 || task_id == "cmake:configure") {
        co_return cfg_rc;
      }
    }

    if (task_id == "cmake:ctest") {
      IdeProcessSpec test_spec;
      test_spec.executable = "ctest";
      test_spec.working_directory = root.string();
      test_spec.arguments = {"--test-dir", build_dir.string(), "--output-on-failure"};
      co_return co_await EmitCommandAndRunAsync(projects_, std::move(test_spec), std::move(output));
    }

    IdeProcessSpec spec;
    spec.executable = "cmake";
    spec.working_directory = root.string();
    if (task_id == "cmake:clean") {
      spec.arguments = {"--build", build_dir.string(), "--target", "clean"};
    } else if (task_id.starts_with("cmake:build:")) {
      const std::string target = task_id.substr(std::string_view("cmake:build:").size());
      spec.arguments = {"--build", build_dir.string(), "--target", target, "--parallel"};
    } else {
      spec.arguments = {"--build", build_dir.string(), "--parallel"};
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
    if (run_config_id == "cmake:run:ctest") {
      const std::int32_t build_rc = co_await RunTaskAsync(directory_uri, "cmake:build_all", device_id, output);
      if (build_rc != 0) {
        co_return build_rc;
      }
      co_return co_await RunTaskAsync(directory_uri, "cmake:ctest", device_id, std::move(output));
    }

    const std::string norm_uri = VfsRegistry::NormalizeUri(directory_uri);
    std::string target_name;
    std::filesystem::path artifact_path;
    {
      std::lock_guard lock(mutex_);
      if (const auto it = target_artifacts_.find(norm_uri + "|" + run_config_id); it != target_artifacts_.end()) {
        target_name = it->second.target_name;
        artifact_path = it->second.artifact_path;
      }
    }
    if (!target_name.empty()) {
      const std::int32_t build_rc =
          co_await RunTaskAsync(directory_uri, "cmake:build:" + target_name, device_id, output);
      if (build_rc != 0) {
        co_return build_rc;
      }
    }
    std::error_code ec;
    if (artifact_path.empty() || !std::filesystem::is_regular_file(artifact_path, ec)) {
      if (output) {
        co_await output->OnOutputAsync(
            "error: Executable artifact not found. Run Sync Projects to refresh CMake File API targets.\n", true);
      }
      co_return 1;
    }
    IdeProcessSpec run_spec;
    run_spec.executable = artifact_path.string();
    run_spec.working_directory = *local_opt;
    co_return co_await EmitCommandAndRunAsync(projects_, std::move(run_spec), std::move(output));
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
      std::string directory_uri,
      std::string run_config_id,
      std::optional<std::string>
  ) override {
    using namespace huxerui::ide;
    const auto local_opt = VfsRegistry::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return std::nullopt;
    }
    const std::string norm_uri = VfsRegistry::NormalizeUri(directory_uri);
    std::filesystem::path artifact_path;
    {
      std::lock_guard lock(mutex_);
      if (const auto it = target_artifacts_.find(norm_uri + "|" + run_config_id); it != target_artifacts_.end()) {
        artifact_path = it->second.artifact_path;
      }
    }
    if (artifact_path.empty()) {
      co_return std::nullopt;
    }
    co_return sdk::DapLaunchSpec{
        .adapter_id = "lldb-dap",
        .adapter_executable = {},
        .adapter_arguments = {},
        .remote_endpoint = std::nullopt,
        .launch_arguments_json =
            "{\"program\":\"" + EscapeJsonString(artifact_path.string()) +
            "\",\"cwd\":\"" + EscapeJsonString(*local_opt) + "\"}",
    };
  }

private:
  struct TargetArtifactInfo final {
    std::string target_name;
    std::filesystem::path artifact_path;
  };

  struct DiscoveredTarget final {
    std::string id;
    std::string name;
    std::string type; // "EXECUTABLE", "STATIC_LIBRARY", "SHARED_LIBRARY", ...
    std::filesystem::path artifact_path;
  };

  static std::string ParseCmakeProjectName(std::string_view text) {
    const std::size_t idx = text.find("project(");
    if (idx == std::string_view::npos) {
      return {};
    }
    std::size_t p = idx + 8;
    while (p < text.size() && std::isspace(static_cast<unsigned char>(text[p]))) {
      ++p;
    }
    const std::size_t start = p;
    while (p < text.size() && !std::isspace(static_cast<unsigned char>(text[p])) && text[p] != ')') {
      ++p;
    }
    return std::string(text.substr(start, p - start));
  }

  static std::filesystem::path ResolveBuildDir(const std::filesystem::path& root, const std::string& variant) {
    std::error_code ec;
    // Reuse an existing configured build directory if present (e.g. build-tests or build).
    const std::vector<std::filesystem::path> candidates = {
        root / (variant == "Release" ? "cmake-build-release" : "cmake-build-debug"),
        root / "build-tests",
        root / "build",
    };
    for (const auto& cand : candidates) {
      if (std::filesystem::is_regular_file(cand / "CMakeCache.txt", ec)) {
        return cand;
      }
    }
    return root / (variant == "Release" ? "build-release" : "build");
  }

  static void WriteFileApiQuery(const std::filesystem::path& build_dir) {
    std::error_code ec;
    const std::filesystem::path query_dir = build_dir / ".cmake" / "api" / "v1" / "query";
    std::filesystem::create_directories(query_dir, ec);
    std::ofstream out(query_dir / "codemodel-v2", std::ios::binary | std::ios::trunc);
    (void)out;
  }

  static std::vector<DiscoveredTarget> ReadFileApiTargets(const std::filesystem::path& build_dir) {
    std::vector<DiscoveredTarget> targets;
    const std::filesystem::path reply_dir = build_dir / ".cmake" / "api" / "v1" / "reply";
    std::error_code ec;
    if (!std::filesystem::is_directory(reply_dir, ec)) {
      return targets;
    }
    std::filesystem::path newest_index;
    for (const auto& entry : std::filesystem::directory_iterator(reply_dir, ec)) {
      const std::string fname = entry.path().filename().string();
      if (fname.starts_with("index-") && fname.ends_with(".json")) {
        if (newest_index.empty() || fname > newest_index.filename().string()) {
          newest_index = entry.path();
        }
      }
    }
    if (newest_index.empty()) {
      return targets;
    }
    const auto idx_text = ReadLocalFileText(newest_index);
    const auto idx_json = idx_text ? ParseJson(*idx_text) : std::nullopt;
    if (!idx_json) {
      return targets;
    }
    const auto* objects = idx_json->Find("objects");
    if (!objects || !objects->IsArray()) {
      return targets;
    }
    std::string codemodel_file;
    for (const auto& obj : *objects->AsArray()) {
      if (obj.GetString("kind") == "codemodel") {
        codemodel_file = obj.GetString("jsonFile");
        break;
      }
    }
    if (codemodel_file.empty()) {
      return targets;
    }
    const auto cm_text = ReadLocalFileText(reply_dir / codemodel_file);
    const auto cm_json = cm_text ? ParseJson(*cm_text) : std::nullopt;
    if (!cm_json) {
      return targets;
    }
    const auto* configs = cm_json->Find("configurations");
    if (!configs || !configs->IsArray() || configs->AsArray()->empty()) {
      return targets;
    }
    const auto* tgt_refs = configs->AsArray()->front().Find("targets");
    if (!tgt_refs || !tgt_refs->IsArray()) {
      return targets;
    }
    for (const auto& ref : *tgt_refs->AsArray()) {
      const std::string tgt_file = ref.GetString("jsonFile");
      if (tgt_file.empty()) {
        continue;
      }
      const auto t_text = ReadLocalFileText(reply_dir / tgt_file);
      const auto t_json = t_text ? ParseJson(*t_text) : std::nullopt;
      if (!t_json) {
        continue;
      }
      DiscoveredTarget dt;
      dt.id = t_json->GetString("id");
      dt.name = t_json->GetString("name");
      dt.type = t_json->GetString("type");
      if (const auto* arts = t_json->Find("artifacts"); arts && arts->IsArray() && !arts->AsArray()->empty()) {
        const std::string rel = arts->AsArray()->front().GetString("path");
        if (!rel.empty()) {
          dt.artifact_path = std::filesystem::path(rel).is_absolute() ? std::filesystem::path(rel) : (build_dir / rel);
        }
      }
      if (!dt.name.empty()) {
        targets.push_back(std::move(dt));
      }
    }
    return targets;
  }

  huxerui::ide::ProjectSnapshot BuildSnapshotFromDisk(
      const std::filesystem::path& root,
      const std::string& norm_uri,
      const std::filesystem::path& build_dir,
      const std::string& variant,
      bool has_build_dir
  ) {
    using namespace huxerui::ide;
    const auto cm_text = ReadLocalFileText(root / "CMakeLists.txt");
    std::string proj_name = cm_text ? ParseCmakeProjectName(*cm_text) : std::string{};
    if (proj_name.empty()) {
      proj_name = root.filename().string();
    }

    ProjectSnapshot snap;
    snap.system_id = "cmake";
    snap.root_uri = norm_uri;
    snap.name = proj_name;
    snap.variants = {
        sdk::BuildVariant{.id = "Debug", .name = "Debug", .target_platform = HostDesktopPlatform()},
        sdk::BuildVariant{.id = "Release", .name = "Release", .target_platform = HostDesktopPlatform()},
    };
    snap.active_variant_id = variant;

    snap.tasks.push_back(sdk::ProjectTask{
        .id = "cmake:build_all",
        .name = "Build All (" + proj_name + ")",
        .category = "build",
    });
    snap.tasks.push_back(sdk::ProjectTask{
        .id = "cmake:configure",
        .name = "Configure & Export File API",
        .category = "build",
    });

    std::error_code ec;
    const std::filesystem::path ctest_file = build_dir / "CTestTestfile.cmake";
    const bool has_ctest = has_build_dir && std::filesystem::is_regular_file(ctest_file, ec);
    const std::string ctest_text = has_ctest ? ReadLocalFileText(ctest_file).value_or(std::string{}) : std::string{};
    if (has_ctest) {
      snap.tasks.push_back(sdk::ProjectTask{
          .id = "cmake:ctest",
          .name = "Run Tests (CTest)",
          .category = "test",
      });
      snap.run_configs.push_back(sdk::RunConfig{
          .id = "cmake:run:ctest",
          .name = "All Tests (CTest)",
          .build_task_id = "cmake:build_all",
          .kind = "test",
          .supports_debug = false,
      });
    }

    const auto targets = has_build_dir ? ReadFileApiTargets(build_dir) : std::vector<DiscoveredTarget>{};
    {
      std::lock_guard lock(mutex_);
      for (const auto& t : targets) {
        snap.modules.push_back(sdk::ProjectModule{
            .id = t.id.empty() ? t.name : t.id,
            .name = t.name,
            .root_uri = norm_uri,
            .languages = {"cpp"},
        });
        if (t.type == "EXECUTABLE") {
          const std::string build_tid = "cmake:build:" + t.name;
          const std::string run_id = "cmake:run:" + t.name;
          std::string lower_name = t.name;
          std::transform(lower_name.begin(), lower_name.end(), lower_name.begin(), [](unsigned char ch) {
            return static_cast<char>(std::tolower(ch));
          });
          const bool is_test_target =
              (!ctest_text.empty() && ctest_text.find(t.name) != std::string::npos) ||
              (lower_name.find("test") != std::string::npos);
          snap.tasks.push_back(sdk::ProjectTask{
              .id = build_tid,
              .name = "Build " + t.name,
              .module_id = t.id,
              .category = "build",
          });
          snap.run_configs.push_back(sdk::RunConfig{
              .id = run_id,
              .name = t.name,
              .module_id = t.id,
              .build_task_id = build_tid,
              .kind = is_test_target ? "test" : "app",
              .supports_debug = true,
          });
          target_artifacts_[norm_uri + "|" + run_id] = TargetArtifactInfo{
              .target_name = t.name,
              .artifact_path = t.artifact_path,
          };
        }
      }
    }

    if (snap.modules.empty()) {
      snap.modules.push_back(sdk::ProjectModule{
          .id = proj_name,
          .name = proj_name,
          .root_uri = norm_uri,
          .languages = {"cpp"},
      });
    }
    snap.tasks.push_back(sdk::ProjectTask{
        .id = "cmake:clean",
        .name = "Clean Build",
        .category = "clean",
    });

    if (std::filesystem::is_regular_file(build_dir / "compile_commands.json", ec)) {
      snap.language_envs.push_back(sdk::LanguageWorkspaceEnv{
          .workspace_root_uri = norm_uri,
          .language_id = "cpp",
          .properties = {{"cpp.compile_commands_dir", build_dir.string()}},
      });
    }

    return snap;
  }

  std::string ActiveVariantFor(const std::string& norm_uri) const {
    std::lock_guard lock(mutex_);
    if (const auto it = active_variants_.find(norm_uri); it != active_variants_.end()) {
      return it->second;
    }
    return "Debug";
  }

  std::weak_ptr<huxerui::ide::ProjectManager> projects_;
  mutable std::mutex mutex_;
  std::set<std::string, std::less<>> initial_probed_roots_;
  std::map<std::string, std::string, std::less<>> active_variants_;
  std::map<std::string, TargetArtifactInfo, std::less<>> target_artifacts_;
};

} // namespace nib::projects
