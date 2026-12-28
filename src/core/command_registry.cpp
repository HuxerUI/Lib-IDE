#include <huxerui/ide/command.h>

#include "core/runtime_internal.h"

#include <algorithm>
#include <cctype>
#include <mutex>
#include <set>
#include <utility>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace huxerui::ide {
namespace {

std::string KeyDisplayName(Key key) {
  if (key >= Key::A && key <= Key::Z) {
    const char ch = static_cast<char>('A' + (static_cast<int>(key) - static_cast<int>(Key::A)));
    return std::string(1, ch);
  }
  if (key >= Key::Digit0 && key <= Key::Digit9) {
    const char ch = static_cast<char>('0' + (static_cast<int>(key) - static_cast<int>(Key::Digit0)));
    return std::string(1, ch);
  }
  switch (key) {
    case Key::Backquote:
      return "`";
    case Key::Comma:
      return ",";
    case Key::Period:
      return ".";
    case Key::Slash:
      return "/";
    case Key::Backslash:
      return "\\";
    case Key::Equal:
      return "=";
    case Key::Minus:
      return "-";
    case Key::PageUp:
      return "PgUp";
    case Key::PageDown:
      return "PgDn";
    case Key::ArrowLeft:
      return "Left";
    case Key::ArrowRight:
      return "Right";
    case Key::ArrowUp:
      return "Up";
    case Key::ArrowDown:
      return "Down";
    case Key::Enter:
      return "Enter";
    case Key::Escape:
      return "Esc";
    case Key::Tab:
      return "Tab";
    case Key::Space:
      return "Space";
    case Key::F1:
      return "F1";
    case Key::F2:
      return "F2";
    case Key::F5:
      return "F5";
    case Key::F12:
      return "F12";
    default:
      return {};
  }
}

// Recursive-descent evaluator for `when` clauses supporting:
//   expr := or_expr
//   or_expr := and_expr ( '||' and_expr )*
//   and_expr := unary ( '&&' unary )*
//   unary := '!' unary | '(' expr ')' | atom
//   atom := ident ( ('==' | '!=') literal )?
class WhenParser final {
public:
  WhenParser(const CommandContext& ctx, std::string_view input) : ctx_(ctx), input_(input) {}

  bool Parse() {
    SkipWs();
    if (pos_ >= input_.size()) {
      return true;
    }
    const bool result = ParseOr();
    return result;
  }

private:
  void SkipWs() {
    while (pos_ < input_.size() && std::isspace(static_cast<unsigned char>(input_[pos_])) != 0) {
      ++pos_;
    }
  }

  bool Match(std::string_view token) {
    SkipWs();
    if (input_.substr(pos_).starts_with(token)) {
      pos_ += token.size();
      return true;
    }
    return false;
  }

  std::string ParseIdentOrString() {
    SkipWs();
    if (pos_ >= input_.size()) {
      return {};
    }
    if (input_[pos_] == '\'' || input_[pos_] == '"') {
      const char quote = input_[pos_++];
      const std::size_t start = pos_;
      while (pos_ < input_.size() && input_[pos_] != quote) {
        ++pos_;
      }
      std::string out(input_.substr(start, pos_ - start));
      if (pos_ < input_.size() && input_[pos_] == quote) {
        ++pos_;
      }
      return out;
    }
    const std::size_t start = pos_;
    while (pos_ < input_.size()) {
      const unsigned char ch = static_cast<unsigned char>(input_[pos_]);
      if (std::isalnum(ch) != 0 || ch == '_' || ch == '.' || ch == '-') {
        ++pos_;
      } else {
        break;
      }
    }
    return std::string(input_.substr(start, pos_ - start));
  }

  bool ParseOr() {
    bool left = ParseAnd();
    while (Match("||")) {
      const bool right = ParseAnd();
      left = left || right;
    }
    return left;
  }

  bool ParseAnd() {
    bool left = ParseUnary();
    while (Match("&&")) {
      const bool right = ParseUnary();
      left = left && right;
    }
    return left;
  }

  bool ParseUnary() {
    if (Match("!")) {
      return !ParseUnary();
    }
    if (Match("(")) {
      const bool inner = ParseOr();
      (void)Match(")");
      return inner;
    }
    return ParseAtom();
  }

