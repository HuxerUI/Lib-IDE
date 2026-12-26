#include <huxerui/ide/git.h>

#include "core/runtime_internal.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#if defined(HUXERUI_IDE_HAS_GIT)
#include <huxerui/git.h>
#endif

namespace huxerui::ide {
namespace {

std::string ExtractLeafName(std::string_view path) {
  const std::size_t slash = path.find_last_of('/');
  if (slash == std::string_view::npos) {
    return std::string(path);
  }
  return std::string(path.substr(slash + 1));
}

#if defined(HUXERUI_IDE_HAS_GIT)

IoError ToIoError(const git::GitError& err) {
  switch (err.code) {
    case git::ErrorCode::NotFound:
      return IoError{IoErrorCode::NotFound, err.message};
    case git::ErrorCode::PermissionDenied:
      return IoError{IoErrorCode::PermissionDenied, err.message};
    case git::ErrorCode::Unsupported:
      return IoError{IoErrorCode::Unsupported, err.message};
    default:
      return IoError{IoErrorCode::Io, err.message.empty() ? "Git operation failed" : err.message};
  }
}

std::string FormatBranchLabel(const git::HeadState& head) {
  if (head.kind == git::HeadKind::Detached) {
    if (head.target && head.target->hex.size() >= 7) {
      return "HEAD (" + head.target->hex.substr(0, 7) + ")";
    }
    return "HEAD (detached)";
  }
  constexpr std::string_view kHeadsPrefix = "refs/heads/";
  if (head.reference.starts_with(kHeadsPrefix)) {
    return head.reference.substr(kHeadsPrefix.size());
  }
  return head.reference.empty() ? std::string("HEAD") : head.reference;
}

std::vector<std::string> SplitPathSegments(std::string_view path) {
  std::vector<std::string> parts;
  std::size_t pos = 0;
  while (pos < path.size()) {
    const std::size_t slash = path.find('/', pos);
    const std::string_view piece =
        slash == std::string_view::npos ? path.substr(pos) : path.substr(pos, slash - pos);
    if (!piece.empty() && piece != ".") {
      parts.emplace_back(piece);
    }
    if (slash == std::string_view::npos) {
      break;
    }
    pos = slash + 1;
  }
  return parts;
}

#endif // HUXERUI_IDE_HAS_GIT

} // namespace

struct IdeGitService::Impl final {
  std::shared_ptr<VfsRegistry> vfs;
  mutable std::mutex mutex;
  std::string fallback_author_name = "IDE User";
  std::string fallback_author_email = "ide@local";
  detail::ReactiveCell<GitRepositorySummary> status{};
  detail::ReactiveCell<std::string> branch{};
  detail::ReactiveCell<bool> busy{false};

#if defined(HUXERUI_IDE_HAS_GIT)
  mutable std::mutex busy_mutex;
  int active_ops = 0;
  bool published_busy = false;
  git::GitService service;
  std::optional<git::Repository> repository;
  git::CommitPrecondition last_commit_precondition;

  struct BusyGuard final {
    std::shared_ptr<Impl> owner;
    explicit BusyGuard(std::shared_ptr<Impl> impl) : owner(std::move(impl)) {
      if (owner) {
        owner->AdjustBusy(1);
      }
    }
    BusyGuard(const BusyGuard&) = delete;
    BusyGuard& operator=(const BusyGuard&) = delete;
    ~BusyGuard() {
      if (owner) {
        owner->AdjustBusy(-1);
      }
    }
  };

  void AdjustBusy(int delta) {
    bool target = false;
    {
      std::lock_guard lock(busy_mutex);
      active_ops = std::max(0, active_ops + delta);
      target = (active_ops > 0);
      if (target == published_busy) {
        return;
      }
      published_busy = target;
    }
    busy.Set(target);
    while (true) {
      bool latest = false;
      {
        std::lock_guard lock(busy_mutex);
        latest = (active_ops > 0);
        if (latest == target) {
          break;
        }
        published_busy = latest;
        target = latest;
      }
      busy.Set(target);
    }
  }

  /// Read-only VirtualFile representing a Git blob at `git://head/<repo-relative-path>`.
  class HeadVirtualFile final : public VirtualFile {
  public:
    HeadVirtualFile(std::weak_ptr<IdeGitService::Impl> owner, std::string repo_relative_path)
        : owner_(std::move(owner)),
          repo_relative_path_(std::move(repo_relative_path)),
          uri_("git://head/" + repo_relative_path_),
          name_(ExtractLeafName(repo_relative_path_)),
          extension_(VfsRegistry::ExtractExtension(name_)) {}

    const std::string& GetUri() const noexcept override { return uri_; }
    std::string_view Scheme() const noexcept override { return "git"; }
    std::string_view Name() const noexcept override { return name_; }
    std::string_view Extension() const noexcept override { return extension_; }
    VirtualFileKind Kind() const noexcept override { return VirtualFileKind::File; }

