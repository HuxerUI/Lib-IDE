#include <huxerui/ide/document.h>

#include "core/runtime_internal.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstring>
#include <map>
#include <mutex>
#include <utility>

namespace huxerui::ide {
namespace {

std::string ToLowerAscii(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (const char ch : input) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

std::string BasenameOf(std::string_view input) {
  const std::size_t slash = input.find_last_of("/\\");
  return slash == std::string_view::npos ? std::string(input) : std::string(input.substr(slash + 1));
}

struct DiskTextSignature final {
  std::size_t size = 0;
  std::uint64_t fnv1a = 0;

  bool operator==(const DiskTextSignature&) const = default;
};

DiskTextSignature ComputeDiskSignature(std::string_view text) noexcept {
  std::uint64_t hash = 14695981039346656037ULL;
  for (const unsigned char ch : text) {
    hash ^= static_cast<std::uint64_t>(ch);
    hash *= 1099511628211ULL;
  }
  return DiskTextSignature{.size = text.size(), .fnv1a = hash};
}

DocumentTabSummary MakeSummary(const DocumentModel& model) {
  return DocumentTabSummary{
      .uri = model.uri,
      .display_name = model.display_name,
      .language_id = model.language_id,
      .is_dirty = model.IsDirty(),
      .is_read_only = model.is_read_only,
      .is_large_file = model.is_large_file,
      .is_synthetic = model.is_synthetic,
      .is_pinned = model.is_pinned,
      .has_external_change = model.has_external_change,
      .external_deleted = model.external_deleted,
      .line_ending = model.line_ending,
  };
}

} // namespace

struct DocumentEventBus::Impl final {
  struct ListenerEntry {
    std::uint64_t id = 0;
    std::function<void(const DocumentEvent&)> callback;
  };

  std::vector<ListenerEntry> listeners;
  std::uint64_t next_id = 1;
  std::uint32_t dispatch_depth = 0;
  static constexpr std::uint32_t kMaxDispatchDepth = 8;
};

DocumentEventBus::DocumentEventBus() : impl_(std::make_shared<Impl>()) {}
DocumentEventBus::~DocumentEventBus() = default;

IdeSubscription DocumentEventBus::Subscribe(std::function<void(const DocumentEvent&)> listener) {
  if (!listener) {
    return {};
  }
  const std::uint64_t id = impl_->next_id++;
  impl_->listeners.push_back({id, std::move(listener)});
  std::weak_ptr<Impl> weak_impl = impl_;
  return IdeSubscription([weak_impl, id] {
    if (auto impl = weak_impl.lock()) {
      std::erase_if(impl->listeners, [id](const Impl::ListenerEntry& e) { return e.id == id; });
    }
  });
}

bool DocumentEventBus::Publish(const DocumentEvent& event) {
  if (impl_->dispatch_depth >= Impl::kMaxDispatchDepth) {
    return false;
  }
  struct DepthGuard {
    std::uint32_t& depth;
    explicit DepthGuard(std::uint32_t& d) : depth(d) { ++depth; }
    ~DepthGuard() { --depth; }
  } guard(impl_->dispatch_depth);

  // Copy active listeners so callbacks can safely subscribe or unsubscribe mid-dispatch.
  const auto snapshot = impl_->listeners;
  for (const auto& entry : snapshot) {
    if (entry.callback) {
      entry.callback(event);
    }
  }
  return true;
}

std::size_t DocumentEventBus::SubscriberCount() const noexcept {
  return impl_->listeners.size();
}

struct DocumentManager::Impl final {
  std::shared_ptr<VfsRegistry> vfs;
  LargeFilePolicy policy;
  DocumentEventBus bus;
  mutable std::mutex assoc_mutex;
  std::map<std::string, std::string, std::less<>> custom_extensions;
  std::map<std::string, std::string, std::less<>> custom_filenames;
  std::vector<std::shared_ptr<DocumentModel>> documents;
  std::map<std::string, DiskTextSignature, std::less<>> known_disk_sigs;
  std::vector<std::string> closed_history;
  std::string active_uri;
  std::uint64_t next_draft_id = 1;
  State<std::vector<DocumentTabSummary>> tabs_state;
  State<std::string> active_uri_state;
  std::function<void(std::string_view, bool)> pinned_observer;
  std::function<void(std::string_view, std::string_view)> uri_changed_observer;

