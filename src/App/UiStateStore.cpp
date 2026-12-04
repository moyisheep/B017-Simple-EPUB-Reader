// C3：UI 状态库实现（State.db，WAL；与 settings.toml 同目录）。
#include "UiStateStore.h"

#include "../Platform/Platform.h"

#include <sqlite3.h>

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
    if (db_) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
    path_.clear();
}

void UiStateStore::ensure_open_locked() {
    const std::string want = plat::config_dir() + "State.db";
    if (db_ && path_ == want) return;
    close_locked();
    std::error_code ec;
    std::filesystem::create_directories(
        plat::fs_path_from_utf8(plat::config_dir()), ec);
    if (sqlite3_open(want.c_str(), &db_) != SQLITE_OK) {
        if (db_) sqlite3_close(db_);
        db_ = nullptr;
        return;
    }
    sqlite3_busy_timeout(db_, 2000);
    sqlite3_exec(db_, "PRAGMA journal_mode=WAL;", nullptr, nullptr, nullptr);
    sqlite3_exec(db_,
                 "CREATE TABLE IF NOT EXISTS ui_state("
                 "  key        TEXT PRIMARY KEY,"
                 "  value      TEXT NOT NULL DEFAULT '',"
                 "  updated_us INTEGER NOT NULL DEFAULT 0);",
                 nullptr, nullptr, nullptr);
    path_ = want;
}

bool UiStateStore::put(const std::string& key, const std::string& value) {
    std::lock_guard<std::mutex> lk(mu_);
    ensure_open_locked();
    if (!db_) return false;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "INSERT INTO ui_state(key,value,updated_us) VALUES(?,?,?) "
            "ON CONFLICT(key) DO UPDATE SET value=excluded.value,"
            "updated_us=excluded.updated_us;",
            -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, key.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, value.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 3, now_us());
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool UiStateStore::get(const std::string& key, std::string& out) {
    std::lock_guard<std::mutex> lk(mu_);
    ensure_open_locked();
    if (!db_) return false;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "SELECT value FROM ui_state WHERE key=?;",
                           -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, key.c_str(), -1, SQLITE_TRANSIENT);
    bool found = false;
    if (sqlite3_step(st) == SQLITE_ROW) {
        const unsigned char* v = sqlite3_column_text(st, 0);
        out.assign(v ? reinterpret_cast<const char*>(v) : "");
        found = true;
    }
    sqlite3_finalize(st);
    return found;
}

bool UiStateStore::erase(const std::string& key) {
    std::lock_guard<std::mutex> lk(mu_);
    ensure_open_locked();
    if (!db_) return false;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_, "DELETE FROM ui_state WHERE key=?;",
                           -1, &st, nullptr) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, key.c_str(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

void UiStateStore::for_each_prefix(
    const std::string& prefix,
    const std::function<void(const std::string&, const std::string&)>& fn) {
    std::vector<std::pair<std::string, std::string>> rows;
    {
        std::lock_guard<std::mutex> lk(mu_);
        ensure_open_locked();
        if (!db_) return;
        sqlite3_stmt* st = nullptr;
        if (sqlite3_prepare_v2(db_,
                "SELECT key,value FROM ui_state WHERE substr(key,1,?)=?;",
                -1, &st, nullptr) != SQLITE_OK)
            return;
        sqlite3_bind_int(st, 1, static_cast<int>(prefix.size()));
        sqlite3_bind_text(st, 2, prefix.c_str(), -1, SQLITE_TRANSIENT);
        while (sqlite3_step(st) == SQLITE_ROW) {
            const unsigned char* k = sqlite3_column_text(st, 0);
            const unsigned char* v = sqlite3_column_text(st, 1);
            rows.emplace_back(k ? reinterpret_cast<const char*>(k) : "",
                              v ? reinterpret_cast<const char*>(v) : "");
        }
        sqlite3_finalize(st);
    }
    for (const auto& [k, v] : rows) fn(k, v);
}

int UiStateStore::prune_prefix(const std::string& prefix, int keep) {
    if (keep <= 0) return 0;
    std::lock_guard<std::mutex> lk(mu_);
    ensure_open_locked();
    if (!db_) return 0;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db_,
            "DELETE FROM ui_state WHERE substr(key,1,?)=? AND key NOT IN ("
            "  SELECT key FROM ui_state WHERE substr(key,1,?)=?"
            "  ORDER BY updated_us DESC LIMIT ?);",
            -1, &st, nullptr) != SQLITE_OK)
        return 0;
    const int plen = static_cast<int>(prefix.size());
    sqlite3_bind_int(st, 1, plen);
    sqlite3_bind_text(st, 2, prefix.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 3, plen);
    sqlite3_bind_text(st, 4, prefix.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 5, keep);
    const int removed = sqlite3_step(st) == SQLITE_DONE ? sqlite3_changes(db_) : 0;
    sqlite3_finalize(st);
    return removed;
}

} // namespace ui_portable
