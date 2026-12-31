#include <huxerui/ide/git.h>

#include "core/runtime_internal.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(HUXERUI_IDE_HAS_GIT)
#include <huxerui/git.h>
#include <huxerui/process.h>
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

std::uint32_t Utf16CodeUnits(std::string_view slice) noexcept {
  std::uint32_t units = 0;
  std::size_t i = 0;
  while (i < slice.size()) {
    const unsigned char lead = static_cast<unsigned char>(slice[i]);
    std::size_t bytes = 1;
    std::uint32_t u16 = 1;
    if ((lead & 0x80U) == 0) {
      bytes = 1;
    } else if ((lead & 0xE0U) == 0xC0U) {
      bytes = 2;
    } else if ((lead & 0xF0U) == 0xE0U) {
      bytes = 3;
    } else if ((lead & 0xF8U) == 0xF0U) {
      bytes = 4;
      u16 = 2;
    }
    if (i + bytes > slice.size()) {
      break;
    }
    i += bytes;
    units += u16;
  }
  return units;
}

struct LineSpan final {
  std::size_t start = 0;
  std::size_t content_end = 0;
  bool has_crlf = false;
};

std::vector<LineSpan> SplitLinesWithSpans(std::string_view text) {
  std::vector<LineSpan> lines;
  std::size_t pos = 0;
  while (true) {
    const std::size_t nl = text.find('\n', pos);
    const bool is_last = (nl == std::string_view::npos);
    std::size_t content_end = is_last ? text.size() : nl;
    bool crlf = false;
    if (content_end > pos && text[content_end - 1] == '\r') {
      --content_end;
      crlf = true;
    }
    lines.push_back(LineSpan{.start = pos, .content_end = content_end, .has_crlf = crlf});
    if (is_last) {
      break;
    }
    pos = nl + 1;
  }
  return lines;
}

std::string TrimMarkerLabel(std::string_view rest) {
  while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) {
    rest.remove_prefix(1);
  }
  while (!rest.empty() && (rest.back() == ' ' || rest.back() == '\t')) {
    rest.remove_suffix(1);
  }
  return std::string(rest);
}

#if defined(HUXERUI_IDE_HAS_GIT)

IoError ToIoError(const git::GitError& err) {
  switch (err.code) {
    case git::ErrorCode::NotFound:
      return IoError{IoErrorCode::NotFound, err.message};
    case git::ErrorCode::PermissionDenied:
    case git::ErrorCode::AuthenticationRequired:
      return IoError{IoErrorCode::PermissionDenied, err.message};
    case git::ErrorCode::Unsupported:
      return IoError{IoErrorCode::Unsupported, err.message};
    default:
      return IoError{IoErrorCode::Io, err.message.empty() ? "Git operation failed" : err.message};
  }
}

IoError ReportToIoError(const git::WriteReport& report, const char* fallback_message) {
  if (report.issue) {
    return ToIoError(*report.issue);
  }
  if (report.status == git::WriteStatus::Stopped) {
    return IoError{IoErrorCode::Io, "Git transfer cancelled"};
  }
  return IoError{IoErrorCode::Io, fallback_message};
}

GitOperationKind MapOperationKind(git::OperationKind kind) noexcept {
  switch (kind) {
    case git::OperationKind::Merge: return GitOperationKind::Merge;
    case git::OperationKind::Rebase: return GitOperationKind::Rebase;
    case git::OperationKind::CherryPick: return GitOperationKind::CherryPick;
    case git::OperationKind::Revert: return GitOperationKind::Revert;
    case git::OperationKind::Other: return GitOperationKind::Other;
  }
  return GitOperationKind::Other;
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

std::string FormatUpstreamLabel(std::string_view ref) {
  constexpr std::string_view kRemotesPrefix = "refs/remotes/";
  constexpr std::string_view kHeadsPrefix = "refs/heads/";
  if (ref.starts_with(kRemotesPrefix)) {
    return std::string(ref.substr(kRemotesPrefix.size()));
  }
  if (ref.starts_with(kHeadsPrefix)) {
    return std::string(ref.substr(kHeadsPrefix.size()));
  }
  return std::string(ref);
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

std::optional<git::Credential> QuerySystemGitCredential(const git::CredentialRequest& req) {
  if (!huxerui::process::Process::IsSupported()) {
    return std::nullopt;
  }
  const bool allows_userpass =
      (req.challenge.allowed & static_cast<unsigned>(git::CredentialKind::UserPassword)) != 0U;
  if (!allows_userpass || req.challenge.rejected) {
    return std::nullopt;
  }
  const std::string_view url = req.challenge.endpoint;
  std::string protocol;
  std::string_view rest;
  if (url.starts_with("https://")) {
    protocol = "https";
    rest = url.substr(8);
  } else if (url.starts_with("http://")) {
    protocol = "http";
    rest = url.substr(7);
  } else {
    return std::nullopt;
  }

  if (const std::size_t cut = rest.find_first_of("?#"); cut != std::string_view::npos) {
    rest = rest.substr(0, cut);
  }
  std::string_view host = rest;
  std::string_view path;
  if (const std::size_t slash = rest.find('/'); slash != std::string_view::npos) {
    host = rest.substr(0, slash);
    path = rest.substr(slash + 1);
  }
  std::string username = req.challenge.username;
  if (const std::size_t at = host.rfind('@'); at != std::string_view::npos) {
    if (username.empty()) {
      username = std::string(host.substr(0, at));
    }
    host = host.substr(at + 1);
  }
  if (host.empty()) {
    return std::nullopt;
  }

  std::string input;
  input += "protocol=" + protocol + "\n";
  input += "host=" + std::string(host) + "\n";
  if (!path.empty()) {
    input += "path=" + std::string(path) + "\n";
  }
  if (!username.empty()) {
    input += "username=" + username + "\n";
  }
  input += "\n";

  huxerui::process::ProcessOptions opts;
  opts.executable = "git";
  opts.arguments = {"credential", "fill"};
  opts.environment = {{"GIT_TERMINAL_PROMPT", "0"}};
  opts.stdin_mode = huxerui::process::StdioMode::Pipe;
  opts.stdout_mode = huxerui::process::StdioMode::Pipe;
  opts.stderr_mode = huxerui::process::StdioMode::Null;
  opts.kill_on_destroy = true;

  auto proc_res = huxerui::process::Process::Spawn(opts);
  if (!proc_res.Succeeded()) {
    return std::nullopt;
  }
  auto proc = std::move(proc_res).Value();
  if (auto in_res = proc.TakeStdin(); in_res.Succeeded()) {
    auto in_stream = std::move(in_res).Value();
    (void)in_stream.Write(std::as_bytes(std::span<const char>(input.data(), input.size())));
    (void)in_stream.Close();
  }
  auto wait_res = proc.Wait(std::chrono::milliseconds{3000});
  if (!wait_res.Succeeded() || wait_res->exit_code != 0) {
    (void)proc.ForceKill(true);
    return std::nullopt;
  }

  std::string output;
  if (auto out_res = proc.TakeStdout(); out_res.Succeeded()) {
    auto out_stream = std::move(out_res).Value();
    std::byte buf[4096];
    constexpr std::size_t kMaxBytes = 64 * 1024;
    while (output.size() < kMaxBytes) {
      auto n = out_stream.Read(std::span<std::byte>(buf, sizeof(buf)));
      if (!n.Succeeded() || n.Value() == 0) {
        break;
      }
      output.append(reinterpret_cast<const char*>(buf), n.Value());
    }
  }

  std::string found_user;
  std::string found_pass;
  std::size_t pos = 0;
  while (pos < output.size()) {
    const std::size_t nl = output.find('\n', pos);
    std::string_view line =
        nl == std::string::npos ? std::string_view(output).substr(pos) : std::string_view(output).substr(pos, nl - pos);
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }
    if (line.starts_with("username=")) {
      found_user = std::string(line.substr(9));
    } else if (line.starts_with("password=")) {
      found_pass = std::string(line.substr(9));
    }
    if (nl == std::string::npos) {
      break;
    }
    pos = nl + 1;
  }

  if (found_user.empty() || found_pass.empty()) {
    return std::nullopt;
  }
  git::Credential cred;
  cred.kind = git::CredentialKind::UserPassword;
  cred.username = std::move(found_user);
  cred.secret = std::move(found_pass);
  return cred;
}

#endif // HUXERUI_IDE_HAS_GIT

} // namespace

