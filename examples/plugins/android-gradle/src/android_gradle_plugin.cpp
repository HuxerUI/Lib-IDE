#include <huxerui/ide/contracts.bindings.h>
#include <huxerui/pluginkit/plugin.h>

#include "gradle_parser.h"
#include "process_util.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace android_gradle {

namespace pk = huxerui::pluginkit;
namespace sdk = huxerui::ide::sdk;

namespace {

struct PluginConfig {
  std::string android_sdk_path;
  std::string java_home;
  std::string gradle_args;
  bool auto_poll_adb = true;
};

std::string ReadStringSetting(const pk::SettingValues& settings, std::string_view key) {
  if (const auto it = settings.find(key); it != settings.end()) {
    if (const auto* s = std::get_if<std::string>(&it->second)) {
      return *s;
    }
  }
  return {};
}

bool ReadBoolSetting(const pk::SettingValues& settings, std::string_view key, bool fallback) {
  if (const auto it = settings.find(key); it != settings.end()) {
    if (const auto* b = std::get_if<bool>(&it->second)) {
      return *b;
    }
  }
  return fallback;
}

PluginConfig ExtractConfig(const pk::PluginContext& context) {
  const auto& s = context.Settings();
  PluginConfig cfg;
  cfg.android_sdk_path = ReadStringSetting(s, "android_sdk_path");
  cfg.java_home = ReadStringSetting(s, "java_home");
  cfg.gradle_args = ReadStringSetting(s, "gradle_args");
  cfg.auto_poll_adb = ReadBoolSetting(s, "auto_poll_adb", true);
  return cfg;
}

std::optional<std::string> ResolveAndroidSdkDir(const PluginConfig& cfg, const std::filesystem::path& gradle_root) {
  std::error_code ec;
  auto valid = [&](const std::string& p) -> std::optional<std::string> {
    if (!p.empty() && std::filesystem::is_directory(p, ec)) return p;
    return std::nullopt;
  };
  if (auto v = valid(cfg.android_sdk_path)) return v;
  if (auto v = ReadLocalPropertiesSdkDir(gradle_root); v && valid(*v)) return *v;
  if (auto v = GetEnvString("ANDROID_HOME"); v && valid(*v)) return *v;
  if (auto v = GetEnvString("ANDROID_SDK_ROOT"); v && valid(*v)) return *v;
#if defined(_WIN32)
  if (auto local = GetEnvString("LOCALAPPDATA")) {
    if (auto v = valid((std::filesystem::path(*local) / "Android" / "Sdk").string())) return v;
  }
#elif defined(__APPLE__)
  if (auto home = GetEnvString("HOME")) {
    if (auto v = valid((std::filesystem::path(*home) / "Library" / "Android" / "sdk").string())) return v;
  }
#else
  if (auto home = GetEnvString("HOME")) {
    if (auto v = valid((std::filesystem::path(*home) / "Android" / "Sdk").string())) return v;
  }
#endif
  return std::nullopt;
}

std::optional<std::string> ResolveAdbExecutable(const PluginConfig& cfg, const std::filesystem::path& gradle_root) {
  std::error_code ec;
#if defined(_WIN32)
  constexpr const char* kAdbName = "adb.exe";
#else
  constexpr const char* kAdbName = "adb";
#endif
  if (auto sdk_dir = ResolveAndroidSdkDir(cfg, gradle_root)) {
    const auto cand = std::filesystem::path(*sdk_dir) / "platform-tools" / kAdbName;
    if (std::filesystem::is_regular_file(cand, ec)) {
      return cand.string();
    }
  }
  return FindOnPath("adb");
}

std::string ResolveGradleExecutable(const std::filesystem::path& gradle_root) {
  std::error_code ec;
#if defined(_WIN32)
  const auto wrapper = gradle_root / "gradlew.bat";
#else
  const auto wrapper = gradle_root / "gradlew";
#endif
  if (std::filesystem::is_regular_file(wrapper, ec)) {
    return wrapper.string();
  }
  if (auto on_path = FindOnPath("gradle")) {
    return *on_path;
  }
  return "gradle";
}

std::map<std::string, std::string> BuildGradleEnv(const PluginConfig& cfg, const std::filesystem::path& gradle_root) {
  std::map<std::string, std::string> env;
  if (auto sdk_dir = ResolveAndroidSdkDir(cfg, gradle_root)) {
    env["ANDROID_HOME"] = *sdk_dir;
    env["ANDROID_SDK_ROOT"] = *sdk_dir;
  }
  if (!cfg.java_home.empty()) {
    env["JAVA_HOME"] = cfg.java_home;
  }
  return env;
}

struct CachedProjectState {
  std::filesystem::path gradle_root;
  std::string active_variant = "debug";
  std::map<std::string, GradleModuleInfo> modules_by_id;
};

} // namespace

