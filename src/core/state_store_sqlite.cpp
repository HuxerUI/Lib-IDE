#include <huxerui/ide/storage.h>

#if defined(HUXERUI_IDE_HAS_SQLITE)

#include <huxerui/sqlite.h>
#include <nlohmann/json.hpp>

#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace huxerui::ide {
namespace {

using json = nlohmann::json;

IoError ToIoError(const sqlite::Error& err) {
  return IoError{IoErrorCode::Io, "SQLite error: " + err.Message()};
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

json SerializeSessionPayload(const WorkspaceSessionRecord& s) {
  json tabs = json::array();
  for (const auto& t : s.open_tabs) {
    tabs.push_back(json{
        {"uri", t.uri},
        {"cursor_line", t.cursor_line},
        {"cursor_column", t.cursor_column},
        {"scroll_y", t.scroll_y},
        {"pinned", t.pinned},
    });
  }
  json obj = {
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

WorkspaceSessionRecord DeserializeSessionPayload(std::string workspace_uri, const std::string& payload_str) {
  WorkspaceSessionRecord s;
  s.workspace_uri = std::move(workspace_uri);
  try {
    const json obj = json::parse(payload_str);
    if (obj.contains("workspace_remember_key") && obj["workspace_remember_key"].is_string()) {
      s.workspace_remember_key = obj["workspace_remember_key"].get<std::string>();
    }
    s.active_tab_uri = obj.value("active_tab_uri", std::string{});
    if (obj.contains("open_tabs") && obj["open_tabs"].is_array()) {
      for (const auto& item : obj["open_tabs"]) {
        if (!item.is_object()) {
          continue;
        }
        TabSessionEntry tab;
        tab.uri = item.value("uri", std::string{});
        tab.cursor_line = item.value("cursor_line", 0U);
        tab.cursor_column = item.value("cursor_column", 0U);
        tab.scroll_y = item.value("scroll_y", 0.0F);
        tab.pinned = item.value("pinned", false);
        if (!tab.uri.empty()) {
          s.open_tabs.push_back(std::move(tab));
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
  } catch (...) {
    // Malformed payload degrades safely to default session state.
  }
  return s;
}

class SqliteStateStore final : public IdeStateStore {
public:
  explicit SqliteStateStore(File db_file) : db_file_(std::move(db_file)) {}

  Task<IoResult<void>> InitializeAsync() override {
    if (db_.has_value()) {
      co_return IoResult<void>::Success();
    }
    sqlite::OpenOptions opts;
    opts.create_parent_directories = true;
    auto opened = co_await sqlite::Database::OpenAsync(db_file_, opts);
    if (!opened) {
      co_return IoResult<void>::Failure(ToIoError(opened.Error()));
    }
    sqlite::Database db = std::move(*opened);

    auto r1 = co_await db.ExecuteAsync(
        "CREATE TABLE IF NOT EXISTS ide_recents ("
        "  uri TEXT PRIMARY KEY,"
        "  display_name TEXT NOT NULL,"
        "  is_directory INTEGER NOT NULL,"
        "  remember_key TEXT,"
        "  last_opened_epoch_ms INTEGER NOT NULL"
        ")"
    );
    if (!r1) {
      co_return IoResult<void>::Failure(ToIoError(r1.Error()));
    }

    auto r2 = co_await db.ExecuteAsync(
        "CREATE TABLE IF NOT EXISTS ide_sessions ("
        "  workspace_uri TEXT PRIMARY KEY,"
        "  payload_json TEXT NOT NULL,"
        "  updated_epoch_ms INTEGER NOT NULL"
        ")"
    );
    if (!r2) {
      co_return IoResult<void>::Failure(ToIoError(r2.Error()));
    }

    auto r3 = co_await db.ExecuteAsync(
        "CREATE TABLE IF NOT EXISTS ide_preferences ("
        "  pref_key TEXT PRIMARY KEY,"
        "  pref_value TEXT NOT NULL"
        ")"
    );
    if (!r3) {
      co_return IoResult<void>::Failure(ToIoError(r3.Error()));
    }

    auto r4 = co_await db.ExecuteAsync(
        "CREATE INDEX IF NOT EXISTS idx_ide_recents_time ON ide_recents(last_opened_epoch_ms DESC)");
    if (!r4) {
      co_return IoResult<void>::Failure(ToIoError(r4.Error()));
    }

    db_ = std::move(db);
    co_return IoResult<void>::Success();
  }

  Task<IoResult<std::vector<RecentEntry>>> LoadRecentsAsync(std::uint32_t limit) override {
    if (!db_) {
      auto init = co_await InitializeAsync();
      if (!init.Succeeded()) {
        co_return IoResult<std::vector<RecentEntry>>::Failure(init.Error());
      }
    }
    auto rows = co_await db_->QueryAsync<RecentEntry>(
        "SELECT uri, display_name, is_directory, remember_key, last_opened_epoch_ms "
        "FROM ide_recents ORDER BY last_opened_epoch_ms DESC LIMIT ?",
        [](const sqlite::RowView& row) -> sqlite::Result<RecentEntry> {
          auto uri = row.Get<std::string>(0);
          if (!uri) {
            return uri.Error();
          }
          auto name = row.Get<std::string>(1);
          if (!name) {
            return name.Error();
          }
          auto is_dir = row.Get<std::int64_t>(2);
          if (!is_dir) {
            return is_dir.Error();
          }
          auto rem = row.Get<std::optional<std::string>>(3);
          if (!rem) {
            return rem.Error();
          }
          auto ts = row.Get<std::int64_t>(4);
          if (!ts) {
            return ts.Error();
          }
          return RecentEntry{
              .uri = std::move(*uri),
              .display_name = std::move(*name),
              .is_directory = (*is_dir != 0),
              .remember_key = std::move(*rem),
              .last_opened_epoch_ms = *ts,
          };
        },
        static_cast<std::int64_t>(limit)
    );
    if (!rows) {
      co_return IoResult<std::vector<RecentEntry>>::Failure(ToIoError(rows.Error()));
    }
    co_return IoResult<std::vector<RecentEntry>>::Success(std::move(*rows));
  }

  Task<IoResult<void>> RecordRecentAsync(RecentEntry entry) override {
    if (!db_) {
      auto init = co_await InitializeAsync();
      if (!init.Succeeded()) {
        co_return init;
      }
    }
    auto res = co_await db_->ExecuteAsync(
        "INSERT INTO ide_recents(uri, display_name, is_directory, remember_key, last_opened_epoch_ms) "
        "VALUES(?, ?, ?, ?, ?) "
        "ON CONFLICT(uri) DO UPDATE SET "
        "  display_name = excluded.display_name, "
        "  is_directory = excluded.is_directory, "
        "  remember_key = excluded.remember_key, "
        "  last_opened_epoch_ms = excluded.last_opened_epoch_ms",
        entry.uri,
        entry.display_name,
        static_cast<std::int64_t>(entry.is_directory ? 1 : 0),
        entry.remember_key,
        entry.last_opened_epoch_ms
    );
    if (!res) {
      co_return IoResult<void>::Failure(ToIoError(res.Error()));
    }
    co_return IoResult<void>::Success();
  }

  Task<IoResult<std::optional<WorkspaceSessionRecord>>> LoadSessionAsync(std::string workspace_uri) override {
    if (!db_) {
      auto init = co_await InitializeAsync();
      if (!init.Succeeded()) {
        co_return IoResult<std::optional<WorkspaceSessionRecord>>::Failure(init.Error());
      }
    }
    auto rows = co_await db_->QueryAsync<std::string>(
        "SELECT payload_json FROM ide_sessions WHERE workspace_uri = ?",
        [](const sqlite::RowView& row) -> sqlite::Result<std::string> {
          return row.Get<std::string>(0);
        },
        workspace_uri
    );
    if (!rows) {
      co_return IoResult<std::optional<WorkspaceSessionRecord>>::Failure(ToIoError(rows.Error()));
    }
    if (rows->empty()) {
      co_return IoResult<std::optional<WorkspaceSessionRecord>>::Success(std::nullopt);
    }
    co_return IoResult<std::optional<WorkspaceSessionRecord>>::Success(
        DeserializeSessionPayload(std::move(workspace_uri), rows->front()));
  }

  Task<IoResult<void>> SaveSessionAsync(WorkspaceSessionRecord session) override {
    if (!db_) {
      auto init = co_await InitializeAsync();
      if (!init.Succeeded()) {
        co_return init;
      }
    }
    const std::string payload = SerializeSessionPayload(session).dump();
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch())
                            .count();
    auto res = co_await db_->ExecuteAsync(
        "INSERT INTO ide_sessions(workspace_uri, payload_json, updated_epoch_ms) VALUES(?, ?, ?) "
        "ON CONFLICT(workspace_uri) DO UPDATE SET "
        "  payload_json = excluded.payload_json, "
        "  updated_epoch_ms = excluded.updated_epoch_ms",
        session.workspace_uri,
        payload,
        static_cast<std::int64_t>(now_ms)
    );
    if (!res) {
      co_return IoResult<void>::Failure(ToIoError(res.Error()));
    }
    co_return IoResult<void>::Success();
  }

  Task<IoResult<std::optional<std::string>>> GetPreferenceAsync(std::string key) override {
    if (!db_) {
      auto init = co_await InitializeAsync();
      if (!init.Succeeded()) {
        co_return IoResult<std::optional<std::string>>::Failure(init.Error());
      }
    }
    auto rows = co_await db_->QueryAsync<std::string>(
        "SELECT pref_value FROM ide_preferences WHERE pref_key = ?",
        [](const sqlite::RowView& row) -> sqlite::Result<std::string> {
          return row.Get<std::string>(0);
        },
        key
    );
    if (!rows) {
      co_return IoResult<std::optional<std::string>>::Failure(ToIoError(rows.Error()));
    }
    if (rows->empty()) {
      co_return IoResult<std::optional<std::string>>::Success(std::nullopt);
    }
    co_return IoResult<std::optional<std::string>>::Success(std::move(rows->front()));
  }

  Task<IoResult<void>> SetPreferenceAsync(std::string key, std::string value) override {
    if (!db_) {
      auto init = co_await InitializeAsync();
      if (!init.Succeeded()) {
        co_return init;
      }
    }
    auto res = co_await db_->ExecuteAsync(
        "INSERT INTO ide_preferences(pref_key, pref_value) VALUES(?, ?) "
        "ON CONFLICT(pref_key) DO UPDATE SET pref_value = excluded.pref_value",
        key,
        value
    );
    if (!res) {
      co_return IoResult<void>::Failure(ToIoError(res.Error()));
    }
    co_return IoResult<void>::Success();
  }

private:
  File db_file_;
  std::optional<sqlite::Database> db_;
};

} // namespace

bool IsSqliteStateStoreAvailable() noexcept {
  return true;
}

std::shared_ptr<IdeStateStore> CreateSqliteStateStore(File db_file) {
  return std::make_shared<SqliteStateStore>(std::move(db_file));
}

std::shared_ptr<IdeStateStore> CreateDefaultStateStore(File data_directory) {
  return CreateSqliteStateStore(data_directory.Child("ide_state.db"));
}

} // namespace huxerui::ide

#endif // HUXERUI_IDE_HAS_SQLITE
