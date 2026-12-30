#include <huxerui/ide/settings.h>

#include "core/runtime_internal.h"

#include <huxerui/app.h>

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

struct SettingsRegistry::Impl final {
  struct ListenerEntry {
    std::uint64_t token = 0;
    std::string target_id; // empty = wildcard
    std::function<void(const std::string&, const SettingValue&)> callback;
  };

  mutable std::mutex mutex;
  std::map<std::string, SettingCategoryDescriptor, std::less<>> categories;
  std::map<std::string, SettingDescriptor, std::less<>> descriptors;
  std::map<std::string, std::uint64_t, std::less<>> reg_seq;
  std::map<std::string, SettingValue, std::less<>> overrides;
  std::map<std::string, std::uint64_t, std::less<>> key_generations;
  std::map<std::string, std::string, std::less<>> pending_persists;
  std::string persist_in_flight_key;
  bool persist_draining = false;
  std::vector<ListenerEntry> listeners;
  std::uint64_t next_token = 1;
  std::uint64_t next_reg_seq = 1;
  std::shared_ptr<IdeStateStore> store;
  std::shared_ptr<Resources> resources;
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

  static void EnqueuePersist(const std::shared_ptr<Impl>& self, const std::string& id, const SettingValue& value) {
    std::shared_ptr<IdeStateStore> st;
    std::optional<TaskScope> scope;
    bool should_launch = false;
    {
      std::lock_guard lock(self->mutex);
      st = self->store;
      scope = self->task_scope;
      if (!st || !scope) {
        return;
      }
      self->pending_persists["setting." + id] = SerializeSettingValue(value);
      if (!self->persist_draining) {
        self->persist_draining = true;
        should_launch = true;
      }
    }
    if (!should_launch) {
      return;
    }
    std::weak_ptr<Impl> weak_self = self;
    scope->Launch([weak_self, st]() -> Task<void> {
      for (;;) {
        std::string next_key;
        std::string next_val;
        {
          auto locked = weak_self.lock();
          if (!locked) {
            co_return;
          }
          std::lock_guard lock(locked->mutex);
          if (locked->pending_persists.empty()) {
            locked->persist_in_flight_key.clear();
            locked->persist_draining = false;
            co_return;
          }
          auto it = locked->pending_persists.begin();
          next_key = it->first;
          next_val = std::move(it->second);
          locked->pending_persists.erase(it);
          locked->persist_in_flight_key = next_key;
        }
        (void)co_await st->SetPreferenceAsync(next_key, next_val);
      }
    });
  }
};

SettingsRegistry::SettingsRegistry() : impl_(std::make_shared<Impl>()) {}

SettingsRegistry::~SettingsRegistry() = default;

void SettingsRegistry::RegisterCategory(SettingCategoryDescriptor descriptor) {
  if (descriptor.id.empty()) {
    return;
  }
  {
    std::lock_guard lock(impl_->mutex);
    impl_->categories[descriptor.id] = std::move(descriptor);
  }
  impl_->BumpRevision();
}

bool SettingsRegistry::UnregisterCategory(std::string_view category_id) {
  bool removed = false;
  {
    std::lock_guard lock(impl_->mutex);
    if (const auto it = impl_->categories.find(category_id); it != impl_->categories.end()) {
      impl_->categories.erase(it);
      removed = true;
    }
  }
  if (removed) {
    impl_->BumpRevision();
  }
  return removed;
}