    VirtualFileCapabilities Capabilities() const noexcept override {
      return VirtualFileCapabilities{
          .can_read = true,
          .can_write = false,
          .can_create_children = false,
          .can_mutate_tree = false,
          .can_map_read_only = false,
          .is_local = false,
      };
    }

    Task<IoResult<VirtualFileStat>> StatAsync() const override {
      VirtualFileStat st;
      st.kind = VirtualFileKind::File;
      st.can_write = false;
      co_return IoResult<VirtualFileStat>::Success(st);
    }

    Task<IoResult<std::vector<std::shared_ptr<VirtualFile>>>> ListChildrenAsync() const override {
      co_return IoResult<std::vector<std::shared_ptr<VirtualFile>>>::Failure(
          {IoErrorCode::NotDirectory, "git:// file has no children"}
      );
    }

    Task<IoResult<AsyncInputStream>> OpenReadAsync() const override {
      auto text_res = co_await ReadTextAsync();
      if (!text_res.Succeeded()) {
        co_return IoResult<AsyncInputStream>::Failure(text_res.Error());
      }
      auto bytes = std::make_shared<Bytes>(text_res->size());
      if (!bytes->empty()) {
        std::memcpy(bytes->data(), text_res->data(), bytes->size());
      }
      auto offset = std::make_shared<std::size_t>(0);
      co_return IoResult<AsyncInputStream>::Success(AsyncInputStream::FromReader(
          [bytes, offset](std::stop_token, std::size_t max_bytes) -> Task<IoResult<Bytes>> {
            if (*offset >= bytes->size()) {
              co_return IoResult<Bytes>::Success(Bytes{});
            }
            const std::size_t take = std::min(max_bytes, bytes->size() - *offset);
            Bytes chunk(bytes->begin() + static_cast<std::ptrdiff_t>(*offset),
                        bytes->begin() + static_cast<std::ptrdiff_t>(*offset + take));
            *offset += take;
            co_return IoResult<Bytes>::Success(std::move(chunk));
          }
      ));
    }

    Task<IoResult<std::string>> ReadTextAsync() const override {
      auto impl = owner_.lock();
      if (!impl) {
        co_return IoResult<std::string>::Failure({IoErrorCode::Io, "Git service is unavailable"});
      }
      std::optional<git::Repository> repo;
      {
        std::lock_guard lock(impl->mutex);
        repo = impl->repository;
      }
      if (!repo) {
        co_return IoResult<std::string>::Failure({IoErrorCode::NotFound, "No active Git repository"});
      }
      auto head_oid = co_await repo->ResolveRevisionAsync("HEAD");
      if (!head_oid.Succeeded()) {
        co_return IoResult<std::string>::Failure(ToIoError(head_oid.Error()));
      }
      auto commit = co_await repo->ReadCommitAsync(head_oid.Value());
      if (!commit.Succeeded()) {
        co_return IoResult<std::string>::Failure(ToIoError(commit.Error()));
      }
      git::ObjectId current_tree = commit->tree;
      const auto segments = SplitPathSegments(repo_relative_path_);
      if (segments.empty()) {
        co_return IoResult<std::string>::Failure({IoErrorCode::NotFound, "Empty git:// path"});
      }
      for (std::size_t i = 0; i < segments.size(); ++i) {
        auto entries = co_await repo->ReadTreeAsync(current_tree);
        if (!entries.Succeeded()) {
          co_return IoResult<std::string>::Failure(ToIoError(entries.Error()));
        }
        const auto it = std::find_if(entries->begin(), entries->end(), [&](const git::TreeEntry& entry) {
          return entry.name == segments[i];
        });
        if (it == entries->end()) {
          co_return IoResult<std::string>::Failure({IoErrorCode::NotFound, "Path not found in HEAD"});
        }
        if (i + 1 < segments.size()) {
          current_tree = it->id;
        } else {
          auto blob = co_await repo->ReadBlobAsync(it->id);
          if (!blob.Succeeded()) {
            co_return IoResult<std::string>::Failure(ToIoError(blob.Error()));
          }
          std::string text;
          text.resize(blob->size());
          if (!blob->empty()) {
            std::memcpy(text.data(), blob->data(), blob->size());
          }
          co_return IoResult<std::string>::Success(std::move(text));
        }
      }
      co_return IoResult<std::string>::Failure({IoErrorCode::NotFound, "Path not found in HEAD"});
    }

    Task<IoResult<AsyncOutputStream>> OpenWriteAsync() const override {
      co_return IoResult<AsyncOutputStream>::Failure({IoErrorCode::Unsupported, "git:// files are read-only"});
    }

  private:
    std::weak_ptr<IdeGitService::Impl> owner_;
    std::string repo_relative_path_;
    std::string uri_;
    std::string name_;
    std::string extension_;
  };

  class GitVirtualFileSystem final : public VirtualFileSystem {
  public:
    explicit GitVirtualFileSystem(std::weak_ptr<IdeGitService::Impl> owner) : owner_(std::move(owner)) {}

    std::string_view Scheme() const noexcept override { return "git"; }