class AndroidGradleProjectSystem final : public sdk::ProjectSystem {
public:
  explicit AndroidGradleProjectSystem(const pk::PluginContext& context)
      : config_(ExtractConfig(context)) {}

  huxerui::Task<sdk::ProjectProbeResult> ProbeAsync(std::string directory_uri) override {
    const auto root_opt = FileUriToLocalPath(directory_uri);
    if (!root_opt) {
      co_return sdk::ProjectProbeResult{};
    }
    const auto layout = DetectGradleLayout(*root_opt);
    if (!layout) {
      co_return sdk::ProjectProbeResult{};
    }
    sdk::ProjectProbeResult result;
    result.detected = true;
    result.project_name = layout->project_name;
    // Direct Android Gradle project gets high confidence (90); nested HuxerUI `platform/android`
    // coexists cleanly alongside the primary HuxerUI/CMake project (75).
    result.confidence = layout->is_nested_huxerui_android ? 75 : 90;
    for (const auto& marker : layout->marker_files) {
      result.marker_uris.push_back(LocalPathToFileUri(marker));
    }
    co_return result;
  }

  huxerui::Task<sdk::ProjectSnapshot> SyncAsync(
      std::string directory_uri,
      std::optional<std::string> requested_variant_id,
      std::shared_ptr<sdk::OutputSink> output
  ) override {
    const auto root_opt = FileUriToLocalPath(directory_uri);
    if (!root_opt) {
      co_return sdk::ProjectSnapshot{};
    }
    const auto layout = DetectGradleLayout(*root_opt);
    if (!layout) {
      co_return sdk::ProjectSnapshot{};
    }

    std::string active_variant = "debug";
    {
      std::lock_guard lock(mutex_);
      auto& state = projects_[directory_uri];
      state.gradle_root = layout->gradle_root;
      if (requested_variant_id && !requested_variant_id->empty()) {
        state.active_variant = *requested_variant_id;
      }
      active_variant = state.active_variant;
    }

    if (output) {
      co_await output->OnProgressAsync(sdk::ProgressUpdate{
          .token = "android-gradle-sync",
          .title = "Syncing Android Gradle project",
          .message = layout->project_name,
          .percentage = std::nullopt,
          .done = false,
      });
    }

    const auto included = ParseIncludedModules(layout->gradle_root);
    std::vector<GradleModuleInfo> module_infos;
    module_infos.reserve(included.size());
    for (const auto& mod_path : included) {
      module_infos.push_back(InspectGradleModule(layout->gradle_root, mod_path));
    }

    // Collect available build variants (defaulting to debug / release).
    std::vector<std::string> variant_names = {"debug", "release"};
    if (std::find(variant_names.begin(), variant_names.end(), active_variant) == variant_names.end()) {
      active_variant = "debug";
    }

    sdk::ProjectSnapshot snap;
    snap.system_id = "android-gradle";
    snap.root_uri = directory_uri;
    snap.name = layout->project_name;
    snap.active_variant_id = active_variant;

    for (const auto& v : variant_names) {
      snap.variants.push_back(sdk::BuildVariant{
          .id = v,
          .name = CapitalizeFirst(v),
          .target_platform = "android",
      });
    }

    const std::string cap_variant = CapitalizeFirst(active_variant);
    std::map<std::string, GradleModuleInfo> module_map;
    std::string compile_sdk_value;

    for (const auto& mod : module_infos) {
      if (compile_sdk_value.empty() && !mod.compile_sdk.empty()) {
        compile_sdk_value = mod.compile_sdk;
      }

      sdk::ProjectModule pm;
      pm.id = mod.gradle_path;
      pm.name = mod.name;
      pm.root_uri = LocalPathToFileUri(mod.directory);

      std::error_code ec;
      const std::pair<const char*, const char*> src_candidates[] = {
          {"src/main/java", "java"},
          {"src/main/kotlin", "kotlin"},
          {"src/main/cpp", "cpp"},
          {"src/main/res", "xml"},
          {"src/test/java", "java"},
          {"src/test/kotlin", "kotlin"},
      };
      std::set<std::string> langs;
      for (const auto& [rel, lang] : src_candidates) {
        const auto dir = mod.directory / rel;
        if (std::filesystem::is_directory(dir, ec)) {
          pm.source_root_uris.push_back(LocalPathToFileUri(dir));
          langs.insert(lang);
        }
      }
      if (langs.empty()) {
        langs.insert("java");
        langs.insert("kotlin");
      }
      pm.languages.assign(langs.begin(), langs.end());
      snap.modules.push_back(std::move(pm));

      if (mod.is_android_app || mod.is_android_lib) {
        const std::string assemble_task = mod.gradle_path + ":assemble" + cap_variant;
        snap.tasks.push_back(sdk::ProjectTask{
            .id = "gradle:" + assemble_task,
            .name = "Assemble " + mod.name + " (" + cap_variant + ")",
            .module_id = mod.gradle_path,
            .category = "build",
        });
        snap.tasks.push_back(sdk::ProjectTask{
            .id = "gradle:" + mod.gradle_path + ":test" + cap_variant + "UnitTest",
            .name = "Unit Tests " + mod.name + " (" + cap_variant + ")",
            .module_id = mod.gradle_path,
            .category = "test",
        });
        if (mod.is_android_app) {
          snap.tasks.push_back(sdk::ProjectTask{
              .id = "gradle:" + mod.gradle_path + ":install" + cap_variant,
              .name = "Install " + mod.name + " (" + cap_variant + ")",
              .module_id = mod.gradle_path,
              .category = "package",
          });
          snap.run_configs.push_back(sdk::RunConfig{
              .id = "android:run:" + mod.gradle_path,
              .name = mod.name + " (" + cap_variant + ")",
              .module_id = mod.gradle_path,
              .build_task_id = "gradle:" + assemble_task,
              .kind = "app",
              .supports_debug = false,
          });
        }
      }
      module_map[mod.gradle_path] = mod;
    }

    // Always expose top-level assemble & clean tasks even when settings.gradle only declares root scripts.
    snap.tasks.push_back(sdk::ProjectTask{
        .id = "gradle:assemble" + cap_variant,
        .name = "Assemble All (" + cap_variant + ")",
        .module_id = {},
        .category = "build",
    });
    snap.tasks.push_back(sdk::ProjectTask{
        .id = "gradle:clean",
        .name = "Clean Build Outputs",
        .module_id = {},
        .category = "clean",
    });

    // Export language workspace environments (Java / Kotlin) with resolved SDK & JDK paths.
    std::map<std::string, std::string> lang_props;
    if (auto sdk_dir = ResolveAndroidSdkDir(config_, layout->gradle_root)) {
      lang_props["android.sdk"] = *sdk_dir;
    }
    if (!compile_sdk_value.empty()) {
      lang_props["android.compileSdk"] = compile_sdk_value;
    }
    std::optional<std::string> java_home =
        !config_.java_home.empty() ? std::optional<std::string>(config_.java_home) : GetEnvString("JAVA_HOME");
    if (java_home) {
      lang_props["java.home"] = *java_home;
    }
    for (const char* lang_id : {"java", "kotlin"}) {
      snap.language_envs.push_back(sdk::LanguageWorkspaceEnv{
          .workspace_root_uri = directory_uri,
          .language_id = lang_id,
          .toolchain_root = java_home,
          .properties = lang_props,
      });
    }

    {
      std::lock_guard lock(mutex_);
      auto& state = projects_[directory_uri];
      state.gradle_root = layout->gradle_root;
      state.active_variant = active_variant;
      state.modules_by_id = std::move(module_map);
    }

    if (output) {
      co_await output->OnOutputAsync(
          "Android Gradle synced '" + snap.name + "' (" + std::to_string(snap.modules.size()) + " module(s), variant " +
              cap_variant + ")\n",
          false
      );
      co_await output->OnProgressAsync(sdk::ProgressUpdate{
          .token = "android-gradle-sync",
          .title = "Android Gradle Sync",
          .message = "Done",
          .percentage = 100u,
          .done = true,
      });
    }

    co_return snap;
  }