  void SyncObservables() {
    if (tabs_state.IsValid()) {
      std::vector<DocumentTabSummary> summaries;
      summaries.reserve(documents.size());
      for (const auto& doc : documents) {
        summaries.push_back(MakeSummary(*doc));
      }
      tabs_state = std::move(summaries);
    }
    if (active_uri_state.IsValid()) {
      active_uri_state = active_uri;
    }
  }
};

DocumentManager::DocumentManager(std::shared_ptr<VfsRegistry> vfs, LargeFilePolicy policy)
    : impl_(std::make_shared<Impl>()) {
  impl_->vfs = std::move(vfs);
  impl_->policy = policy;
}

DocumentManager::~DocumentManager() = default;

void DocumentManager::RegisterFileExtension(std::string extension, std::string language_id) {
  while (!extension.empty() && extension.front() == '.') {
    extension.erase(extension.begin());
  }
  extension = ToLowerAscii(extension);
  language_id = ToLowerAscii(language_id);
  if (extension.empty() || language_id.empty()) {
    return;
  }
  std::lock_guard lock(impl_->assoc_mutex);
  impl_->custom_extensions[std::move(extension)] = std::move(language_id);
}

void DocumentManager::RegisterFileName(std::string filename, std::string language_id) {
  filename = ToLowerAscii(BasenameOf(filename));
  language_id = ToLowerAscii(language_id);
  if (filename.empty() || language_id.empty()) {
    return;
  }
  std::lock_guard lock(impl_->assoc_mutex);
  impl_->custom_filenames[std::move(filename)] = std::move(language_id);
}

std::string DocumentManager::DetectLanguageForPath(std::string_view name_or_uri) const {
  const std::string base = ToLowerAscii(BasenameOf(name_or_uri));
  const std::string ext = ExtractExtension(base);
  {
    std::lock_guard lock(impl_->assoc_mutex);
    if (const auto it = impl_->custom_filenames.find(base); it != impl_->custom_filenames.end()) {
      return it->second;
    }
    if (!ext.empty()) {
      if (const auto it = impl_->custom_extensions.find(ext); it != impl_->custom_extensions.end()) {
        return it->second;
      }
    }
  }
  return DetectLanguageId(name_or_uri);
}

std::string DocumentManager::DetectLanguageId(std::string_view name_or_uri) {
  const std::string base = ToLowerAscii(BasenameOf(name_or_uri));
  if (base == "cmakelists.txt") {
    return "cmake";
  }
  if (base == "makefile" || base == "gnumakefile") {
    return "makefile";
  }
  if (base == "dockerfile") {
    return "dockerfile";
  }
  const std::string ext = ExtractExtension(base);
  if (ext == "cpp" || ext == "cc" || ext == "cxx" || ext == "hpp" || ext == "hh" || ext == "hxx" || ext == "ipp" ||
      ext == "cppm" || ext == "ixx" || ext == "mcpp") {
    return "cpp";
  }
  if (ext == "c" || ext == "h") {
    return "c";
  }
  if (ext == "m" || ext == "mm") {
    return "objective-cpp";
  }
  if (ext == "cmake") {
    return "cmake";
  }
  if (ext == "md" || ext == "markdown" || ext == "mdx") {
    return "markdown";
  }
  if (ext == "json" || ext == "jsonc") {
    return "json";
  }
  if (ext == "toml") {
    return "toml";
  }
  if (ext == "yaml" || ext == "yml") {
    return "yaml";
  }
  if (ext == "xml" || ext == "plist" || ext == "svg" || ext == "xaml" || ext == "gradle") {
    return ext == "gradle" ? "groovy" : "xml";
  }
  if (ext == "kt" || ext == "kts") {
    return "kotlin";
  }
  if (ext == "java") {
    return "java";
  }
  if (ext == "swift") {
    return "swift";
  }
  if (ext == "rs") {
    return "rust";
  }
  if (ext == "go") {
    return "go";
  }
  if (ext == "py" || ext == "pyi") {
    return "python";
  }
  if (ext == "js" || ext == "mjs" || ext == "cjs" || ext == "jsx") {
    return "javascript";
  }
  if (ext == "ts" || ext == "mts" || ext == "tsx") {
    return "typescript";
  }
  if (ext == "sh" || ext == "bash" || ext == "zsh") {
    return "shell";
  }
  if (ext == "ps1") {
    return "powershell";
  }
  if (ext == "sql") {
    return "sql";
  }
  if (ext == "html" || ext == "htm") {
    return "html";
  }
  if (ext == "css" || ext == "scss") {
    return "css";
  }
  if (ext == "diff" || ext == "patch") {
    return "diff";
  }
  if (ext == "ini" || ext == "cfg" || ext == "properties") {
    return "ini";
  }
  return "plaintext";
}

LineEnding DocumentManager::DetectLineEnding(std::string_view sample) noexcept {
  std::size_t crlf = 0;
  std::size_t lf = 0;
  std::size_t cr = 0;
  for (std::size_t i = 0; i < sample.size(); ++i) {
    if (sample[i] == '\r') {
      if (i + 1 < sample.size() && sample[i + 1] == '\n') {
        ++crlf;
        ++i;
      } else {
        ++cr;
      }
    } else if (sample[i] == '\n') {
      ++lf;
    }
  }
  if (crlf > lf && crlf >= cr) {
    return LineEnding::Crlf;
  }
  if (cr > lf && cr > crlf) {
    return LineEnding::Cr;
  }
  return LineEnding::Lf;
}

std::string_view DocumentManager::LineEndingLabel(LineEnding ending) noexcept {
  switch (ending) {
    case LineEnding::Crlf:
      return "CRLF";
    case LineEnding::Cr:
      return "CR";
    default:
      return "LF";
  }
}

const LargeFilePolicy& DocumentManager::Policy() const noexcept {
  return impl_->policy;
}

DocumentEventBus& DocumentManager::EventBus() noexcept {
  return impl_->bus;
}

Task<IoResult<std::shared_ptr<DocumentModel>>> DocumentManager::OpenFileAsync(std::shared_ptr<VirtualFile> file) {
  if (!file) {
    co_return IoResult<std::shared_ptr<DocumentModel>>::Failure({IoErrorCode::NotFound, "VirtualFile is null"});
  }
  const std::string canonical_uri = NormalizeUri(file->Uri());
  if (auto existing = Find(canonical_uri)) {
    SetActive(canonical_uri);
    co_return IoResult<std::shared_ptr<DocumentModel>>::Success(std::move(existing));
  }

  auto stat = co_await file->StatAsync();
  const std::uint64_t size = (stat.Succeeded() && stat->size_bytes) ? *stat->size_bytes : 0;
  bool is_large = size >= impl_->policy.max_bytes;

  std::string text;
  LineEnding ending = LineEnding::Lf;
  if (!is_large) {
    auto read = co_await file->ReadTextAsync();
    if (!read.Succeeded()) {
      co_return IoResult<std::shared_ptr<DocumentModel>>::Failure(read.Error());
    }
    text = std::move(read).Value();
    const std::size_t line_count = static_cast<std::size_t>(std::count(text.begin(), text.end(), '\n')) + 1;
    if (line_count >= impl_->policy.max_lines || text.size() >= impl_->policy.max_bytes) {
      is_large = true;
    }
    ending = DetectLineEnding(std::string_view(text).substr(0, std::min<std::size_t>(text.size(), 64 * 1024)));
  } else {
    // Sniff first 64 KiB only to determine line ending without loading giant files into std::string.
    auto stream_res = co_await file->OpenReadAsync();
    if (stream_res.Succeeded()) {
      auto sample = co_await stream_res->ReadAsync(64 * 1024);
      if (sample.Succeeded() && !sample->empty()) {
        ending = DetectLineEnding(std::string_view(reinterpret_cast<const char*>(sample->data()), sample->size()));
      }
    }
  }

  auto model = std::make_shared<DocumentModel>();
  model->uri = canonical_uri;
  model->display_name = std::string(file->Name());
  model->language_id = DetectLanguageForPath(model->display_name);
  model->file = std::move(file);
  model->version = 1;
  model->saved_version = 1;
  model->is_large_file = is_large;
  model->is_read_only = !model->file->Capabilities().can_write;
  model->is_untitled = (model->file->Scheme() == "memory");
  model->line_ending = ending;
  model->byte_size = size > 0 ? size : static_cast<std::uint64_t>(text.size());
  model->text = std::move(text);

  impl_->documents.push_back(model);
  if (!model->is_large_file && !model->is_untitled) {
    impl_->known_disk_sigs[model->uri] = ComputeDiskSignature(model->text);
  }
  impl_->active_uri = model->uri;
  impl_->SyncObservables();

  impl_->bus.Publish(DocumentEvent{
      .kind = DocumentEventKind::DidOpen,
      .uri = model->uri,
      .version = model->version,
      .language_id = model->language_id,
      .is_large_file = model->is_large_file,
  });
  impl_->bus.Publish(DocumentEvent{
      .kind = DocumentEventKind::DidActivate,
      .uri = model->uri,
      .version = model->version,
      .language_id = model->language_id,
      .is_large_file = model->is_large_file,
  });

  co_return IoResult<std::shared_ptr<DocumentModel>>::Success(std::move(model));
}

Task<IoResult<std::shared_ptr<DocumentModel>>> DocumentManager::OpenUriAsync(std::string uri) {
  auto resolved = co_await impl_->vfs->ResolveAsync(std::move(uri));
  if (!resolved.Succeeded()) {
    co_return IoResult<std::shared_ptr<DocumentModel>>::Failure(resolved.Error());
  }
  co_return co_await OpenFileAsync(std::move(resolved).Value());
}

std::shared_ptr<DocumentModel> DocumentManager::CreateDraft(std::string initial_text, std::string suggested_name,
    std::string language_id) {
  const std::uint64_t id = impl_->next_draft_id++;
  const std::string name = suggested_name.empty() ? ("Untitled-" + std::to_string(id)) : std::move(suggested_name);
  auto file = impl_->vfs->Memory()->PutFile("drafts/" + std::to_string(id) + "/" + name, initial_text);

  auto model = std::make_shared<DocumentModel>();
  model->uri = file->Uri();
  model->display_name = name;
  model->language_id = language_id.empty() ? DetectLanguageForPath(name) : std::move(language_id);
  model->file = std::move(file);
  model->version = 1;
  model->saved_version = 1;
  model->is_large_file = false;
  model->is_read_only = false;
  model->is_untitled = true;
  model->line_ending = DetectLineEnding(initial_text);
  model->byte_size = static_cast<std::uint64_t>(initial_text.size());
  model->text = std::move(initial_text);

  impl_->documents.push_back(model);
  impl_->active_uri = model->uri;
  impl_->SyncObservables();

  impl_->bus.Publish(DocumentEvent{
      .kind = DocumentEventKind::DidOpen,
      .uri = model->uri,
      .version = model->version,
      .language_id = model->language_id,
      .is_large_file = false,
  });
  impl_->bus.Publish(DocumentEvent{
      .kind = DocumentEventKind::DidActivate,
      .uri = model->uri,
      .version = model->version,
      .language_id = model->language_id,
      .is_large_file = false,
  });

  return model;
}

std::shared_ptr<DocumentModel> DocumentManager::OpenSyntheticDocument(std::string uri, std::string display_name,
    std::string language_id, bool read_only) {
  const std::string canonical = NormalizeUri(uri);
  if (auto existing = Find(canonical)) {
    existing->display_name = std::move(display_name);
    if (!language_id.empty()) {
      existing->language_id = std::move(language_id);
    }
    existing->is_read_only = read_only;
    existing->is_synthetic = true;
    impl_->active_uri = canonical;
    impl_->SyncObservables();
    impl_->bus.Publish(DocumentEvent{
        .kind = DocumentEventKind::DidActivate,
        .uri = existing->uri,
        .version = existing->version,
        .language_id = existing->language_id,
        .is_large_file = false,
        .is_synthetic = true,
    });
    return existing;
  }

  auto model = std::make_shared<DocumentModel>();
  model->uri = canonical;
  model->display_name = std::move(display_name);
  model->language_id = language_id.empty() ? std::string("plaintext") : std::move(language_id);
  model->version = 1;
  model->saved_version = 1;
  model->is_large_file = false;
  model->is_read_only = read_only;
  model->is_untitled = false;
  model->is_synthetic = true;
  impl_->documents.push_back(model);
  impl_->active_uri = canonical;
  impl_->SyncObservables();

  impl_->bus.Publish(DocumentEvent{
      .kind = DocumentEventKind::DidOpen,
      .uri = model->uri,
      .version = model->version,
      .language_id = model->language_id,
      .is_large_file = false,
      .is_synthetic = true,
  });
  impl_->bus.Publish(DocumentEvent{
      .kind = DocumentEventKind::DidActivate,
      .uri = model->uri,
      .version = model->version,
      .language_id = model->language_id,
      .is_large_file = false,
      .is_synthetic = true,
  });
  return model;
}

bool DocumentManager::UpdateDocumentText(std::string_view uri, std::optional<std::string> new_text,
    std::vector<DocumentChange> changes, std::string origin_view_id) {
  auto model = Find(uri);
  if (!model || model->is_read_only) {
    return false;
  }
  const bool was_dirty = model->IsDirty();
  if (new_text && !model->is_large_file) {
    model->text = std::move(*new_text);
    model->byte_size = static_cast<std::uint64_t>(model->text.size());
  }
  ++model->version;
  // Avoid recomposing EditorTabBar on every keystroke once the tab is already marked dirty.
  if (!was_dirty) {
    impl_->SyncObservables();
  }

  impl_->bus.Publish(DocumentEvent{
      .kind = DocumentEventKind::DidChange,
      .uri = model->uri,
      .version = model->version,
      .language_id = model->language_id,
      .changes = std::move(changes),
      .is_large_file = model->is_large_file,
      .is_synthetic = model->is_synthetic,
      .origin_view_id = std::move(origin_view_id),
  });
  return true;
}

void DocumentManager::UpdateCursor(std::string_view uri, TextPosition cursor, float scroll_y) {
  if (auto model = Find(uri)) {
    model->cursor = cursor;
    model->scroll_y = scroll_y;
  }
}

void DocumentManager::MarkClean(std::string_view uri) {
  if (auto model = Find(uri)) {
    model->saved_version = model->version;
    impl_->SyncObservables();
  }
}

bool DocumentManager::SetPinned(std::string_view uri, bool pinned) {
  const std::string norm = NormalizeUri(uri);
  const auto it = std::find_if(impl_->documents.begin(), impl_->documents.end(),
                               [&](const auto& d) { return d->uri == norm; });
  if (it == impl_->documents.end()) {
    return false;
  }
  auto doc = *it;
  if (doc->is_pinned == pinned) {
    return true;
  }
  doc->is_pinned = pinned;
  impl_->documents.erase(it);
  // Keep pinned tabs grouped cleanly at the leading edge of the tab bar.
  auto insert_pos = impl_->documents.begin();
  while (insert_pos != impl_->documents.end() && (*insert_pos)->is_pinned) {
    ++insert_pos;
  }
  impl_->documents.insert(insert_pos, std::move(doc));
  impl_->SyncObservables();
  if (impl_->pinned_observer) {
    impl_->pinned_observer(norm, pinned);
  }
  return true;
}

void DocumentManager::SetLineEnding(std::string_view uri, LineEnding ending) {
  if (auto model = Find(uri)) {
    if (model->line_ending != ending) {
      model->line_ending = ending;
      if (!model->is_large_file && !model->text.empty()) {
        std::string converted;
        converted.reserve(model->text.size() + 32);
        for (std::size_t i = 0; i < model->text.size(); ++i) {
          if (model->text[i] == '\r') {
            if (i + 1 < model->text.size() && model->text[i + 1] == '\n') {
              ++i;
            }
            if (ending == LineEnding::Crlf) {
              converted.push_back('\r');
            }
            converted.push_back('\n');
          } else if (model->text[i] == '\n') {
            if (ending == LineEnding::Crlf) {
              converted.push_back('\r');
            }
            converted.push_back('\n');
          } else {
            converted.push_back(model->text[i]);
          }
        }
        model->text = std::move(converted);
        model->byte_size = static_cast<std::uint64_t>(model->text.size());
      }
      ++model->version;
      impl_->SyncObservables();
    }
  }
}

bool DocumentManager::NotifyFileRenamed(std::string_view old_uri, std::shared_ptr<VirtualFile> new_file) {
  if (!new_file) {
    return false;
  }
  const std::string norm_old = NormalizeUri(old_uri);
  auto model = Find(norm_old);
  if (!model) {
    return false;
  }
  const std::string norm_new = NormalizeUri(new_file->Uri());
  model->file = std::move(new_file);
  model->uri = norm_new;
  model->display_name = std::string(model->file->Name());
  model->language_id = DetectLanguageForPath(model->display_name);
  model->is_untitled = (model->file->Scheme() == "memory");
  model->is_read_only = !model->file->Capabilities().can_write;
  model->has_external_change = false;
  model->external_deleted = false;
  if (const auto sig_it = impl_->known_disk_sigs.find(norm_old); sig_it != impl_->known_disk_sigs.end()) {
    const DiskTextSignature sig = sig_it->second;
    impl_->known_disk_sigs.erase(sig_it);
    impl_->known_disk_sigs[norm_new] = sig;
  }
  if (impl_->active_uri == norm_old) {
    impl_->active_uri = norm_new;
  }
  impl_->SyncObservables();
  if (norm_old != norm_new && impl_->uri_changed_observer) {
    impl_->uri_changed_observer(norm_old, norm_new);
  }
  impl_->bus.Publish(DocumentEvent{
      .kind = DocumentEventKind::DidClose,
      .uri = norm_old,
      .version = model->version,
      .language_id = model->language_id,
      .is_large_file = model->is_large_file,
  });
  impl_->bus.Publish(DocumentEvent{
      .kind = DocumentEventKind::DidOpen,
      .uri = model->uri,
      .version = model->version,
      .language_id = model->language_id,
      .is_large_file = model->is_large_file,
  });
  if (impl_->active_uri == model->uri) {
    impl_->bus.Publish(DocumentEvent{
        .kind = DocumentEventKind::DidActivate,
        .uri = model->uri,
        .version = model->version,
        .language_id = model->language_id,
        .is_large_file = model->is_large_file,
    });
  }
  return true;
}

Task<IoResult<bool>> DocumentManager::ReloadFromDiskAsync(std::string uri, bool force) {
  auto model = Find(uri);
  if (!model || !model->file || model->is_synthetic || model->is_untitled || model->is_large_file) {
    co_return IoResult<bool>::Success(false);
  }
  if (!force && model->IsDirty()) {
    co_return IoResult<bool>::Success(false);
  }

  const std::string expected_uri = model->uri;
  const std::uint64_t version_before = model->version;
  auto file = model->file;

  auto read = co_await file->ReadTextAsync();
  if (!read.Succeeded()) {
    co_return IoResult<bool>::Failure(read.Error());
  }

  auto current = Find(expected_uri);
  if (!current || current != model) {
    co_return IoResult<bool>::Success(false);
  }
  if (!force && (current->IsDirty() || current->version != version_before)) {
    co_return IoResult<bool>::Success(false);
  }

  std::string disk_text = std::move(read).Value();
  impl_->known_disk_sigs[current->uri] = ComputeDiskSignature(disk_text);
  // When `force` is true on a dirty document, the live CodeEditor buffer may diverge from
  // `current->text` (keystrokes pass `std::nullopt` to avoid O(N) copies), so always publish
  // the full-document DidChange replacement rather than early-returning.
  if (!force && disk_text == current->text) {
    if (current->has_external_change || current->external_deleted) {
      current->has_external_change = false;
      current->external_deleted = false;
      impl_->SyncObservables();
    }
    co_return IoResult<bool>::Success(false);
  }

  current->line_ending =
      DetectLineEnding(std::string_view(disk_text).substr(0, std::min<std::size_t>(disk_text.size(), 64 * 1024)));
  current->byte_size = static_cast<std::uint64_t>(disk_text.size());
  current->text = std::move(disk_text);
  ++current->version;
  current->saved_version = current->version;
  current->has_external_change = false;
  current->external_deleted = false;
  impl_->SyncObservables();

  impl_->bus.Publish(DocumentEvent{
      .kind = DocumentEventKind::DidChange,
      .uri = current->uri,
      .version = current->version,
      .language_id = current->language_id,
      .changes = {DocumentChange{.range = std::nullopt, .text = current->text}},
      .is_large_file = current->is_large_file,
      .is_synthetic = current->is_synthetic,
      .origin_view_id = {},
  });
  co_return IoResult<bool>::Success(true);
}

namespace {

Task<IoResult<void>> WritePayloadToVirtualFileAsync(const std::shared_ptr<VirtualFile>& file,
    const std::string& payload) {
  if (!file) {
    co_return IoResult<void>::Failure({IoErrorCode::NotFound, "Target file is null"});
  }
  if (const auto local = file->TryLocalFile()) {
    const auto parent = local->Parent();
    if (parent) {
      const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
      const File tmp = parent->Child("." + local->Name() + ".ide-tmp-" + std::to_string(nonce));
      auto written = co_await tmp.OpenWriteAsync(FileWriteMode::Truncate);
      if (!written.Succeeded()) {
        co_return IoResult<void>::Failure(written.Error());
      }
      Bytes raw(payload.size());
      if (!payload.empty()) {
        std::memcpy(raw.data(), payload.data(), payload.size());
        auto w = co_await written->WriteAsync(std::move(raw));
        if (!w.Succeeded()) {
          (void)co_await tmp.DeleteAsync();
          co_return w;
        }
      }
      auto closed = co_await written->CloseAsync();
      if (!closed.Succeeded()) {
        (void)co_await tmp.DeleteAsync();
        co_return closed;
      }
      if (!co_await tmp.MoveToAsync(*local, true)) {
        (void)co_await tmp.DeleteAsync();
        co_return IoResult<void>::Failure({IoErrorCode::Io, "Atomic replace failed while saving file"});
      }
      co_return IoResult<void>::Success();
    }
  }
  co_return co_await file->WriteTextAsync(payload);
}

} // namespace

Task<IoResult<void>> DocumentManager::SaveAsync(std::string uri, std::optional<std::string> text_override) {
  auto model = Find(uri);
  if (!model || !model->file) {
    co_return IoResult<void>::Failure({IoErrorCode::NotFound, "Document is not open"});
  }
  if (model->is_read_only) {
    co_return IoResult<void>::Failure({IoErrorCode::PermissionDenied, "Document is read-only"});
  }

  const std::string& payload = text_override ? *text_override : model->text;
  auto write_res = co_await WritePayloadToVirtualFileAsync(model->file, payload);
  if (!write_res.Succeeded()) {
    co_return write_res;
  }

  if (text_override && !model->is_large_file) {
    model->text = *text_override;
  }
  model->byte_size = static_cast<std::uint64_t>(payload.size());
  model->saved_version = model->version;
  model->has_external_change = false;
  model->external_deleted = false;
  if (!model->is_large_file && !model->is_untitled) {
    impl_->known_disk_sigs[model->uri] = ComputeDiskSignature(payload);
  }
  impl_->SyncObservables();

  impl_->bus.Publish(DocumentEvent{
      .kind = DocumentEventKind::DidSave,
      .uri = model->uri,
      .version = model->version,
      .language_id = model->language_id,
      .is_large_file = model->is_large_file,
  });
  co_return IoResult<void>::Success();
}

Task<IoResult<std::shared_ptr<DocumentModel>>> DocumentManager::SaveAsAsync(std::string source_uri,
    std::shared_ptr<VirtualFile> destination, std::optional<std::string> text_override) {
  auto model = Find(source_uri);
  if (!model || !destination) {
    co_return IoResult<std::shared_ptr<DocumentModel>>::Failure({IoErrorCode::NotFound, "Source or destination missing"});
  }
  const std::string& payload = text_override ? *text_override : model->text;
  auto write_res = co_await WritePayloadToVirtualFileAsync(destination, payload);
  if (!write_res.Succeeded()) {
    co_return IoResult<std::shared_ptr<DocumentModel>>::Failure(write_res.Error());
  }

  const std::string old_uri = model->uri;
  const std::string new_uri = NormalizeUri(destination->Uri());
  if (old_uri != new_uri) {
    if (auto existing_target = Find(new_uri); existing_target && existing_target != model) {
      (void)Close(new_uri);
    }
  }

  model->file = std::move(destination);
  model->uri = new_uri;
  model->display_name = std::string(model->file->Name());
  model->language_id = DetectLanguageForPath(model->display_name);
  model->is_untitled = (model->file->Scheme() == "memory");
  model->is_read_only = !model->file->Capabilities().can_write;
  if (text_override && !model->is_large_file) {
    model->text = *text_override;
  }
  model->byte_size = static_cast<std::uint64_t>(payload.size());
  model->saved_version = model->version;
  model->has_external_change = false;
  model->external_deleted = false;
  if (old_uri != model->uri) {
    impl_->known_disk_sigs.erase(old_uri);
  }
  if (!model->is_large_file && !model->is_untitled) {
    impl_->known_disk_sigs[model->uri] = ComputeDiskSignature(payload);
  }

  if (impl_->active_uri == old_uri) {
    impl_->active_uri = model->uri;
  }
  impl_->SyncObservables();

  if (old_uri != model->uri) {
    if (impl_->uri_changed_observer) {
      impl_->uri_changed_observer(old_uri, model->uri);
    }
    impl_->bus.Publish(DocumentEvent{
        .kind = DocumentEventKind::DidClose,
        .uri = old_uri,
        .version = model->version,
        .language_id = model->language_id,
        .is_large_file = model->is_large_file,
    });
    impl_->bus.Publish(DocumentEvent{
        .kind = DocumentEventKind::DidOpen,
        .uri = model->uri,
        .version = model->version,
        .language_id = model->language_id,
        .is_large_file = model->is_large_file,
    });
    if (impl_->active_uri == model->uri) {
      impl_->bus.Publish(DocumentEvent{
          .kind = DocumentEventKind::DidActivate,
          .uri = model->uri,
          .version = model->version,
          .language_id = model->language_id,
          .is_large_file = model->is_large_file,
      });
    }
  }
  impl_->bus.Publish(DocumentEvent{
      .kind = DocumentEventKind::DidSave,
      .uri = model->uri,
      .version = model->version,
      .language_id = model->language_id,
      .is_large_file = model->is_large_file,
  });
  co_return IoResult<std::shared_ptr<DocumentModel>>::Success(model);
}

bool DocumentManager::Close(std::string_view uri) {
  const std::string norm = NormalizeUri(uri);
  const auto it = std::find_if(impl_->documents.begin(), impl_->documents.end(),
                               [&](const auto& d) { return d->uri == norm; });
  if (it == impl_->documents.end()) {
    return false;
  }
  auto closed = *it;
  const std::size_t idx = static_cast<std::size_t>(std::distance(impl_->documents.begin(), it));
  impl_->documents.erase(it);
  impl_->known_disk_sigs.erase(norm);
  if (!closed->is_untitled && !closed->is_synthetic && ExtractScheme(closed->uri) != "memory") {
    auto& hist = impl_->closed_history;
    hist.erase(std::remove(hist.begin(), hist.end(), closed->uri), hist.end());
    hist.push_back(closed->uri);
    if (hist.size() > 24) {
      hist.erase(hist.begin());
    }
  }

  if (impl_->active_uri == norm) {
    if (impl_->documents.empty()) {
      impl_->active_uri.clear();
    } else {
      const std::size_t next_idx = std::min(idx, impl_->documents.size() - 1);
      impl_->active_uri = impl_->documents[next_idx]->uri;
    }
  }
  impl_->SyncObservables();

  impl_->bus.Publish(DocumentEvent{
      .kind = DocumentEventKind::DidClose,
      .uri = closed->uri,
      .version = closed->version,
      .language_id = closed->language_id,
      .is_large_file = closed->is_large_file,
      .is_synthetic = closed->is_synthetic,
  });
  if (!impl_->active_uri.empty()) {
    if (auto next = Find(impl_->active_uri)) {
      impl_->bus.Publish(DocumentEvent{
          .kind = DocumentEventKind::DidActivate,
          .uri = next->uri,
          .version = next->version,
          .language_id = next->language_id,
          .is_large_file = next->is_large_file,
      });
    }
  }
  return true;
}

std::size_t DocumentManager::CloseOthers(std::string_view keep_uri) {
  const std::string keep = NormalizeUri(keep_uri);
  std::vector<std::string> targets;
  for (const auto& doc : impl_->documents) {
    if (doc->uri != keep && !doc->is_pinned) {
      targets.push_back(doc->uri);
    }
  }
  std::size_t closed = 0;
  for (const auto& uri : targets) {
    if (Close(uri)) {
      ++closed;
    }
  }
  if (Find(keep)) {
    (void)SetActive(keep);
  }
  return closed;
}

std::size_t DocumentManager::CloseToRight(std::string_view anchor_uri) {
  const std::string anchor = NormalizeUri(anchor_uri);
  bool past_anchor = false;
  std::vector<std::string> targets;
  for (const auto& doc : impl_->documents) {
    if (past_anchor && !doc->is_pinned) {
      targets.push_back(doc->uri);
    } else if (doc->uri == anchor) {
      past_anchor = true;
    }
  }
  std::size_t closed = 0;
  for (const auto& uri : targets) {
    if (Close(uri)) {
      ++closed;
    }
  }
  return closed;
}

std::size_t DocumentManager::CloseSaved() {
  std::vector<std::string> targets;
  for (const auto& doc : impl_->documents) {
    if (!doc->IsDirty() && !doc->is_pinned) {
      targets.push_back(doc->uri);
    }
  }
  std::size_t closed = 0;
  for (const auto& uri : targets) {
    if (Close(uri)) {
      ++closed;
    }
  }
  return closed;
}

std::size_t DocumentManager::CloseAll(bool include_pinned) {
  std::vector<std::string> targets;
  for (const auto& doc : impl_->documents) {
    if (include_pinned || !doc->is_pinned) {
      targets.push_back(doc->uri);
    }
  }
  std::size_t closed = 0;
  for (const auto& uri : targets) {
    if (Close(uri)) {
      ++closed;
    }
  }
  return closed;
}

bool DocumentManager::CanReopenClosedTab() const {
  return !impl_->closed_history.empty();
}

Task<IoResult<std::shared_ptr<DocumentModel>>> DocumentManager::ReopenLastClosedAsync() {
  while (!impl_->closed_history.empty()) {
    const std::string uri = impl_->closed_history.back();
    impl_->closed_history.pop_back();
    auto opened = co_await OpenUriAsync(uri);
    if (opened.Succeeded()) {
      co_return opened;
    }
  }
  co_return IoResult<std::shared_ptr<DocumentModel>>::Failure(
      {IoErrorCode::NotFound, "No recently closed tab available"});
}

std::shared_ptr<DocumentModel> DocumentManager::Find(std::string_view uri) const {
  const std::string norm = NormalizeUri(uri);
  for (const auto& doc : impl_->documents) {
    if (doc->uri == norm) {
      return doc;
    }
  }
  return nullptr;
}

std::vector<std::shared_ptr<DocumentModel>> DocumentManager::OpenDocuments() const {
  return impl_->documents;
}

bool DocumentManager::HasDirtyDocuments() const {
  for (const auto& doc : impl_->documents) {
    if (doc && doc->IsDirty() && !doc->is_synthetic && !doc->is_read_only) {
      return true;
    }
  }
  return false;
}

std::vector<std::shared_ptr<DocumentModel>> DocumentManager::DirtyDocuments() const {
  std::vector<std::shared_ptr<DocumentModel>> out;
  for (const auto& doc : impl_->documents) {
    if (doc && doc->IsDirty() && !doc->is_synthetic && !doc->is_read_only) {
      out.push_back(doc);
    }
  }
  return out;
}

std::string DocumentManager::ActiveUri() const {
  return impl_->active_uri;
}

bool DocumentManager::SetActive(std::string_view uri) {
  const std::string norm = NormalizeUri(uri);
  auto doc = Find(norm);
  if (!doc) {
    return false;
  }
  if (impl_->active_uri == norm) {
    return true;
  }
  impl_->active_uri = norm;
  impl_->SyncObservables();
  impl_->bus.Publish(DocumentEvent{
      .kind = DocumentEventKind::DidActivate,
      .uri = doc->uri,
      .version = doc->version,
      .language_id = doc->language_id,
      .is_large_file = doc->is_large_file,
  });
  return true;
}

State<std::vector<DocumentTabSummary>> DocumentManager::ObservableTabs() const {
  if (!impl_->tabs_state.IsValid()) {
    std::vector<DocumentTabSummary> summaries;
    summaries.reserve(impl_->documents.size());
    for (const auto& doc : impl_->documents) {
      summaries.push_back(MakeSummary(*doc));
    }
    impl_->tabs_state = State<std::vector<DocumentTabSummary>>(std::move(summaries));
  }
  return impl_->tabs_state;
}

State<std::string> DocumentManager::ObservableActiveUri() const {
  if (!impl_->active_uri_state.IsValid()) {
    impl_->active_uri_state = State<std::string>(impl_->active_uri);
  }
  return impl_->active_uri_state;
}

namespace detail {

void DocumentInternal::SetPinnedObserver(DocumentManager& documents,
    std::function<void(std::string_view uri, bool pinned)> observer) {
  documents.impl_->pinned_observer = std::move(observer);
}

void DocumentInternal::SetUriChangedObserver(DocumentManager& documents,
    std::function<void(std::string_view old_uri, std::string_view new_uri)> observer) {
  documents.impl_->uri_changed_observer = std::move(observer);
}

void DocumentInternal::SetExternalChangeState(DocumentManager& documents, std::string_view uri,
    bool has_external_change, bool external_deleted) {
  if (auto model = documents.Find(uri)) {
    if (model->has_external_change != has_external_change || model->external_deleted != external_deleted) {
      model->has_external_change = has_external_change;
      model->external_deleted = external_deleted;
      documents.impl_->SyncObservables();
    }
  }
}

bool DocumentInternal::MatchesLastKnownDiskText(const DocumentManager& documents, std::string_view uri,
    std::string_view disk_text) {
  const std::string norm = NormalizeUri(uri);
  const auto it = documents.impl_->known_disk_sigs.find(norm);
  if (it == documents.impl_->known_disk_sigs.end()) {
    return false;
  }
  return it->second == ComputeDiskSignature(disk_text);
}

} // namespace detail

} // namespace huxerui::ide
