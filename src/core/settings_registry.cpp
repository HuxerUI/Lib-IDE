#include <huxerui/ide/settings.h>

#include "core/runtime_internal.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>
#include <mutex>
#include <sstream>
#include <utility>

namespace huxerui::ide {
namespace {

std::string LowerAscii(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (const char ch : input) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

int CategoryRank(std::string_view category) noexcept {
  if (category == "Appearance") return 10;
  if (category == "Editor") return 20;
  if (category == "Diff Viewer") return 30;
  if (category == "Source Control") return 40;
  if (category == "Workbench") return 50;
  if (category == "Terminal") return 60;
  if (category == "Extensions") return 900;
  return 200;
}

std::string SerializeSettingValue(const SettingValue& value) {
  if (const auto* b = std::get_if<bool>(&value)) {
    return *b ? "true" : "false";
  }
  if (const auto* i = std::get_if<std::int64_t>(&value)) {
    return std::to_string(*i);
  }
  if (const auto* d = std::get_if<double>(&value)) {
    std::ostringstream oss;
    oss << *d;
    return oss.str();
  }
  if (const auto* s = std::get_if<std::string>(&value)) {
    return *s;
  }
  return {};
}

std::optional<SettingValue> ParseSettingValue(SettingKind kind, std::string_view raw) {
  switch (kind) {
    case SettingKind::Bool:
      if (raw == "true" || raw == "1") return SettingValue{true};
      if (raw == "false" || raw == "0") return SettingValue{false};
      return std::nullopt;
    case SettingKind::Int: {
      char* end = nullptr;
      const std::string buf(raw);
      const long long v = std::strtoll(buf.c_str(), &end, 10);
      if (end == buf.c_str()) return std::nullopt;
      return SettingValue{static_cast<std::int64_t>(v)};
    }
    case SettingKind::Float: {
      char* end = nullptr;
      const std::string buf(raw);
      const double v = std::strtod(buf.c_str(), &end);
      if (end == buf.c_str() || !std::isfinite(v)) return std::nullopt;
      return SettingValue{v};
    }
    case SettingKind::Enum:
    case SettingKind::String:
      return SettingValue{std::string(raw)};
  }
  return std::nullopt;
}

bool ValuesEqual(const SettingValue& a, const SettingValue& b) noexcept {
  if (a.index() != b.index()) {
    return false;
  }
  if (const auto* da = std::get_if<double>(&a)) {
    return std::abs(*da - std::get<double>(b)) < 1e-6;
  }
  return a == b;
}

std::optional<SettingValue> NormalizeValue(const SettingDescriptor& desc, SettingValue value) {
  switch (desc.kind) {
    case SettingKind::Bool:
      if (!std::holds_alternative<bool>(value)) return std::nullopt;
      return value;
    case SettingKind::Int: {
      std::int64_t v = 0;
      if (const auto* iv = std::get_if<std::int64_t>(&value)) {
        v = *iv;
      } else if (const auto* dv = std::get_if<double>(&value)) {
        v = static_cast<std::int64_t>(std::llround(*dv));
      } else {
        return std::nullopt;
      }
      if (desc.max_value > desc.min_value) {
        v = std::clamp<std::int64_t>(v, static_cast<std::int64_t>(desc.min_value),
                                     static_cast<std::int64_t>(desc.max_value));
      }
      return SettingValue{v};
    }
    case SettingKind::Float: {
      double v = 0.0;
      if (const auto* dv = std::get_if<double>(&value)) {
        v = *dv;
      } else if (const auto* iv = std::get_if<std::int64_t>(&value)) {
        v = static_cast<double>(*iv);
      } else {
        return std::nullopt;
      }
      if (!std::isfinite(v)) return std::nullopt;
      if (desc.max_value > desc.min_value) {
        v = std::clamp(v, desc.min_value, desc.max_value);
      }
      return SettingValue{v};
    }
    case SettingKind::Enum: {
      const auto* sv = std::get_if<std::string>(&value);
      if (!sv) return std::nullopt;
      if (!desc.enum_options.empty()) {
        const bool valid = std::any_of(desc.enum_options.begin(), desc.enum_options.end(),
                                       [&](const SettingEnumOption& opt) { return opt.value == *sv; });
        if (!valid) return std::nullopt;
      }
      return value;
    }
    case SettingKind::String:
      if (!std::holds_alternative<std::string>(value)) return std::nullopt;
      return value;
  }
  return std::nullopt;
}

} // namespace

// ---------------------------------------------------------------------------
// SettingsRegistry::Subscription
// ---------------------------------------------------------------------------

SettingsRegistry::Subscription::Subscription(std::function<void()> unsubscribe)
    : unsubscribe_(std::move(unsubscribe)) {}

SettingsRegistry::Subscription::Subscription(Subscription&& other) noexcept
    : unsubscribe_(std::exchange(other.unsubscribe_, {})) {}

SettingsRegistry::Subscription& SettingsRegistry::Subscription::operator=(Subscription&& other) noexcept {
  if (this != &other) {
    Reset();
    unsubscribe_ = std::exchange(other.unsubscribe_, {});
  }
  return *this;
}

SettingsRegistry::Subscription::~Subscription() {
  Reset();
}

void SettingsRegistry::Subscription::Reset() noexcept {
  if (auto fn = std::exchange(unsubscribe_, {})) {
    fn();
  }
}

// ---------------------------------------------------------------------------
// SettingsRegistry::Impl
// ---------------------------------------------------------------------------

struct SettingsRegistry::Impl final {
  struct ListenerEntry {
    std::uint64_t token = 0;
    std::string target_id; // empty = wildcard
    std::function<void(const std::string&, const SettingValue&)> callback;
  };