struct IdeGitService::Impl final : std::enable_shared_from_this<Impl> {
  std::shared_ptr<VfsRegistry> vfs;
  std::optional<TaskScope> task_scope;
  mutable std::mutex mutex;
  std::string fallback_author_name = "IDE User";
  std::string fallback_author_email = "ide@local";
  detail::ReactiveCell<GitRepositorySummary> status{};
  detail::ReactiveCell<std::string> branch{};
  detail::ReactiveCell<bool> busy{false};
  detail::ReactiveCell<detail::GitTransferStatus> transfer_status{};
  detail::GitAuthChallenger auth_challenger;
  std::function<bool()> cancel_active_transfer;

#if defined(HUXERUI_IDE_HAS_GIT)
  mutable std::mutex busy_mutex;
  int active_ops = 0;
  bool published_busy = false;
  git::GitService service;
  std::optional<git::Repository> repository;
  git::CommitPrecondition last_commit_precondition;

  Impl() : service([](const git::CredentialRequest& req) { return QuerySystemGitCredential(req); }) {}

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
          extension_(ExtractExtension(name_)) {}

    const std::string& Uri() const noexcept override { return uri_; }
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
          {IoErrorCode::NotDirectory, "git:// file has no children"});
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
            {IoErrorCode::NotFound, "Unsupported git:// URI format; expected git://head/<relative-path>"});
      }
      std::string rel = uri.substr(kHeadPrefix.size());
      co_return IoResult<std::shared_ptr<VirtualFile>>::Success(
          std::make_shared<HeadVirtualFile>(owner_, std::move(rel)));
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

  Task<void> EnsureRepoIdentityAsync(const git::Repository& repo) {
    auto id_res = co_await repo.ReadIdentityAsync();
    if (id_res.Succeeded() && id_res->has_value()) {
      co_return;
    }
    git::Signature fallback;
    {
      std::lock_guard lock(mutex);
      fallback.name = fallback_author_name;
      fallback.email = fallback_author_email;
    }
    (void)co_await repo.SetIdentityAsync(std::move(fallback));
  }

  Task<IoResult<std::pair<std::string, std::string>>> SplitRemoteTrackingRefAsync(
      const git::Repository& repo, std::string_view tracking_ref) const {
    std::string_view shorthand = tracking_ref;
    constexpr std::string_view kRemotesPrefix = "refs/remotes/";
    if (shorthand.starts_with(kRemotesPrefix)) {
      shorthand.remove_prefix(kRemotesPrefix.size());
    }
    auto remotes_res = co_await repo.ListRemotesAsync();
    if (remotes_res.Succeeded()) {
      for (const auto& r : remotes_res.Value()) {
        if (shorthand.size() > r.name.size() + 1 && shorthand.starts_with(r.name) &&
            shorthand[r.name.size()] == '/') {
          co_return IoResult<std::pair<std::string, std::string>>::Success(
              {r.name, std::string(shorthand.substr(r.name.size() + 1))});
        }
      }
    }
    const std::size_t slash = shorthand.find('/');
    if (slash == std::string_view::npos || slash == 0 || slash + 1 >= shorthand.size()) {
      co_return IoResult<std::pair<std::string, std::string>>::Failure(
          {IoErrorCode::NotFound, "Invalid remote-tracking branch reference"});
    }
    co_return IoResult<std::pair<std::string, std::string>>::Success(
        {std::string(shorthand.substr(0, slash)), std::string(shorthand.substr(slash + 1))});
  }

  Task<IoResult<std::string>> ResolveRemoteNameAsync(const git::Repository& repo, std::string preferred,
      const std::optional<std::string>& upstream_ref) const {
    if (!preferred.empty()) {
      co_return IoResult<std::string>::Success(std::move(preferred));
    }
    if (upstream_ref && !upstream_ref->empty()) {
      auto split = co_await SplitRemoteTrackingRefAsync(repo, *upstream_ref);
      if (split.Succeeded() && !split->first.empty()) {
        co_return IoResult<std::string>::Success(split->first);
      }
    }
    auto remotes_res = co_await repo.ListRemotesAsync();
    if (!remotes_res.Succeeded()) {
      co_return IoResult<std::string>::Failure(ToIoError(remotes_res.Error()));
    }
    if (remotes_res->empty()) {
      co_return IoResult<std::string>::Failure({IoErrorCode::NotFound, "No Git remote configured"});
    }
    for (const auto& r : remotes_res.Value()) {
      if (r.name == "origin") {
        co_return IoResult<std::string>::Success(r.name);
      }
    }
    co_return IoResult<std::string>::Success(remotes_res->front().name);
  }

  template <class Outcome>
  Task<Outcome> RunTransferAsync(git::Transfer<Outcome> transfer, detail::GitTransferKind kind) {
    struct CleanupGuard final {
      std::shared_ptr<Impl> owner;
      ~CleanupGuard() {
        if (owner) {
          {
            std::lock_guard lock(owner->mutex);
            owner->cancel_active_transfer = nullptr;
          }
          owner->transfer_status.Set(detail::GitTransferStatus{});
        }
      }
    } cleanup{shared_from_this()};

    {
      std::lock_guard lock(mutex);
      cancel_active_transfer = [transfer]() -> bool { return transfer.RequestStop(); };
    }
    transfer_status.Set(detail::GitTransferStatus{.active = true, .kind = kind});

    git::TransferSubscription sub;
    if (task_scope) {
      auto last_challenge = std::make_shared<std::atomic<std::uint64_t>>(0);
      std::weak_ptr<Impl> weak_self = shared_from_this();
      sub = transfer.Observe(*task_scope, [weak_self, transfer, kind, last_challenge](git::TransferSnapshot snap) {
        auto self = weak_self.lock();
        if (!self) {
          return;
        }
        detail::GitTransferStatus next{.active = true, .kind = kind};
        switch (snap.phase) {
          case git::TransferPhase::Receiving:
          case git::TransferPhase::Packing:
          case git::TransferPhase::Sending:
            next.completed = snap.completed;
            next.total = snap.total;
            break;
          case git::TransferPhase::AwaitingAuthentication:
            next.authenticating = true;
            break;
          default:
            break;
        }
        self->transfer_status.Set(next);

        if (snap.authentication) {
          const auto& auth = *snap.authentication;
          const std::uint64_t prev = last_challenge->exchange(auth.id);
          if (prev != auth.id) {
            detail::GitAuthChallenger challenger;
            {
              std::lock_guard lock(self->mutex);
              challenger = self->auth_challenger;
            }
            const bool allows_userpass =
                (auth.allowed & static_cast<unsigned>(git::CredentialKind::UserPassword)) != 0U;
            if (challenger && allows_userpass) {
              detail::GitAuthPrompt prompt{
                  .endpoint = auth.endpoint,
                  .suggested_username = auth.username,
                  .rejected = auth.rejected,
              };
              const std::uint64_t cid = auth.id;
              challenger(std::move(prompt), [transfer, cid](std::optional<detail::GitAuthCredentials> creds) {
                if (!creds) {
                  (void)transfer.AnswerAuth(cid, std::nullopt);
                  return;
                }
                git::Credential gc;
                gc.kind = git::CredentialKind::UserPassword;
                gc.username = std::move(creds->username);
                gc.secret = std::move(creds->password);
                (void)transfer.AnswerAuth(cid, std::move(gc));
              });
            } else {
              (void)transfer.AnswerAuth(auth.id, std::nullopt);
            }
          }
        }
      });
    }

    co_return co_await transfer.WaitAsync();
  }
