#include <huxerui/ide/plugin.h>

#include <huxerui/ide/command.h>
#include <huxerui/ide/debug.h>
#include <huxerui/ide/language.h>
#include <huxerui/ide/project.h>
#include <huxerui/ide/project_templates.h>
#include <huxerui/ide/settings.h>
#include <huxerui/ide/testing.h>
#include <huxerui/ide/workbench.h>
#include <huxerui/ide/workspace.h>

#include "core/runtime_internal.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(HUXERUI_IDE_HAS_PLUGINKIT)
#include <huxerui/huxerui.h>
#include <huxerui/ide/contracts.host.h>
#include <huxerui/ide/ui_contracts.host.h>
#include <huxerui/pluginkit.h>
#include <nlohmann/json.hpp>
#endif

namespace huxerui::ide {

#if defined(HUXERUI_IDE_HAS_PLUGINKIT)

namespace pk = huxerui::pluginkit;
using Json = nlohmann::json;

namespace {

std::string NormalizeExtensionNamespace(std::string_view ns) {
  while (!ns.empty() && ns.back() == '.') {
    ns.remove_suffix(1U);
  }
  while (!ns.empty() && ns.front() == '.') {
    ns.remove_prefix(1U);
  }
  return ns.empty() ? std::string(sdk::kDefaultExtensionPointNamespace) : std::string(ns);
}

struct ResolvedExtensionPoints final {
  std::string ns;
  std::string project_systems;
  std::string language_providers;
  std::string lsp_server_providers;
  std::string debug_providers;
  std::string test_providers;
  std::string project_template_providers;
  std::string tool_panel_providers;
  std::string document_view_providers;

  explicit ResolvedExtensionPoints(std::string_view configured_ns)
      : ns(NormalizeExtensionNamespace(configured_ns)),
        project_systems(ns + ".project-systems"),
        language_providers(ns + ".language-providers"),
        lsp_server_providers(ns + ".lsp-server-providers"),
        debug_providers(ns + ".debug-providers"),
        test_providers(ns + ".test-providers"),
        project_template_providers(ns + ".project-template-providers"),
        tool_panel_providers(ns + ".tool-panel-providers"),
        document_view_providers(ns + ".document-view-providers") {}

  pk::ExtensionPoint<sdk::ProjectSystem> ProjectSystems() const noexcept { return {project_systems}; }
  pk::ExtensionPoint<sdk::LanguageProvider> LanguageProviders() const noexcept { return {language_providers}; }
  pk::ExtensionPoint<sdk::LspServerProvider> LspServerProviders() const noexcept { return {lsp_server_providers}; }
  pk::ExtensionPoint<sdk::DebugProvider> DebugProviders() const noexcept { return {debug_providers}; }
  pk::ExtensionPoint<sdk::TestProvider> TestProviders() const noexcept { return {test_providers}; }
  pk::ExtensionPoint<sdk::ProjectTemplateProvider> ProjectTemplateProviders() const noexcept {
    return {project_template_providers};
  }
  pk::ExtensionPoint<sdk::ToolPanelProvider> ToolPanelProviders() const noexcept { return {tool_panel_providers}; }
  pk::ExtensionPoint<sdk::DocumentViewProvider> DocumentViewProviders() const noexcept {
    return {document_view_providers};
  }
};

std::string_view ExtensionPointSuffix(std::string_view point_id) noexcept {
  const std::size_t dot = point_id.rfind('.');
  return dot == std::string_view::npos ? point_id : point_id.substr(dot + 1U);
}

constexpr auto kProjectSystemTimeout = std::chrono::minutes(60);
constexpr auto kLanguageProviderTimeout = std::chrono::seconds(60);
constexpr auto kDebugProviderTimeout = std::chrono::seconds(30);
constexpr auto kTestProviderTimeout = std::chrono::minutes(30);
constexpr auto kProjectTemplateTimeout = std::chrono::minutes(10);
constexpr auto kUiProviderTimeout = std::chrono::seconds(15);

PluginExecutionMode ToIdeMode(pk::ExecutionMode mode) noexcept {
  return mode == pk::ExecutionMode::InProcess ? PluginExecutionMode::InProcess : PluginExecutionMode::WorkerProcess;
}

pk::ExecutionMode ToPkMode(PluginExecutionMode mode) noexcept {
  return mode == PluginExecutionMode::InProcess ? pk::ExecutionMode::InProcess : pk::ExecutionMode::WorkerProcess;
}

IdePluginRuntimeState ToIdeState(pk::PluginRuntimeState state) noexcept {
  switch (state) {
    case pk::PluginRuntimeState::Inactive: return IdePluginRuntimeState::Inactive;
    case pk::PluginRuntimeState::Activating: return IdePluginRuntimeState::Activating;
    case pk::PluginRuntimeState::Active: return IdePluginRuntimeState::Active;
    case pk::PluginRuntimeState::Stopping: return IdePluginRuntimeState::Stopping;
    case pk::PluginRuntimeState::Faulted: return IdePluginRuntimeState::Faulted;
  }
  return IdePluginRuntimeState::Inactive;
}

std::string ResolveManifestText(const pk::ManifestText& text) {
  if (const auto* literal = std::get_if<std::string>(&text)) {
    return *literal;
  }
  return {};
}

std::optional<SettingValue> FromPkSettingValue(const pk::SettingValue& value) {
  if (const auto* b = std::get_if<bool>(&value)) return SettingValue{*b};
  if (const auto* i = std::get_if<std::int64_t>(&value)) return SettingValue{*i};
  if (const auto* s = std::get_if<std::string>(&value)) return SettingValue{*s};
  return std::nullopt;
}

std::optional<pk::SettingValue> ToPkSettingValue(const SettingValue& value, pk::SettingType expected) {
  switch (expected) {
    case pk::SettingType::Boolean:
      if (const auto* b = std::get_if<bool>(&value)) return pk::SettingValue{*b};
      return std::nullopt;
    case pk::SettingType::Integer:
      if (const auto* i = std::get_if<std::int64_t>(&value)) return pk::SettingValue{*i};
      if (const auto* d = std::get_if<double>(&value)) return pk::SettingValue{static_cast<std::int64_t>(*d)};
      return std::nullopt;
    case pk::SettingType::String:
    case pk::SettingType::Enumeration:
      if (const auto* s = std::get_if<std::string>(&value)) return pk::SettingValue{*s};
      return std::nullopt;
  }
  return std::nullopt;
}

Json ParseMetadataObject(const std::optional<std::string>& raw) {
  if (!raw || raw->empty()) {
    return Json::object();
  }
  try {
    auto parsed = Json::parse(*raw);
    if (parsed.is_object()) {
      return parsed;
    }
  } catch (...) {
  }
  return Json::object();
}

std::string JsonString(const Json& obj, const char* key, std::string fallback = {}) {
  if (obj.is_object()) {
    if (const auto it = obj.find(key); it != obj.end() && it->is_string()) {
      const auto& val = it->get_ref<const std::string&>();
      if (!val.empty()) {
        return val;
      }
    }
  }
  return fallback;
}

std::vector<std::string> JsonStringArray(const Json& obj, const char* key) {
  std::vector<std::string> result;
  if (obj.is_object()) {
    if (const auto it = obj.find(key); it != obj.end() && it->is_array()) {
      for (const auto& item : *it) {
        if (item.is_string() && !item.get_ref<const std::string&>().empty()) {
          result.push_back(item.get<std::string>());
        }
      }
    }
  }
  return result;
}

PanelZone ParsePanelZone(std::string_view value, PanelZone fallback = PanelZone::Bottom) noexcept {
  if (value == "left" || value == "Left") return PanelZone::Left;
  if (value == "right" || value == "Right") return PanelZone::Right;
  if (value == "bottom" || value == "Bottom") return PanelZone::Bottom;
  if (value == "float" || value == "Float") return PanelZone::Float;
  return fallback;
}

struct PluginDisplayMeta final {
  std::string display_name;
  std::string description;
  std::string icon_id;
};

PluginDisplayMeta ExtractPluginDisplayMeta(const pk::PackageInfo& pkg) {
  PluginDisplayMeta out;
  if (pkg.name) {
    out.display_name = ResolveManifestText(*pkg.name);
  }
  if (pkg.description) {
    out.description = ResolveManifestText(*pkg.description);
  }
  for (const auto& ext : pkg.extensions) {
    const Json meta = ParseMetadataObject(ext.metadata_json);
    if (out.display_name.empty()) {
      out.display_name = JsonString(meta, "plugin_name", JsonString(meta, "display_name", JsonString(meta, "title")));
    }
    if (out.description.empty()) {
      out.description = JsonString(meta, "description");
    }
    if (out.icon_id.empty()) {
      out.icon_id = JsonString(meta, "plugin_icon_id", JsonString(meta, "icon_id"));
    }
    if (!out.display_name.empty() && !out.description.empty() && !out.icon_id.empty()) {
      break;
    }
  }
  if (out.display_name.empty()) {
    out.display_name = pkg.id;
  }
  if (out.icon_id.empty()) {
    for (const auto& ext : pkg.extensions) {
      const std::string_view suffix = ExtensionPointSuffix(ext.Point());
      if (suffix == "project-systems") {
        out.icon_id = "layers";
        break;
      }
      if (suffix == "language-providers" || suffix == "lsp-server-providers") {
        out.icon_id = "sparkles";
        break;
      }
      if (suffix == "debug-providers") {
        out.icon_id = "bug";
        break;
      }
      if (suffix == "test-providers") {
        out.icon_id = "testing";
        break;
      }
      if (suffix == "project-template-providers") {
        out.icon_id = "folder_plus";
        break;
      }
    }
    if (out.icon_id.empty()) {
      out.icon_id = "extensions";
    }
  }
  return out;
}

std::optional<pk::RuntimeDesc> ResolveDefaultRuntimeDesc(const std::optional<File>& explicit_worker) {
#if HPK_PLATFORM_IOS
  (void)explicit_worker;
  return pk::RuntimeDesc::IOS();
#elif defined(__ANDROID__)
  (void)explicit_worker;
  return pk::RuntimeDesc::Android();
#else
  auto try_worker_file = [](const File& candidate) -> std::optional<pk::RuntimeDesc> {
    std::error_code ec;
    const auto p = std::filesystem::path(candidate.Path());
    if (std::filesystem::is_regular_file(p, ec)) {
      return pk::RuntimeDesc::Executable(candidate);
    }
    return std::nullopt;
  };

  if (explicit_worker) {
    if (auto desc = try_worker_file(*explicit_worker)) {
      return desc;
    }
    // Caller explicitly requested a worker executable path; let PluginKit resolve/report it if needed.
    return pk::RuntimeDesc::Executable(*explicit_worker);
  }

  try {
    const auto dirs = UseApplication().Directories();
    if (dirs.executable_directory) {
#if defined(_WIN32)
      constexpr std::string_view kWorkerName = "hpk-worker.exe";
#else
      constexpr std::string_view kWorkerName = "hpk-worker";
#endif
      if (auto desc = try_worker_file(dirs.executable_directory->Child(kWorkerName))) {
        return desc;
      }
    }
  } catch (...) {
  }
  return std::nullopt;
#endif
}

std::optional<std::filesystem::path> ResolveBundledPluginsDirectory(const std::optional<File>& explicit_dir) {
#if HPK_PLATFORM_IOS
  (void)explicit_dir;
  return std::nullopt;
#else
  std::error_code ec;
  if (explicit_dir) {
    const std::filesystem::path p(explicit_dir->Path());
    if (!p.empty() && std::filesystem::is_directory(p, ec)) {
      return p;
    }
    return std::nullopt;
  }

  try {
    const auto dirs = UseApplication().Directories();
    if (dirs.executable_directory) {
      const std::filesystem::path exe_dir(dirs.executable_directory->Path());
#if defined(__APPLE__)
      const std::filesystem::path bundle_plugins = (exe_dir / ".." / "PlugIns").lexically_normal();
      if (std::filesystem::is_directory(bundle_plugins, ec)) {
        return bundle_plugins;
      }
#endif
      const std::filesystem::path sibling_plugins = exe_dir / "plugins";
      if (std::filesystem::is_directory(sibling_plugins, ec)) {
        return sibling_plugins;
      }
    }
  } catch (...) {
  }
  return std::nullopt;
#endif
}

/// Lazily creates and owns one `pk::ExtensionHandle<Interface>` that can be explicitly released
/// before disabling, upgrading, uninstalling, or shutting down a plugin.
template <class Interface>
class HandleBox final {
public:
  HandleBox(std::weak_ptr<pk::PluginManager> manager, pk::ExtensionPoint<Interface> point, pk::ExtensionInfo candidate,
      std::chrono::milliseconds timeout)
      : manager_(std::move(manager)),
        point_id_(point.id),
        candidate_(std::move(candidate)),
        timeout_(timeout) {}

