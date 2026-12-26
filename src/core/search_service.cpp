#include <huxerui/ide/workspace.h>

#include <algorithm>
#include <cctype>
#include <deque>
#include <mutex>
#include <regex>
#include <unordered_set>
#include <utility>

namespace huxerui::ide {
namespace {

bool IsWordChar(char ch) noexcept {
  const unsigned char uc = static_cast<unsigned char>(ch);
  return std::isalnum(uc) != 0 || uc == '_';
}

char LowerAscii(char ch) noexcept {
  return static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
}

// Computes UTF-16 code unit offset corresponding to UTF-8 byte offset within a single line.
std::uint32_t Utf8ByteOffsetToUtf16(std::string_view line, std::size_t byte_offset) noexcept {
  const std::size_t limit = std::min(byte_offset, line.size());
  std::uint32_t units = 0;
  std::size_t i = 0;
  while (i < limit) {
    const unsigned char c = static_cast<unsigned char>(line[i]);
    if (c < 0x80) {
      i += 1;
      units += 1;
    } else if ((c & 0xE0) == 0xC0) {
      i += 2;
      units += 1;
    } else if ((c & 0xF0) == 0xE0) {
      i += 3;
      units += 1;
    } else if ((c & 0xF8) == 0xF0) {
      i += 4;
      units += 2;
    } else {
      i += 1;
      units += 1;
    }
  }
  return units;
}

bool LooksBinary(std::string_view text) noexcept {
  const std::size_t probe = std::min<std::size_t>(text.size(), 8192);
  for (std::size_t i = 0; i < probe; ++i) {
    if (text[i] == '\0') {
      return true;
    }
  }
  return false;
}

std::optional<std::int32_t> ScoreFuzzySubsequence(std::string_view query, std::string_view target,
                                                  std::size_t filename_start) {
  if (query.empty()) {
    return 0;
  }
  std::size_t qi = 0;
  std::int32_t score = 0;
  std::size_t last_match = std::string_view::npos;

  for (std::size_t ti = 0; ti < target.size() && qi < query.size(); ++ti) {
    if (LowerAscii(target[ti]) == LowerAscii(query[qi])) {
      std::int32_t bonus = 10;
      if (target[ti] == query[qi]) {
        bonus += 2;
      }
      if (ti >= filename_start) {
        bonus += 8;
      }
      if (ti == 0 || target[ti - 1] == '/' || target[ti - 1] == '_' || target[ti - 1] == '-' ||
          target[ti - 1] == '.' ||
          (std::islower(static_cast<unsigned char>(target[ti - 1])) != 0 &&
           std::isupper(static_cast<unsigned char>(target[ti])) != 0)) {
        bonus += 15;
      }
      if (last_match != std::string_view::npos && ti == last_match + 1) {
        bonus += 12;
      }
      score += bonus;
      last_match = ti;
      ++qi;
    }
  }
  if (qi != query.size()) {
    return std::nullopt;
  }
  // Prefer shorter paths for equal subsequence quality.
  score -= static_cast<std::int32_t>(target.size() / 4);
  return score;
}

std::string TrimPreviewLine(std::string_view line) {
  std::size_t start = 0;
  while (start < line.size() && (line[start] == ' ' || line[start] == '\t')) {
    ++start;
  }
  std::string_view trimmed = line.substr(start);
  while (!trimmed.empty() && (trimmed.back() == '\r' || trimmed.back() == '\n')) {
    trimmed.remove_suffix(1);
  }
  if (trimmed.size() > 240) {
    trimmed = trimmed.substr(0, 240);
  }
  return std::string(trimmed);
}

bool WildcardMatch(std::string_view pattern, std::string_view text) noexcept {
  std::size_t pi = 0;
  std::size_t ti = 0;
  std::size_t star_pi = std::string_view::npos;
  std::size_t star_ti = 0;
  while (ti < text.size()) {
    if (pi < pattern.size() && (pattern[pi] == '?' || LowerAscii(pattern[pi]) == LowerAscii(text[ti]))) {
      ++pi;
      ++ti;
    } else if (pi < pattern.size() && pattern[pi] == '*') {
      star_pi = pi++;
      star_ti = ti;
    } else if (star_pi != std::string_view::npos) {
      pi = star_pi + 1;
      ti = ++star_ti;
    } else {
      return false;
    }
  }
  while (pi < pattern.size() && pattern[pi] == '*') {
    ++pi;
  }
  return pi == pattern.size();
}

std::vector<std::string> ParseGlobList(std::string_view raw) {
  std::vector<std::string> globs;
  std::size_t pos = 0;
  while (pos < raw.size()) {
    const std::size_t sep = raw.find_first_of(",;", pos);
    std::string_view part = sep == std::string_view::npos ? raw.substr(pos) : raw.substr(pos, sep - pos);
    while (!part.empty() && std::isspace(static_cast<unsigned char>(part.front())) != 0) part.remove_prefix(1);
    while (!part.empty() && std::isspace(static_cast<unsigned char>(part.back())) != 0) part.remove_suffix(1);
    if (!part.empty()) {
      globs.emplace_back(part);
    }
    if (sep == std::string_view::npos) break;
    pos = sep + 1;
  }
  return globs;
}

bool MatchesAnyGlob(const std::vector<std::string>& globs, const IndexedFileEntry& entry) {
  for (const std::string& raw_glob : globs) {
    std::string glob = raw_glob;
    if (glob.find('/') == std::string::npos && glob.find('*') == std::string::npos && glob.find('?') == std::string::npos) {
      // Bare token matches substring of path or filename (e.g., "tests" matches "tests/foo.cpp").
      if (WildcardMatch("*" + glob + "*", entry.relative_path)) {
        return true;
      }
      continue;
    }
    if (!glob.empty() && glob.back() == '/') {
      if (WildcardMatch(glob + "*", entry.relative_path) || WildcardMatch("*/" + glob + "*", entry.relative_path)) {
        return true;
      }
      continue;
    }
    if (glob.find('/') == std::string::npos) {
      if (WildcardMatch(glob, entry.file_name)) {
        return true;
      }
    } else {
      if (WildcardMatch(glob, entry.relative_path) || WildcardMatch("*/" + glob, entry.relative_path)) {
        return true;
      }
    }
  }
  return false;
}

bool PassesPathFilters(const IndexedFileEntry& entry, const std::vector<std::string>& includes,
                       const std::vector<std::string>& excludes) {
  if (!includes.empty() && !MatchesAnyGlob(includes, entry)) {
    return false;
  }
  if (!excludes.empty() && MatchesAnyGlob(excludes, entry)) {
    return false;
  }
  return true;
}

} // namespace

// ---------------------------------------------------------------------------
// PathIndex
// ---------------------------------------------------------------------------

struct PathIndex::Impl final {
  mutable std::mutex mutex;
  std::vector<IndexedFileEntry> entries;
};

PathIndex::PathIndex() : impl_(std::make_shared<Impl>()) {}
PathIndex::~PathIndex() = default;

void PathIndex::ReplaceAll(std::vector<IndexedFileEntry> entries) {
  std::lock_guard lock(impl_->mutex);
  impl_->entries = std::move(entries);
}

void PathIndex::Upsert(IndexedFileEntry entry) {
  entry.uri = VfsRegistry::NormalizeUri(entry.uri);
  std::lock_guard lock(impl_->mutex);
  for (auto& existing : impl_->entries) {
    if (existing.uri == entry.uri) {
      existing = std::move(entry);
      return;
    }
  }
  impl_->entries.push_back(std::move(entry));
}

void PathIndex::RemoveByUri(std::string_view uri) {
  const std::string norm = VfsRegistry::NormalizeUri(uri);
  std::lock_guard lock(impl_->mutex);
  std::erase_if(impl_->entries, [&](const IndexedFileEntry& e) { return e.uri == norm; });
}

void PathIndex::Clear() {
  std::lock_guard lock(impl_->mutex);
  impl_->entries.clear();
}

std::size_t PathIndex::Size() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->entries.size();
}