#endif

  void PublishSummary(GitRepositorySummary next) {
    std::string branch_label = next.is_repository ? next.branch_name : std::string{};
    status.Set(std::move(next));
    branch.Set(std::move(branch_label));
  }
};

IdeGitService::IdeGitService(std::shared_ptr<VfsRegistry> vfs, std::optional<TaskScope> task_scope)
    : impl_(std::make_shared<Impl>()) {
  impl_->vfs = std::move(vfs);
  impl_->task_scope = std::move(task_scope);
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

void IdeGitService::CloseRepository() {
#if defined(HUXERUI_IDE_HAS_GIT)
  {
    std::lock_guard lock(impl_->mutex);
    impl_->repository.reset();
    impl_->last_commit_precondition = {};
  }
#endif
  impl_->PublishSummary({});
}

Task<IoResult<GitRepositorySummary>> IdeGitService::OpenRepositoryAsync(std::shared_ptr<VirtualFile> root) {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)root;
  impl_->PublishSummary({});
  co_return IoResult<GitRepositorySummary>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
#else
  if (!root) {
    CloseRepository();
    co_return IoResult<GitRepositorySummary>::Success(GitRepositorySummary{});
  }

  std::optional<git::RepositorySource> source;
  if (const auto local = root->TryLocalFile()) {
    source = *local;
  } else if (const auto ref = root->TryFileReference()) {
    source = *ref;
  }
  if (!source) {
    CloseRepository();
    co_return IoResult<GitRepositorySummary>::Success(GitRepositorySummary{});
  }

  const Impl::BusyGuard busy_guard(impl_);
  const std::string next_root_uri = NormalizeUri(root->Uri());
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
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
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
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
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
  auto status = co_await repo->StatusAsync(git::StatusQuery{.include_untracked = true, .include_ignored = true});
  if (!status.Succeeded()) {
    co_return IoResult<GitRepositorySummary>::Failure(ToIoError(status.Error()));
  }

  GitRepositorySummary summary;
  summary.is_repository = true;
  if (info->work_directory) {
    summary.work_directory_uri = LocalPathToUri(info->work_directory->Path());
  }
  summary.branch_name = FormatBranchLabel(status->head);
  summary.detached = (status->head.kind == git::HeadKind::Detached);
  if (info->upstream && !info->upstream->empty()) {
    summary.upstream_name = FormatUpstreamLabel(*info->upstream);
  }
  if (auto remotes = co_await repo->ListRemotesAsync(); remotes.Succeeded()) {
    summary.has_remote = !remotes->empty();
  }
  if (info->upstream && !info->upstream->empty() && info->head.target) {
    if (auto up_oid = co_await repo->ResolveRevisionAsync(*info->upstream); up_oid.Succeeded()) {
      if (auto reach = co_await repo->CompareReachabilityAsync(*info->head.target, up_oid.Value()); reach.Succeeded()) {
        summary.ahead = reach->ahead;
        summary.behind = reach->behind;
      }
    }
  }

  summary.changes.reserve(status->files.size());
  for (const git::FileStatus& entry : status->files) {
    if (entry.ignored && !entry.staged && !entry.unstaged && !entry.conflicted && !entry.deleted) {
      std::string ignored = entry.path;
      while (!ignored.empty() && ignored.back() == '/') {
        ignored.pop_back();
      }
      if (!ignored.empty()) {
        summary.ignored_paths.push_back(std::move(ignored));
      }
      continue;
    }
    if (entry.conflicted) {
      ++summary.conflict_count;
    }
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

  if (info->operation || summary.conflict_count > 0) {
    if (info->operation) {
      summary.active_operation = MapOperationKind(*info->operation);
    }
    if (auto op_res = co_await repo->ReadOperationAsync(); op_res.Succeeded() && op_res->has_value()) {
      const git::OperationSnapshot& op = op_res->value();
      summary.active_operation = MapOperationKind(op.kind);
      summary.can_continue_operation = op.can_continue;
      summary.can_abort_operation = op.can_abort;
      summary.can_skip_operation = op.can_skip;
      for (const auto& conflict : op.conflicts) {
        auto it = std::find_if(summary.changes.begin(), summary.changes.end(),
                               [&](const GitFileChange& ch) { return ch.path == conflict.path; });
        if (it == summary.changes.end()) {
          summary.changes.push_back(GitFileChange{
              .path = conflict.path,
              .previous_path = conflict.path,
              .conflicted = true,
          });
        } else {
          it->conflicted = true;
        }
      }
      summary.conflict_count = 0;
      for (const auto& ch : summary.changes) {
        if (ch.conflicted) {
          ++summary.conflict_count;
        }
      }
      summary.conflict_count = std::max(summary.conflict_count, op.conflicts.size());
    }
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
    if ((ch.unstaged || ch.untracked) && !ch.conflicted) {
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
  co_return IoResult<std::string>::Failure({IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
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
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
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
        .name = FormatUpstreamLabel(b.name),
        .upstream = b.upstream ? FormatUpstreamLabel(*b.upstream) : std::string{},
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
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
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
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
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

Task<IoResult<GitRepositorySummary>> IdeGitService::CheckoutRemoteBranchAsync(std::string remote_branch) {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)remote_branch;
  co_return IoResult<GitRepositorySummary>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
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
  auto split = co_await impl_->SplitRemoteTrackingRefAsync(*repo, remote_branch);
  if (!split.Succeeded()) {
    co_return IoResult<GitRepositorySummary>::Failure(split.Error());
  }
  const std::string& remote_name = split->first;
  const std::string& local_name = split->second;
  if (local_name.empty() || local_name == "HEAD") {
    co_return IoResult<GitRepositorySummary>::Failure(
        {IoErrorCode::Io, "Cannot check out symbolic remote HEAD reference"});
  }
  const std::string tracking_shorthand = remote_name + "/" + local_name;

  auto branches = co_await repo->ListBranchesAsync();
  if (!branches.Succeeded()) {
    co_return IoResult<GitRepositorySummary>::Failure(ToIoError(branches.Error()));
  }

  bool local_exists = false;
  std::optional<git::ObjectId> remote_target;
  for (const auto& b : branches.Value()) {
    const std::string short_name = FormatUpstreamLabel(b.name);
    if (!b.remote && short_name == local_name) {
      local_exists = true;
    } else if (b.remote && short_name == tracking_shorthand) {
      remote_target = b.target;
    }
  }

  if (local_exists) {
    co_return co_await SwitchBranchAsync(local_name);
  }

  if (!remote_target) {
    auto resolved = co_await repo->ResolveRevisionAsync("refs/remotes/" + tracking_shorthand);
    if (!resolved.Succeeded()) {
      co_return IoResult<GitRepositorySummary>::Failure(ToIoError(resolved.Error()));
    }
    remote_target = resolved.Value();
  }

  auto created = co_await repo->CreateBranchAsync(local_name, *remote_target);
  if (!created.report.Succeeded()) {
    co_return IoResult<GitRepositorySummary>::Failure(
        ReportToIoError(created.report, "Failed to create local tracking branch"));
  }
  auto up_res = co_await repo->SetUpstreamAsync(local_name, tracking_shorthand);
  if (!up_res.report.Succeeded()) {
    co_return IoResult<GitRepositorySummary>::Failure(
        ReportToIoError(up_res.report, "Failed to configure upstream tracking branch"));
  }
  co_return co_await SwitchBranchAsync(local_name);
#endif
}

Task<IoResult<GitRepositorySummary>> IdeGitService::DeleteBranchAsync(std::string branch_name) {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)branch_name;
  co_return IoResult<GitRepositorySummary>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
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
  auto branches = co_await repo->ListBranchesAsync();
  if (!branches.Succeeded()) {
    co_return IoResult<GitRepositorySummary>::Failure(ToIoError(branches.Error()));
  }
  const std::string wanted_name = FormatUpstreamLabel(branch_name);
  const auto it = std::find_if(branches->begin(), branches->end(), [&](const git::BranchInfo& b) {
    return !b.remote && FormatUpstreamLabel(b.name) == wanted_name;
  });
  if (it == branches->end()) {
    co_return IoResult<GitRepositorySummary>::Failure(
        {IoErrorCode::NotFound, "Local branch not found: " + wanted_name});
  }
  if (it->is_head) {
    co_return IoResult<GitRepositorySummary>::Failure(
        {IoErrorCode::Io, "Cannot delete the currently checked-out branch"});
  }
  auto deleted = co_await repo->DeleteBranchAsync(wanted_name, it->target);
  if (!deleted.report.Succeeded()) {
    co_return IoResult<GitRepositorySummary>::Failure(
        ReportToIoError(deleted.report, "Failed to delete local branch"));
  }
  co_return co_await RefreshStatusAsync();
#endif
}

Task<IoResult<GitIntegrationResult>> IdeGitService::MergeBranchAsync(std::string branch_name) {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)branch_name;
  co_return IoResult<GitIntegrationResult>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
#else
  std::optional<git::Repository> repo;
  {
    std::lock_guard lock(impl_->mutex);
    repo = impl_->repository;
  }
  if (!repo) {
    co_return IoResult<GitIntegrationResult>::Failure({IoErrorCode::NotFound, "No active Git repository"});
  }
  const Impl::BusyGuard busy_guard(impl_);
  auto info = co_await repo->InspectAsync();
  if (!info.Succeeded()) {
    co_return IoResult<GitIntegrationResult>::Failure(ToIoError(info.Error()));
  }
  co_await impl_->EnsureRepoIdentityAsync(*repo);
  auto target = co_await repo->ResolveRevisionAsync(branch_name);
  if (!target.Succeeded()) {
    co_return IoResult<GitIntegrationResult>::Failure(ToIoError(target.Error()));
  }
  auto outcome = co_await repo->MergeAsync(target.Value(), info->head);
  if (outcome.report.status == git::WriteStatus::NeedsResolution) {
    auto refreshed = co_await RefreshStatusAsync();
    if (!refreshed.Succeeded()) {
      co_return IoResult<GitIntegrationResult>::Failure(refreshed.Error());
    }
    co_return IoResult<GitIntegrationResult>::Success(GitIntegrationResult{
        .summary = std::move(refreshed).Value(),
        .has_conflicts = true,
        .message = "Merge conflicts detected",
    });
  }
  if (!outcome.report.Succeeded()) {
    (void)co_await RefreshStatusAsync();
    co_return IoResult<GitIntegrationResult>::Failure(ReportToIoError(outcome.report, "Merge failed"));
  }
  auto refreshed = co_await RefreshStatusAsync();
  if (!refreshed.Succeeded()) {
    co_return IoResult<GitIntegrationResult>::Failure(refreshed.Error());
  }
  co_return IoResult<GitIntegrationResult>::Success(GitIntegrationResult{
      .summary = std::move(refreshed).Value(),
      .has_conflicts = false,
      .message = outcome.report.status == git::WriteStatus::NoChange ? "Already up to date" : "Merge completed",
  });
#endif
}

Task<IoResult<GitRepositorySummary>> IdeGitService::FetchAsync(std::string remote, bool prune) {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)remote;
  (void)prune;
  co_return IoResult<GitRepositorySummary>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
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
  auto target_remote = co_await impl_->ResolveRemoteNameAsync(*repo, std::move(remote), info->upstream);
  if (!target_remote.Succeeded()) {
    co_return IoResult<GitRepositorySummary>::Failure(target_remote.Error());
  }
  git::FetchRequest req;
  req.remote = target_remote.Value();
  req.prune = prune;
  auto transfer_res = impl_->service.StartFetch(*repo, std::move(req));
  if (!transfer_res.Succeeded()) {
    co_return IoResult<GitRepositorySummary>::Failure(ToIoError(transfer_res.Error()));
  }
  auto outcome = co_await impl_->RunTransferAsync(transfer_res.Value(), detail::GitTransferKind::Fetch);
  if (!outcome.report.Succeeded()) {
    (void)co_await RefreshStatusAsync();
    co_return IoResult<GitRepositorySummary>::Failure(ReportToIoError(outcome.report, "Fetch failed"));
  }
  co_return co_await RefreshStatusAsync();
#endif
}

Task<IoResult<GitIntegrationResult>> IdeGitService::PullAsync(GitPullMode mode) {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)mode;
  co_return IoResult<GitIntegrationResult>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
#else
  std::optional<git::Repository> repo;
  {
    std::lock_guard lock(impl_->mutex);
    repo = impl_->repository;
  }
  if (!repo) {
    co_return IoResult<GitIntegrationResult>::Failure({IoErrorCode::NotFound, "No active Git repository"});
  }
  const Impl::BusyGuard busy_guard(impl_);
  auto info = co_await repo->InspectAsync();
  if (!info.Succeeded()) {
    co_return IoResult<GitIntegrationResult>::Failure(ToIoError(info.Error()));
  }
  if (info->head.kind == git::HeadKind::Detached) {
    co_return IoResult<GitIntegrationResult>::Failure(
        {IoErrorCode::Io, "Cannot pull while HEAD is detached"});
  }
  if (!info->upstream || info->upstream->empty()) {
    co_return IoResult<GitIntegrationResult>::Failure(
        {IoErrorCode::NotFound, "Current branch has no upstream tracking branch configured"});
  }
  auto target_remote = co_await impl_->ResolveRemoteNameAsync(*repo, {}, info->upstream);
  if (!target_remote.Succeeded()) {
    co_return IoResult<GitIntegrationResult>::Failure(target_remote.Error());
  }
  co_await impl_->EnsureRepoIdentityAsync(*repo);

  git::PullRequest req;
  req.fetch.remote = target_remote.Value();
  req.expected = info->head;
  req.upstream_ref = *info->upstream;
  switch (mode) {
    case GitPullMode::Merge: req.mode = git::PullMode::Merge; break;
    case GitPullMode::Rebase: req.mode = git::PullMode::Rebase; break;
    case GitPullMode::FastForwardOnly: req.mode = git::PullMode::FastForwardOnly; break;
  }

  auto transfer_res = impl_->service.StartPull(*repo, std::move(req));
  if (!transfer_res.Succeeded()) {
    co_return IoResult<GitIntegrationResult>::Failure(ToIoError(transfer_res.Error()));
  }
  auto outcome = co_await impl_->RunTransferAsync(transfer_res.Value(), detail::GitTransferKind::Pull);

  const bool needs_resolution = outcome.report.status == git::WriteStatus::NeedsResolution ||
      (outcome.integration && outcome.integration->report.status == git::WriteStatus::NeedsResolution);
  if (needs_resolution) {
    auto refreshed = co_await RefreshStatusAsync();
    if (!refreshed.Succeeded()) {
      co_return IoResult<GitIntegrationResult>::Failure(refreshed.Error());
    }
    co_return IoResult<GitIntegrationResult>::Success(GitIntegrationResult{
        .summary = std::move(refreshed).Value(),
        .has_conflicts = true,
        .message = "Merge conflicts detected",
    });
  }
  if (!outcome.report.Succeeded()) {
    (void)co_await RefreshStatusAsync();
    if (outcome.report.issue) {
      co_return IoResult<GitIntegrationResult>::Failure(ToIoError(*outcome.report.issue));
    }
    if (outcome.integration && outcome.integration->report.issue) {
      co_return IoResult<GitIntegrationResult>::Failure(ToIoError(*outcome.integration->report.issue));
    }
    if (outcome.fetch && outcome.fetch->report.issue) {
      co_return IoResult<GitIntegrationResult>::Failure(ToIoError(*outcome.fetch->report.issue));
    }
    co_return IoResult<GitIntegrationResult>::Failure(ReportToIoError(outcome.report, "Pull failed"));
  }
  auto refreshed = co_await RefreshStatusAsync();
  if (!refreshed.Succeeded()) {
    co_return IoResult<GitIntegrationResult>::Failure(refreshed.Error());
  }
  co_return IoResult<GitIntegrationResult>::Success(GitIntegrationResult{
      .summary = std::move(refreshed).Value(),
      .has_conflicts = false,
      .message = outcome.report.status == git::WriteStatus::NoChange ? "Already up to date" : "Pull completed",
  });
#endif
}

Task<IoResult<GitRepositorySummary>> IdeGitService::PushAsync(std::string remote, bool set_upstream_if_missing) {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)remote;
  (void)set_upstream_if_missing;
  co_return IoResult<GitRepositorySummary>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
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
  if (info->head.kind != git::HeadKind::Attached || !info->head.target) {
    co_return IoResult<GitRepositorySummary>::Failure(
        {IoErrorCode::Io, "Cannot push detached or unborn HEAD"});
  }
  const std::string local_branch = FormatBranchLabel(info->head);
  const bool explicit_remote = !remote.empty();
  auto target_remote_res = co_await impl_->ResolveRemoteNameAsync(*repo, std::move(remote), info->upstream);
  if (!target_remote_res.Succeeded()) {
    co_return IoResult<GitRepositorySummary>::Failure(target_remote_res.Error());
  }
  const std::string& target_remote = target_remote_res.Value();

  std::string remote_branch = local_branch;
  if (!explicit_remote && info->upstream && !info->upstream->empty()) {
    if (auto split = co_await impl_->SplitRemoteTrackingRefAsync(*repo, *info->upstream);
        split.Succeeded() && split->first == target_remote && !split->second.empty()) {
      remote_branch = split->second;
    }
  }

  git::PushRequest req;
  req.remote = target_remote;
  req.updates.push_back(git::PushUpdate{
      .source = info->head.target,
      .destination = "refs/heads/" + remote_branch,
      .policy = git::PushPolicy::Normal,
  });

  auto transfer_res = impl_->service.StartPush(*repo, std::move(req));
  if (!transfer_res.Succeeded()) {
    co_return IoResult<GitRepositorySummary>::Failure(ToIoError(transfer_res.Error()));
  }
  auto outcome = co_await impl_->RunTransferAsync(transfer_res.Value(), detail::GitTransferKind::Push);
  if (!outcome.report.Succeeded()) {
    std::string detail;
    for (const auto& ref_res : outcome.references) {
      if (ref_res.status == git::RefPushStatus::Rejected && !ref_res.diagnostic.empty()) {
        detail = ref_res.diagnostic;
        break;
      }
    }
    if (!detail.empty()) {
      co_return IoResult<GitRepositorySummary>::Failure({IoErrorCode::Io, detail});
    }
    co_return IoResult<GitRepositorySummary>::Failure(ReportToIoError(outcome.report, "Push failed"));
  }

  // Refresh the pushed remote-tracking ref so ahead/behind counts and SetUpstreamAsync reflect the push immediately.
  git::FetchRequest track_req;
  track_req.remote = target_remote;
  track_req.refspecs = {"+refs/heads/" + remote_branch + ":refs/remotes/" + target_remote + "/" + remote_branch};
  if (auto track_transfer = impl_->service.StartFetch(*repo, std::move(track_req)); track_transfer.Succeeded()) {
    (void)co_await impl_->RunTransferAsync(track_transfer.Value(), detail::GitTransferKind::Push);
  }
  if (set_upstream_if_missing && (!info->upstream || info->upstream->empty())) {
    (void)co_await repo->SetUpstreamAsync(local_branch, target_remote + "/" + remote_branch);
  }
  co_return co_await RefreshStatusAsync();
#endif
}

