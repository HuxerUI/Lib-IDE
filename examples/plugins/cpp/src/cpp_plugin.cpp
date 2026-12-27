#include <huxerui/ide/contracts.bindings.h>
#include <huxerui/ide/uri.h>
#include <huxerui/pluginkit/plugin.h>
#include <huxerui/process.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace nib_cpp {

namespace pk = huxerui::pluginkit;
namespace sdk = huxerui::ide::sdk;

namespace {

std::string ReadSettingString(const pk::SettingValues& settings, std::string_view key) {
  if (const auto it = settings.find(key); it != settings.end()) {
    if (const auto* s = std::get_if<std::string>(&it->second)) {
      return *s;
    }
  }
  return {};
}

std::optional<std::string> ReadLocalFileText(const std::filesystem::path& path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    return std::nullopt;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return std::nullopt;
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

std::string HostDesktopPlatform() {
#if defined(__APPLE__)
#if TARGET_OS_IPHONE
  return {};
#else
  return "macos";
#endif
#elif defined(_WIN32)
  return "windows";
#elif defined(__linux__) && !defined(__ANDROID__)
  return "linux";
#else
  return {};
#endif
}

std::string HostDesktopDisplayName() {
#if defined(__APPLE__) && !TARGET_OS_IPHONE
  return "This Mac (macOS)";
#elif defined(_WIN32)
  return "This PC (Windows)";
#elif defined(__linux__) && !defined(__ANDROID__)
  return "This Machine (Linux)";
#else
  return "Local Host";
#endif
}

std::optional<std::string> FindExecutableOnPath(std::string_view executable) {
  if (executable.empty()) {
    return std::nullopt;
  }
  std::error_code ec;
  const std::filesystem::path direct(executable);
  if (direct.has_parent_path()) {
    return std::filesystem::is_regular_file(direct, ec) ? std::optional<std::string>(direct.string()) : std::nullopt;
  }

  std::optional<std::string> path_env;
#if defined(_MSC_VER)
  char* raw = nullptr;
  std::size_t len = 0;
  if (_dupenv_s(&raw, &len, "PATH") == 0 && raw) {
    if (*raw != '\0') {
      path_env = std::string(raw);
    }
    std::free(raw);
  }
#else
  if (const char* v = std::getenv("PATH"); v && *v != '\0') {
    path_env = std::string(v);
  }
#endif
  if (!path_env) {
    return std::nullopt;
  }

#if defined(_WIN32)
  constexpr char kSep = ';';
  const std::vector<std::string> exts = {"", ".exe", ".bat", ".cmd"};
#else
  constexpr char kSep = ':';
  const std::vector<std::string> exts = {""};
#endif

  std::size_t pos = 0;
  while (pos <= path_env->size()) {
    const std::size_t sep = path_env->find(kSep, pos);
    const std::string_view dir = sep == std::string::npos
                                     ? std::string_view(*path_env).substr(pos)
                                     : std::string_view(*path_env).substr(pos, sep - pos);
    if (!dir.empty()) {
      for (const auto& ext : exts) {
        const std::filesystem::path cand = std::filesystem::path(dir) / (std::string(executable) + ext);
        if (std::filesystem::is_regular_file(cand, ec)) {
          return cand.string();
        }
      }
    }
    if (sep == std::string::npos) {
      break;
    }
    pos = sep + 1;
  }
  return std::nullopt;
}

huxerui::Task<std::int32_t> EmitCommandAndRunAsync(
    huxerui::process::ProcessOptions opts,
    std::shared_ptr<sdk::OutputSink> output
) {
  using namespace huxerui::process;
  const auto inv_stop = co_await pk::GetInvocationStopToken();

  if (output) {
    std::string line = "$ " + opts.executable;
    for (const auto& arg : opts.arguments) {
      line.push_back(' ');
      if (arg.find(' ') != std::string::npos) {
        line.push_back('"');
        line += arg;
        line.push_back('"');
      } else {
        line += arg;
      }
    }
    line.push_back('\n');
    co_await output->OnOutputAsync(std::move(line), false);
  }

  opts.stdin_mode = StdioMode::Null;
  opts.stdout_mode = StdioMode::Pipe;
  opts.stderr_mode = StdioMode::Pipe;
  opts.create_process_group = true;
  opts.kill_on_destroy = true;

  auto spawned = co_await Process::SpawnAsync(std::move(opts));
  if (!spawned.Succeeded()) {
    if (output) {
      co_await output->OnOutputAsync("error: " + spawned.Error().message + "\n", true);
    }
    co_return 1;
  }

  auto proc = std::make_shared<Process>(std::move(spawned).Value());

  struct OutputChunk {
    std::string text;
    bool is_stderr = false;
  };
  struct StreamState {
    std::mutex mutex;
    std::deque<OutputChunk> queue;
    std::optional<huxerui::CallbackCompletion<void>> waiter;
    int open_streams = 0;

    void Wake() {
      std::optional<huxerui::CallbackCompletion<void>> w;
      {
        std::lock_guard lock(mutex);
        w = std::exchange(waiter, std::nullopt);
      }
      if (w) w->Complete();
    }

    void Push(OutputChunk chunk) {
      std::optional<huxerui::CallbackCompletion<void>> w;
      {
        std::lock_guard lock(mutex);
        queue.push_back(std::move(chunk));
        w = std::exchange(waiter, std::nullopt);
      }
      if (w) w->Complete();
    }

    void CloseStream() {
      std::optional<huxerui::CallbackCompletion<void>> w;
      {
        std::lock_guard lock(mutex);
        if (open_streams > 0) --open_streams;
        if (open_streams == 0) {
          w = std::exchange(waiter, std::nullopt);
        }
      }
      if (w) w->Complete();
    }
  };

  auto state = std::make_shared<StreamState>();
  std::stop_callback forward_cancel(inv_stop, [proc, state] {
    (void)proc->Terminate(true);
    state->Wake();
  });

  std::vector<std::thread> readers;
  auto launch_reader = [&](huxerui::IoResult<huxerui::InputStream> stream_res, bool is_err) {
    if (!stream_res.Succeeded()) {
      return;
    }
    {
      std::lock_guard lock(state->mutex);
      ++state->open_streams;
    }
    readers.emplace_back([stream = std::move(stream_res).Value(), is_err, state]() mutable {
      std::array<std::byte, 4096> buf{};
      for (;;) {
        auto r = stream.Read(buf);
        if (!r.Succeeded() || r.Value() == 0) {
          break;
        }
        state->Push(OutputChunk{std::string(reinterpret_cast<const char*>(buf.data()), r.Value()), is_err});
      }
      state->CloseStream();
    });
  };
  launch_reader(proc->TakeStdout(), false);
  launch_reader(proc->TakeStderr(), true);

  struct ReaderJoinGuard {
    std::shared_ptr<Process> proc;
    std::vector<std::thread>& threads;
    ~ReaderJoinGuard() {
      if (proc && proc->IsRunning()) {
        (void)proc->ForceKill(true);
      }
      for (auto& t : threads) {
        if (t.joinable()) t.join();
      }
    }
  } guard{proc, readers};

  for (;;) {
    std::deque<OutputChunk> batch;
    bool all_closed = false;
    {
      std::lock_guard lock(state->mutex);
      batch.swap(state->queue);
      all_closed = (state->open_streams == 0);
    }

    if (output) {
      for (auto& chunk : batch) {
        co_await output->OnOutputAsync(std::move(chunk.text), chunk.is_stderr);
      }
    }

    if (inv_stop.stop_requested()) {
      (void)proc->Terminate(true);
      break;
    }
    if (all_closed) {
      std::lock_guard lock(state->mutex);
      if (state->queue.empty()) break;
      continue;
    }

    co_await huxerui::AwaitCallback<void>(
        [state, inv_stop](huxerui::CallbackCompletion<void> complete) -> std::function<void()> {
      bool ready = false;
      {
        std::lock_guard lock(state->mutex);
        if (!state->queue.empty() || state->open_streams == 0 || inv_stop.stop_requested()) {
          ready = true;
        } else {
          state->waiter = complete;
        }
      }
      if (ready) {
        complete.Complete();
        return std::function<void()>{};
      }
      return [state]() {
        std::lock_guard lock(state->mutex);
        state->waiter.reset();
      };
    });
  }

  if (inv_stop.stop_requested()) {
    (void)proc->ForceKill(true);
  }
  const auto waited = co_await proc->WaitAsync(std::chrono::milliseconds{5000});
  for (auto& t : readers) {
    if (t.joinable()) t.join();
  }

  if (inv_stop.stop_requested()) {
    co_return 130;
  }
  co_return waited.Succeeded() ? waited->exit_code : 1;
}

} // namespace

// ---------------------------------------------------------------------------
// CMake ProjectSystem (CMake File API v1 codemodel-v2 + CTest + compile_commands.json)
// ---------------------------------------------------------------------------

class CMakeProjectSystem final : public sdk::ProjectSystem {
public:
  explicit CMakeProjectSystem(const pk::PluginContext& context)
      : custom_cmake_path_(ReadSettingString(context.Settings(), "cmake_path")) {}

