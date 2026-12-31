#include <huxerui/ide/vfs.h>
#include <huxerui/ide/uri.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <sstream>
#include <utility>

namespace huxerui::ide {
namespace {

std::string ToLowerAscii(std::string_view text) {
  std::string lowered;
  lowered.reserve(text.size());
  for (const char ch : text) {
    lowered.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return lowered;
}

std::string BasenameOf(std::string_view uri_or_path) {
  std::string_view s = uri_or_path;
  while (s.size() > 1 && (s.back() == '/' || s.back() == '\\')) {
    s.remove_suffix(1);
  }
  const std::size_t slash = s.find_last_of("/\\");
  if (slash == std::string_view::npos) {
    return std::string(s);
  }
  return std::string(s.substr(slash + 1));
}

VirtualFileKind ConvertFileType(FileType type) noexcept {
  switch (type) {
    case FileType::File:
      return VirtualFileKind::File;
    case FileType::Directory:
      return VirtualFileKind::Directory;
    default:
      return VirtualFileKind::Other;
  }
}

std::optional<std::int64_t> TimePointToEpochMs(const std::optional<std::chrono::system_clock::time_point>& tp) {
  if (!tp) {
    return std::nullopt;
  }
  return std::chrono::duration_cast<std::chrono::milliseconds>(tp->time_since_epoch()).count();
}

std::string NormalizeRelativeMemoryPath(std::string_view input) {
  std::string path(input);
  std::replace(path.begin(), path.end(), '\\', '/');
  while (!path.empty() && path.front() == '/') {
    path.erase(path.begin());
  }
  while (!path.empty() && path.back() == '/') {
    path.pop_back();
  }
  // Collapse duplicate slashes.
  std::string collapsed;
  collapsed.reserve(path.size());
  bool prev_slash = false;
  for (const char ch : path) {
    if (ch == '/') {
      if (!prev_slash) {
        collapsed.push_back(ch);
      }
      prev_slash = true;
    } else {
      collapsed.push_back(ch);
      prev_slash = false;
    }
  }
  return collapsed;
}

std::string MemoryUriFromRelative(std::string_view rel) {
  const std::string norm = NormalizeRelativeMemoryPath(rel);
  return norm.empty() ? "memory:///" : "memory:///" + norm;
}

bool IsValidSingleSegmentName(std::string_view name) {
  return !name.empty() && name != "." && name != ".." &&
         name.find('/') == std::string_view::npos &&
         name.find('\\') == std::string_view::npos;
}

bool IsSameOrDescendantUri(std::string_view ancestor_uri, std::string_view candidate_uri) {
  const std::string anc = NormalizeUri(ancestor_uri);
  const std::string cand = NormalizeUri(candidate_uri);
  if (anc.empty() || cand.empty()) {
    return false;
  }
  if (cand == anc) {
    return true;
  }
  if (!cand.starts_with(anc)) {
    return false;
  }
  return anc.back() == '/' || cand[anc.size()] == '/';
}

class LocalVirtualFile final : public VirtualFile {
public:
  LocalVirtualFile(File file, VirtualFileKind kind, std::optional<FileReference> retained_ref = std::nullopt)
      : file_(std::move(file)),
        retained_ref_(std::move(retained_ref)),
        uri_(LocalPathToUri(file_.Path())),
        name_(file_.Name().empty() ? file_.Path() : file_.Name()),
        extension_(ExtractExtension(name_)),
        kind_(kind) {
    caps_.can_read = true;
    caps_.can_write = retained_ref_ ? retained_ref_->CanWrite() : true;
    caps_.can_create_children = (kind_ == VirtualFileKind::Directory) && caps_.can_write;
    caps_.can_mutate_tree = caps_.can_write;
#if !defined(__EMSCRIPTEN__)
    caps_.can_map_read_only = (kind_ == VirtualFileKind::File);
#else
    caps_.can_map_read_only = false;
#endif
    caps_.is_local = true;
  }

  const std::string& Uri() const noexcept override { return uri_; }
  std::string_view Scheme() const noexcept override { return "file"; }
  std::string_view Name() const noexcept override { return name_; }
  std::string_view Extension() const noexcept override { return extension_; }
  VirtualFileKind Kind() const noexcept override { return kind_; }
  VirtualFileCapabilities Capabilities() const noexcept override { return caps_; }
  std::optional<File> TryLocalFile() const override { return file_; }
  std::optional<FileReference> TryFileReference() const override { return retained_ref_; }

  Task<IoResult<VirtualFileStat>> StatAsync() const override {
    auto res = co_await file_.StatAsync();
    if (!res.Succeeded()) {
      co_return IoResult<VirtualFileStat>::Failure(res.Error());
    }
    VirtualFileStat st;
    st.kind = ConvertFileType(res->type);
    st.size_bytes = res->size;
    st.modified_epoch_ms = TimePointToEpochMs(res->modified_at);
    st.can_write = caps_.can_write;
    co_return IoResult<VirtualFileStat>::Success(st);
  }

  Task<IoResult<std::vector<std::shared_ptr<VirtualFile>>>> ListChildrenAsync() const override {
    auto children = co_await file_.ListChildrenAsync();
    if (!children.Succeeded()) {
      co_return IoResult<std::vector<std::shared_ptr<VirtualFile>>>::Failure(children.Error());
    }
    std::vector<std::shared_ptr<VirtualFile>> result;
    result.reserve(children->size());
    for (const File& child : children.Value()) {
      auto st = co_await child.StatAsync();
      const VirtualFileKind child_kind = st.Succeeded() ? ConvertFileType(st->type) : VirtualFileKind::File;
      result.push_back(std::make_shared<LocalVirtualFile>(child, child_kind, retained_ref_));
    }
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
      if (a->Kind() != b->Kind()) {
        return a->Kind() == VirtualFileKind::Directory;
      }
      return ToLowerAscii(a->Name()) < ToLowerAscii(b->Name());
    });
    co_return IoResult<std::vector<std::shared_ptr<VirtualFile>>>::Success(std::move(result));
  }