void SettingsRegistry::Register(SettingDescriptor descriptor) {
  if (descriptor.id.empty()) {
    return;
  }
  if (descriptor.category.empty()) {
    descriptor.category = descriptor.plugin_id.empty() ? "Workbench" : "Extensions";
  }
  if (descriptor.subcategory == StringVariant{} && !descriptor.plugin_id.empty()) {
    descriptor.subcategory = descriptor.plugin_id;
  }
  {
    std::lock_guard lock(impl_->mutex);
    if (!impl_->reg_seq.contains(descriptor.id)) {
      impl_->reg_seq[descriptor.id] = impl_->next_reg_seq++;
    }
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
      if (const auto sit = impl_->reg_seq.find(id); sit != impl_->reg_seq.end()) {
        impl_->reg_seq.erase(sit);
      }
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
        impl_->reg_seq.erase(it->first);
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
  struct Entry {
    SettingDescriptor desc;
    std::uint64_t seq = 0;
  };
  std::vector<Entry> entries;
  std::map<std::string, std::int32_t, std::less<>> cat_orders;
  {
    std::lock_guard lock(impl_->mutex);
    entries.reserve(impl_->descriptors.size());
    for (const auto& [id, desc] : impl_->descriptors) {
      const auto seq_it = impl_->reg_seq.find(id);
      entries.push_back(Entry{desc, seq_it != impl_->reg_seq.end() ? seq_it->second : 0U});
    }
    for (const auto& [cid, cdesc] : impl_->categories) {
      cat_orders[cid] = cdesc.order;
    }
  }

  // Assign deterministic per-category subcategory ranks by first registration order (empty section always first).
  std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.seq < b.seq; });
  std::map<std::string, std::vector<StringVariant>, std::less<>> sub_order_by_cat;
  for (const auto& entry : entries) {
    if (entry.desc.subcategory == StringVariant{}) {
      continue;
    }
    auto& subs = sub_order_by_cat[entry.desc.category];
    if (std::find(subs.begin(), subs.end(), entry.desc.subcategory) == subs.end()) {
      subs.push_back(entry.desc.subcategory);
    }
  }

  auto cat_rank = [&](const std::string& category) -> std::int32_t {
    if (const auto it = cat_orders.find(category); it != cat_orders.end()) {
      return it->second;
    }
    return 200;
  };
  auto sub_rank = [&](const std::string& category, const StringVariant& sub) -> std::size_t {
    if (sub == StringVariant{}) {
      return 0U;
    }
    if (const auto it = sub_order_by_cat.find(category); it != sub_order_by_cat.end()) {
      const auto pos = std::find(it->second.begin(), it->second.end(), sub);
      if (pos != it->second.end()) {
        return static_cast<std::size_t>(pos - it->second.begin()) + 1U;
      }
    }
    return 1U;
  };

  std::sort(entries.begin(), entries.end(), [&](const Entry& a, const Entry& b) {
    const std::int32_t ra = cat_rank(a.desc.category);
    const std::int32_t rb = cat_rank(b.desc.category);
    if (ra != rb) return ra < rb;
    if (a.desc.category != b.desc.category) return a.desc.category < b.desc.category;
    const std::size_t sa = sub_rank(a.desc.category, a.desc.subcategory);
    const std::size_t sb = sub_rank(b.desc.category, b.desc.subcategory);
    if (sa != sb) return sa < sb;
    if (a.desc.order != b.desc.order) return a.desc.order < b.desc.order;
    return a.desc.id < b.desc.id;
  });

  std::vector<SettingDescriptor> out;
  out.reserve(entries.size());
  for (auto& entry : entries) {
    out.push_back(std::move(entry.desc));
  }
  return out;
}