  Interface& Acquire() {
    if (closed_) {
      throw pk::Error(pk::ErrorCode::Closed, "The plugin extension has been closed");
    }
    if (!handle_) {
      auto mgr = manager_.lock();
      if (!mgr) {
        throw pk::Error(pk::ErrorCode::Closed, "The plugin manager is no longer active");
      }
      handle_.emplace(mgr->CreateExtension(pk::ExtensionPoint<Interface>{point_id_}, candidate_, timeout_));
    }
    return *(*handle_).operator->();
  }

  void Reset() noexcept {
    closed_ = true;
    handle_.reset();
  }

  bool IsClosed() const noexcept { return closed_; }

private:
  std::weak_ptr<pk::PluginManager> manager_;
  std::string point_id_;
  pk::ExtensionInfo candidate_;
  std::chrono::milliseconds timeout_;
  std::optional<pk::ExtensionHandle<Interface>> handle_;
  bool closed_ = false;
};

template <class T>
Task<T> RunCancellablePluginTask(std::optional<TaskScope> scope, std::shared_ptr<IdeProcessCancelToken> cancel,
    Task<T> inner) {
  if (!cancel || !scope) {
    co_return co_await std::move(inner);
  }
  if (cancel->IsCancelled()) {
    throw pk::Error(pk::ErrorCode::Cancelled, "The task was cancelled");
  }
  auto task_box = std::make_shared<Task<T>>(std::move(inner));
  co_return co_await AwaitCallback<T>([scope = *scope, cancel = std::move(cancel),
                                       task_box = std::move(task_box)](CallbackCompletion<T> complete) mutable {
    auto task_handle = std::make_shared<TaskHandle>();
    auto cancel_sub = std::make_shared<IdeSubscription>();
    auto done = std::make_shared<std::atomic<bool>>(false);

    *task_handle = scope.Launch([complete, cancel_sub, done, task_box]() mutable -> Task<void> {
      try {
        T value = co_await std::move(*task_box);
        cancel_sub->Reset();
        if (!done->exchange(true)) {
          complete.Complete(std::move(value));
        }
      } catch (...) {
        cancel_sub->Reset();
        if (!done->exchange(true)) {
          complete.Fail(std::current_exception());
        }
      }
    });

    *cancel_sub = cancel->Subscribe([scope, task_handle, done]() {
      if (done->load()) {
        return;
      }
      try {
        scope.Post([task_handle]() { task_handle->Cancel(); });
      } catch (...) {
      }
    });

    return [scope, cancel_sub, task_handle]() {
      cancel_sub->Reset();
      try {
        scope.Post([task_handle]() { task_handle->Cancel(); });
      } catch (...) {
      }
    };
  });
}

/// Bridges an external `Lib-PluginKit` `sdk::ProjectSystem` handle into `ProjectManager`.
class PluginProjectSystemAdapter final : public sdk::ProjectSystem {
public:
  PluginProjectSystemAdapter(std::shared_ptr<HandleBox<sdk::ProjectSystem>> box, std::weak_ptr<ProjectManager> projects,
      std::optional<TaskScope> scope)
      : box_(std::move(box)), projects_(std::move(projects)), scope_(std::move(scope)) {}

  Task<sdk::ProjectProbeResult> ProbeAsync(std::string directory_uri) override {
    co_return co_await box_->Acquire().ProbeAsync(std::move(directory_uri));
  }

  Task<sdk::ProjectSnapshot> SyncAsync(std::string directory_uri, std::optional<std::string> requested_variant_id,
      std::shared_ptr<sdk::OutputSink> output) override {
    const bool interactive = output != nullptr;
    auto task = box_->Acquire().SyncAsync(
        std::move(directory_uri), std::move(requested_variant_id), std::move(output));
    if (!interactive) {
      co_return co_await std::move(task);
    }
    std::shared_ptr<IdeProcessCancelToken> cancel;
    if (auto pm = projects_.lock()) {
      cancel = pm->ActiveCancelToken();
    }
    co_return co_await RunCancellablePluginTask<sdk::ProjectSnapshot>(scope_, std::move(cancel), std::move(task));
  }

  Task<sdk::Subscription<>> SubscribeEventsAsync(std::string directory_uri,
      std::shared_ptr<sdk::ProjectEventSink> sink) override {
    co_return co_await box_->Acquire().SubscribeEventsAsync(std::move(directory_uri), std::move(sink));
  }

  Task<std::int32_t> RunTaskAsync(std::string directory_uri, std::string task_id, std::optional<std::string> device_id,
      std::shared_ptr<sdk::OutputSink> output) override {
    std::shared_ptr<IdeProcessCancelToken> cancel;
    if (auto pm = projects_.lock()) {
      cancel = pm->ActiveCancelToken();
    }
    auto task = box_->Acquire().RunTaskAsync(
        std::move(directory_uri), std::move(task_id), std::move(device_id), std::move(output));
    co_return co_await RunCancellablePluginTask(scope_, std::move(cancel), std::move(task));
  }

  Task<std::optional<sdk::LaunchPlan>> ResolveLaunchAsync(std::string directory_uri, std::string target_id,
      std::optional<std::string> device_id) override {
    co_return co_await box_->Acquire().ResolveLaunchAsync(
        std::move(directory_uri), std::move(target_id), std::move(device_id));
  }

  Task<std::int32_t> RunTargetAsync(std::string directory_uri, std::string target_id,
      std::optional<std::string> device_id, sdk::RunTargetOptions options,
      std::shared_ptr<sdk::OutputSink> output) override {
    std::shared_ptr<IdeProcessCancelToken> cancel;
    if (auto pm = projects_.lock()) {
      cancel = pm->ActiveCancelToken();
    }
    auto task = box_->Acquire().RunTargetAsync(std::move(directory_uri), std::move(target_id),
        std::move(device_id), std::move(options), std::move(output));
    co_return co_await RunCancellablePluginTask(scope_, std::move(cancel), std::move(task));
  }

  Task<std::vector<sdk::TargetDevice>> ListDevicesAsync(std::string directory_uri) override {
    co_return co_await box_->Acquire().ListDevicesAsync(std::move(directory_uri));
  }

private:
  std::shared_ptr<HandleBox<sdk::ProjectSystem>> box_;
  std::weak_ptr<ProjectManager> projects_;
  std::optional<TaskScope> scope_;
};

/// Bridges an external `Lib-PluginKit` `sdk::LanguageProvider` handle into `LanguageManager`.
class PluginLanguageProviderAdapter final : public sdk::LanguageProvider {
public:
  explicit PluginLanguageProviderAdapter(std::shared_ptr<HandleBox<sdk::LanguageProvider>> box)
      : box_(std::move(box)) {}

  Task<sdk::Subscription<>> SubscribeEventsAsync(sdk::LanguageWorkspaceEnv env,
      std::shared_ptr<sdk::DiagnosticSink> sink) override {
    co_return co_await box_->Acquire().SubscribeEventsAsync(std::move(env), std::move(sink));
  }

  Task<sdk::DocumentSyncResult> DidOpenAsync(std::string uri, std::string language_id, std::uint64_t version,
      std::string text) override {
    co_return co_await box_->Acquire().DidOpenAsync(
        std::move(uri), std::move(language_id), version, std::move(text));
  }

  Task<sdk::DocumentSyncResult> DidChangeAsync(std::string uri, std::uint64_t version,
      std::vector<sdk::DocumentChange> changes) override {
    co_return co_await box_->Acquire().DidChangeAsync(std::move(uri), version, std::move(changes));
  }

  Task<sdk::DocumentSyncResult> DidSaveAsync(std::string uri, std::uint64_t version) override {
    co_return co_await box_->Acquire().DidSaveAsync(std::move(uri), version);
  }

  Task<void> DidCloseAsync(std::string uri) override {
    co_await box_->Acquire().DidCloseAsync(std::move(uri));
  }

  Task<sdk::DiagnosticsReport> PullDiagnosticsAsync(sdk::DiagnosticsRequest request) override {
    co_return co_await box_->Acquire().PullDiagnosticsAsync(std::move(request));
  }

  Task<std::vector<sdk::CompletionItem>> CompleteAsync(std::string uri, sdk::TextPosition position,
      std::optional<std::string> trigger_character) override {
    co_return co_await box_->Acquire().CompleteAsync(std::move(uri), position, std::move(trigger_character));
  }

  Task<std::optional<sdk::HoverInfo>> HoverAsync(std::string uri, sdk::TextPosition position) override {
    co_return co_await box_->Acquire().HoverAsync(std::move(uri), position);
  }

  Task<std::vector<sdk::Location>> DefinitionAsync(std::string uri, sdk::TextPosition position) override {
    co_return co_await box_->Acquire().DefinitionAsync(std::move(uri), position);
  }

  Task<std::vector<sdk::Location>> ImplementationAsync(std::string uri, sdk::TextPosition position) override {
    co_return co_await box_->Acquire().ImplementationAsync(std::move(uri), position);
  }

  Task<std::vector<sdk::Location>> TypeDefinitionAsync(std::string uri, sdk::TextPosition position) override {
    co_return co_await box_->Acquire().TypeDefinitionAsync(std::move(uri), position);
  }

  Task<std::optional<std::string>> SwitchSourceHeaderAsync(std::string uri) override {
    co_return co_await box_->Acquire().SwitchSourceHeaderAsync(std::move(uri));
  }

  Task<std::vector<sdk::CallHierarchyItem>> PrepareCallHierarchyAsync(std::string uri,
      sdk::TextPosition position) override {
    co_return co_await box_->Acquire().PrepareCallHierarchyAsync(std::move(uri), position);
  }

  Task<std::vector<sdk::CallHierarchyCall>> IncomingCallsAsync(sdk::CallHierarchyItem item) override {
    co_return co_await box_->Acquire().IncomingCallsAsync(std::move(item));
  }

  Task<std::vector<sdk::CallHierarchyCall>> OutgoingCallsAsync(sdk::CallHierarchyItem item) override {
    co_return co_await box_->Acquire().OutgoingCallsAsync(std::move(item));
  }

  Task<std::vector<sdk::Location>> ReferencesAsync(std::string uri, sdk::TextPosition position,
      bool include_declaration) override {
    co_return co_await box_->Acquire().ReferencesAsync(std::move(uri), position, include_declaration);
  }

  Task<std::vector<sdk::FileTextEdits>> RenameAsync(std::string uri, sdk::TextPosition position,
      std::string new_name) override {
    co_return co_await box_->Acquire().RenameAsync(std::move(uri), position, std::move(new_name));
  }

  Task<std::vector<sdk::DocumentSymbolEntry>> DocumentSymbolsAsync(std::string uri) override {
    co_return co_await box_->Acquire().DocumentSymbolsAsync(std::move(uri));
  }

