#include <huxerui/ide/contracts.bindings.h>
#include <huxerui/ide/uri.h>
#include <huxerui/pluginkit/plugin.h>
#include <nib/plugin_sdk.h>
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

namespace nib_huxerui {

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

std::optional<std::string> GetEnvString(const char* name) {
#if defined(_MSC_VER)
  char* raw = nullptr;
  std::size_t len = 0;
  if (_dupenv_s(&raw, &len, name) != 0 || !raw) {
    return std::nullopt;
  }
  std::string out(raw);
  std::free(raw);
  return out.empty() ? std::nullopt : std::optional<std::string>(std::move(out));
#else
  if (const char* v = std::getenv(name); v && *v != '\0') {
    return std::string(v);
  }
  return std::nullopt;
#endif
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

} // namespace

class HuxerUIProjectSystem final : public sdk::ProjectSystem {
public:
  explicit HuxerUIProjectSystem(const pk::PluginContext& context)
      : custom_cli_path_(ReadSettingString(context.Settings(), "cli_path")),
        custom_sdk_home_(ReadSettingString(context.Settings(), "sdk_home")) {}

  huxerui::Task<sdk::ProjectProbeResult> ProbeAsync(std::string directory_uri) override {
    const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return sdk::ProjectProbeResult{};
    }
    const std::filesystem::path root(*local_opt);
    const auto plan = ParseHuxerProjectRoot(root);
    if (!plan) {
      co_return sdk::ProjectProbeResult{};
    }
    std::vector<std::string> markers;
    for (const auto& m : plan->marker_paths) {
      markers.push_back(huxerui::ide::LocalPathToUri(m.string()));
    }
    co_return sdk::ProjectProbeResult{
        .detected = true,
        .project_name = plan->name.empty() ? root.filename().string() : plan->name,
        .confidence = 95,
        .marker_uris = std::move(markers),
    };
  }

  huxerui::Task<sdk::ProjectSnapshot> SyncAsync(std::string directory_uri,
      std::optional<std::string> requested_variant_id, std::shared_ptr<sdk::OutputSink> output) override {
    const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return sdk::ProjectSnapshot{};
    }
    const std::filesystem::path root(*local_opt);
    const auto plan = ParseHuxerProjectRoot(root);
    if (!plan) {
      co_return sdk::ProjectSnapshot{};
    }

    const std::string norm_uri = huxerui::ide::NormalizeUri(directory_uri);
    std::string active_variant = requested_variant_id.value_or(std::string{});
    {
      std::lock_guard lock(mutex_);
      if (active_variant.empty()) {
        if (const auto it = active_variants_.find(norm_uri); it != active_variants_.end()) {
          active_variant = it->second;
        } else {
          active_variant = "debug";
        }
      }
      if (active_variant != "debug" && active_variant != "release") {
        active_variant = "debug";
      }
      active_variants_[norm_uri] = active_variant;
    }

    const std::string host_plat = HostDesktopPlatform();
    const std::string default_plat = host_plat.empty() ? std::string("web") : host_plat;
    const std::string proj_name = plan->name.empty() ? root.filename().string() : plan->name;

    sdk::ProjectSnapshot snap;
    snap.system_id = "huxerui";
    snap.root_uri = norm_uri;
    snap.name = proj_name;
    snap.variants = {
        sdk::BuildVariant{.id = "debug", .name = "Debug", .target_platform = default_plat},
        sdk::BuildVariant{.id = "release", .name = "Release", .target_platform = default_plat},
    };
    snap.active_variant_id = active_variant;

    const std::vector<std::string> root_langs =
        plan->is_mcpp_modules ? std::vector<std::string>{"cpp"} : std::vector<std::string>{"cpp", "cmake"};
    snap.modules.push_back(sdk::ProjectModule{
        .id = plan->target.empty() ? proj_name : plan->target,
        .name = proj_name,
        .root_uri = snap.root_uri,
        .languages = root_langs,
        .source_root_uris = {huxerui::ide::LocalPathToUri((root / "src").string())},
    });

