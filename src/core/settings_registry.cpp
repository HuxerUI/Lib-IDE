#include <huxerui/ide/settings.h>

#include "core/runtime_internal.h"

#include <huxerui/app.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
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

nlohmann::json SettingValueToJson(const SettingValue& value) {
  if (const auto* b = std::get_if<bool>(&value)) {
    return nlohmann::json(*b);
  }
  if (const auto* i = std::get_if<std::int64_t>(&value)) {
    return nlohmann::json(*i);
  }
  if (const auto* d = std::get_if<double>(&value)) {
    return nlohmann::json(*d);
  }
  if (const auto* s = std::get_if<std::string>(&value)) {
    return nlohmann::json(*s);
  }
  return nlohmann::json{};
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

std::optional<SettingValue> ParseSettingJsonValue(SettingKind kind, const nlohmann::json& j) {
  switch (kind) {
    case SettingKind::Bool:
      if (j.is_boolean()) return SettingValue{j.get<bool>()};
      return std::nullopt;
    case SettingKind::Int:
      if (j.is_number_integer()) return SettingValue{j.get<std::int64_t>()};
      if (j.is_number_float()) return SettingValue{static_cast<std::int64_t>(std::llround(j.get<double>()))};
      return std::nullopt;
    case SettingKind::Float:
      if (j.is_number()) return SettingValue{j.get<double>()};
      return std::nullopt;
    case SettingKind::Enum:
    case SettingKind::String:
      if (j.is_string()) return SettingValue{j.get<std::string>()};
      return std::nullopt;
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

std::string JoinUriChild(std::string_view base, std::string_view child) {
  std::string out(base);
  while (!out.empty() && out.back() == '/') {
    out.pop_back();
  }
  out.push_back('/');
  out.append(child);
  return NormalizeUri(out);
}

Task<IoResult<void>> WriteWorkspaceSettingsFileAsync(const std::shared_ptr<VfsRegistry>& vfs,
    const std::shared_ptr<VirtualFile>& workspace_root, const std::string& config_dir_name,
    const std::string& payload) {
  if (!workspace_root || config_dir_name.empty()) {
    co_return IoResult<void>::Failure({IoErrorCode::Unsupported, "No workspace folder bound"});
  }
  if (const auto local_root = workspace_root->TryLocalFile()) {
    std::error_code ec;
    const std::filesystem::path dir_path = std::filesystem::path(local_root->Path()) / config_dir_name;
    std::filesystem::create_directories(dir_path, ec);
    if (ec) {
      co_return IoResult<void>::Failure({IoErrorCode::Io, "Failed to create workspace settings directory"});
    }
    const File target((dir_path / "settings.json").string());
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const File tmp((dir_path / (".settings.json.ide-tmp-" + std::to_string(nonce))).string());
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
    if (!co_await tmp.MoveToAsync(target, true)) {
      (void)co_await tmp.DeleteAsync();
      co_return IoResult<void>::Failure({IoErrorCode::Io, "Atomic replace failed for workspace settings"});
    }
    co_return IoResult<void>::Success();
  }

  // Non-local VFS fallback (scoped grants, memory://).
  std::shared_ptr<VirtualFile> cfg_dir;
  if (vfs) {
    auto resolved = co_await vfs->ResolveAsync(JoinUriChild(workspace_root->Uri(), config_dir_name));
    if (resolved.Succeeded() && resolved.Value()) {
      cfg_dir = std::move(resolved).Value();
    }
  }
  if (!cfg_dir) {
    auto created = co_await workspace_root->CreateChildDirectoryAsync(config_dir_name);
    if (!created.Succeeded() || !created.Value()) {
      co_return IoResult<void>::Failure(created.Succeeded() ? IoError{IoErrorCode::Io, "Directory creation failed"}
                                                            : created.Error());
    }
    cfg_dir = std::move(created).Value();
  }
  std::shared_ptr<VirtualFile> target_file;
  if (vfs) {
    auto resolved = co_await vfs->ResolveAsync(JoinUriChild(cfg_dir->Uri(), "settings.json"));
    if (resolved.Succeeded() && resolved.Value()) {
      target_file = std::move(resolved).Value();
    }
  }
  if (!target_file) {
    auto created = co_await cfg_dir->CreateChildFileAsync("settings.json");
    if (!created.Succeeded() || !created.Value()) {
      co_return IoResult<void>::Failure(created.Succeeded() ? IoError{IoErrorCode::Io, "File creation failed"}
                                                            : created.Error());
    }
    target_file = std::move(created).Value();
  }
  co_return co_await target_file->WriteTextAsync(payload);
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
  std::map<std::string, SettingValue, std::less<>> user_overrides;
  std::map<std::string, SettingValue, std::less<>> workspace_overrides;
  nlohmann::json workspace_raw_json = nlohmann::json::object();
  std::map<std::string, std::uint64_t, std::less<>> key_generations;
  std::map<std::string, std::string, std::less<>> pending_persists;
  std::string persist_in_flight_key;
  bool persist_draining = false;

  std::shared_ptr<VfsRegistry> workspace_vfs;
  std::shared_ptr<VirtualFile> workspace_root;
  std::string workspace_config_dir;
  std::string workspace_settings_uri;
  bool workspace_file_existed = false;
  std::uint64_t workspace_epoch = 0;
  bool workspace_persist_dirty = false;
  bool workspace_persist_draining = false;
  std::string last_written_workspace_text;

  std::vector<ListenerEntry> listeners;
  std::uint64_t next_token = 1;
  std::uint64_t next_reg_seq = 1;
  std::shared_ptr<IdeStateStore> store;
  std::shared_ptr<Resources> resources;
  std::optional<TaskScope> task_scope;
  detail::ReactiveCell<std::uint64_t> revision{1};

  SettingValue EffectiveValueLocked(const SettingDescriptor& desc) const {
    if (desc.scope == SettingScope::Resource) {
      if (const auto ws_it = workspace_overrides.find(desc.id); ws_it != workspace_overrides.end()) {
        return ws_it->second;
      }
    }
    if (const auto user_it = user_overrides.find(desc.id); user_it != user_overrides.end()) {
      return user_it->second;
    }
    return desc.default_value;
  }

  SettingValue UserEffectiveValueLocked(const SettingDescriptor& desc) const {
    if (const auto user_it = user_overrides.find(desc.id); user_it != user_overrides.end()) {
      return user_it->second;
    }
    return desc.default_value;
  }

  bool IsModifiedLocked(const SettingDescriptor& desc, std::optional<SettingTarget> target) const {
    if (!target.has_value()) {
      if (desc.scope == SettingScope::Resource && workspace_overrides.contains(desc.id)) {
        return true;
      }
      const auto it = user_overrides.find(desc.id);
      return it != user_overrides.end() && !ValuesEqual(it->second, desc.default_value);
    }
    if (*target == SettingTarget::Workspace) {
      return desc.scope == SettingScope::Resource && workspace_overrides.contains(desc.id);
    }
    const auto it = user_overrides.find(desc.id);
    return it != user_overrides.end() && !ValuesEqual(it->second, desc.default_value);
  }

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

  static void EnqueueUserPersist(const std::shared_ptr<Impl>& self, const std::string& id, const SettingValue& value) {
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

  static void EnqueueWorkspacePersist(const std::shared_ptr<Impl>& self) {
    std::optional<TaskScope> scope;
    bool should_launch = false;
    {
      std::lock_guard lock(self->mutex);
      scope = self->task_scope;
      if (!scope || !self->workspace_root || self->workspace_config_dir.empty()) {
        return;
      }
      if (!self->workspace_file_existed && self->workspace_raw_json.empty()) {
        return;
      }
      self->workspace_persist_dirty = true;
      if (!self->workspace_persist_draining) {
        self->workspace_persist_draining = true;
        should_launch = true;
      }
    }
    if (!should_launch) {
      return;
    }
    std::weak_ptr<Impl> weak_self = self;
    scope->Launch([weak_self]() -> Task<void> {
      for (;;) {
        std::shared_ptr<VfsRegistry> vfs;
        std::shared_ptr<VirtualFile> root;
        std::string dir_name;
        std::string payload;
        std::uint64_t epoch = 0;
        {
          auto locked = weak_self.lock();
          if (!locked) {
            co_return;
          }
          std::lock_guard lock(locked->mutex);
          if (!locked->workspace_persist_dirty || !locked->workspace_root || locked->workspace_config_dir.empty()) {
            locked->workspace_persist_dirty = false;
            locked->workspace_persist_draining = false;
            co_return;
          }
          locked->workspace_persist_dirty = false;
          vfs = locked->workspace_vfs;
          root = locked->workspace_root;
          dir_name = locked->workspace_config_dir;
          epoch = locked->workspace_epoch;
          payload = locked->workspace_raw_json.dump(2) + "\n";
          locked->last_written_workspace_text = payload;
        }
        auto res = co_await WriteWorkspaceSettingsFileAsync(vfs, root, dir_name, payload);
        if (res.Succeeded()) {
          if (auto locked = weak_self.lock()) {
            std::lock_guard lock(locked->mutex);
            if (locked->workspace_epoch == epoch) {
              locked->workspace_file_existed = true;
            }
          }
        }
      }
    });
  }
};

SettingsRegistry::SettingsRegistry(std::shared_ptr<IdeStateStore> store, std::optional<TaskScope> task_scope)
    : impl_(std::make_shared<Impl>()) {
  impl_->store = std::move(store);
  impl_->task_scope = std::move(task_scope);
}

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
    // Hydrate any pre-existing workspace JSON override for newly registered descriptors (for example plugins).
    if (descriptor.scope == SettingScope::Resource && impl_->workspace_raw_json.is_object() &&
        impl_->workspace_raw_json.contains(descriptor.id)) {
      if (auto parsed = ParseSettingJsonValue(descriptor.kind, impl_->workspace_raw_json[descriptor.id])) {
        if (auto norm = NormalizeValue(descriptor, std::move(*parsed))) {
          impl_->workspace_overrides[descriptor.id] = std::move(*norm);
        }
      }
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

std::vector<SettingCategoryInfo> SettingsRegistry::Categories(std::optional<SettingTarget> target) const {
  const auto all = AllDescriptors();
  std::vector<SettingCategoryInfo> cats;
  std::lock_guard lock(impl_->mutex);

  for (const auto& desc : all) {
    if (target == SettingTarget::Workspace && desc.scope == SettingScope::Application) {
      continue;
    }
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
    if (impl_->IsModifiedLocked(desc, target)) {
      ++cat->modified_count;
    }
    if (std::find(cat->subcategories.begin(), cat->subcategories.end(), desc.subcategory) ==
        cat->subcategories.end()) {
      cat->subcategories.push_back(desc.subcategory);
    }
  }
  return cats;
}

std::vector<SettingDescriptor> SettingsRegistry::Search(std::string_view query, bool modified_only,
    std::optional<SettingTarget> target) const {
  const auto all = AllDescriptors();
  const std::string needle = LowerAscii(query);
  std::shared_ptr<Resources> resources;
  std::optional<Locale> configured_locale;
  if (!needle.empty()) {
    {
      std::lock_guard lock(impl_->mutex);
      resources = impl_->resources;
      if (const auto it = impl_->user_overrides.find("appearance.language"); it != impl_->user_overrides.end()) {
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
    if (target == SettingTarget::Workspace && desc.scope == SettingScope::Application) {
      continue;
    }
    if (modified_only && !impl_->IsModifiedLocked(desc, target)) {
      continue;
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

bool SettingsRegistry::HasWorkspaceScope() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->workspace_root != nullptr && !impl_->workspace_config_dir.empty();
}

std::optional<SettingValue> SettingsRegistry::Get(std::string_view id, std::optional<SettingTarget> target) const {
  std::lock_guard lock(impl_->mutex);
  const auto desc_it = impl_->descriptors.find(id);
  if (desc_it == impl_->descriptors.end()) {
    return std::nullopt;
  }
  if (target == SettingTarget::User) {
    return impl_->UserEffectiveValueLocked(desc_it->second);
  }
  return impl_->EffectiveValueLocked(desc_it->second);
}

bool SettingsRegistry::HasOverride(std::string_view id, SettingTarget target) const {
  std::lock_guard lock(impl_->mutex);
  const auto desc_it = impl_->descriptors.find(id);
  if (desc_it == impl_->descriptors.end()) {
    return false;
  }
  if (target == SettingTarget::Workspace) {
    return desc_it->second.scope == SettingScope::Resource && impl_->workspace_overrides.contains(desc_it->first);
  }
  const auto it = impl_->user_overrides.find(desc_it->first);
  return it != impl_->user_overrides.end() && !ValuesEqual(it->second, desc_it->second.default_value);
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

bool SettingsRegistry::Set(std::string_view id, SettingValue value, SettingTarget target) {
  std::string key;
  SettingValue normalized;
  SettingValue effective_after;
  bool scope_changed = false;
  bool effective_changed = false;
  {
    std::lock_guard lock(impl_->mutex);
    const auto desc_it = impl_->descriptors.find(id);
    if (desc_it == impl_->descriptors.end()) {
      return false;
    }
    const SettingDescriptor& desc = desc_it->second;
    if (target == SettingTarget::Workspace) {
      if (!impl_->workspace_root || impl_->workspace_config_dir.empty() || desc.scope == SettingScope::Application) {
        return false;
      }
    }
    auto norm = NormalizeValue(desc, std::move(value));
    if (!norm) {
      return false;
    }
    key = desc_it->first;
    normalized = std::move(*norm);

    const SettingValue effective_before = impl_->EffectiveValueLocked(desc);
    if (target == SettingTarget::Workspace) {
      const auto ws_it = impl_->workspace_overrides.find(key);
      if (ws_it == impl_->workspace_overrides.end() || !ValuesEqual(ws_it->second, normalized)) {
        scope_changed = true;
        impl_->workspace_overrides[key] = normalized;
        if (!impl_->workspace_raw_json.is_object()) {
          impl_->workspace_raw_json = nlohmann::json::object();
        }
        impl_->workspace_raw_json[key] = SettingValueToJson(normalized);
      }
    } else {
      const SettingValue user_before = impl_->UserEffectiveValueLocked(desc);
      if (!ValuesEqual(user_before, normalized)) {
        scope_changed = true;
        ++impl_->key_generations[key];
        if (ValuesEqual(normalized, desc.default_value)) {
          impl_->user_overrides.erase(key);
        } else {
          impl_->user_overrides[key] = normalized;
        }
      }
    }
    effective_after = impl_->EffectiveValueLocked(desc);
    effective_changed = !ValuesEqual(effective_before, effective_after);
  }
  if (scope_changed) {
    if (target == SettingTarget::Workspace) {
      Impl::EnqueueWorkspacePersist(impl_);
    } else {
      Impl::EnqueueUserPersist(impl_, key, normalized);
    }
    impl_->BumpRevision();
    if (effective_changed) {
      impl_->Notify(key, effective_after);
    }
  }
  return true;
}

bool SettingsRegistry::Reset(std::string_view id, SettingTarget target) {
  std::string key;
  SettingValue default_val;
  SettingValue effective_after;
  bool scope_changed = false;
  bool effective_changed = false;
  {
    std::lock_guard lock(impl_->mutex);
    const auto desc_it = impl_->descriptors.find(id);
    if (desc_it == impl_->descriptors.end()) {
      return false;
    }
    const SettingDescriptor& desc = desc_it->second;
    key = desc_it->first;
    default_val = desc.default_value;
    const SettingValue effective_before = impl_->EffectiveValueLocked(desc);

    if (target == SettingTarget::Workspace) {
      if (const auto ws_it = impl_->workspace_overrides.find(key); ws_it != impl_->workspace_overrides.end()) {
        scope_changed = true;
        impl_->workspace_overrides.erase(ws_it);
        if (impl_->workspace_raw_json.is_object()) {
          impl_->workspace_raw_json.erase(key);
        }
      }
    } else {
      if (const auto ov = impl_->user_overrides.find(key); ov != impl_->user_overrides.end()) {
        scope_changed = !ValuesEqual(ov->second, default_val);
        impl_->user_overrides.erase(ov);
        if (scope_changed) {
          ++impl_->key_generations[key];
        }
      }
    }
    effective_after = impl_->EffectiveValueLocked(desc);
    effective_changed = !ValuesEqual(effective_before, effective_after);
  }
  if (scope_changed) {
    if (target == SettingTarget::Workspace) {
      Impl::EnqueueWorkspacePersist(impl_);
    } else {
      Impl::EnqueueUserPersist(impl_, key, default_val);
    }
    impl_->BumpRevision();
    if (effective_changed) {
      impl_->Notify(key, effective_after);
    }
  }
  return scope_changed;
}

std::size_t SettingsRegistry::ResetCategory(std::string_view category, SettingTarget target) {
  std::vector<std::string> targets;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& [id, desc] : impl_->descriptors) {
      if (desc.category == category && impl_->IsModifiedLocked(desc, target)) {
        targets.push_back(id);
      }
    }
  }
  std::size_t count = 0;
  for (const auto& id : targets) {
    if (Reset(id, target)) {
      ++count;
    }
  }
  return count;
}

std::size_t SettingsRegistry::ResetAll(SettingTarget target) {
  std::vector<std::string> targets;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& [id, desc] : impl_->descriptors) {
      if (impl_->IsModifiedLocked(desc, target)) {
        targets.push_back(id);
      }
    }
  }
  std::size_t count = 0;
  for (const auto& id : targets) {
    if (Reset(id, target)) {
      ++count;
    }
  }
  return count;
}

bool SettingsRegistry::IsModified(std::string_view id, std::optional<SettingTarget> target) const {
  std::lock_guard lock(impl_->mutex);
  const auto desc_it = impl_->descriptors.find(id);
  if (desc_it == impl_->descriptors.end()) {
    return false;
  }
  return impl_->IsModifiedLocked(desc_it->second, target);
}

std::size_t SettingsRegistry::ModifiedCount(std::optional<SettingTarget> target) const {
  std::lock_guard lock(impl_->mutex);
  std::size_t count = 0;
  for (const auto& [_, desc] : impl_->descriptors) {
    if (target == SettingTarget::Workspace && desc.scope == SettingScope::Application) {
      continue;
    }
    if (impl_->IsModifiedLocked(desc, target)) {
      ++count;
    }
  }
  return count;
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
    bool notify_effective = false;
    SettingValue effective_val;
    {
      std::lock_guard lock(impl_->mutex);
      const auto cur_it = impl_->key_generations.find(desc.id);
      const std::uint64_t cur_gen = (cur_it != impl_->key_generations.end()) ? cur_it->second : 0U;
      if (cur_gen != start_gen || impl_->pending_persists.contains(pref_key) ||
          impl_->persist_in_flight_key == pref_key) {
        continue;
      }
      const auto desc_it = impl_->descriptors.find(desc.id);
      if (desc_it == impl_->descriptors.end()) {
        continue;
      }
      const SettingValue before = impl_->EffectiveValueLocked(desc_it->second);
      impl_->user_overrides[desc.id] = *norm;
      effective_val = impl_->EffectiveValueLocked(desc_it->second);
      notify_effective = !ValuesEqual(before, effective_val);
    }
    if (notify_effective) {
      applied.emplace_back(desc.id, std::move(effective_val));
    }
  }

  impl_->BumpRevision();
  for (const auto& [id, val] : applied) {
    impl_->Notify(id, val);
  }
}

IdeSubscription SettingsRegistry::Subscribe(std::string id,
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
  return IdeSubscription([weak_impl, token] {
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

namespace detail {

void SettingsInternal::AttachResources(SettingsRegistry& registry, std::shared_ptr<Resources> resources) {
  std::lock_guard lock(registry.impl_->mutex);
  registry.impl_->resources = std::move(resources);
}

Task<void> SettingsInternal::BindWorkspaceFolderAsync(SettingsRegistry& registry, std::shared_ptr<VfsRegistry> vfs,
    std::shared_ptr<VirtualFile> workspace_root, std::string config_dir_name) {
  auto impl = registry.impl_;
  std::uint64_t epoch = 0;
  std::string settings_uri;
  std::map<std::string, SettingValue, std::less<>> before_effective;

  {
    std::lock_guard lock(impl->mutex);
    for (const auto& [id, desc] : impl->descriptors) {
      before_effective[id] = impl->EffectiveValueLocked(desc);
    }
    epoch = ++impl->workspace_epoch;
    impl->workspace_vfs = std::move(vfs);
    impl->workspace_root = std::move(workspace_root);
    impl->workspace_config_dir = std::move(config_dir_name);
    impl->workspace_overrides.clear();
    impl->workspace_raw_json = nlohmann::json::object();
    impl->workspace_file_existed = false;
    impl->workspace_persist_dirty = false;
    impl->last_written_workspace_text.clear();
    if (impl->workspace_root && !impl->workspace_config_dir.empty()) {
      settings_uri = JoinUriChild(JoinUriChild(impl->workspace_root->Uri(), impl->workspace_config_dir), "settings.json");
    }
    impl->workspace_settings_uri = settings_uri;
  }

  std::optional<std::string> raw_text;
  if (!settings_uri.empty()) {
    std::shared_ptr<VfsRegistry> vfs_copy;
    {
      std::lock_guard lock(impl->mutex);
      vfs_copy = impl->workspace_vfs;
    }
    if (vfs_copy) {
      if (auto resolved = co_await vfs_copy->ResolveAsync(settings_uri); resolved.Succeeded() && resolved.Value()) {
        if (auto text = co_await resolved.Value()->ReadTextAsync(); text.Succeeded()) {
          raw_text = std::move(text).Value();
        }
      }
    }
  }

  std::vector<std::pair<std::string, SettingValue>> changed;
  {
    std::lock_guard lock(impl->mutex);
    if (impl->workspace_epoch != epoch) {
      co_return;
    }
    if (raw_text) {
      impl->workspace_file_existed = true;
      impl->last_written_workspace_text = *raw_text;
      const auto parsed = nlohmann::json::parse(*raw_text, nullptr, false);
      if (parsed.is_object()) {
        impl->workspace_raw_json = parsed;
        for (const auto& [k, v] : parsed.items()) {
          const auto dit = impl->descriptors.find(k);
          if (dit == impl->descriptors.end() || dit->second.scope == SettingScope::Application) {
            continue;
          }
          if (auto sv = ParseSettingJsonValue(dit->second.kind, v)) {
            if (auto norm = NormalizeValue(dit->second, std::move(*sv))) {
              impl->workspace_overrides[k] = std::move(*norm);
            }
          }
        }
      }
    }
    for (const auto& [id, desc] : impl->descriptors) {
      const SettingValue after = impl->EffectiveValueLocked(desc);
      const auto bit = before_effective.find(id);
      if (bit == before_effective.end() || !ValuesEqual(bit->second, after)) {
        changed.emplace_back(id, after);
      }
    }
  }

  impl->BumpRevision();
  for (const auto& [id, val] : changed) {
    impl->Notify(id, val);
  }
}

Task<void> SettingsInternal::ReloadWorkspaceSettingsAsync(SettingsRegistry& registry) {
  auto impl = registry.impl_;
  std::uint64_t epoch = 0;
  std::string settings_uri;
  std::shared_ptr<VfsRegistry> vfs_copy;
  std::string last_written;
  {
    std::lock_guard lock(impl->mutex);
    epoch = impl->workspace_epoch;
    settings_uri = impl->workspace_settings_uri;
    vfs_copy = impl->workspace_vfs;
    last_written = impl->last_written_workspace_text;
  }
  if (settings_uri.empty() || !vfs_copy) {
    co_return;
  }

  std::optional<std::string> disk_text;
  if (auto resolved = co_await vfs_copy->ResolveAsync(settings_uri); resolved.Succeeded() && resolved.Value()) {
    if (auto text = co_await resolved.Value()->ReadTextAsync(); text.Succeeded()) {
      disk_text = std::move(text).Value();
    }
  }
  if (disk_text && *disk_text == last_written) {
    co_return;
  }

  std::vector<std::pair<std::string, SettingValue>> changed;
  {
    std::lock_guard lock(impl->mutex);
    if (impl->workspace_epoch != epoch) {
      co_return;
    }
    std::map<std::string, SettingValue, std::less<>> before_effective;
    for (const auto& [id, desc] : impl->descriptors) {
      before_effective[id] = impl->EffectiveValueLocked(desc);
    }

    impl->workspace_overrides.clear();
    impl->workspace_raw_json = nlohmann::json::object();
    if (disk_text) {
      impl->workspace_file_existed = true;
      impl->last_written_workspace_text = *disk_text;
      const auto parsed = nlohmann::json::parse(*disk_text, nullptr, false);
      if (parsed.is_object()) {
        impl->workspace_raw_json = parsed;
        for (const auto& [k, v] : parsed.items()) {
          const auto dit = impl->descriptors.find(k);
          if (dit == impl->descriptors.end() || dit->second.scope == SettingScope::Application) {
            continue;
          }
          if (auto sv = ParseSettingJsonValue(dit->second.kind, v)) {
            if (auto norm = NormalizeValue(dit->second, std::move(*sv))) {
              impl->workspace_overrides[k] = std::move(*norm);
            }
          }
        }
      }
    } else {
      impl->workspace_file_existed = false;
      impl->last_written_workspace_text.clear();
    }

    for (const auto& [id, desc] : impl->descriptors) {
      const SettingValue after = impl->EffectiveValueLocked(desc);
      const auto bit = before_effective.find(id);
      if (bit == before_effective.end() || !ValuesEqual(bit->second, after)) {
        changed.emplace_back(id, after);
      }
    }
  }

  impl->BumpRevision();
  for (const auto& [id, val] : changed) {
    impl->Notify(id, val);
  }
}

std::string SettingsInternal::WorkspaceSettingsUri(const SettingsRegistry& registry) {
  std::lock_guard lock(registry.impl_->mutex);
  return registry.impl_->workspace_settings_uri;
}

} // namespace detail

} // namespace huxerui::ide