std::vector<IndexedFileEntry> PathIndex::AllFiles() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->entries;
}

std::vector<PathMatch> PathIndex::Search(std::string_view query, std::size_t limit) const {
  std::vector<IndexedFileEntry> snapshot;
  {
    std::lock_guard lock(impl_->mutex);
    snapshot = impl_->entries;
  }
  std::vector<PathMatch> matches;
  if (query.empty()) {
    const std::size_t count = std::min(limit, snapshot.size());
    matches.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
      matches.push_back(PathMatch{.entry = std::move(snapshot[i]), .score = 0});
    }
    return matches;
  }

  for (auto& entry : snapshot) {
    const std::size_t slash = entry.relative_path.rfind('/');
    const std::size_t filename_start = slash == std::string::npos ? 0 : slash + 1;
    if (const auto score = ScoreFuzzySubsequence(query, entry.relative_path, filename_start)) {
      matches.push_back(PathMatch{.entry = std::move(entry), .score = *score});
    }
  }

  std::stable_sort(matches.begin(), matches.end(), [](const PathMatch& a, const PathMatch& b) {
    if (a.score != b.score) {
      return a.score > b.score;
    }
    return a.entry.relative_path < b.entry.relative_path;
  });
  if (matches.size() > limit) {
    matches.resize(limit);
  }
  return matches;
}

