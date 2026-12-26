#pragma once

/// @file
/// @brief Scheme-extensible Virtual File System (`VirtualFile`, `VirtualFileSystem`, `VfsRegistry`).
///
/// Unifies file and directory access across local paths (`file://`), platform-scoped grants
/// (`ref://` for Android SAF, Web File System Access, and Apple security-scoped bookmarks),
/// in-memory drafts (`memory://`), read-only Git blobs (`git://`), archives (`archive://`),
/// and remote workspaces (`remote://`).
///
/// Design invariants:
/// - Cheap metadata accessors (`GetUri`, `Scheme`, `Name`, `Extension`, `Kind`, `Capabilities`)
///   are synchronous, immutable, and thread-safe for background indexing and search.
/// - All real storage I/O is asynchronous via HuxerUI `Task<IoResult<...>>`.
/// - Implementations must never retain strong parent-child reference cycles.
/// - Across `Lib-PluginKit` worker boundaries, pass canonical URIs and streams rather than pointers.
///
/// @see huxerui/ide/document.h
/// @see huxerui/ide/workspace.h
/// @see huxerui/ide/git.h

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <huxerui/data.h>
#include <huxerui/file.h>
#include <huxerui/stream.h>
#include <huxerui/task.h>

namespace huxerui::ide {

/// @brief Filesystem entry classification reported by `VirtualFile::Kind()` and `VirtualFileStat`.
enum class VirtualFileKind : std::uint8_t {
  /// Regular byte-stream file.
  File = 0,
  /// Container directory whose direct children can be enumerated via `ListChildrenAsync()`.
  Directory,
  /// Symbolic link entry.
  Symlink,
  /// Special or backend-specific entry (FIFO, socket, device node, or unknown type).
  Other,
};

/// @brief Synchronous capability flags advertised by a `VirtualFile` backend.
///
/// UI commands and services inspect these flags before enabling actions such as Save,
/// New File, Rename, Delete, or zero-copy memory mapping.
struct VirtualFileCapabilities {
  /// `true` when reading file contents or enumerating directory children is supported.
  bool can_read = true;
  /// `true` when overwriting or streaming new contents to this file is permitted.
  bool can_write = false;
  /// `true` when creating child files or subdirectories inside this directory is permitted.
  bool can_create_children = false;
  /// `true` when deleting or renaming/moving this entry is supported.
  bool can_mutate_tree = false;
  /// `true` when zero-copy read-only memory mapping is available (local `File` or Android SAF fd).
  bool can_map_read_only = false;
  /// `true` when backed by a native local filesystem path accessible through `TryLocalFile()`.
  bool is_local = false;

  bool operator==(const VirtualFileCapabilities&) const = default;
};

/// @brief Fresh filesystem metadata returned asynchronously by `VirtualFile::StatAsync()`.
struct VirtualFileStat {
  /// Current entry classification observed on storage.
  VirtualFileKind kind = VirtualFileKind::File;
  /// File size in bytes when known by the backend (`std::nullopt` for directories or unmeasured streams).
  std::optional<std::uint64_t> size_bytes;
  /// Last modification timestamp in milliseconds since the Unix epoch, if available.
  std::optional<std::int64_t> modified_epoch_ms;
  /// `true` when write access is currently permitted by the underlying storage or platform grant.
  bool can_write = false;

  bool operator==(const VirtualFileStat&) const = default;
};

/// @brief Polymorphic handle representing a file or directory across any VFS scheme.
///
/// Immutable metadata accessors (`GetUri`, `Scheme`, `Name`, `Extension`, `Kind`, `Capabilities`)
/// are synchronous and safe to invoke from any thread. All I/O operations return lazy HuxerUI
/// `Task<IoResult<...>>` coroutines and report unsupported operations with
/// `IoErrorCode::Unsupported`. Implementations must never store strong parent-child cycles.
class VirtualFile {
public:
  virtual ~VirtualFile() = default;

  /// @brief Returns the canonical URI uniquely identifying this entry (for example `file:///tmp/a.cpp`).
  /// @return Reference to the immutable canonical URI string.
  virtual const std::string& GetUri() const noexcept = 0;

  /// @brief Returns the lowercase URI scheme without `://` (for example `"file"`, `"ref"`, `"memory"`, `"git"`).
  /// @return Lowercase scheme view valid for the lifetime of this handle.
  virtual std::string_view Scheme() const noexcept = 0;

  /// @brief Returns the display basename of this entry (for example `"main.cpp"`).
  /// @return Basename view valid for the lifetime of this handle.
  virtual std::string_view Name() const noexcept = 0;

  /// @brief Returns the lowercase file extension without leading dot (for example `"cpp"`, `"md"`), or empty.
  /// @return Lowercase extension view valid for the lifetime of this handle.
  virtual std::string_view Extension() const noexcept = 0;