    std::vector<ExampleEntry> examples;
    if (plan->kind == "library") {
      examples = DiscoverExamples(root);
      for (const auto& ex : examples) {
        snap.modules.push_back(sdk::ProjectModule{
            .id = "example:" + ex.dir_name,
            .name = ex.display_name,
            .root_uri = huxerui::ide::LocalPathToUri(ex.dir_path.string()),
            .languages = ex.is_mcpp_modules ? std::vector<std::string>{"cpp"}
                                            : std::vector<std::string>{"cpp", "cmake"},
            .source_root_uris = {huxerui::ide::LocalPathToUri((ex.dir_path / "src").string())},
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
      snap.run_targets.push_back(sdk::RunTarget{
          .id = "huxerui:run:app",
          .name = proj_name,
          .module_id = snap.modules.front().id,
          .build_task_id = "huxerui:build:selected",
          .kind = "app",
          .supports_debug = !host_plat.empty(),
      });
    } else {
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
        snap.run_targets.push_back(sdk::RunTarget{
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
              std::to_string(snap.run_targets.size()) + " run target(s), variant=" + active_variant + ")\n",
          false
      );
    }

    co_return snap;
  }

  huxerui::Task<sdk::Subscription<>> SubscribeEventsAsync(std::string,
      std::shared_ptr<sdk::ProjectEventSink>) override {
    co_return sdk::Subscription<>{};
  }

  huxerui::Task<std::int32_t> RunTaskAsync(std::string directory_uri, std::string task_id,
      std::optional<std::string> device_id, std::shared_ptr<sdk::OutputSink> output) override {
    const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return 1;
    }
    const std::string variant = ActiveVariantFor(huxerui::ide::NormalizeUri(directory_uri));
    const auto [platform, cli_device] = ResolveTargetPlatformAndDevice(device_id);

    huxerui::process::ProcessOptions spec;
    spec.executable = ResolveCliExecutable();
    spec.working_directory = *local_opt;
    if (!custom_sdk_home_.empty()) {
      spec.environment["HUXERUI_HOME"] = custom_sdk_home_;
    }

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

    co_return co_await EmitCommandAndRunAsync(std::move(spec), std::move(output));
  }

  huxerui::Task<std::optional<sdk::LaunchPlan>> ResolveLaunchAsync(std::string directory_uri, std::string target_id,
      std::optional<std::string> device_id) override {
    const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return std::nullopt;
    }
    const std::string host_plat = HostDesktopPlatform();
    const auto [platform, cli_device] = ResolveTargetPlatformAndDevice(device_id);
    (void)cli_device;
    if (host_plat.empty() || platform != host_plat) {
      co_return sdk::LaunchPlan{.mode = sdk::LaunchMode::CustomRunner};
    }

    const std::filesystem::path root(*local_opt);
    std::filesystem::path project_dir = root;
    std::string target_name;
    if (target_id.starts_with("huxerui:run:example:")) {
      const std::string ex_dir = target_id.substr(std::string_view("huxerui:run:example:").size());
      project_dir = root / "examples" / ex_dir;
      if (const auto ex_plan = ParseHuxerProjectRoot(project_dir)) {
        target_name = ex_plan->target.empty() ? ex_dir : ex_plan->target;
      } else {
        target_name = ex_dir;
      }
    } else if (const auto root_plan = ParseHuxerProjectRoot(root)) {
      target_name = root_plan->target.empty() ? root.filename().string() : root_plan->target;
    }

    const std::string variant = ActiveVariantFor(huxerui::ide::NormalizeUri(directory_uri));
    const auto exe_path = LocateBuiltDesktopExecutable(project_dir, platform, variant, target_name);
    if (!exe_path) {
      co_return std::nullopt;
    }

    sdk::LaunchPlan plan{
        .mode = sdk::LaunchMode::LocalExecutable,
        .program = exe_path->string(),
        .cwd = project_dir.string(),
        .debug_adapter_id = "lldb-dap",
    };
    if (!custom_sdk_home_.empty()) {
      plan.env["HUXERUI_HOME"] = custom_sdk_home_;
    }
    co_return plan;
  }

  huxerui::Task<std::int32_t> RunTargetAsync(std::string directory_uri, std::string target_id,
      std::optional<std::string> device_id, sdk::RunTargetOptions options,
      std::shared_ptr<sdk::OutputSink> output) override {
    const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return 1;
    }
    const std::string variant = ActiveVariantFor(huxerui::ide::NormalizeUri(directory_uri));
    const auto [platform, cli_device] = ResolveTargetPlatformAndDevice(device_id);

    if (!options.args.empty() && output) {
      co_await output->OnOutputAsync(
          "note: Custom program arguments are ignored when running via 'huxerui run' on platform '" + platform + "'.\n",
          false);
    }

    huxerui::process::ProcessOptions spec;
    spec.executable = ResolveCliExecutable();
    spec.working_directory = options.cwd.empty() ? *local_opt : options.cwd;
    if (!custom_sdk_home_.empty()) {
      spec.environment["HUXERUI_HOME"] = custom_sdk_home_;
    }
    for (const auto& [k, v] : options.env) {
      spec.environment[k] = v;
    }
    spec.arguments = {"run", platform, "--config", variant};

    if (target_id.starts_with("huxerui:run:example:")) {
      const std::string ex = target_id.substr(std::string_view("huxerui:run:example:").size());
      spec.arguments.push_back("-e");
      spec.arguments.push_back(ex);
    }
    if (!cli_device.empty()) {
      spec.arguments.push_back("--device");
      spec.arguments.push_back(cli_device);
    }

    co_return co_await EmitCommandAndRunAsync(std::move(spec), std::move(output));
  }