bool IdeGitService::CancelActiveTransfer() {
#if !defined(HUXERUI_IDE_HAS_GIT)
  return false;
#else
  std::function<bool()> cancel;
  {
    std::lock_guard lock(impl_->mutex);
    cancel = impl_->cancel_active_transfer;
  }
  return cancel ? cancel() : false;
#endif
}

Task<IoResult<GitRepositorySummary>> IdeGitService::ResolveConflictAsync(std::string repo_relative_path,
    GitConflictResolution resolution) {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)repo_relative_path;
  (void)resolution;
  co_return IoResult<GitRepositorySummary>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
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
  auto op_res = co_await repo->ReadOperationAsync();
  if (!op_res.Succeeded()) {
    co_return IoResult<GitRepositorySummary>::Failure(ToIoError(op_res.Error()));
  }
  if (!op_res->has_value()) {
    co_return IoResult<GitRepositorySummary>::Failure(
        {IoErrorCode::NotFound, "No active merge or rebase operation"});
  }
  git::ResolveRequest req;
  req.expected = op_res->value().version;
  req.path = std::move(repo_relative_path);
  switch (resolution) {
    case GitConflictResolution::Ours: req.resolution = git::Resolution::Ours; break;
    case GitConflictResolution::Theirs: req.resolution = git::Resolution::Theirs; break;
    case GitConflictResolution::Worktree: req.resolution = git::Resolution::Worktree; break;
    case GitConflictResolution::Remove: req.resolution = git::Resolution::Remove; break;
  }
  auto resolved = co_await repo->ResolveConflictAsync(std::move(req));
  if (!resolved.report.Succeeded()) {
    co_return IoResult<GitRepositorySummary>::Failure(
        ReportToIoError(resolved.report, "Failed to resolve conflict"));
  }
  co_return co_await RefreshStatusAsync();