  Task<IoResult<AsyncInputStream>> OpenReadAsync() const override {
    co_return co_await file_.OpenReadAsync();
  }

  Task<IoResult<AsyncOutputStream>> OpenWriteAsync() const override {
    co_return co_await file_.OpenWriteAsync(FileWriteMode::Truncate);
  }

  Task<IoResult<std::shared_ptr<VirtualFile>>> CreateChildFileAsync(std::string name) const override {
    if (kind_ != VirtualFileKind::Directory) {
      co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
          {IoErrorCode::NotDirectory, "Cannot create child inside a non-directory"});
    }
    File child = file_.Child(name);
    if (!co_await child.WriteBytesAsync(Bytes{})) {
      co_return IoResult<std::shared_ptr<VirtualFile>>::Failure({IoErrorCode::Io, "Failed to create child file"});
    }
    co_return IoResult<std::shared_ptr<VirtualFile>>::Success(
        std::make_shared<LocalVirtualFile>(std::move(child), VirtualFileKind::File, retained_ref_));
  }

  Task<IoResult<std::shared_ptr<VirtualFile>>> CreateChildDirectoryAsync(std::string name) const override {
    if (kind_ != VirtualFileKind::Directory) {
      co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
          {IoErrorCode::NotDirectory, "Cannot create directory inside a non-directory"});
    }
    File child = file_.Child(name);
    if (!co_await child.CreateDirectoryAsync()) {
      co_return IoResult<std::shared_ptr<VirtualFile>>::Failure({IoErrorCode::Io, "Failed to create child directory"});
    }
    co_return IoResult<std::shared_ptr<VirtualFile>>::Success(
        std::make_shared<LocalVirtualFile>(std::move(child), VirtualFileKind::Directory, retained_ref_));
  }

  Task<IoResult<void>> DeleteAsync() const override {
    const bool ok = kind_ == VirtualFileKind::Directory ? co_await file_.DeleteRecursivelyAsync()
                                                        : co_await file_.DeleteAsync();
    if (!ok) {
      co_return IoResult<void>::Failure({IoErrorCode::Io, "Failed to delete local entry"});
    }
    co_return IoResult<void>::Success();
  }

  Task<IoResult<std::shared_ptr<VirtualFile>>> RenameAsync(std::string new_name) const override {
    if (!IsValidSingleSegmentName(new_name)) {
      co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
          {IoErrorCode::InvalidEncoding, "Invalid replacement file name"});
    }
    const auto parent = file_.Parent();
    if (!parent) {
      co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
          {IoErrorCode::Unsupported, "Cannot rename filesystem root"});
    }
    File dest = parent->Child(new_name);
    if (!co_await file_.MoveToAsync(dest, false)) {
      co_return IoResult<std::shared_ptr<VirtualFile>>::Failure({IoErrorCode::Io, "Failed to rename entry"});
    }
    co_return IoResult<std::shared_ptr<VirtualFile>>::Success(
        std::make_shared<LocalVirtualFile>(std::move(dest), kind_, retained_ref_));
  }

  Task<IoResult<std::shared_ptr<VirtualFile>>> CopyToAsync(std::shared_ptr<VirtualFile> target_directory,
      std::string new_name) const override {
    if (!target_directory || target_directory->Kind() != VirtualFileKind::Directory) {
      co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
          {IoErrorCode::NotDirectory, "Destination is not a directory"});
    }
    const std::string effective_name = new_name.empty() ? name_ : std::move(new_name);
    if (!IsValidSingleSegmentName(effective_name)) {
      co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
          {IoErrorCode::InvalidEncoding, "Invalid destination file name"});
    }
    if (kind_ == VirtualFileKind::Directory && IsSameOrDescendantUri(uri_, target_directory->Uri())) {
      co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
          {IoErrorCode::Io, "Cannot copy a directory into itself"});
    }
    if (const auto dest_dir_local = target_directory->TryLocalFile()) {
      const File dest = dest_dir_local->Child(effective_name);
      const std::filesystem::path src_path(file_.Path());
      const std::filesystem::path dst_path(dest.Path());
      auto copy_err = co_await RunWorker([src_path, dst_path]() -> std::optional<IoError> {
        std::error_code ec;
        if (std::filesystem::exists(dst_path, ec)) {
          return IoError{IoErrorCode::AlreadyExists, "Destination entry already exists"};
        }
        std::filesystem::copy(src_path, dst_path, std::filesystem::copy_options::recursive, ec);
        if (ec) {
          return IoError{IoErrorCode::Io, "Failed to copy entry: " + ec.message()};
        }
        return std::nullopt;
      });
      if (copy_err) {
        co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(std::move(*copy_err));
      }
      co_return IoResult<std::shared_ptr<VirtualFile>>::Success(
          std::make_shared<LocalVirtualFile>(dest, kind_, target_directory->TryFileReference()));
    }
    co_return co_await VirtualFile::CopyToAsync(std::move(target_directory), effective_name);
  }

  Task<IoResult<std::shared_ptr<VirtualFile>>> MoveToAsync(std::shared_ptr<VirtualFile> target_directory,
      std::string new_name) const override {
    if (!target_directory || target_directory->Kind() != VirtualFileKind::Directory) {
      co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
          {IoErrorCode::NotDirectory, "Destination is not a directory"});
    }
    const std::string effective_name = new_name.empty() ? name_ : std::move(new_name);
    if (!IsValidSingleSegmentName(effective_name)) {
      co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
          {IoErrorCode::InvalidEncoding, "Invalid destination file name"});
    }
    if (kind_ == VirtualFileKind::Directory && IsSameOrDescendantUri(uri_, target_directory->Uri())) {
      co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
          {IoErrorCode::Io, "Cannot move a directory into itself"});
    }
    if (const auto dest_dir_local = target_directory->TryLocalFile()) {
      const File dest = dest_dir_local->Child(effective_name);
      if (NormalizeUri(LocalPathToUri(dest.Path())) == uri_) {
        co_return IoResult<std::shared_ptr<VirtualFile>>::Success(
            std::make_shared<LocalVirtualFile>(dest, kind_, retained_ref_));
      }
      const std::filesystem::path dst_path(dest.Path());
      const bool exists = co_await RunWorker([dst_path]() -> bool {
        std::error_code ec;
        return std::filesystem::exists(dst_path, ec);
      });
      if (exists) {
        co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
            {IoErrorCode::AlreadyExists, "Destination entry already exists"});
      }
      if (co_await file_.MoveToAsync(dest, false)) {
        co_return IoResult<std::shared_ptr<VirtualFile>>::Success(
            std::make_shared<LocalVirtualFile>(dest, kind_, target_directory->TryFileReference()));
      }
      // Cross-device fallback: copy recursively then remove original.
      auto copied = co_await CopyToAsync(target_directory, effective_name);
      if (!copied.Succeeded()) {
        co_return copied;
      }
      auto removed = co_await DeleteAsync();
      if (!removed.Succeeded()) {
        co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(removed.Error());
      }
      co_return copied;
    }
    co_return co_await VirtualFile::MoveToAsync(std::move(target_directory), effective_name);
  }

  Task<IoResult<std::optional<std::shared_ptr<VirtualFile>>>> ParentAsync() const override {
    const auto parent = file_.Parent();
    if (!parent) {
      co_return IoResult<std::optional<std::shared_ptr<VirtualFile>>>::Success(std::nullopt);
    }
    co_return IoResult<std::optional<std::shared_ptr<VirtualFile>>>::Success(
        std::make_shared<LocalVirtualFile>(*parent, VirtualFileKind::Directory, retained_ref_));
  }