    Task<IoResult<std::shared_ptr<VirtualFile>>> ResolveAsync(std::string uri) const override {
      constexpr std::string_view kHeadPrefix = "git://head/";
      if (!uri.starts_with(kHeadPrefix) || uri.size() <= kHeadPrefix.size()) {
        co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
            {IoErrorCode::NotFound, "Unsupported git:// URI format; expected git://head/<relative-path>"}
        );
      }
      std::string rel = uri.substr(kHeadPrefix.size());
      co_return IoResult<std::shared_ptr<VirtualFile>>::Success(
          std::make_shared<HeadVirtualFile>(owner_, std::move(rel))
      );
    }

    Task<IoResult<bool>> ExistsAsync(std::string uri) const override {
      auto vf = co_await ResolveAsync(std::move(uri));
      if (!vf.Succeeded()) {
        co_return IoResult<bool>::Success(false);
      }
      auto text = co_await vf.Value()->ReadTextAsync();
      co_return IoResult<bool>::Success(text.Succeeded());
    }

  private:
    std::weak_ptr<IdeGitService::Impl> owner_;
  };
#endif

  void PublishSummary(GitRepositorySummary next) {
    std::string branch_label = next.is_repository ? next.branch_name : std::string{};
    status.Set(std::move(next));
    branch.Set(std::move(branch_label));
  }
};

IdeGitService::IdeGitService(std::shared_ptr<VfsRegistry> vfs) : impl_(std::make_shared<Impl>()) {
  impl_->vfs = std::move(vfs);
#if defined(HUXERUI_IDE_HAS_GIT)
  if (impl_->vfs) {
    impl_->vfs->RegisterScheme(std::make_shared<Impl::GitVirtualFileSystem>(impl_));
  }
#endif
}

IdeGitService::~IdeGitService() = default;

bool IdeGitService::IsSupported() noexcept {
#if defined(HUXERUI_IDE_HAS_GIT)
  return true;
#else
  return false;
#endif
}

void IdeGitService::SetFallbackIdentity(std::string name, std::string email) {
  std::lock_guard lock(impl_->mutex);
  if (!name.empty()) {
    impl_->fallback_author_name = std::move(name);
  }
  if (!email.empty()) {
    impl_->fallback_author_email = std::move(email);
  }
}

Task<IoResult<GitRepositorySummary>> IdeGitService::AttachWorkspaceAsync(std::shared_ptr<VirtualFile> root) {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)root;
  impl_->PublishSummary({});
  co_return IoResult<GitRepositorySummary>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"}
  );
#else
  if (!root) {
    {
      std::lock_guard lock(impl_->mutex);
      impl_->repository.reset();
      impl_->last_commit_precondition = {};
    }
    impl_->PublishSummary({});
    co_return IoResult<GitRepositorySummary>::Success(GitRepositorySummary{});
  }

  std::optional<git::RepositorySource> source;
  if (const auto local = root->TryLocalFile()) {
    source = *local;
  } else if (const auto ref = root->TryFileReference()) {
    source = *ref;
  }
  if (!source) {
    {
      std::lock_guard lock(impl_->mutex);
      impl_->repository.reset();
      impl_->last_commit_precondition = {};
    }
    impl_->PublishSummary({});
    co_return IoResult<GitRepositorySummary>::Success(GitRepositorySummary{});
  }

  const Impl::BusyGuard busy_guard(impl_);
  const std::string next_root_uri = VfsRegistry::NormalizeUri(root->GetUri());
  const GitRepositorySummary prev_summary = impl_->status.Get();
  if (prev_summary.is_repository && !prev_summary.work_directory_uri.empty() &&
      next_root_uri != prev_summary.work_directory_uri &&
      !next_root_uri.starts_with(prev_summary.work_directory_uri + "/")) {
    {
      std::lock_guard lock(impl_->mutex);
      impl_->repository.reset();
      impl_->last_commit_precondition = {};
    }
    impl_->PublishSummary({});
  }
  auto discovered = co_await impl_->service.DiscoverAsync(*source);
  if (!discovered.Succeeded()) {
    {
      std::lock_guard lock(impl_->mutex);
      impl_->repository.reset();
      impl_->last_commit_precondition = {};
    }
    impl_->PublishSummary({});
    co_return IoResult<GitRepositorySummary>::Success(GitRepositorySummary{});
  }

  auto opened = co_await impl_->service.OpenAsync(discovered.Value());
  if (!opened.Succeeded()) {
    co_return IoResult<GitRepositorySummary>::Failure(ToIoError(opened.Error()));
  }
  {
    std::lock_guard lock(impl_->mutex);
    impl_->repository = opened.Value();
  }
  co_return co_await RefreshStatusAsync();
#endif
}

Task<IoResult<GitRepositorySummary>> IdeGitService::InitRepositoryAsync(File directory) {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)directory;
  co_return IoResult<GitRepositorySummary>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"}
  );
