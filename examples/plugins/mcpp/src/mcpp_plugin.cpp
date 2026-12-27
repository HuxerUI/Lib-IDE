#include <huxerui/ide/contracts.bindings.h>
#include <huxerui/ide/ui_contracts.bindings.h>
#include <huxerui/ide/uri.h>
#include <huxerui/pluginkit/plugin.h>
#include <huxerui/process.h>
#include <nlohmann/json.hpp>

#include "mcpp_panel.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdint>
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

namespace nib_mcpp {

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

std::string Trim(std::string_view sv) {
  std::size_t first = 0;
  while (first < sv.size() && std::isspace(static_cast<unsigned char>(sv[first])) != 0) {
    ++first;
  }
  std::size_t last = sv.size();
  while (last > first && std::isspace(static_cast<unsigned char>(sv[last - 1])) != 0) {
    --last;
  }
  return std::string(sv.substr(first, last - first));
}

std::string StripTomlComment(std::string_view line) {
  bool in_double = false;
  bool in_single = false;
  bool escaped = false;
  for (std::size_t i = 0; i < line.size(); ++i) {
    const char ch = line[i];
    if (in_double) {
      if (escaped) {
        escaped = false;
      } else if (ch == '\\') {
        escaped = true;
      } else if (ch == '"') {
        in_double = false;
      }
    } else if (in_single) {
      if (ch == '\'') {
        in_single = false;
      }
    } else {
      if (ch == '"') {
        in_double = true;
      } else if (ch == '\'') {
        in_single = true;
      } else if (ch == '#') {
        return std::string(line.substr(0, i));
      }
    }
  }
  return std::string(line);
}

std::string UnquoteTomlString(std::string_view raw) {
  const std::string t = Trim(raw);
  if (t.size() >= 2 && ((t.front() == '"' && t.back() == '"') || (t.front() == '\'' && t.back() == '\''))) {
    const char quote = t.front();
    if (quote == '\'') {
      return t.substr(1, t.size() - 2);
    }
    std::string out;
    out.reserve(t.size() - 2);
    bool esc = false;
    for (std::size_t i = 1; i + 1 < t.size(); ++i) {
      const char ch = t[i];
      if (esc) {
        switch (ch) {
          case 'n': out.push_back('\n'); break;
          case 'r': out.push_back('\r'); break;
          case 't': out.push_back('\t'); break;
          default: out.push_back(ch); break;
        }
        esc = false;
      } else if (ch == '\\') {
        esc = true;
      } else {
        out.push_back(ch);
      }
    }
    return out;
  }
  return t;
}

std::vector<std::string> ParseTomlStringArray(std::string_view raw) {
  std::vector<std::string> items;
  std::size_t i = 0;
  while (i < raw.size()) {
    const char ch = raw[i];
    if (ch == '"' || ch == '\'') {
      const char quote = ch;
      std::size_t j = i + 1;
      bool esc = false;
      while (j < raw.size()) {
        if (quote == '"' && esc) {
          esc = false;
        } else if (quote == '"' && raw[j] == '\\') {
          esc = true;
        } else if (raw[j] == quote) {
          break;
        }
        ++j;
      }
      if (j < raw.size()) {
        items.push_back(UnquoteTomlString(raw.substr(i, j - i + 1)));
        i = j + 1;
        continue;
      }
    }
    ++i;
  }
  return items;
}

std::vector<std::string> SplitWhitespaceArgs(std::string_view input) {
  std::vector<std::string> args;
  std::string cur;
  bool in_quotes = false;
  char quote_char = '\0';
  for (const char ch : input) {
    if (in_quotes) {
      if (ch == quote_char) {
        in_quotes = false;
      } else {
        cur.push_back(ch);
      }
    } else if (ch == '"' || ch == '\'') {
      in_quotes = true;
      quote_char = ch;
    } else if (std::isspace(static_cast<unsigned char>(ch)) != 0) {
      if (!cur.empty()) {
        args.push_back(std::move(cur));
        cur.clear();
      }
    } else {
      cur.push_back(ch);
    }
  }
  if (!cur.empty()) {
    args.push_back(std::move(cur));
  }
  return args;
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

// ---------------------------------------------------------------------------
// `mcpp.toml` Manifest Parser
// ---------------------------------------------------------------------------

struct McppTarget final {
  std::string name;
  std::string kind;
  std::string main_path;
};

struct McppManifest final {
  std::string package_namespace;
  std::string package_name;
  std::string version;
  std::string standard;
  bool has_workspace = false;
  bool has_lib = false;
  std::vector<std::string> workspace_members;
  std::vector<McppTarget> targets;
  std::vector<std::string> custom_profiles;
  std::vector<ProjectDepEntry> dependencies;

  std::string DisplayName(const std::filesystem::path& dir) const {
    if (!package_name.empty()) {
      return package_name;
    }
    return dir.filename().string();
  }
};

bool HasDefaultMainSource(const std::filesystem::path& dir) {
  std::error_code ec;
  for (const char* rel : {"src/main.cpp", "src/main.cc", "src/main.cxx", "src/main.cppm"}) {
    if (std::filesystem::is_regular_file(dir / rel, ec)) {
      return true;
    }
  }
  return false;
}

bool IsRunnableKind(std::string_view kind) {
  return kind == "app" || kind == "bin" || kind == "executable";
}

std::optional<McppManifest> ParseMcppManifest(const std::filesystem::path& manifest_path) {
  const auto text = ReadLocalFileText(manifest_path);
  if (!text) {
    return std::nullopt;
  }

  McppManifest out;
  std::map<std::string, std::size_t, std::less<>> target_index;
  std::set<std::string> seen_profiles;

  auto ensure_target = [&](const std::string& name) -> McppTarget& {
    if (const auto it = target_index.find(name); it != target_index.end()) {
      return out.targets[it->second];
    }
    target_index.emplace(name, out.targets.size());
    out.targets.push_back(McppTarget{.name = name});
    return out.targets.back();
  };

  auto add_profile = [&](const std::string& prof) {
    if (prof.empty() || prof == "dev" || prof == "release" || prof == "dist") {
      return;
    }
    if (seen_profiles.insert(prof).second) {
      out.custom_profiles.push_back(prof);
    }
  };

  std::string current_section;
  bool collecting_array = false;
  std::string pending_array_key;
  std::string pending_array_section;
  std::string pending_array_buf;

  auto flush_key_value = [&](const std::string& sec, const std::string& key, const std::string& val) {
    if (sec == "package") {
      if (key == "namespace") out.package_namespace = UnquoteTomlString(val);
      else if (key == "name") out.package_name = UnquoteTomlString(val);
      else if (key == "version") out.version = UnquoteTomlString(val);
      else if (key == "standard") out.standard = UnquoteTomlString(val);
    } else if (sec == "workspace") {
      out.has_workspace = true;
      if (key == "members") {
        auto members = ParseTomlStringArray(val);
        out.workspace_members.insert(out.workspace_members.end(), members.begin(), members.end());
      }
    } else if (sec == "lib") {
      out.has_lib = true;
    } else if (sec == "dependencies" || sec == "dev-dependencies" || sec == "build-dependencies") {
      const std::string dep_name = UnquoteTomlString(key);
      if (!dep_name.empty()) {
        out.dependencies.push_back(ProjectDepEntry{
            .name = dep_name,
            .spec = UnquoteTomlString(val),
            .is_dev = (sec == "dev-dependencies"),
            .is_build = (sec == "build-dependencies"),
        });
      }
    } else if (sec == "profile") {
      add_profile(UnquoteTomlString(key));
    } else if (sec.starts_with("targets.")) {
      const std::string tname = UnquoteTomlString(sec.substr(std::string_view("targets.").size()));
      if (!tname.empty() && tname.find('.') == std::string::npos) {
        auto& tgt = ensure_target(tname);
        if (key == "kind") tgt.kind = UnquoteTomlString(val);
        else if (key == "main") tgt.main_path = UnquoteTomlString(val);
      }
    }
  };

  std::istringstream iss(*text);
  std::string raw_line;
  while (std::getline(iss, raw_line)) {
    const std::string cleaned = Trim(StripTomlComment(raw_line));
    if (cleaned.empty()) {
      continue;
    }

    if (collecting_array) {
      pending_array_buf.push_back(' ');
      pending_array_buf += cleaned;
      if (cleaned.find(']') != std::string::npos) {
        flush_key_value(pending_array_section, pending_array_key, pending_array_buf);
        collecting_array = false;
        pending_array_key.clear();
        pending_array_section.clear();
        pending_array_buf.clear();
      }
      continue;
    }

    if (cleaned.front() == '[' && cleaned.back() == ']') {
      std::string sec = Trim(std::string_view(cleaned).substr(1, cleaned.size() - 2));
      if (!sec.empty() && sec.front() == '[' && sec.back() == ']') {
        sec = Trim(std::string_view(sec).substr(1, sec.size() - 2));
      }
      current_section = std::move(sec);
      if (current_section == "workspace") {
        out.has_workspace = true;
      } else if (current_section == "lib") {
        out.has_lib = true;
      } else if (current_section.starts_with("profile.")) {
        const std::string prof = UnquoteTomlString(current_section.substr(std::string_view("profile.").size()));
        add_profile(prof);
      } else if (current_section.starts_with("targets.")) {
        const std::string tname = UnquoteTomlString(current_section.substr(std::string_view("targets.").size()));
        if (!tname.empty() && tname.find('.') == std::string::npos) {
          (void)ensure_target(tname);
        }
      }
      continue;
    }

    const std::size_t eq = cleaned.find('=');
    if (eq == std::string::npos) {
      continue;
    }
    const std::string key = Trim(std::string_view(cleaned).substr(0, eq));
    const std::string val = Trim(std::string_view(cleaned).substr(eq + 1));
    if (key.empty()) {
      continue;
    }

    if (!val.empty() && val.front() == '[' && val.find(']') == std::string::npos) {
      collecting_array = true;
      pending_array_section = current_section;
      pending_array_key = key;
      pending_array_buf = val;
      continue;
    }

    flush_key_value(current_section, key, val);
  }

  return out;
}

struct WorkspacePackage final {
  std::string member_flag; // empty for root single-package projects; package name for workspace members
  std::filesystem::path directory;
  McppManifest manifest;
};

std::vector<WorkspacePackage> DiscoverWorkspacePackages(const std::filesystem::path& root,
                                                        const McppManifest& root_manifest) {
  std::vector<WorkspacePackage> pkgs;
  std::error_code ec;

  auto append_if_package = [&](const std::filesystem::path& dir) {
    const std::filesystem::path mf = dir / "mcpp.toml";
    if (!std::filesystem::is_regular_file(mf, ec)) {
      return;
    }
    auto parsed = ParseMcppManifest(mf);
    if (!parsed) {
      return;
    }
    const std::string name = parsed->DisplayName(dir);
    pkgs.push_back(WorkspacePackage{
        .member_flag = name,
        .directory = dir,
        .manifest = std::move(*parsed),
    });
  };

  if (root_manifest.has_workspace && !root_manifest.workspace_members.empty()) {
    std::set<std::string> seen_dirs;
    for (const auto& pattern : root_manifest.workspace_members) {
      if (pattern.ends_with("/*") || pattern.ends_with("\\*")) {
        const std::filesystem::path parent = root / pattern.substr(0, pattern.size() - 2);
        if (std::filesystem::is_directory(parent, ec)) {
          std::vector<std::filesystem::path> children;
          for (const auto& entry : std::filesystem::directory_iterator(parent, ec)) {
            if (entry.is_directory(ec)) {
              children.push_back(entry.path());
            }
          }
          std::sort(children.begin(), children.end());
          for (const auto& ch : children) {
            if (seen_dirs.insert(ch.lexically_normal().string()).second) {
              append_if_package(ch);
            }
          }
        }
      } else {
        const std::filesystem::path member_dir = (root / pattern).lexically_normal();
        if (seen_dirs.insert(member_dir.string()).second) {
          append_if_package(member_dir);
        }
      }
    }
  }

  if (pkgs.empty()) {
    pkgs.push_back(WorkspacePackage{
        .member_flag = {},
        .directory = root,
        .manifest = root_manifest,
    });
  }
  return pkgs;
}

struct DiscoveredTest final {
  std::string member;
  std::string name;
};

std::vector<DiscoveredTest> FallbackScanTestsFromDisk(const std::vector<WorkspacePackage>& pkgs) {
  std::vector<DiscoveredTest> tests;
  std::error_code ec;
  for (const auto& pkg : pkgs) {
    const std::filesystem::path tests_dir = pkg.directory / "tests";
    if (!std::filesystem::is_directory(tests_dir, ec)) {
      continue;
    }
    for (const auto& entry : std::filesystem::recursive_directory_iterator(tests_dir, ec)) {
      if (!entry.is_regular_file(ec)) {
        continue;
      }
      const std::string ext = entry.path().extension().string();
      if (ext == ".cpp" || ext == ".cc" || ext == ".cxx" || ext == ".cppm") {
        tests.push_back(DiscoveredTest{
            .member = pkg.member_flag,
            .name = entry.path().stem().string(),
        });
      }
    }
  }
  std::sort(tests.begin(), tests.end(), [](const DiscoveredTest& a, const DiscoveredTest& b) {
    return std::tie(a.member, a.name) < std::tie(b.member, b.name);
  });
  return tests;
}

std::optional<std::filesystem::path> FindCompileCommandsDir(const std::filesystem::path& root) {
  std::error_code ec;
  if (std::filesystem::is_regular_file(root / "compile_commands.json", ec)) {
    return root;
  }
  const std::filesystem::path target_dir = root / "target";
  if (!std::filesystem::is_directory(target_dir, ec)) {
    return std::nullopt;
  }
  if (std::filesystem::is_regular_file(target_dir / "compile_commands.json", ec)) {
    return target_dir;
  }

  // Prefer the directory pointed to by target/.last-result.json when present.
  if (const auto last_text = ReadLocalFileText(target_dir / ".last-result.json")) {
    const auto parsed = nlohmann::json::parse(*last_text, nullptr, false);
    if (parsed.is_object()) {
      if (const auto data_it = parsed.find("data"); data_it != parsed.end() && data_it->is_object()) {
        if (const auto res_it = data_it->find("result"); res_it != data_it->end() && res_it->is_string()) {
          const std::filesystem::path res_dir = std::filesystem::path(res_it->get<std::string>()).parent_path();
          if (std::filesystem::is_regular_file(res_dir / "compile_commands.json", ec)) {
            return res_dir;
          }
        }
      }
    }
  }

  // Fallback: newest compile_commands.json within target/ (depth <= 3).
  std::optional<std::filesystem::path> newest_dir;
  std::filesystem::file_time_type newest_time{};
  std::filesystem::recursive_directory_iterator it(
      target_dir, std::filesystem::directory_options::skip_permission_denied, ec);
  std::filesystem::recursive_directory_iterator end;
  for (; !ec && it != end; it.increment(ec)) {
    if (it.depth() > 3) {
      it.disable_recursion_pending();
      continue;
    }
    if (it->is_regular_file(ec) && it->path().filename() == "compile_commands.json") {
      const auto mtime = it->last_write_time(ec);
      if (!ec && (!newest_dir || mtime > newest_time)) {
        newest_time = mtime;
        newest_dir = it->path().parent_path();
      }
    }
  }
  return newest_dir;
}

std::pair<std::string, std::string> SplitQualifiedId(std::string_view payload) {
  const std::size_t sep = payload.find('|');
  if (sep == std::string_view::npos) {
    return {{}, std::string(payload)};
  }
  return {std::string(payload.substr(0, sep)), std::string(payload.substr(sep + 1))};
}

std::string FormatProfileDisplayName(std::string_view id) {
  if (id == "dev") return "Dev (Debug)";
  if (id == "release") return "Release";
  if (id == "dist") return "Dist";
  return std::string(id);
}

} // namespace

// ---------------------------------------------------------------------------
// mcpp ProjectSystem
// ---------------------------------------------------------------------------

class McppProjectSystem final : public sdk::ProjectSystem {
public:
  explicit McppProjectSystem(const pk::PluginContext& context)
      : custom_mcpp_path_(ReadSettingString(context.Settings(), "mcpp_path")),
        toolchain_override_(ReadSettingString(context.Settings(), "toolchain")),
        features_override_(ReadSettingString(context.Settings(), "features")),
        extra_args_(SplitWhitespaceArgs(ReadSettingString(context.Settings(), "extra_args"))) {}