Task<IoResult<std::size_t>> PathIndex::IndexDirectoryAsync(
    std::shared_ptr<VirtualFile> root,
    std::vector<std::string> ignored_directories,
    std::size_t max_files
) {
  if (!root) {
    co_return IoResult<std::size_t>::Failure({IoErrorCode::NotFound, "Workspace root is null"});
  }
  std::unordered_set<std::string> exact_ignored;
  std::vector<std::string> prefix_ignored;
  for (const auto& pat : ignored_directories) {
    if (pat.empty()) {
      continue;
    }
    if (pat.back() == '*') {
      prefix_ignored.push_back(pat.substr(0, pat.size() - 1));
    } else {
      exact_ignored.insert(pat);
    }
  }
  auto is_dir_ignored = [&](std::string_view dir_name) -> bool {
    if (exact_ignored.find(std::string(dir_name)) != exact_ignored.end()) {
      return true;
    }
    for (const auto& prefix : prefix_ignored) {
      if (dir_name.starts_with(prefix)) {
        return true;
      }
    }
    return false;
  };
  std::vector<IndexedFileEntry> collected;
  std::deque<std::pair<std::shared_ptr<VirtualFile>, std::string>> queue;
  queue.emplace_back(std::move(root), std::string{});

  while (!queue.empty() && collected.size() < max_files) {
    auto [dir, rel_prefix] = std::move(queue.front());
    queue.pop_front();

    auto listed = co_await dir->ListChildrenAsync();
    if (!listed.Succeeded()) {
      continue;
    }
    for (const auto& child : listed.Value()) {
      const std::string name(child->Name());
      if (child->Kind() == VirtualFileKind::Directory) {
        if (is_dir_ignored(name)) {
          continue;
        }
        const std::string next_rel = rel_prefix.empty() ? name : rel_prefix + "/" + name;
        queue.emplace_back(child, next_rel);
      } else if (child->Kind() == VirtualFileKind::File) {
        const std::string rel = rel_prefix.empty() ? name : rel_prefix + "/" + name;
        collected.push_back(IndexedFileEntry{
            .uri = VfsRegistry::NormalizeUri(child->GetUri()),
            .relative_path = rel,
            .file_name = name,
        });
        if (collected.size() >= max_files) {
          break;
        }
      }
    }
  }

  const std::size_t total = collected.size();
  ReplaceAll(std::move(collected));
  co_return IoResult<std::size_t>::Success(total);
}

// ---------------------------------------------------------------------------
// TextSearchService
// ---------------------------------------------------------------------------

struct TextSearchService::Impl final {
  std::shared_ptr<VfsRegistry> vfs;
};

TextSearchService::TextSearchService(std::shared_ptr<VfsRegistry> vfs) : impl_(std::make_shared<Impl>()) {
  impl_->vfs = std::move(vfs);
}

TextSearchService::~TextSearchService() = default;

