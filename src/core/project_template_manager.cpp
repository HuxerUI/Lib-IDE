#include <huxerui/ide/project_templates.h>

#include <huxerui/ide/process.h>

#include "core/runtime_internal.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace huxerui::ide {
namespace {

constexpr std::size_t kMaxTemplateLogLines = 2000;

std::string MakeTemplateKey(std::string_view provider_id, std::string_view template_id) {
  std::string key;
  key.reserve(provider_id.size() + 2U + template_id.size());
  key.append(provider_id);
  key.append("::");
  key.append(template_id);
  return key;
}

std::pair<std::string, std::string> SplitTemplateKey(std::string_view key) {
  const std::size_t sep = key.find("::");
  if (sep == std::string_view::npos) {
    return {{}, std::string(key)};
  }
  return {std::string(key.substr(0, sep)), std::string(key.substr(sep + 2U))};
}

struct RegisteredTemplateProvider final {
  ProjectTemplateProviderDescriptor descriptor;
  std::shared_ptr<sdk::ProjectTemplateProvider> provider;
};

} // namespace

struct ProjectTemplateManager::Impl final : std::enable_shared_from_this<Impl> {
  mutable std::mutex mutex;
  std::map<std::string, RegisteredTemplateProvider, std::less<>> providers;
  std::vector<ResolvedProjectTemplate> templates;
  std::vector<std::string> log_lines;
  std::string partial_log_line;
  std::string loaded_locale_tag;
  std::string status_message;
  std::optional<sdk::CreateProjectResult> last_result;
  bool loading = false;
  bool creating = false;
  std::uint64_t revision = 0;
  std::atomic<std::uint64_t> create_generation{0};
  std::shared_ptr<IdeProcessCancelToken> active_cancel;
  std::function<void(bool)> providers_changed_cb;

  detail::ReactiveCell<ProjectTemplateManagerSnapshot> snapshot_cell{};

  ProjectTemplateManagerSnapshot BuildSnapshotLocked() const {
    ProjectTemplateManagerSnapshot snap;
    snap.has_providers = !providers.empty();
    snap.loading = loading;
    snap.creating = creating;
    snap.loaded_locale_tag = loaded_locale_tag;
    snap.templates = templates;
    snap.log_lines = log_lines;
    if (!partial_log_line.empty()) {
      snap.log_lines.push_back(partial_log_line);
    }
    snap.status_message = status_message;
    snap.last_result = last_result;
    snap.revision = revision;
    return snap;
  }

  void PublishSnapshot() {
    ProjectTemplateManagerSnapshot snap;
    {
      std::lock_guard lock(mutex);
      ++revision;
      snap = BuildSnapshotLocked();
    }
    snapshot_cell.Set(std::move(snap));
  }

  void NotifyProvidersChanged() {
    std::function<void(bool)> cb;
    bool has_any = false;
    {
      std::lock_guard lock(mutex);
      cb = providers_changed_cb;
      has_any = !providers.empty();
    }
    if (cb) {
      cb(has_any);
    }
  }

  void AppendLogChunk(std::string_view text) {
    if (text.empty()) {
      return;
    }
    ProjectTemplateManagerSnapshot snap;
    {
      std::lock_guard lock(mutex);
      for (const char ch : text) {
        if (ch == '\r') {
          continue;
        }
        if (ch == '\n') {
          log_lines.push_back(std::move(partial_log_line));
          partial_log_line.clear();
          if (log_lines.size() > kMaxTemplateLogLines) {
            log_lines.erase(log_lines.begin(),
                            log_lines.begin() + static_cast<std::ptrdiff_t>(log_lines.size() - kMaxTemplateLogLines));
          }
        } else {
          partial_log_line.push_back(ch);
        }
      }
      ++revision;
      snap = BuildSnapshotLocked();
    }
    snapshot_cell.Set(std::move(snap));
  }

  void FlushPartialLogLocked() {
    if (!partial_log_line.empty()) {
      log_lines.push_back(std::move(partial_log_line));
      partial_log_line.clear();
      if (log_lines.size() > kMaxTemplateLogLines) {
        log_lines.erase(log_lines.begin(),
                        log_lines.begin() + static_cast<std::ptrdiff_t>(log_lines.size() - kMaxTemplateLogLines));
      }
    }
  }

  static void SortTemplates(std::vector<ResolvedProjectTemplate>& list) {
    std::sort(list.begin(), list.end(), [](const ResolvedProjectTemplate& a, const ResolvedProjectTemplate& b) {
      if (a.descriptor.priority != b.descriptor.priority) {
        return a.descriptor.priority > b.descriptor.priority;
      }
      if (a.provider_priority != b.provider_priority) {
        return a.provider_priority > b.provider_priority;
      }
      return std::tie(a.descriptor.name, a.key) < std::tie(b.descriptor.name, b.key);
    });
  }
  class CreationOutputSink final : public sdk::OutputSink {
  public:
    explicit CreationOutputSink(std::weak_ptr<Impl> impl) : impl_(std::move(impl)) {}

