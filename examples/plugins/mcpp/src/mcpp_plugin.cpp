#include <huxerui/ide/contracts.bindings.h>
#include <huxerui/ide/ui_contracts.bindings.h>
#include <nib/plugin_sdk.h>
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
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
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

huxerui::Task<std::int32_t> RunProcessStreamingAsync(huxerui::process::ProcessOptions opts,
    const std::stop_token& inv_stop, std::function<huxerui::Task<void>(std::string, bool)> on_chunk) {
  using namespace huxerui::process;

  opts.stdin_mode = StdioMode::Null;
  opts.stdout_mode = StdioMode::Pipe;
  opts.stderr_mode = StdioMode::Pipe;
  opts.create_process_group = true;
  opts.kill_on_destroy = true;

  auto spawned = co_await Process::SpawnAsync(std::move(opts));
  if (!spawned.Succeeded()) {
    if (on_chunk) {
      co_await on_chunk("error: " + spawned.Error().message + "\n", true);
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

    if (on_chunk) {
      for (auto& chunk : batch) {
        co_await on_chunk(std::move(chunk.text), chunk.is_stderr);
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

huxerui::Task<std::int32_t> EmitCommandAndRunAsync(huxerui::process::ProcessOptions opts,
    std::shared_ptr<sdk::OutputSink> output) {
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
  co_return co_await RunProcessStreamingAsync(std::move(opts), inv_stop,
      [output = std::move(output)](std::string text, bool is_stderr) -> huxerui::Task<void> {
        if (output) {
          co_await output->OnOutputAsync(std::move(text), is_stderr);
        }
      });
}

// `mcpp.toml` Manifest Parser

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
  std::string main_path;
};

std::string MakeMcppTestId(std::string_view member, std::string_view name) {
  if (member.empty()) {
    return std::string(name);
  }
  std::string out;
  out.reserve(member.size() + 1U + name.size());
  out.append(member);
  out.push_back('|');
  out.append(name);
  return out;
}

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
        std::filesystem::path rel = std::filesystem::relative(entry.path(), tests_dir, ec);
        std::string test_name = ec ? entry.path().stem().string() : rel.replace_extension().generic_string();
        if (test_name.empty()) {
          test_name = entry.path().stem().string();
        }
        tests.push_back(DiscoveredTest{
            .member = pkg.member_flag,
            .name = std::move(test_name),
            .main_path = entry.path().string(),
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
  std::filesystem::recursive_directory_iterator it(target_dir,
      std::filesystem::directory_options::skip_permission_denied, ec);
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

struct McppCliConfig final {
  std::string custom_mcpp_path;
  std::string toolchain_override;
  std::string features_override;
  std::vector<std::string> extra_args;

  static McppCliConfig FromContext(const pk::PluginContext& context) {
    return McppCliConfig{
        .custom_mcpp_path = ReadSettingString(context.Settings(), "mcpp_path"),
        .toolchain_override = ReadSettingString(context.Settings(), "toolchain"),
        .features_override = ReadSettingString(context.Settings(), "features"),
        .extra_args = SplitWhitespaceArgs(ReadSettingString(context.Settings(), "extra_args")),
    };
  }

  std::string Executable() const {
    return custom_mcpp_path.empty() ? std::string("mcpp") : custom_mcpp_path;
  }

  huxerui::process::ProcessOptions BaseProcessOptions(const std::filesystem::path& root) const {
    huxerui::process::ProcessOptions opts;
    opts.executable = Executable();
    opts.working_directory = root.string();
    opts.environment["MCPP_CLIENT"] = "nib";
    return opts;
  }

  void AppendExtraArgs(std::vector<std::string>& args) const {
    for (const auto& a : extra_args) {
      args.push_back(a);
    }
  }

  void AppendProfileAndCommonFlags(std::vector<std::string>& args, std::string_view variant, bool add_workspace_flag,
      bool include_extra) const {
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
    if (!toolchain_override.empty()) {
      args.push_back("--toolchain");
      args.push_back(toolchain_override);
    }
    if (!features_override.empty()) {
      args.push_back("--features");
      args.push_back(features_override);
    }
    if (include_extra) {
      AppendExtraArgs(args);
    }
  }
};

huxerui::Task<std::vector<DiscoveredTest>> DiscoverMcppTestsOfflineAsync(const McppCliConfig& cli,
    const std::filesystem::path& root, bool is_workspace, const std::vector<WorkspacePackage>& pkgs) {
  auto spec = cli.BaseProcessOptions(root);
  spec.arguments = {"test", "--list", "--message-format", "json", "--offline"};
  if (is_workspace) {
    spec.arguments.push_back("--workspace");
  }

  const auto res = co_await huxerui::process::Process::RunToCompletionAsync(std::move(spec),
      std::chrono::milliseconds{4000});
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
      if (const auto main_it = obj.find("main"); main_it != obj.end() && main_it->is_string()) {
        dt.main_path = main_it->get<std::string>();
      }
      if (!dt.name.empty()) {
        tests.push_back(std::move(dt));
      }
    }
  }
  co_return tests;
}

huxerui::Task<std::optional<sdk::LaunchPlan>> ResolveMcppLaunchPlanAsync(const McppCliConfig& cli,
    const std::filesystem::path& root, std::string_view variant, std::string_view member,
    std::string_view target_name, bool is_test) {
  auto spec = cli.BaseProcessOptions(root);
  spec.arguments = {is_test ? "test" : "run"};
  cli.AppendProfileAndCommonFlags(spec.arguments, variant, false, true);
  if (!member.empty()) {
    spec.arguments.push_back("-p");
    spec.arguments.push_back(std::string(member));
  }
  if (!target_name.empty()) {
    spec.arguments.push_back(std::string(target_name));
  }
  spec.arguments.push_back("--print-launch");

  const auto res = co_await huxerui::process::Process::RunToCompletionAsync(std::move(spec),
      std::chrono::milliseconds{120000});
  if (!res.Succeeded() || res->exit.exit_code != 0) {
    co_return std::nullopt;
  }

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
  sdk::LaunchPlan plan{
      .mode = sdk::LaunchMode::LocalExecutable,
      .cwd = root.string(),
      .debug_adapter_id = "lldb-dap",
  };
  if (const auto argv_it = data.find("argv"); argv_it != data.end() && argv_it->is_array() && !argv_it->empty()) {
    if (argv_it->front().is_string()) {
      plan.program = argv_it->front().get<std::string>();
    }
    for (std::size_t i = 1; i < argv_it->size(); ++i) {
      if ((*argv_it)[i].is_string()) {
        plan.args.push_back((*argv_it)[i].get<std::string>());
      }
    }
  }
  if (plan.program.empty()) {
    if (const auto prog_it = data.find("program"); prog_it != data.end() && prog_it->is_string()) {
      plan.program = prog_it->get<std::string>();
    }
  }
  if (plan.program.empty()) {
    co_return std::nullopt;
  }
  if (const auto cwd_it = data.find("cwd");
      cwd_it != data.end() && cwd_it->is_string() && !cwd_it->get_ref<const std::string&>().empty()) {
    plan.cwd = cwd_it->get<std::string>();
  }
  if (const auto env_it = data.find("env"); env_it != data.end() && !env_it->is_null()) {
    if (env_it->is_object()) {
      for (const auto& [k, v] : env_it->items()) {
        if (v.is_string()) {
          plan.env[k] = v.get<std::string>();
        }
      }
    } else if (env_it->is_array()) {
      for (const auto& entry : *env_it) {
        if (entry.is_string()) {
          const std::string& kv = entry.get_ref<const std::string&>();
          if (const std::size_t eq = kv.find('='); eq != std::string::npos) {
            plan.env[kv.substr(0, eq)] = kv.substr(eq + 1);
          }
        }
      }
    }
  }
  co_return plan;
}

std::string FormatDurationMs(double ms) {
  char buf[32];
  if (ms >= 1000.0) {
    std::snprintf(buf, sizeof(buf), "%.2fs", ms / 1000.0);
  } else if (ms >= 10.0) {
    std::snprintf(buf, sizeof(buf), "%.0f ms", ms);
  } else {
    std::snprintf(buf, sizeof(buf), "%.2f ms", ms);
  }
  return std::string(buf);
}

std::optional<sdk::Location> MakeSourceLocation(const std::filesystem::path& root, std::string_view file_str,
    std::int64_t one_based_line, std::int64_t one_based_col = 1) {
  const std::string trimmed = Trim(file_str);
  if (trimmed.empty()) {
    return std::nullopt;
  }
  std::filesystem::path p(trimmed);
  if (p.is_relative()) {
    p = (root / p).lexically_normal();
  }
  const std::uint32_t line0 = one_based_line > 0 ? static_cast<std::uint32_t>(one_based_line - 1) : 0U;
  const std::uint32_t col0 = one_based_col > 0 ? static_cast<std::uint32_t>(one_based_col - 1) : 0U;
  return sdk::Location{
      .uri = huxerui::ide::LocalPathToUri(p.string()),
      .range = sdk::TextRange{{line0, col0}, {line0, col0}},
  };
}

/// Extracts the first compiler error location (`file(line): error` or `file:line:col: error`) from build output.
std::optional<sdk::Location> ParseCompilerFailureLocation(std::string_view text, const std::filesystem::path& root) {
  std::istringstream iss{std::string(text)};
  std::string line;
  while (std::getline(iss, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    const std::string_view sv(line);
    // MSVC: path/file.cpp(12): error C2065: ... or path/file.cpp(12,5): error ...
    if (const std::size_t err_pos = sv.find("): error"); err_pos != std::string_view::npos) {
      const std::size_t open_paren = sv.rfind('(', err_pos);
      if (open_paren != std::string_view::npos && open_paren > 0U) {
        const std::string_view file_part = sv.substr(0, open_paren);
        const std::string_view num_part = sv.substr(open_paren + 1U, err_pos - open_paren - 1U);
        const std::size_t comma = num_part.find(',');
        try {
          const std::int64_t ln = std::stoll(std::string(num_part.substr(0, comma)));
          const std::int64_t col =
              (comma != std::string_view::npos) ? std::stoll(std::string(num_part.substr(comma + 1U))) : 1;
          if (ln > 0) {
            return MakeSourceLocation(root, file_part, ln, col);
          }
        } catch (...) {
        }
      }
    }
    // Clang / GCC: path/file.cpp:12:5: error: ...
    if (const std::size_t err_pos = sv.find(": error:"); err_pos != std::string_view::npos) {
      const std::size_t colon2 = sv.rfind(':', err_pos - 1U);
      if (colon2 != std::string_view::npos && colon2 > 0U) {
        const std::size_t colon1 = sv.rfind(':', colon2 - 1U);
        try {
          if (colon1 != std::string_view::npos && colon1 > 0U) {
            const std::int64_t ln = std::stoll(std::string(sv.substr(colon1 + 1U, colon2 - colon1 - 1U)));
            const std::int64_t col = std::stoll(std::string(sv.substr(colon2 + 1U, err_pos - colon2 - 1U)));
            if (ln > 0) {
              return MakeSourceLocation(root, sv.substr(0, colon1), ln, col);
            }
          } else {
            const std::int64_t ln = std::stoll(std::string(sv.substr(colon2 + 1U, err_pos - colon2 - 1U)));
            if (ln > 0) {
              return MakeSourceLocation(root, sv.substr(0, colon2), ln, 1);
            }
          }
        } catch (...) {
        }
      }
    }
  }
  return std::nullopt;
}

std::string FormatCaseFailureSummary(std::string_view case_id, const nlohmann::json& failure) {
  std::string detail;
  const std::string expected = failure.value("expected", std::string{});
  const std::string actual = failure.value("actual", std::string{});
  const std::string msg = failure.value("message", std::string{});
  if (!expected.empty() || !actual.empty()) {
    detail = "expected " + expected + ", actual " + actual;
  } else if (!msg.empty()) {
    detail = msg;
  }
  if (case_id.empty()) {
    return detail;
  }
  return detail.empty() ? std::string(case_id) : (std::string(case_id) + ": " + detail);
}

sdk::TestStatus MapMcppTestStatus(std::string_view status, bool timed_out) {
  if (timed_out) {
    return sdk::TestStatus::Errored;
  }
  if (status == "pass" || status == "passed") {
    return sdk::TestStatus::Passed;
  }
  if (status == "skip" || status == "skipped" || status == "not_run") {
    return sdk::TestStatus::Skipped;
  }
  if (status == "compile_fail" || status == "build_fail" || status == "timeout" || status == "error" ||
      status == "errored") {
    return sdk::TestStatus::Errored;
  }
  return sdk::TestStatus::Failed;
}

} // namespace

// mcpp ProjectSystem

class McppProjectSystem final : public sdk::ProjectSystem {
public:
  explicit McppProjectSystem(const pk::PluginContext& context)
      : cli_(McppCliConfig::FromContext(context)) {}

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

  huxerui::Task<sdk::ProjectSnapshot> SyncAsync(std::string directory_uri,
      std::optional<std::string> requested_variant_id, std::shared_ptr<sdk::OutputSink> output) override {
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
    McppSharedState::Instance().SetActiveVariant(norm_uri, variant);

    // Only invoke `mcpp build --configure-only` on explicit user Sync (never mutate target/
    // or trigger network downloads on passive initial folder open).
    if (is_explicit_sync && output) {
      auto cfg_spec = cli_.BaseProcessOptions(root);
      cfg_spec.arguments = {"build", "--configure-only"};
      cli_.AppendProfileAndCommonFlags(cfg_spec.arguments, variant, root_manifest->has_workspace, true);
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
    const auto tests = co_await DiscoverMcppTestsOfflineAsync(cli_, root, root_manifest->has_workspace, pkgs);
    co_return BuildSnapshot(root, norm_uri, *root_manifest, pkgs, tests, variant);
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
    const bool is_ws = IsWorkspaceRoot(norm_uri, root);

    auto spec = cli_.BaseProcessOptions(root);
    if (task_id == "mcpp:clean") {
      spec.arguments = {"clean"};
    } else if (task_id == "mcpp:clean:stale") {
      spec.arguments = {"clean", "--stale"};
    } else if (task_id == "mcpp:configure") {
      spec.arguments = {"build", "--configure-only"};
      cli_.AppendProfileAndCommonFlags(spec.arguments, variant, is_ws, true);
    } else if (task_id == "mcpp:pack") {
      spec.arguments = {"pack"};
      cli_.AppendExtraArgs(spec.arguments);
    } else if (task_id == "mcpp:test") {
      spec.arguments = {"test"};
      cli_.AppendProfileAndCommonFlags(spec.arguments, variant, is_ws, true);
    } else if (task_id.starts_with("mcpp:test:")) {
      const auto [member, test_name] = SplitQualifiedId(task_id.substr(std::string_view("mcpp:test:").size()));
      spec.arguments = {"test"};
      cli_.AppendProfileAndCommonFlags(spec.arguments, variant, false, true);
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
      cli_.AppendProfileAndCommonFlags(spec.arguments, variant, false, true);
      spec.arguments.push_back("-p");
      spec.arguments.push_back(member);
    } else {
      // Default: mcpp:build
      spec.arguments = {"build"};
      cli_.AppendProfileAndCommonFlags(spec.arguments, variant, is_ws, true);
    }

    co_return co_await EmitCommandAndRunAsync(std::move(spec), std::move(output));
  }

  huxerui::Task<std::optional<sdk::LaunchPlan>> ResolveLaunchAsync(std::string directory_uri, std::string target_id,
      std::optional<std::string>) override {
    const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return std::nullopt;
    }
    if (target_id == "mcpp:run:tests") {
      co_return sdk::LaunchPlan{.mode = sdk::LaunchMode::CustomRunner};
    }

    const std::filesystem::path root(*local_opt);
    const std::string norm_uri = huxerui::ide::NormalizeUri(directory_uri);
    const std::string variant = ActiveVariantFor(norm_uri);

    if (target_id.starts_with("mcpp:run:test:")) {
      const auto [member, test_name] =
          SplitQualifiedId(target_id.substr(std::string_view("mcpp:run:test:").size()));
      co_return co_await ResolveMcppLaunchPlanAsync(cli_, root, variant, member, test_name, true);
    }
    std::string member;
    std::string bin_name;
    if (target_id.starts_with("mcpp:run:bin:")) {
      std::tie(member, bin_name) = SplitQualifiedId(target_id.substr(std::string_view("mcpp:run:bin:").size()));
    }
    co_return co_await ResolveMcppLaunchPlanAsync(cli_, root, variant, member, bin_name, false);
  }

  huxerui::Task<std::int32_t> RunTargetAsync(std::string directory_uri, std::string target_id,
      std::optional<std::string> device_id, sdk::RunTargetOptions options,
      std::shared_ptr<sdk::OutputSink> output) override {
    if (target_id == "mcpp:run:tests") {
      if (options.args.empty() && options.cwd.empty() && options.env.empty()) {
        co_return co_await RunTaskAsync(std::move(directory_uri), "mcpp:test", std::move(device_id), std::move(output));
      }
      const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
      if (!local_opt) {
        co_return 1;
      }
      const std::filesystem::path root(*local_opt);
      const std::string norm_uri = huxerui::ide::NormalizeUri(directory_uri);
      auto spec = cli_.BaseProcessOptions(root);
      if (!options.cwd.empty()) {
        spec.working_directory = options.cwd;
      }
      for (const auto& [k, v] : options.env) {
        spec.environment[k] = v;
      }
      spec.arguments = {"test"};
      cli_.AppendProfileAndCommonFlags(spec.arguments, ActiveVariantFor(norm_uri), IsWorkspaceRoot(norm_uri, root),
                                       true);
      for (const auto& a : options.args) {
        spec.arguments.push_back(a);
      }
      co_return co_await EmitCommandAndRunAsync(std::move(spec), std::move(output));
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

  sdk::ProjectSnapshot BuildSnapshot(const std::filesystem::path& root, const std::string& norm_uri,
      const McppManifest& root_manifest, const std::vector<WorkspacePackage>& pkgs,
      const std::vector<DiscoveredTest>& tests, const std::string& variant) const {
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
        snap.run_targets.push_back(sdk::RunTarget{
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
      snap.run_targets.push_back(sdk::RunTarget{
          .id = "mcpp:run:tests",
          .name = "All Tests (mcpp test)",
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
          snap.run_targets.push_back(sdk::RunTarget{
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

  McppCliConfig cli_;
  mutable std::mutex mutex_;
  std::map<std::string, std::string> active_variants_;
  std::map<std::string, bool> is_workspace_root_;
  std::set<std::string> initial_probed_roots_;
};

// mcpp TestProvider (`mcpp test --list --message-format json` + streaming NDJSON + `--print-launch` DAP debug)

class McppTestProvider final : public sdk::TestProvider {
public:
  explicit McppTestProvider(const pk::PluginContext& context) : cli_(McppCliConfig::FromContext(context)) {}

  huxerui::Task<std::vector<sdk::TestItem>> DiscoverTestsAsync(std::string directory_uri) override {
    const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
    if (!local_opt) {
      co_return std::vector<sdk::TestItem>{};
    }
    const std::filesystem::path root(*local_opt);
    const std::filesystem::path manifest_path = root / "mcpp.toml";
    const auto root_manifest = ParseMcppManifest(manifest_path);
    if (!root_manifest) {
      co_return std::vector<sdk::TestItem>{};
    }

    const auto pkgs = DiscoverWorkspacePackages(root, *root_manifest);
    const auto tests = co_await DiscoverMcppTestsOfflineAsync(cli_, root, root_manifest->has_workspace, pkgs);
    if (tests.empty()) {
      co_return std::vector<sdk::TestItem>{};
    }

    const std::string proj_name = root_manifest->DisplayName(root);
    const std::string root_suite_id = "suite:mcpp";
    const bool debuggable = !HostDesktopPlatform().empty();

    std::vector<sdk::TestItem> items;
    items.reserve(tests.size() + 4U);
    items.push_back(sdk::TestItem{
        .id = root_suite_id,
        .parent_id = {},
        .label = proj_name.empty() ? "mcpp" : ("mcpp (" + proj_name + ")"),
        .kind = sdk::TestNodeKind::Suite,
        .source_uri = huxerui::ide::LocalPathToUri(manifest_path.string()),
        .source_line = 0,
        .can_debug = false,
    });

    std::set<std::string> emitted_members;
    std::vector<DiscoveredTest> cached_tests;
    cached_tests.reserve(tests.size());

    for (const auto& dt : tests) {
      std::string parent_id = root_suite_id;
      if (!dt.member.empty()) {
        const std::string member_suite_id = "suite:member:" + dt.member;
        if (emitted_members.insert(member_suite_id).second) {
          items.push_back(sdk::TestItem{
              .id = member_suite_id,
              .parent_id = root_suite_id,
              .label = dt.member,
              .kind = sdk::TestNodeKind::Suite,
              .can_debug = false,
          });
        }
        parent_id = member_suite_id;
      }

      std::string src_uri;
      if (!dt.main_path.empty()) {
        std::filesystem::path mp(dt.main_path);
        if (mp.is_relative()) {
          mp = (root / mp).lexically_normal();
        }
        src_uri = huxerui::ide::LocalPathToUri(mp.string());
      }

      items.push_back(sdk::TestItem{
          .id = MakeMcppTestId(dt.member, dt.name),
          .parent_id = std::move(parent_id),
          .label = dt.name,
          .kind = sdk::TestNodeKind::Case,
          .source_uri = std::move(src_uri),
          .source_line = 0,
          .can_debug = debuggable,
      });
      cached_tests.push_back(dt);
    }

    const std::string norm_ws = huxerui::ide::NormalizeUri(directory_uri);
    {
      std::lock_guard lock(mutex_);
      cache_by_workspace_[norm_ws] = WorkspaceCache{
          .is_workspace = root_manifest->has_workspace,
          .tests = std::move(cached_tests),
      };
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
    const auto root_manifest = ParseMcppManifest(root / "mcpp.toml");
    if (!root_manifest) {
      co_return 1;
    }

    const std::string norm_ws = huxerui::ide::NormalizeUri(directory_uri);
    WorkspaceCache cache;
    {
      std::lock_guard lock(mutex_);
      if (const auto it = cache_by_workspace_.find(norm_ws); it != cache_by_workspace_.end()) {
        cache = it->second;
      }
    }
    if (cache.tests.empty()) {
      (void)co_await DiscoverTestsAsync(directory_uri);
      std::lock_guard lock(mutex_);
      if (const auto it = cache_by_workspace_.find(norm_ws); it != cache_by_workspace_.end()) {
        cache = it->second;
      }
    }

    if (test_ids.empty()) {
      for (const auto& dt : cache.tests) {
        test_ids.push_back(MakeMcppTestId(dt.member, dt.name));
      }
    }
    if (test_ids.empty()) {
      co_return 0;
    }

    // Build optimal invocation plan: single `mcpp test` for Run All or full member suite,
    // or targeted `mcpp test [-p <member>] <name>` for individual test selections.
    struct InvocationPlan {
      bool use_workspace = false;
      std::string member;
      std::string pattern;
      std::vector<std::string> expected_ids;
    };

    const std::set<std::string> requested_set(test_ids.begin(), test_ids.end());
    std::set<std::string> all_discovered_set;
    std::map<std::string, std::set<std::string>> discovered_by_member;
    for (const auto& dt : cache.tests) {
      const std::string tid = MakeMcppTestId(dt.member, dt.name);
      all_discovered_set.insert(tid);
      discovered_by_member[dt.member].insert(tid);
    }

    std::vector<InvocationPlan> plans;
    if (!all_discovered_set.empty() && requested_set == all_discovered_set) {
      plans.push_back(InvocationPlan{
          .use_workspace = root_manifest->has_workspace,
          .member = {},
          .pattern = {},
          .expected_ids = test_ids,
      });
    } else {
      std::vector<std::string> member_order;
      std::map<std::string, std::vector<std::string>> ids_by_member;
      for (const auto& tid : test_ids) {
        const auto [member, _name] = SplitQualifiedId(tid);
        if (ids_by_member.find(member) == ids_by_member.end()) {
          member_order.push_back(member);
        }
        ids_by_member[member].push_back(tid);
      }

      for (const auto& member : member_order) {
        const auto& mem_ids = ids_by_member[member];
        const std::set<std::string> mem_req_set(mem_ids.begin(), mem_ids.end());
        const auto disc_it = discovered_by_member.find(member);
        if (disc_it != discovered_by_member.end() && !disc_it->second.empty() && mem_req_set == disc_it->second &&
            mem_ids.size() > 1U) {
          plans.push_back(InvocationPlan{
              .use_workspace = false,
              .member = member,
              .pattern = {},
              .expected_ids = mem_ids,
          });
        } else {
          for (const auto& tid : mem_ids) {
            const auto [m, name] = SplitQualifiedId(tid);
            plans.push_back(InvocationPlan{
                .use_workspace = false,
                .member = m,
                .pattern = name,
                .expected_ids = {tid},
            });
          }
        }
      }
    }

    const auto inv_stop = co_await pk::GetInvocationStopToken();
    const std::string variant = McppSharedState::Instance().GetActiveVariant(norm_ws);
    std::int32_t aggregate_exit = 0;

    for (const auto& plan : plans) {
      if (inv_stop.stop_requested()) {
        aggregate_exit = 130;
        for (const auto& tid : plan.expected_ids) {
          if (sink) {
            co_await sink->OnTestUpdateAsync(sdk::TestRunUpdate{
                .test_id = tid,
                .status = sdk::TestStatus::Skipped,
                .message = "Cancelled",
            });
          }
        }
        continue;
      }

      const std::int32_t rc = co_await ExecuteMcppTestInvocationAsync(
          root, variant, plan.use_workspace, plan.member, plan.pattern, plan.expected_ids, sink, inv_stop);
      if (rc != 0 && aggregate_exit == 0) {
        aggregate_exit = rc;
      }
    }

    co_return aggregate_exit;
  }

  huxerui::Task<std::optional<sdk::LaunchPlan>> ResolveDebugLaunchAsync(std::string directory_uri,
      std::string test_id) override {
    const auto local_opt = huxerui::ide::UriToLocalPath(directory_uri);
    if (!local_opt || test_id.empty()) {
      co_return std::nullopt;
    }
    const std::filesystem::path root(*local_opt);
    const std::string norm_ws = huxerui::ide::NormalizeUri(directory_uri);
    const std::string variant = McppSharedState::Instance().GetActiveVariant(norm_ws);
    const auto [member, test_name] = SplitQualifiedId(test_id);
    co_return co_await ResolveMcppLaunchPlanAsync(cli_, root, variant, member, test_name, true);
  }

private:
  struct WorkspaceCache {
    bool is_workspace = false;
    std::vector<DiscoveredTest> tests;
  };

  struct LiveTestTracking {
    bool started = false;
    std::size_t streamed_cases = 0;
    std::string first_failure_msg;
    std::optional<sdk::Location> first_failure_loc;
  };

  huxerui::Task<std::int32_t> ExecuteMcppTestInvocationAsync(const std::filesystem::path& root,
      std::string_view variant, bool use_workspace, std::string_view requested_member, std::string_view pattern,
      const std::vector<std::string>& expected_ids, const std::shared_ptr<sdk::TestResultSink>& sink,
      const std::stop_token& inv_stop) const {
    auto opts = cli_.BaseProcessOptions(root);
    opts.arguments = {"test", "--message-format", "json"};
    cli_.AppendProfileAndCommonFlags(opts.arguments, variant, use_workspace, true);
    if (!requested_member.empty()) {
      opts.arguments.push_back("-p");
      opts.arguments.push_back(std::string(requested_member));
    }
    if (!pattern.empty()) {
      opts.arguments.push_back(std::string(pattern));
    }

    const std::set<std::string> expected_set(expected_ids.begin(), expected_ids.end());
    const bool single_target = (expected_ids.size() == 1U);
    if (single_target && sink) {
      co_await sink->OnTestUpdateAsync(sdk::TestRunUpdate{
          .test_id = expected_ids.front(),
          .status = sdk::TestStatus::Running,
      });
    }

    auto resolve_test_id = [&](std::string_view rec_member, std::string_view rec_test) -> std::string {
      std::string tid = MakeMcppTestId(rec_member, rec_test);
      if (expected_set.contains(tid)) {
        return tid;
      }
      if (rec_member.empty() && !requested_member.empty()) {
        std::string qualified = MakeMcppTestId(requested_member, rec_test);
        if (expected_set.contains(qualified)) {
          return qualified;
        }
      }
      if (single_target) {
        return expected_ids.front();
      }
      return tid;
    };

    std::string stdout_line_buf;
    std::string invocation_stderr;
    std::map<std::string, LiveTestTracking> tracking;
    std::set<std::string> completed_ids;
    std::int32_t observed_failure_exit = 0;

    auto process_json_line = [&](std::string_view raw_line) -> huxerui::Task<void> {
      const std::string trimmed = Trim(raw_line);
      if (trimmed.empty() || trimmed.front() != '{') {
        co_return;
      }
      const auto obj = nlohmann::json::parse(trimmed, nullptr, false);
      if (!obj.is_object()) {
        co_return;
      }

      // 1. Live per-case streaming event: {"case": {"member":..., "test":..., "id":..., "event":"begin"|"end", ...}}
      if (const auto case_it = obj.find("case"); case_it != obj.end() && case_it->is_object()) {
        const auto& c = *case_it;
        const std::string rec_member = c.value("member", std::string{});
        const std::string rec_test = c.value("test", std::string{});
        if (rec_test.empty()) {
          co_return;
        }
        const std::string tid = resolve_test_id(rec_member, rec_test);
        auto& tr = tracking[tid];
        const std::string event = c.value("event", std::string{});
        if (event == "begin") {
          if (!tr.started) {
            tr.started = true;
            if (sink) {
              co_await sink->OnTestUpdateAsync(sdk::TestRunUpdate{
                  .test_id = tid,
                  .status = sdk::TestStatus::Running,
              });
            }
          }
          co_return;
        }
        if (event == "end") {
          tr.started = true;
          ++tr.streamed_cases;
          const std::string cid = c.value("id", std::string{});
          const std::string cst = c.value("status", std::string{});
          const double dur_ms = c.value("duration_ms", 0.0);
          std::string tag = "PASS";
          if (cst == "skip" || cst == "skipped") {
            tag = "SKIP";
          } else if (cst != "pass" && cst != "passed") {
            tag = "FAIL";
          }
          std::string line_out = "  [" + tag + "] " + cid + " (" + FormatDurationMs(dur_ms) + ")";
          if (const auto f_it = c.find("failures"); f_it != c.end() && f_it->is_array() && !f_it->empty()) {
            const auto& first_f = f_it->front();
            if (first_f.is_object()) {
              const std::string f_summary = FormatCaseFailureSummary(cid, first_f);
              const std::string f_file = first_f.value("file", std::string{});
              const std::int64_t f_line = first_f.value("line", std::int64_t{0});
              if (tr.first_failure_msg.empty() && !f_summary.empty()) {
                tr.first_failure_msg = f_summary;
              }
              if (!tr.first_failure_loc.has_value() && !f_file.empty()) {
                tr.first_failure_loc = MakeSourceLocation(root, f_file, f_line);
              }
              if (!f_summary.empty()) {
                line_out += " — " + f_summary;
              }
            }
          }
          line_out.push_back('\n');
          if (sink) {
            co_await sink->OnTestUpdateAsync(sdk::TestRunUpdate{
                .test_id = tid,
                .status = sdk::TestStatus::Running,
                .output_chunk = std::move(line_out),
            });
          }
        }
        co_return;
      }

      // 2. Final per-test result record: {"member":..., "test":..., "status":..., "duration_ms":..., ...}
      if (obj.contains("test") && obj["test"].is_string() && obj.contains("status") && obj["status"].is_string()) {
        const std::string rec_member = obj.value("member", std::string{});
        const std::string rec_test = obj["test"].get<std::string>();
        const std::string status_str = obj["status"].get<std::string>();
        if (rec_test.empty() || status_str == "built") {
          co_return;
        }
        const std::string tid = resolve_test_id(rec_member, rec_test);
        auto& tr = tracking[tid];

        const bool timed_out = obj.value("timed_out", false);
        const sdk::TestStatus final_status = MapMcppTestStatus(status_str, timed_out);
        const std::int64_t dur_ms = std::max<std::int64_t>(0, obj.value("duration_ms", std::int64_t{0}));
        const std::int32_t exit_code = obj.value("exit_code", 0);
        const std::string compile_out = obj.value("compile_output", std::string{});
        const std::string run_out = obj.value("run_output", std::string{});
        const std::string reason = obj.value("reason", std::string{});

        std::string failure_msg = tr.first_failure_msg;
        std::optional<sdk::Location> failure_loc = tr.first_failure_loc;

        if ((!failure_loc.has_value() || failure_msg.empty()) && obj.contains("cases") && obj["cases"].is_array()) {
          for (const auto& c : obj["cases"]) {
            if (!c.is_object()) {
              continue;
            }
            const auto f_it = c.find("failures");
            if (f_it == c.end() || !f_it->is_array() || f_it->empty()) {
              continue;
            }
            const auto& first_f = f_it->front();
            if (!first_f.is_object()) {
              continue;
            }
            if (failure_msg.empty()) {
              failure_msg = FormatCaseFailureSummary(c.value("id", std::string{}), first_f);
            }
            if (!failure_loc.has_value()) {
              const std::string f_file = first_f.value("file", std::string{});
              const std::int64_t f_line = first_f.value("line", std::int64_t{0});
              if (!f_file.empty()) {
                failure_loc = MakeSourceLocation(root, f_file, f_line);
              }
            }
            break;
          }
        }

        if (!failure_loc.has_value() && !compile_out.empty()) {
          failure_loc = ParseCompilerFailureLocation(compile_out, root);
        }

        if (final_status == sdk::TestStatus::Failed || final_status == sdk::TestStatus::Errored) {
          if (observed_failure_exit == 0) {
            observed_failure_exit = exit_code != 0 ? exit_code : 1;
          }
          if (failure_msg.empty()) {
            if (timed_out) {
              failure_msg = "Test timed out";
            } else if (!reason.empty()) {
              failure_msg = reason;
            } else if (status_str == "compile_fail" || status_str == "build_fail") {
              failure_msg = "Compilation failed";
            } else if (exit_code != 0) {
              failure_msg = "Exited with code " + std::to_string(exit_code);
            } else {
              failure_msg = "Test failed";
            }
          }
        } else if (final_status == sdk::TestStatus::Skipped && failure_msg.empty() && !reason.empty()) {
          failure_msg = reason;
        }

        std::string chunk;
        if (!compile_out.empty()) {
          chunk += compile_out;
          if (chunk.back() != '\n') {
            chunk.push_back('\n');
          }
        }
        // Avoid duplicating per-case passing output already streamed above; always show full run_output
        // for failures or non-protocol test binaries (e.g. gtest / plain main).
        if (!run_out.empty() && (tr.streamed_cases == 0U || final_status != sdk::TestStatus::Passed)) {
          if (!chunk.empty()) {
            chunk.push_back('\n');
          }
          chunk += run_out;
          if (chunk.back() != '\n') {
            chunk.push_back('\n');
          }
        }

        completed_ids.insert(tid);
        if (sink) {
          co_await sink->OnTestUpdateAsync(sdk::TestRunUpdate{
              .test_id = tid,
              .status = final_status,
              .duration_ms = dur_ms,
              .message = std::move(failure_msg),
              .output_chunk = std::move(chunk),
              .failure_location = std::move(failure_loc),
          });
        }
      }
    };

    const std::int32_t proc_exit = co_await RunProcessStreamingAsync(std::move(opts), inv_stop,
        [&](std::string text, bool is_stderr) -> huxerui::Task<void> {
          if (is_stderr) {
            if (invocation_stderr.size() < 64U * 1024U) {
              invocation_stderr.append(text);
            }
            if (single_target && sink && !text.empty()) {
              co_await sink->OnTestUpdateAsync(sdk::TestRunUpdate{
                  .test_id = expected_ids.front(),
                  .status = sdk::TestStatus::Running,
                  .output_chunk = std::move(text),
              });
            }
          } else {
            stdout_line_buf.append(text);
            std::size_t nl = std::string::npos;
            while ((nl = stdout_line_buf.find('\n')) != std::string::npos) {
              std::string line = stdout_line_buf.substr(0, nl);
              stdout_line_buf.erase(0, nl + 1U);
              if (!line.empty() && line.back() == '\r') {
                line.pop_back();
              }
              co_await process_json_line(line);
            }
          }
        });

    if (!stdout_line_buf.empty()) {
      co_await process_json_line(stdout_line_buf);
      stdout_line_buf.clear();
    }

    // Ensure every expected test transitions out of Queued/Running even on early build/CLI failure or cancel.
    const auto stderr_loc = ParseCompilerFailureLocation(invocation_stderr, root);
    for (const auto& tid : expected_ids) {
      if (completed_ids.contains(tid)) {
        continue;
      }
      if (sink) {
        if (inv_stop.stop_requested()) {
          co_await sink->OnTestUpdateAsync(sdk::TestRunUpdate{
              .test_id = tid,
              .status = sdk::TestStatus::Skipped,
              .message = "Cancelled",
          });
        } else {
          co_await sink->OnTestUpdateAsync(sdk::TestRunUpdate{
              .test_id = tid,
              .status = proc_exit == 0 ? sdk::TestStatus::Skipped : sdk::TestStatus::Errored,
              .message = proc_exit == 0 ? "Test did not report a result"
                                        : ("mcpp test exited with code " + std::to_string(proc_exit)),
              .output_chunk = single_target ? std::string{} : invocation_stderr,
              .failure_location = stderr_loc,
          });
        }
      }
    }

    if (inv_stop.stop_requested()) {
      co_return 130;
    }
    co_return proc_exit != 0 ? proc_exit : observed_failure_exit;
  }

  McppCliConfig cli_;
  mutable std::mutex mutex_;
  std::map<std::string, WorkspaceCache> cache_by_workspace_;
};

// mcpp ProjectTemplateProvider (`mcpp new <name> --template bin|lib`)

class McppProjectTemplateProvider final : public sdk::ProjectTemplateProvider {
public:
  explicit McppProjectTemplateProvider(const pk::PluginContext& context)
      : cli_(McppCliConfig::FromContext(context)) {}

  huxerui::Task<std::vector<sdk::ProjectTemplateDescriptor>> ListTemplatesAsync(std::string locale_tag) override {
    const bool zh = IsZhLocale(locale_tag);
    sdk::ProjectTemplateOption vcs_opt{
        .id = "init_git",
        .label = zh ? "初始化 Git 仓库" : "Initialize Git Repository",
        .description = zh ? "创建时初始化本地 Git 仓库（mcpp new --vcs git）"
                          : "Initialize a local Git repository (mcpp new --vcs git)",
        .kind = sdk::ProjectTemplateOptionKind::Bool,
        .default_value = "true",
        .advanced = true,
    };

    co_return std::vector<sdk::ProjectTemplateDescriptor>{
        sdk::ProjectTemplateDescriptor{
            .id = "mcpp.bin",
            .name = zh ? "mcpp 可执行程序" : "mcpp Application",
            .category = "mcpp",
            .description = zh ? "基于 C++23 模块的 mcpp 可执行程序工程，内置入口源文件与测试骨架"
                              : "C++23 modules executable project managed by mcpp with entry source and test scaffold.",
            .icon_id = "blocks",
            .tags = {"C++23", "Modules"},
            .priority = 90,
            .default_project_name = "hello_mcpp",
            .options = {vcs_opt},
        },
        sdk::ProjectTemplateDescriptor{
            .id = "mcpp.lib",
            .name = zh ? "mcpp 模块库" : "mcpp Library",
            .category = "mcpp",
            .description = zh ? "基于 C++23 模块的 mcpp 共享/静态库工程，便于发布与依赖复用"
                              : "Reusable C++23 modules library package managed by mcpp.",
            .icon_id = "blocks",
            .tags = {"C++23", "Library"},
            .priority = 86,
            .default_project_name = "mathlib",
            .options = {vcs_opt},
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

    const std::filesystem::path parent_dir(*parent_opt);
    std::error_code ec;
    std::filesystem::create_directories(parent_dir, ec);
    if (ec) {
      co_return sdk::CreateProjectResult{
          .succeeded = false,
          .error_message = "Failed to prepare parent directory: " + ec.message(),
      };
    }

    const std::string tmpl_flag = (request.template_id == "mcpp.lib") ? "lib" : "bin";
    bool init_git = true;
    if (const auto it = request.option_values.find("init_git"); it != request.option_values.end()) {
      init_git = (it->second != "false" && it->second != "0");
    }

    auto opts = cli_.BaseProcessOptions(parent_dir);
    opts.arguments = {"new", request.project_name, "--template", tmpl_flag, "--vcs", init_git ? "git" : "none"};

    const std::int32_t rc = co_await EmitCommandAndRunAsync(std::move(opts), output);
    const std::filesystem::path created_dir = (parent_dir / request.project_name).lexically_normal();
    if (rc != 0 || !std::filesystem::is_directory(created_dir, ec)) {
      co_return sdk::CreateProjectResult{
          .succeeded = false,
          .error_message = "mcpp new exited with code " + std::to_string(rc),
      };
    }

    std::vector<std::string> open_uris;
    for (const char* rel : {"src/main.cpp", "src/lib.cppm", "mcpp.toml"}) {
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

  McppCliConfig cli_;
};

class McpplsLspServerProvider final : public sdk::LspServerProvider {
public:
  explicit McpplsLspServerProvider(const pk::PluginContext& context)
      : custom_mcpp_path_(ReadSettingString(context.Settings(), "mcpp_path")) {}

  huxerui::Task<std::optional<sdk::LspLaunchSpec>> ResolveLaunchSpecAsync(sdk::LanguageWorkspaceEnv) override {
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
        nib::sdk::ProjectSystems),
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::LspServerProvider, nib_mcpp::McpplsLspServerProvider>(
        nib::sdk::LspServerProviders),
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::TestProvider, nib_mcpp::McppTestProvider>(
        nib::sdk::TestProviders),
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::ProjectTemplateProvider,
                                      nib_mcpp::McppProjectTemplateProvider>(
        nib::sdk::ProjectTemplateProviders),
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::ToolPanelProvider, nib_mcpp::McppToolPanelProvider>(
        nib::sdk::ToolPanelProviders)
)