  Task<std::vector<sdk::CodeAction>> CodeActionsAsync(std::string uri, sdk::TextRange range,
      std::vector<sdk::Diagnostic> context_diagnostics) override {
    co_return co_await box_->Acquire().CodeActionsAsync(std::move(uri), range, std::move(context_diagnostics));
  }

  Task<std::vector<sdk::InlayHint>> InlayHintsAsync(std::string uri, sdk::TextRange range) override {
    co_return co_await box_->Acquire().InlayHintsAsync(std::move(uri), range);
  }

  Task<std::vector<sdk::SemanticToken>> SemanticTokensAsync(std::string uri,
      std::optional<sdk::TextRange> range) override {
    co_return co_await box_->Acquire().SemanticTokensAsync(std::move(uri), range);
  }

  Task<std::vector<sdk::DocumentHighlight>> DocumentHighlightsAsync(std::string uri,
      sdk::TextPosition position) override {
    co_return co_await box_->Acquire().DocumentHighlightsAsync(std::move(uri), position);
  }

  Task<std::optional<sdk::SignatureHelp>> SignatureHelpAsync(std::string uri, sdk::TextPosition position,
      std::optional<std::string> trigger_character) override {
    co_return co_await box_->Acquire().SignatureHelpAsync(std::move(uri), position, std::move(trigger_character));
  }

  Task<std::vector<sdk::TextEdit>> FormatDocumentAsync(std::string uri, std::optional<sdk::TextRange> range,
      sdk::FormattingOptions options) override {
    co_return co_await box_->Acquire().FormatDocumentAsync(std::move(uri), range, options);
  }

private:
  std::shared_ptr<HandleBox<sdk::LanguageProvider>> box_;
};

/// Bridges an external `Lib-PluginKit` `sdk::DebugProvider` handle into `DebugManager`.
class PluginDebugProviderAdapter final : public sdk::DebugProvider {
public:
  explicit PluginDebugProviderAdapter(std::shared_ptr<HandleBox<sdk::DebugProvider>> box)
      : box_(std::move(box)) {}

  Task<std::optional<sdk::DapLaunchSpec>> ResolveLaunchSpecAsync(std::string adapter_id, std::string workspace_root_uri,
      std::optional<std::string> target_binary_or_config) override {
    co_return co_await box_->Acquire().ResolveLaunchSpecAsync(
        std::move(adapter_id), std::move(workspace_root_uri), std::move(target_binary_or_config));
  }

  Task<std::vector<std::string>> ListAdaptersAsync() override {
    co_return co_await box_->Acquire().ListAdaptersAsync();
  }

private:
  std::shared_ptr<HandleBox<sdk::DebugProvider>> box_;
};

/// Bridges an external `Lib-PluginKit` `sdk::TestProvider` handle into `TestManager`.
class PluginTestProviderAdapter final : public sdk::TestProvider {
public:
  PluginTestProviderAdapter(std::shared_ptr<HandleBox<sdk::TestProvider>> box,
      std::weak_ptr<TestManager> testing, std::optional<TaskScope> scope)
      : box_(std::move(box)), testing_(std::move(testing)), scope_(std::move(scope)) {}

  Task<std::vector<sdk::TestItem>> DiscoverTestsAsync(std::string directory_uri) override {
    co_return co_await box_->Acquire().DiscoverTestsAsync(std::move(directory_uri));
  }

  Task<std::int32_t> RunTestsAsync(std::string directory_uri, std::vector<std::string> test_ids,
      std::shared_ptr<sdk::TestResultSink> sink) override {
    std::shared_ptr<IdeProcessCancelToken> cancel;
    if (auto tm = testing_.lock()) {
      cancel = detail::TestInternal::ActiveCancelToken(*tm);
    }
    auto task = box_->Acquire().RunTestsAsync(std::move(directory_uri), std::move(test_ids), std::move(sink));
    co_return co_await RunCancellablePluginTask(scope_, std::move(cancel), std::move(task));
  }

  Task<std::optional<sdk::LaunchPlan>> ResolveDebugLaunchAsync(std::string directory_uri,
      std::string test_id) override {
    co_return co_await box_->Acquire().ResolveDebugLaunchAsync(std::move(directory_uri), std::move(test_id));
  }

private:
  std::shared_ptr<HandleBox<sdk::TestProvider>> box_;
  std::weak_ptr<TestManager> testing_;
  std::optional<TaskScope> scope_;
};

/// Bridges an external `Lib-PluginKit` `sdk::ProjectTemplateProvider` handle into `ProjectTemplateManager`.
class PluginProjectTemplateProviderAdapter final : public sdk::ProjectTemplateProvider {
public:
  PluginProjectTemplateProviderAdapter(std::shared_ptr<HandleBox<sdk::ProjectTemplateProvider>> box,
      std::weak_ptr<ProjectTemplateManager> templates, std::optional<TaskScope> scope)
      : box_(std::move(box)), templates_(std::move(templates)), scope_(std::move(scope)) {}

  Task<std::vector<sdk::ProjectTemplateDescriptor>> ListTemplatesAsync(std::string locale_tag) override {
    co_return co_await box_->Acquire().ListTemplatesAsync(std::move(locale_tag));
  }

  Task<sdk::CreateProjectResult> CreateProjectAsync(sdk::CreateProjectRequest request,
      std::shared_ptr<sdk::OutputSink> output) override {
    std::shared_ptr<IdeProcessCancelToken> cancel;
    if (auto ptm = templates_.lock()) {
      cancel = detail::ProjectTemplateInternal::ActiveCancelToken(*ptm);
    }
    auto task = box_->Acquire().CreateProjectAsync(std::move(request), std::move(output));
    co_return co_await RunCancellablePluginTask(scope_, std::move(cancel), std::move(task));
  }

private:
  std::shared_ptr<HandleBox<sdk::ProjectTemplateProvider>> box_;
  std::weak_ptr<ProjectTemplateManager> templates_;
  std::optional<TaskScope> scope_;
};

/// Host-implemented `sdk::WorkbenchBridge` passed to mounted plugin UI views.
class IdeWorkbenchBridge final : public sdk::WorkbenchBridge {
public:
  explicit IdeWorkbenchBridge(PluginHostServices services) : services_(std::move(services)) {}

  Task<void> OpenDocumentAsync(std::string uri, std::optional<sdk::TextPosition> position) override {
    if (services_.open_document) {
      (void)co_await services_.open_document(std::move(uri), position.value_or(TextPosition{}));
    }
  }

  Task<void> ExecuteCommandAsync(std::string command_id, std::string argument_json) override {
    if (auto cmds = services_.commands.lock()) {
      (void)cmds->Execute(command_id, argument_json);
    }
    co_return;
  }

  Task<void> ShowStatusMessageAsync(std::string message, bool is_error) override {
    if (auto wb = services_.workbench.lock()) {
      wb->SetStatusMessage(std::move(message), is_error);
    }
    co_return;
  }

private:
  PluginHostServices services_;
};

[[huxerui::composable]]
View MountedPluginToolPanelView(std::shared_ptr<HandleBox<sdk::ToolPanelProvider>> box, std::string panel_id,
    std::shared_ptr<sdk::WorkbenchBridge> bridge) {
  const ThemeSpec& theme = UseTheme();
  if (!box || box->IsClosed()) {
    return Column {
      Text("Plugin panel is unavailable.")
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant}),
    }.With(Padding(12.0F));
  }
  try {
    return box->Acquire().BuildPanelView(panel_id, std::move(bridge));
  } catch (const std::exception& ex) {
    return Column {
      Text("Plugin panel failed to render")
          .Style(TextStyle{.font = Font::System(12.5F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.error}),
      Text(ex.what())
          .Style(TextStyle{.font = Font::System(11.5F), .foreground = theme.colors.on_surface_variant}),
    }.With(Padding(12.0F), Spacing(6.0F));
  }
}

[[huxerui::composable]]
View MountedPluginDocumentView(std::shared_ptr<HandleBox<sdk::DocumentViewProvider>> box, std::string uri,
    std::shared_ptr<sdk::WorkbenchBridge> bridge) {
  const ThemeSpec& theme = UseTheme();
  if (!box || box->IsClosed()) {
    return Column {
      Text("Plugin document view is unavailable.")
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant}),
    }.With(Padding(12.0F));
  }
  try {
    return box->Acquire().BuildDocumentView(uri, std::move(bridge));
  } catch (const std::exception& ex) {
    return Column {
      Text("Plugin viewer failed to render")
          .Style(TextStyle{.font = Font::System(12.5F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.error}),
      Text(ex.what())
          .Style(TextStyle{.font = Font::System(11.5F), .foreground = theme.colors.on_surface_variant}),
    }.With(Padding(12.0F), Spacing(6.0F));
  }
}

struct MountedPanelMeta final {
  std::string id;
  bool uses_package_name = false;
  bool uses_package_icon = false;
};

struct MountedDocViewMeta final {
  std::string id;
  bool uses_package_name = false;
  bool uses_package_icon = false;
};

struct MountedPluginResources final {
  std::vector<MountedPanelMeta> panels;
  std::vector<MountedDocViewMeta> doc_views;
  std::vector<std::function<void()>> handle_closers;
  std::map<std::string, pk::SettingType, std::less<>> setting_types;
  std::map<std::string, pk::SettingValue, std::less<>> setting_defaults;
  std::vector<IdeSubscription> setting_subscriptions;
  bool contributed_project_system = false;
};

std::function<bool()> MakeExecutableAvailabilityProbe(std::weak_ptr<SettingsRegistry> weak_settings,
    const std::string& plugin_id, const Json& meta) {
  const std::string default_exe = JsonString(meta, "executable");
  const std::string setting_key = JsonString(meta, "executable_setting_key");
  if (default_exe.empty() && setting_key.empty()) {
    return {};
  }
  const std::string full_setting_id =
      setting_key.empty() ? std::string{} : ("plugin." + plugin_id + "." + setting_key);
  return [weak_settings = std::move(weak_settings), full_setting_id, default_exe]() -> bool {
    std::string exe = default_exe;
    if (!full_setting_id.empty()) {
      if (auto settings = weak_settings.lock()) {
        if (const std::string custom = settings->GetString(full_setting_id, ""); !custom.empty()) {
          exe = custom;
        }
      }
    }
    return !exe.empty() && FindExecutableOnPath(exe).has_value();
  };
}

} // namespace

struct IdePluginManager::Impl final : public std::enable_shared_from_this<Impl> {
  explicit Impl(PluginHostServices svc)
      : services(std::move(svc)),
        points(services.extension_point_namespace),
        profile_dir(services.profile_directory),
        explicit_worker_exe(services.worker_executable),
        explicit_bundled_dir(services.bundled_plugins_directory),
        bundled_default_mode(services.bundled_default_mode),
        task_scope(services.task_scope) {
    PluginManagerSnapshot initial;
    initial.supported = true;
    initial.profile_directory = profile_dir ? profile_dir->Path() : std::string{};
    snapshot_cell.Set(std::move(initial));
  }

  PluginHostServices services;
  ResolvedExtensionPoints points;
  std::optional<File> profile_dir;
  std::optional<File> explicit_worker_exe;
  std::optional<File> explicit_bundled_dir;
  PluginExecutionMode bundled_default_mode = PluginExecutionMode::InProcess;
  std::optional<TaskScope> task_scope;

  struct CachedDisplayInfo final {
    std::string digest;
    std::string locale_tag;
    float display_scale = 1.0F;
    pk::PackageDisplayInfo display;
  };