    Task<void> OnOutputAsync(std::string text, bool /*is_stderr*/) override {
      if (auto impl = impl_.lock()) {
        impl->AppendLogChunk(text);
      }
      co_return;
    }

    Task<void> OnProgressAsync(sdk::ProgressUpdate progress) override {
      if (auto impl = impl_.lock()) {
        const std::string line = !progress.message.empty() ? progress.message : progress.title;
        if (!line.empty()) {
          impl->AppendLogChunk(line + "\n");
        }
      }
      co_return;
    }

    Task<void> OnDiagnosticAsync(sdk::BuildDiagnostic) override { co_return; }

  private:
    std::weak_ptr<Impl> impl_;
  };
};

ProjectTemplateManager::ProjectTemplateManager() : impl_(std::make_shared<Impl>()) {}

ProjectTemplateManager::~ProjectTemplateManager() { StopActiveCreation(); }

void ProjectTemplateManager::RegisterProvider(ProjectTemplateProviderDescriptor descriptor,
    std::shared_ptr<sdk::ProjectTemplateProvider> provider) {
  if (!provider || descriptor.provider_id.empty()) {
    return;
  }
  {
    std::lock_guard lock(impl_->mutex);
    const std::string id = descriptor.provider_id;
    impl_->providers[id] = RegisteredTemplateProvider{
        .descriptor = std::move(descriptor),
        .provider = std::move(provider),
    };
    // Clear stale cache from this provider until the next refresh.
    impl_->templates.erase(
        std::remove_if(impl_->templates.begin(), impl_->templates.end(),
                       [&id](const ResolvedProjectTemplate& t) { return t.provider_id == id; }),
        impl_->templates.end());
  }
  impl_->PublishSnapshot();
  impl_->NotifyProvidersChanged();
}

bool ProjectTemplateManager::UnregisterProvider(std::string_view provider_id) {
  bool removed = false;
  {
    std::lock_guard lock(impl_->mutex);
    if (const auto it = impl_->providers.find(provider_id); it != impl_->providers.end()) {
      impl_->providers.erase(it);
      removed = true;
    }
    if (removed) {
      impl_->templates.erase(
          std::remove_if(impl_->templates.begin(), impl_->templates.end(),
                         [provider_id](const ResolvedProjectTemplate& t) { return t.provider_id == provider_id; }),
          impl_->templates.end());
    }
  }
  if (removed) {
    impl_->PublishSnapshot();
    impl_->NotifyProvidersChanged();
  }
  return removed;
}

std::size_t ProjectTemplateManager::UnregisterPlugin(std::string_view plugin_id) {
  if (plugin_id.empty()) {
    return 0;
  }
  std::size_t removed = 0;
  {
    std::lock_guard lock(impl_->mutex);
    for (auto it = impl_->providers.begin(); it != impl_->providers.end();) {
      if (it->second.descriptor.plugin_id == plugin_id) {
        it = impl_->providers.erase(it);
        ++removed;
      } else {
        ++it;
      }
    }
    if (removed > 0U) {
      impl_->templates.erase(
          std::remove_if(impl_->templates.begin(), impl_->templates.end(),
                         [plugin_id](const ResolvedProjectTemplate& t) { return t.plugin_id == plugin_id; }),
          impl_->templates.end());
    }
  }
  if (removed > 0U) {
    impl_->PublishSnapshot();
    impl_->NotifyProvidersChanged();
  }
  return removed;
}

std::vector<ProjectTemplateProviderDescriptor> ProjectTemplateManager::RegisteredProviders() const {
  std::vector<ProjectTemplateProviderDescriptor> out;
  {
    std::lock_guard lock(impl_->mutex);
    out.reserve(impl_->providers.size());
    for (const auto& [_, entry] : impl_->providers) {
      out.push_back(entry.descriptor);
    }
  }
  std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
    if (a.priority != b.priority) {
      return a.priority > b.priority;
    }
    return a.provider_id < b.provider_id;
  });
  return out;
}

bool ProjectTemplateManager::HasProviders() const {
  std::lock_guard lock(impl_->mutex);
  return !impl_->providers.empty();
}