private:
  File file_;
  std::optional<FileReference> retained_ref_;
  std::string uri_;
  std::string name_;
  std::string extension_;
  VirtualFileKind kind_;
  VirtualFileCapabilities caps_;
};

class LocalFileSystem final : public VirtualFileSystem {
public:
  std::string_view Scheme() const noexcept override { return "file"; }

  Task<IoResult<std::shared_ptr<VirtualFile>>> ResolveAsync(std::string uri) const override {
    const auto local_path = UriToLocalPath(uri);
    if (!local_path) {
      co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
          {IoErrorCode::InvalidEncoding, "Malformed file:// URI"});
    }
    File file(*local_path);
    auto st = co_await file.StatAsync();
    const VirtualFileKind kind = st.Succeeded() ? ConvertFileType(st->type) : VirtualFileKind::File;
    co_return IoResult<std::shared_ptr<VirtualFile>>::Success(
        std::make_shared<LocalVirtualFile>(std::move(file), kind));
  }

  Task<IoResult<bool>> ExistsAsync(std::string uri) const override {
    const auto local_path = UriToLocalPath(uri);
    if (!local_path) {
      co_return IoResult<bool>::Success(false);
    }
    auto st = co_await File(*local_path).StatAsync();
    co_return IoResult<bool>::Success(st.Succeeded());
  }
};

// ScopedVirtualFile (`ref://`, Android SAF / Web File System Access)

class ScopedFileSystem;

class ScopedVirtualFile final : public VirtualFile, public std::enable_shared_from_this<ScopedVirtualFile> {
public:
  ScopedVirtualFile(std::string uri, FileReference ref, std::weak_ptr<VirtualFile> parent = {},
      std::weak_ptr<ScopedFileSystem> owner = {})
      : uri_(std::move(uri)),
        ref_(std::move(ref)),
        parent_(std::move(parent)),
        owner_(std::move(owner)),
        name_(ref_.Name()),
        extension_(ExtractExtension(name_)),
        kind_(ConvertFileType(ref_.Type())) {
    caps_.can_read = true;
    caps_.can_write = ref_.CanWrite();
    caps_.can_create_children = (kind_ == VirtualFileKind::Directory) && ref_.CanWrite();
    caps_.can_mutate_tree = false;
#if defined(__ANDROID__)
    caps_.can_map_read_only = (kind_ == VirtualFileKind::File);
#else
    caps_.can_map_read_only = false;
#endif
    caps_.is_local = false;
  }

  const std::string& Uri() const noexcept override { return uri_; }
  std::string_view Scheme() const noexcept override { return "ref"; }
  std::string_view Name() const noexcept override { return name_; }
  std::string_view Extension() const noexcept override { return extension_; }
  VirtualFileKind Kind() const noexcept override { return kind_; }
  VirtualFileCapabilities Capabilities() const noexcept override { return caps_; }
  std::optional<File> TryLocalFile() const override { return ref_.AsFile(); }
  std::optional<FileReference> TryFileReference() const override { return ref_; }

  Task<IoResult<VirtualFileStat>> StatAsync() const override {
    VirtualFileStat st;
    st.kind = kind_;
    st.size_bytes = ref_.Size();
    st.modified_epoch_ms = std::nullopt;
    st.can_write = ref_.CanWrite();
    co_return IoResult<VirtualFileStat>::Success(st);
  }

  Task<IoResult<std::vector<std::shared_ptr<VirtualFile>>>> ListChildrenAsync() const override;

  Task<IoResult<AsyncInputStream>> OpenReadAsync() const override {
    co_return co_await ref_.OpenReadAsync();
  }

