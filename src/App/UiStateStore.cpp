// C3：UI 状态库实现（State.db，WAL；与 settings.toml 同目录）。
#include "UiStateStore.h"

#include "../Platform/Platform.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <utility>
#include <vector>

namespace ui_portable {

namespace {

int64_t now_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

} // namespace

UiStateStore& UiStateStore::get() {
    static UiStateStore s;
    return s;
}

void UiStateStore::close_locked() {
    db_.close();
    path_.clear();
}

void UiStateStore::ensure_open_locked() {
    const std::string want = plat::config_dir() + "State.db";
    if (db_ && path_ == want) return;
    close_locked();
    std::error_code ec;
    std::filesystem::create_directories(
        plat::fs_path_from_utf8(plat::config_dir()), ec);
    if (!db_.open(want)) return;
    db_.exec("PRAGMA journal_mode=WAL;");
    if (!db_.exec(
            "CREATE TABLE IF NOT EXISTS ui_state("
            "  key        TEXT PRIMARY KEY,"
            "  value      TEXT NOT NULL DEFAULT '',"
            "  updated_us INTEGER NOT NULL DEFAULT 0);")) {
        db_.close();
        return;
    }
    path_ = want;
}

bool UiStateStore::put(const std::string& key, const std::string& value) {
    std::lock_guard<std::mutex> lk(mu_);
    ensure_open_locked();
    if (!db_) return false;
    srutil::SqliteStmt st;
    if (!st.prepare(db_.get(),
            "INSERT INTO ui_state(key,value,updated_us) VALUES(?,?,?) "
            "ON CONFLICT(key) DO UPDATE SET value=excluded.value,"
            "updated_us=excluded.updated_us;"))
        return false;
    st.bind_text(1, key);
    st.bind_text(2, value);
    st.bind_int64(3, now_us());
    return st.step() == SQLITE_DONE;
}

bool UiStateStore::get(const std::string& key, std::string& out) {
    std::lock_guard<std::mutex> lk(mu_);
    ensure_open_locked();
    if (!db_) return false;
    srutil::SqliteStmt st;
    if (!st.prepare(db_.get(), "SELECT value FROM ui_state WHERE key=?;"))
        return false;
    st.bind_text(1, key);
    if (st.step() != SQLITE_ROW) return false;
    out = st.col_text(0);
    return true;
}

bool UiStateStore::erase(const std::string& key) {
    std::lock_guard<std::mutex> lk(mu_);
    ensure_open_locked();
    if (!db_) return false;
    srutil::SqliteStmt st;
    if (!st.prepare(db_.get(), "DELETE FROM ui_state WHERE key=?;"))
        return false;
    st.bind_text(1, key);
    return st.step() == SQLITE_DONE;
}

void UiStateStore::for_each_prefix(
    const std::string& prefix,
    const std::function<void(const std::string&, const std::string&)>& fn) {
    std::vector<std::pair<std::string, std::string>> rows;
    {
        std::lock_guard<std::mutex> lk(mu_);
        ensure_open_locked();
        if (!db_) return;
        srutil::SqliteStmt st;
        if (!st.prepare(db_.get(),
                "SELECT key,value FROM ui_state WHERE substr(key,1,?)=?;"))
            return;
        st.bind_int(1, static_cast<int>(prefix.size()));
        st.bind_text(2, prefix);
        while (st.step() == SQLITE_ROW)
            rows.emplace_back(st.col_text(0), st.col_text(1));
    }
    for (const auto& [k, v] : rows) fn(k, v);
}

int UiStateStore::prune_prefix(const std::string& prefix, int keep) {
    if (keep <= 0) return 0;
    std::lock_guard<std::mutex> lk(mu_);
    ensure_open_locked();
    if (!db_) return 0;
    srutil::SqliteStmt st;
    if (!st.prepare(db_.get(),
            "DELETE FROM ui_state WHERE substr(key,1,?)=? AND key NOT IN ("
            "  SELECT key FROM ui_state WHERE substr(key,1,?)=?"
            "  ORDER BY updated_us DESC LIMIT ?);"))
        return 0;
    const int plen = static_cast<int>(prefix.size());
    st.bind_int(1, plen);
    st.bind_text(2, prefix);
    st.bind_int(3, plen);
    st.bind_text(4, prefix);
    st.bind_int(5, keep);
    return st.step() == SQLITE_DONE ? db_.changes() : 0;
}

} // namespace ui_portable