Task<ProjectTemplateManagerSnapshot> ProjectTemplateManager::RefreshTemplatesAsync(std::string locale_tag) {
  std::vector<RegisteredTemplateProvider> snapshot_providers;
  {
    std::lock_guard lock(impl_->mutex);
    impl_->loading = true;
    snapshot_providers.reserve(impl_->providers.size());
    for (const auto& [_, entry] : impl_->providers) {
      snapshot_providers.push_back(entry);
    }
  }
  impl_->PublishSnapshot();

  std::vector<ResolvedProjectTemplate> aggregated;
  for (const auto& entry : snapshot_providers) {
    if (!entry.provider) {
      continue;
    }
    try {
      auto list = co_await entry.provider->ListTemplatesAsync(locale_tag);
      for (auto& desc : list) {
        if (desc.id.empty()) {
          continue;
        }
        const std::string key = MakeTemplateKey(entry.descriptor.provider_id, desc.id);
        aggregated.push_back(ResolvedProjectTemplate{
            .key = key,
            .provider_id = entry.descriptor.provider_id,
            .provider_display_name = entry.descriptor.display_name,
            .plugin_id = entry.descriptor.plugin_id,
            .plugin_icon = entry.descriptor.plugin_icon,
            .provider_priority = entry.descriptor.priority,
            .descriptor = std::move(desc),
        });
      }
    } catch (...) {
    }
  }

  Impl::SortTemplates(aggregated);

  {
    std::lock_guard lock(impl_->mutex);
    impl_->loading = false;
    impl_->loaded_locale_tag = std::move(locale_tag);
    impl_->templates = std::move(aggregated);
  }
  impl_->PublishSnapshot();
  co_return Snapshot();
}

Task<sdk::CreateProjectResult> ProjectTemplateManager::CreateProjectAsync(std::string template_key,
    sdk::CreateProjectRequest request) {
  auto [provider_id, template_id] = SplitTemplateKey(template_key);
  if (request.template_id.empty()) {
    request.template_id = template_id;
  }

  std::shared_ptr<sdk::ProjectTemplateProvider> provider;
  auto cancel = std::make_shared<IdeProcessCancelToken>();
  const std::uint64_t gen = ++impl_->create_generation;
  {
    std::lock_guard lock(impl_->mutex);
    if (impl_->creating) {
      co_return sdk::CreateProjectResult{
          .succeeded = false,
          .error_message = "Another project creation is already in progress",
      };
    }
    if (const auto it = impl_->providers.find(provider_id); it != impl_->providers.end()) {
      provider = it->second.provider;
    }
    if (!provider) {
      co_return sdk::CreateProjectResult{
          .succeeded = false,
          .error_message = "Template provider is not registered: " + provider_id,
      };
    }
    impl_->creating = true;
    impl_->active_cancel = cancel;
    impl_->log_lines.clear();
    impl_->partial_log_line.clear();
    impl_->last_result.reset();
    impl_->status_message.clear();
  }
  impl_->PublishSnapshot();

  auto sink = std::make_shared<Impl::CreationOutputSink>(impl_);
  sdk::CreateProjectResult result;
  try {
    result = co_await provider->CreateProjectAsync(std::move(request), std::move(sink));
  } catch (const std::exception& ex) {
    result.succeeded = false;
    result.error_message = ex.what();
  } catch (...) {
    result.succeeded = false;
    result.error_message = "Unexpected error while creating project";
  }

  if (cancel->IsCancelled() && !result.succeeded && result.error_message.empty()) {
    result.error_message = "Cancelled";
  }

  {
    std::lock_guard lock(impl_->mutex);
    impl_->FlushPartialLogLocked();
    if (impl_->create_generation.load() == gen) {
      impl_->creating = false;
      impl_->active_cancel.reset();
      impl_->last_result = result;
      impl_->status_message = result.succeeded ? std::string{} : result.error_message;
    }
  }
  impl_->PublishSnapshot();
  co_return result;
}

void ProjectTemplateManager::StopActiveCreation() {
  std::shared_ptr<IdeProcessCancelToken> cancel;
  {
    std::lock_guard lock(impl_->mutex);
    cancel = impl_->active_cancel;
  }
  if (cancel) {
    cancel->Cancel();
  }
}

void ProjectTemplateManager::ClearCreationLog() {
  {
    std::lock_guard lock(impl_->mutex);
    impl_->log_lines.clear();
    impl_->partial_log_line.clear();
    impl_->last_result.reset();
    impl_->status_message.clear();
  }
  impl_->PublishSnapshot();
}

ProjectTemplateManagerSnapshot ProjectTemplateManager::Snapshot() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->BuildSnapshotLocked();
}

State<ProjectTemplateManagerSnapshot> ProjectTemplateManager::ObservableSnapshot() const {
  return impl_->snapshot_cell.Observable();
}

namespace detail {

std::shared_ptr<IdeProcessCancelToken> ProjectTemplateInternal::ActiveCancelToken(
    const ProjectTemplateManager& manager) {
  std::lock_guard lock(manager.impl_->mutex);
  return manager.impl_->active_cancel;
}

void ProjectTemplateInternal::SetProvidersChangedCallback(ProjectTemplateManager& manager,
    std::function<void(bool has_providers)> cb) {
  bool has_any = false;
  {
    std::lock_guard lock(manager.impl_->mutex);
    manager.impl_->providers_changed_cb = std::move(cb);
    has_any = !manager.impl_->providers.empty();
  }
  if (manager.impl_->providers_changed_cb) {
    manager.impl_->providers_changed_cb(has_any);
  }
}

} // namespace detail

} // namespace huxerui::ide
