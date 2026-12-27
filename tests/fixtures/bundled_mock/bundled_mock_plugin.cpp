#include <huxerui/huxerui.h>
#include <huxerui/ide/contracts.bindings.h>
#include <huxerui/ide/ui_contracts.bindings.h>
#include <huxerui/pluginkit/plugin.h>

#include <cctype>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bundled_mock {

namespace pk = huxerui::pluginkit;
namespace sdk = huxerui::ide::sdk;

namespace {

std::optional<std::string> UriToLocal(std::string_view uri) {
  constexpr std::string_view kPrefix = "file://";
  if (!uri.starts_with(kPrefix)) {
    return std::nullopt;
  }
  std::string path(uri.substr(kPrefix.size()));
  if (path.size() >= 3 && path[0] == '/' &&
      std::isalpha(static_cast<unsigned char>(path[1])) != 0 && path[2] == ':') {
    path.erase(path.begin());
  }
  return path;
}

std::string ReadLabel(const pk::PluginContext& ctx) {
  if (const auto it = ctx.Settings().find("label"); it != ctx.Settings().end()) {
    if (const auto* s = std::get_if<std::string>(&it->second); s && !s->empty()) {
      return *s;
    }
  }
  return "MockProject";
}

} // namespace

class MockBundledProjectSystem final : public sdk::ProjectSystem {
public:
  explicit MockBundledProjectSystem(const pk::PluginContext& ctx) : label_(ReadLabel(ctx)) {}

  huxerui::Task<sdk::ProjectProbeResult> ProbeAsync(std::string directory_uri) override {
    const auto local = UriToLocal(directory_uri);
    std::error_code ec;
    if (!local || !std::filesystem::is_regular_file(std::filesystem::path(*local) / "mock.proj", ec)) {
      co_return sdk::ProjectProbeResult{};
    }
    co_return sdk::ProjectProbeResult{
        .detected = true,
        .project_name = label_,
        .confidence = 90,
        .marker_uris = {directory_uri + "/mock.proj"},
    };
  }

  huxerui::Task<sdk::ProjectSnapshot> SyncAsync(
      std::string directory_uri,
      std::optional<std::string>,
      std::shared_ptr<sdk::OutputSink>
  ) override {
    co_return sdk::ProjectSnapshot{
        .system_id = "mock-bundled",
        .root_uri = std::move(directory_uri),
        .name = label_,
        .variants = {sdk::BuildVariant{.id = "Debug", .name = "Debug"}},
        .active_variant_id = "Debug",
        .tasks = {sdk::ProjectTask{.id = "mock:build", .name = "Mock Build", .category = "build"}},
    };
  }

  huxerui::Task<sdk::Subscription<>> SubscribeEventsAsync(
      std::string,
      std::shared_ptr<sdk::ProjectEventSink>
  ) override {
    co_return sdk::Subscription<>{};
  }

  huxerui::Task<std::int32_t> RunTaskAsync(
      std::string,
      std::string task_id,
      std::optional<std::string>,
      std::shared_ptr<sdk::OutputSink> output
  ) override {
    if (output) {
      co_await output->OnOutputAsync("mock task ok: " + task_id + "\n", false);
    }
    co_return 0;
  }

  huxerui::Task<std::int32_t> RunConfigurationAsync(
      std::string,
      std::string,
      std::optional<std::string>,
      std::shared_ptr<sdk::OutputSink>
  ) override {
    co_return 0;
  }

  huxerui::Task<std::vector<sdk::TargetDevice>> ListDevicesAsync(std::string) override {
    co_return std::vector<sdk::TargetDevice>{};
  }

  huxerui::Task<std::optional<sdk::DapLaunchSpec>> PrepareDebugAsync(
      std::string,
      std::string,
      std::optional<std::string>
  ) override {
    co_return std::nullopt;
  }

private:
  std::string label_;
};

class MockBundledLspServerProvider final : public sdk::LspServerProvider {
public:
  explicit MockBundledLspServerProvider(const pk::PluginContext&) {}

  huxerui::Task<std::optional<sdk::LspLaunchSpec>> ResolveLaunchSpecAsync(
      sdk::LanguageWorkspaceEnv
  ) override {
    co_return sdk::LspLaunchSpec{
        .executable = {},
        .arguments = {"--stdio"},
        .initialization_options_json = {},
        .environment = {},
        .request_timeout_ms = 5000,
    };
  }
};

class MockBundledToolPanelProvider final : public sdk::ToolPanelProvider {
public:
  explicit MockBundledToolPanelProvider(const pk::PluginContext&) {}

  huxerui::View BuildPanelView(std::string_view, std::shared_ptr<sdk::WorkbenchBridge>) override {
    return huxerui::Column {
      huxerui::Text("Bundled Mock Panel"),
    }.With(huxerui::Padding(10.0F));
  }
};

} // namespace bundled_mock

HPK_EXPORT_PLUGIN(
    nullptr,
    nullptr,
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::ProjectSystem, bundled_mock::MockBundledProjectSystem>(
        huxerui::ide::sdk::ProjectSystems
    ),
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::LspServerProvider, bundled_mock::MockBundledLspServerProvider>(
        huxerui::ide::sdk::LspServerProviders
    ),
    huxerui::pluginkit::BindExtension<huxerui::ide::sdk::ToolPanelProvider, bundled_mock::MockBundledToolPanelProvider>(
        huxerui::ide::sdk::ToolPanelProviders
    )
)
