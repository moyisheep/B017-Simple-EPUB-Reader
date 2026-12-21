// S1 回归：坏记录库必须「整库改名留档 + 重建 + 可继续写」，不崩也不静默丢。
//
// 锁定的语义（每条都对应 Captain 的硬要求）：
//   1) 坏库（截断 / 清零页 / 坏魔数）→ 归档文件存在（名字含 .corrupt-）且非零字节；
//   2) 归档内容是**坏前那份字节**（改名而非重建）——用 md5 比对；
//   3) 新库可写入并读回一行（用户打开应用是来读书的）；
//   4) 阴性对照：健康库 + 残留 -journal 的库**不产生**任何 .corrupt- 文件。

#include "TempDir.h"
#include "../Book/ReadingRecorder.h"

#include <sqlite3.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static std::string u8(const fs::path& p)
{
    auto s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

static std::string slurp(const std::string& path)
{
    std::ifstream f(fs::path(path), std::ios::binary);
    std::ostringstream oss;
    oss << f.rdbuf();
    return oss.str();
}

// recovery.log 的行数（文件不存在 = 0 行，不是错误）。
static int count_log_lines(const fs::path& dir)
{
    const std::string text = slurp(u8(dir) + "/recovery.log");
    return static_cast<int>(std::count(text.begin(), text.end(), '\n'));
}

static std::string hash_bytes(const std::string& data)
{
    unsigned long long h = 1469598103934665603ULL;
    for (unsigned char c : data) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    char buf[32] {};
    std::snprintf(buf, sizeof(buf), "%016llx", h);
    return std::string(buf);
}

static std::vector<std::string> list_corrupt_archives(const fs::path& dir)
{
    std::vector<std::string> out;
    for (const auto& e : fs::directory_iterator(dir)) {
        const std::string name = e.path().filename().string();
        if (name.find(".corrupt-") == std::string::npos) continue;
        const bool isSidecar = (name.size() >= 4 && name.substr(name.size() - 4) == "-wal") ||
                               (name.size() >= 8 && name.substr(name.size() - 8) == "-journal");
        if (isSidecar) continue;            // 侧车（-wal/-journal）不算独立归档
        out.push_back(name);
    }
    return out;
}

// 用应用自己的 recorder 建一份「真库」，再往里塞两行阅读记录。
static void seed_dir(const fs::path& dir)
{
    fs::create_directories(dir);
    {
        ReadingRecorder rec(dir);   // 只用来建 schema，随即析构（释放它持有的写连接）
    }
    {
        sqlite3* db = nullptr;
        const std::string timePath = u8(dir) + "/Time.db";
        if (sqlite3_open(timePath.c_str(), &db) == SQLITE_OK) {
            sqlite3_exec(db,
                "INSERT INTO reading_time(book_id, snap_path, spine_id, current_chapter,"
                " start_time, end_time, duration, progress)"
                " VALUES(1,'/lib/x.epub',1,'c1',1000000,2000000,1000000,0.5);"
                "INSERT INTO reading_time(book_id, snap_path, spine_id, current_chapter,"
                " start_time, end_time, duration, progress)"
                " VALUES(1,'/lib/x.epub',1,'c1',3000000,4000000,1000000,0.8);",
                nullptr, nullptr, nullptr);
            sqlite3_close(db);
        }
    }
}

static long long count_rows(const std::string& timePath)
{
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(timePath.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return -1;
    }
    sqlite3_stmt* st = nullptr;
    long long n = -1;
    if (sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM reading_time;", -1, &st, nullptr) == SQLITE_OK &&
        sqlite3_step(st) == SQLITE_ROW)
        n = sqlite3_column_int64(st, 0);
    if (st) sqlite3_finalize(st);
    sqlite3_close(db);
    return n;
}

enum class Break { Truncate, ZeroPage, BadMagic };

static void break_db(const std::string& timePath, Break how)
{
    std::string data = slurp(timePath);
    CHECK(!data.empty());
    switch (how) {
    case Break::Truncate:
        data.resize(data.size() / 2);
        break;
    case Break::ZeroPage: {
        const int pageSize = 4096;
        std::fill(data.begin() + pageSize, data.begin() + 2 * pageSize, '\0');
        break;
    }
    case Break::BadMagic:
        std::memcpy(&data[0], "NOTSQLIT", 8);
        break;
    }
    std::ofstream f(fs::path(timePath), std::ios::binary | std::ios::trunc);
    f.write(data.data(), static_cast<std::streamsize>(data.size()));
}

static void case_broken(const char* name, Break how)
{
    const fs::path dir = sr_test::temp_root((std::string("s1_corrupt_") + name).c_str());
    std::error_code ec;
    fs::remove_all(dir, ec);
    seed_dir(dir);
    const std::string timePath = u8(dir) + "/Time.db";

    // 先证「样本非平凡」：健康库能被读出行，否则后面的断言毫无意义。
    const long long before = count_rows(timePath);
    CHECK(before == 2);

    break_db(timePath, how);
    const std::string brokenBytes = slurp(timePath);
    const std::string brokenHash = hash_bytes(brokenBytes);
    CHECK(!brokenBytes.empty());

    reset_db_recovery_for_test();
    {
        ReadingRecorder rec(dir);          // 打坏库：不许崩，必须留档 + 重建
        const DbRecoveryInfo info = last_db_recovery();
        CHECK(info.hit);
        CHECK(info.dbName == "Time.db");
        CHECK(info.archiveName.find("Time.db.corrupt-") != std::string::npos);
    }

    const std::vector<std::string> archives = list_corrupt_archives(dir);
    for (const auto& a : archives) std::printf("  [info] archive: %s\n", a.c_str());
    CHECK(archives.size() == 1);                       // 恰好一份，不重复留档
    if (archives.size() == 1) {
        const std::string archivePath = u8(dir) + "/" + archives.front();
        const std::string archived = slurp(archivePath);
        CHECK(!archived.empty());                      // 非零字节
        CHECK(hash_bytes(archived) == brokenHash);     // 是改名，不是重建

        // 5) 留痕：归档必须写进应用自己的日志文件（recovery.log），
        //    且那行要含归档文件名 / 触发点 / 错误码 / 字节数。
        const std::string log = slurp(u8(dir) + "/recovery.log");
        CHECK(!log.empty());
        CHECK(log.find(archives.front()) != std::string::npos);
        CHECK(log.find("stage=") != std::string::npos);
        CHECK(log.find("err=") != std::string::npos);
        CHECK(log.find("bytes=") != std::string::npos);
    }

    // 新库可写可读：写入一行后读回。
    {
        sqlite3* db = nullptr;
        CHECK(sqlite3_open(timePath.c_str(), &db) == SQLITE_OK);
        if (db) {
            CHECK(sqlite3_exec(db,
                "INSERT INTO reading_time(book_id, snap_path, spine_id, current_chapter,"
                " start_time, end_time, duration, progress)"
                " VALUES(9,'/lib/new.epub',1,'c1',5000000,6000000,1000000,0.1);",
                nullptr, nullptr, nullptr) == SQLITE_OK);
            sqlite3_close(db);
        }
        CHECK(count_rows(timePath) == 1);
    }
    fs::remove_all(dir, ec);
}

int main()
{
    // ---- 1) 三种坏库 ----
    case_broken("truncate", Break::Truncate);
    case_broken("zero_page", Break::ZeroPage);
    case_broken("bad_magic", Break::BadMagic);

    // ---- 2) 阴性对照：健康库不许产生 .corrupt- ----
    {
        const fs::path dir = sr_test::temp_root("s1_corrupt_healthy");
        std::error_code ec;
        fs::remove_all(dir, ec);
        seed_dir(dir);
        reset_db_recovery_for_test();
        { ReadingRecorder rec(dir); CHECK(!last_db_recovery().hit); }
        CHECK(list_corrupt_archives(dir).empty());
        CHECK(count_log_lines(dir) == 0);              // 阴性对照：没归档就不许写留痕
        CHECK(count_rows(u8(dir) + "/Time.db") == 2);   // 数据一行不少
        fs::remove_all(dir, ec);
    }

    // ---- 3) -journal 残留（库本身是好的）→ 不许留档，行数不变 ----
    {
        const fs::path dir = sr_test::temp_root("s1_corrupt_journal");
        std::error_code ec;
        fs::remove_all(dir, ec);
        seed_dir(dir);
        const std::string timePath = u8(dir) + "/Time.db";
        { std::ofstream f(fs::path(timePath + "-journal"), std::ios::binary);
          f.write("stale", 5); }
        reset_db_recovery_for_test();
        { ReadingRecorder rec(dir); CHECK(!last_db_recovery().hit); }
        CHECK(list_corrupt_archives(dir).empty());
        CHECK(count_rows(timePath) == 2);
        fs::remove_all(dir, ec);
    }

    // ---- 4) 归档改名失败：不建新库、不动旧库、状态 Unavailable ----
    {
        const fs::path dir = sr_test::temp_root("s1_corrupt_rename_fail");
        std::error_code ec;
        fs::remove_all(dir, ec);
        seed_dir(dir);
        const std::string timePath = u8(dir) + "/Time.db";
        break_db(timePath, Break::Truncate);
        const std::string brokenHash = hash_bytes(slurp(timePath));
        const auto brokenSize = fs::file_size(timePath);

        _putenv_s("SR_DB_ARCHIVE_FAIL", "1");     // 测试钩子：强制改名失败
        reset_db_recovery_for_test();
        {
            ReadingRecorder rec(dir);             // 不许崩，也不许把旧库删掉
            const DbRecoveryInfo info = last_db_recovery();
            CHECK(info.hit);
            CHECK(info.mode == DbRecoveryMode::Unavailable);
            CHECK(info.archiveName.empty());      // 没留档 = 没搬走
        }
        _putenv_s("SR_DB_ARCHIVE_FAIL", "0");

        CHECK(list_corrupt_archives(dir).empty());                  // 没有产生归档
        CHECK(fs::file_size(timePath) == brokenSize);               // 旧库还在，字节数不变
        CHECK(hash_bytes(slurp(timePath)) == brokenHash);           // 内容一字不改
        fs::remove_all(dir, ec);
    }

    if (g_fail == 0) std::printf("recorder_corrupt: OK\n");
    return g_fail == 0 ? 0 : 1;
}