  huxerui::Task<sdk::ProjectProbeResult> ProbeAsync(std::string directory_uri) override {
    const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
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
        .marker_uris = {huxerui::ide::LocalPathToUri(cmakelists.string())},
    };
  }

  huxerui::Task<sdk::ProjectSnapshot> SyncAsync(
      std::string directory_uri,
      std::optional<std::string> requested_variant_id,
      std::shared_ptr<sdk::OutputSink> output
  ) override {
    const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return sdk::ProjectSnapshot{};
    }
    const std::filesystem::path root(*local_opt);
    const std::string norm_uri = huxerui::ide::NormalizeUri(directory_uri);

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

    const std::filesystem::path build_dir = ResolveBuildDir(root, variant);
    std::error_code ec;
    const bool build_dir_exists = std::filesystem::is_regular_file(build_dir / "CMakeCache.txt", ec);

    // Only run `cmake -S -B` on explicit user Sync (never pollute user folders on passive initial open
    // or silent post-build snapshot refreshes where `output` is null).
    if (is_explicit_sync && output) {
      WriteFileApiQuery(build_dir);
      huxerui::process::ProcessOptions spec;
      spec.executable = ResolveCmakeExecutable();
      spec.working_directory = root.string();
      spec.arguments = {
          "-S", root.string(),
          "-B", build_dir.string(),
          "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
          "-DCMAKE_BUILD_TYPE=" + variant,
      };
      const std::int32_t rc = co_await EmitCommandAndRunAsync(std::move(spec), output);
      if (rc != 0 && output) {
        co_await output->OnOutputAsync("CMake configure exited with code " + std::to_string(rc) + "\n", true);
      }
    }