  /// @brief Returns the entry classification captured when this handle was constructed.
  /// @return Cached `VirtualFileKind`.
  virtual VirtualFileKind Kind() const noexcept = 0;

  /// @brief Returns synchronous capability flags governing read, write, tree mutation, and mmap support.
  /// @return Capability bit-structure for this backend entry.
  virtual VirtualFileCapabilities Capabilities() const noexcept = 0;

  /// @brief Returns the underlying local HuxerUI `File` when backed by a native filesystem path.
  /// @return Native `File` handle, or `std::nullopt` for virtual, remote, or opaque scoped entries.
  virtual std::optional<File> TryLocalFile() const { return std::nullopt; }

  /// @brief Returns the underlying platform `FileReference` when backed by a scoped OS grant.
  ///
  /// Used on Android (SAF), Web (File System Access), and Apple sandboxes to persist or restore
  /// permissions across sessions.
  ///
  /// @return Scoped `FileReference`, or `std::nullopt` when not backed by a platform grant.
  virtual std::optional<FileReference> TryFileReference() const { return std::nullopt; }

  /// @brief Queries fresh size, timestamp, kind, and writability metadata asynchronously.
  /// @return Lazy `Task` resolving to `VirtualFileStat` or an `IoError` (such as `IoErrorCode::NotFound`).
  virtual Task<IoResult<VirtualFileStat>> StatAsync() const = 0;

  /// @brief Lists direct child entries of a directory asynchronously.
  /// @return Lazy `Task` resolving to child handles, or `IoErrorCode::NotDirectory` on non-directories.
  virtual Task<IoResult<std::vector<std::shared_ptr<VirtualFile>>>> ListChildrenAsync() const = 0;

  /// @brief Opens an asynchronous byte stream for reading file contents.
  /// @return Lazy `Task` resolving to an open `AsyncInputStream`, or an `IoError`.
  virtual Task<IoResult<AsyncInputStream>> OpenReadAsync() const = 0;

  /// @brief Opens an asynchronous byte stream replacing the file's contents.
  /// @return Lazy `Task` resolving to an open `AsyncOutputStream`, or `IoErrorCode::PermissionDenied` /
  ///         `IoErrorCode::Unsupported` when read-only.
  virtual Task<IoResult<AsyncOutputStream>> OpenWriteAsync() const = 0;

  /// @brief Reads the entire file payload into an owned `Bytes` buffer asynchronously.
  ///
  /// Avoid calling this helper on huge files; prefer streaming via `OpenReadAsync()` or zero-copy
  /// local mapping when `Capabilities().can_map_read_only` is `true`.
  ///
  /// @return Lazy `Task` resolving to the full file bytes, or an `IoError`.
  virtual Task<IoResult<Bytes>> ReadAllBytesAsync() const;

  /// @brief Reads the entire file payload as a UTF-8 `std::string` asynchronously.
  ///
  /// Avoid calling this helper on huge files; prefer streaming or memory-mapped access instead.
  ///
  /// @return Lazy `Task` resolving to the UTF-8 file text, or an `IoError`.
  virtual Task<IoResult<std::string>> ReadTextAsync() const;

  /// @brief Replaces the file's contents with the supplied byte buffer asynchronously.
  /// @param data Owned byte payload written in full.
  /// @return Lazy `Task` resolving to success or an `IoError`.
  virtual Task<IoResult<void>> WriteBytesAsync(Bytes data) const;

  /// @brief Replaces the file's contents with the supplied UTF-8 string asynchronously.
  /// @param text Complete UTF-8 text written in full.
  /// @return Lazy `Task` resolving to success or an `IoError`.
  virtual Task<IoResult<void>> WriteTextAsync(std::string text) const;

  /// @brief Creates an empty child file inside this directory asynchronously.
  /// @param name Single path segment name for the new file.
  /// @return Lazy `Task` resolving to the created child handle, or `IoErrorCode::Unsupported` if unsupported.
  virtual Task<IoResult<std::shared_ptr<VirtualFile>>> CreateChildFileAsync(std::string name) const;

  /// @brief Creates a child subdirectory inside this directory asynchronously.
  /// @param name Single path segment name for the new subdirectory.
  /// @return Lazy `Task` resolving to the created directory handle, or `IoErrorCode::Unsupported` if unsupported.
  virtual Task<IoResult<std::shared_ptr<VirtualFile>>> CreateChildDirectoryAsync(std::string name) const;

  /// @brief Deletes this file or directory from its backing store asynchronously.
  /// @return Lazy `Task` resolving to success, or `IoErrorCode::Unsupported` if tree mutation is unsupported.
  virtual Task<IoResult<void>> DeleteAsync() const;