#else
  const Impl::BusyGuard busy_guard(impl_);
  auto created = co_await impl_->service.InitAsync(directory, false);
  if (!created.Succeeded()) {
    co_return IoResult<GitRepositorySummary>::Failure(ToIoError(created.Error()));
  }
  {
    std::lock_guard lock(impl_->mutex);
    impl_->repository = created.Value();
  }
  co_return co_await RefreshStatusAsync();
#endif
}

Task<IoResult<GitRepositorySummary>> IdeGitService::RefreshStatusAsync() {
#if !defined(HUXERUI_IDE_HAS_GIT)
  co_return IoResult<GitRepositorySummary>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"}
  );
#else
  std::optional<git::Repository> repo;
  {
    std::lock_guard lock(impl_->mutex);
    repo = impl_->repository;
  }
  if (!repo) {
    impl_->PublishSummary({});
    co_return IoResult<GitRepositorySummary>::Success(GitRepositorySummary{});
  }

  const Impl::BusyGuard busy_guard(impl_);
  auto info = co_await repo->InspectAsync();
  if (!info.Succeeded()) {
    co_return IoResult<GitRepositorySummary>::Failure(ToIoError(info.Error()));
  }
  auto status = co_await repo->StatusAsync(git::StatusQuery{.include_untracked = true, .include_ignored = false});
  if (!status.Succeeded()) {
    co_return IoResult<GitRepositorySummary>::Failure(ToIoError(status.Error()));
  }

  GitRepositorySummary summary;
  summary.is_repository = true;
  if (info->work_directory) {
    summary.work_directory_uri = VfsRegistry::LocalPathToUri(info->work_directory->Path());
  }
  summary.branch_name = FormatBranchLabel(status->head);
  summary.detached = (status->head.kind == git::HeadKind::Detached);
  summary.changes.reserve(status->files.size());
  for (const git::FileStatus& entry : status->files) {
    summary.changes.push_back(GitFileChange{
        .path = entry.path,
        .previous_path = entry.previous_path,
        .staged = entry.staged,
        .unstaged = entry.unstaged,
        .untracked = entry.untracked,
        .conflicted = entry.conflicted,
        .deleted = entry.deleted,
    });
  }

  {
    std::lock_guard lock(impl_->mutex);
    impl_->last_commit_precondition = status->commit;
  }
  impl_->PublishSummary(summary);
  co_return IoResult<GitRepositorySummary>::Success(std::move(summary));
#endif
}