  mutable std::mutex mutex;
  std::shared_ptr<pk::PluginManager> manager;
  pk::PluginEventSubscription event_sub;
  IdeSubscription lang_sub;
  std::shared_ptr<sdk::WorkbenchBridge> workbench_bridge;
  std::map<std::string, MountedPluginResources, std::less<>> mounted;
  std::map<std::string, CachedDisplayInfo, std::less<>> display_cache;
  std::atomic<bool> hydrating_settings{false};
  bool worker_available = false;
  bool started = false;
  bool shutting_down = false;
  bool busy = false;
  std::string status_message;
  std::uint64_t revision = 0;

  detail::ReactiveCell<PluginManagerSnapshot> snapshot_cell;

  ResourceConfiguration ResolveActiveResourceConfig() const {
    ResourceConfiguration cfg;
    try {
      if (const auto res = UseService<Resources>()) {
        cfg = res->Configuration();
      }
    } catch (...) {
    }
    if (auto settings = services.settings.lock()) {
      const std::string lang = settings->GetString("appearance.language", "auto");
      if (!lang.empty() && lang != "auto") {
        try {
          cfg.locale = Locale::FromLanguageTag(lang);
        } catch (...) {
        }
      }
    }
    if (!(cfg.display_scale > 0.0F)) {
      cfg.display_scale = 1.0F;
    }
    return cfg;
  }

  std::optional<pk::PackageDisplayInfo> LookupCachedDisplay(const std::string& plugin_id,
      const std::string& digest) const {
    std::lock_guard lock(mutex);
    if (const auto it = display_cache.find(plugin_id); it != display_cache.end() && it->second.digest == digest) {
      return it->second.display;
    }
    return std::nullopt;
  }

  Task<void> RefreshDisplayInfosAsync(const std::shared_ptr<pk::PluginManager>& mgr, bool force = false) {
    if (!mgr) {
      co_return;
    }
    const ResourceConfiguration cfg = ResolveActiveResourceConfig();
    const std::string locale_tag(cfg.locale.LanguageTag());

    std::vector<pk::PluginInfo> listed;
    try {
      listed = mgr->ListPlugins();
    } catch (...) {
      co_return;
    }

    std::set<std::string> alive_ids;
    for (const auto& info : listed) {
      alive_ids.insert(info.package.id);
      bool up_to_date = false;
      if (!force) {
        std::lock_guard lock(mutex);
        if (const auto it = display_cache.find(info.package.id);
            it != display_cache.end() && it->second.digest == info.package.digest &&
            it->second.locale_tag == locale_tag && it->second.display_scale == cfg.display_scale) {
          up_to_date = true;
        }
      }
      if (up_to_date) {
        continue;
      }
      try {
        auto display = co_await mgr->GetPackageDisplayInfo(info.package.id, cfg);
        std::lock_guard lock(mutex);
        display_cache[info.package.id] = CachedDisplayInfo{
            .digest = info.package.digest,
            .locale_tag = locale_tag,
            .display_scale = cfg.display_scale,
            .display = std::move(display),
        };
      } catch (...) {
      }
    }

    {
      std::lock_guard lock(mutex);
      for (auto it = display_cache.begin(); it != display_cache.end();) {
        if (!alive_ids.contains(it->first)) {
          it = display_cache.erase(it);
        } else {
          ++it;
        }
      }
    }
    PublishSnapshot();
  }

  void SetBusy(bool value, std::string msg = {}) {
    {
      std::lock_guard lock(mutex);
      busy = value;
      if (!msg.empty()) {
        status_message = std::move(msg);
      }
    }
    PublishSnapshot();
  }

  void PublishSnapshot() {
    std::shared_ptr<pk::PluginManager> mgr;
    PluginManagerSnapshot snap;
    snap.supported = true;
    {
      std::lock_guard lock(mutex);
      mgr = manager;
      snap.ready = started && mgr != nullptr && !shutting_down;
      snap.busy = busy;
      snap.worker_available = worker_available;
      snap.profile_directory = profile_dir ? profile_dir->Path() : std::string{};
      snap.status_message = status_message;
      snap.revision = ++revision;
    }

    if (mgr && !shutting_down) {
      try {
        const auto listed = mgr->ListPlugins();
        snap.plugins.reserve(listed.size());
        for (const auto& info : listed) {
          IdePluginRecord rec;
          rec.id = info.package.id;
          rec.version = info.package.version;
          rec.digest = info.package.digest;
          auto meta = ExtractPluginDisplayMeta(info.package);
          rec.display_name = std::move(meta.display_name);
          rec.description = std::move(meta.description);
          rec.icon_id = std::move(meta.icon_id);
          if (auto display = LookupCachedDisplay(info.package.id, info.package.digest)) {
            if (!display->name.empty() &&
                (info.package.name.has_value() || rec.display_name == info.package.id)) {
              rec.display_name = std::move(display->name);
            }
            if (display->description && !display->description->empty()) {
              rec.description = std::move(*display->description);
            }
            if (display->icon) {
              rec.icon = std::move(display->icon);
            }
          }
          rec.bundled = (info.origin == pk::PluginOrigin::Bundled);
          rec.enabled = info.enabled;
          rec.mode = ToIdeMode(info.mode);
          rec.worker_pid = info.worker_pid;
          rec.has_pending_upgrade = info.pending_upgrade.has_value();
          rec.setting_count = info.package.settings_schema.size();
          rec.extensions.reserve(info.package.extensions.size());
          for (const auto& ext : info.package.extensions) {
            rec.extensions.push_back(IdePluginExtensionSummary{
                .point_id = ext.Point(),
                .metadata_json = ext.metadata_json.value_or(std::string{}),
            });
          }
          try {
            if (const auto diag = mgr->Diagnostics(info.package.id)) {
              rec.runtime_state = ToIdeState(diag->state);
              rec.restart_required = diag->restart_required;
              if (diag->last_failure && diag->last_failure->failure) {
                rec.last_error = diag->last_failure->failure->message;
              }
            }
          } catch (...) {
          }
          snap.plugins.push_back(std::move(rec));
        }
      } catch (...) {
      }
    }
    snapshot_cell.Set(std::move(snap));
  }

  void UnmountPlugin(const std::string& plugin_id, bool unregister_settings = true) {
    MountedPluginResources res;
    {
      std::lock_guard lock(mutex);
      const auto it = mounted.find(plugin_id);
      if (it == mounted.end()) {
        // Still clean up registries defensively in case of partial mount.
      } else {
        res = std::move(it->second);
        mounted.erase(it);
      }
    }

    // 1. Detach from IDE registries first so subscriptions and active views tear down cleanly.
    if (auto pm = services.projects.lock()) {
      (void)pm->UnregisterPlugin(plugin_id);
    }
    if (auto lm = services.languages.lock()) {
      (void)lm->UnregisterPlugin(plugin_id);
    }
    if (auto dm = services.debug.lock()) {
      (void)dm->UnregisterPlugin(plugin_id);
    }
    if (auto tm = services.testing.lock()) {
      (void)tm->UnregisterPlugin(plugin_id);
    }
    if (auto ptm = services.project_templates.lock()) {
      (void)ptm->UnregisterPlugin(plugin_id);
    }
    if (auto panels = services.panels.lock()) {
      for (const auto& p : res.panels) {
        (void)panels->UnregisterPanel(p.id);
      }
    }
    if (auto views = services.document_views.lock()) {
      for (const auto& v : res.doc_views) {
        (void)views->UnregisterView(v.id);
      }
    }
    res.setting_subscriptions.clear();
    if (unregister_settings) {
      if (auto settings = services.settings.lock()) {
        (void)settings->UnregisterPlugin(plugin_id);
      }
    }

    // 2. Release every ExtensionHandle before PluginKit disables/uninstalls/shuts down the plugin.
    for (auto& close_fn : res.handle_closers) {
      if (close_fn) {
        close_fn();
      }
    }
  }

  void UnmountAll() {
    std::vector<std::string> ids;
    {
      std::lock_guard lock(mutex);
      ids.reserve(mounted.size());
      for (const auto& [id, _] : mounted) {
        ids.push_back(id);
      }
    }
    for (const auto& id : ids) {
      UnmountPlugin(id, true);
    }
  }

  void MountPluginSettings(const std::shared_ptr<pk::PluginManager>& mgr, const pk::PluginInfo& info,
      const std::string& display_name, MountedPluginResources& out) {
    auto settings = services.settings.lock();
    if (!settings || info.package.settings_schema.empty()) {
      return;
    }

    pk::SettingsSnapshot snap;
    try {
      snap = mgr->GetSettings(info.package.id, ResolveActiveResourceConfig().locale);
    } catch (...) {
      return;
    }

    const std::string plugin_id = info.package.id;
    const std::string prefix = "plugin." + plugin_id + ".";
    std::int32_t order = 10;

    hydrating_settings.store(true);
    for (const auto& def : snap.schema) {
      const std::string full_id = prefix + def.key;
      SettingDescriptor desc;
      desc.id = full_id;
      desc.category = "Extensions";
      desc.subcategory = display_name;
      std::string title = ResolveManifestText(def.title);
      desc.title = title.empty() ? def.key : std::move(title);
      if (def.description) {
        desc.description = ResolveManifestText(*def.description);
      }
      desc.keywords = {plugin_id, display_name, def.key};
      desc.plugin_id = plugin_id;
      desc.order = order;
      order += 10;

      switch (def.type) {
        case pk::SettingType::Boolean:
          desc.kind = SettingKind::Bool;
          break;
        case pk::SettingType::Integer:
          desc.kind = SettingKind::Int;
          if (def.minimum && def.maximum && *def.maximum > *def.minimum) {
            desc.min_value = static_cast<double>(*def.minimum);
            desc.max_value = static_cast<double>(*def.maximum);
          }
          desc.step = 1.0;
          break;
        case pk::SettingType::String:
          desc.kind = SettingKind::String;
          break;
        case pk::SettingType::Enumeration:
          desc.kind = SettingKind::Enum;
          for (const auto& opt : def.options) {
            std::string label = ResolveManifestText(opt.title);
            if (label.empty()) {
              label = opt.value;
            }
            desc.enum_options.push_back(SettingEnumOption{.value = opt.value, .label = std::move(label)});
          }
          break;
      }
      if (auto def_val = FromPkSettingValue(def.default_value)) {
        desc.default_value = std::move(*def_val);
      }
      settings->Register(std::move(desc));

      if (const auto it = snap.effective.find(def.key); it != snap.effective.end()) {
        if (auto eff_val = FromPkSettingValue(it->second)) {
          (void)settings->Set(full_id, std::move(*eff_val));
        }
      }

      out.setting_types[def.key] = def.type;
      out.setting_defaults[def.key] = def.default_value;

      std::weak_ptr<Impl> weak_self = weak_from_this();
      const std::string key_copy = def.key;
      const pk::SettingType type_copy = def.type;
      const pk::SettingValue default_copy = def.default_value;
      out.setting_subscriptions.push_back(settings->Subscribe(
          full_id,
          [weak_self, plugin_id, key_copy, type_copy, default_copy](const std::string&, const SettingValue& new_val) {
            auto self = weak_self.lock();
            if (!self || self->hydrating_settings.load()) {
              return;
            }
            auto converted = ToPkSettingValue(new_val, type_copy);
            if (!converted) {
              return;
            }
            std::optional<TaskScope> scope;
            std::shared_ptr<pk::PluginManager> mgr_local;
            {
              std::lock_guard lock(self->mutex);
              scope = self->task_scope;
              mgr_local = self->manager;
            }
            if (!scope || !mgr_local) {
              return;
            }
            scope->Launch([self, mgr_local, plugin_id, key_copy, val = std::move(*converted),
                           default_copy]() mutable -> Task<void> {
              try {
                auto current = mgr_local->GetSettings(plugin_id);
                if (val == default_copy) {
                  current.overrides.erase(key_copy);
                } else {
                  current.overrides[key_copy] = std::move(val);
                }
                co_await mgr_local->SetSettingsAsync(plugin_id, current.revision, std::move(current.overrides));
                if (auto lm = self->services.languages.lock()) {
                  lm->RefreshAvailability();
                }
                if (auto wb = self->services.workbench.lock()) {
                  wb->SetStatusMessage("Saved setting for " + plugin_id + " (reload plugin to apply)", false);
                }
              } catch (const std::exception& ex) {
                if (auto wb = self->services.workbench.lock()) {
                  wb->SetStatusMessage("Failed to save plugin setting: " + std::string(ex.what()), true);
                }
              }
            });
          }
      ));
    }
    hydrating_settings.store(false);
  }

