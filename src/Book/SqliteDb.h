// SqliteDb.h — SQLite 句柄/语句 RAII 封装（纯标准库 + sqlite3，无平台头）。
// 统一关闭/预编译生命周期，避免裸 sqlite3_stmt 泄漏与重复样板。
#pragma once

#include <sqlite3.h>

#include <cstddef>
#include <string>

namespace srutil {

class SqliteDb {
public:
    SqliteDb() = default;
    ~SqliteDb() { close(); }
    SqliteDb(const SqliteDb&) = delete;
    SqliteDb& operator=(const SqliteDb&) = delete;

    bool open(const std::string& path, int busy_ms = 2000) {
        close();
        if (sqlite3_open(path.c_str(), &db_) != SQLITE_OK) {
            close();
            return false;
        }
        if (busy_ms > 0) sqlite3_busy_timeout(db_, busy_ms);
        return true;
    }

    bool open_readonly(const std::string& path, int busy_ms = 2000) {
        close();
        if (sqlite3_open_v2(path.c_str(), &db_, SQLITE_OPEN_READONLY, nullptr) !=
            SQLITE_OK) {
            close();
            return false;
        }
        if (busy_ms > 0) sqlite3_busy_timeout(db_, busy_ms);
        return true;
    }

    void close() {
        if (db_) {
            sqlite3_close(db_);
            db_ = nullptr;
        }
    }

    bool exec(const char* sql) {
        return db_ && sqlite3_exec(db_, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
    }
    // 整库备份到 path（经 SQLite backup API；WAL 应先 checkpoint 折叠）。
    bool backup_to(const std::string& path) const {
        if (!db_) return false;
        sqlite3* dst = nullptr;
        if (sqlite3_open(path.c_str(), &dst) != SQLITE_OK) {
            if (dst) sqlite3_close(dst);
            return false;
        }
        bool ok = false;
        sqlite3_backup* bk = sqlite3_backup_init(dst, "main", db_, "main");
        if (bk) {
            ok = sqlite3_backup_step(bk, -1) == SQLITE_DONE;
            sqlite3_backup_finish(bk);
        }
        sqlite3_close(dst);
        return ok;
    }
    int changes() const { return db_ ? sqlite3_changes(db_) : 0; }
    sqlite3_int64 last_insert_rowid() const {
        return db_ ? sqlite3_last_insert_rowid(db_) : 0;
    }
    // 返回主库文件路径（附带的 -wal/-journal 不算）；未打开或内存库返回空串。
    std::string filename() const {
        const char* p = db_ ? sqlite3_db_filename(db_, "main") : nullptr;
        return p ? std::string(p) : std::string();
    }
    // 扩展错误码（S1：坏库判定要区分 SQLITE_CORRUPT / SQLITE_NOTADB 与 BUSY 等）。
    int last_error_code() const { return db_ ? sqlite3_extended_errcode(db_) : SQLITE_MISUSE; }
    std::string last_error() const {
        return db_ ? std::string(sqlite3_errmsg(db_)) : std::string("not open");
    }

    sqlite3* get() const { return db_; }
    explicit operator bool() const { return db_ != nullptr; }

private:
    sqlite3* db_ = nullptr;
};

class SqliteStmt {
public:
    SqliteStmt() = default;
    ~SqliteStmt() { reset(); }
    SqliteStmt(const SqliteStmt&) = delete;
    SqliteStmt& operator=(const SqliteStmt&) = delete;

    bool prepare(sqlite3* db, const char* sql) {
        reset();
        return db && sqlite3_prepare_v2(db, sql, -1, &st_, nullptr) == SQLITE_OK;
    }
    void reset() {
        if (st_) {
            sqlite3_finalize(st_);
            st_ = nullptr;
        }
    }
    // 保留编译结果、清空绑定，供同一语句循环复用。
    void reset_reuse() {
        if (st_) {
            sqlite3_reset(st_);
            sqlite3_clear_bindings(st_);
        }
    }

    int step() { return st_ ? sqlite3_step(st_) : SQLITE_MISUSE; }
    void bind_text(int i, const std::string& v) {
        sqlite3_bind_text(st_, i, v.c_str(), -1, SQLITE_TRANSIENT);
    }
    void bind_null(int i) { sqlite3_bind_null(st_, i); }
    void bind_double(int i, double v) { sqlite3_bind_double(st_, i, v); }
    void bind_int(int i, int v) { sqlite3_bind_int(st_, i, v); }
    void bind_int64(int i, sqlite3_int64 v) { sqlite3_bind_int64(st_, i, v); }
    void bind_blob(int i, const void* data, int bytes) {
        sqlite3_bind_blob(st_, i, data, bytes, SQLITE_TRANSIENT);
    }

    int col_count() const { return st_ ? sqlite3_column_count(st_) : 0; }
    int col_int(int i) const { return sqlite3_column_int(st_, i); }
    sqlite3_int64 col_int64(int i) const { return sqlite3_column_int64(st_, i); }
    double col_double(int i) const { return sqlite3_column_double(st_, i); }
    std::string col_text(int i) const {
        const unsigned char* p = sqlite3_column_text(st_, i);
        return p ? std::string(reinterpret_cast<const char*>(p),
                               static_cast<size_t>(sqlite3_column_bytes(st_, i)))
                 : std::string();
    }
    const void* col_blob(int i, int& bytes) const {
        bytes = sqlite3_column_bytes(st_, i);
        return sqlite3_column_blob(st_, i);
    }

    sqlite3_stmt* get() const { return st_; }
    explicit operator bool() const { return st_ != nullptr; }

private:
    sqlite3_stmt* st_ = nullptr;
};

} // namespace srutil