Task<IoResult<void>> IdeGitService::StageFilesAsync(std::vector<std::string> paths) {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)paths;
  co_return IoResult<void>::Failure({IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
#else
  std::optional<git::Repository> repo;
  {
    std::lock_guard lock(impl_->mutex);
    repo = impl_->repository;
  }
  if (!repo) {
    co_return IoResult<void>::Failure({IoErrorCode::NotFound, "No active Git repository"});
  }
  const Impl::BusyGuard busy_guard(impl_);
  auto outcome = co_await repo->StageFilesAsync(std::move(paths));
  if (!outcome.report.Succeeded()) {
    const std::string msg = outcome.report.issue ? outcome.report.issue->message : "Failed to stage files";
    co_return IoResult<void>::Failure({IoErrorCode::Io, msg});
  }
  (void)co_await RefreshStatusAsync();
  co_return IoResult<void>::Success();
#endif
}

Task<IoResult<void>> IdeGitService::StageAllAsync() {
#if !defined(HUXERUI_IDE_HAS_GIT)
  co_return IoResult<void>::Failure({IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
#else
  const Impl::BusyGuard busy_guard(impl_);
  auto fresh = co_await RefreshStatusAsync();
  if (!fresh.Succeeded()) {
    co_return IoResult<void>::Failure(fresh.Error());
  }
  const GitRepositorySummary& snap = fresh.Value();
  std::vector<std::string> paths;
  for (const auto& ch : snap.changes) {
    if (ch.unstaged || ch.untracked || ch.conflicted) {
      paths.push_back(ch.path);
    }
  }
  if (paths.empty()) {
    co_return IoResult<void>::Success();
  }
  co_return co_await StageFilesAsync(std::move(paths));
#endif
}

Task<IoResult<void>> IdeGitService::UnstageFilesAsync(std::vector<std::string> paths) {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)paths;
  co_return IoResult<void>::Failure({IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
#else
  std::optional<git::Repository> repo;
  {
    std::lock_guard lock(impl_->mutex);
    repo = impl_->repository;
  }
  if (!repo) {
    co_return IoResult<void>::Failure({IoErrorCode::NotFound, "No active Git repository"});
  }
  const Impl::BusyGuard busy_guard(impl_);
  auto outcome = co_await repo->UnstageFilesAsync(std::move(paths));
  if (!outcome.report.Succeeded()) {
    const std::string msg = outcome.report.issue ? outcome.report.issue->message : "Failed to unstage files";
    co_return IoResult<void>::Failure({IoErrorCode::Io, msg});
  }
  (void)co_await RefreshStatusAsync();
  co_return IoResult<void>::Success();
#endif
}

Task<IoResult<void>> IdeGitService::UnstageAllAsync() {
#if !defined(HUXERUI_IDE_HAS_GIT)
  co_return IoResult<void>::Failure({IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
#else
  const Impl::BusyGuard busy_guard(impl_);
  auto fresh = co_await RefreshStatusAsync();
  if (!fresh.Succeeded()) {
    co_return IoResult<void>::Failure(fresh.Error());
  }
  const GitRepositorySummary& snap = fresh.Value();
  std::vector<std::string> paths;
  for (const auto& ch : snap.changes) {
    if (ch.staged) {
      paths.push_back(ch.path);
    }
  }
  if (paths.empty()) {
    co_return IoResult<void>::Success();
  }
  co_return co_await UnstageFilesAsync(std::move(paths));
#endif
}

Task<IoResult<void>> IdeGitService::DiscardFilesAsync(std::vector<std::string> paths) {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)paths;
  co_return IoResult<void>::Failure({IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
#else
  if (paths.empty()) {
    co_return IoResult<void>::Success();
  }
  std::optional<git::Repository> repo;
  {
    std::lock_guard lock(impl_->mutex);
    repo = impl_->repository;
  }
  if (!repo) {
    co_return IoResult<void>::Failure({IoErrorCode::NotFound, "No active Git repository"});
  }
  const Impl::BusyGuard busy_guard(impl_);
  auto fresh = co_await RefreshStatusAsync();
  if (!fresh.Succeeded()) {
    co_return IoResult<void>::Failure(fresh.Error());
  }
  const GitRepositorySummary& snap = fresh.Value();
  std::vector<std::string> tracked_paths;
  std::vector<std::string> untracked_paths;
  for (const auto& p : paths) {
    bool is_untracked = false;
    for (const auto& ch : snap.changes) {
      if (ch.path == p && ch.untracked && !ch.staged) {
        is_untracked = true;
        break;
      }
    }
    if (is_untracked) {
      untracked_paths.push_back(p);
    } else {
      tracked_paths.push_back(p);
    }
  }

  if (!tracked_paths.empty()) {
    auto wt_ver = co_await repo->ReadWorktreeVersionAsync();
    if (!wt_ver.Succeeded()) {
      co_return IoResult<void>::Failure(ToIoError(wt_ver.Error()));
    }
    git::RestoreRequest req;
    req.paths = std::move(tracked_paths);
    req.source = git::RestoreSource::Index;
    req.target = git::RestoreTarget::Worktree;
    req.allow_overwrite = true;
    req.expected_worktree = wt_ver.Value();
    auto restored = co_await repo->RestoreAsync(std::move(req));
    if (!restored.report.Succeeded()) {
      const std::string msg = restored.report.issue ? restored.report.issue->message : "Failed to discard changes";
      co_return IoResult<void>::Failure({IoErrorCode::Io, msg});
    }
  }

  if (!untracked_paths.empty() && !snap.work_directory_uri.empty() && impl_->vfs) {
    std::string base = snap.work_directory_uri;
    if (!base.empty() && base.back() != '/') {
      base.push_back('/');
    }
    for (const auto& rel : untracked_paths) {
      auto resolved = co_await impl_->vfs->ResolveAsync(base + rel);
      if (resolved.Succeeded()) {
        (void)co_await resolved.Value()->DeleteAsync();
      }
    }
  }

  (void)co_await RefreshStatusAsync();
  co_return IoResult<void>::Success();
#endif
}

Task<IoResult<std::string>> IdeGitService::CommitAsync(std::string message, bool amend) {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)message;
  (void)amend;
  co_return IoResult<std::string>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"}
  );
#else
  if (message.empty()) {
    co_return IoResult<std::string>::Failure({IoErrorCode::Io, "Commit message must not be empty"});
  }
  std::optional<git::Repository> repo;
  git::CommitPrecondition precondition;
  {
    std::lock_guard lock(impl_->mutex);
    repo = impl_->repository;
    precondition = impl_->last_commit_precondition;
  }
  if (!repo) {
    co_return IoResult<std::string>::Failure({IoErrorCode::NotFound, "No active Git repository"});
  }
  const Impl::BusyGuard busy_guard(impl_);
  if (!precondition.IsValid()) {
    auto refreshed = co_await RefreshStatusAsync();
    if (!refreshed.Succeeded()) {
      co_return IoResult<std::string>::Failure(refreshed.Error());
    }
    std::lock_guard lock(impl_->mutex);
    precondition = impl_->last_commit_precondition;
  }

  std::optional<git::Signature> fallback_author;
  auto id_res = co_await repo->ReadIdentityAsync();
  if (!id_res.Succeeded() || !id_res->has_value()) {
    std::lock_guard lock(impl_->mutex);
    fallback_author = git::Signature{.name = impl_->fallback_author_name, .email = impl_->fallback_author_email};
  }

  git::CommitRequest req;
  req.expected = std::move(precondition);
  req.message = std::move(message);
  if (fallback_author) {
    req.author = fallback_author;
    req.committer = fallback_author;
  }

  auto outcome = amend ? co_await repo->AmendAsync(std::move(req)) : co_await repo->CommitAsync(std::move(req));
  if (!outcome.report.Succeeded()) {
    const std::string msg = outcome.report.issue ? outcome.report.issue->message : "Commit failed";
    co_return IoResult<std::string>::Failure({IoErrorCode::Io, msg});
  }
  const std::string sha = outcome.created_commit ? outcome.created_commit->hex : std::string{};
  (void)co_await RefreshStatusAsync();
  co_return IoResult<std::string>::Success(sha);
#endif
}

Task<IoResult<std::vector<GitBranchInfo>>> IdeGitService::ListBranchesAsync() const {
#if !defined(HUXERUI_IDE_HAS_GIT)
  co_return IoResult<std::vector<GitBranchInfo>>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"}
  );
#else
  std::optional<git::Repository> repo;
  {
    std::lock_guard lock(impl_->mutex);
    repo = impl_->repository;
  }
  if (!repo) {
    co_return IoResult<std::vector<GitBranchInfo>>::Success({});
  }
  auto res = co_await repo->ListBranchesAsync();
  if (!res.Succeeded()) {
    co_return IoResult<std::vector<GitBranchInfo>>::Failure(ToIoError(res.Error()));
  }
  std::vector<GitBranchInfo> out;
  out.reserve(res->size());
  for (const auto& b : res.Value()) {
    out.push_back(GitBranchInfo{
        .name = b.name,
        .upstream = b.upstream.value_or(std::string{}),
        .is_current = b.is_head,
        .is_remote = b.remote,
    });
  }
  std::stable_sort(out.begin(), out.end(), [](const GitBranchInfo& a, const GitBranchInfo& b) {
    if (a.is_current != b.is_current) return a.is_current;
    if (a.is_remote != b.is_remote) return !a.is_remote;
    return a.name < b.name;
  });
  co_return IoResult<std::vector<GitBranchInfo>>::Success(std::move(out));
#endif
}

Task<IoResult<GitRepositorySummary>> IdeGitService::SwitchBranchAsync(std::string branch_name) {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)branch_name;
  co_return IoResult<GitRepositorySummary>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"}
  );
#else
  std::optional<git::Repository> repo;
  {
    std::lock_guard lock(impl_->mutex);
    repo = impl_->repository;
  }
  if (!repo) {
    co_return IoResult<GitRepositorySummary>::Failure({IoErrorCode::NotFound, "No active Git repository"});
  }
  const Impl::BusyGuard busy_guard(impl_);
  auto info = co_await repo->InspectAsync();
  if (!info.Succeeded()) {
    co_return IoResult<GitRepositorySummary>::Failure(ToIoError(info.Error()));
  }
  auto switched = co_await repo->SwitchAsync(std::move(branch_name), info->head, false, {});
  if (!switched.report.Succeeded()) {
    const std::string msg = switched.report.issue ? switched.report.issue->message : "Failed to switch branch";
    co_return IoResult<GitRepositorySummary>::Failure({IoErrorCode::Io, msg});
  }
  co_return co_await RefreshStatusAsync();
#endif
}

Task<IoResult<GitRepositorySummary>> IdeGitService::CreateBranchAsync(std::string branch_name, bool checkout) {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)branch_name;
  (void)checkout;
  co_return IoResult<GitRepositorySummary>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"}
  );
#else
  std::optional<git::Repository> repo;
  {
    std::lock_guard lock(impl_->mutex);
    repo = impl_->repository;
  }
  if (!repo) {
    co_return IoResult<GitRepositorySummary>::Failure({IoErrorCode::NotFound, "No active Git repository"});
  }
  const Impl::BusyGuard busy_guard(impl_);
  auto info = co_await repo->InspectAsync();
  if (!info.Succeeded()) {
    co_return IoResult<GitRepositorySummary>::Failure(ToIoError(info.Error()));
  }
  if (!info->head.target) {
    co_return IoResult<GitRepositorySummary>::Failure({IoErrorCode::NotFound, "Cannot branch from an unborn HEAD"});
  }
  auto created = co_await repo->CreateBranchAsync(branch_name, *info->head.target);
  if (!created.report.Succeeded()) {
    const std::string msg = created.report.issue ? created.report.issue->message : "Failed to create branch";
    co_return IoResult<GitRepositorySummary>::Failure({IoErrorCode::Io, msg});
  }
  if (checkout) {
    co_return co_await SwitchBranchAsync(std::move(branch_name));
  }
  co_return co_await RefreshStatusAsync();
#endif
}