  /// Mounts one plugin's settings (always when installed) and its extension contributions (when enabled).
  /// Returns `true` if a `ProjectSystem` contribution was newly mounted.
  bool MountPlugin(const std::shared_ptr<pk::PluginManager>& mgr, const pk::PluginInfo& info) {
    const std::string& plugin_id = info.package.id;
    UnmountPlugin(plugin_id, true);

    auto meta = ExtractPluginDisplayMeta(info.package);
    std::string display_name = std::move(meta.display_name);
    std::optional<ImageVariant> package_icon;
    if (auto display = LookupCachedDisplay(info.package.id, info.package.digest)) {
      if (!display->name.empty() && (info.package.name.has_value() || display_name == info.package.id)) {
        display_name = std::move(display->name);
      }
      if (display->icon) {
        package_icon = std::move(display->icon);
      }
    }
    MountedPluginResources res;

    // Settings remain editable even while a plugin is disabled.
    MountPluginSettings(mgr, info, display_name, res);

    if (info.enabled) {
      std::optional<TaskScope> scope;
      std::shared_ptr<sdk::WorkbenchBridge> bridge;
      {
        std::lock_guard lock(mutex);
        scope = task_scope;
        bridge = workbench_bridge;
      }

      // 1. ProjectSystems
      if (auto pm = services.projects.lock()) {
        std::size_t idx = 0;
        for (const auto& candidate : mgr->ListExtensions(points.ProjectSystems())) {
          if (candidate.PluginId() != plugin_id) {
            continue;
          }
          const Json meta = ParseMetadataObject(candidate.metadata_json);
          const std::string fallback_id = idx == 0 ? plugin_id : (plugin_id + "#" + std::to_string(idx));
          ++idx;

          ProjectSystemDescriptor desc;
          desc.system_id = JsonString(meta, "system_id", fallback_id);
          desc.display_name = JsonString(meta, "display_name", display_name);
          desc.icon_id = JsonString(meta, "icon_id", "layers");
          desc.priority = meta.value("priority", 60);
          desc.plugin_id = plugin_id;
          desc.manifest_patterns = JsonStringArray(meta, "manifest_patterns");

          auto box = std::make_shared<HandleBox<sdk::ProjectSystem>>(
              mgr, points.ProjectSystems(), candidate, kProjectSystemTimeout);
          res.handle_closers.push_back([box] { box->Reset(); });
          auto adapter = std::make_shared<PluginProjectSystemAdapter>(box, services.projects, scope);
          pm->RegisterSystem(std::move(desc), std::move(adapter));
          res.contributed_project_system = true;
        }
      }

      // 2. LanguageProviders
      if (auto lm = services.languages.lock()) {
        std::size_t idx = 0;
        for (const auto& candidate : mgr->ListExtensions(points.LanguageProviders())) {
          if (candidate.PluginId() != plugin_id) {
            continue;
          }
          const Json meta = ParseMetadataObject(candidate.metadata_json);
          const std::string fallback_id = idx == 0 ? plugin_id : (plugin_id + "#" + std::to_string(idx));
          ++idx;

          sdk::LanguageDescriptor desc;
          desc.provider_id = JsonString(meta, "provider_id", fallback_id);
          desc.display_name = JsonString(meta, "display_name", display_name);
          desc.language_ids = JsonStringArray(meta, "language_ids");
          const std::string role_str = JsonString(meta, "role", "primary");
          desc.role = (role_str == "supplement" || role_str == "Supplement")
                          ? sdk::ProviderRole::Supplement
                          : sdk::ProviderRole::Primary;
          desc.priority = meta.value("priority", 70);
          desc.capabilities = meta.value("capabilities", std::uint64_t{
              sdk::LanguageCapabilities::kDiagnostics |
              sdk::LanguageCapabilities::kCompletion |
              sdk::LanguageCapabilities::kHover |
              sdk::LanguageCapabilities::kDefinition |
              sdk::LanguageCapabilities::kReferences |
              sdk::LanguageCapabilities::kRename |
              sdk::LanguageCapabilities::kDocumentSymbols |
              sdk::LanguageCapabilities::kCodeActions});
          desc.trigger_characters = JsonStringArray(meta, "trigger_characters");

          auto box = std::make_shared<HandleBox<sdk::LanguageProvider>>(
              mgr, points.LanguageProviders(), candidate, kLanguageProviderTimeout);
          res.handle_closers.push_back([box] { box->Reset(); });
          auto adapter = std::make_shared<PluginLanguageProviderAdapter>(box);
          auto probe = MakeExecutableAvailabilityProbe(services.settings, plugin_id, meta);
          lm->RegisterProvider(std::move(desc), std::move(adapter), plugin_id, std::move(probe));
        }

        // 2b. LspServerProviders (bridged onto host LspLanguageAdapter for zero double-IPC & full LSP 3.17 features)
        idx = 0;
        for (const auto& candidate : mgr->ListExtensions(points.LspServerProviders())) {
          if (candidate.PluginId() != plugin_id) {
            continue;
          }
          const Json meta = ParseMetadataObject(candidate.metadata_json);
          const std::string fallback_id = idx == 0 ? (plugin_id + ".lsp") : (plugin_id + ".lsp." + std::to_string(idx));
          ++idx;

          sdk::LanguageDescriptor desc;
          desc.provider_id = JsonString(meta, "provider_id", fallback_id);
          desc.display_name = JsonString(meta, "display_name", display_name);
          desc.language_ids = JsonStringArray(meta, "language_ids");
          const std::string role_str = JsonString(meta, "role", "primary");
          desc.role = (role_str == "supplement" || role_str == "Supplement")
                          ? sdk::ProviderRole::Supplement
                          : sdk::ProviderRole::Primary;
          desc.priority = meta.value("priority", 70);
          desc.capabilities = meta.value("capabilities", std::uint64_t{
              sdk::LanguageCapabilities::kDiagnostics |
              sdk::LanguageCapabilities::kCompletion |
              sdk::LanguageCapabilities::kHover |
              sdk::LanguageCapabilities::kDefinition |
              sdk::LanguageCapabilities::kReferences |
              sdk::LanguageCapabilities::kRename |
              sdk::LanguageCapabilities::kDocumentSymbols |
              sdk::LanguageCapabilities::kSemanticTokens |
              sdk::LanguageCapabilities::kCodeActions |
              sdk::LanguageCapabilities::kInlayHints |
              sdk::LanguageCapabilities::kFormatting |
              sdk::LanguageCapabilities::kDocumentHighlights |
              sdk::LanguageCapabilities::kSignatureHelp});
          desc.trigger_characters = JsonStringArray(meta, "trigger_characters");
          if (desc.trigger_characters.empty()) {
            desc.trigger_characters = {"."};
          }

          auto box = std::make_shared<HandleBox<sdk::LspServerProvider>>(
              mgr, points.LspServerProviders(), candidate, kLanguageProviderTimeout);
          res.handle_closers.push_back([box] { box->Reset(); });

          const std::string default_exe = JsonString(meta, "executable");
          const std::string setting_key = JsonString(meta, "executable_setting_key");
          const std::string full_setting_id =
              setting_key.empty() ? std::string{} : ("plugin." + plugin_id + "." + setting_key);
          const std::string log_channel = desc.display_name;
          auto weak_settings = services.settings;
          auto weak_wb = services.workbench;

          auto adapter = std::make_shared<LspLanguageAdapter>(LspServerConfig{
              .provider_id = desc.provider_id,
              .display_name = desc.display_name,
              .executable = default_exe,
              .base_arguments = JsonStringArray(meta, "base_arguments"),
              .resolve_executable =
                  [weak_settings, full_setting_id]() -> std::string {
                    if (!full_setting_id.empty()) {
                      if (auto s = weak_settings.lock()) {
                        return s->GetString(full_setting_id, "");
                      }
                    }
                    return {};
                  },
              .resolve_launch_spec_async =
                  [box](const sdk::LanguageWorkspaceEnv& env) -> Task<std::optional<sdk::LspLaunchSpec>> {
                    co_return co_await box->Acquire().ResolveLaunchSpecAsync(env);
                  },
              .trigger_characters = desc.trigger_characters,
              .request_timeout_ms = meta.value("request_timeout_ms", std::int64_t{10000}),
              .log_callback =
                  [weak_wb, log_channel](std::string_view line, bool is_err) {
                    if (auto wb = weak_wb.lock()) {
                      wb->AppendOutput(log_channel, std::string(line), is_err);
                    }
                  },
          });

          auto probe = MakeExecutableAvailabilityProbe(services.settings, plugin_id, meta);
          lm->RegisterProvider(std::move(desc), std::move(adapter), plugin_id, std::move(probe));
        }
      }

      // 3. DebugProviders
      if (auto dm = services.debug.lock()) {
        std::size_t idx = 0;
        for (const auto& candidate : mgr->ListExtensions(points.DebugProviders())) {
          if (candidate.PluginId() != plugin_id) {
            continue;
          }
          const Json meta = ParseMetadataObject(candidate.metadata_json);
          const std::string fallback_id = idx == 0 ? plugin_id : (plugin_id + "#" + std::to_string(idx));
          ++idx;

          DebugProviderDescriptor desc;
          desc.provider_id = JsonString(meta, "provider_id", fallback_id);
          desc.display_name = JsonString(meta, "display_name", display_name);
          desc.adapter_ids = JsonStringArray(meta, "adapter_ids");
          desc.priority = meta.value("priority", 60);
          desc.plugin_id = plugin_id;

          auto box = std::make_shared<HandleBox<sdk::DebugProvider>>(
              mgr, points.DebugProviders(), candidate, kDebugProviderTimeout);
          res.handle_closers.push_back([box] { box->Reset(); });
          auto adapter = std::make_shared<PluginDebugProviderAdapter>(box);
          dm->RegisterProvider(std::move(desc), std::move(adapter));
        }
      }

      // 3b. TestProviders
      if (auto tm = services.testing.lock()) {
        std::size_t idx = 0;
        for (const auto& candidate : mgr->ListExtensions(points.TestProviders())) {
          if (candidate.PluginId() != plugin_id) {
            continue;
          }
          const Json meta = ParseMetadataObject(candidate.metadata_json);
          const std::string fallback_id = idx == 0 ? plugin_id : (plugin_id + "#" + std::to_string(idx));
          ++idx;

          TestProviderDescriptor desc;
          desc.provider_id = JsonString(meta, "provider_id", fallback_id);
          desc.display_name = JsonString(meta, "display_name", display_name);
          desc.priority = meta.value("priority", 60);
          desc.plugin_id = plugin_id;

          auto box = std::make_shared<HandleBox<sdk::TestProvider>>(
              mgr, points.TestProviders(), candidate, kTestProviderTimeout);
          res.handle_closers.push_back([box] { box->Reset(); });
          auto adapter = std::make_shared<PluginTestProviderAdapter>(box, services.testing, scope);
          tm->RegisterProvider(std::move(desc), std::move(adapter));
          res.contributed_project_system = true;
        }
      }

      // 3c. ProjectTemplateProviders
      if (auto ptm = services.project_templates.lock()) {
        std::size_t idx = 0;
        for (const auto& candidate : mgr->ListExtensions(points.ProjectTemplateProviders())) {
          if (candidate.PluginId() != plugin_id) {
            continue;
          }
          const Json meta = ParseMetadataObject(candidate.metadata_json);
          const std::string fallback_id = idx == 0 ? plugin_id : (plugin_id + "#" + std::to_string(idx));
          ++idx;

          ProjectTemplateProviderDescriptor desc;
          desc.provider_id = JsonString(meta, "provider_id", fallback_id);
          desc.display_name = JsonString(meta, "display_name", display_name);
          desc.priority = meta.value("priority", 60);
          desc.plugin_id = plugin_id;
          desc.plugin_icon = package_icon;

          auto box = std::make_shared<HandleBox<sdk::ProjectTemplateProvider>>(
              mgr, points.ProjectTemplateProviders(), candidate, kProjectTemplateTimeout);
          res.handle_closers.push_back([box] { box->Reset(); });
          auto adapter = std::make_shared<PluginProjectTemplateProviderAdapter>(box, services.project_templates, scope);
          ptm->RegisterProvider(std::move(desc), std::move(adapter));
        }
      }

      // 4. ToolPanelProviders
      if (auto panels = services.panels.lock()) {
        std::size_t idx = 0;
        for (const auto& candidate : mgr->ListExtensions(points.ToolPanelProviders())) {
          if (candidate.PluginId() != plugin_id) {
            continue;
          }
          const Json meta = ParseMetadataObject(candidate.metadata_json);
          const std::string fallback_id = plugin_id + ".panel." + std::to_string(idx++);

          const std::string explicit_title = JsonString(meta, "title");
          const bool uses_package_name = explicit_title.empty();
          const bool uses_package_icon = meta.value("use_plugin_icon", !meta.contains("icon_id"));

          PanelDescriptor desc;
          desc.id = JsonString(meta, "id", fallback_id);
          desc.title = uses_package_name ? display_name : explicit_title;
          desc.icon_id = JsonString(meta, "icon_id", "package");
          if (uses_package_icon) {
            desc.icon = package_icon;
          }
          desc.preferred_zone = ParsePanelZone(JsonString(meta, "preferred_zone", "bottom"), PanelZone::Bottom);
          desc.default_visible = meta.value("default_visible", false);
          desc.preferred_extent_dp = meta.value("preferred_extent_dp", 260);
          desc.order = meta.value("order", 150);
          const std::string rail_sec = JsonString(meta, "rail_section", "primary");
          desc.rail_section = (rail_sec == "utility" || rail_sec == "Utility" || rail_sec == "bottom")
                                  ? PanelRailSection::Utility
                                  : PanelRailSection::Primary;
          const auto allowed = JsonStringArray(meta, "allowed_zones");
          if (!allowed.empty()) {
            desc.allowed_zones.clear();
            for (const auto& z : allowed) {
              desc.allowed_zones.push_back(ParsePanelZone(z, desc.preferred_zone));
            }
          }

          auto box = std::make_shared<HandleBox<sdk::ToolPanelProvider>>(
              mgr, points.ToolPanelProviders(), candidate, kUiProviderTimeout);
          res.handle_closers.push_back([box] { box->Reset(); });
          const std::string panel_id = desc.id;
          res.panels.push_back(MountedPanelMeta{
              .id = panel_id,
              .uses_package_name = uses_package_name,
              .uses_package_icon = uses_package_icon,
          });
          panels->RegisterPanel(
              std::move(desc),
              [box, panel_id, bridge](const std::shared_ptr<IdeRuntime>&) {
                return MountedPluginToolPanelView(box, panel_id, bridge);
              }
          );
        }
      }

      // 5. DocumentViewProviders
      if (auto views = services.document_views.lock()) {
        std::size_t idx = 0;
        for (const auto& candidate : mgr->ListExtensions(points.DocumentViewProviders())) {
          if (candidate.PluginId() != plugin_id) {
            continue;
          }
          const Json meta = ParseMetadataObject(candidate.metadata_json);
          const std::string fallback_id = plugin_id + ".viewer." + std::to_string(idx++);
          const std::string explicit_title = JsonString(meta, "title");
          const bool uses_package_name = explicit_title.empty();
          const bool uses_package_icon = meta.value("use_plugin_icon", !meta.contains("icon_id"));

          DocumentViewDescriptor desc;
          desc.id = JsonString(meta, "id", fallback_id);
          desc.title = uses_package_name ? display_name : explicit_title;
          desc.icon_id = JsonString(meta, "icon_id");
          if (uses_package_icon) {
            desc.icon = package_icon;
          }
          desc.extensions = JsonStringArray(meta, "extensions");
          desc.schemes = JsonStringArray(meta, "schemes");
          desc.supports_split = meta.value("supports_split", true);
          desc.priority = meta.value("priority", 50);

          auto box = std::make_shared<HandleBox<sdk::DocumentViewProvider>>(
              mgr, points.DocumentViewProviders(), candidate, kUiProviderTimeout);
          res.handle_closers.push_back([box] { box->Reset(); });
          res.doc_views.push_back(MountedDocViewMeta{
              .id = desc.id,
              .uses_package_name = uses_package_name,
              .uses_package_icon = uses_package_icon,
          });
          views->RegisterView(
              std::move(desc),
              [box, bridge](const std::shared_ptr<IdeRuntime>&, const std::string& uri) {
                return MountedPluginDocumentView(box, uri, bridge);
              }
          );
        }
      }
    }

    const bool has_project_system = res.contributed_project_system;
    {
      std::lock_guard lock(mutex);
      mounted[plugin_id] = std::move(res);
    }
    return has_project_system;
  }