  Task<IoResult<AsyncOutputStream>> OpenWriteAsync() const override {
    co_return co_await ref_.OpenWriteAsync();
  }

  Task<IoResult<std::shared_ptr<VirtualFile>>> CreateChildDirectoryAsync(std::string name) const override;

  Task<IoResult<std::optional<std::shared_ptr<VirtualFile>>>> ParentAsync() const override {
    co_return IoResult<std::optional<std::shared_ptr<VirtualFile>>>::Success(
        parent_.expired() ? std::nullopt : std::optional<std::shared_ptr<VirtualFile>>(parent_.lock())
    );
  }

private:
  std::string uri_;
  FileReference ref_;
  std::weak_ptr<VirtualFile> parent_;
  std::weak_ptr<ScopedFileSystem> owner_;
  std::string name_;
  std::string extension_;
  VirtualFileKind kind_;
  VirtualFileCapabilities caps_;
};

class ScopedFileSystem final : public VirtualFileSystem, public std::enable_shared_from_this<ScopedFileSystem> {
public:
  std::string_view Scheme() const noexcept override { return "ref"; }

  std::shared_ptr<VirtualFile> Register(FileReference ref, std::weak_ptr<VirtualFile> parent = {}) {
    const std::uint64_t id = next_id_.fetch_add(1, std::memory_order_relaxed);
    std::string uri = "ref:///" + std::to_string(id) + "/" + ref.Name();
    auto vf = std::make_shared<ScopedVirtualFile>(uri, std::move(ref), std::move(parent), weak_from_this());
    std::lock_guard lock(mutex_);
    entries_[uri] = vf;
    return vf;
  }

  Task<IoResult<std::shared_ptr<VirtualFile>>> ResolveAsync(std::string uri) const override {
    const std::string norm = NormalizeUri(uri);
    std::lock_guard lock(mutex_);
    const auto it = entries_.find(norm);
    if (it != entries_.end()) {
      if (auto locked = it->second.lock()) {
        co_return IoResult<std::shared_ptr<VirtualFile>>::Success(std::move(locked));
      }
    }
    co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
        {IoErrorCode::NotFound, "Scoped FileReference URI is no longer registered"});
  }

  Task<IoResult<bool>> ExistsAsync(std::string uri) const override {
    const std::string norm = NormalizeUri(uri);
    std::lock_guard lock(mutex_);
    const auto it = entries_.find(norm);
    co_return IoResult<bool>::Success(it != entries_.end() && !it->second.expired());
  }

private:
  mutable std::mutex mutex_;
  std::atomic<std::uint64_t> next_id_{1};
  std::map<std::string, std::weak_ptr<VirtualFile>, std::less<>> entries_;
};

Task<IoResult<std::vector<std::shared_ptr<VirtualFile>>>> ScopedVirtualFile::ListChildrenAsync() const {
  auto listed = co_await ref_.ListChildrenAsync();
  if (!listed.Succeeded()) {
    co_return IoResult<std::vector<std::shared_ptr<VirtualFile>>>::Failure(listed.Error());
  }
  auto owner = owner_.lock();
  std::vector<std::shared_ptr<VirtualFile>> result;
  result.reserve(listed->size());
  auto self_weak = std::const_pointer_cast<ScopedVirtualFile>(shared_from_this());
  for (const FileReference& child_ref : listed.Value()) {
    if (const auto local = child_ref.AsFile()) {
      result.push_back(std::make_shared<LocalVirtualFile>(*local, ConvertFileType(child_ref.Type()), child_ref));
    } else if (owner) {
      result.push_back(owner->Register(child_ref, self_weak));
    }
  }
  std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
    if (a->Kind() != b->Kind()) {
      return a->Kind() == VirtualFileKind::Directory;
    }
    return ToLowerAscii(a->Name()) < ToLowerAscii(b->Name());
  });
  co_return IoResult<std::vector<std::shared_ptr<VirtualFile>>>::Success(std::move(result));
}

Task<IoResult<std::shared_ptr<VirtualFile>>> ScopedVirtualFile::CreateChildDirectoryAsync(std::string name) const {
  auto created = co_await ref_.CreateDirectoryAsync(name);
  if (!created.Succeeded()) {
    co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(created.Error());
  }
  if (const auto local = created->AsFile()) {
    co_return IoResult<std::shared_ptr<VirtualFile>>::Success(
        std::make_shared<LocalVirtualFile>(*local, VirtualFileKind::Directory, created.Value()));
  }
  if (auto owner = owner_.lock()) {
    auto self_weak = std::const_pointer_cast<ScopedVirtualFile>(shared_from_this());
    co_return IoResult<std::shared_ptr<VirtualFile>>::Success(owner->Register(created.Value(), self_weak));
  }
  co_return IoResult<std::shared_ptr<VirtualFile>>::Failure({IoErrorCode::Io, "ScopedFileSystem unavailable"});
}

} // namespace

// VirtualFile default convenience implementations

Task<IoResult<Bytes>> VirtualFile::ReadAllBytesAsync() const {
  auto stream_res = co_await OpenReadAsync();
  if (!stream_res.Succeeded()) {
    co_return IoResult<Bytes>::Failure(stream_res.Error());
  }
  AsyncInputStream stream = std::move(stream_res).Value();
  Bytes all;
  for (;;) {
    auto chunk = co_await stream.ReadAsync(64 * 1024);
    if (!chunk.Succeeded()) {
      co_return IoResult<Bytes>::Failure(chunk.Error());
    }
    if (chunk->empty()) {
      break;
    }
    all.insert(all.end(), chunk->begin(), chunk->end());
  }
  co_return IoResult<Bytes>::Success(std::move(all));
}