Task<IoResult<std::vector<GitCommitEntry>>> IdeGitService::RecentCommitsAsync(std::uint32_t limit) const {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)limit;
  co_return IoResult<std::vector<GitCommitEntry>>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"}
  );
#else
  std::optional<git::Repository> repo;
  {
    std::lock_guard lock(impl_->mutex);
    repo = impl_->repository;
  }
  if (!repo) {
    co_return IoResult<std::vector<GitCommitEntry>>::Success({});
  }
  const Impl::BusyGuard busy_guard(impl_);
  auto cursor_res = co_await repo->OpenHistoryAsync(git::HistoryQuery{});
  if (!cursor_res.Succeeded()) {
    if (cursor_res.Error().code == git::ErrorCode::NotFound) {
      co_return IoResult<std::vector<GitCommitEntry>>::Success({});
    }
    co_return IoResult<std::vector<GitCommitEntry>>::Failure(ToIoError(cursor_res.Error()));
  }
  auto page = co_await cursor_res->NextAsync(std::max<std::size_t>(1, limit));
  if (!page.Succeeded()) {
    co_return IoResult<std::vector<GitCommitEntry>>::Failure(ToIoError(page.Error()));
  }
  std::vector<GitCommitEntry> out;
  out.reserve(page->commits.size());
  for (const auto& c : page->commits) {
    out.push_back(GitCommitEntry{
        .id = c.id.hex,
        .short_id = c.id.hex.size() >= 7 ? c.id.hex.substr(0, 7) : c.id.hex,
        .subject = c.subject,
        .author_name = c.author.name,
        .committed_epoch_sec = c.committed_at.time_since_epoch().count(),
    });
  }
  co_return IoResult<std::vector<GitCommitEntry>>::Success(std::move(out));