  Task<void> SyncBundledPluginsAsync(const std::shared_ptr<pk::PluginManager>& mgr) {
#if HPK_PLATFORM_IOS
    (void)mgr;
    co_return;
#else
    std::optional<File> explicit_dir;
    PluginExecutionMode preferred_mode = PluginExecutionMode::InProcess;
    bool has_worker = false;
    {
      std::lock_guard lock(mutex);
      explicit_dir = explicit_bundled_dir;
      preferred_mode = bundled_default_mode;
      has_worker = worker_available;
    }

    const auto bundled_dir = ResolveBundledPluginsDirectory(explicit_dir);
    if (!bundled_dir) {
      co_return;
    }

    pk::BundledOptions opts;
    opts.modes.clear();
    if (preferred_mode == PluginExecutionMode::InProcess) {
      opts.modes.push_back(pk::ExecutionMode::InProcess);
      if (has_worker) {
        opts.modes.push_back(pk::ExecutionMode::WorkerProcess);
      }
    } else {
      if (has_worker) {
        opts.modes.push_back(pk::ExecutionMode::WorkerProcess);
      }
      opts.modes.push_back(pk::ExecutionMode::InProcess);
    }

    try {
      const auto results = co_await mgr->SyncBundledPackages(File(bundled_dir->string()), std::move(opts));
      if (auto wb = services.workbench.lock()) {
        for (const auto& r : results) {
          if (r.status == pk::BundledStatus::Failed) {
            wb->AppendOutput("Plugins", "Bundled plugin sync failed (" + r.plugin_id + "): " + r.message, true);
          } else if (r.status == pk::BundledStatus::RestartRequired) {
            wb->AppendOutput("Plugins", "Bundled plugin update deferred until restart (" + r.plugin_id + ")", false);
          }
        }
      }
    } catch (const std::exception& ex) {
      if (auto wb = services.workbench.lock()) {
        wb->AppendOutput("Plugins", "Bundled plugin sync warning: " + std::string(ex.what()), true);
      }
    }
#endif
  }

  void TriggerProjectResyncIfOpen() {
    auto ws = services.workspace.lock();
    auto pm = services.projects.lock();
    auto tm = services.testing.lock();
    auto cmds = services.commands.lock();
    std::optional<TaskScope> scope;
    {
      std::lock_guard lock(mutex);
      scope = task_scope;
    }
    if (!ws || !pm || !scope) {
      return;
    }
    if (ws->Snapshot().active_folder_uri.empty()) {
      return;
    }
    try {
      scope->Launch([pm, tm, cmds]() -> Task<void> {
        auto detected = co_await pm->ProbeAndSyncWorkspaceAsync();
        if (cmds) {
          cmds->SetContext("hasProjects", !detected.empty());
        }
        if (tm && !tm->RegisteredProviders().empty()) {
          (void)co_await tm->DiscoverAllAsync();
        }
      });
    } catch (const std::logic_error&) {
      // Application TaskScope is already closed during shutdown.
    }
  }
};

bool IdePluginManager::IsSupported() noexcept { return true; }

IdePluginManager::IdePluginManager(PluginHostServices services)
    : impl_(std::make_shared<Impl>(std::move(services))) {}

IdePluginManager::~IdePluginManager() {
  if (!impl_) {
    return;
  }
  std::shared_ptr<pk::PluginManager> mgr;
  pk::PluginEventSubscription ev_sub;
  IdeSubscription lang_sub;
  {
    std::lock_guard lock(impl_->mutex);
    impl_->shutting_down = true;
    impl_->started = false;
    ev_sub = std::move(impl_->event_sub);
    lang_sub = std::move(impl_->lang_sub);
    impl_->display_cache.clear();
    mgr = std::move(impl_->manager);
  }
  // Drop subscriptions before tearing down contributions or workers so no callback
  // can re-enter PublishSnapshot() or lock impl_->mutex while PluginManager shuts down.
  try {
    ev_sub = {};
    lang_sub = {};
  } catch (...) {
  }
  try {
    impl_->UnmountAll();
  } catch (...) {
  }
  // Destroy PluginManager outside impl_->mutex so synchronous worker shutdown cannot deadlock.
  try {
    mgr.reset();
  } catch (...) {
  }
}

