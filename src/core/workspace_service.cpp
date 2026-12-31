#include <huxerui/ide/workspace.h>

#include "core/runtime_internal.h"
#include <huxerui/fswatch.h>

#include <algorithm>
#include <filesystem>
#include <map>
#include <mutex>
#include <utility>

namespace huxerui::ide {
namespace {

std::string EventKindName(fswatch::WatchEventKind kind) {
  switch (kind) {
    case fswatch::WatchEventKind::Created:
      return "created";
    case fswatch::WatchEventKind::Modified:
      return "modified";
    case fswatch::WatchEventKind::Removed:
      return "removed";
    case fswatch::WatchEventKind::Renamed:
      return "renamed";
    case fswatch::WatchEventKind::RescanRequired:
      return "rescan";
  }
  return "modified";
}

bool MatchesIgnorePattern(std::string_view segment, std::string_view pattern) noexcept {
  if (pattern.empty() || segment.empty()) {
    return false;
  }
  if (pattern.back() == '*') {
    return segment.starts_with(pattern.substr(0, pattern.size() - 1));
  }
  return segment == pattern;
}

} // namespace

struct WorkspaceService::Impl final {
  std::shared_ptr<VfsRegistry> vfs;
  mutable std::mutex mutex;
  detail::ReactiveCell<WorkspaceSnapshot> snapshot{};
  std::vector<std::string> ignored_directories = WorkspaceService::DefaultIgnoredDirectories();
  std::map<std::string, std::shared_ptr<VirtualFile>, std::less<>> folder_roots;
  std::optional<fswatch::FileWatcher> watcher;
  std::optional<TaskScope> task_scope;

  struct ListenerEntry {
    std::uint64_t id = 0;
    std::function<void(std::vector<WorkspaceFileChange>)> callback;
  };
  std::vector<ListenerEntry> listeners;
  std::uint64_t next_listener_id = 1;

  void StopWatcher() {
    std::optional<fswatch::FileWatcher> to_stop;
    {
      std::lock_guard lock(mutex);
      to_stop = std::move(watcher);
      watcher.reset();
    }
    if (to_stop) {
      to_stop->Stop();
    }
  }