Task<IoResult<std::string>> VirtualFile::ReadTextAsync() const {
  auto bytes = co_await ReadAllBytesAsync();
  if (!bytes.Succeeded()) {
    co_return IoResult<std::string>::Failure(bytes.Error());
  }
  std::string text;
  if (!bytes->empty()) {
    text.assign(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    // Strip leading UTF-8 BOM if present.
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
      text.erase(0, 3);
    }
  }
  co_return IoResult<std::string>::Success(std::move(text));
}

Task<IoResult<void>> VirtualFile::WriteBytesAsync(Bytes data) const {
  auto stream_res = co_await OpenWriteAsync();
  if (!stream_res.Succeeded()) {
    co_return IoResult<void>::Failure(stream_res.Error());
  }
  AsyncOutputStream stream = std::move(stream_res).Value();
  if (!data.empty()) {
    auto written = co_await stream.WriteAsync(std::move(data));
    if (!written.Succeeded()) {
      co_return written;
    }
  }
  co_return co_await stream.CloseAsync();
}

Task<IoResult<void>> VirtualFile::WriteTextAsync(std::string text) const {
  Bytes bytes(text.size());
  if (!text.empty()) {
    std::memcpy(bytes.data(), text.data(), text.size());
  }
  co_return co_await WriteBytesAsync(std::move(bytes));
}

Task<IoResult<std::shared_ptr<VirtualFile>>> VirtualFile::CreateChildFileAsync(std::string) const {
  co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
      {IoErrorCode::Unsupported, "Creating child files is unsupported for this VirtualFile"});
}

Task<IoResult<std::shared_ptr<VirtualFile>>> VirtualFile::CreateChildDirectoryAsync(std::string) const {
  co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
      {IoErrorCode::Unsupported, "Creating child directories is unsupported for this VirtualFile"});
}

Task<IoResult<void>> VirtualFile::DeleteAsync() const {
  co_return IoResult<void>::Failure({IoErrorCode::Unsupported, "Deleting entries is unsupported for this VirtualFile"});
}

Task<IoResult<std::shared_ptr<VirtualFile>>> VirtualFile::RenameAsync(std::string) const {
  co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
      {IoErrorCode::Unsupported, "Renaming entries is unsupported for this VirtualFile"});
}

Task<IoResult<std::shared_ptr<VirtualFile>>> VirtualFile::CopyToAsync(std::shared_ptr<VirtualFile> target_directory,
    std::string new_name) const {
  if (!target_directory || target_directory->Kind() != VirtualFileKind::Directory) {
    co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
        {IoErrorCode::NotDirectory, "Destination is not a directory"});
  }
  const std::string effective_name = new_name.empty() ? std::string(Name()) : std::move(new_name);
  if (!IsValidSingleSegmentName(effective_name)) {
    co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
        {IoErrorCode::InvalidEncoding, "Invalid destination file name"});
  }
  if (Kind() == VirtualFileKind::Directory && IsSameOrDescendantUri(Uri(), target_directory->Uri())) {
    co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
        {IoErrorCode::Io, "Cannot copy a directory into itself"});
  }
  if (Kind() == VirtualFileKind::File) {
    auto bytes = co_await ReadAllBytesAsync();
    if (!bytes.Succeeded()) {
      co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(bytes.Error());
    }
    auto created = co_await target_directory->CreateChildFileAsync(effective_name);
    if (!created.Succeeded()) {
      co_return created;
    }
    auto written = co_await created.Value()->WriteBytesAsync(std::move(bytes).Value());
    if (!written.Succeeded()) {
      (void)co_await created.Value()->DeleteAsync();
      co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(written.Error());
    }
    co_return created;
  }
  if (Kind() == VirtualFileKind::Directory) {
    auto created_dir = co_await target_directory->CreateChildDirectoryAsync(effective_name);
    if (!created_dir.Succeeded()) {
      co_return created_dir;
    }
    auto children = co_await ListChildrenAsync();
    if (!children.Succeeded()) {
      co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(children.Error());
    }
    for (const auto& child : children.Value()) {
      if (!child) {
        continue;
      }
      auto copied_child = co_await child->CopyToAsync(created_dir.Value(), std::string(child->Name()));
      if (!copied_child.Succeeded()) {
        co_return copied_child;
      }
    }
    co_return created_dir;
  }
  co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
      {IoErrorCode::Unsupported, "Copying this VirtualFile kind is unsupported"});
}

Task<IoResult<std::shared_ptr<VirtualFile>>> VirtualFile::MoveToAsync(std::shared_ptr<VirtualFile> target_directory,
    std::string new_name) const {
  if (!Capabilities().can_mutate_tree) {
    co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
        {IoErrorCode::Unsupported, "Moving entries is unsupported for this VirtualFile"});
  }
  if (!target_directory || target_directory->Kind() != VirtualFileKind::Directory) {
    co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
        {IoErrorCode::NotDirectory, "Destination is not a directory"});
  }
  const std::string effective_name = new_name.empty() ? std::string(Name()) : std::move(new_name);
  std::string dest_uri = target_directory->Uri();
  while (!dest_uri.empty() && dest_uri.back() == '/') {
    dest_uri.pop_back();
  }
  dest_uri += "/" + effective_name;
  if (NormalizeUri(dest_uri) == NormalizeUri(Uri())) {
    co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
        {IoErrorCode::AlreadyExists, "Source and destination paths are identical"});
  }
  auto copied = co_await CopyToAsync(std::move(target_directory), effective_name);
  if (!copied.Succeeded()) {
    co_return copied;
  }
  auto removed = co_await DeleteAsync();
  if (!removed.Succeeded()) {
    co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(removed.Error());
  }
  co_return copied;
}