Task<IoResult<void>> IdePluginManager::StartAsync() {
  std::optional<File> profile_dir;
  std::optional<File> worker_exe;
  std::optional<TaskScope> scope;
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->started && impl_->manager) {
      co_return IoResult<void>::Success();
    }
    profile_dir = impl_->profile_dir;
    worker_exe = impl_->explicit_worker_exe;
    scope = impl_->task_scope;
  }
  if (!scope) {
    co_return IoResult<void>::Failure({IoErrorCode::Io, "Plugin manager requires a bound TaskScope"});
  }
  if (!profile_dir) {
    co_return IoResult<void>::Failure({IoErrorCode::Io, "Plugin manager has no profile directory"});
  }

  try {
    (void)co_await profile_dir->CreateDirectoriesAsync();
    const auto runtime_desc = ResolveDefaultRuntimeDesc(worker_exe);
    auto mgr = std::make_shared<pk::PluginManager>(*profile_dir, runtime_desc, *scope);

    mgr->RegisterExtensionPoint(impl_->points.ProjectSystems());
    mgr->RegisterExtensionPoint(impl_->points.LanguageProviders());
    mgr->RegisterExtensionPoint(impl_->points.LspServerProviders());
    mgr->RegisterExtensionPoint(impl_->points.DebugProviders());
    mgr->RegisterExtensionPoint(impl_->points.TestProviders());
    mgr->RegisterExtensionPoint(impl_->points.ProjectTemplateProviders());
    mgr->RegisterExtensionPoint(impl_->points.ToolPanelProviders());
    mgr->RegisterExtensionPoint(impl_->points.DocumentViewProviders());

    auto bridge = std::make_shared<IdeWorkbenchBridge>(impl_->services);

    std::weak_ptr<Impl> weak_impl = impl_;
    auto sub = mgr->SubscribeEvents([weak_impl](const pk::PluginEvent& ev) {
      auto self = weak_impl.lock();
      if (!self) {
        return;
      }
      {
        std::lock_guard lock(self->mutex);
        if (self->shutting_down) {
          return;
        }
      }
      if (ev.failure && !ev.failure->message.empty()) {
        if (auto wb = self->services.workbench.lock()) {
          wb->AppendOutput("Plugins", ev.package.id + ": " + ev.failure->message, true);
        }
      }
      self->PublishSnapshot();
    });

    {
      std::lock_guard lock(impl_->mutex);
      impl_->manager = mgr;
      impl_->event_sub = std::move(sub);
      impl_->workbench_bridge = std::move(bridge);
      impl_->worker_available = runtime_desc.has_value();
      impl_->started = true;
      impl_->shutting_down = false;
      impl_->status_message.clear();
    }

    if (auto settings = impl_->services.settings.lock()) {
      auto lsub = settings->Subscribe(
          "appearance.language",
          [weak_impl](const std::string&, const SettingValue&) {
            auto self = weak_impl.lock();
            if (!self) {
              return;
            }
            std::optional<TaskScope> scope_local;
            std::shared_ptr<pk::PluginManager> mgr_local;
            {
              std::lock_guard lock(self->mutex);
              if (self->shutting_down) {
                return;
              }
              scope_local = self->task_scope;
              mgr_local = self->manager;
            }
            if (!scope_local || !mgr_local) {
              return;
            }
            scope_local->Launch([self, mgr_local]() -> Task<void> {
              co_await self->RefreshDisplayInfosAsync(mgr_local, true);
              // Re-register localized setting titles/descriptions and refresh panel/view titles & icons.
              try {
                auto panels = self->services.panels.lock();
                auto views = self->services.document_views.lock();
                for (const auto& info : mgr_local->ListPlugins()) {
                  std::string localized_name = ExtractPluginDisplayMeta(info.package).display_name;
                  std::optional<ImageVariant> refreshed_icon;
                  if (auto display = self->LookupCachedDisplay(info.package.id, info.package.digest)) {
                    if (!display->name.empty() &&
                        (info.package.name.has_value() || localized_name == info.package.id)) {
                      localized_name = std::move(display->name);
                    }
                    if (display->icon) {
                      refreshed_icon = std::move(display->icon);
                    }
                  }
                  MountedPluginResources updated_settings;
                  self->MountPluginSettings(mgr_local, info, localized_name, updated_settings);
                  std::vector<MountedPanelMeta> panel_metas;
                  std::vector<MountedDocViewMeta> view_metas;
                  {
                    std::lock_guard lock(self->mutex);
                    if (const auto it = self->mounted.find(info.package.id); it != self->mounted.end()) {
                      it->second.setting_types = std::move(updated_settings.setting_types);
                      it->second.setting_defaults = std::move(updated_settings.setting_defaults);
                      it->second.setting_subscriptions = std::move(updated_settings.setting_subscriptions);
                      panel_metas = it->second.panels;
                      view_metas = it->second.doc_views;
                    }
                  }
                  if (panels) {
                    for (const auto& pm : panel_metas) {
                      if (pm.uses_package_name || pm.uses_package_icon) {
                        (void)detail::WorkbenchInternal::UpdatePanelPresentation(
                            *panels,
                            pm.id,
                            pm.uses_package_name ? localized_name : std::string{},
                            pm.uses_package_icon ? refreshed_icon : std::nullopt
                        );
                      }
                    }
                  }
                  if (views) {
                    for (const auto& vm : view_metas) {
                      if (vm.uses_package_name || vm.uses_package_icon) {
                        (void)detail::WorkbenchInternal::UpdateViewPresentation(
                            *views,
                            vm.id,
                            vm.uses_package_name ? localized_name : std::string{},
                            vm.uses_package_icon ? refreshed_icon : std::nullopt
                        );
                      }
                    }
                  }
                }
              } catch (...) {
              }
            });
          }
      );
      std::lock_guard lock(impl_->mutex);
      impl_->lang_sub = std::move(lsub);
    }

    // Synchronize host-bundled packages first (before applying pending user upgrades or creating extensions),
    // matching Lib-PluginKit's documented startup sequence.
    co_await impl_->SyncBundledPluginsAsync(mgr);

    // Apply any in-process upgrades staged in a previous host session before mounting contributions.
    try {
      const auto changes = co_await mgr->ApplyPendingChanges();
      for (const auto& change : changes) {
        if (change.error) {
          if (auto wb = impl_->services.workbench.lock()) {
            wb->AppendOutput("Plugins", "Pending upgrade failed for " + change.plugin_id + ": " + change.message, true);
          }
        }
      }
    } catch (const std::exception& ex) {
      if (auto wb = impl_->services.workbench.lock()) {
        wb->AppendOutput("Plugins", "ApplyPendingChanges warning: " + std::string(ex.what()), true);
      }
    }

    // Resolve localized package display names, descriptions, and icons before mounting settings/contributions.
    co_await impl_->RefreshDisplayInfosAsync(mgr, true);

    bool any_project_system = false;
    for (const auto& info : mgr->ListPlugins()) {
      if (impl_->MountPlugin(mgr, info)) {
        any_project_system = true;
      }
    }

    impl_->PublishSnapshot();
    if (any_project_system) {
      impl_->TriggerProjectResyncIfOpen();
    }
    co_return IoResult<void>::Success();
  } catch (const std::exception& ex) {
    {
      std::lock_guard lock(impl_->mutex);
      impl_->status_message = ex.what();
    }
    impl_->PublishSnapshot();
    co_return IoResult<void>::Failure({IoErrorCode::Io, ex.what()});
  }
}

Task<void> IdePluginManager::ShutdownAsync() {
  std::shared_ptr<pk::PluginManager> mgr;
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->shutting_down) {
      co_return;
    }
    impl_->shutting_down = true;
    impl_->started = false;
    impl_->event_sub = {};
    impl_->lang_sub = {};
    impl_->display_cache.clear();
    mgr = std::move(impl_->manager);
  }

  impl_->UnmountAll();
  if (mgr) {
    try {
      co_await mgr->Shutdown();
    } catch (...) {
    }
  }
  impl_->PublishSnapshot();
}

Task<IoResult<IdePluginInspection>> IdePluginManager::InspectPackageAsync(std::string source_path) {
  std::shared_ptr<pk::PluginManager> mgr;
  {
    std::lock_guard lock(impl_->mutex);
    mgr = impl_->manager;
  }
  if (!mgr) {
    co_return IoResult<IdePluginInspection>::Failure({IoErrorCode::Unsupported, "Plugin host is not started"});
  }
#if HPK_PLATFORM_IOS
  (void)source_path;
  co_return IoResult<IdePluginInspection>::Failure(
      {IoErrorCode::Unsupported, "Local path inspection is unavailable on iOS; use system App Extensions"});
#else
  impl_->SetBusy(true, "Inspecting plugin package...");
  try {
    const File source_file(source_path);
    const auto cfg = impl_->ResolveActiveResourceConfig();
    const auto inspected = co_await mgr->InspectPackage(source_file, cfg);

    IdePluginInspection out;
    out.source_path = source_path;
    out.plugin_id = inspected.package.id;
    out.version = inspected.package.version;
    auto meta = ExtractPluginDisplayMeta(inspected.package);
    out.display_name = std::move(meta.display_name);
    out.description = std::move(meta.description);
    out.icon_id = std::move(meta.icon_id);
    if (inspected.display) {
      if (!inspected.display->name.empty() &&
          (inspected.package.name.has_value() || out.display_name == inspected.package.id)) {
        out.display_name = inspected.display->name;
      }
      if (inspected.display->description && !inspected.display->description->empty()) {
        out.description = *inspected.display->description;
      }
      if (inspected.display->icon) {
        out.icon = inspected.display->icon;
      }
    }
    out.target = inspected.target;
    out.digest = inspected.package.digest;
    if (inspected.approval) {
      out.bundle_digest = inspected.approval->bundle_digest;
    }
    for (const auto m : inspected.package.execution_modes) {
      out.supported_modes.push_back(ToIdeMode(m));
    }
    out.setting_count = inspected.package.settings_schema.size();
    for (const auto& ext : inspected.package.extensions) {
      out.extensions.push_back(IdePluginExtensionSummary{
          .point_id = ext.Point(),
          .metadata_json = ext.metadata_json.value_or(std::string{}),
      });
    }
    if (inspected.verification) {
      out.verified = inspected.verification->accepted;
      out.verification_message = inspected.verification->message;
    } else {
      out.verified = inspected.approval.has_value();
    }

    for (const auto& existing : mgr->ListPlugins()) {
      if (existing.package.id == out.plugin_id) {
        out.already_installed = true;
        out.installed_version = existing.package.version;
        out.installed_digest = existing.package.digest;
        break;
      }
    }

    impl_->SetBusy(false, {});
    co_return IoResult<IdePluginInspection>::Success(std::move(out));
  } catch (const std::exception& ex) {
    impl_->SetBusy(false, ex.what());
    co_return IoResult<IdePluginInspection>::Failure({IoErrorCode::Io, ex.what()});
  }
#endif
}

Task<IoResult<IdePluginInspection>> IdePluginManager::InspectFileReferenceAsync(FileReference reference) {
#if HPK_PLATFORM_IOS
  (void)reference;
  co_return IoResult<IdePluginInspection>::Failure(
      {IoErrorCode::Unsupported, "FilePicker plugin staging is unavailable on iOS"});
#else
  std::optional<File> profile_dir;
  {
    std::lock_guard lock(impl_->mutex);
    profile_dir = impl_->profile_dir;
  }
  if (!profile_dir) {
    co_return IoResult<IdePluginInspection>::Failure({IoErrorCode::Unsupported, "Plugin host is not initialized"});
  }

  impl_->SetBusy(true, "Preparing selected plugin...");
  try {
    const File staging = profile_dir->Child(".staging");
    (void)co_await staging.DeleteRecursivelyAsync();
    if (!co_await staging.CreateDirectoriesAsync()) {
      impl_->SetBusy(false, "Could not create plugin staging directory");
      co_return IoResult<IdePluginInspection>::Failure({IoErrorCode::Io, "Could not create plugin staging directory"});
    }

    File staged_source = staging;
    if (reference.Type() == FileType::Directory) {
      auto copied = co_await reference.CopyDirectoryContentsToAsync(staging);
      if (!copied.Succeeded()) {
        impl_->SetBusy(false, copied.Error().message);
        co_return IoResult<IdePluginInspection>::Failure(copied.Error());
      }
    } else {
      const std::string filename = reference.Name().empty() ? std::string("plugin.hpk") : reference.Name();
      staged_source = staging.Child(filename);
      if (!co_await reference.ImportToAsync(staged_source)) {
        impl_->SetBusy(false, "Could not import plugin bundle");
        co_return IoResult<IdePluginInspection>::Failure({IoErrorCode::Io, "Could not import plugin bundle"});
      }
    }

    co_return co_await InspectPackageAsync(staged_source.Path());
  } catch (const std::exception& ex) {
    impl_->SetBusy(false, ex.what());
    co_return IoResult<IdePluginInspection>::Failure({IoErrorCode::Io, ex.what()});
  }
#endif
}

