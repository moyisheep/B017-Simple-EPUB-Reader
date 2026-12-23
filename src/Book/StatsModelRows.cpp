// load_rows 的追加实现（S6）：把 Time.db 的行读成 readstats::SessionRow。

#include "StatsModel.h"
#include "SqliteDb.h"

namespace stats_model {

namespace {

bool has_column(srutil::SqliteDb& db, const char* table, const char* col)
{
    srutil::SqliteStmt pragma;
    const std::string sql = std::string("PRAGMA table_info(") + table + ");";
    if (!pragma.prepare(db.get(), sql.c_str())) return false;
    while (pragma.step() == SQLITE_ROW) {
        if (pragma.col_text(1) == col) return true;
    }
    return false;
}

int cancel_progress_cb(void* user)
{
    const std::atomic<bool>* flag = static_cast<const std::atomic<bool>*>(user);
    return (flag && flag->load()) ? 1 : 0;   // 非 0 → SQLite 中止当前语句
}

} // namespace

RowPage load_rows(const std::string& dir8, int days, const std::atomic<bool>* cancel)
{
    RowPage page;
    std::string dir = dir8;
    while (!dir.empty() && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();
    dir += '/';
    page.windowStartUs = window_start_us(days);

    // 书键：活书用 path，失联用 book:<id>，孤儿用快照路径（与 Model 口径一致）。
    std::map<int64_t, std::string> pathById;
    {
        srutil::SqliteDb db;
        if (db.open_readonly(dir + "Books.db")) {
            srutil::SqliteStmt st;
            note_sql_statement();
            if (st.prepare(db.get(), "SELECT id, ifnull(path,'') FROM books;")) {
                while (st.step() == SQLITE_ROW)
                    pathById[st.col_int64(0)] = st.col_text(1);
            }
        }
    }

    // 已经被取消（用户又切了一次范围）：直接返回，连库都不必读。
    if (cancel && cancel->load()) { page.cancelled = true; return page; }

    srutil::SqliteDb db;
    if (!db.open_readonly(dir + "Time.db")) return page;
    if (cancel) sqlite3_progress_handler(db.get(), 2000, cancel_progress_cb,
                                         const_cast<std::atomic<bool>*>(cancel));

    // tz_offset_min 是追加列（旧库可能还没有）：有则读，没有就整列缺省，
    // 由 readstats::row_tz_offset 回退到「当前」偏移（旧行口径，报告里说明）。
    const bool hasTz = has_column(db, "reading_time", "tz_offset_min");
    std::string sql = "SELECT book_id, snap_path, spine_id, current_chapter, start_time,"
                      " end_time, duration, progress, id";
    if (hasTz) sql += ", tz_offset_min";
    sql += " FROM reading_time";
    const bool windowed = page.windowStartUs > 0;
    if (windowed) sql += " WHERE start_time >= ?";
    sql += ";";

    srutil::SqliteStmt st;
    note_sql_statement();
    if (!st.prepare(db.get(), sql.c_str())) return page;
    if (windowed)
        st.bind_int64(1, page.windowStartUs - 6LL * 3600 * 1000000);

    page.timeOk = true;
    // 全库行数：只回答「有没有历史记录」，与范围无关（见 RowPage::totalRows）。
    {
        srutil::SqliteStmt cnt;
        note_sql_statement();
        if (cnt.prepare(db.get(), "SELECT COUNT(*) FROM reading_time;") &&
            cnt.step() == SQLITE_ROW)
            page.totalRows = cnt.col_int64(0);
    }
    int scanned = 0;
    while (true) {
        // 大库扫描期间每 256 行复查一次取消标志（progress_handler 只是兜底）。
        if (cancel && (++scanned & 255) == 0 && cancel->load()) {
            page.cancelled = true;
            break;
        }
        const int rc = st.step();
        if (rc == SQLITE_DONE) break;
        if (rc != SQLITE_ROW) {           // SQLITE_INTERRUPT / 其他错误
            if (cancel && cancel->load()) page.cancelled = true;
            break;
        }
        readstats::SessionRow row;
        const int64_t bookId = st.col_int64(0);
        const std::string snapPath = st.col_text(1);
        row.spine_id = st.col_int(2);
        row.chapter  = st.col_text(3);
        int64_t start = st.col_int64(4);
        int64_t end   = st.col_int64(5);
        int64_t duration = st.col_int64(6);
        if (duration <= 0 && end > start) duration = end - start;
        if (duration <= 0) continue;

        if (windowed) {
            if (end <= page.windowStartUs) continue;
            if (start < page.windowStartUs) {
                if (end <= start) continue;
                duration = static_cast<int64_t>(static_cast<double>(duration) *
                           static_cast<double>(end - page.windowStartUs) /
                           static_cast<double>(end - start));
                start = page.windowStartUs;
                if (duration <= 0) continue;
            }
        }

        if (bookId > 0) {
            const auto it = pathById.find(bookId);
            row.book_key = it == pathById.end() ? ("book:" + std::to_string(bookId))
                                               : it->second;
        } else {
            row.book_key = snapPath;
        }
        row.start_us = start;
        row.end_us = end;
        row.duration_us = duration;
        // progress 列可能是 NULL（旧行）→ 视为「未知」，不是 0。
        if (sqlite3_column_type(st.get(), 7) != SQLITE_NULL) {
            row.progress_known = true;
            row.progress = st.col_double(7);
        }
        row.row_id = st.col_int64(8);
        if (hasTz && sqlite3_column_type(st.get(), 9) != SQLITE_NULL) {
            row.tz_offset_min = st.col_int(9);
            row.tz_known = true;
        }
        page.rows.push_back(std::move(row));
    }
    return page;
}

} // namespace stats_model