#endif
}

Task<IoResult<GitIntegrationResult>> IdeGitService::ContinueOperationAsync(std::optional<std::string> commit_message) {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)commit_message;
  co_return IoResult<GitIntegrationResult>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
#else
  std::optional<git::Repository> repo;
  {
    std::lock_guard lock(impl_->mutex);
    repo = impl_->repository;
  }
  if (!repo) {
    co_return IoResult<GitIntegrationResult>::Failure({IoErrorCode::NotFound, "No active Git repository"});
  }
  const Impl::BusyGuard busy_guard(impl_);
  auto op_res = co_await repo->ReadOperationAsync();
  if (!op_res.Succeeded()) {
    co_return IoResult<GitIntegrationResult>::Failure(ToIoError(op_res.Error()));
  }
  if (!op_res->has_value()) {
    co_return IoResult<GitIntegrationResult>::Failure(
        {IoErrorCode::NotFound, "No active merge or rebase operation"});
  }
  const git::OperationSnapshot& op = op_res->value();
  if (!op.conflicts.empty() || !op.can_continue) {
    co_return IoResult<GitIntegrationResult>::Failure(
        {IoErrorCode::Io, "Resolve all conflicts before continuing"});
  }
  co_await impl_->EnsureRepoIdentityAsync(*repo);
  auto outcome = co_await repo->ContinueAsync(op.version, std::move(commit_message));
  if (outcome.report.status == git::WriteStatus::NeedsResolution) {
    auto refreshed = co_await RefreshStatusAsync();
    if (!refreshed.Succeeded()) {
      co_return IoResult<GitIntegrationResult>::Failure(refreshed.Error());
    }
    co_return IoResult<GitIntegrationResult>::Success(GitIntegrationResult{
        .summary = std::move(refreshed).Value(),
        .has_conflicts = true,
        .message = "Additional conflicts detected",
    });
  }
  if (!outcome.report.Succeeded()) {
    (void)co_await RefreshStatusAsync();
    co_return IoResult<GitIntegrationResult>::Failure(ReportToIoError(outcome.report, "Failed to continue operation"));
  }
  auto refreshed = co_await RefreshStatusAsync();
  if (!refreshed.Succeeded()) {
    co_return IoResult<GitIntegrationResult>::Failure(refreshed.Error());
  }
  co_return IoResult<GitIntegrationResult>::Success(GitIntegrationResult{
      .summary = std::move(refreshed).Value(),
      .has_conflicts = false,
      .message = "Operation completed",
  });