  huxerui::Task<sdk::ProjectProbeResult> ProbeAsync(std::string directory_uri) override {
    const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return sdk::ProjectProbeResult{};
    }
    const std::filesystem::path root(*local_opt);
    const std::filesystem::path manifest_path = root / "mcpp.toml";
    const auto manifest = ParseMcppManifest(manifest_path);
    if (!manifest) {
      co_return sdk::ProjectProbeResult{};
    }

    std::vector<std::string> markers = {huxerui::ide::LocalPathToUri(manifest_path.string())};
    std::error_code ec;
    if (const std::filesystem::path build_mcpp = root / "build.mcpp";
        std::filesystem::is_regular_file(build_mcpp, ec)) {
      markers.push_back(huxerui::ide::LocalPathToUri(build_mcpp.string()));
    }

    McppSharedState::Instance().SetActiveProject(ActiveProjectContext{
        .root_dir = root.string(),
        .project_name = manifest->DisplayName(root),
        .dependencies = manifest->dependencies,
    });

    co_return sdk::ProjectProbeResult{
        .detected = true,
        .project_name = manifest->DisplayName(root),
        .confidence = 88,
        .marker_uris = std::move(markers),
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
    const auto root_manifest = ParseMcppManifest(root / "mcpp.toml");
    if (!root_manifest) {
      co_return sdk::ProjectSnapshot{};
    }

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
        variant = "dev";
      }
      active_variants_[norm_uri] = variant;
      is_workspace_root_[norm_uri] = root_manifest->has_workspace;
    }