Task<IoResult<void>> IdePluginManager::InstallPackageAsync(const IdePluginInspection& inspection,
    PluginExecutionMode mode) {
  std::shared_ptr<pk::PluginManager> mgr;
  {
    std::lock_guard lock(impl_->mutex);
    mgr = impl_->manager;
  }
  if (!mgr) {
    co_return IoResult<void>::Failure({IoErrorCode::Unsupported, "Plugin host is not started"});
  }
#if HPK_PLATFORM_IOS
  (void)inspection;
  (void)mode;
  co_return IoResult<void>::Failure(
      {IoErrorCode::Unsupported, "Local path installation is unavailable on iOS"});
#else
  if (!inspection.verified || inspection.digest.empty() || inspection.source_path.empty()) {
    co_return IoResult<void>::Failure({IoErrorCode::Io, "Plugin inspection is invalid or rejected"});
  }

  impl_->SetBusy(true, "Installing " + inspection.display_name + "...");
  try {
    pk::PackageApproval approval;
    approval.digest = inspection.digest;
    approval.bundle_digest = inspection.bundle_digest;

    pk::InstallOptions options;
    options.mode = ToPkMode(mode);

    co_await mgr->InstallPackage(File(inspection.source_path), std::move(approval), std::move(options));
    co_await impl_->RefreshDisplayInfosAsync(mgr);

    bool mounted_project_system = false;
    for (const auto& info : mgr->ListPlugins()) {
      if (info.package.id == inspection.plugin_id) {
        mounted_project_system = impl_->MountPlugin(mgr, info);
        break;
      }
    }

    impl_->SetBusy(false, "Installed " + inspection.display_name + " " + inspection.version);
    if (mounted_project_system) {
      impl_->TriggerProjectResyncIfOpen();
    }
    co_return IoResult<void>::Success();
  } catch (const std::exception& ex) {
    impl_->SetBusy(false, ex.what());
    co_return IoResult<void>::Failure({IoErrorCode::Io, ex.what()});
  }
#endif
}

Task<IoResult<bool>> IdePluginManager::UpgradePackageAsync(const IdePluginInspection& inspection) {
  std::shared_ptr<pk::PluginManager> mgr;
  {
    std::lock_guard lock(impl_->mutex);
    mgr = impl_->manager;
  }
  if (!mgr) {
    co_return IoResult<bool>::Failure({IoErrorCode::Unsupported, "Plugin host is not started"});
  }
#if HPK_PLATFORM_IOS
  (void)inspection;
  co_return IoResult<bool>::Failure({IoErrorCode::Unsupported, "Local path upgrade is unavailable on iOS"});
#else
  if (!inspection.already_installed || inspection.installed_digest.empty() || inspection.digest.empty()) {
    co_return IoResult<bool>::Failure({IoErrorCode::Io, "Target plugin is not currently installed"});
  }

  impl_->SetBusy(true, "Upgrading " + inspection.display_name + "...");
  // Release active handles cleanly before upgrading the plugin.
  impl_->UnmountPlugin(inspection.plugin_id, false);

  try {
    pk::UpgradeApproval approval;
    approval.expected_digest = inspection.installed_digest;
    approval.replacement.digest = inspection.digest;
    approval.replacement.bundle_digest = inspection.bundle_digest;

    const auto status = co_await mgr->UpgradePackage(File(inspection.source_path), std::move(approval));
    const bool applied_live = (status == pk::UpgradeStatus::Applied);
    co_await impl_->RefreshDisplayInfosAsync(mgr);

    bool mounted_project_system = false;
    for (const auto& info : mgr->ListPlugins()) {
      if (info.package.id == inspection.plugin_id) {
        mounted_project_system = impl_->MountPlugin(mgr, info);
        break;
      }
    }

    impl_->SetBusy(
        false,
        applied_live ? ("Upgraded " + inspection.display_name + " to " + inspection.version)
                     : ("Upgrade staged for " + inspection.display_name + " (restart required)")
    );
    if (applied_live && mounted_project_system) {
      impl_->TriggerProjectResyncIfOpen();
    }
    co_return IoResult<bool>::Success(applied_live);
  } catch (const std::exception& ex) {
    // Re-mount the previous snapshot if upgrade failed so the IDE stays consistent.
    for (const auto& info : mgr->ListPlugins()) {
      if (info.package.id == inspection.plugin_id) {
        (void)impl_->MountPlugin(mgr, info);
        break;
      }
    }
    impl_->SetBusy(false, ex.what());
    co_return IoResult<bool>::Failure({IoErrorCode::Io, ex.what()});
  }
#endif
}

Task<IoResult<void>> IdePluginManager::SetPluginEnabledAsync(std::string plugin_id, bool enabled) {
  std::shared_ptr<pk::PluginManager> mgr;
  {
    std::lock_guard lock(impl_->mutex);
    mgr = impl_->manager;
  }
  if (!mgr) {
    co_return IoResult<void>::Failure({IoErrorCode::Unsupported, "Plugin host is not started"});
  }

  impl_->SetBusy(true, (enabled ? "Enabling " : "Disabling ") + plugin_id + "...");
  if (!enabled) {
    impl_->UnmountPlugin(plugin_id, false);
  }

  try {
    co_await mgr->SetEnabled(plugin_id, enabled);

    bool mounted_project_system = false;
    for (const auto& info : mgr->ListPlugins()) {
      if (info.package.id == plugin_id) {
        mounted_project_system = impl_->MountPlugin(mgr, info);
        break;
      }
    }

    impl_->SetBusy(false, (enabled ? "Enabled " : "Disabled ") + plugin_id);
    if (enabled && mounted_project_system) {
      impl_->TriggerProjectResyncIfOpen();
    }
    co_return IoResult<void>::Success();
  } catch (const std::exception& ex) {
    impl_->SetBusy(false, ex.what());
    co_return IoResult<void>::Failure({IoErrorCode::Io, ex.what()});
  }
}

Task<IoResult<void>> IdePluginManager::ReloadPluginAsync(std::string plugin_id) {
  auto disabled = co_await SetPluginEnabledAsync(plugin_id, false);
  if (!disabled.Succeeded()) {
    co_return disabled;
  }
  co_return co_await SetPluginEnabledAsync(std::move(plugin_id), true);
}

Task<IoResult<void>> IdePluginManager::UninstallPackageAsync(std::string plugin_id, bool delete_data) {
  std::shared_ptr<pk::PluginManager> mgr;
  {
    std::lock_guard lock(impl_->mutex);
    mgr = impl_->manager;
  }
  if (!mgr) {
    co_return IoResult<void>::Failure({IoErrorCode::Unsupported, "Plugin host is not started"});
  }

  std::string digest;
  bool is_bundled = false;
  for (const auto& info : mgr->ListPlugins()) {
    if (info.package.id == plugin_id) {
      digest = info.package.digest;
      is_bundled = (info.origin == pk::PluginOrigin::Bundled);
      break;
    }
  }
  if (digest.empty()) {
    co_return IoResult<void>::Failure({IoErrorCode::NotFound, "Plugin is not installed: " + plugin_id});
  }
  if (is_bundled) {
    co_return IoResult<void>::Failure(
        {IoErrorCode::Unsupported, "Built-in extensions cannot be removed; disable them instead"});
  }

  impl_->SetBusy(true, "Uninstalling " + plugin_id + "...");
  impl_->UnmountPlugin(plugin_id, true);

  try {
    const auto policy = delete_data ? pk::PluginDataPolicy::Delete : pk::PluginDataPolicy::Keep;
    (void)co_await mgr->UninstallPackage(plugin_id, digest, policy);
    {
      std::lock_guard lock(impl_->mutex);
      impl_->display_cache.erase(plugin_id);
    }
    impl_->SetBusy(false, "Uninstalled " + plugin_id);
    co_return IoResult<void>::Success();
  } catch (const pk::Error& ex) {
    impl_->SetBusy(false, ex.what());
    const IoErrorCode code = ex.Code() == pk::ErrorCode::BundledPlugin ? IoErrorCode::Unsupported : IoErrorCode::Io;
    co_return IoResult<void>::Failure({code, ex.what()});
  } catch (const std::exception& ex) {
    impl_->SetBusy(false, ex.what());
    co_return IoResult<void>::Failure({IoErrorCode::Io, ex.what()});
  }
}

void detail::PluginInternal::RefreshSnapshot(IdePluginManager& plugins) { plugins.impl_->PublishSnapshot(); }

std::string IdePluginManager::ProfileDirectory() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->profile_dir ? impl_->profile_dir->Path() : std::string{};
}

std::string IdePluginManager::ExtensionPointNamespace() const {
  return impl_->points.ns;
}

PluginManagerSnapshot IdePluginManager::Snapshot() const { return impl_->snapshot_cell.Get(); }

State<PluginManagerSnapshot> IdePluginManager::ObservableSnapshot() const {
  return impl_->snapshot_cell.Observable();
}

#else // !defined(HUXERUI_IDE_HAS_PLUGINKIT)

struct IdePluginManager::Impl final {
  explicit Impl(PluginHostServices svc)
      : profile_dir(std::move(svc.profile_directory)),
        extension_point_ns([](std::string_view ns) {
          while (!ns.empty() && ns.back() == '.') ns.remove_suffix(1U);
          while (!ns.empty() && ns.front() == '.') ns.remove_prefix(1U);
          return ns.empty() ? std::string(sdk::kDefaultExtensionPointNamespace) : std::string(ns);
        }(svc.extension_point_namespace)) {
    PluginManagerSnapshot snap;
    snap.supported = false;
    snap.ready = false;
    snap.profile_directory = profile_dir ? profile_dir->Path() : std::string{};
    snap.status_message = "External plugins are disabled in this build.";
    snapshot_cell.Set(std::move(snap));
  }

  std::optional<File> profile_dir;
  std::string extension_point_ns;
  detail::ReactiveCell<PluginManagerSnapshot> snapshot_cell;
};

bool IdePluginManager::IsSupported() noexcept { return false; }

IdePluginManager::IdePluginManager(PluginHostServices services)
    : impl_(std::make_shared<Impl>(std::move(services))) {}

IdePluginManager::~IdePluginManager() = default;

Task<IoResult<void>> IdePluginManager::StartAsync() {
  co_return IoResult<void>::Success();
}

Task<void> IdePluginManager::ShutdownAsync() { co_return; }

Task<IoResult<IdePluginInspection>> IdePluginManager::InspectPackageAsync(std::string) {
  co_return IoResult<IdePluginInspection>::Failure(
      {IoErrorCode::Unsupported, "External plugins are not enabled in this build"});
}

Task<IoResult<IdePluginInspection>> IdePluginManager::InspectFileReferenceAsync(FileReference) {
  co_return IoResult<IdePluginInspection>::Failure(
      {IoErrorCode::Unsupported, "External plugins are not enabled in this build"});
}

Task<IoResult<void>> IdePluginManager::InstallPackageAsync(const IdePluginInspection&, PluginExecutionMode) {
  co_return IoResult<void>::Failure({IoErrorCode::Unsupported, "External plugins are not enabled in this build"});
}

Task<IoResult<bool>> IdePluginManager::UpgradePackageAsync(const IdePluginInspection&) {
  co_return IoResult<bool>::Failure({IoErrorCode::Unsupported, "External plugins are not enabled in this build"});
}

Task<IoResult<void>> IdePluginManager::SetPluginEnabledAsync(std::string, bool) {
  co_return IoResult<void>::Failure({IoErrorCode::Unsupported, "External plugins are not enabled in this build"});
}

Task<IoResult<void>> IdePluginManager::ReloadPluginAsync(std::string) {
  co_return IoResult<void>::Failure({IoErrorCode::Unsupported, "External plugins are not enabled in this build"});
}

Task<IoResult<void>> IdePluginManager::UninstallPackageAsync(std::string, bool) {
  co_return IoResult<void>::Failure({IoErrorCode::Unsupported, "External plugins are not enabled in this build"});
}

void detail::PluginInternal::RefreshSnapshot(IdePluginManager&) {}

std::string IdePluginManager::ProfileDirectory() const {
  return impl_->profile_dir ? impl_->profile_dir->Path() : std::string{};
}

std::string IdePluginManager::ExtensionPointNamespace() const {
  return impl_->extension_point_ns;
}

PluginManagerSnapshot IdePluginManager::Snapshot() const { return impl_->snapshot_cell.Get(); }

State<PluginManagerSnapshot> IdePluginManager::ObservableSnapshot() const {
  return impl_->snapshot_cell.Observable();
}

#endif // defined(HUXERUI_IDE_HAS_PLUGINKIT)

} // namespace huxerui::ide