Task<IoResult<std::vector<TextSearchFileResult>>> TextSearchService::SearchFilesAsync(
    std::vector<IndexedFileEntry> files,
    TextSearchQuery query
) const {
  if (query.pattern.empty()) {
    co_return IoResult<std::vector<TextSearchFileResult>>::Success({});
  }

  std::optional<std::regex> compiled_regex;
  if (query.use_regex) {
    try {
      auto flags = std::regex::ECMAScript;
      if (!query.case_sensitive) {
        flags |= std::regex::icase;
      }
      compiled_regex.emplace(query.pattern, flags);
    } catch (const std::regex_error& err) {
      co_return IoResult<std::vector<TextSearchFileResult>>::Failure(
          {IoErrorCode::InvalidEncoding, std::string("Invalid search regex: ") + err.what()}
      );
    }
  }

  std::string lowered_pattern;
  if (!query.use_regex && !query.case_sensitive) {
    lowered_pattern.reserve(query.pattern.size());
    for (const char ch : query.pattern) {
      lowered_pattern.push_back(LowerAscii(ch));
    }
  }

  const auto include_globs = ParseGlobList(query.include_glob);
  const auto exclude_globs = ParseGlobList(query.exclude_glob);

  std::vector<TextSearchFileResult> results;
  std::uint32_t total_matches = 0;

  for (const IndexedFileEntry& entry : files) {
    if (total_matches >= query.max_results) {
      break;
    }
    if (!PassesPathFilters(entry, include_globs, exclude_globs)) {
      continue;
    }
    auto resolved = co_await impl_->vfs->ResolveAsync(entry.uri);
    if (!resolved.Succeeded()) {
      continue;
    }
    auto st = co_await resolved.Value()->StatAsync();
    if (st.Succeeded() && st->size_bytes && *st->size_bytes > query.max_file_bytes) {
      continue;
    }
    auto content_res = co_await resolved.Value()->ReadTextAsync();
    if (!content_res.Succeeded() || content_res->empty() || LooksBinary(content_res.Value())) {
      continue;
    }

    const std::string& content = content_res.Value();
    std::vector<TextSearchMatch> file_matches;

    std::size_t line_start = 0;
    std::uint32_t line_number = 0;
    while (line_start <= content.size() && total_matches < query.max_results) {
      const std::size_t newline = content.find('\n', line_start);
      const std::size_t line_end = newline == std::string::npos ? content.size() : newline;
      const std::string_view line(content.data() + line_start, line_end - line_start);

      if (compiled_regex) {
        const std::string line_str(line);
        auto it = std::sregex_iterator(line_str.begin(), line_str.end(), *compiled_regex);
        const auto end = std::sregex_iterator();
        for (; it != end && total_matches < query.max_results; ++it) {
          const std::size_t pos = static_cast<std::size_t>(it->position());
          const std::size_t len = static_cast<std::size_t>(it->length());
          if (len == 0) {
            continue;
          }
          if (query.whole_word) {
            const bool left_ok = pos == 0 || !IsWordChar(line[pos - 1]);
            const bool right_ok = (pos + len >= line.size()) || !IsWordChar(line[pos + len]);
            if (!left_ok || !right_ok) {
              continue;
            }
          }
          const std::uint32_t col_start = Utf8ByteOffsetToUtf16(line, pos);
          const std::uint32_t col_end = Utf8ByteOffsetToUtf16(line, pos + len);
          file_matches.push_back(TextSearchMatch{
              .line = line_number,
              .column = col_start,
              .length = col_end - col_start,
              .preview_line = TrimPreviewLine(line),
          });
          ++total_matches;
        }
      } else {
        std::string haystack;
        std::string_view view_to_search = line;
        std::string_view needle = query.pattern;
        if (!query.case_sensitive) {
          haystack.reserve(line.size());
          for (const char ch : line) {
            haystack.push_back(LowerAscii(ch));
          }
          view_to_search = haystack;
          needle = lowered_pattern;
        }
        std::size_t search_pos = 0;
        while (search_pos < view_to_search.size() && total_matches < query.max_results) {
          const std::size_t found = view_to_search.find(needle, search_pos);
          if (found == std::string_view::npos) {
            break;
          }
          search_pos = found + needle.size();
          if (query.whole_word) {
            const bool left_ok = found == 0 || !IsWordChar(line[found - 1]);
            const bool right_ok = (found + needle.size() >= line.size()) || !IsWordChar(line[found + needle.size()]);
            if (!left_ok || !right_ok) {
              continue;
            }
          }
          const std::uint32_t col_start = Utf8ByteOffsetToUtf16(line, found);
          const std::uint32_t col_end = Utf8ByteOffsetToUtf16(line, found + needle.size());
          file_matches.push_back(TextSearchMatch{
              .line = line_number,
              .column = col_start,
              .length = col_end - col_start,
              .preview_line = TrimPreviewLine(line),
          });
          ++total_matches;
        }
      }

      if (newline == std::string::npos) {
        break;
      }
      line_start = newline + 1;
      ++line_number;
    }

    if (!file_matches.empty()) {
      results.push_back(TextSearchFileResult{
          .uri = entry.uri,
          .relative_path = entry.relative_path,
          .matches = std::move(file_matches),
      });
    }
  }

  co_return IoResult<std::vector<TextSearchFileResult>>::Success(std::move(results));
}