std::vector<SettingCategoryInfo> SettingsRegistry::Categories() const {
  const auto all = AllDescriptors();
  std::vector<SettingCategoryInfo> cats;
  std::lock_guard lock(impl_->mutex);

  for (const auto& desc : all) {
    SettingCategoryInfo* cat = nullptr;
    for (auto& existing : cats) {
      if (existing.id == desc.category) {
        cat = &existing;
        break;
      }
    }
    if (!cat) {
      StringVariant title = desc.category;
      std::string icon_id = "sliders";
      if (const auto cit = impl_->categories.find(desc.category); cit != impl_->categories.end()) {
        if (cit->second.title != StringVariant{}) {
          title = cit->second.title;
        }
        if (!cit->second.icon_id.empty()) {
          icon_id = cit->second.icon_id;
        }
      }
      cats.push_back(SettingCategoryInfo{
          .id = desc.category,
          .title = std::move(title),
          .icon_id = std::move(icon_id),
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
  std::shared_ptr<Resources> resources;
  std::optional<Locale> configured_locale;
  if (!needle.empty()) {
    {
      std::lock_guard lock(impl_->mutex);
      resources = impl_->resources;
      if (const auto it = impl_->overrides.find("appearance.language"); it != impl_->overrides.end()) {
        if (const auto* lang = std::get_if<std::string>(&it->second);
            lang && !lang->empty() && *lang != "auto") {
          try {
            configured_locale = Locale::FromLanguageTag(*lang);
          } catch (...) {
          }
        }
      }
    }
    if (!resources) {
      try {
        resources = UseService<Resources>();
      } catch (...) {
      }
    }
  }
  auto matches_variant = [&](const StringVariant& value) -> bool {
    if (!resources || value == StringVariant{}) {
      return false;
    }
    try {
      if (configured_locale.has_value()) {
        ResourceConfiguration cfg = resources->Configuration();
        cfg.locale = *configured_locale;
        if (LowerAscii(resources->GetString(value, cfg)).find(needle) != std::string::npos) {
          return true;
        }
      }
      if (LowerAscii(resources->GetString(value)).find(needle) != std::string::npos) {
        return true;
      }
      ResourceConfiguration def_cfg = resources->Configuration();
      def_cfg.locale = Locale::Default();
      return LowerAscii(resources->GetString(value, def_cfg)).find(needle) != std::string::npos;
    } catch (...) {
      return false;
    }
  };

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
      bool matched = matches_variant(desc.title) ||
                     matches_variant(desc.description) ||
                     matches_variant(desc.subcategory) ||
                     LowerAscii(desc.id).find(needle) != std::string::npos ||
                     LowerAscii(desc.category).find(needle) != std::string::npos ||
                     LowerAscii(desc.plugin_id).find(needle) != std::string::npos;
      if (!matched) {
        if (const auto cit = impl_->categories.find(desc.category); cit != impl_->categories.end()) {
          matched = matches_variant(cit->second.title);
        }
      }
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
      ++impl_->key_generations[key];
      if (ValuesEqual(normalized, desc_it->second.default_value)) {
        impl_->overrides.erase(key);
      } else {
        impl_->overrides[key] = normalized;
      }
    }
  }
  if (changed) {
    Impl::EnqueuePersist(impl_, key, normalized);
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
      if (changed) {
        ++impl_->key_generations[key];
      }
    }
  }
  if (changed) {
    Impl::EnqueuePersist(impl_, key, default_val);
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
  std::map<std::string, std::uint64_t, std::less<>> start_generations;
  {
    std::lock_guard lock(impl_->mutex);
    st = impl_->store;
    start_generations = impl_->key_generations;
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
    const std::string pref_key = "setting." + desc.id;
    const auto start_it = start_generations.find(desc.id);
    const std::uint64_t start_gen = (start_it != start_generations.end()) ? start_it->second : 0U;
    {
      std::lock_guard lock(impl_->mutex);
      const auto cur_it = impl_->key_generations.find(desc.id);
      const std::uint64_t cur_gen = (cur_it != impl_->key_generations.end()) ? cur_it->second : 0U;
      if (cur_gen != start_gen || impl_->pending_persists.contains(pref_key) ||
          impl_->persist_in_flight_key == pref_key) {
        continue;
      }
    }
    auto res = co_await st->GetPreferenceAsync(pref_key);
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
      const auto cur_it = impl_->key_generations.find(desc.id);
      const std::uint64_t cur_gen = (cur_it != impl_->key_generations.end()) ? cur_it->second : 0U;
      if (cur_gen != start_gen || impl_->pending_persists.contains(pref_key) ||
          impl_->persist_in_flight_key == pref_key) {
        continue;
      }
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

SettingsRegistry::Subscription SettingsRegistry::Subscribe(std::string id,
    std::function<void(const std::string&, const SettingValue&)> listener) {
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

void detail::SettingsInternal::AttachResources(SettingsRegistry& registry, std::shared_ptr<Resources> resources) {
  std::lock_guard lock(registry.impl_->mutex);
  registry.impl_->resources = std::move(resources);
}

} // namespace huxerui::ide