  huxerui::Task<sdk::Subscription<>> SubscribeEventsAsync(
      std::string directory_uri,
      std::shared_ptr<sdk::ProjectEventSink> sink
  ) override {
    const auto root_opt = FileUriToLocalPath(directory_uri);
    const std::filesystem::path gradle_root = [&]() {
      if (root_opt) {
        if (auto layout = DetectGradleLayout(*root_opt)) return layout->gradle_root;
        return *root_opt;
      }
      return std::filesystem::path{};
    }();
    const PluginConfig cfg = config_;

    co_return pk::Subscription<>::Create([cfg, gradle_root, sink = std::move(sink)](pk::SubscriptionContext ctx)
                                             -> std::function<void()> {
      if (!cfg.auto_poll_adb || !sink) {
        return {};
      }
      auto poller = std::make_shared<std::jthread>([ctx, cfg, gradle_root, sink](std::stop_token) {
        std::vector<sdk::TargetDevice> previous;
        bool initialized = false;
        while (!ctx.StopToken().stop_requested()) {
          if (auto adb = ResolveAdbExecutable(cfg, gradle_root)) {
            ProcessSpec spec;
            spec.executable = *adb;
            spec.arguments = {"devices", "-l"};
            const auto res = RunProcessCapture(spec, ctx.StopToken());
            if (!ctx.StopToken().stop_requested() && res.exit_code == 0) {
              auto current = ParseAdbDevicesOutput(res.stdout_text);
              if (!initialized || current != previous) {
                initialized = true;
                previous = current;
                // Marshal push notification onto the plugin application thread via ctx.Post -> ctx.Launch.
                ctx.Post([ctx, sink, devices = std::move(current)]() mutable {
                  if (ctx.StopToken().stop_requested() || !sink) return;
                  try {
                    (void)ctx.Launch([sink, devices = std::move(devices)]() mutable -> huxerui::Task<void> {
                      co_await sink->OnDevicesChangedAsync("android-gradle", std::move(devices));
                    });
                  } catch (...) {
                  }
                });
              }
            }
          }
          // Sleep up to 3 seconds in short increments so teardown exits promptly.
          for (int i = 0; i < 30 && !ctx.StopToken().stop_requested(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
          }
        }
      });

      return [poller] {
        poller->request_stop();
        if (poller->joinable()) poller->join();
      };
    });
  }

  huxerui::Task<std::int32_t> RunTaskAsync(
      std::string directory_uri,
      std::string task_id,
      std::optional<std::string> device_id,
      std::shared_ptr<sdk::OutputSink> output
  ) override {
    (void)device_id;
    const auto gradle_root = ResolveGradleRoot(directory_uri);
    if (!gradle_root) {
      if (output) co_await output->OnOutputAsync("error: Android Gradle project root not found.\n", true);
      co_return 1;
    }

    std::string gradle_task = task_id;
    if (gradle_task.starts_with("gradle:")) {
      gradle_task = gradle_task.substr(7);
    }
    if (gradle_task.empty()) {
      gradle_task = "assembleDebug";
    }

    ProcessSpec spec;
    spec.executable = ResolveGradleExecutable(*gradle_root);
    spec.working_directory = gradle_root->string();
    spec.arguments.push_back(gradle_task);
    spec.arguments.push_back("--console=plain");
    for (auto& extra : SplitWhitespaceArgs(config_.gradle_args)) {
      spec.arguments.push_back(std::move(extra));
    }
    spec.env_overrides = BuildGradleEnv(config_, *gradle_root);

    co_return co_await RunStreamingWithDiagnosticsAsync(std::move(spec), *gradle_root, std::move(output));
  }

  huxerui::Task<std::int32_t> RunConfigurationAsync(
      std::string directory_uri,
      std::string run_config_id,
      std::optional<std::string> device_id,
      std::shared_ptr<sdk::OutputSink> output
  ) override {
    const auto gradle_root = ResolveGradleRoot(directory_uri);
    if (!gradle_root) {
      if (output) co_await output->OnOutputAsync("error: Android Gradle project root not found.\n", true);
      co_return 1;
    }

    std::string module_path = ":app";
    if (run_config_id.starts_with("android:run:")) {
      module_path = run_config_id.substr(12);
    }

    std::string variant = "debug";
    GradleModuleInfo mod_info;
    bool have_mod = false;
    {
      std::lock_guard lock(mutex_);
      if (const auto pit = projects_.find(directory_uri); pit != projects_.end()) {
        variant = pit->second.active_variant;
        if (const auto mit = pit->second.modules_by_id.find(module_path); mit != pit->second.modules_by_id.end()) {
          mod_info = mit->second;
          have_mod = true;
        }
      }
    }
    if (!have_mod) {
      mod_info = InspectGradleModule(*gradle_root, module_path);
    }

    // Step 1: Assemble APK.
    const std::string assemble_task = "gradle:" + module_path + ":assemble" + CapitalizeFirst(variant);
    const std::int32_t build_rc = co_await RunTaskAsync(directory_uri, assemble_task, device_id, output);
    if (build_rc != 0) {
      co_return build_rc;
    }

    // Step 2: Locate built APK.
    const auto apk_opt = FindBuiltApk(mod_info.directory, variant);
    if (!apk_opt) {
      if (output) {
        co_await output->OnOutputAsync("error: Built APK not found under " +
                                           (mod_info.directory / "build" / "outputs" / "apk").string() + "\n",
                                       true);
      }
      co_return 1;
    }

    // Step 3: Resolve adb + target device.
    const auto adb_opt = ResolveAdbExecutable(config_, *gradle_root);
    if (!adb_opt) {
      if (output) {
        co_await output->OnOutputAsync("error: adb executable not found. Configure Android SDK Path in Settings.\n",
                                       true);
      }
      co_return 1;
    }

    std::string target_serial = device_id.value_or(std::string{});
    if (target_serial.empty()) {
      const auto devices = co_await ListDevicesAsync(directory_uri);
      for (const auto& d : devices) {
        if (d.online) {
          target_serial = d.id;
          break;
        }
      }
    }
    if (target_serial.empty()) {
      if (output) {
        co_await output->OnOutputAsync(
            "error: No online Android device or emulator connected (checked via adb devices).\n", true);
      }
      co_return 1;
    }

    // Step 4: Install APK via adb.
    ProcessSpec install_spec;
    install_spec.executable = *adb_opt;
    install_spec.working_directory = gradle_root->string();
    install_spec.arguments = {"-s", target_serial, "install", "-r", apk_opt->string()};
    const std::int32_t install_rc = co_await RunStreamingWithDiagnosticsAsync(std::move(install_spec), *gradle_root, output);
    if (install_rc != 0) {
      co_return install_rc;
    }

    // Step 5: Launch application activity on device.
    if (!mod_info.application_id.empty()) {
      ProcessSpec launch_spec;
      launch_spec.executable = *adb_opt;
      launch_spec.working_directory = gradle_root->string();
      if (!mod_info.launcher_activity.empty()) {
        launch_spec.arguments = {
            "-s", target_serial, "shell", "am", "start", "-n",
            mod_info.application_id + "/" + mod_info.launcher_activity,
        };
      } else {
        launch_spec.arguments = {
            "-s", target_serial, "shell", "monkey", "-p", mod_info.application_id,
            "-c", "android.intent.category.LAUNCHER", "1",
        };
      }
      co_return co_await RunStreamingWithDiagnosticsAsync(std::move(launch_spec), *gradle_root, std::move(output));
    }

    co_return 0;
  }

  huxerui::Task<std::vector<sdk::TargetDevice>> ListDevicesAsync(std::string directory_uri) override {
    const auto gradle_root = ResolveGradleRoot(directory_uri).value_or(std::filesystem::path{});
    const auto adb_opt = ResolveAdbExecutable(config_, gradle_root);
    if (!adb_opt) {
      co_return std::vector<sdk::TargetDevice>{};
    }
    ProcessSpec spec;
    spec.executable = *adb_opt;
    spec.arguments = {"devices", "-l"};
    const auto res = co_await pk::RunInvocationWorker(
        [spec](std::stop_token stop) { return RunProcessCapture(spec, stop); });
    if (res.exit_code != 0) {
      co_return std::vector<sdk::TargetDevice>{};
    }
    co_return ParseAdbDevicesOutput(res.stdout_text);
  }

  huxerui::Task<std::optional<sdk::DapLaunchSpec>> PrepareDebugAsync(
      std::string,
      std::string,
      std::optional<std::string>
  ) override {
    co_return std::nullopt;
  }

private:
  std::optional<std::filesystem::path> ResolveGradleRoot(const std::string& directory_uri) {
    {
      std::lock_guard lock(mutex_);
      if (const auto it = projects_.find(directory_uri); it != projects_.end() && !it->second.gradle_root.empty()) {
        return it->second.gradle_root;
      }
    }
    if (auto local = FileUriToLocalPath(directory_uri)) {
      if (auto layout = DetectGradleLayout(*local)) return layout->gradle_root;
      return *local;
    }
    return std::nullopt;
  }

  huxerui::Task<std::int32_t> RunStreamingWithDiagnosticsAsync(
      ProcessSpec spec,
      const std::filesystem::path& gradle_root,
      std::shared_ptr<sdk::OutputSink> output
  ) {
    const auto inv_stop = co_await pk::GetInvocationStopToken();

    if (output) {
      std::string banner = "$ " + spec.executable;
      for (const auto& a : spec.arguments) banner += " " + a;
      banner.push_back('\n');
      co_await output->OnOutputAsync(std::move(banner), false);
    }

    struct SharedPipeState {
      std::mutex mutex;
      std::deque<OutputChunk> queue;
      std::optional<huxerui::CallbackCompletion<void>> waiter;
      bool done = false;
      std::int32_t exit_code = 1;
      std::string spawn_error;
      std::stop_source proc_stop;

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

      void Finish(std::int32_t code, std::string err) {
        std::optional<huxerui::CallbackCompletion<void>> w;
        {
          std::lock_guard lock(mutex);
          exit_code = code;
          spawn_error = std::move(err);
          done = true;
          w = std::exchange(waiter, std::nullopt);
        }
        if (w) w->Complete();
      }
    };
    auto shared = std::make_shared<SharedPipeState>();

    std::stop_callback forward_cancel(inv_stop, [shared] {
      shared->proc_stop.request_stop();
      shared->Wake();
    });

    std::thread runner([shared, spec = std::move(spec)]() mutable {
      std::string spawn_err;
      const std::int32_t rc = RunProcessBlocking(
          spec,
          shared->proc_stop.get_token(),
          [&](std::string_view chunk, bool is_err) {
            shared->Push(OutputChunk{std::string(chunk), is_err});
          },
          spawn_err
      );
      shared->Finish(rc, std::move(spawn_err));
    });

    struct ThreadJoinGuard {
      std::shared_ptr<SharedPipeState> shared;
      std::thread& thread;
      ~ThreadJoinGuard() {
        shared->proc_stop.request_stop();
        if (thread.joinable()) thread.join();
      }
    } join_guard{shared, runner};

    std::string partial_out;
    std::string partial_err;

    for (;;) {
      std::deque<OutputChunk> batch;
      bool is_done = false;
      {
        std::lock_guard lock(shared->mutex);
        batch.swap(shared->queue);
        is_done = shared->done;
      }

      for (auto& chunk : batch) {
        if (output) {
          co_await output->OnOutputAsync(chunk.text, chunk.is_stderr);
          std::string& partial = chunk.is_stderr ? partial_err : partial_out;
          partial.append(chunk.text);
          std::size_t pos = 0;
          for (;;) {
            const std::size_t nl = partial.find('\n', pos);
            if (nl == std::string::npos) break;
            std::string_view line(partial.data() + pos, nl - pos);
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            if (auto diag = ParseGradleDiagnosticLine(line, gradle_root)) {
              co_await output->OnDiagnosticAsync(std::move(*diag));
            }
            pos = nl + 1;
          }
          if (pos > 0) partial.erase(0, pos);
        }
      }

      if (inv_stop.stop_requested()) {
        shared->proc_stop.request_stop();
        break;
      }
      if (is_done) {
        std::lock_guard lock(shared->mutex);
        if (shared->queue.empty()) break;
        continue;
      }
      co_await huxerui::AwaitCallback<void>(
          [shared, inv_stop](huxerui::CallbackCompletion<void> complete) -> std::function<void()> {
        bool ready_now = false;
        {
          std::lock_guard lock(shared->mutex);
          if (!shared->queue.empty() || shared->done || inv_stop.stop_requested()) {
            ready_now = true;
          } else {
            shared->waiter = complete;
          }
        }
        if (ready_now) {
          complete.Complete();
          return std::function<void()>{};
        }
        return [shared]() {
          std::lock_guard lock(shared->mutex);
          shared->waiter.reset();
          shared->proc_stop.request_stop();
        };
      });
    }

    if (runner.joinable()) {
      runner.join();
    }

    if (output) {
      if (!partial_out.empty()) {
        if (auto diag = ParseGradleDiagnosticLine(partial_out, gradle_root)) {
          co_await output->OnDiagnosticAsync(std::move(*diag));
        }
      }
      if (!partial_err.empty()) {
        if (auto diag = ParseGradleDiagnosticLine(partial_err, gradle_root)) {
          co_await output->OnDiagnosticAsync(std::move(*diag));
        }
      }
      if (!shared->spawn_error.empty()) {
        co_await output->OnOutputAsync("error: " + shared->spawn_error + "\n", true);
      }
    }

    co_return inv_stop.stop_requested() ? 130 : shared->exit_code;
  }

  PluginConfig config_;
  std::mutex mutex_;
  std::map<std::string, CachedProjectState> projects_;
};

} // namespace android_gradle

HPK_EXPORT_PLUGIN(
    nullptr,
    nullptr,
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::ProjectSystem, android_gradle::AndroidGradleProjectSystem>(
        huxerui::ide::sdk::ProjectSystems
    )
)