  void DispatchChanges(std::vector<WorkspaceFileChange> changes) {
    std::vector<ListenerEntry> copy;
    std::optional<TaskScope> scope;
    {
      std::lock_guard lock(mutex);
      copy = listeners;
      scope = task_scope;
    }
    if (copy.empty()) {
      return;
    }
    auto deliver = [copy = std::move(copy), batch = std::move(changes)]() mutable {
      for (const auto& listener : copy) {
        if (listener.callback) {
          listener.callback(batch);
        }
      }
    };
    if (scope) {
      scope->Post(std::move(deliver));
    } else {
      deliver();
    }
  }
};

WorkspaceService::WorkspaceService(std::shared_ptr<VfsRegistry> vfs, std::optional<TaskScope> task_scope)
    : impl_(std::make_shared<Impl>()) {
  impl_->vfs = std::move(vfs);
  impl_->task_scope = std::move(task_scope);
}

WorkspaceService::~WorkspaceService() {
  if (impl_) {
    impl_->StopWatcher();
  }
}

WorkspaceSnapshot WorkspaceService::Snapshot() const {
  return impl_->snapshot.Get();
}

WorkspaceMode WorkspaceService::Mode() const {
  return impl_->snapshot.Get().mode;
}

State<WorkspaceSnapshot> WorkspaceService::ObservableSnapshot() const {
  return impl_->snapshot.Observable();
}

std::shared_ptr<VirtualFile> WorkspaceService::FindFolderRoot(std::string_view folder_uri) const {
  const std::string norm = NormalizeUri(folder_uri);
  std::lock_guard lock(impl_->mutex);
  const auto it = impl_->folder_roots.find(norm);
  return it != impl_->folder_roots.end() ? it->second : nullptr;
}

void WorkspaceService::ResetToSingleFileMode() {
  impl_->StopWatcher();
  {
    std::lock_guard lock(impl_->mutex);
    impl_->folder_roots.clear();
  }
  impl_->snapshot.Set(WorkspaceSnapshot{});
}

Task<IoResult<WorkspaceSnapshot>> WorkspaceService::OpenFolderAsync(std::shared_ptr<VirtualFile> folder,
    std::optional<std::string> remember_key) {
  if (!folder) {
    co_return IoResult<WorkspaceSnapshot>::Failure({IoErrorCode::NotFound, "Workspace folder VirtualFile is null"});
  }
  auto stat = co_await folder->StatAsync();
  if (stat.Succeeded() && stat->kind != VirtualFileKind::Directory) {
    co_return IoResult<WorkspaceSnapshot>::Failure({IoErrorCode::NotDirectory, "Selected entry is not a directory"});
  }

  impl_->StopWatcher();

  const std::string canonical_uri = NormalizeUri(folder->Uri());
  WorkspaceFolder entry{
      .uri = canonical_uri,
      .name = std::string(folder->Name()),
      .remember_key = std::move(remember_key),
  };

  WorkspaceSnapshot next;
  next.mode = WorkspaceMode::Directory;
  next.folders = {entry};
  next.active_folder_uri = canonical_uri;

  std::optional<File> local_dir = folder->TryLocalFile();
  {
    std::lock_guard lock(impl_->mutex);
    impl_->folder_roots.clear();
    impl_->folder_roots[canonical_uri] = folder;
  }

  // Only start FileWatch in L1/L2 when backed by a local filesystem directory on desktop.
  if (local_dir && fswatch::FileWatcher::IsSupported()) {
    std::weak_ptr<Impl> weak_impl = impl_;
    auto normalize_slashes = [](std::string s) {
      std::replace(s.begin(), s.end(), '\\', '/');
      while (s.size() > 1U && s.back() == '/') {
        s.pop_back();
      }
      return s;
    };
    const std::string raw_root = normalize_slashes(local_dir->Path());
    std::error_code ec;
    const std::filesystem::path resolved_fs = std::filesystem::weakly_canonical(local_dir->Path(), ec);
    const std::string canonical_root =
        (!ec && !resolved_fs.empty()) ? normalize_slashes(resolved_fs.string()) : raw_root;

    fswatch::WatchOptions watch_opts;
    watch_opts.root_directory = local_dir->Path();
    auto started = fswatch::FileWatcher::Start(
        std::move(watch_opts),
        [weak_impl, raw_root, canonical_root, normalize_slashes](std::vector<fswatch::WatchEvent> batch) {
          if (auto impl = weak_impl.lock()) {
            std::vector<WorkspaceFileChange> changes;
            changes.reserve(batch.size());
            for (const auto& ev : batch) {
              std::string path = normalize_slashes(ev.path);
              if (canonical_root != raw_root && path.starts_with(canonical_root) &&
                  (path.size() == canonical_root.size() || path[canonical_root.size()] == '/')) {
                path = raw_root + path.substr(canonical_root.size());
              }
              changes.push_back(WorkspaceFileChange{
                  .kind = EventKindName(ev.kind),
                  .uri = LocalPathToUri(path),
              });
            }
            impl->DispatchChanges(std::move(changes));
          }
        }
    );
    if (started.Succeeded()) {
      std::lock_guard lock(impl_->mutex);
      impl_->watcher = std::move(started).Value();
    }
  }

  impl_->snapshot.Set(next);
  co_return IoResult<WorkspaceSnapshot>::Success(std::move(next));
}

Task<IoResult<WorkspaceSnapshot>> WorkspaceService::OpenLocalDirectoryAsync(std::string directory_path) {
  auto folder = impl_->vfs->FromLocalFile(File(directory_path), VirtualFileKind::Directory);
  co_return co_await OpenFolderAsync(std::move(folder));
}

void detail::WorkspaceInternal::SetProjects(WorkspaceService& workspace, std::vector<ProjectSnapshot> projects) {
  WorkspaceSnapshot next = workspace.impl_->snapshot.Get();
  if (next.folders.empty()) {
    return;
  }
  next.projects = std::move(projects);
  next.mode = next.projects.empty() ? WorkspaceMode::Directory : WorkspaceMode::Projects;
  workspace.impl_->snapshot.Set(std::move(next));
}

IdeSubscription WorkspaceService::SubscribeFileChanges(
    std::function<void(std::vector<WorkspaceFileChange>)> listener) {
  if (!listener) {
    return {};
  }
  std::uint64_t id = 0;
  {
    std::lock_guard lock(impl_->mutex);
    id = impl_->next_listener_id++;
    impl_->listeners.push_back({id, std::move(listener)});
  }
  std::weak_ptr<Impl> weak_impl = impl_;
  return IdeSubscription([weak_impl, id] {
    if (auto impl = weak_impl.lock()) {
      std::lock_guard lock(impl->mutex);
      std::erase_if(impl->listeners, [id](const Impl::ListenerEntry& e) { return e.id == id; });
    }
  });
}

bool WorkspaceService::IsWatching() const noexcept {
  std::lock_guard lock(impl_->mutex);
  return impl_->watcher && impl_->watcher->IsRunning();
}

std::vector<std::string> WorkspaceService::DefaultIgnoredDirectories() {
  return {
      ".git",
      "build",
      "build-tests",
      "cmake-build-*",
      "node_modules",
      "target",
      ".gradle",
      ".cxx",
      ".huxerui",
      ".cache",
  };
}

void WorkspaceService::SetIgnoredDirectories(std::vector<std::string> patterns) {
  std::lock_guard lock(impl_->mutex);
  impl_->ignored_directories = std::move(patterns);
}

std::vector<std::string> WorkspaceService::IgnoredDirectories() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->ignored_directories;
}

bool WorkspaceService::IsDirectoryNameIgnored(std::string_view directory_name) const {
  std::lock_guard lock(impl_->mutex);
  for (const auto& pattern : impl_->ignored_directories) {
    if (MatchesIgnorePattern(directory_name, pattern)) {
      return true;
    }
  }
  return false;
}

bool WorkspaceService::IsPathIgnored(std::string_view relative_path) const {
  std::lock_guard lock(impl_->mutex);
  std::size_t pos = 0;
  while (pos < relative_path.size()) {
    const std::size_t slash = relative_path.find_first_of("/\\", pos);
    const std::string_view seg =
        slash == std::string_view::npos ? relative_path.substr(pos) : relative_path.substr(pos, slash - pos);
    for (const auto& pattern : impl_->ignored_directories) {
      if (MatchesIgnorePattern(seg, pattern)) {
        return true;
      }
    }
    if (slash == std::string_view::npos) {
      break;
    }
    pos = slash + 1;
  }
  return false;
}

} // namespace huxerui::ide