Task<IoResult<std::optional<std::shared_ptr<VirtualFile>>>> VirtualFile::ParentAsync() const {
  co_return IoResult<std::optional<std::shared_ptr<VirtualFile>>>::Success(std::nullopt);
}

// MemoryFileSystem (`memory://`)

struct MemoryEntry {
  VirtualFileKind kind = VirtualFileKind::File;
  std::string content;
  std::int64_t modified_epoch_ms = 0;
};

struct MemoryFileSystem::Impl final {
  class EntryFile final : public VirtualFile {
  public:
    EntryFile(std::shared_ptr<MemoryFileSystem::Impl> store, std::string rel_path, VirtualFileKind kind)
        : store_(std::move(store)),
          rel_path_(NormalizeRelativeMemoryPath(rel_path)),
          uri_(MemoryUriFromRelative(rel_path_)),
          name_(rel_path_.empty() ? "/" : BasenameOf(rel_path_)),
          extension_(ExtractExtension(name_)),
          kind_(kind) {
      caps_.can_read = true;
      caps_.can_write = true;
      caps_.can_create_children = (kind_ == VirtualFileKind::Directory);
      caps_.can_mutate_tree = !rel_path_.empty();
      caps_.can_map_read_only = false;
      caps_.is_local = false;
    }

    const std::string& Uri() const noexcept override { return uri_; }
    std::string_view Scheme() const noexcept override { return "memory"; }
    std::string_view Name() const noexcept override { return name_; }
    std::string_view Extension() const noexcept override { return extension_; }
    VirtualFileKind Kind() const noexcept override { return kind_; }
    VirtualFileCapabilities Capabilities() const noexcept override { return caps_; }

    Task<IoResult<VirtualFileStat>> StatAsync() const override {
      std::lock_guard lock(store_->mutex);
      const auto it = store_->entries.find(rel_path_);
      if (it == store_->entries.end()) {
        co_return IoResult<VirtualFileStat>::Failure({IoErrorCode::NotFound, "Memory entry not found"});
      }
      co_return IoResult<VirtualFileStat>::Success(VirtualFileStat{
          .kind = it->second.kind,
          .size_bytes = static_cast<std::uint64_t>(it->second.content.size()),
          .modified_epoch_ms = it->second.modified_epoch_ms,
          .can_write = true,
      });
    }

    Task<IoResult<std::vector<std::shared_ptr<VirtualFile>>>> ListChildrenAsync() const override {
      if (kind_ != VirtualFileKind::Directory) {
        co_return IoResult<std::vector<std::shared_ptr<VirtualFile>>>::Failure(
            {IoErrorCode::NotDirectory, "Memory entry is not a directory"});
      }
      std::vector<std::shared_ptr<VirtualFile>> children;
      {
        std::lock_guard lock(store_->mutex);
        const std::string prefix = rel_path_.empty() ? std::string{} : rel_path_ + "/";
        for (const auto& [path, entry] : store_->entries) {
          if (path.empty() || path == rel_path_) {
            continue;
          }
          if (!prefix.empty() && !path.starts_with(prefix)) {
            continue;
          }
          const std::string_view remainder(path.data() + prefix.size(), path.size() - prefix.size());
          if (remainder.find('/') != std::string_view::npos) {
            continue;
          }
          children.push_back(std::make_shared<EntryFile>(store_, path, entry.kind));
        }
      }
      std::sort(children.begin(), children.end(), [](const auto& a, const auto& b) {
        if (a->Kind() != b->Kind()) {
          return a->Kind() == VirtualFileKind::Directory;
        }
        return ToLowerAscii(a->Name()) < ToLowerAscii(b->Name());
      });
      co_return IoResult<std::vector<std::shared_ptr<VirtualFile>>>::Success(std::move(children));
    }

    Task<IoResult<AsyncInputStream>> OpenReadAsync() const override {
      std::string snapshot;
      {
        std::lock_guard lock(store_->mutex);
        const auto it = store_->entries.find(rel_path_);
        if (it == store_->entries.end()) {
          co_return IoResult<AsyncInputStream>::Failure({IoErrorCode::NotFound, "Memory file not found"});
        }
        if (it->second.kind == VirtualFileKind::Directory) {
          co_return IoResult<AsyncInputStream>::Failure({IoErrorCode::IsDirectory, "Cannot read memory directory"});
        }
        snapshot = it->second.content;
      }
      auto state = std::make_shared<std::pair<std::string, std::size_t>>(std::move(snapshot), 0);
      co_return IoResult<AsyncInputStream>::Success(AsyncInputStream::FromReader(
          [state](std::stop_token, std::size_t max_bytes) -> Task<IoResult<Bytes>> {
            const std::size_t remaining = state->first.size() - state->second;
            if (remaining == 0) {
              co_return IoResult<Bytes>::Success(Bytes{});
            }
            const std::size_t chunk = std::min(remaining, max_bytes);
            Bytes out(chunk);
            std::memcpy(out.data(), state->first.data() + state->second, chunk);
            state->second += chunk;
            co_return IoResult<Bytes>::Success(std::move(out));
          }
      ));
    }

    Task<IoResult<AsyncOutputStream>> OpenWriteAsync() const override {
      if (kind_ == VirtualFileKind::Directory) {
        co_return IoResult<AsyncOutputStream>::Failure({IoErrorCode::IsDirectory, "Cannot write memory directory"});
      }
      auto buffer = std::make_shared<std::string>();
      auto store = store_;
      const std::string rel = rel_path_;
      co_return IoResult<AsyncOutputStream>::Success(AsyncOutputStream::FromWriter(
          [buffer](std::stop_token, Bytes data) -> Task<IoResult<void>> {
            if (!data.empty()) {
              buffer->append(reinterpret_cast<const char*>(data.data()), data.size());
            }
            co_return IoResult<void>::Success();
          },
          [buffer, store, rel](std::stop_token) -> Task<IoResult<void>> {
            std::lock_guard lock(store->mutex);
            store->EnsureAncestorsLocked(rel);
            store->entries[rel] = MemoryEntry{
                .kind = VirtualFileKind::File,
                .content = *buffer,
                .modified_epoch_ms = MemoryFileSystem::Impl::NowMs(),
            };
            co_return IoResult<void>::Success();
          }
      ));
    }