  bool ParseAtom() {
    const std::string key = ParseIdentOrString();
    if (key.empty()) {
      return false;
    }
    if (key == "true") {
      return true;
    }
    if (key == "false") {
      return false;
    }
    const bool is_eq = Match("==");
    const bool is_neq = !is_eq && Match("!=");
    if (is_eq || is_neq) {
      const std::string rhs = ParseIdentOrString();
      const auto lhs = ctx_.Get(key);
      bool equal = false;
      if (lhs) {
        if (const auto* s = std::get_if<std::string>(&*lhs)) {
          equal = (*s == rhs);
        } else if (const auto* b = std::get_if<bool>(&*lhs)) {
          equal = (*b ? rhs == "true" : rhs == "false");
        } else if (const auto* i = std::get_if<std::int64_t>(&*lhs)) {
          equal = (std::to_string(*i) == rhs);
        }
      }
      return is_eq ? equal : !equal;
    }
    return ctx_.IsTruthy(key);
  }

  const CommandContext& ctx_;
  std::string_view input_;
  std::size_t pos_ = 0;
};

} // namespace

// CommandContext

void CommandContext::Set(std::string key, ContextValue value) {
  values_[std::move(key)] = std::move(value);
}

void CommandContext::Erase(std::string_view key) {
  const auto it = values_.find(key);
  if (it != values_.end()) {
    values_.erase(it);
  }
}

std::optional<ContextValue> CommandContext::Get(std::string_view key) const {
  const auto it = values_.find(key);
  if (it == values_.end()) {
    return std::nullopt;
  }
  return it->second;
}

bool CommandContext::IsTruthy(std::string_view key) const {
  const auto val = Get(key);
  if (!val) {
    return false;
  }
  if (const auto* b = std::get_if<bool>(&*val)) {
    return *b;
  }
  if (const auto* i = std::get_if<std::int64_t>(&*val)) {
    return *i != 0;
  }
  if (const auto* s = std::get_if<std::string>(&*val)) {
    return !s->empty();
  }
  return false;
}

bool CommandContext::EvaluateWhen(std::string_view expression) const {
  WhenParser parser(*this, expression);
  return parser.Parse();
}

struct CommandRegistry::Impl final {
  struct Entry {
    CommandDescriptor descriptor;
    CommandHandler handler;
  };

  mutable std::mutex mutex;
  std::vector<Entry> commands;
  CommandContext context;
  detail::ReactiveCell<std::uint64_t> revision{1};

  void BumpRevision() {
    revision.Set(revision.Get() + 1);
  }
};

CommandRegistry::CommandRegistry() : impl_(std::make_shared<Impl>()) {}
CommandRegistry::~CommandRegistry() = default;

KeyModifiers CommandRegistry::PrimaryModifier(bool shift, bool alt) noexcept {
  KeyModifiers mods{};
  mods.shift = shift;
  mods.alt = alt;
#if defined(__APPLE__) && !(defined(TARGET_OS_IOS) && TARGET_OS_IOS)
  mods.meta = true;
#else
  mods.control = true;
#endif
  return mods;
}

std::string CommandRegistry::FormatShortcut(const KeyChord& chord) {
  std::string out;
  if (chord.modifiers.control) {
    out += "Ctrl+";
  }
  if (chord.modifiers.alt) {
#if defined(__APPLE__) && !(defined(TARGET_OS_IOS) && TARGET_OS_IOS)
    out += "Opt+";
#else
    out += "Alt+";
#endif
  }
  if (chord.modifiers.shift) {
    out += "Shift+";
  }
  if (chord.modifiers.meta) {
#if defined(__APPLE__) && !(defined(TARGET_OS_IOS) && TARGET_OS_IOS)
    out += "Cmd+";
#else
    out += "Meta+";
#endif
  }
  out += KeyDisplayName(chord.key);
  return out;
}

void CommandRegistry::RegisterCommand(CommandDescriptor descriptor, CommandHandler handler) {
  if (descriptor.id.empty() || !handler) {
    return;
  }
  if (descriptor.shortcut_label.empty() && descriptor.default_shortcut) {
    descriptor.shortcut_label = FormatShortcut(*descriptor.default_shortcut);
  }
  {
    std::lock_guard lock(impl_->mutex);
    bool updated = false;
    for (auto& entry : impl_->commands) {
      if (entry.descriptor.id == descriptor.id) {
        entry.descriptor = std::move(descriptor);
        entry.handler = std::move(handler);
        updated = true;
        break;
      }
    }
    if (!updated) {
      impl_->commands.push_back({std::move(descriptor), std::move(handler)});
    }
  }
  impl_->BumpRevision();
}