  mutable std::mutex mutex;
  std::map<std::string, SettingDescriptor, std::less<>> descriptors;
  std::map<std::string, SettingValue, std::less<>> overrides;
  std::vector<ListenerEntry> listeners;
  std::uint64_t next_token = 1;
  std::shared_ptr<IdeStateStore> store;
  std::optional<TaskScope> task_scope;
  detail::ReactiveCell<std::uint64_t> revision{1};

  void BumpRevision() {
    revision.Set(revision.Get() + 1);
  }

  void Notify(const std::string& id, const SettingValue& value) {
    std::vector<std::function<void(const std::string&, const SettingValue&)>> snapshot;
    {
      std::lock_guard lock(mutex);
      for (const auto& entry : listeners) {
        if (entry.target_id.empty() || entry.target_id == id) {
          snapshot.push_back(entry.callback);
        }
      }
    }
    for (const auto& cb : snapshot) {
      if (cb) {
        cb(id, value);
      }
    }
  }

  void PersistAsync(const std::string& id, const SettingValue& value) {
    std::shared_ptr<IdeStateStore> st;
    std::optional<TaskScope> scope;
    {
      std::lock_guard lock(mutex);
      st = store;
      scope = task_scope;
    }
    if (!st || !scope) {
      return;
    }
    const std::string key = "setting." + id;
    const std::string serialized = SerializeSettingValue(value);
    scope->Launch([st, key, serialized]() -> Task<void> {
      (void)co_await st->SetPreferenceAsync(key, serialized);
    });
  }
};

// ---------------------------------------------------------------------------
// SettingsRegistry
// ---------------------------------------------------------------------------

SettingsRegistry::SettingsRegistry() : impl_(std::make_shared<Impl>()) {}

SettingsRegistry::~SettingsRegistry() = default;

void SettingsRegistry::Register(SettingDescriptor descriptor) {
  if (descriptor.id.empty()) {
    return;
  }
  if (descriptor.category.empty()) {
    descriptor.category = descriptor.plugin_id.empty() ? "Workbench" : "Extensions";
  }
  if (descriptor.subcategory.empty()) {
    descriptor.subcategory = descriptor.plugin_id.empty() ? "General" : descriptor.plugin_id;
  }
  {
    std::lock_guard lock(impl_->mutex);
    impl_->descriptors[descriptor.id] = std::move(descriptor);
  }
  impl_->BumpRevision();
}

bool SettingsRegistry::Unregister(std::string_view id) {
  bool removed = false;
  {
    std::lock_guard lock(impl_->mutex);
    if (const auto it = impl_->descriptors.find(id); it != impl_->descriptors.end()) {
      impl_->descriptors.erase(it);
      removed = true;
    }
  }
  if (removed) {
    impl_->BumpRevision();
  }
  return removed;
}

std::size_t SettingsRegistry::UnregisterPlugin(std::string_view plugin_id) {
  if (plugin_id.empty()) {
    return 0;
  }
  std::size_t removed = 0;
  {
    std::lock_guard lock(impl_->mutex);
    for (auto it = impl_->descriptors.begin(); it != impl_->descriptors.end();) {
      if (it->second.plugin_id == plugin_id) {
        it = impl_->descriptors.erase(it);
        ++removed;
      } else {
        ++it;
      }
    }
  }
  if (removed > 0) {
    impl_->BumpRevision();
  }
  return removed;
}

std::optional<SettingDescriptor> SettingsRegistry::FindDescriptor(std::string_view id) const {
  std::lock_guard lock(impl_->mutex);
  if (const auto it = impl_->descriptors.find(id); it != impl_->descriptors.end()) {
    return it->second;
  }
  return std::nullopt;
}

std::vector<SettingDescriptor> SettingsRegistry::AllDescriptors() const {
  std::vector<SettingDescriptor> out;
  {
    std::lock_guard lock(impl_->mutex);
    out.reserve(impl_->descriptors.size());
    for (const auto& [_, desc] : impl_->descriptors) {
      out.push_back(desc);
    }
  }
  std::sort(out.begin(), out.end(), [](const SettingDescriptor& a, const SettingDescriptor& b) {
    const int ra = CategoryRank(a.category);
    const int rb = CategoryRank(b.category);
    if (ra != rb) return ra < rb;
    if (a.category != b.category) return a.category < b.category;
    if (a.subcategory != b.subcategory) {
      if (a.subcategory == "General") return true;
      if (b.subcategory == "General") return false;
      return a.subcategory < b.subcategory;
    }
    if (a.order != b.order) return a.order < b.order;
    return a.id < b.id;
  });
  return out;
}

std::vector<SettingCategoryInfo> SettingsRegistry::Categories() const {
  const auto all = AllDescriptors();
  std::vector<SettingCategoryInfo> cats;
  std::lock_guard lock(impl_->mutex);

  for (const auto& desc : all) {
    SettingCategoryInfo* cat = nullptr;
    for (auto& existing : cats) {
      if (existing.name == desc.category) {
        cat = &existing;
        break;
      }
    }
    if (!cat) {
      cats.push_back(SettingCategoryInfo{
          .name = desc.category,
          .is_plugin_category = !desc.plugin_id.empty(),
      });
      cat = &cats.back();
    } else if (desc.plugin_id.empty()) {
      cat->is_plugin_category = false;
    }

    ++cat->total_count;
    if (const auto ov = impl_->overrides.find(desc.id);
        ov != impl_->overrides.end() && !ValuesEqual(ov->second, desc.default_value)) {
      ++cat->modified_count;
    }
    if (std::find(cat->subcategories.begin(), cat->subcategories.end(), desc.subcategory) ==
        cat->subcategories.end()) {
      cat->subcategories.push_back(desc.subcategory);
    }
  }
  return cats;
}

std::vector<SettingDescriptor> SettingsRegistry::Search(std::string_view query, bool modified_only) const {
  const auto all = AllDescriptors();
  const std::string needle = LowerAscii(query);
  std::vector<SettingDescriptor> out;
  std::lock_guard lock(impl_->mutex);

  for (const auto& desc : all) {
    if (modified_only) {
      const auto ov = impl_->overrides.find(desc.id);
      if (ov == impl_->overrides.end() || ValuesEqual(ov->second, desc.default_value)) {
        continue;
      }
    }
    if (!needle.empty()) {
      bool matched = LowerAscii(desc.title).find(needle) != std::string::npos ||
                     LowerAscii(desc.description).find(needle) != std::string::npos ||
                     LowerAscii(desc.id).find(needle) != std::string::npos ||
                     LowerAscii(desc.category).find(needle) != std::string::npos ||
                     LowerAscii(desc.subcategory).find(needle) != std::string::npos ||
                     LowerAscii(desc.plugin_id).find(needle) != std::string::npos;
      if (!matched) {
        for (const auto& kw : desc.keywords) {
          if (LowerAscii(kw).find(needle) != std::string::npos) {
            matched = true;
            break;
          }
        }
      }
      if (!matched) {
        continue;
      }
    }
    out.push_back(desc);
  }
  return out;
}

std::optional<SettingValue> SettingsRegistry::Get(std::string_view id) const {
  std::lock_guard lock(impl_->mutex);
  const auto desc_it = impl_->descriptors.find(id);
  if (desc_it == impl_->descriptors.end()) {
    return std::nullopt;
  }
  if (const auto ov = impl_->overrides.find(id); ov != impl_->overrides.end()) {
    return ov->second;
  }
  return desc_it->second.default_value;
}

bool SettingsRegistry::GetBool(std::string_view id, bool fallback) const {
  if (const auto v = Get(id)) {
    if (const auto* b = std::get_if<bool>(&*v)) return *b;
  }
  return fallback;
}

std::int64_t SettingsRegistry::GetInt(std::string_view id, std::int64_t fallback) const {
  if (const auto v = Get(id)) {
    if (const auto* i = std::get_if<std::int64_t>(&*v)) return *i;
  }
  return fallback;
}

double SettingsRegistry::GetFloat(std::string_view id, double fallback) const {
  if (const auto v = Get(id)) {
    if (const auto* d = std::get_if<double>(&*v)) return *d;
    if (const auto* i = std::get_if<std::int64_t>(&*v)) return static_cast<double>(*i);
  }
  return fallback;
}

std::string SettingsRegistry::GetString(std::string_view id, std::string fallback) const {
  if (const auto v = Get(id)) {
    if (const auto* s = std::get_if<std::string>(&*v)) return *s;
  }
  return fallback;
}

bool SettingsRegistry::Set(std::string_view id, SettingValue value) {
  std::string key;
  SettingValue normalized;
  bool changed = false;
  {
    std::lock_guard lock(impl_->mutex);
    const auto desc_it = impl_->descriptors.find(id);
    if (desc_it == impl_->descriptors.end()) {
      return false;
    }
    auto norm = NormalizeValue(desc_it->second, std::move(value));
    if (!norm) {
      return false;
    }
    key = desc_it->first;
    normalized = std::move(*norm);

    const auto ov_it = impl_->overrides.find(key);
    const SettingValue& current = (ov_it != impl_->overrides.end()) ? ov_it->second : desc_it->second.default_value;
    if (!ValuesEqual(current, normalized)) {
      changed = true;
      if (ValuesEqual(normalized, desc_it->second.default_value)) {
        impl_->overrides.erase(key);
      } else {
        impl_->overrides[key] = normalized;
      }
    }
  }
  if (changed) {
    impl_->PersistAsync(key, normalized);
    impl_->BumpRevision();
    impl_->Notify(key, normalized);
  }
  return true;
}

bool SettingsRegistry::Reset(std::string_view id) {
  std::string key;
  SettingValue default_val;
  bool changed = false;
  {
    std::lock_guard lock(impl_->mutex);
    const auto desc_it = impl_->descriptors.find(id);
    if (desc_it == impl_->descriptors.end()) {
      return false;
    }
    key = desc_it->first;
    default_val = desc_it->second.default_value;
    if (const auto ov = impl_->overrides.find(key); ov != impl_->overrides.end()) {
      changed = !ValuesEqual(ov->second, default_val);
      impl_->overrides.erase(ov);
    }
  }
  if (changed) {
    impl_->PersistAsync(key, default_val);
    impl_->BumpRevision();
    impl_->Notify(key, default_val);
  }
  return changed;
}

std::size_t SettingsRegistry::ResetCategory(std::string_view category) {
  std::vector<std::string> targets;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& [id, desc] : impl_->descriptors) {
      if (desc.category == category && impl_->overrides.contains(id)) {
        targets.push_back(id);
      }
    }
  }
  std::size_t count = 0;
  for (const auto& id : targets) {
    if (Reset(id)) {
      ++count;
    }
  }
  return count;
}