  /// @brief Renames this entry within its parent directory asynchronously.
  /// @param new_name Replacement basename within the same parent directory.
  /// @return Lazy `Task` resolving to the renamed `VirtualFile` handle, or `IoErrorCode::Unsupported`.
  virtual Task<IoResult<std::shared_ptr<VirtualFile>>> RenameAsync(std::string new_name) const;

  /// @brief Resolves the parent directory handle asynchronously without retaining strong upward pointers.
  /// @return Lazy `Task` resolving to the parent handle, `std::nullopt` at a filesystem root, or an `IoError`.
  virtual Task<IoResult<std::optional<std::shared_ptr<VirtualFile>>>> ParentAsync() const;
};

/// @brief Scheme backend registered with `VfsRegistry` to resolve and probe URIs of one scheme.
///
/// Built-in schemes include `file`, `ref`, `memory`, and `git` (installed by `IdeGitService`).
/// Host applications and plugins may register additional schemes such as `archive` or `remote`.
class VirtualFileSystem {
public:
  virtual ~VirtualFileSystem() = default;

  /// @brief Returns the lowercase URI scheme owned by this backend (without `://`).
  /// @return Lowercase scheme identifier (for example `"file"`, `"memory"`, `"git"`).
  virtual std::string_view Scheme() const noexcept = 0;

  /// @brief Resolves a canonical URI belonging to this scheme into a `VirtualFile` handle.
  /// @param uri Normalized URI matching `Scheme()`.
  /// @return Lazy `Task` resolving to the `VirtualFile` handle, or `IoErrorCode::NotFound` / `IoError`.
  virtual Task<IoResult<std::shared_ptr<VirtualFile>>> ResolveAsync(std::string uri) const = 0;

  /// @brief Checks whether a canonical URI currently exists in this backend.
  /// @param uri Normalized URI matching `Scheme()`.
  /// @return Lazy `Task` resolving to `true` when the entry exists, `false` otherwise, or an `IoError`.
  virtual Task<IoResult<bool>> ExistsAsync(std::string uri) const = 0;
};

/// @brief Thread-safe built-in in-memory filesystem backing `memory://` scratch drafts and tests.
///
/// Entries are addressed as `memory:///<relative_path>` and support synchronous creation/removal
/// as well as full asynchronous `VirtualFile` stream reads, writes, directory listings, and renames.
class MemoryFileSystem final : public VirtualFileSystem {
public:
  /// @brief Constructs an empty in-memory filesystem with a root directory at `memory:///`.
  MemoryFileSystem();
  MemoryFileSystem(const MemoryFileSystem&) = delete;
  MemoryFileSystem& operator=(const MemoryFileSystem&) = delete;
  ~MemoryFileSystem() override;

  /// @copydoc VirtualFileSystem::Scheme
  std::string_view Scheme() const noexcept override { return "memory"; }

  /// @copydoc VirtualFileSystem::ResolveAsync
  Task<IoResult<std::shared_ptr<VirtualFile>>> ResolveAsync(std::string uri) const override;

  /// @copydoc VirtualFileSystem::ExistsAsync
  Task<IoResult<bool>> ExistsAsync(std::string uri) const override;

  /// @brief Creates or overwrites an in-memory file at `memory:///<relative_path>`.
  ///
  /// Missing ancestor directories are created automatically.
  ///
  /// @param relative_path Slash-separated path relative to the memory root (leading `/` optional).
  /// @param content Initial UTF-8 file contents.
  /// @return `VirtualFile` handle pointing to the created or updated file.
  std::shared_ptr<VirtualFile> PutFile(std::string relative_path, std::string content);

  /// @brief Creates an in-memory directory at `memory:///<relative_path>`.
  ///
  /// Missing ancestor directories are created automatically.
  ///
  /// @param relative_path Slash-separated path relative to the memory root.
  /// @return `VirtualFile` handle pointing to the directory.
  std::shared_ptr<VirtualFile> PutDirectory(std::string relative_path);

  /// @brief Removes an in-memory file or directory (recursively for directories).
  /// @param relative_path Slash-separated path relative to the memory root.
  /// @return `true` if an entry was removed, `false` if the path did not exist.
  bool Remove(std::string_view relative_path);

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

/// @brief Thread-safe central URI scheme registry and factory for `VirtualFile` handles.
///
/// Constructed with three built-in schemes pre-registered:
/// - `file://`: local filesystem backed by HuxerUI `File`.
/// - `ref://`: platform-scoped grants backed by HuxerUI `FileReference` (Android SAF, Web FSA, Apple sandbox).
/// - `memory://`: in-memory scratch drafts and virtual buffers (`MemoryFileSystem`).
///
/// Additional schemes (`git://`, `archive://`, `remote://`) can be registered dynamically through
/// `RegisterScheme()`.
///
/// @code{.cpp}
/// auto vfs = std::make_shared<huxerui::ide::VfsRegistry>();
/// auto draft = vfs->Memory()->PutFile("untitled-1.md", "# Hello IDE\n");
/// auto text = co_await draft->ReadTextAsync();
/// @endcode
class VfsRegistry final {
public:
  /// @brief Constructs a registry pre-populated with `file://`, `ref://`, and `memory://` backends.
  VfsRegistry();
  VfsRegistry(const VfsRegistry&) = delete;
  VfsRegistry& operator=(const VfsRegistry&) = delete;
  ~VfsRegistry();