  huxerui::Task<std::vector<sdk::TargetDevice>> ListDevicesAsync(std::string directory_uri) override {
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

    huxerui::process::ProcessOptions spec;
    spec.executable = ResolveCliExecutable();
    spec.arguments = {"devices"};
    if (const auto local = huxerui::ide::UriToLocalPath(directory_uri)) {
      spec.working_directory = *local;
    }
    const auto cap = co_await huxerui::process::Process::RunToCompletionAsync(std::move(spec),
        std::chrono::milliseconds{6000});
    if (cap.Succeeded() && cap->exit.exit_code == 0 && !cap->stdout_text.empty()) {
      AppendParsedCliDevices(cap->stdout_text, devices);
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

private:
  struct HuxerPlan final {
    std::string kind = "app";
    std::string name;
    std::string target;
    bool is_mcpp_modules = false;
    std::vector<std::filesystem::path> marker_paths;
  };

  struct ExampleEntry final {
    std::string dir_name;
    std::string display_name;
    std::filesystem::path dir_path;
    bool is_mcpp_modules = false;
  };

  std::string ResolveCliExecutable() const {
    return custom_cli_path_.empty() ? std::string("huxerui") : custom_cli_path_;
  }

  static std::string TrimAscii(std::string_view input) {
    while (!input.empty() && std::isspace(static_cast<unsigned char>(input.front()))) {
      input.remove_prefix(1);
    }
    while (!input.empty() && std::isspace(static_cast<unsigned char>(input.back()))) {
      input.remove_suffix(1);
    }
    return std::string(input);
  }

  static std::string UnquoteTomlString(std::string_view raw) {
    std::string s = TrimAscii(raw);
    if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\''))) {
      return s.substr(1, s.size() - 2);
    }
    return s;
  }

  static std::optional<HuxerPlan> ParseHuxerProjectFile(const std::filesystem::path& file_path) {
    const auto text = ReadLocalFileText(file_path);
    if (!text) {
      return std::nullopt;
    }
    const std::size_t open = text->find("[=[");
    const std::size_t close = open == std::string::npos ? std::string::npos : text->find("]=]", open + 3);
    HuxerPlan plan;
    plan.marker_paths.push_back(file_path);
    if (open != std::string::npos && close != std::string::npos) {
      const auto json = nlohmann::json::parse(std::string_view(*text).substr(open + 3, close - (open + 3)), nullptr,
          false);
      if (json.is_object()) {
        auto get_str = [&json](const char* key, std::string fallback) -> std::string {
          if (const auto it = json.find(key); it != json.end() && it->is_string()) {
            return it->get<std::string>();
          }
          return fallback;
        };
        plan.kind = get_str("kind", "app");
        plan.name = get_str("name", "");
        plan.target = get_str("target", "");
      }
    }
    return plan;
  }

  /// Detects pure C++ modules HuxerUI projects (`mcpp.toml` + `build.mcpp` importing `huxerui.rules`
  /// or declaring `[package.metadata.huxerui]`) that do not carry a `HuxerUIProject.cmake` file.
  static std::optional<HuxerPlan> ParseMcppHuxerProject(const std::filesystem::path& root) {
    const std::filesystem::path toml_path = root / "mcpp.toml";
    const auto toml_text = ReadLocalFileText(toml_path);
    if (!toml_text) {
      return std::nullopt;
    }
    const std::filesystem::path build_mcpp_path = root / "build.mcpp";
    const auto build_text = ReadLocalFileText(build_mcpp_path);

    bool has_huxerui_rules = false;
    if (build_text) {
      has_huxerui_rules = (build_text->find("huxerui.rules") != std::string::npos) ||
                          (build_text->find("huxerui::rules") != std::string::npos);
    }

    bool has_huxerui_metadata = false;
    bool has_lib_section = false;
    bool has_metadata_library = false;
    std::string pkg_name;
    std::string current_section;

    std::istringstream iss(*toml_text);
    std::string line;
    while (std::getline(iss, line)) {
      if (const std::size_t hash = line.find('#'); hash != std::string::npos) {
        line.erase(hash);
      }
      const std::string trimmed = TrimAscii(line);
      if (trimmed.empty()) {
        continue;
      }
      if (trimmed.front() == '[' && trimmed.back() == ']') {
        current_section = TrimAscii(std::string_view(trimmed).substr(1, trimmed.size() - 2));
        if (current_section == "package.metadata.huxerui") {
          has_huxerui_metadata = true;
        } else if (current_section == "lib") {
          has_lib_section = true;
        }
        continue;
      }
      const std::size_t eq = trimmed.find('=');
      if (eq == std::string::npos) {
        continue;
      }
      const std::string key = TrimAscii(std::string_view(trimmed).substr(0, eq));
      const std::string val = UnquoteTomlString(std::string_view(trimmed).substr(eq + 1));
      if (current_section == "package" && key == "name" && pkg_name.empty()) {
        pkg_name = val;
      } else if (current_section == "package.metadata.huxerui" && key == "library" && !val.empty()) {
        has_metadata_library = true;
      }
    }

    if (!has_huxerui_rules && !has_huxerui_metadata) {
      return std::nullopt;
    }

    HuxerPlan plan;
    plan.kind = (has_metadata_library || has_lib_section) ? "library" : "app";
    plan.name = pkg_name.empty() ? root.filename().string() : pkg_name;
    plan.target = plan.name;
    plan.is_mcpp_modules = true;
    plan.marker_paths.push_back(toml_path);
    if (build_text) {
      plan.marker_paths.push_back(build_mcpp_path);
    }
    return plan;
  }

  static std::optional<HuxerPlan> ParseHuxerProjectRoot(const std::filesystem::path& root) {
    if (auto cmake_plan = ParseHuxerProjectFile(root / "HuxerUIProject.cmake")) {
      return cmake_plan;
    }
    return ParseMcppHuxerProject(root);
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
      const auto plan = ParseHuxerProjectRoot(entry.path());
      if (!plan) {
        continue;
      }
      const std::string dir_name = entry.path().filename().string();
      out.push_back(ExampleEntry{
          .dir_name = dir_name,
          .display_name = plan->name.empty() ? dir_name : plan->name,
          .dir_path = entry.path(),
          .is_mcpp_modules = plan->is_mcpp_modules,
      });
    }
    std::sort(out.begin(), out.end(), [](const ExampleEntry& a, const ExampleEntry& b) {
      return a.dir_name < b.dir_name;
    });
    return out;
  }

  static std::optional<std::filesystem::path> LocateBuiltDesktopExecutable(const std::filesystem::path& project_dir,
      const std::string& platform, const std::string& variant, const std::string& target_name) {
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

  std::optional<std::string> ResolveHuxeruiSdkHome() const {
    std::error_code ec;
    auto is_valid_sdk = [&](const std::filesystem::path& dir) -> bool {
      return !dir.empty() && std::filesystem::is_regular_file(dir / "include" / "huxerui" / "huxerui.h", ec);
    };

    if (!custom_sdk_home_.empty()) {
      const std::filesystem::path p(custom_sdk_home_);
      if (is_valid_sdk(p)) {
        return p.string();
      }
    }

    if (const auto env_home = GetEnvString("HUXERUI_HOME")) {
      const std::filesystem::path p(*env_home);
      if (is_valid_sdk(p)) {
        return p.string();
      }
    }

    std::vector<std::filesystem::path> candidates;
#if defined(__APPLE__)
    if (const auto home = GetEnvString("HOME")) {
      candidates.push_back(std::filesystem::path(*home) / "Library" / "Developer" / "HuxerUI");
    }
#elif defined(_WIN32)
    if (const auto local_app = GetEnvString("LOCALAPPDATA")) {
      candidates.push_back(std::filesystem::path(*local_app) / "HuxerUI");
    }
    candidates.push_back(std::filesystem::path("C:\\HuxerUI"));
#elif defined(__linux__)
    if (const auto home = GetEnvString("HOME")) {
      candidates.push_back(std::filesystem::path(*home) / ".local" / "share" / "huxerui");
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

  static std::optional<std::string> FindExistingCompileCommandsDir(const std::filesystem::path& root,
      const std::vector<ExampleEntry>& examples, const std::string& platform, const std::string& variant) {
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

      for (const auto& fallback_dir : {project_dir, project_dir / "build", project_dir / "target"}) {
        if (std::filesystem::is_regular_file(fallback_dir / "compile_commands.json", ec)) {
          return fallback_dir.string();
        }
      }
      const std::filesystem::path target_root = project_dir / "target";
      if (std::filesystem::is_directory(target_root, ec)) {
        for (const auto& triple_dir : std::filesystem::directory_iterator(target_root, ec)) {
          if (!triple_dir.is_directory(ec)) {
            continue;
          }
          if (std::filesystem::is_regular_file(triple_dir.path() / "compile_commands.json", ec)) {
            return triple_dir.path().string();
          }
          for (const auto& hash_dir : std::filesystem::directory_iterator(triple_dir.path(), ec)) {
            if (hash_dir.is_directory(ec) &&
                std::filesystem::is_regular_file(hash_dir.path() / "compile_commands.json", ec)) {
              return hash_dir.path().string();
            }
          }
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

  static void AppendParsedCliDevices(std::string_view stdout_text, std::vector<sdk::TargetDevice>& out) {
    std::string current_platform;
    std::vector<sdk::TargetDevice> ready;
    std::vector<sdk::TargetDevice> offline;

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
      sdk::TargetDevice dev{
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
    const std::size_t max_offline = 6;
    const std::size_t start_idx = offline.size() > max_offline ? (offline.size() - max_offline) : 0;
    for (std::size_t i = offline.size(); i > start_idx; --i) {
      out.push_back(std::move(offline[i - 1]));
    }
  }

  std::string ActiveVariantFor(const std::string& norm_uri) const {
    std::lock_guard lock(mutex_);
    if (const auto it = active_variants_.find(norm_uri); it != active_variants_.end()) {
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

  std::string custom_cli_path_;
  std::string custom_sdk_home_;
  mutable std::mutex mutex_;
  std::map<std::string, std::string, std::less<>> active_variants_;
  std::map<std::string, std::string, std::less<>> device_platform_map_;
};

// HuxerUI ProjectTemplateProvider (`huxerui create app|library ... --yes`)

class HuxerUIProjectTemplateProvider final : public sdk::ProjectTemplateProvider {
public:
  explicit HuxerUIProjectTemplateProvider(const pk::PluginContext& context)
      : custom_cli_path_(ReadSettingString(context.Settings(), "cli_path")),
        custom_sdk_home_(ReadSettingString(context.Settings(), "sdk_home")) {}

  huxerui::Task<std::vector<sdk::ProjectTemplateDescriptor>> ListTemplatesAsync(std::string locale_tag) override {
    const bool zh = IsZhLocale(locale_tag);

    const std::vector<sdk::ProjectTemplateOptionChoice> platform_choices = {
        {.value = "windows", .label = "Windows"},
        {.value = "macos", .label = "macOS"},
        {.value = "linux", .label = "Linux"},
        {.value = "android", .label = "Android"},
        {.value = "ios", .label = "iOS"},
        {.value = "web", .label = "Web"},
    };
    const std::string default_platforms = "windows,macos,linux,android,ios,web";

    sdk::ProjectTemplateOption platforms_opt{
        .id = "platforms",
        .label = zh ? "目标平台" : "Target Platforms",
        .description = zh ? "选择要生成的平台目录（默认全平台）" : "Select target platforms to scaffold",
        .kind = sdk::ProjectTemplateOptionKind::MultiChoice,
        .default_value = default_platforms,
        .choices = platform_choices,
        .required = true,
    };

    sdk::ProjectTemplateOption id_opt{
        .id = "project_id",
        .label = zh ? "工程标识符 (Project ID)" : "Project ID",
        .description = "com.example.myapp",
        .kind = sdk::ProjectTemplateOptionKind::Text,
        .default_value = {},
        .advanced = true,
    };

    sdk::ProjectTemplateDescriptor app_tmpl{
        .id = "huxerui.app",
        .name = zh ? "HuxerUI 跨平台应用" : "HuxerUI Application",
        .category = "HuxerUI",
        .description = zh ? "使用 HuxerUI CLI 创建原生六端应用工程，支持 CMake 头文件或 mcpp 模块构建"
                          : "Create a native cross-platform HuxerUI app using CMake headers or mcpp C++ modules.",
        .icon_id = "layers",
        .tags = {"HuxerUI", "UI"},
        .priority = 95,
        .default_project_name = "my_huxerui_app",
        .options = {
            sdk::ProjectTemplateOption{
                .id = "build_system",
                .label = zh ? "构建系统" : "Build System",
                .description = zh ? "mcpp 单独使用将创建 C++23 模块工程（import huxerui;）"
                                  : "mcpp creates a C++23 modules app (import huxerui;)",
                .kind = sdk::ProjectTemplateOptionKind::Choice,
                .default_value = "cmake",
                .choices = {
                    {.value = "cmake", .label = "CMake"},
                    {.value = "mcpp", .label = "mcpp"},
                },
            },
            platforms_opt,
            id_opt,
        },
    };

    sdk::ProjectTemplateDescriptor lib_tmpl{
        .id = "huxerui.library",
        .name = zh ? "HuxerUI 组件库" : "HuxerUI Library",
        .category = "HuxerUI",
        .description = zh ? "创建可同时被 CMake 与 mcpp 复用的跨平台 HuxerUI 库工程及预览示例"
                          : "Create a reusable HuxerUI library with optional CMake + mcpp module support and Preview app.",
        .icon_id = "layers",
        .tags = {"HuxerUI", "Library"},
        .priority = 92,
        .default_project_name = "my_huxerui_lib",
        .options = {
            sdk::ProjectTemplateOption{
                .id = "build_system",
                .label = zh ? "构建系统" : "Build System",
                .description = zh ? "推荐 cmake,mcpp 同时兼容头文件与 C++ 模块"
                                  : "cmake,mcpp supports both headers and generated C++ modules",
                .kind = sdk::ProjectTemplateOptionKind::Choice,
                .default_value = "cmake,mcpp",
                .choices = {
                    {.value = "cmake,mcpp", .label = "CMake + mcpp"},
                    {.value = "cmake", .label = "CMake"},
                    {.value = "mcpp", .label = "mcpp"},
                },
            },
            platforms_opt,
            sdk::ProjectTemplateOption{
                .id = "cpp_namespace",
                .label = zh ? "C++ 命名空间" : "C++ Namespace",
                .description = "my_org::my_lib",
                .kind = sdk::ProjectTemplateOptionKind::Text,
                .default_value = {},
                .advanced = true,
            },
            id_opt,
        },
    };

    co_return std::vector<sdk::ProjectTemplateDescriptor>{std::move(app_tmpl), std::move(lib_tmpl)};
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

    const std::filesystem::path parent_dir(*parent_opt);
    std::error_code ec;
    std::filesystem::create_directories(parent_dir, ec);
    if (ec) {
      co_return sdk::CreateProjectResult{
          .succeeded = false,
          .error_message = "Failed to prepare parent directory: " + ec.message(),
      };
    }

    const bool is_library = (request.template_id == "huxerui.library");
    auto get_opt = [&](const char* key, const char* fallback) -> std::string {
      if (const auto it = request.option_values.find(key); it != request.option_values.end() && !it->second.empty()) {
        return it->second;
      }
      return fallback;
    };

    huxerui::process::ProcessOptions spec;
    spec.executable = custom_cli_path_.empty() ? std::string("huxerui") : custom_cli_path_;
    spec.working_directory = parent_dir.string();
    if (!custom_sdk_home_.empty()) {
      spec.environment["HUXERUI_HOME"] = custom_sdk_home_;
    }

    spec.arguments = {"create", is_library ? "library" : "app", request.project_name};
    const std::string bs = get_opt("build_system", is_library ? "cmake,mcpp" : "cmake");
    if (!bs.empty()) {
      spec.arguments.push_back("--build-system");
      spec.arguments.push_back(bs);
    }
    const std::string plats = get_opt("platforms", "");
    if (!plats.empty()) {
      spec.arguments.push_back("--platform");
      spec.arguments.push_back(plats);
    }
    const std::string proj_id = get_opt("project_id", "");
    if (!proj_id.empty()) {
      spec.arguments.push_back("--id");
      spec.arguments.push_back(proj_id);
    }
    if (is_library) {
      const std::string ns = get_opt("cpp_namespace", "");
      if (!ns.empty()) {
        spec.arguments.push_back("--namespace");
        spec.arguments.push_back(ns);
      }
    }
    spec.arguments.push_back("--yes");

    const std::int32_t rc = co_await EmitCommandAndRunAsync(std::move(spec), output);
    const std::filesystem::path created_dir = (parent_dir / request.project_name).lexically_normal();
    if (rc != 0 || !std::filesystem::is_directory(created_dir, ec)) {
      co_return sdk::CreateProjectResult{
          .succeeded = false,
          .error_message = "huxerui create exited with code " + std::to_string(rc),
      };
    }

    std::vector<std::string> open_uris;
    for (const char* rel : {"src/app.cpp", "src/main.cpp", "CMakeLists.txt", "mcpp.toml"}) {
      const std::filesystem::path cand = created_dir / rel;
      if (std::filesystem::is_regular_file(cand, ec)) {
        open_uris.push_back(huxerui::ide::LocalPathToUri(cand.string()));
        break;
      }
    }

    co_return sdk::CreateProjectResult{
        .succeeded = true,
        .created_directory_uri = huxerui::ide::LocalPathToUri(created_dir.string()),
        .open_file_uris = std::move(open_uris),
    };
  }

private:
  static bool IsZhLocale(std::string_view tag) {
    return tag.size() >= 2U && (tag[0] == 'z' || tag[0] == 'Z') && (tag[1] == 'h' || tag[1] == 'H');
  }

  std::string custom_cli_path_;
  std::string custom_sdk_home_;
};

} // namespace nib_huxerui

HPK_EXPORT_PLUGIN(
    nullptr,
    nullptr,
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::ProjectSystem, nib_huxerui::HuxerUIProjectSystem>(
        nib::sdk::ProjectSystems),
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::ProjectTemplateProvider,
                                      nib_huxerui::HuxerUIProjectTemplateProvider>(
        nib::sdk::ProjectTemplateProviders)
)