    Task<IoResult<std::shared_ptr<VirtualFile>>> CreateChildFileAsync(std::string name) const override {
      if (kind_ != VirtualFileKind::Directory) {
        co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
            {IoErrorCode::NotDirectory, "Cannot create child in memory file"});
      }
      const std::string child_rel = rel_path_.empty() ? name : rel_path_ + "/" + name;
      {
        std::lock_guard lock(store_->mutex);
        store_->EnsureAncestorsLocked(child_rel);
        store_->entries[child_rel] =
            MemoryEntry{.kind = VirtualFileKind::File, .modified_epoch_ms = MemoryFileSystem::Impl::NowMs()};
      }
      co_return IoResult<std::shared_ptr<VirtualFile>>::Success(
          std::make_shared<EntryFile>(store_, child_rel, VirtualFileKind::File));
    }

    Task<IoResult<std::shared_ptr<VirtualFile>>> CreateChildDirectoryAsync(std::string name) const override {
      if (kind_ != VirtualFileKind::Directory) {
        co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
            {IoErrorCode::NotDirectory, "Cannot create subdirectory in memory file"});
      }
      const std::string child_rel = rel_path_.empty() ? name : rel_path_ + "/" + name;
      {
        std::lock_guard lock(store_->mutex);
        store_->EnsureAncestorsLocked(child_rel);
        store_->entries[child_rel] =
            MemoryEntry{.kind = VirtualFileKind::Directory, .modified_epoch_ms = MemoryFileSystem::Impl::NowMs()};
      }
      co_return IoResult<std::shared_ptr<VirtualFile>>::Success(
          std::make_shared<EntryFile>(store_, child_rel, VirtualFileKind::Directory));
    }

    Task<IoResult<void>> DeleteAsync() const override {
      std::lock_guard lock(store_->mutex);
      const std::string prefix = rel_path_ + "/";
      for (auto it = store_->entries.begin(); it != store_->entries.end();) {
        if (it->first == rel_path_ || it->first.starts_with(prefix)) {
          it = store_->entries.erase(it);
        } else {
          ++it;
        }
      }
      co_return IoResult<void>::Success();
    }

    Task<IoResult<std::shared_ptr<VirtualFile>>> RenameAsync(std::string new_name) const override {
      const std::size_t slash = rel_path_.rfind('/');
      const std::string parent = slash == std::string::npos ? std::string{} : rel_path_.substr(0, slash);
      const std::string next_rel = parent.empty() ? new_name : parent + "/" + new_name;
      {
        std::lock_guard lock(store_->mutex);
        const auto it = store_->entries.find(rel_path_);
        if (it == store_->entries.end()) {
          co_return IoResult<std::shared_ptr<VirtualFile>>::Failure({IoErrorCode::NotFound, "Memory entry not found"});
        }
        MemoryEntry moved = std::move(it->second);
        store_->entries.erase(it);
        store_->entries[next_rel] = std::move(moved);
      }
      co_return IoResult<std::shared_ptr<VirtualFile>>::Success(std::make_shared<EntryFile>(store_, next_rel, kind_));
    }

    Task<IoResult<std::optional<std::shared_ptr<VirtualFile>>>> ParentAsync() const override {
      if (rel_path_.empty()) {
        co_return IoResult<std::optional<std::shared_ptr<VirtualFile>>>::Success(std::nullopt);
      }
      const std::size_t slash = rel_path_.rfind('/');
      const std::string parent = slash == std::string::npos ? std::string{} : rel_path_.substr(0, slash);
      co_return IoResult<std::optional<std::shared_ptr<VirtualFile>>>::Success(
          std::make_shared<EntryFile>(store_, parent, VirtualFileKind::Directory));
    }

  private:
    std::shared_ptr<MemoryFileSystem::Impl> store_;
    std::string rel_path_;
    std::string uri_;
    std::string name_;
    std::string extension_;
    VirtualFileKind kind_;
    VirtualFileCapabilities caps_;
  };

  mutable std::mutex mutex;
  std::map<std::string, MemoryEntry, std::less<>> entries;

  Impl() {
    entries[""] = MemoryEntry{.kind = VirtualFileKind::Directory, .modified_epoch_ms = NowMs()};
  }

  static std::int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
  }

  void EnsureAncestorsLocked(const std::string& rel) {
    std::size_t slash = rel.find('/');
    while (slash != std::string::npos) {
      const std::string dir = rel.substr(0, slash);
      if (entries.find(dir) == entries.end()) {
        entries[dir] = MemoryEntry{.kind = VirtualFileKind::Directory, .modified_epoch_ms = NowMs()};
      }
      slash = rel.find('/', slash + 1);
    }
  }
};

MemoryFileSystem::MemoryFileSystem() : impl_(std::make_shared<Impl>()) {}
MemoryFileSystem::~MemoryFileSystem() = default;

std::shared_ptr<VirtualFile> MemoryFileSystem::PutFile(std::string relative_path, std::string content) {
  const std::string norm = NormalizeRelativeMemoryPath(relative_path);
  {
    std::lock_guard lock(impl_->mutex);
    impl_->EnsureAncestorsLocked(norm);
    impl_->entries[norm] = MemoryEntry{
        .kind = VirtualFileKind::File,
        .content = std::move(content),
        .modified_epoch_ms = Impl::NowMs(),
    };
  }
  return std::make_shared<Impl::EntryFile>(impl_, norm, VirtualFileKind::File);
}

