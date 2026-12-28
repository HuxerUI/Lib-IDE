#include <huxerui/ide/storage.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <map>
#include <mutex>
#include <utility>

namespace huxerui::ide {
namespace {

using json = nlohmann::json;

json SerializeRecent(const RecentEntry& r) {
  json obj{
      {"uri", r.uri},
      {"display_name", r.display_name},
      {"is_directory", r.is_directory},
      {"last_opened_epoch_ms", r.last_opened_epoch_ms},
  };
  if (r.remember_key) {
    obj["remember_key"] = *r.remember_key;
  }
  return obj;
}

RecentEntry DeserializeRecent(const json& obj) {
  RecentEntry r;
  r.uri = obj.value("uri", std::string{});
  r.display_name = obj.value("display_name", std::string{});
  r.is_directory = obj.value("is_directory", false);
  r.last_opened_epoch_ms = obj.value("last_opened_epoch_ms", static_cast<std::int64_t>(0));
  if (obj.contains("remember_key") && obj["remember_key"].is_string()) {
    r.remember_key = obj["remember_key"].get<std::string>();
  }
  return r;
}

json SerializeEditorLayoutNode(const EditorLayoutNode& node) {
  const char* kind_str = "group";
  if (node.kind == EditorLayoutNodeKind::HorizontalSplit) {
    kind_str = "horizontal_split";
  } else if (node.kind == EditorLayoutNodeKind::VerticalSplit) {
    kind_str = "vertical_split";
  }
  json obj{
      {"kind", kind_str},
      {"weight", node.weight},
      {"is_active_group", node.is_active_group},
  };
  if (node.kind != EditorLayoutNodeKind::Group) {
    json children = json::array();
    for (const auto& ch : node.children) {
      children.push_back(SerializeEditorLayoutNode(ch));
    }
    obj["children"] = std::move(children);
  } else {
    obj["tab_uris"] = node.tab_uris;
    obj["active_uri"] = node.active_uri;
  }
  return obj;
}

EditorLayoutNode DeserializeEditorLayoutNode(const json& obj) {
  EditorLayoutNode node;
  if (!obj.is_object()) {
    return node;
  }
  if (obj.contains("kind") && obj["kind"].is_string()) {
    const std::string k = obj["kind"].get<std::string>();
    if (k == "horizontal_split") {
      node.kind = EditorLayoutNodeKind::HorizontalSplit;
    } else if (k == "vertical_split") {
      node.kind = EditorLayoutNodeKind::VerticalSplit;
    } else {
      node.kind = EditorLayoutNodeKind::Group;
    }
  } else if (obj.value("is_split", false)) {
    node.kind =
        obj.value("vertical", false) ? EditorLayoutNodeKind::VerticalSplit : EditorLayoutNodeKind::HorizontalSplit;
  }
  node.weight = obj.value("weight", 1.0F);
  if (node.weight <= 0.0F) {
    node.weight = 1.0F;
  }
  node.is_active_group = obj.value("is_active_group", false);
  if (node.kind != EditorLayoutNodeKind::Group) {
    if (obj.contains("children") && obj["children"].is_array()) {
      for (const auto& ch : obj["children"]) {
        node.children.push_back(DeserializeEditorLayoutNode(ch));
      }
    }
  } else {
    node.active_uri = obj.value("active_uri", std::string{});
    if (obj.contains("tab_uris") && obj["tab_uris"].is_array()) {
      for (const auto& u : obj["tab_uris"]) {
        if (u.is_string() && !u.get<std::string>().empty()) {
          node.tab_uris.push_back(u.get<std::string>());
        }
      }
    }
  }
  return node;
}

json SerializeSession(const WorkspaceSessionRecord& s) {
  json tabs = json::array();
  for (const auto& t : s.open_tabs) {
    tabs.push_back({
        {"uri", t.uri},
        {"cursor_line", t.cursor_line},
        {"cursor_column", t.cursor_column},
        {"scroll_y", t.scroll_y},
        {"pinned", t.pinned},
    });
  }
  json obj{
      {"workspace_uri", s.workspace_uri},
      {"active_tab_uri", s.active_tab_uri},
      {"open_tabs", std::move(tabs)},
      {"layout",
       {
           {"left_visible", s.layout.left_visible},
           {"right_visible", s.layout.right_visible},
           {"bottom_visible", s.layout.bottom_visible},
           {"active_left_panel", s.layout.active_left_panel},
           {"active_right_panel", s.layout.active_right_panel},
           {"active_bottom_panel", s.layout.active_bottom_panel},
           {"left_width_dp", s.layout.left_width_dp},
           {"right_width_dp", s.layout.right_width_dp},
           {"bottom_height_dp", s.layout.bottom_height_dp},
       }},
  };
  if (s.workspace_remember_key) {
    obj["workspace_remember_key"] = *s.workspace_remember_key;
  }
  if (s.editor_layout) {
    obj["editor_layout"] = SerializeEditorLayoutNode(*s.editor_layout);
  }
  return obj;
}

WorkspaceSessionRecord DeserializeSession(const json& obj) {
  WorkspaceSessionRecord s;
  s.workspace_uri = obj.value("workspace_uri", std::string{});
  s.active_tab_uri = obj.value("active_tab_uri", std::string{});
  if (obj.contains("workspace_remember_key") && obj["workspace_remember_key"].is_string()) {
    s.workspace_remember_key = obj["workspace_remember_key"].get<std::string>();
  }
  if (obj.contains("open_tabs") && obj["open_tabs"].is_array()) {
    for (const auto& item : obj["open_tabs"]) {
      TabSessionEntry t;
      t.uri = item.value("uri", std::string{});
      t.cursor_line = item.value("cursor_line", static_cast<std::uint32_t>(0));
      t.cursor_column = item.value("cursor_column", static_cast<std::uint32_t>(0));
      t.scroll_y = item.value("scroll_y", 0.0F);
      t.pinned = item.value("pinned", false);
      if (!t.uri.empty()) {
        s.open_tabs.push_back(std::move(t));
      }
    }
  }
  if (obj.contains("layout") && obj["layout"].is_object()) {
    const auto& l = obj["layout"];
    s.layout.left_visible = l.value("left_visible", false);
    s.layout.right_visible = l.value("right_visible", false);
    s.layout.bottom_visible = l.value("bottom_visible", false);
    s.layout.active_left_panel = l.value("active_left_panel", std::string{});
    s.layout.active_right_panel = l.value("active_right_panel", std::string{});
    s.layout.active_bottom_panel = l.value("active_bottom_panel", std::string{});
    s.layout.left_width_dp = l.value("left_width_dp", 260.0F);
    s.layout.right_width_dp = l.value("right_width_dp", 300.0F);
    s.layout.bottom_height_dp = l.value("bottom_height_dp", 220.0F);
  }
  if (obj.contains("editor_layout") && obj["editor_layout"].is_object()) {
    s.editor_layout = DeserializeEditorLayoutNode(obj["editor_layout"]);
  }
  return s;
}

class FileStateStore final : public IdeStateStore {
public:
  explicit FileStateStore(File file) : file_(std::move(file)) {}

