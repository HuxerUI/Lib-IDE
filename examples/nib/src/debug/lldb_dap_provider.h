#pragma once

/// @file
/// @brief Built-in `lldb-dap` DebugProvider for Nib, consuming strictly `<huxerui/ide.h>`.
///
/// Discovers `lldb-dap` from user settings (`debug.lldbDapPath`), `PATH`, macOS Xcode /
/// CommandLineTools (`xcrun -f lldb-dap`), and Homebrew/system LLVM directories.

#include <huxerui/ide.h>

#include <cctype>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace nib::debug {

class LldbDapDebugProvider final : public huxerui::ide::sdk::DebugProvider {
public:
  explicit LldbDapDebugProvider(std::shared_ptr<huxerui::ide::SettingsRegistry> settings)
      : settings_(std::move(settings)) {}

  bool IsAvailableSync() const {
    return !ResolveKnownPathSync().empty();
  }

  huxerui::Task<std::optional<huxerui::ide::sdk::DapLaunchSpec>> ResolveLaunchSpecAsync(
      std::string adapter_id,
      std::string,
      std::optional<std::string>
  ) override {
    if (!adapter_id.empty() && adapter_id != "lldb-dap" && adapter_id != "lldb") {
      co_return std::nullopt;
    }

    std::string exe = ResolveKnownPathSync();
#if defined(__APPLE__) && !TARGET_OS_IPHONE
    if (exe.empty() && huxerui::ide::IsSubprocessSupported()) {
      huxerui::ide::IdeProcessSpec xc;
      xc.executable = "xcrun";
      xc.arguments = {"-f", "lldb-dap"};
      xc.timeout_ms = 4000;
      auto res = co_await huxerui::ide::RunProcessCaptureAsync(std::move(xc));
      if (res.Succeeded()) {
        std::string found = res.Value();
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

    co_return huxerui::ide::sdk::DapLaunchSpec{
        .adapter_id = "lldb-dap",
        .adapter_executable = std::move(exe),
        .adapter_arguments = {},
        .remote_endpoint = std::nullopt,
        .launch_arguments_json = {},
    };
  }

  huxerui::Task<std::vector<std::string>> ListAdaptersAsync() override {
    if (!huxerui::ide::IsSubprocessSupported()) {
      co_return std::vector<std::string>{};
    }
    co_return std::vector<std::string>{"lldb-dap"};
  }

private:
  std::string ResolveKnownPathSync() const {
    if (!huxerui::ide::IsSubprocessSupported()) {
      return {};
    }
    std::error_code ec;
    if (settings_) {
      const std::string custom = settings_->GetString("debug.lldbDapPath", "");
      if (!custom.empty() && std::filesystem::is_regular_file(custom, ec)) {
        return custom;
      }
    }
    if (auto on_path = huxerui::ide::FindExecutableOnPath("lldb-dap")) {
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

  std::shared_ptr<huxerui::ide::SettingsRegistry> settings_;
};

inline void RegisterNibDebugProviders(huxerui::ide::IdeRuntime& runtime) {
  auto settings = runtime.Settings();
  settings->Register(huxerui::ide::SettingDescriptor{
      .id = "debug.lldbDapPath",
      .category = "Debug",
      .subcategory = "C / C++",
      .title = "lldb-dap Executable Path",
      .description = "Optional custom path to lldb-dap (auto-detects PATH, Xcode, and LLVM when empty).",
      .keywords = {"lldb", "lldb-dap", "dap", "debugger", "path", "cpp"},
      .kind = huxerui::ide::SettingKind::String,
      .default_value = std::string{},
      .order = 10,
  });

  auto provider = std::make_shared<LldbDapDebugProvider>(settings);
  runtime.Debug()->RegisterProvider(
      huxerui::ide::DebugProviderDescriptor{
          .provider_id = "nib.debug.lldb-dap",
          .display_name = "LLDB DAP",
          .adapter_ids = {"lldb-dap", "lldb"},
          .priority = 100,
      },
      provider,
      [provider]() { return provider->IsAvailableSync(); }
  );
}

} // namespace nib::debug