std::shared_ptr<VirtualFile> MemoryFileSystem::PutDirectory(std::string relative_path) {
  const std::string norm = NormalizeRelativeMemoryPath(relative_path);
  {
    std::lock_guard lock(impl_->mutex);
    impl_->EnsureAncestorsLocked(norm);
    impl_->entries[norm] = MemoryEntry{
        .kind = VirtualFileKind::Directory,
        .modified_epoch_ms = Impl::NowMs(),
    };
  }
  return std::make_shared<Impl::EntryFile>(impl_, norm, VirtualFileKind::Directory);
}

bool MemoryFileSystem::Remove(std::string_view relative_path) {
  const std::string norm = NormalizeRelativeMemoryPath(relative_path);
  std::lock_guard lock(impl_->mutex);
  return impl_->entries.erase(norm) > 0;
}

Task<IoResult<std::shared_ptr<VirtualFile>>> MemoryFileSystem::ResolveAsync(std::string uri) const {
  const std::string norm_uri = NormalizeUri(uri);
  constexpr std::string_view kPrefix = "memory:///";
  if (!norm_uri.starts_with(kPrefix)) {
    co_return IoResult<std::shared_ptr<VirtualFile>>::Failure({IoErrorCode::InvalidEncoding, "Invalid memory:// URI"});
  }
  const std::string rel = NormalizeRelativeMemoryPath(norm_uri.substr(kPrefix.size()));
  VirtualFileKind kind = VirtualFileKind::File;
  {
    std::lock_guard lock(impl_->mutex);
    const auto it = impl_->entries.find(rel);
    if (it == impl_->entries.end()) {
      co_return IoResult<std::shared_ptr<VirtualFile>>::Failure({IoErrorCode::NotFound, "Memory entry not found"});
    }
    kind = it->second.kind;
  }
  co_return IoResult<std::shared_ptr<VirtualFile>>::Success(std::make_shared<Impl::EntryFile>(impl_, rel, kind));
}

Task<IoResult<bool>> MemoryFileSystem::ExistsAsync(std::string uri) const {
  const std::string norm_uri = NormalizeUri(uri);
  constexpr std::string_view kPrefix = "memory:///";
  if (!norm_uri.starts_with(kPrefix)) {
    co_return IoResult<bool>::Success(false);
  }
  const std::string rel = NormalizeRelativeMemoryPath(norm_uri.substr(kPrefix.size()));
  std::lock_guard lock(impl_->mutex);
  co_return IoResult<bool>::Success(impl_->entries.find(rel) != impl_->entries.end());
}

struct VfsRegistry::Impl final {
  mutable std::mutex mutex;
  std::map<std::string, std::shared_ptr<VirtualFileSystem>, std::less<>> schemes;
  std::shared_ptr<MemoryFileSystem> memory_fs;
  std::shared_ptr<ScopedFileSystem> scoped_fs;
};

VfsRegistry::VfsRegistry() : impl_(std::make_shared<Impl>()) {
  impl_->memory_fs = std::make_shared<MemoryFileSystem>();
  impl_->scoped_fs = std::make_shared<ScopedFileSystem>();
  RegisterScheme(std::make_shared<LocalFileSystem>());
  RegisterScheme(impl_->scoped_fs);
  RegisterScheme(impl_->memory_fs);
}

VfsRegistry::~VfsRegistry() = default;

void VfsRegistry::RegisterScheme(std::shared_ptr<VirtualFileSystem> file_system) {
  if (!file_system) {
    return;
  }
  const std::string key = ToLowerAscii(file_system->Scheme());
  std::lock_guard lock(impl_->mutex);
  impl_->schemes[key] = std::move(file_system);
}

std::shared_ptr<VirtualFileSystem> VfsRegistry::FindScheme(std::string_view scheme) const {
  const std::string key = ToLowerAscii(scheme);
  std::lock_guard lock(impl_->mutex);
  const auto it = impl_->schemes.find(key);
  return it != impl_->schemes.end() ? it->second : nullptr;
}

Task<IoResult<std::shared_ptr<VirtualFile>>> VfsRegistry::ResolveAsync(std::string uri) const {
  const std::string norm = NormalizeUri(uri);
  const std::string scheme = ExtractScheme(norm);
  const auto fs = FindScheme(scheme);
  if (!fs) {
    co_return IoResult<std::shared_ptr<VirtualFile>>::Failure(
        {IoErrorCode::Unsupported, "No VirtualFileSystem registered for scheme: " + scheme});
  }
  co_return co_await fs->ResolveAsync(norm);
}

Task<IoResult<bool>> VfsRegistry::ExistsAsync(std::string uri) const {
  const std::string norm = NormalizeUri(uri);
  const std::string scheme = ExtractScheme(norm);
  const auto fs = FindScheme(scheme);
  if (!fs) {
    co_return IoResult<bool>::Success(false);
  }
  co_return co_await fs->ExistsAsync(norm);
}

std::shared_ptr<VirtualFile> VfsRegistry::FromLocalFile(File file, VirtualFileKind kind) const {
  return std::make_shared<LocalVirtualFile>(std::move(file), kind);
}

std::shared_ptr<VirtualFile> VfsRegistry::FromFileReference(FileReference reference) const {
  if (const auto local = reference.AsFile()) {
    return std::make_shared<LocalVirtualFile>(*local, ConvertFileType(reference.Type()), std::move(reference));
  }
  return impl_->scoped_fs->Register(std::move(reference));
}

std::shared_ptr<MemoryFileSystem> VfsRegistry::Memory() const noexcept {
  return impl_->memory_fs;
}

} // namespace huxerui::ide