    // Only invoke `mcpp build --configure-only` on explicit user Sync (never mutate target/
    // or trigger network downloads on passive initial folder open).
    if (is_explicit_sync && output) {
      auto cfg_spec = MakeBaseProcessOptions(root);
      cfg_spec.arguments = {"build", "--configure-only"};
      AppendProfileAndCommonFlags(cfg_spec.arguments, variant, root_manifest->has_workspace, true);
      const std::int32_t rc = co_await EmitCommandAndRunAsync(std::move(cfg_spec), output);
      if (rc != 0 && output) {
        co_await output->OnOutputAsync("mcpp configure exited with code " + std::to_string(rc) + "\n", true);
      }
    }

    const auto pkgs = DiscoverWorkspacePackages(root, *root_manifest);
    McppSharedState::Instance().SetActiveProject(ActiveProjectContext{
        .root_dir = root.string(),
        .project_name = root_manifest->DisplayName(root),
        .dependencies = root_manifest->dependencies,
    });
    const auto tests = co_await DiscoverTestsOfflineAsync(root, root_manifest->has_workspace, pkgs);
    co_return BuildSnapshot(root, norm_uri, *root_manifest, pkgs, tests, variant);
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
    const bool is_ws = IsWorkspaceRoot(norm_uri, root);

    auto spec = MakeBaseProcessOptions(root);
    if (task_id == "mcpp:clean") {
      spec.arguments = {"clean"};
    } else if (task_id == "mcpp:clean:stale") {
      spec.arguments = {"clean", "--stale"};
    } else if (task_id == "mcpp:configure") {
      spec.arguments = {"build", "--configure-only"};
      AppendProfileAndCommonFlags(spec.arguments, variant, is_ws, true);
    } else if (task_id == "mcpp:pack") {
      spec.arguments = {"pack"};
      AppendExtraArgs(spec.arguments);
    } else if (task_id == "mcpp:test") {
      spec.arguments = {"test"};
      AppendProfileAndCommonFlags(spec.arguments, variant, is_ws, true);
    } else if (task_id.starts_with("mcpp:test:")) {
      const auto [member, test_name] = SplitQualifiedId(task_id.substr(std::string_view("mcpp:test:").size()));
      spec.arguments = {"test"};
      AppendProfileAndCommonFlags(spec.arguments, variant, false, true);
      if (!member.empty()) {
        spec.arguments.push_back("-p");
        spec.arguments.push_back(member);
      }
      if (!test_name.empty()) {
        spec.arguments.push_back(test_name);
      }
    } else if (task_id.starts_with("mcpp:build:pkg:")) {
      const std::string member = task_id.substr(std::string_view("mcpp:build:pkg:").size());
      spec.arguments = {"build"};
      AppendProfileAndCommonFlags(spec.arguments, variant, false, true);
      spec.arguments.push_back("-p");
      spec.arguments.push_back(member);
    } else {
      // Default: mcpp:build
      spec.arguments = {"build"};
      AppendProfileAndCommonFlags(spec.arguments, variant, is_ws, true);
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
    if (run_config_id == "mcpp:run:tests") {
      co_return co_await RunTaskAsync(directory_uri, "mcpp:test", device_id, std::move(output));
    }
    if (run_config_id.starts_with("mcpp:run:test:")) {
      const std::string rest = run_config_id.substr(std::string_view("mcpp:run:test:").size());
      co_return co_await RunTaskAsync(directory_uri, "mcpp:test:" + rest, device_id, std::move(output));
    }

    const std::filesystem::path root(*local_opt);
    const std::string norm_uri = huxerui::ide::NormalizeUri(directory_uri);
    const std::string variant = ActiveVariantFor(norm_uri);

    auto spec = MakeBaseProcessOptions(root);
    spec.arguments = {"run"};
    AppendProfileAndCommonFlags(spec.arguments, variant, false, true);
    if (run_config_id.starts_with("mcpp:run:bin:")) {
      const auto [member, bin_name] = SplitQualifiedId(run_config_id.substr(std::string_view("mcpp:run:bin:").size()));
      if (!member.empty()) {
        spec.arguments.push_back("-p");
        spec.arguments.push_back(member);
      }
      if (!bin_name.empty()) {
        spec.arguments.push_back(bin_name);
      }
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

  huxerui::Task<std::optional<sdk::DapLaunchSpec>> PrepareDebugAsync(
      std::string directory_uri,
      std::string run_config_id,
      std::optional<std::string>
  ) override {
    const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
    if (!local_opt || run_config_id == "mcpp:run:tests") {
      co_return std::nullopt;
    }

    const std::filesystem::path root(*local_opt);
    const std::string norm_uri = huxerui::ide::NormalizeUri(directory_uri);
    const std::string variant = ActiveVariantFor(norm_uri);

    auto spec = MakeBaseProcessOptions(root);
    if (run_config_id.starts_with("mcpp:run:test:")) {
      const auto [member, test_name] =
          SplitQualifiedId(run_config_id.substr(std::string_view("mcpp:run:test:").size()));
      spec.arguments = {"test"};
      AppendProfileAndCommonFlags(spec.arguments, variant, false, true);
      if (!member.empty()) {
        spec.arguments.push_back("-p");
        spec.arguments.push_back(member);
      }
      spec.arguments.push_back(test_name);
      spec.arguments.push_back("--print-launch");
    } else {
      spec.arguments = {"run"};
      AppendProfileAndCommonFlags(spec.arguments, variant, false, true);
      if (run_config_id.starts_with("mcpp:run:bin:")) {
        const auto [member, bin_name] =
            SplitQualifiedId(run_config_id.substr(std::string_view("mcpp:run:bin:").size()));
        if (!member.empty()) {
          spec.arguments.push_back("-p");
          spec.arguments.push_back(member);
        }
        if (!bin_name.empty()) {
          spec.arguments.push_back(bin_name);
        }
      }
      spec.arguments.push_back("--print-launch");
    }

    const auto res = co_await huxerui::process::Process::RunToCompletionAsync(
        std::move(spec), std::chrono::milliseconds{120000});
    if (!res.Succeeded() || res->exit.exit_code != 0) {
      co_return std::nullopt;
    }

    // Parse the `mcpp.launch` JSON envelope from stdout (either single JSON document or final NDJSON line).
    nlohmann::json envelope = nlohmann::json::parse(res->stdout_text, nullptr, false);
    if (!envelope.is_object() || envelope.value("kind", std::string{}) != "mcpp.launch") {
      std::istringstream iss(res->stdout_text);
      std::string line;
      while (std::getline(iss, line)) {
        const std::string trimmed = Trim(line);
        if (trimmed.empty() || trimmed.front() != '{') {
          continue;
        }
        const auto cand = nlohmann::json::parse(trimmed, nullptr, false);
        if (cand.is_object() && cand.value("kind", std::string{}) == "mcpp.launch") {
          envelope = cand;
        }
      }
    }
    if (!envelope.is_object() || !envelope.contains("data") || !envelope["data"].is_object()) {
      co_return std::nullopt;
    }

    const auto& data = envelope["data"];
    std::string program;
    nlohmann::json args = nlohmann::json::array();
    if (const auto argv_it = data.find("argv"); argv_it != data.end() && argv_it->is_array() && !argv_it->empty()) {
      if (argv_it->front().is_string()) {
        program = argv_it->front().get<std::string>();
      }
      for (std::size_t i = 1; i < argv_it->size(); ++i) {
        if ((*argv_it)[i].is_string()) {
          args.push_back((*argv_it)[i].get<std::string>());
        }
      }
    }
    if (program.empty()) {
      if (const auto prog_it = data.find("program"); prog_it != data.end() && prog_it->is_string()) {
        program = prog_it->get<std::string>();
      }
    }
    if (program.empty()) {
      co_return std::nullopt;
    }

    std::string cwd = root.string();
    if (const auto cwd_it = data.find("cwd");
        cwd_it != data.end() && cwd_it->is_string() && !cwd_it->get_ref<const std::string&>().empty()) {
      cwd = cwd_it->get<std::string>();
    }

    nlohmann::json launch_args = {
        {"program", program},
        {"cwd", cwd},
    };
    if (!args.empty()) {
      launch_args["args"] = std::move(args);
    }
    if (const auto env_it = data.find("env"); env_it != data.end() && !env_it->is_null()) {
      if (env_it->is_object() && !env_it->empty()) {
        launch_args["env"] = *env_it;
      } else if (env_it->is_array() && !env_it->empty()) {
        nlohmann::json env_obj = nlohmann::json::object();
        for (const auto& entry : *env_it) {
          if (entry.is_string()) {
            const std::string& kv = entry.get_ref<const std::string&>();
            if (const std::size_t eq = kv.find('='); eq != std::string::npos) {
              env_obj[kv.substr(0, eq)] = kv.substr(eq + 1);
            }
          }
        }
        if (!env_obj.empty()) {
          launch_args["env"] = std::move(env_obj);
        }
      }
    }

    co_return sdk::DapLaunchSpec{
        .adapter_id = "lldb-dap",
        .adapter_executable = {},
        .adapter_arguments = {},
        .remote_endpoint = std::nullopt,
        .launch_arguments_json = launch_args.dump(),
    };
  }

private:
  std::string ResolveMcppExecutable() const {
    return custom_mcpp_path_.empty() ? std::string("mcpp") : custom_mcpp_path_;
  }

  huxerui::process::ProcessOptions MakeBaseProcessOptions(const std::filesystem::path& root) const {
    huxerui::process::ProcessOptions opts;
    opts.executable = ResolveMcppExecutable();
    opts.working_directory = root.string();
    opts.environment["MCPP_CLIENT"] = "nib";
    return opts;
  }

  void AppendProfileAndCommonFlags(
      std::vector<std::string>& args,
      std::string_view variant,
      bool add_workspace_flag,
      bool include_extra
  ) const {
    if (add_workspace_flag) {
      args.push_back("--workspace");
    }
    if (!variant.empty()) {
      if (variant == "release") {
        args.push_back("--release");
      } else if (variant != "dev") {
        args.push_back("--profile");
        args.push_back(std::string(variant));
      }
    }
    if (!toolchain_override_.empty()) {
      args.push_back("--toolchain");
      args.push_back(toolchain_override_);
    }
    if (!features_override_.empty()) {
      args.push_back("--features");
      args.push_back(features_override_);
    }
    if (include_extra) {
      AppendExtraArgs(args);
    }
  }

  void AppendExtraArgs(std::vector<std::string>& args) const {
    for (const auto& a : extra_args_) {
      args.push_back(a);
    }
  }

  std::string ActiveVariantFor(const std::string& norm_uri) const {
    std::lock_guard lock(mutex_);
    if (const auto it = active_variants_.find(norm_uri); it != active_variants_.end()) {
      return it->second;
    }
    return "dev";
  }

  bool IsWorkspaceRoot(const std::string& norm_uri, const std::filesystem::path& root) const {
    {
      std::lock_guard lock(mutex_);
      if (const auto it = is_workspace_root_.find(norm_uri); it != is_workspace_root_.end()) {
        return it->second;
      }
    }
    const auto mf = ParseMcppManifest(root / "mcpp.toml");
    return mf && mf->has_workspace;
  }

  huxerui::Task<std::vector<DiscoveredTest>> DiscoverTestsOfflineAsync(
      const std::filesystem::path& root,
      bool is_workspace,
      const std::vector<WorkspacePackage>& pkgs
  ) const {
    auto spec = MakeBaseProcessOptions(root);
    spec.arguments = {"test", "--list", "--message-format", "json", "--offline"};
    if (is_workspace) {
      spec.arguments.push_back("--workspace");
    }

    const auto res = co_await huxerui::process::Process::RunToCompletionAsync(
        std::move(spec), std::chrono::milliseconds{4000});
    if (!res.Succeeded() || res->exit.exit_code != 0) {
      co_return FallbackScanTestsFromDisk(pkgs);
    }

    std::vector<DiscoveredTest> tests;
    std::istringstream iss(res->stdout_text);
    std::string line;
    while (std::getline(iss, line)) {
      const std::string trimmed = Trim(line);
      if (trimmed.empty() || trimmed.front() != '{') {
        continue;
      }
      const auto obj = nlohmann::json::parse(trimmed, nullptr, false);
      if (!obj.is_object()) {
        continue;
      }
      if (const auto test_it = obj.find("test"); test_it != obj.end() && test_it->is_string()) {
        DiscoveredTest dt;
        dt.name = test_it->get<std::string>();
        if (const auto mem_it = obj.find("member"); mem_it != obj.end() && mem_it->is_string()) {
          dt.member = mem_it->get<std::string>();
        }
        if (!dt.name.empty()) {
          tests.push_back(std::move(dt));
        }
      }
    }
    co_return tests;
  }

  sdk::ProjectSnapshot BuildSnapshot(
      const std::filesystem::path& root,
      const std::string& norm_uri,
      const McppManifest& root_manifest,
      const std::vector<WorkspacePackage>& pkgs,
      const std::vector<DiscoveredTest>& tests,
      const std::string& variant
  ) const {
    const std::string host_plat = HostDesktopPlatform();
    const std::string proj_name = root_manifest.DisplayName(root);

    sdk::ProjectSnapshot snap;
    snap.system_id = "mcpp";
    snap.root_uri = norm_uri;
    snap.name = proj_name;

    // Variants: standard mcpp profiles + any custom [profile.*] from root manifest.
    snap.variants = {
        sdk::BuildVariant{.id = "dev", .name = FormatProfileDisplayName("dev"), .target_platform = host_plat},
        sdk::BuildVariant{.id = "release", .name = FormatProfileDisplayName("release"), .target_platform = host_plat},
        sdk::BuildVariant{.id = "dist", .name = FormatProfileDisplayName("dist"), .target_platform = host_plat},
    };
    for (const auto& prof : root_manifest.custom_profiles) {
      snap.variants.push_back(sdk::BuildVariant{
          .id = prof,
          .name = FormatProfileDisplayName(prof),
          .target_platform = host_plat,
      });
    }
    snap.active_variant_id = variant;

    // Top-level build & configure tasks.
    snap.tasks.push_back(sdk::ProjectTask{
        .id = "mcpp:build",
        .name = root_manifest.has_workspace ? ("Build Workspace (" + proj_name + ")") : ("Build " + proj_name),
        .category = "build",
    });
    snap.tasks.push_back(sdk::ProjectTask{
        .id = "mcpp:configure",
        .name = "Generate compile_commands.json",
        .category = "build",
    });

    std::error_code ec;
    for (const auto& pkg : pkgs) {
      const std::string pkg_name = pkg.manifest.DisplayName(pkg.directory);
      std::vector<std::string> source_roots;
      for (const char* sub : {"src", "include", "modules"}) {
        if (std::filesystem::is_directory(pkg.directory / sub, ec)) {
          source_roots.push_back(huxerui::ide::LocalPathToUri((pkg.directory / sub).string()));
        }
      }
      snap.modules.push_back(sdk::ProjectModule{
          .id = pkg_name,
          .name = pkg_name,
          .root_uri = huxerui::ide::LocalPathToUri(pkg.directory.string()),
          .languages = {"cpp", "c"},
          .source_root_uris = std::move(source_roots),
      });

      const std::string pkg_build_task =
          pkg.member_flag.empty() ? std::string("mcpp:build") : ("mcpp:build:pkg:" + pkg.member_flag);
      if (!pkg.member_flag.empty()) {
        snap.tasks.push_back(sdk::ProjectTask{
            .id = pkg_build_task,
            .name = "Build " + pkg_name,
            .module_id = pkg_name,
            .category = "build",
        });
      }

      // Collect runnable binary/app targets.
      std::vector<std::string> runnable_bins;
      for (const auto& tgt : pkg.manifest.targets) {
        if (IsRunnableKind(tgt.kind) || (tgt.kind.empty() && !tgt.main_path.empty() && tgt.main_path != "false")) {
          runnable_bins.push_back(tgt.name);
        }
      }
      if (runnable_bins.empty() && !pkg.manifest.has_lib && HasDefaultMainSource(pkg.directory)) {
        runnable_bins.push_back(pkg_name);
      }

      const bool single_implicit_bin =
          runnable_bins.size() == 1 && pkg.manifest.targets.empty() && pkg.member_flag.empty();
      for (const auto& bin : runnable_bins) {
        const std::string run_id =
            single_implicit_bin ? std::string("mcpp:run:default")
                                : ("mcpp:run:bin:" + pkg.member_flag + "|" + bin);
        const std::string label =
            (!pkg.member_flag.empty() && bin != pkg.member_flag) ? (pkg.member_flag + " · " + bin) : bin;
        snap.run_configs.push_back(sdk::RunConfig{
            .id = run_id,
            .name = label,
            .module_id = pkg_name,
            .build_task_id = pkg_build_task,
            .kind = "app",
            .supports_debug = !host_plat.empty(),
        });
      }
    }

    if (!tests.empty()) {
      snap.tasks.push_back(sdk::ProjectTask{
          .id = "mcpp:test",
          .name = "Run All Tests (" + std::to_string(tests.size()) + ")",
          .category = "test",
      });
      snap.run_configs.push_back(sdk::RunConfig{
          .id = "mcpp:run:tests",
          .name = "All Tests (mcpp test)",
          .build_task_id = "mcpp:build",
          .kind = "test",
          .supports_debug = false,
      });

      constexpr std::size_t kMaxIndividualTestTasks = 64;
      constexpr std::size_t kMaxIndividualTestConfigs = 32;
      const std::size_t task_limit = std::min(tests.size(), kMaxIndividualTestTasks);
      for (std::size_t i = 0; i < task_limit; ++i) {
        const auto& t = tests[i];
        const std::string qual = t.member + "|" + t.name;
        const std::string label = t.member.empty() ? t.name : (t.member + " · " + t.name);
        snap.tasks.push_back(sdk::ProjectTask{
            .id = "mcpp:test:" + qual,
            .name = "Test " + label,
            .module_id = t.member,
            .category = "test",
        });
        if (i < kMaxIndividualTestConfigs) {
          snap.run_configs.push_back(sdk::RunConfig{
              .id = "mcpp:run:test:" + qual,
              .name = "Test: " + label,
              .module_id = t.member,
              .build_task_id = t.member.empty() ? "mcpp:build" : ("mcpp:build:pkg:" + t.member),
              .kind = "test",
              .supports_debug = !host_plat.empty(),
          });
        }
      }
    }

    if (!root_manifest.has_workspace) {
      snap.tasks.push_back(sdk::ProjectTask{
          .id = "mcpp:pack",
          .name = "Package " + proj_name,
          .category = "package",
      });
    }
    snap.tasks.push_back(sdk::ProjectTask{
        .id = "mcpp:clean",
        .name = "Clean Build",
        .category = "clean",
    });
    snap.tasks.push_back(sdk::ProjectTask{
        .id = "mcpp:clean:stale",
        .name = "Clean Stale Artifacts",
        .category = "clean",
    });

    if (const auto cdb_dir = FindCompileCommandsDir(root)) {
      snap.language_envs.push_back(sdk::LanguageWorkspaceEnv{
          .workspace_root_uri = norm_uri,
          .language_id = "cpp",
          .properties = {{"cpp.compile_commands_dir", cdb_dir->string()}},
      });
      snap.language_envs.push_back(sdk::LanguageWorkspaceEnv{
          .workspace_root_uri = norm_uri,
          .language_id = "c",
          .properties = {{"cpp.compile_commands_dir", cdb_dir->string()}},
      });
    }

    return snap;
  }

  std::string custom_mcpp_path_;
  std::string toolchain_override_;
  std::string features_override_;
  std::vector<std::string> extra_args_;
  mutable std::mutex mutex_;
  std::map<std::string, std::string> active_variants_;
  std::map<std::string, bool> is_workspace_root_;
  std::set<std::string> initial_probed_roots_;
};

class McpplsLspServerProvider final : public sdk::LspServerProvider {
public:
  explicit McpplsLspServerProvider(const pk::PluginContext& context)
      : custom_mcpp_path_(ReadSettingString(context.Settings(), "mcpp_path")) {}

  huxerui::Task<std::optional<sdk::LspLaunchSpec>> ResolveLaunchSpecAsync(
      sdk::LanguageWorkspaceEnv
  ) override {
    std::vector<std::string> args = {"serve"};
    if (!custom_mcpp_path_.empty()) {
      args.push_back("--mcpp");
      args.push_back(custom_mcpp_path_);
    }
    co_return sdk::LspLaunchSpec{
        .executable = {},
        .arguments = std::move(args),
        .initialization_options_json = {},
        .environment = {},
        .request_timeout_ms = 10000,
    };
  }

private:
  std::string custom_mcpp_path_;
};

std::optional<ActiveProjectContext> LoadActiveProjectContext(const std::string& root_dir) {
  if (root_dir.empty()) {
    return std::nullopt;
  }
  const std::filesystem::path root(root_dir);
  const auto manifest = ParseMcppManifest(root / "mcpp.toml");
  if (!manifest) {
    return std::nullopt;
  }
  return ActiveProjectContext{
      .root_dir = root.string(),
      .project_name = manifest->DisplayName(root),
      .dependencies = manifest->dependencies,
  };
}

} // namespace nib_mcpp

HPK_EXPORT_PLUGIN(
    nullptr,
    nullptr,
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::ProjectSystem, nib_mcpp::McppProjectSystem>(
        huxerui::ide::sdk::ProjectSystems
    ),
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::LspServerProvider, nib_mcpp::McpplsLspServerProvider>(
        huxerui::ide::sdk::LspServerProviders
    ),
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::ToolPanelProvider, nib_mcpp::McppToolPanelProvider>(
        huxerui::ide::sdk::ToolPanelProviders
    )
)