std::size_t SettingsRegistry::ResetAll() {
  std::vector<std::string> targets;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& [id, _] : impl_->overrides) {
      targets.push_back(id);
    }
  }
  std::size_t count = 0;
  for (const auto& id : targets) {
    if (Reset(id)) {
      ++count;
    }
  }
  return count;
}

bool SettingsRegistry::IsModified(std::string_view id) const {
  std::lock_guard lock(impl_->mutex);
  const auto desc_it = impl_->descriptors.find(id);
  const auto ov_it = impl_->overrides.find(id);
  if (desc_it == impl_->descriptors.end() || ov_it == impl_->overrides.end()) {
    return false;
  }
  return !ValuesEqual(ov_it->second, desc_it->second.default_value);
}

std::size_t SettingsRegistry::ModifiedCount() const {
  std::lock_guard lock(impl_->mutex);
  std::size_t count = 0;
  for (const auto& [id, ov] : impl_->overrides) {
    if (const auto it = impl_->descriptors.find(id); it != impl_->descriptors.end()) {
      if (!ValuesEqual(ov, it->second.default_value)) {
        ++count;
      }
    }
  }
  return count;
}

void SettingsRegistry::AttachStore(std::shared_ptr<IdeStateStore> store, std::optional<TaskScope> scope) {
  std::lock_guard lock(impl_->mutex);
  impl_->store = std::move(store);
  impl_->task_scope = std::move(scope);
}