  Task<IoResult<void>> InitializeAsync() override {
    if (const auto parent = file_.Parent()) {
      (void)co_await parent->CreateDirectoriesAsync();
    }
    auto read = co_await file_.ReadStringAsync();
    if (read.Succeeded() && !read->empty()) {
      try {
        const json root = json::parse(read.Value());
        std::lock_guard lock(mutex_);
        recents_.clear();
        if (root.contains("recents") && root["recents"].is_array()) {
          for (const auto& item : root["recents"]) {
            recents_.push_back(DeserializeRecent(item));
          }
        }
        sessions_.clear();
        if (root.contains("sessions") && root["sessions"].is_object()) {
          for (const auto& [k, v] : root["sessions"].items()) {
            sessions_[k] = DeserializeSession(v);
          }
        }
        preferences_.clear();
        if (root.contains("preferences") && root["preferences"].is_object()) {
          for (const auto& [k, v] : root["preferences"].items()) {
            if (v.is_string()) {
              preferences_[k] = v.get<std::string>();
            }
          }
        }
      } catch (...) {
        // Corrupt state file starts fresh without crashing startup.
      }
    }
    initialized_ = true;
    co_return IoResult<void>::Success();
  }

  Task<IoResult<std::vector<RecentEntry>>> LoadRecentsAsync(std::uint32_t limit) override {
    if (!initialized_) {
      (void)co_await InitializeAsync();
    }
    std::lock_guard lock(mutex_);
    std::vector<RecentEntry> result = recents_;
    std::sort(result.begin(), result.end(), [](const RecentEntry& a, const RecentEntry& b) {
      return a.last_opened_epoch_ms > b.last_opened_epoch_ms;
    });
    if (result.size() > limit) {
      result.resize(limit);
    }
    co_return IoResult<std::vector<RecentEntry>>::Success(std::move(result));
  }