    co_return BuildSnapshotFromDisk(root, norm_uri, build_dir, variant, build_dir_exists || is_explicit_sync);
  }

  huxerui::Task<sdk::Subscription<>> SubscribeEventsAsync(
      std::string,
      std::shared_ptr<sdk::ProjectEventSink>
  ) override {
    co_return sdk::Subscription<>{};
  }

  huxerui::Task<std::int32_t> RunTaskAsync(
      std::string directory_uri,
      std::string task_id,
      std::optional<std::string>,
      std::shared_ptr<sdk::OutputSink> output
  ) override {
    const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return 1;
    }
    const std::filesystem::path root(*local_opt);
    const std::string norm_uri = huxerui::ide::NormalizeUri(directory_uri);
    const std::string variant = ActiveVariantFor(norm_uri);
    const std::filesystem::path build_dir = ResolveBuildDir(root, variant);

    std::error_code ec;
    if (!std::filesystem::is_regular_file(build_dir / "CMakeCache.txt", ec) || task_id == "cmake:configure") {
      WriteFileApiQuery(build_dir);
      huxerui::process::ProcessOptions cfg;
      cfg.executable = ResolveCmakeExecutable();
      cfg.working_directory = root.string();
      cfg.arguments = {
          "-S", root.string(),
          "-B", build_dir.string(),
          "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
          "-DCMAKE_BUILD_TYPE=" + variant,
      };
      const std::int32_t cfg_rc = co_await EmitCommandAndRunAsync(std::move(cfg), output);
      if (cfg_rc != 0 || task_id == "cmake:configure") {
        co_return cfg_rc;
      }
    }

    if (task_id == "cmake:ctest") {
      huxerui::process::ProcessOptions test_spec;
      test_spec.executable = ResolveCtestExecutable();
      test_spec.working_directory = root.string();
      test_spec.arguments = {"--test-dir", build_dir.string(), "--output-on-failure"};
      co_return co_await EmitCommandAndRunAsync(std::move(test_spec), std::move(output));
    }

    huxerui::process::ProcessOptions spec;
    spec.executable = ResolveCmakeExecutable();
    spec.working_directory = root.string();
    if (task_id == "cmake:clean") {
      spec.arguments = {"--build", build_dir.string(), "--target", "clean"};
    } else if (task_id.starts_with("cmake:build:")) {
      const std::string target = task_id.substr(std::string_view("cmake:build:").size());
      spec.arguments = {"--build", build_dir.string(), "--target", target, "--parallel"};
    } else {
      spec.arguments = {"--build", build_dir.string(), "--parallel"};
    }
    co_return co_await EmitCommandAndRunAsync(std::move(spec), std::move(output));
  }

  huxerui::Task<std::int32_t> RunConfigurationAsync(
      std::string directory_uri,
      std::string run_config_id,
      std::optional<std::string> device_id,
      std::shared_ptr<sdk::OutputSink> output
  ) override {
    const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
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

    const std::string norm_uri = huxerui::ide::NormalizeUri(directory_uri);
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
    huxerui::process::ProcessOptions run_spec;
    run_spec.executable = artifact_path.string();
    run_spec.working_directory = *local_opt;
    co_return co_await EmitCommandAndRunAsync(std::move(run_spec), std::move(output));
  }

  huxerui::Task<std::vector<sdk::TargetDevice>> ListDevicesAsync(std::string) override {
    const std::string host_plat = HostDesktopPlatform();
    if (host_plat.empty()) {
      co_return std::vector<sdk::TargetDevice>{};
    }
    co_return std::vector<sdk::TargetDevice>{
        sdk::TargetDevice{
            .id = "host:" + host_plat,
            .name = HostDesktopDisplayName(),
            .platform = host_plat,
            .online = true,
        },
    };
  }

  huxerui::Task<std::optional<sdk::DapLaunchSpec>> PrepareDebugAsync(
      std::string directory_uri,
      std::string run_config_id,
      std::optional<std::string>
  ) override {
    const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return std::nullopt;
    }
    const std::string norm_uri = huxerui::ide::NormalizeUri(directory_uri);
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
        .launch_arguments_json = nlohmann::json{
            {"program", artifact_path.string()},
            {"cwd", *local_opt},
        }.dump(),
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
    std::string type;
    std::filesystem::path artifact_path;
  };

  std::string ResolveCmakeExecutable() const {
    return custom_cmake_path_.empty() ? std::string("cmake") : custom_cmake_path_;
  }

  std::string ResolveCtestExecutable() const {
    if (!custom_cmake_path_.empty()) {
      std::error_code ec;
      const std::filesystem::path cm(custom_cmake_path_);
#if defined(_WIN32)
      const std::filesystem::path sibling = cm.parent_path() / "ctest.exe";
#else
      const std::filesystem::path sibling = cm.parent_path() / "ctest";
#endif
      if (std::filesystem::is_regular_file(sibling, ec)) {
        return sibling.string();
      }
    }
    return "ctest";
  }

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
    auto json_str = [](const nlohmann::json& obj, const char* key) -> std::string {
      if (obj.is_object()) {
        if (const auto it = obj.find(key); it != obj.end() && it->is_string()) {
          return it->get<std::string>();
        }
      }
      return {};
    };

    const auto idx_text = ReadLocalFileText(newest_index);
    const auto idx_json = idx_text ? nlohmann::json::parse(*idx_text, nullptr, false) : nlohmann::json{};
    if (!idx_json.is_object()) {
      return targets;
    }
    const auto objects_it = idx_json.find("objects");
    if (objects_it == idx_json.end() || !objects_it->is_array()) {
      return targets;
    }
    std::string codemodel_file;
    for (const auto& obj : *objects_it) {
      if (json_str(obj, "kind") == "codemodel") {
        codemodel_file = json_str(obj, "jsonFile");
        break;
      }
    }
    if (codemodel_file.empty()) {
      return targets;
    }
    const auto cm_text = ReadLocalFileText(reply_dir / codemodel_file);
    const auto cm_json = cm_text ? nlohmann::json::parse(*cm_text, nullptr, false) : nlohmann::json{};
    if (!cm_json.is_object()) {
      return targets;
    }
    const auto configs_it = cm_json.find("configurations");
    if (configs_it == cm_json.end() || !configs_it->is_array() || configs_it->empty()) {
      return targets;
    }
    const auto& first_cfg = configs_it->front();
    if (!first_cfg.is_object()) {
      return targets;
    }
    const auto tgt_refs_it = first_cfg.find("targets");
    if (tgt_refs_it == first_cfg.end() || !tgt_refs_it->is_array()) {
      return targets;
    }
    for (const auto& ref : *tgt_refs_it) {
      const std::string tgt_file = json_str(ref, "jsonFile");
      if (tgt_file.empty()) {
        continue;
      }
      const auto t_text = ReadLocalFileText(reply_dir / tgt_file);
      const auto t_json = t_text ? nlohmann::json::parse(*t_text, nullptr, false) : nlohmann::json{};
      if (!t_json.is_object()) {
        continue;
      }
      DiscoveredTarget dt;
      dt.id = json_str(t_json, "id");
      dt.name = json_str(t_json, "name");
      dt.type = json_str(t_json, "type");
      if (const auto arts_it = t_json.find("artifacts");
          arts_it != t_json.end() && arts_it->is_array() && !arts_it->empty()) {
        const std::string rel = json_str(arts_it->front(), "path");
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

  sdk::ProjectSnapshot BuildSnapshotFromDisk(
      const std::filesystem::path& root,
      const std::string& norm_uri,
      const std::filesystem::path& build_dir,
      const std::string& variant,
      bool has_build_dir
  ) {
    const auto cm_text = ReadLocalFileText(root / "CMakeLists.txt");
    std::string proj_name = cm_text ? ParseCmakeProjectName(*cm_text) : std::string{};
    if (proj_name.empty()) {
      proj_name = root.filename().string();
    }

    sdk::ProjectSnapshot snap;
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

  std::string custom_cmake_path_;
  mutable std::mutex mutex_;
  std::set<std::string, std::less<>> initial_probed_roots_;
  std::map<std::string, std::string, std::less<>> active_variants_;
  std::map<std::string, TargetArtifactInfo, std::less<>> target_artifacts_;
};

// ---------------------------------------------------------------------------
// Makefile ProjectSystem (`GNUmakefile` / `Makefile` / `makefile`)
// ---------------------------------------------------------------------------

class MakefileProjectSystem final : public sdk::ProjectSystem {
public:
  explicit MakefileProjectSystem(const pk::PluginContext& context)
      : custom_make_path_(ReadSettingString(context.Settings(), "make_path")) {}

  huxerui::Task<sdk::ProjectProbeResult> ProbeAsync(std::string directory_uri) override {
    const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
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
        .marker_uris = {huxerui::ide::LocalPathToUri(makefile->string())},
    };
  }

  huxerui::Task<sdk::ProjectSnapshot> SyncAsync(
      std::string directory_uri,
      std::optional<std::string>,
      std::shared_ptr<sdk::OutputSink>
  ) override {
    const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return sdk::ProjectSnapshot{};
    }
    const std::filesystem::path root(*local_opt);
    const auto makefile = FindMakefile(root);
    if (!makefile) {
      co_return sdk::ProjectSnapshot{};
    }
    const std::string norm_uri = huxerui::ide::NormalizeUri(directory_uri);
    const std::string name = root.filename().string();

    sdk::ProjectSnapshot snap;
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

  huxerui::Task<sdk::Subscription<>> SubscribeEventsAsync(
      std::string,
      std::shared_ptr<sdk::ProjectEventSink>
  ) override {
    co_return sdk::Subscription<>{};
  }

  huxerui::Task<std::int32_t> RunTaskAsync(
      std::string directory_uri,
      std::string task_id,
      std::optional<std::string>,
      std::shared_ptr<sdk::OutputSink> output
  ) override {
    const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return 1;
    }
    huxerui::process::ProcessOptions spec;
    spec.executable = custom_make_path_.empty() ? std::string("make") : custom_make_path_;
    spec.working_directory = *local_opt;
    if (task_id.starts_with("make:")) {
      const std::string tgt = task_id.substr(5);
      if (!tgt.empty()) {
        spec.arguments.push_back(tgt);
      }
    }
    co_return co_await EmitCommandAndRunAsync(std::move(spec), std::move(output));
  }

  huxerui::Task<std::int32_t> RunConfigurationAsync(
      std::string directory_uri,
      std::string run_config_id,
      std::optional<std::string> device_id,
      std::shared_ptr<sdk::OutputSink> output
  ) override {
    co_return co_await RunTaskAsync(
        std::move(directory_uri), std::move(run_config_id), std::move(device_id), std::move(output));
  }

  huxerui::Task<std::vector<sdk::TargetDevice>> ListDevicesAsync(std::string) override {
    const std::string host_plat = HostDesktopPlatform();
    if (host_plat.empty()) {
      co_return std::vector<sdk::TargetDevice>{};
    }
    co_return std::vector<sdk::TargetDevice>{
        sdk::TargetDevice{
            .id = "host:" + host_plat,
            .name = HostDesktopDisplayName(),
            .platform = host_plat,
            .online = true,
        },
    };
  }

  huxerui::Task<std::optional<sdk::DapLaunchSpec>> PrepareDebugAsync(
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
        continue;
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

  std::string custom_make_path_;
};

// ---------------------------------------------------------------------------
// C/C++ Stdio LSP Server Providers (`clice`, `clangd`)
// ---------------------------------------------------------------------------

std::string BuildClangdInitOptionsJson(const sdk::LanguageWorkspaceEnv& env) {
  std::vector<std::string> flags;
  auto split_lines = [](std::string_view text) {
    std::vector<std::string> items;
    std::size_t pos = 0;
    while (pos <= text.size()) {
      const std::size_t nl = text.find('\n', pos);
      const std::string_view part =
          (nl == std::string_view::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
      if (!part.empty()) {
        items.emplace_back(part);
      }
      if (nl == std::string_view::npos) {
        break;
      }
      pos = nl + 1;
    }
    return items;
  };

  if (const auto it = env.properties.find("cpp.standard"); it != env.properties.end() && !it->second.empty()) {
    flags.push_back("-std=" + it->second);
  }
  if (const auto it = env.properties.find("cpp.system_include_dirs");
      it != env.properties.end() && !it->second.empty()) {
    for (const auto& dir : split_lines(it->second)) {
      flags.push_back("-isystem");
      flags.push_back(dir);
    }
  }
  if (const auto it = env.properties.find("cpp.include_dirs"); it != env.properties.end() && !it->second.empty()) {
    for (const auto& dir : split_lines(it->second)) {
      flags.push_back("-I");
      flags.push_back(dir);
    }
  }
  if (const auto it = env.properties.find("cpp.extra_flags"); it != env.properties.end() && !it->second.empty()) {
    for (const auto& flag : split_lines(it->second)) {
      flags.push_back(flag);
    }
  }
  if (flags.empty()) {
    return {};
  }
  return nlohmann::json{{"fallbackFlags", std::move(flags)}}.dump();
}

class CliceLspServerProvider final : public sdk::LspServerProvider {
public:
  explicit CliceLspServerProvider(const pk::PluginContext&) {}

  huxerui::Task<std::optional<sdk::LspLaunchSpec>> ResolveLaunchSpecAsync(
      sdk::LanguageWorkspaceEnv
  ) override {
    co_return sdk::LspLaunchSpec{
        .executable = {},
        .arguments = {"--mode=pipe"},
        .initialization_options_json = {},
        .environment = {},
        .request_timeout_ms = 10000,
    };
  }
};

class ClangdLspServerProvider final : public sdk::LspServerProvider {
public:
  explicit ClangdLspServerProvider(const pk::PluginContext&) {}

  huxerui::Task<std::optional<sdk::LspLaunchSpec>> ResolveLaunchSpecAsync(
      sdk::LanguageWorkspaceEnv env
  ) override {
    std::vector<std::string> args = {
        "--background-index",
        "--pch-storage=memory",
        "--header-insertion=iwyu",
    };
    if (const auto it = env.properties.find("cpp.compile_commands_dir");
        it != env.properties.end() && !it->second.empty()) {
      args.push_back("--compile-commands-dir=" + it->second);
    }
    co_return sdk::LspLaunchSpec{
        .executable = {},
        .arguments = std::move(args),
        .initialization_options_json = BuildClangdInitOptionsJson(env),
        .environment = {},
        .request_timeout_ms = 10000,
    };
  }
};

// ---------------------------------------------------------------------------
// LLDB (lldb-dap) DebugProvider
// ---------------------------------------------------------------------------

class LldbDapDebugProvider final : public sdk::DebugProvider {
public:
  explicit LldbDapDebugProvider(const pk::PluginContext& context)
      : custom_lldb_dap_path_(ReadSettingString(context.Settings(), "lldb_dap_path")) {}

  huxerui::Task<std::optional<sdk::DapLaunchSpec>> ResolveLaunchSpecAsync(
      std::string adapter_id,
      std::string,
      std::optional<std::string>
  ) override {
    if (!adapter_id.empty() && adapter_id != "lldb-dap" && adapter_id != "lldb") {
      co_return std::nullopt;
    }

    std::string exe = ResolveKnownPathSync();
#if defined(__APPLE__) && !TARGET_OS_IPHONE
    if (exe.empty()) {
      huxerui::process::ProcessOptions xc;
      xc.executable = "xcrun";
      xc.arguments = {"-f", "lldb-dap"};
      const auto res = co_await huxerui::process::Process::RunToCompletionAsync(
          std::move(xc), std::chrono::milliseconds{4000});
      if (res.Succeeded() && res->exit.exit_code == 0) {
        std::string found = res->stdout_text;
        while (!found.empty() && std::isspace(static_cast<unsigned char>(found.back()))) {
          found.pop_back();
        }
        std::error_code ec;
        if (!found.empty() && std::filesystem::is_regular_file(found, ec)) {
          exe = std::move(found);
        }
      }
    }
#endif

    if (exe.empty()) {
      co_return std::nullopt;
    }

    co_return sdk::DapLaunchSpec{
        .adapter_id = "lldb-dap",
        .adapter_executable = std::move(exe),
        .adapter_arguments = {},
        .remote_endpoint = std::nullopt,
        .launch_arguments_json = {},
    };
  }

  huxerui::Task<std::vector<std::string>> ListAdaptersAsync() override {
    co_return std::vector<std::string>{"lldb-dap"};
  }

private:
  std::string ResolveKnownPathSync() const {
    std::error_code ec;
    if (!custom_lldb_dap_path_.empty() && std::filesystem::is_regular_file(custom_lldb_dap_path_, ec)) {
      return custom_lldb_dap_path_;
    }
    if (auto on_path = FindExecutableOnPath("lldb-dap")) {
      return *on_path;
    }
#if defined(__APPLE__) && !TARGET_OS_IPHONE
    static const char* kMacCandidates[] = {
        "/Applications/Xcode.app/Contents/Developer/usr/bin/lldb-dap",
        "/Library/Developer/CommandLineTools/usr/bin/lldb-dap",
        "/opt/homebrew/opt/llvm/bin/lldb-dap",
        "/usr/local/opt/llvm/bin/lldb-dap",
    };
    for (const char* cand : kMacCandidates) {
      if (std::filesystem::is_regular_file(cand, ec)) {
        return cand;
      }
    }
#elif defined(__linux__)
    static const char* kLinuxCandidates[] = {
        "/usr/bin/lldb-dap",
        "/usr/local/bin/lldb-dap",
    };
    for (const char* cand : kLinuxCandidates) {
      if (std::filesystem::is_regular_file(cand, ec)) {
        return cand;
      }
    }
#endif
    return {};
  }

  std::string custom_lldb_dap_path_;
};

} // namespace nib_cpp

HPK_EXPORT_PLUGIN(
    nullptr,
    nullptr,
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::ProjectSystem, nib_cpp::CMakeProjectSystem>(
        huxerui::ide::sdk::ProjectSystems
    ),
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::ProjectSystem, nib_cpp::MakefileProjectSystem>(
        huxerui::ide::sdk::ProjectSystems
    ),
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::LspServerProvider, nib_cpp::CliceLspServerProvider>(
        huxerui::ide::sdk::LspServerProviders
    ),
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::LspServerProvider, nib_cpp::ClangdLspServerProvider>(
        huxerui::ide::sdk::LspServerProviders
    ),
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::DebugProvider, nib_cpp::LldbDapDebugProvider>(
        huxerui::ide::sdk::DebugProviders
    )
)