bool CommandRegistry::UnregisterCommand(std::string_view command_id) {
  bool removed = false;
  {
    std::lock_guard lock(impl_->mutex);
    const auto before = impl_->commands.size();
    std::erase_if(impl_->commands, [&](const Impl::Entry& e) { return e.descriptor.id == command_id; });
    removed = impl_->commands.size() != before;
  }
  if (removed) {
    impl_->BumpRevision();
  }
  return removed;
}

std::optional<CommandDescriptor> CommandRegistry::Find(std::string_view command_id) const {
  std::lock_guard lock(impl_->mutex);
  for (const auto& entry : impl_->commands) {
    if (entry.descriptor.id == command_id) {
      return entry.descriptor;
    }
  }
  return std::nullopt;
}

std::vector<CommandDescriptor> CommandRegistry::AllCommands() const {
  std::lock_guard lock(impl_->mutex);
  std::vector<CommandDescriptor> result;
  result.reserve(impl_->commands.size());
  for (const auto& entry : impl_->commands) {
    result.push_back(entry.descriptor);
  }
  return result;
}

std::vector<CommandDescriptor> CommandRegistry::AvailableCommands() const {
  std::lock_guard lock(impl_->mutex);
  std::vector<CommandDescriptor> result;
  for (const auto& entry : impl_->commands) {
    if (impl_->context.EvaluateWhen(entry.descriptor.when)) {
      result.push_back(entry.descriptor);
    }
  }
  return result;
}

bool CommandRegistry::Execute(std::string_view command_id, std::string_view argument, bool ignore_when) const {
  CommandHandler handler;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& entry : impl_->commands) {
      if (entry.descriptor.id == command_id) {
        if (!ignore_when && !impl_->context.EvaluateWhen(entry.descriptor.when)) {
          return false;
        }
        handler = entry.handler;
        break;
      }
    }
  }
  if (!handler) {
    return false;
  }
  handler(argument);
  return true;
}

bool CommandRegistry::DispatchShortcut(Key key, KeyModifiers modifiers) const {
  const KeyChord incoming{key, modifiers};
  CommandHandler handler;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& entry : impl_->commands) {
      if (entry.descriptor.default_shortcut && *entry.descriptor.default_shortcut == incoming &&
          impl_->context.EvaluateWhen(entry.descriptor.when)) {
        handler = entry.handler;
        break;
      }
    }
  }
  if (!handler) {
    return false;
  }
  handler({});
  return true;
}

void CommandRegistry::SetContext(std::string key, ContextValue value) {
  bool changed = false;
  {
    std::lock_guard lock(impl_->mutex);
    const auto existing = impl_->context.Get(key);
    if (!existing || *existing != value) {
      impl_->context.Set(std::move(key), std::move(value));
      changed = true;
    }
  }
  if (changed) {
    impl_->BumpRevision();
  }
}

CommandContext CommandRegistry::ContextSnapshot() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->context;
}

State<std::uint64_t> CommandRegistry::ObservableRevision() const {
  return impl_->revision.Observable();
}

void CommandRegistry::BindShortcutsToWindow(const WindowHandle& window) const {
  // Deduplicate chords so WindowHandle::OnShortcut() never receives duplicate registrations.
  std::vector<KeyChord> unique_chords;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& entry : impl_->commands) {
      if (!entry.descriptor.default_shortcut) {
        continue;
      }
      const KeyChord chord = *entry.descriptor.default_shortcut;
      if (std::find(unique_chords.begin(), unique_chords.end(), chord) == unique_chords.end()) {
        unique_chords.push_back(chord);
      }
    }
  }

  std::weak_ptr<Impl> weak_impl = impl_;
  for (const KeyChord& chord : unique_chords) {
    window.OnShortcut(chord.key, chord.modifiers, [weak_impl, chord]() -> bool {
      auto impl = weak_impl.lock();
      if (!impl) {
        return false;
      }
      CommandHandler handler;
      {
        std::lock_guard lock(impl->mutex);
        for (const auto& entry : impl->commands) {
          if (entry.descriptor.default_shortcut && *entry.descriptor.default_shortcut == chord &&
              impl->context.EvaluateWhen(entry.descriptor.when)) {
            handler = entry.handler;
            break;
          }
        }
      }
      if (!handler) {
        return false;
      }
      handler({});
      return true;
    });
  }
}

} // namespace huxerui::ide