  /// @brief Registers or replaces the `VirtualFileSystem` backend handling `file_system->Scheme()`.
  /// @param file_system Non-null scheme backend instance (ignored when null).
  void RegisterScheme(std::shared_ptr<VirtualFileSystem> file_system);

  /// @brief Looks up the registered backend for a lowercase URI scheme.
  /// @param scheme Scheme name without `://` (matched case-insensitively).
  /// @return Registered `VirtualFileSystem`, or `nullptr` if unregistered.
  std::shared_ptr<VirtualFileSystem> FindScheme(std::string_view scheme) const;

  /// @brief Resolves any canonical or unnormalized URI through its matching scheme backend.
  /// @param uri Target URI string.
  /// @return Lazy `Task` resolving to a `VirtualFile` handle, or `IoErrorCode::Unsupported` for unknown schemes.
  Task<IoResult<std::shared_ptr<VirtualFile>>> ResolveAsync(std::string uri) const;

  /// @brief Checks asynchronously whether the target URI exists in its owning backend.
  /// @param uri Target URI string.
  /// @return Lazy `Task` resolving to `true` when the entry exists, or an `IoError`.
  Task<IoResult<bool>> ExistsAsync(std::string uri) const;

  /// @brief Wraps a local HuxerUI `File` into a `file://` `VirtualFile` handle without performing disk I/O.
  /// @param file Local HuxerUI `File` path handle.
  /// @param kind Expected entry classification (`VirtualFileKind::File` or `VirtualFileKind::Directory`).
  /// @return `VirtualFile` handle backed by `file`.
  std::shared_ptr<VirtualFile> FromLocalFile(File file, VirtualFileKind kind = VirtualFileKind::File) const;

  /// @brief Wraps a platform `FileReference` grant into a `VirtualFile` handle.
  ///
  /// When `FileReference::AsFile()` succeeds, produces a `file://` `VirtualFile` while keeping
  /// the scoped `FileReference` grant alive for the handle's lifetime. Otherwise registers a
  /// `ref://` handle backed directly by the opaque `FileReference`.
  ///
  /// @param reference Platform file or directory reference from `FilePicker`, drop, or restoration.
  /// @return `VirtualFile` handle referencing the granted file or directory.
  std::shared_ptr<VirtualFile> FromFileReference(FileReference reference) const;

  /// @brief Returns the built-in `memory://` filesystem used for scratch drafts and unit tests.
  /// @return Non-null shared pointer to the built-in `MemoryFileSystem`.
  std::shared_ptr<MemoryFileSystem> Memory() const noexcept;

  /// @brief Normalizes a URI string into a canonical lookup key.
  ///
  /// Lowercases the scheme, collapses redundant path slashes, normalizes Windows drive letters,
  /// and strips trailing slashes except at root paths.
  ///
  /// @param uri Raw URI text.
  /// @return Canonicalized URI string.
  static std::string NormalizeUri(std::string_view uri);

  /// @brief Extracts the lowercase scheme prefix preceding `://`.
  /// @param uri Raw or canonical URI text.
  /// @return Lowercase scheme string, or empty string when `://` is absent.
  static std::string ExtractScheme(std::string_view uri);

  /// @brief Extracts the lowercase file extension (without leading dot) from a filename or URI.
  ///
  /// Handles query strings and dot-files (for example `.gitignore` returns empty string).
  ///
  /// @param name_or_uri Basename, path, or URI.
  /// @return Lowercase extension without `.`, or empty string when none is present.
  static std::string ExtractExtension(std::string_view name_or_uri);

  /// @brief Converts a local filesystem path into a canonical `file://` URI.
  /// @param local_path Native POSIX or Windows path.
  /// @return Canonical `file://` URI string.
  static std::string LocalPathToUri(std::string_view local_path);

  /// @brief Converts a `file://` URI back into a native local filesystem path.
  /// @param uri Canonical or raw URI string.
  /// @return Native local path, or `std::nullopt` for non-`file://` schemes.
  static std::optional<std::string> UriToLocalPath(std::string_view uri);

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

} // namespace huxerui::ide