#endif
}

Task<IoResult<std::vector<GitCommitFileDelta>>> IdeGitService::CommitFilesAsync(std::string commit_id) const {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)commit_id;
  co_return IoResult<std::vector<GitCommitFileDelta>>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"}
  );
#else
  std::optional<git::Repository> repo;
  {
    std::lock_guard lock(impl_->mutex);
    repo = impl_->repository;
  }
  if (!repo) {
    co_return IoResult<std::vector<GitCommitFileDelta>>::Success({});
  }
  const Impl::BusyGuard busy_guard(impl_);
  git::DiffQuery dq;
  dq.kind = git::DiffKind::Commit;
  dq.commit = git::ObjectId{.hex = std::move(commit_id)};
  dq.detect_renames = true;
  auto diff_res = co_await repo->SummarizeDiffAsync(std::move(dq));
  if (!diff_res.Succeeded()) {
    co_return IoResult<std::vector<GitCommitFileDelta>>::Failure(ToIoError(diff_res.Error()));
  }
  std::vector<GitCommitFileDelta> out;
  out.reserve(diff_res->files.size());
  for (const auto& delta : diff_res->files) {
    std::string letter = "M";
    switch (delta.kind) {
      case git::DeltaKind::Added: letter = "A"; break;
      case git::DeltaKind::Deleted: letter = "D"; break;
      case git::DeltaKind::Renamed: letter = "R"; break;
      case git::DeltaKind::Copied: letter = "C"; break;
      default: letter = "M"; break;
    }
    out.push_back(GitCommitFileDelta{
        .path = delta.new_path.empty() ? delta.old_path : delta.new_path,
        .previous_path = delta.old_path,
        .status_letter = std::move(letter),
    });
  }
  co_return IoResult<std::vector<GitCommitFileDelta>>::Success(std::move(out));
#endif
}

Task<IoResult<std::string>> IdeGitService::ReadCommitFileTextAsync(
    std::string revision,
    std::string repo_relative_path
) const {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)revision;
  (void)repo_relative_path;
  co_return IoResult<std::string>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"}
  );
#else
  std::optional<git::Repository> repo;
  {
    std::lock_guard lock(impl_->mutex);
    repo = impl_->repository;
  }
  if (!repo) {
    co_return IoResult<std::string>::Failure({IoErrorCode::NotFound, "No active Git repository"});
  }
  auto rev_oid = co_await repo->ResolveRevisionAsync(std::move(revision));
  if (!rev_oid.Succeeded()) {
    if (rev_oid.Error().code == git::ErrorCode::NotFound) {
      co_return IoResult<std::string>::Success(std::string{});
    }
    co_return IoResult<std::string>::Failure(ToIoError(rev_oid.Error()));
  }
  auto commit = co_await repo->ReadCommitAsync(rev_oid.Value());
  if (!commit.Succeeded()) {
    co_return IoResult<std::string>::Failure(ToIoError(commit.Error()));
  }
  git::ObjectId current_tree = commit->tree;
  const auto segments = SplitPathSegments(repo_relative_path);
  for (std::size_t i = 0; i < segments.size(); ++i) {
    auto entries = co_await repo->ReadTreeAsync(current_tree);
    if (!entries.Succeeded()) {
      co_return IoResult<std::string>::Failure(ToIoError(entries.Error()));
    }
    const auto it = std::find_if(entries->begin(), entries->end(),
                                 [&](const git::TreeEntry& entry) { return entry.name == segments[i]; });
    if (it == entries->end()) {
      co_return IoResult<std::string>::Success(std::string{});
    }
    if (i + 1 < segments.size()) {
      current_tree = it->id;
    } else {
      auto blob = co_await repo->ReadBlobAsync(it->id);
      if (!blob.Succeeded()) {
        co_return IoResult<std::string>::Failure(ToIoError(blob.Error()));
      }
      std::string text;
      text.resize(blob->size());
      if (!blob->empty()) {
        std::memcpy(text.data(), blob->data(), blob->size());
      }
      co_return IoResult<std::string>::Success(std::move(text));
    }
  }
  co_return IoResult<std::string>::Success(std::string{});