Task<IoResult<TextReplaceSummary>> TextSearchService::ReplaceInFilesAsync(
    std::vector<IndexedFileEntry> files,
    TextSearchQuery query,
    std::string replacement
) const {
  if (query.pattern.empty()) {
    co_return IoResult<TextReplaceSummary>::Success({});
  }

  std::optional<std::regex> compiled_regex;
  if (query.use_regex) {
    try {
      auto flags = std::regex::ECMAScript;
      if (!query.case_sensitive) {
        flags |= std::regex::icase;
      }
      compiled_regex.emplace(query.pattern, flags);
    } catch (const std::regex_error& err) {
      co_return IoResult<TextReplaceSummary>::Failure(
          {IoErrorCode::InvalidEncoding, std::string("Invalid search regex: ") + err.what()}
      );
    }
  }

  std::string lowered_pattern;
  if (!query.use_regex && !query.case_sensitive) {
    lowered_pattern.reserve(query.pattern.size());
    for (const char ch : query.pattern) {
      lowered_pattern.push_back(LowerAscii(ch));
    }
  }

  const auto include_globs = ParseGlobList(query.include_glob);
  const auto exclude_globs = ParseGlobList(query.exclude_glob);
  TextReplaceSummary summary;

  for (const IndexedFileEntry& entry : files) {
    if (!PassesPathFilters(entry, include_globs, exclude_globs)) {
      continue;
    }
    auto resolved = co_await impl_->vfs->ResolveAsync(entry.uri);
    if (!resolved.Succeeded() || !resolved.Value()->Capabilities().can_write) {
      continue;
    }
    auto st = co_await resolved.Value()->StatAsync();
    if (st.Succeeded() && st->size_bytes && *st->size_bytes > query.max_file_bytes) {
      continue;
    }
    auto content_res = co_await resolved.Value()->ReadTextAsync();
    if (!content_res.Succeeded() || content_res->empty() || LooksBinary(content_res.Value())) {
      continue;
    }

    const std::string& src = content_res.Value();
    std::string dst;
    dst.reserve(src.size());
    std::uint32_t file_count = 0;

    if (compiled_regex) {
      std::size_t last = 0;
      auto it = std::sregex_iterator(src.begin(), src.end(), *compiled_regex);
      const auto end = std::sregex_iterator();
      for (; it != end; ++it) {
        const std::size_t pos = static_cast<std::size_t>(it->position());
        const std::size_t len = static_cast<std::size_t>(it->length());
        if (len == 0) {
          continue;
        }
        if (query.whole_word) {
          const bool left_ok = pos == 0 || !IsWordChar(src[pos - 1]);
          const bool right_ok = (pos + len >= src.size()) || !IsWordChar(src[pos + len]);
          if (!left_ok || !right_ok) {
            continue;
          }
        }
        dst.append(src, last, pos - last);
        dst.append(it->format(replacement));
        last = pos + len;
        ++file_count;
      }
      if (file_count > 0) {
        dst.append(src, last, std::string::npos);
      }
    } else {
      std::string lowered_src;
      std::string_view haystack = src;
      std::string_view needle = query.pattern;
      if (!query.case_sensitive) {
        lowered_src.reserve(src.size());
        for (const char ch : src) {
          lowered_src.push_back(LowerAscii(ch));
        }
        haystack = lowered_src;
        needle = lowered_pattern;
      }
      std::size_t pos = 0;
      std::size_t last = 0;
      while (pos < haystack.size()) {
        const std::size_t found = haystack.find(needle, pos);
        if (found == std::string_view::npos) {
          break;
        }
        pos = found + needle.size();
        if (query.whole_word) {
          const bool left_ok = found == 0 || !IsWordChar(src[found - 1]);
          const bool right_ok = (found + needle.size() >= src.size()) || !IsWordChar(src[found + needle.size()]);
          if (!left_ok || !right_ok) {
            continue;
          }
        }
        dst.append(src, last, found - last);
        dst.append(replacement);
        last = found + needle.size();
        ++file_count;
      }
      if (file_count > 0) {
        dst.append(src, last, std::string::npos);
      }
    }

    if (file_count > 0) {
      auto write_res = co_await resolved.Value()->WriteTextAsync(std::move(dst));
      if (write_res.Succeeded()) {
        ++summary.files_modified;
        summary.replacements += file_count;
      }
    }
  }

  co_return IoResult<TextReplaceSummary>::Success(summary);
}

} // namespace huxerui::ide
