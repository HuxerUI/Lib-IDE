#include <huxerui/ide/contracts.bindings.h>
#include <huxerui/ide/uri.h>
#include <huxerui/pluginkit/plugin.h>
#include <nib/plugin_sdk.h>
#include <huxerui/process.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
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

huxerui::Task<std::int32_t> EmitCommandAndRunAsync(huxerui::process::ProcessOptions opts,
    std::shared_ptr<sdk::OutputSink> output) {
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

std::string ResolveCtestExecutable(std::string_view custom_cmake_path) {
  if (!custom_cmake_path.empty()) {
    std::error_code ec;
    const std::filesystem::path cm(custom_cmake_path);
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

} // namespace

// CMake ProjectSystem (CMake File API v1 codemodel-v2 + CTest + compile_commands.json)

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

  huxerui::Task<sdk::ProjectSnapshot> SyncAsync(std::string directory_uri,
      std::optional<std::string> requested_variant_id, std::shared_ptr<sdk::OutputSink> output) override {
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

  huxerui::Task<sdk::Subscription<>> SubscribeEventsAsync(std::string,
      std::shared_ptr<sdk::ProjectEventSink>) override {
    co_return sdk::Subscription<>{};
  }

  huxerui::Task<std::int32_t> RunTaskAsync(std::string directory_uri, std::string task_id, std::optional<std::string>,
      std::shared_ptr<sdk::OutputSink> output) override {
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

  huxerui::Task<std::optional<sdk::LaunchPlan>> ResolveLaunchAsync(std::string directory_uri, std::string target_id,
      std::optional<std::string>) override {
    const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return std::nullopt;
    }
    if (target_id == "cmake:run:ctest") {
      co_return sdk::LaunchPlan{.mode = sdk::LaunchMode::CustomRunner};
    }
    const std::string norm_uri = huxerui::ide::NormalizeUri(directory_uri);
    std::filesystem::path artifact_path;
    {
      std::lock_guard lock(mutex_);
      if (const auto it = target_artifacts_.find(norm_uri + "|" + target_id); it != target_artifacts_.end()) {
        artifact_path = it->second.artifact_path;
      }
    }
    if (artifact_path.empty()) {
      co_return std::nullopt;
    }
    co_return sdk::LaunchPlan{
        .mode = sdk::LaunchMode::LocalExecutable,
        .program = artifact_path.string(),
        .cwd = *local_opt,
        .debug_adapter_id = "lldb-dap",
    };
  }

  huxerui::Task<std::int32_t> RunTargetAsync(std::string directory_uri, std::string target_id,
      std::optional<std::string> device_id, sdk::RunTargetOptions options,
      std::shared_ptr<sdk::OutputSink> output) override {
    if (target_id == "cmake:run:ctest") {
      if (options.args.empty() && options.cwd.empty() && options.env.empty()) {
        co_return co_await RunTaskAsync(std::move(directory_uri), "cmake:ctest", std::move(device_id),
            std::move(output));
      }
      const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
      if (!local_opt) {
        co_return 1;
      }
      const std::filesystem::path root(*local_opt);
      const std::filesystem::path build_dir = ResolveBuildDir(root, ActiveVariantFor(huxerui::ide::NormalizeUri(directory_uri)));
      huxerui::process::ProcessOptions spec;
      spec.executable = ResolveCtestExecutable();
      spec.working_directory = options.cwd.empty() ? *local_opt : options.cwd;
      spec.arguments = {"--test-dir", build_dir.string(), "--output-on-failure"};
      for (const auto& a : options.args) {
        spec.arguments.push_back(a);
      }
      for (const auto& [k, v] : options.env) {
        spec.environment[k] = v;
      }
      co_return co_await EmitCommandAndRunAsync(std::move(spec), std::move(output));
    }
    if (output) {
      co_await output->OnOutputAsync(
          "error: Executable artifact not found. Run Sync Projects to refresh CMake File API targets.\n", true);
    }
    co_return 1;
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
    return nib_cpp::ResolveCtestExecutable(custom_cmake_path_);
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

  sdk::ProjectSnapshot BuildSnapshotFromDisk(const std::filesystem::path& root, const std::string& norm_uri,
      const std::filesystem::path& build_dir, const std::string& variant, bool has_build_dir) {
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
      snap.run_targets.push_back(sdk::RunTarget{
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
          snap.run_targets.push_back(sdk::RunTarget{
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

// Makefile ProjectSystem (`GNUmakefile` / `Makefile` / `makefile`)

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

  huxerui::Task<sdk::ProjectSnapshot> SyncAsync(std::string directory_uri, std::optional<std::string>,
      std::shared_ptr<sdk::OutputSink>) override {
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
      snap.run_targets.push_back(sdk::RunTarget{
          .id = "make:run",
          .name = "make run",
          .module_id = name,
          .kind = "app",
          .supports_debug = false,
      });
    } else if (has_test) {
      snap.run_targets.push_back(sdk::RunTarget{
          .id = "make:test",
          .name = "make test",
          .module_id = name,
          .kind = "test",
          .supports_debug = false,
      });
    } else {
      snap.run_targets.push_back(sdk::RunTarget{
          .id = snap.tasks.front().id,
          .name = snap.tasks.front().name,
          .module_id = name,
          .kind = "app",
          .supports_debug = false,
      });
    }

    co_return snap;
  }

  huxerui::Task<sdk::Subscription<>> SubscribeEventsAsync(std::string,
      std::shared_ptr<sdk::ProjectEventSink>) override {
    co_return sdk::Subscription<>{};
  }

  huxerui::Task<std::int32_t> RunTaskAsync(std::string directory_uri, std::string task_id, std::optional<std::string>,
      std::shared_ptr<sdk::OutputSink> output) override {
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

  huxerui::Task<std::optional<sdk::LaunchPlan>> ResolveLaunchAsync(std::string, std::string,
      std::optional<std::string>) override {
    co_return sdk::LaunchPlan{.mode = sdk::LaunchMode::CustomRunner};
  }

  huxerui::Task<std::int32_t> RunTargetAsync(std::string directory_uri, std::string target_id,
      std::optional<std::string> device_id, sdk::RunTargetOptions options,
      std::shared_ptr<sdk::OutputSink> output) override {
    if (options.args.empty() && options.cwd.empty() && options.env.empty()) {
      co_return co_await RunTaskAsync(std::move(directory_uri), std::move(target_id), std::move(device_id),
          std::move(output));
    }
    const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return 1;
    }
    huxerui::process::ProcessOptions spec;
    spec.executable = custom_make_path_.empty() ? std::string("make") : custom_make_path_;
    spec.working_directory = options.cwd.empty() ? *local_opt : options.cwd;
    if (target_id.starts_with("make:")) {
      const std::string tgt = target_id.substr(5);
      if (!tgt.empty()) {
        spec.arguments.push_back(tgt);
      }
    }
    for (const auto& a : options.args) {
      spec.arguments.push_back(a);
    }
    for (const auto& [k, v] : options.env) {
      spec.environment[k] = v;
    }
    co_return co_await EmitCommandAndRunAsync(std::move(spec), std::move(output));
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

// C/C++ Stdio LSP Server Providers (`clice`, `clangd`)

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

  huxerui::Task<std::optional<sdk::LspLaunchSpec>> ResolveLaunchSpecAsync(sdk::LanguageWorkspaceEnv) override {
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

  huxerui::Task<std::optional<sdk::LspLaunchSpec>> ResolveLaunchSpecAsync(sdk::LanguageWorkspaceEnv env) override {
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

// LLDB (lldb-dap) DebugProvider

class LldbDapDebugProvider final : public sdk::DebugProvider {
public:
  explicit LldbDapDebugProvider(const pk::PluginContext& context)
      : custom_lldb_dap_path_(ReadSettingString(context.Settings(), "lldb_dap_path")) {}

  huxerui::Task<std::optional<sdk::DapLaunchSpec>> ResolveLaunchSpecAsync(std::string adapter_id, std::string,
      std::optional<std::string>) override {
    if (!adapter_id.empty() && adapter_id != "lldb-dap" && adapter_id != "lldb") {
      co_return std::nullopt;
    }

    std::string exe = ResolveKnownPathSync();
#if defined(__APPLE__) && !TARGET_OS_IPHONE
    if (exe.empty()) {
      huxerui::process::ProcessOptions xc;
      xc.executable = "xcrun";
      xc.arguments = {"-f", "lldb-dap"};
      const auto res = co_await huxerui::process::Process::RunToCompletionAsync(std::move(xc),
          std::chrono::milliseconds{4000});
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

// CTest TestProvider (ctest --show-only=json-v1 + per-test runner + LLDB debug launch resolution)

class CTestTestProvider final : public sdk::TestProvider {
public:
  explicit CTestTestProvider(const pk::PluginContext& context)
      : custom_cmake_path_(ReadSettingString(context.Settings(), "cmake_path")) {}

  huxerui::Task<std::vector<sdk::TestItem>> DiscoverTestsAsync(std::string directory_uri) override {
    const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return std::vector<sdk::TestItem>{};
    }
    const std::filesystem::path root(*local_opt);
    const std::filesystem::path build_dir = FindCTestBuildDir(root);
    if (build_dir.empty()) {
      co_return std::vector<sdk::TestItem>{};
    }

    huxerui::process::ProcessOptions opts;
    opts.executable = nib_cpp::ResolveCtestExecutable(custom_cmake_path_);
    opts.working_directory = root.string();
    opts.arguments = {"--test-dir", build_dir.string(), "--show-only=json-v1"};

    const auto cap = co_await huxerui::process::Process::RunToCompletionAsync(
        std::move(opts), std::chrono::milliseconds{15000}, 8U * 1024U * 1024U);
    if (!cap.Succeeded() || cap->exit.exit_code != 0) {
      co_return std::vector<sdk::TestItem>{};
    }

    const auto doc = nlohmann::json::parse(cap->stdout_text, nullptr, false);
    if (!doc.is_object()) {
      co_return std::vector<sdk::TestItem>{};
    }
    const auto tests_it = doc.find("tests");
    if (tests_it == doc.end() || !tests_it->is_array() || tests_it->empty()) {
      co_return std::vector<sdk::TestItem>{};
    }

    std::vector<std::string> bt_files;
    const nlohmann::json* bt_nodes = nullptr;
    if (const auto bt_it = doc.find("backtraceGraph"); bt_it != doc.end() && bt_it->is_object()) {
      if (const auto files_it = bt_it->find("files"); files_it != bt_it->end() && files_it->is_array()) {
        for (const auto& f : *files_it) {
          bt_files.push_back(f.is_string() ? f.get<std::string>() : std::string{});
        }
      }
      if (const auto nodes_it = bt_it->find("nodes"); nodes_it != bt_it->end() && nodes_it->is_array()) {
        bt_nodes = &(*nodes_it);
      }
    }

    auto resolve_backtrace = [&](const nlohmann::json& test_obj, std::string& out_uri, std::uint32_t& out_line) {
      if (!bt_nodes) {
        return;
      }
      const auto bt_idx_it = test_obj.find("backtrace");
      if (bt_idx_it == test_obj.end() || !bt_idx_it->is_number_integer()) {
        return;
      }
      std::int64_t cur_idx = bt_idx_it->get<std::int64_t>();
      std::int64_t best_idx = cur_idx;
      for (int hop = 0; hop < 16 && cur_idx >= 0 && static_cast<std::size_t>(cur_idx) < bt_nodes->size(); ++hop) {
        const auto& node = (*bt_nodes)[static_cast<std::size_t>(cur_idx)];
        if (!node.is_object()) {
          break;
        }
        if (node.contains("line") && node["line"].is_number_integer()) {
          best_idx = cur_idx;
        }
        const auto parent_it = node.find("parent");
        if (parent_it == node.end() || !parent_it->is_number_integer()) {
          break;
        }
        cur_idx = parent_it->get<std::int64_t>();
      }
      if (best_idx < 0 || static_cast<std::size_t>(best_idx) >= bt_nodes->size()) {
        return;
      }
      const auto& chosen = (*bt_nodes)[static_cast<std::size_t>(best_idx)];
      if (!chosen.is_object()) {
        return;
      }
      if (const auto file_it = chosen.find("file"); file_it != chosen.end() && file_it->is_number_integer()) {
        const std::int64_t fidx = file_it->get<std::int64_t>();
        if (fidx >= 0 && static_cast<std::size_t>(fidx) < bt_files.size() && !bt_files[static_cast<std::size_t>(fidx)].empty()) {
          out_uri = huxerui::ide::LocalPathToUri(bt_files[static_cast<std::size_t>(fidx)]);
        }
      }
      if (const auto line_it = chosen.find("line"); line_it != chosen.end() && line_it->is_number_integer()) {
        const std::int64_t line_num = line_it->get<std::int64_t>();
        out_line = line_num > 0 ? static_cast<std::uint32_t>(line_num - 1) : 0U;
      }
    };

    const std::string root_suite_id = "suite:ctest";
    const std::string build_label = build_dir.filename().string();
    std::vector<sdk::TestItem> items;
    items.push_back(sdk::TestItem{
        .id = root_suite_id,
        .parent_id = {},
        .label = build_label.empty() ? "CTest" : ("CTest (" + build_label + ")"),
        .kind = sdk::TestNodeKind::Suite,
        .source_uri = huxerui::ide::LocalPathToUri((build_dir / "CTestTestfile.cmake").string()),
        .source_line = 0,
        .can_debug = false,
    });

    std::set<std::string> emitted_label_suites;
    std::map<std::string, CachedTestInfo> discovered_cache;
    std::error_code ec;

    for (const auto& t : *tests_it) {
      if (!t.is_object()) {
        continue;
      }
      const auto name_it = t.find("name");
      if (name_it == t.end() || !name_it->is_string()) {
        continue;
      }
      const std::string name = name_it->get<std::string>();
      if (name.empty()) {
        continue;
      }

      CachedTestInfo info;
      info.build_dir = build_dir;
      info.name = name;
      if (const auto cmd_it = t.find("command"); cmd_it != t.end() && cmd_it->is_array()) {
        for (const auto& arg : *cmd_it) {
          if (arg.is_string()) {
            info.command.push_back(arg.get<std::string>());
          }
        }
      }

      std::string first_label;
      if (const auto props_it = t.find("properties"); props_it != t.end() && props_it->is_array()) {
        for (const auto& prop : *props_it) {
          if (!prop.is_object()) {
            continue;
          }
          const auto pname_it = prop.find("name");
          const auto pval_it = prop.find("value");
          if (pname_it == prop.end() || !pname_it->is_string() || pval_it == prop.end()) {
            continue;
          }
          const std::string pname = pname_it->get<std::string>();
          if (pname == "WORKING_DIRECTORY" && pval_it->is_string()) {
            info.working_dir = pval_it->get<std::string>();
          } else if (pname == "LABELS" && pval_it->is_array() && !pval_it->empty() && pval_it->front().is_string()) {
            first_label = pval_it->front().get<std::string>();
          } else if (pname == "ENVIRONMENT" && pval_it->is_array()) {
            for (const auto& kv : *pval_it) {
              if (!kv.is_string()) {
                continue;
              }
              const std::string s = kv.get<std::string>();
              const std::size_t eq = s.find('=');
              if (eq != std::string::npos && eq > 0) {
                info.env[s.substr(0, eq)] = s.substr(eq + 1U);
              }
            }
          }
        }
      }

      std::string parent_id = root_suite_id;
      if (!first_label.empty()) {
        const std::string label_suite_id = "suite:label:" + first_label;
        if (emitted_label_suites.insert(label_suite_id).second) {
          items.push_back(sdk::TestItem{
              .id = label_suite_id,
              .parent_id = root_suite_id,
              .label = first_label,
              .kind = sdk::TestNodeKind::Suite,
              .can_debug = false,
          });
        }
        parent_id = label_suite_id;
      }

      std::string src_uri;
      std::uint32_t src_line = 0;
      resolve_backtrace(t, src_uri, src_line);

      const bool debuggable = !info.command.empty() && std::filesystem::is_regular_file(info.command.front(), ec);
      discovered_cache[name] = std::move(info);

      items.push_back(sdk::TestItem{
          .id = name,
          .parent_id = std::move(parent_id),
          .label = name,
          .kind = sdk::TestNodeKind::Case,
          .source_uri = std::move(src_uri),
          .source_line = src_line,
          .can_debug = debuggable,
      });
    }

    const std::string norm_ws = huxerui::ide::NormalizeUri(directory_uri);
    {
      std::lock_guard lock(mutex_);
      cache_by_workspace_[norm_ws] = std::move(discovered_cache);
    }

    co_return items;
  }

  huxerui::Task<std::int32_t> RunTestsAsync(std::string directory_uri, std::vector<std::string> test_ids,
      std::shared_ptr<sdk::TestResultSink> sink) override {
    const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return 1;
    }
    const std::filesystem::path root(*local_opt);
    const std::filesystem::path build_dir = FindCTestBuildDir(root);
    if (build_dir.empty()) {
      co_return 1;
    }

    if (test_ids.empty()) {
      const auto items = co_await DiscoverTestsAsync(directory_uri);
      for (const auto& item : items) {
        if (item.kind == sdk::TestNodeKind::Case) {
          test_ids.push_back(item.id);
        }
      }
    }
    if (test_ids.empty()) {
      co_return 0;
    }

    const auto inv_stop = co_await pk::GetInvocationStopToken();
    const std::string ctest_exe = nib_cpp::ResolveCtestExecutable(custom_cmake_path_);

    class CTestChunkSink final : public sdk::OutputSink {
    public:
      CTestChunkSink(std::string test_id, std::shared_ptr<sdk::TestResultSink> target)
          : test_id_(std::move(test_id)), target_(std::move(target)) {}

      huxerui::Task<void> OnOutputAsync(std::string text, bool /*is_stderr*/) override {
        if (target_ && !text.empty()) {
          co_await target_->OnTestUpdateAsync(sdk::TestRunUpdate{
              .test_id = test_id_,
              .status = sdk::TestStatus::Running,
              .output_chunk = std::move(text),
          });
        }
      }

      huxerui::Task<void> OnProgressAsync(sdk::ProgressUpdate) override { co_return; }
      huxerui::Task<void> OnDiagnosticAsync(sdk::BuildDiagnostic) override { co_return; }

    private:
      std::string test_id_;
      std::shared_ptr<sdk::TestResultSink> target_;
    };

    std::int32_t aggregate_exit = 0;
    for (const auto& test_id : test_ids) {
      if (inv_stop.stop_requested()) {
        aggregate_exit = 130;
        break;
      }
      if (sink) {
        co_await sink->OnTestUpdateAsync(sdk::TestRunUpdate{
            .test_id = test_id,
            .status = sdk::TestStatus::Running,
        });
      }

      huxerui::process::ProcessOptions opts;
      opts.executable = ctest_exe;
      opts.working_directory = root.string();
      opts.arguments = {
          "--test-dir",
          build_dir.string(),
          "--output-on-failure",
          "-V",
          "-R",
          "^" + EscapeRegex(test_id) + "$",
      };

      const auto t0 = std::chrono::steady_clock::now();
      auto chunk_sink = std::make_shared<CTestChunkSink>(test_id, sink);
      const std::int32_t code = co_await EmitCommandAndRunAsync(std::move(opts), chunk_sink);
      const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::steady_clock::now() - t0)
                                  .count();

      sdk::TestRunUpdate done;
      done.test_id = test_id;
      done.duration_ms = std::max<std::int64_t>(0, elapsed_ms);
      if (inv_stop.stop_requested()) {
        done.status = sdk::TestStatus::Skipped;
        done.message = "Cancelled";
        aggregate_exit = 130;
      } else if (code == 0) {
        done.status = sdk::TestStatus::Passed;
      } else {
        done.status = sdk::TestStatus::Failed;
        done.message = "CTest exited with code " + std::to_string(code);
        aggregate_exit = code;
      }
      if (sink) {
        co_await sink->OnTestUpdateAsync(std::move(done));
      }
    }
    co_return aggregate_exit;
  }

  huxerui::Task<std::optional<sdk::LaunchPlan>> ResolveDebugLaunchAsync(std::string directory_uri,
      std::string test_id) override {
    const std::string norm_ws = huxerui::ide::NormalizeUri(directory_uri);
    auto lookup = [&]() -> std::optional<CachedTestInfo> {
      std::lock_guard lock(mutex_);
      if (const auto ws_it = cache_by_workspace_.find(norm_ws); ws_it != cache_by_workspace_.end()) {
        if (const auto t_it = ws_it->second.find(test_id); t_it != ws_it->second.end()) {
          return t_it->second;
        }
      }
      return std::nullopt;
    };

    std::optional<CachedTestInfo> info = lookup();
    if (!info) {
      (void)co_await DiscoverTestsAsync(directory_uri);
      info = lookup();
    }
    if (!info || info->command.empty()) {
      co_return std::nullopt;
    }

    sdk::LaunchPlan plan;
    plan.mode = sdk::LaunchMode::LocalExecutable;
    plan.program = info->command.front();
    if (info->command.size() > 1U) {
      plan.args.assign(info->command.begin() + 1, info->command.end());
    }
    plan.cwd = !info->working_dir.empty() ? info->working_dir : info->build_dir.string();
    plan.env = info->env;
    plan.debug_adapter_id = "lldb-dap";
    co_return plan;
  }

private:
  struct CachedTestInfo {
    std::filesystem::path build_dir;
    std::string name;
    std::vector<std::string> command;
    std::string working_dir;
    std::map<std::string, std::string> env;
  };

  static std::filesystem::path FindCTestBuildDir(const std::filesystem::path& root) {
    std::error_code ec;
    const std::vector<std::filesystem::path> candidates = {
        root / "cmake-build-debug",
        root / "build-tests",
        root / "build",
        root / "cmake-build-release",
        root / "build-debug",
        root / "out" / "build",
        root,
    };
    for (const auto& cand : candidates) {
      if (std::filesystem::is_regular_file(cand / "CTestTestfile.cmake", ec)) {
        return cand;
      }
    }
    return {};
  }

  static std::string EscapeRegex(std::string_view input) {
    std::string out;
    out.reserve(input.size() + 8U);
    for (const char ch : input) {
      switch (ch) {
        case '\\':
        case '^':
        case '$':
        case '.':
        case '|':
        case '?':
        case '*':
        case '+':
        case '(':
        case ')':
        case '[':
        case ']':
        case '{':
        case '}':
          out.push_back('\\');
          break;
        default:
          break;
      }
      out.push_back(ch);
    }
    return out;
  }

  std::string custom_cmake_path_;
  mutable std::mutex mutex_;
  std::map<std::string, std::map<std::string, CachedTestInfo>> cache_by_workspace_;
};

// CMake C++ ProjectTemplateProvider (offline direct file scaffolding, zero external generator dependency)

class CMakeProjectTemplateProvider final : public sdk::ProjectTemplateProvider {
public:
  explicit CMakeProjectTemplateProvider(const pk::PluginContext&) {}

  huxerui::Task<std::vector<sdk::ProjectTemplateDescriptor>> ListTemplatesAsync(std::string locale_tag) override {
    const bool zh = IsZhLocale(locale_tag);

    sdk::ProjectTemplateOption std_opt{
        .id = "cpp_standard",
        .label = zh ? "C++ 标准" : "C++ Standard",
        .kind = sdk::ProjectTemplateOptionKind::Choice,
        .default_value = "20",
        .choices = {
            {.value = "17", .label = "C++17"},
            {.value = "20", .label = "C++20"},
            {.value = "23", .label = "C++23"},
        },
    };
    sdk::ProjectTemplateOption ctest_opt{
        .id = "include_ctest",
        .label = zh ? "包含 CTest 示例" : "Include CTest Example",
        .description = zh ? "生成 tests/ 测试目标并启用 enable_testing()"
                          : "Scaffold a tests/ target wired with enable_testing()",
        .kind = sdk::ProjectTemplateOptionKind::Bool,
        .default_value = "true",
    };

    co_return std::vector<sdk::ProjectTemplateDescriptor>{
        sdk::ProjectTemplateDescriptor{
            .id = "cmake.app",
            .name = zh ? "CMake C++ 可执行程序" : "CMake C++ Application",
            .category = "C++",
            .description = zh ? "标准 CMake C++ 可执行程序骨架，开箱支持配置、构建、调试与 CTest"
                              : "Standard CMake C++ executable scaffold ready for configure, build, debug, and CTest.",
            .icon_id = "build",
            .tags = {"CMake", "C++"},
            .priority = 82,
            .default_project_name = "cpp_app",
            .options = {std_opt, ctest_opt},
        },
        sdk::ProjectTemplateDescriptor{
            .id = "cmake.lib",
            .name = zh ? "CMake C++ 静态库" : "CMake C++ Library",
            .category = "C++",
            .description = zh ? "包含公共头文件目录与可选 CTest 测试目标的标准 CMake 库工程"
                              : "Standard CMake static library layout with public include/ headers and optional CTest.",
            .icon_id = "build",
            .tags = {"CMake", "Library"},
            .priority = 78,
            .default_project_name = "cpp_lib",
            .options = {std_opt, ctest_opt},
        },
    };
  }

  huxerui::Task<sdk::CreateProjectResult> CreateProjectAsync(sdk::CreateProjectRequest request,
      std::shared_ptr<sdk::OutputSink> output) override {
    const auto parent_opt = huxerui::ide::UriToLocalPath(request.parent_directory_uri);
    if (!parent_opt || request.project_name.empty()) {
      co_return sdk::CreateProjectResult{
          .succeeded = false,
          .error_message = "Invalid parent directory or project name",
      };
    }

    const std::filesystem::path target_dir =
        (std::filesystem::path(*parent_opt) / request.project_name).lexically_normal();
    const std::string ident = SanitizeIdentifier(request.project_name);

    std::string cpp_std = "20";
    if (const auto it = request.option_values.find("cpp_standard"); it != request.option_values.end()) {
      if (it->second == "17" || it->second == "20" || it->second == "23") {
        cpp_std = it->second;
      }
    }
    bool include_ctest = true;
    if (const auto it = request.option_values.find("include_ctest"); it != request.option_values.end()) {
      include_ctest = (it->second != "false" && it->second != "0");
    }

    const bool is_lib = (request.template_id == "cmake.lib");

    auto write_file = [&](const std::filesystem::path& rel, const std::string& content) -> bool {
      const std::filesystem::path full = target_dir / rel;
      std::error_code ec;
      std::filesystem::create_directories(full.parent_path(), ec);
      if (ec) {
        return false;
      }
      std::ofstream out(full, std::ios::binary | std::ios::trunc);
      if (!out) {
        return false;
      }
      out << content;
      return out.good();
    };

    auto emit = [&](std::string msg) -> huxerui::Task<void> {
      if (output) {
        co_await output->OnOutputAsync(std::move(msg), false);
      }
    };

    co_await emit("Scaffolding CMake project '" + request.project_name + "' (C++" + cpp_std + ")...\n");

    std::vector<std::pair<std::string, std::string>> files;
    files.emplace_back(".gitignore",
        "build/\n"
        "cmake-build-*/\n"
        "out/\n"
        ".nib/\n"
        ".cache/\n");

    std::string first_open_rel;
    if (is_lib) {
      std::string cm;
      cm += "cmake_minimum_required(VERSION 3.24)\n";
      cm += "project(" + ident + " VERSION 0.1.0 LANGUAGES CXX)\n\n";
      cm += "set(CMAKE_CXX_STANDARD " + cpp_std + ")\n";
      cm += "set(CMAKE_CXX_STANDARD_REQUIRED ON)\n";
      cm += "set(CMAKE_CXX_EXTENSIONS OFF)\n";
      cm += "set(CMAKE_EXPORT_COMPILE_COMMANDS ON)\n\n";
      cm += "add_library(" + ident + " STATIC\n";
      cm += "    src/" + ident + ".cpp\n";
      cm += ")\n";
      cm += "target_include_directories(" + ident + " PUBLIC\n";
      cm += "    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>\n";
      cm += ")\n";
      if (include_ctest) {
        cm += "\nenable_testing()\n";
        cm += "add_executable(" + ident + "_test tests/test_" + ident + ".cpp)\n";
        cm += "target_link_libraries(" + ident + "_test PRIVATE " + ident + ")\n";
        cm += "add_test(NAME " + ident + "_smoke COMMAND " + ident + "_test)\n";
      }
      files.emplace_back("CMakeLists.txt", std::move(cm));

      const std::string hdr_rel = "include/" + ident + "/" + ident + ".h";
      first_open_rel = hdr_rel;
      files.emplace_back(hdr_rel,
          "#pragma once\n\n"
          "namespace " + ident + " {\n\n"
          "int Add(int a, int b);\n\n"
          "} // namespace " + ident + "\n");
      files.emplace_back("src/" + ident + ".cpp",
          "#include \"" + ident + "/" + ident + ".h\"\n\n"
          "namespace " + ident + " {\n\n"
          "int Add(int a, int b) { return a + b; }\n\n"
          "} // namespace " + ident + "\n");
      if (include_ctest) {
        files.emplace_back("tests/test_" + ident + ".cpp",
            "#include \"" + ident + "/" + ident + ".h\"\n\n"
            "#include <iostream>\n\n"
            "int main() {\n"
            "  if (" + ident + "::Add(2, 3) != 5) {\n"
            "    std::cerr << \"Add(2, 3) failed\\n\";\n"
            "    return 1;\n"
            "  }\n"
            "  std::cout << \"" + ident + "_smoke PASSED\\n\";\n"
            "  return 0;\n"
            "}\n");
      }
    } else {
      std::string cm;
      cm += "cmake_minimum_required(VERSION 3.24)\n";
      cm += "project(" + ident + " VERSION 0.1.0 LANGUAGES CXX)\n\n";
      cm += "set(CMAKE_CXX_STANDARD " + cpp_std + ")\n";
      cm += "set(CMAKE_CXX_STANDARD_REQUIRED ON)\n";
      cm += "set(CMAKE_CXX_EXTENSIONS OFF)\n";
      cm += "set(CMAKE_EXPORT_COMPILE_COMMANDS ON)\n\n";
      cm += "add_executable(" + ident + "\n";
      cm += "    src/main.cpp\n";
      cm += ")\n";
      if (include_ctest) {
        cm += "\nenable_testing()\n";
        cm += "add_executable(" + ident + "_test tests/test_main.cpp)\n";
        cm += "add_test(NAME " + ident + "_smoke COMMAND " + ident + "_test)\n";
      }
      files.emplace_back("CMakeLists.txt", std::move(cm));

      first_open_rel = "src/main.cpp";
      files.emplace_back("src/main.cpp",
          "#include <iostream>\n\n"
          "int main() {\n"
          "  std::cout << \"Hello from " + request.project_name + "!\\n\";\n"
          "  return 0;\n"
          "}\n");
      if (include_ctest) {
        files.emplace_back("tests/test_main.cpp",
            "#include <iostream>\n\n"
            "int main() {\n"
            "  if ((2 + 3) != 5) {\n"
            "    return 1;\n"
            "  }\n"
            "  std::cout << \"" + ident + "_smoke PASSED\\n\";\n"
            "  return 0;\n"
            "}\n");
      }
    }

    for (const auto& [rel, body] : files) {
      if (!write_file(rel, body)) {
        co_return sdk::CreateProjectResult{
            .succeeded = false,
            .error_message = "Failed to write " + rel,
        };
      }
      co_await emit("  create " + rel + "\n");
    }

    co_await emit("Done.\n");
    co_return sdk::CreateProjectResult{
        .succeeded = true,
        .created_directory_uri = huxerui::ide::LocalPathToUri(target_dir.string()),
        .open_file_uris = {huxerui::ide::LocalPathToUri((target_dir / first_open_rel).string())},
    };
  }

private:
  static bool IsZhLocale(std::string_view tag) {
    return tag.size() >= 2U && (tag[0] == 'z' || tag[0] == 'Z') && (tag[1] == 'h' || tag[1] == 'H');
  }

  static std::string SanitizeIdentifier(std::string_view name) {
    std::string out;
    out.reserve(name.size());
    for (const char ch : name) {
      if (std::isalnum(static_cast<unsigned char>(ch)) != 0 || ch == '_') {
        out.push_back(ch);
      } else {
        out.push_back('_');
      }
    }
    if (out.empty() || std::isdigit(static_cast<unsigned char>(out.front())) != 0) {
      out.insert(out.begin(), '_');
    }
    return out;
  }
};

} // namespace nib_cpp

HPK_EXPORT_PLUGIN(
    nullptr,
    nullptr,
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::ProjectSystem, nib_cpp::CMakeProjectSystem>(
        nib::sdk::ProjectSystems),
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::ProjectSystem, nib_cpp::MakefileProjectSystem>(
        nib::sdk::ProjectSystems),
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::LspServerProvider, nib_cpp::CliceLspServerProvider>(
        nib::sdk::LspServerProviders),
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::LspServerProvider, nib_cpp::ClangdLspServerProvider>(
        nib::sdk::LspServerProviders),
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::DebugProvider, nib_cpp::LldbDapDebugProvider>(
        nib::sdk::DebugProviders),
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::TestProvider, nib_cpp::CTestTestProvider>(
        nib::sdk::TestProviders),
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::ProjectTemplateProvider,
                                      nib_cpp::CMakeProjectTemplateProvider>(
        nib::sdk::ProjectTemplateProviders)
)