#endif
}

Task<IoResult<std::string>> IdeGitService::ReadHeadFileTextAsync(std::string repo_relative_path) const {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)repo_relative_path;
  co_return IoResult<std::string>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"}
  );
#else
  auto vf = std::make_shared<Impl::HeadVirtualFile>(impl_, std::move(repo_relative_path));
  auto res = co_await vf->ReadTextAsync();
  if (!res.Succeeded() && res.Error().code == IoErrorCode::NotFound) {
    co_return IoResult<std::string>::Success(std::string{});
  }
  co_return res;
#endif
}

Task<IoResult<std::vector<GitStashEntry>>> IdeGitService::ListStashesAsync() const {
#if !defined(HUXERUI_IDE_HAS_GIT)
  co_return IoResult<std::vector<GitStashEntry>>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"}
  );
#else
  std::optional<git::Repository> repo;
  {
    std::lock_guard lock(impl_->mutex);
    repo = impl_->repository;
  }
  if (!repo) {
    co_return IoResult<std::vector<GitStashEntry>>::Failure({IoErrorCode::NotFound, "No active Git repository"});
  }
  auto res = co_await repo->ListStashesAsync();
  if (!res.Succeeded()) {
    co_return IoResult<std::vector<GitStashEntry>>::Failure(ToIoError(res.Error()));
  }
  std::vector<GitStashEntry> out;
  out.reserve(res->size());
  for (const auto& s : res.Value()) {
    out.push_back(GitStashEntry{
        .index = s.index,
        .id = s.id.hex,
        .message = s.message,
    });
  }
  co_return IoResult<std::vector<GitStashEntry>>::Success(std::move(out));
#endif
}

Task<IoResult<void>> IdeGitService::SaveStashAsync(std::string message, bool include_untracked) {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)message;
  (void)include_untracked;
  co_return IoResult<void>::Failure({IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
#else
  std::optional<git::Repository> repo;
  {
    std::lock_guard lock(impl_->mutex);
    repo = impl_->repository;
  }
  if (!repo) {
    co_return IoResult<void>::Failure({IoErrorCode::NotFound, "No active Git repository"});
  }
  const Impl::BusyGuard busy_guard(impl_);
  const std::string label = message.empty() ? std::string("WIP") : std::move(message);
  auto outcome = co_await repo->SaveStashAsync(label, include_untracked);
  if (!outcome.report.Succeeded()) {
    const std::string msg = outcome.report.issue ? outcome.report.issue->message : "Failed to save stash";
    co_return IoResult<void>::Failure({IoErrorCode::Io, msg});
  }
  (void)co_await RefreshStatusAsync();
  co_return IoResult<void>::Success();
#endif
}

Task<IoResult<void>> IdeGitService::PopLatestStashAsync() {
#if !defined(HUXERUI_IDE_HAS_GIT)
  co_return IoResult<void>::Failure({IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
#else
  std::optional<git::Repository> repo;
  {
    std::lock_guard lock(impl_->mutex);
    repo = impl_->repository;
  }
  if (!repo) {
    co_return IoResult<void>::Failure({IoErrorCode::NotFound, "No active Git repository"});
  }
  const Impl::BusyGuard busy_guard(impl_);
  auto stashes = co_await repo->ListStashesAsync();
  if (!stashes.Succeeded()) {
    co_return IoResult<void>::Failure(ToIoError(stashes.Error()));
  }
  if (stashes->empty()) {
    co_return IoResult<void>::Failure({IoErrorCode::NotFound, "No stash entries to pop"});
  }
  auto outcome = co_await repo->ApplyStashAsync(stashes->front(), false, true);
  if (!outcome.report.Succeeded()) {
    const std::string msg = outcome.report.issue ? outcome.report.issue->message : "Failed to pop stash";
    co_return IoResult<void>::Failure({IoErrorCode::Io, msg});
  }
  (void)co_await RefreshStatusAsync();
  co_return IoResult<void>::Success();
#endif
}

GitRepositorySummary IdeGitService::Snapshot() const {
  return impl_->status.Get();
}

bool IdeGitService::IsBusy() const {
  return impl_->busy.Get();
}

State<GitRepositorySummary> IdeGitService::ObservableStatus() const {
  return impl_->status.Observable();
}

State<std::string> IdeGitService::ObservableBranch() const {
  return impl_->branch.Observable();
}

State<bool> IdeGitService::ObservableBusy() const {
  return impl_->busy.Observable();
}

} // namespace huxerui::ide