  Task<IoResult<void>> RecordRecentAsync(RecentEntry entry) override {
    if (!initialized_) {
      (void)co_await InitializeAsync();
    }
    {
      std::lock_guard lock(mutex_);
      std::erase_if(recents_, [&](const RecentEntry& existing) { return existing.uri == entry.uri; });
      recents_.push_back(std::move(entry));
      std::sort(recents_.begin(), recents_.end(), [](const RecentEntry& a, const RecentEntry& b) {
        return a.last_opened_epoch_ms > b.last_opened_epoch_ms;
      });
      if (recents_.size() > 50) {
        recents_.resize(50);
      }
    }
    co_return co_await FlushAsync();
  }

  Task<IoResult<std::optional<WorkspaceSessionRecord>>> LoadSessionAsync(std::string workspace_uri) override {
    if (!initialized_) {
      (void)co_await InitializeAsync();
    }
    std::lock_guard lock(mutex_);
    const auto it = sessions_.find(workspace_uri);
    if (it == sessions_.end()) {
      co_return IoResult<std::optional<WorkspaceSessionRecord>>::Success(std::nullopt);
    }
    co_return IoResult<std::optional<WorkspaceSessionRecord>>::Success(it->second);
  }

  Task<IoResult<void>> SaveSessionAsync(WorkspaceSessionRecord session) override {
    if (!initialized_) {
      (void)co_await InitializeAsync();
    }
    {
      std::lock_guard lock(mutex_);
      const std::string key = session.workspace_uri;
      sessions_[key] = std::move(session);
    }
    co_return co_await FlushAsync();
  }

  Task<IoResult<std::optional<std::string>>> GetPreferenceAsync(std::string key) override {
    if (!initialized_) {
      (void)co_await InitializeAsync();
    }
    std::lock_guard lock(mutex_);
    const auto it = preferences_.find(key);
    if (it == preferences_.end()) {
      co_return IoResult<std::optional<std::string>>::Success(std::nullopt);
    }
    co_return IoResult<std::optional<std::string>>::Success(it->second);
  }

  Task<IoResult<void>> SetPreferenceAsync(std::string key, std::string value) override {
    if (!initialized_) {
      (void)co_await InitializeAsync();
    }
    {
      std::lock_guard lock(mutex_);
      preferences_[std::move(key)] = std::move(value);
    }
    co_return co_await FlushAsync();
  }

private:
  Task<IoResult<void>> FlushAsync() {
    std::string serialized;
    {
      std::lock_guard lock(mutex_);
      json root{
          {"schema_version", 1},
          {"recents", json::array()},
          {"sessions", json::object()},
          {"preferences", json::object()},
      };
      for (const auto& r : recents_) {
        root["recents"].push_back(SerializeRecent(r));
      }
      for (const auto& [k, v] : sessions_) {
        root["sessions"][k] = SerializeSession(v);
      }
      for (const auto& [k, v] : preferences_) {
        root["preferences"][k] = v;
      }
      serialized = root.dump(2);
    }
    if (const auto parent = file_.Parent()) {
      (void)co_await parent->CreateDirectoriesAsync();
    }
    if (!co_await file_.WriteStringAsync(std::move(serialized))) {
      co_return IoResult<void>::Failure({IoErrorCode::Io, "Failed to persist IDE state file"});
    }
    co_return IoResult<void>::Success();
  }

  File file_;
  bool initialized_ = false;
  mutable std::mutex mutex_;
  std::vector<RecentEntry> recents_;
  std::map<std::string, WorkspaceSessionRecord, std::less<>> sessions_;
  std::map<std::string, std::string, std::less<>> preferences_;
};

} // namespace

std::shared_ptr<IdeStateStore> CreateFileStateStore(File json_file) {
  return std::make_shared<FileStateStore>(std::move(json_file));
}

#if !defined(HUXERUI_IDE_HAS_SQLITE)
bool IsSqliteStateStoreAvailable() noexcept {
  return false;
}

std::shared_ptr<IdeStateStore> CreateSqliteStateStore(File db_file) {
  return CreateFileStateStore(std::move(db_file));
}

std::shared_ptr<IdeStateStore> CreateDefaultStateStore(File data_directory) {
  return CreateFileStateStore(data_directory.Child("ide_state.json"));
}
#endif

} // namespace huxerui::ide