#endif
}

Task<IoResult<GitRepositorySummary>> IdeGitService::AbortOperationAsync() {
#if !defined(HUXERUI_IDE_HAS_GIT)
  co_return IoResult<GitRepositorySummary>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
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
  auto op_res = co_await repo->ReadOperationAsync();
  if (!op_res.Succeeded()) {
    co_return IoResult<GitRepositorySummary>::Failure(ToIoError(op_res.Error()));
  }
  if (!op_res->has_value()) {
    co_return IoResult<GitRepositorySummary>::Failure(
        {IoErrorCode::NotFound, "No active merge or rebase operation"});
  }
  auto outcome = co_await repo->AbortAsync(op_res->value().version, true);
  if (!outcome.report.Succeeded()) {
    (void)co_await RefreshStatusAsync();
    co_return IoResult<GitRepositorySummary>::Failure(ReportToIoError(outcome.report, "Failed to abort operation"));
  }
  co_return co_await RefreshStatusAsync();
#endif
}

Task<IoResult<GitIntegrationResult>> IdeGitService::SkipOperationAsync() {
#if !defined(HUXERUI_IDE_HAS_GIT)
  co_return IoResult<GitIntegrationResult>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
#else
  std::optional<git::Repository> repo;
  {
    std::lock_guard lock(impl_->mutex);
    repo = impl_->repository;
  }
  if (!repo) {
    co_return IoResult<GitIntegrationResult>::Failure({IoErrorCode::NotFound, "No active Git repository"});
  }
  const Impl::BusyGuard busy_guard(impl_);
  auto op_res = co_await repo->ReadOperationAsync();
  if (!op_res.Succeeded()) {
    co_return IoResult<GitIntegrationResult>::Failure(ToIoError(op_res.Error()));
  }
  if (!op_res->has_value()) {
    co_return IoResult<GitIntegrationResult>::Failure(
        {IoErrorCode::NotFound, "No active merge or rebase operation"});
  }
  if (!op_res->value().can_skip) {
    co_return IoResult<GitIntegrationResult>::Failure(
        {IoErrorCode::Unsupported, "Current operation does not support skipping"});
  }
  co_await impl_->EnsureRepoIdentityAsync(*repo);
  auto outcome = co_await repo->SkipAsync(op_res->value().version);
  if (outcome.report.status == git::WriteStatus::NeedsResolution) {
    auto refreshed = co_await RefreshStatusAsync();
    if (!refreshed.Succeeded()) {
      co_return IoResult<GitIntegrationResult>::Failure(refreshed.Error());
    }
    co_return IoResult<GitIntegrationResult>::Success(GitIntegrationResult{
        .summary = std::move(refreshed).Value(),
        .has_conflicts = true,
        .message = "Additional conflicts detected",
    });
  }
  if (!outcome.report.Succeeded()) {
    (void)co_await RefreshStatusAsync();
    co_return IoResult<GitIntegrationResult>::Failure(ReportToIoError(outcome.report, "Failed to skip step"));
  }
  auto refreshed = co_await RefreshStatusAsync();
  if (!refreshed.Succeeded()) {
    co_return IoResult<GitIntegrationResult>::Failure(refreshed.Error());
  }
  co_return IoResult<GitIntegrationResult>::Success(GitIntegrationResult{
      .summary = std::move(refreshed).Value(),
      .has_conflicts = false,
      .message = "Skipped current step",
  });
#endif
}