Task<void> SettingsRegistry::LoadFromStoreAsync() {
  std::shared_ptr<IdeStateStore> st;
  std::vector<SettingDescriptor> descs;
  {
    std::lock_guard lock(impl_->mutex);
    st = impl_->store;
    descs.reserve(impl_->descriptors.size());
    for (const auto& [_, d] : impl_->descriptors) {
      descs.push_back(d);
    }
  }
  if (!st) {
    co_return;
  }

  std::vector<std::pair<std::string, SettingValue>> applied;
  for (const auto& desc : descs) {
    auto res = co_await st->GetPreferenceAsync("setting." + desc.id);
    if (!res.Succeeded() || !res->has_value()) {
      continue;
    }
    auto parsed = ParseSettingValue(desc.kind, *res.Value());
    if (!parsed) {
      continue;
    }
    auto norm = NormalizeValue(desc, std::move(*parsed));
    if (!norm || ValuesEqual(*norm, desc.default_value)) {
      continue;
    }
    {
      std::lock_guard lock(impl_->mutex);
      impl_->overrides[desc.id] = *norm;
    }
    applied.emplace_back(desc.id, std::move(*norm));
  }

  if (!applied.empty()) {
    impl_->BumpRevision();
    for (const auto& [id, val] : applied) {
      impl_->Notify(id, val);
    }
  }
}

SettingsRegistry::Subscription SettingsRegistry::Subscribe(
    std::string id,
    std::function<void(const std::string&, const SettingValue&)> listener
) {
  std::uint64_t token = 0;
  {
    std::lock_guard lock(impl_->mutex);
    token = impl_->next_token++;
    impl_->listeners.push_back(Impl::ListenerEntry{
        .token = token,
        .target_id = std::move(id),
        .callback = std::move(listener),
    });
  }
  std::weak_ptr<Impl> weak_impl = impl_;
  return Subscription([weak_impl, token] {
    if (auto locked = weak_impl.lock()) {
      std::lock_guard lock(locked->mutex);
      locked->listeners.erase(
          std::remove_if(locked->listeners.begin(), locked->listeners.end(),
                         [token](const Impl::ListenerEntry& e) { return e.token == token; }),
          locked->listeners.end()
      );
    }
  });
}

State<std::uint64_t> SettingsRegistry::ObservableRevision() const {
  return impl_->revision.Observable();
}

} // namespace huxerui::ide
