#include <huxerui/ide/document.h>

#include <algorithm>
#include <cctype>
#include <map>
#include <mutex>
#include <utility>

namespace huxerui::ide {
namespace {

std::string NormalizeLanguageId(std::string_view raw) {
  std::string out;
  out.reserve(raw.size());
  for (const char ch : raw) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

} // namespace

struct SyntaxRegistry::Impl final {
  mutable std::mutex mutex;
  std::map<std::string, std::string, std::less<>> grammars;
  std::map<std::string, std::string, std::less<>> aliases;
};

SyntaxRegistry::SyntaxRegistry() : impl_(std::make_shared<Impl>()) {
  // Default canonical aliases so files detected via extension map cleanly to SweetLine grammar names.
  impl_->aliases = {
      {"c++", "cpp"},
      {"cc", "cpp"},
      {"cxx", "cpp"},
      {"h", "cpp"},
      {"hh", "cpp"},
      {"hpp", "cpp"},
      {"hxx", "cpp"},
      {"mm", "objc"},
      {"m", "objc"},
      {"json", "jsonc"},
      {"js", "javascript"},
      {"mjs", "javascript"},
      {"cjs", "javascript"},
      {"jsx", "tsx"},
      {"ts", "typescript"},
      {"py", "python"},
      {"rs", "rust"},
      {"kt", "kotlin"},
      {"kts", "kotlin"},
      {"sh", "shell"},
      {"bash", "shell"},
      {"zsh", "shell"},
      {"md", "markdown"},
      {"mdown", "markdown"},
      {"yml", "yaml"},
      {"mk", "makefile"},
      {"patch", "diff"},
  };
}

SyntaxRegistry::~SyntaxRegistry() = default;

void SyntaxRegistry::RegisterGrammarJson(std::string language_id, std::string grammar_json) {
  std::string key = NormalizeLanguageId(language_id);
  if (key.empty() || grammar_json.empty()) {
    return;
  }
  std::lock_guard lock(impl_->mutex);
  impl_->grammars[std::move(key)] = std::move(grammar_json);
}

void SyntaxRegistry::RegisterAlias(std::string alias_id, std::string target_language_id) {
  std::string key = NormalizeLanguageId(alias_id);
  std::string target = NormalizeLanguageId(target_language_id);
  if (key.empty() || target.empty()) {
    return;
  }
  std::lock_guard lock(impl_->mutex);
  impl_->aliases[std::move(key)] = std::move(target);
}

std::optional<std::string> SyntaxRegistry::GrammarJson(std::string_view language_id) const {
  const std::string normalized = NormalizeLanguageId(language_id);
  if (normalized.empty()) {
    return std::nullopt;
  }
  std::lock_guard lock(impl_->mutex);
  if (const auto it = impl_->grammars.find(normalized); it != impl_->grammars.end()) {
    return it->second;
  }
  if (const auto alias_it = impl_->aliases.find(normalized); alias_it != impl_->aliases.end()) {
    if (const auto it = impl_->grammars.find(alias_it->second); it != impl_->grammars.end()) {
      return it->second;
    }
  }
  return std::nullopt;
}

std::vector<std::string> SyntaxRegistry::RegisteredLanguages() const {
  std::lock_guard lock(impl_->mutex);
  std::vector<std::string> out;
  out.reserve(impl_->grammars.size());
  for (const auto& [lang, _] : impl_->grammars) {
    out.push_back(lang);
  }
  return out;
}

} // namespace huxerui::ide