Task<IoResult<std::vector<GitCommitEntry>>> IdeGitService::RecentCommitsAsync(std::uint32_t limit) const {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)limit;
  co_return IoResult<std::vector<GitCommitEntry>>::Failure(
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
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
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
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

Task<IoResult<std::string>> IdeGitService::ReadCommitFileTextAsync(std::string revision,
    std::string repo_relative_path) const {
#if !defined(HUXERUI_IDE_HAS_GIT)
  (void)revision;
  (void)repo_relative_path;
  co_return IoResult<std::string>::Failure({IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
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
  co_return IoResult<std::string>::Failure({IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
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
      {IoErrorCode::Unsupported, "Git integration is unavailable in this build"});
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

namespace detail {

void GitInternal::SetAuthChallenger(IdeGitService& git, GitAuthChallenger challenger) {
  std::lock_guard lock(git.impl_->mutex);
  git.impl_->auth_challenger = std::move(challenger);
}

GitTransferStatus GitInternal::TransferStatus(const IdeGitService& git) {
  return git.impl_->transfer_status.Get();
}

State<GitTransferStatus> GitInternal::ObservableTransferStatus(const IdeGitService& git) {
  return git.impl_->transfer_status.Observable();
}

std::vector<GitConflictBlock> GitInternal::ParseConflictBlocks(std::string_view text) {
  std::vector<GitConflictBlock> blocks;
  if (text.find("<<<<<<<") == std::string_view::npos) {
    return blocks;
  }
  const auto lines = SplitLinesWithSpans(text);
  enum class State { Outside, Current, Base, Incoming };
  State state = State::Outside;
  GitConflictBlock cur{};

  for (std::size_t i = 0; i < lines.size(); ++i) {
    const std::string_view line = text.substr(lines[i].start, lines[i].content_end - lines[i].start);
    const bool is_start = line.starts_with("<<<<<<<") && (line.size() == 7 || line[7] == ' ');
    const bool is_base = line.starts_with("|||||||") && (line.size() == 7 || line[7] == ' ');
    const bool is_sep = (line == "=======");
    const bool is_end = line.starts_with(">>>>>>>") && (line.size() == 7 || line[7] == ' ');

    if (is_start) {
      cur = GitConflictBlock{};
      cur.start_line = static_cast<std::uint32_t>(i);
      cur.current_label = TrimMarkerLabel(line.substr(7));
      state = State::Current;
      continue;
    }
    if (state == State::Current && is_base) {
      cur.has_base = true;
      cur.base_line = static_cast<std::uint32_t>(i);
      state = State::Base;
      continue;
    }
    if ((state == State::Current || state == State::Base) && is_sep) {
      cur.separator_line = static_cast<std::uint32_t>(i);
      state = State::Incoming;
      continue;
    }
    if (state == State::Incoming && is_end) {
      cur.end_line = static_cast<std::uint32_t>(i);
      cur.incoming_label = TrimMarkerLabel(line.substr(7));
      blocks.push_back(std::move(cur));
      cur = GitConflictBlock{};
      state = State::Outside;
      continue;
    }
  }
  return blocks;
}

std::optional<sdk::TextEdit> GitInternal::BuildConflictResolutionEdit(std::string_view text,
    const GitConflictBlock& block, GitConflictChoice choice) {
  const auto lines = SplitLinesWithSpans(text);
  if (block.end_line >= lines.size() || block.start_line >= block.separator_line ||
      block.separator_line >= block.end_line) {
    return std::nullopt;
  }
  if (block.has_base && (block.base_line <= block.start_line || block.base_line >= block.separator_line)) {
    return std::nullopt;
  }

  const bool use_crlf = lines[block.start_line].has_crlf;
  const std::string_view eol = use_crlf ? "\r\n" : "\n";

  const std::uint32_t current_end = block.has_base ? block.base_line : block.separator_line;
  std::vector<std::string_view> chosen;
  if (choice == GitConflictChoice::Current || choice == GitConflictChoice::Both) {
    for (std::uint32_t ln = block.start_line + 1; ln < current_end; ++ln) {
      chosen.push_back(text.substr(lines[ln].start, lines[ln].content_end - lines[ln].start));
    }
  }
  if (choice == GitConflictChoice::Incoming || choice == GitConflictChoice::Both) {
    for (std::uint32_t ln = block.separator_line + 1; ln < block.end_line; ++ln) {
      chosen.push_back(text.substr(lines[ln].start, lines[ln].content_end - lines[ln].start));
    }
  }

  if (chosen.empty()) {
    if (block.end_line + 1 < lines.size()) {
      return sdk::TextEdit{
          .range = TextRange{TextPosition{block.start_line, 0}, TextPosition{block.end_line + 1, 0}},
          .new_text = {},
      };
    }
    if (block.start_line > 0) {
      const auto& prev = lines[block.start_line - 1];
      const auto& last = lines[block.end_line];
      const std::uint32_t prev_col = Utf16CodeUnits(text.substr(prev.start, prev.content_end - prev.start));
      const std::uint32_t last_col = Utf16CodeUnits(text.substr(last.start, last.content_end - last.start));
      return sdk::TextEdit{
          .range = TextRange{TextPosition{block.start_line - 1, prev_col}, TextPosition{block.end_line, last_col}},
          .new_text = {},
      };
    }
    const auto& last = lines[block.end_line];
    const std::uint32_t last_col = Utf16CodeUnits(text.substr(last.start, last.content_end - last.start));
    return sdk::TextEdit{
        .range = TextRange{TextPosition{0, 0}, TextPosition{block.end_line, last_col}},
        .new_text = {},
    };
  }

  std::string replacement;
  for (std::size_t i = 0; i < chosen.size(); ++i) {
    if (i > 0) {
      replacement.append(eol);
    }
    replacement.append(chosen[i]);
  }
  const auto& last = lines[block.end_line];
  const std::uint32_t last_col = Utf16CodeUnits(text.substr(last.start, last.content_end - last.start));
  return sdk::TextEdit{
      .range = TextRange{TextPosition{block.start_line, 0}, TextPosition{block.end_line, last_col}},
      .new_text = std::move(replacement),
  };
}

} // namespace detail

} // namespace huxerui::ide
