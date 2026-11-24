// ============================================================================
// SimpleReader/StatsPanel.cpp —— 「阅读统计」窗口实现
//
// 职责：
//   * 用 sqlite3 C API 只读打开 ReadingRecorder 的统计库，查询并展示：
//       - 总阅读时长 / 今日阅读时长 / 连续阅读天数（Time.db: reading_time）
//       - 近 7 日每日时长柱状图（Direct2D 自绘，带数值标签）
//       - 每本书累计时长 Top 10（Books.db: books，含书名与最后阅读时间）
//   * 主题适配：全部颜色取自 theme::current() token（含 D2D 图表画刷、STATIC 文字色、
//     窗口背景）；theme::apply 不广播，窗口可见时用低频定时器（700ms）轮询 theme::id
//     变化并重绘（不查数据）。
//   * DPI 适配：字号与布局随 GetDpiForWindow 缩放（PerMonitorV2；本机 120%）。
//   * 帧率无关：数据只在打开时与点「刷新」时查询；主题轮询仅比较整型 id，无数据开销。
//   * 窗口关闭仅隐藏（WM_CLOSE -> SW_HIDE），幂等复用。
//
// 数据库路径与 ReadingRecorder 完全一致（AppBootstrap.cpp）：
//     dbPath = documents_dir() / g_cfg.appName / "data"
// 本文件为保持可独立编译（测试命令不带其它 /I），按相同规则在此重新推导
// 路径；appName 取 AppSettings.h 中的默认值 "Simple Reader"。
// 若日后修改 g_cfg.appName 默认值，请同步修改下方 kAppName。
//
// 表结构 / 字段单位 / 所用 SQL 详见 testdata/stats_report.md。
//
// 编译环境：C++20；/sdl（不使用任何 CRT 弃用函数：时间换算用 localtime_s，
// 格式化用 swprintf_s）；不链接任何新库（sqlite3 / d2d1 / dwrite 主程序均已
// 链接：sqlite3 来自 vcpkg x64-windows，d2d1.lib / dwrite.lib 见 main.h 的
// #pragma comment）。
// ============================================================================

// 本翻译单元需要 UNICODE 语义：未定义 UNICODE 时，windows.h 会把 GDI 的
// DrawText 宏化为 DrawTextA，且 d2d1.h 里 ID2D1RenderTarget::DrawText 的
// 声明也会被同一宏改名为 DrawTextA，导致宽字符调用无法匹配。
// 在包含任何系统头文件前定义 UNICODE/_UNICODE，使 Win32 与 D2D 全部统一到 W 版。
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include "StatsPanel.h"
#include "Theme.h"
#include "Lang.h"

#include <windows.h>
#include <windowsx.h>   // ui-spec §4.2：GET_X_LPARAM（列表悬停跟踪）
#include <shlobj.h>     // SHGetKnownFolderPath / FOLDERID_Documents
#include <commdlg.h>    // F2.5：GetSaveFileNameW（另存为对话框，comdlg32 主程序已链接）
#include <d2d1.h>       // Direct2D 柱状图（独立自建 Factory / RenderTarget）
#include <dwrite.h>     // DirectWrite 图表文字
#include <sqlite3.h>    // sqlite3 C API（主程序已链接）
#include <algorithm>    // std::clamp（脏数据防御）
#include <chrono>
#include <cstdio>       // F2.5：_wfopen_s / fwrite（宽路径写文件，中文路径）
#include <cstdint>
#include <map>
#include <string>
#include <vector>

// d2d1 / dwrite 在 main.h 中已由 #pragma comment 链接；此处重复声明仅保证
// 本文件在任意包含环境下可独立完成链接，不引入任何"新"库。
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "comdlg32.lib")

// 子窗口在 PMv2 下收到的是 WM_DPICHANGED_AFTERPARENT（父窗口完成布局后转发），
// 老 SDK 的 winuser.h 可能未定义该消息号，这里兜底（值见微软文档）。
#ifndef WM_DPICHANGED_AFTERPARENT
#define WM_DPICHANGED_AFTERPARENT 0x02E3
#endif

namespace
{

// ---------------------------------------------------------------- 常量 ----
constexpr wchar_t kPanelClass[]  = L"SimpleReader_StatsPanel";
constexpr wchar_t kChartClass[]  = L"SimpleReader_StatsChart";
constexpr int      kDefaultW     = 720;   // 客户区约 720 x 720（§4.2 行高 36 DIP × 10 行需更高窗体）
constexpr int      kDefaultH     = 720;
constexpr int      kMinW         = 560;
constexpr int      kMinH         = 560;
constexpr int      kIdRefresh    = 2001;  // 「刷新」按钮控件 ID
constexpr int      kIdExport     = 2002;  // F2.5：「导出」按钮控件 ID（与刷新并列）
constexpr int      kIdBookList   = 2003;  // ui-spec §4.2：Top 10 自绘列表控件 ID
constexpr UINT_PTR kIdThemePoll  = 3001;  // 主题轮询定时器（仅窗口可见时运行）

// 与 AppBootstrap.cpp 一致：documents_dir() / g_cfg.appName / "data"
constexpr wchar_t kAppName[]    = L"Simple Reader";
constexpr wchar_t kDataSubDir[] = L"data";

// ------------------------------------------------------- 小工具函数 ----

template <typename T>
void safe_release(T** p)
{
    if (*p) { (*p)->Release(); *p = nullptr; }
}

// UTF-8（sqlite3 返回文本）-> UTF-16
std::wstring utf8_to_wide(const char* s)
{
    if (!s || !*s) return L"";
    const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
    while (!w.empty() && w.back() == L'\0') w.pop_back();
    return w;
}

// UTF-16 -> UTF-8（sqlite3_open_v2 需要的路径编码）
std::string wide_to_utf8(const wchar_t* s)
{
    if (!s || !*s) return "";
    const int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string a(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s, -1, &a[0], n, nullptr, nullptr);
    while (!a.empty() && a.back() == '\0') a.pop_back();
    return a;
}

int64_t now_us()
{
    using namespace std::chrono;
    return duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
}

// 本地日序号：t 所在"本地日"的编号（本地零点 epoch 秒数 + 43200) / 86400，
// +43200 吸附到天中点，避免夏令时半天偏移导致的序号抖动。
int64_t local_day_num(int64_t us)
{
    const time_t secs = static_cast<time_t>(us / 1000000);
    struct tm ltm {};
    if (localtime_s(&ltm, &secs) != 0) return 0;
    struct tm md = ltm;
    md.tm_hour = 0; md.tm_min = 0; md.tm_sec = 0;
    const time_t base = mktime(&md);            // 本地零点的 epoch 秒
    if (base < 0) return 0;
    return (static_cast<int64_t>(base) + 43200) / 86400;
}

// t 所在本地日的次日零点（epoch 微秒）；mktime 自动进位月/年。失败返回 -1。
int64_t local_next_day_start_us(int64_t us)
{
    const time_t secs = static_cast<time_t>(us / 1000000);
    struct tm ltm {};
    if (localtime_s(&ltm, &secs) != 0) return -1;
    struct tm md = ltm;
    md.tm_hour = 0; md.tm_min = 0; md.tm_sec = 0;
    md.tm_mday += 1;
    const time_t next = mktime(&md);
    if (next < 0) return -1;
    return static_cast<int64_t>(next) * 1000000;
}

// 把一段阅读（微秒时间戳区间 + 时长）按"本地日"切分累加。
// reading_time 的一行是一个已合并片段，可能跨午夜，因此不能简单按 end_time 归天。
// 切分权重：时长按区间长度比例摊到各天（正常数据 dur == end - start，比例恰为 1）。
void split_days(int64_t startUs, int64_t endUs, int64_t durUs,
                std::map<int64_t, double>& out)
{
    if (durUs <= 0) return;
    if (endUs < startUs) { const int64_t t = startUs; startUs = endUs; endUs = t; }
    if (endUs <= startUs)
    {
        out[local_day_num(startUs)] += static_cast<double>(durUs);
        return;
    }
    const double scale = static_cast<double>(durUs) /
                         static_cast<double>(endUs - startUs);
    int64_t cursor = startUs;
    for (int guard = 0; guard < 60; ++guard)   // 上限防御异常时间戳（片段 > 60 天）
    {
        const int64_t dayNum    = local_day_num(cursor);
        const int64_t nextDayUs = local_next_day_start_us(cursor);
        if (nextDayUs <= cursor)                 // 本地日历换算失败：整段记入当天
        {
            out[dayNum] += static_cast<double>(durUs);
            return;
        }
        const int64_t segEnd = endUs < nextDayUs ? endUs : nextDayUs;
        out[dayNum] += static_cast<double>(segEnd - cursor) * scale;
        if (segEnd >= endUs) return;
        cursor = nextDayUs;
    }
    out[local_day_num(cursor)] += static_cast<double>(endUs - cursor) * scale;
}

// 时长（秒）-> "X 天 X 小时" / "X 小时 XX 分" / "X 分 XX 秒" / "X 秒"
// 模板来自 lang 键 stats.dur.*（swprintf_s 格式化，含 %lld / %02lld）
std::wstring fmt_duration(int64_t sec)
{
    if (sec <= 0) return lang::tr("stats.dur.zero");
    wchar_t buf[96]{};
    const int64_t dd = sec / 86400;
    const int64_t hh = (sec % 86400) / 3600;
    const int64_t mm = (sec % 3600) / 60;
    const int64_t ss = sec % 60;
    if (dd > 0)      swprintf_s(buf, lang::tr("stats.dur.days_hours"), static_cast<long long>(dd), static_cast<long long>(hh));
    else if (hh > 0) swprintf_s(buf, lang::tr("stats.dur.hours_mins"), static_cast<long long>(hh), static_cast<long long>(mm));
    else if (mm > 0) swprintf_s(buf, lang::tr("stats.dur.mins_secs"), static_cast<long long>(mm), static_cast<long long>(ss));
    else             swprintf_s(buf, lang::tr("stats.dur.secs"), static_cast<long long>(ss));
    return buf;
}

// 图表数值标签（短格式，模板来自 lang 键 stats.short.*）
std::wstring fmt_short_duration(double sec)
{
    wchar_t buf[64]{};
    if (sec < 1.0)          return lang::tr("stats.short.zero");
    if (sec < 60.0)         { swprintf_s(buf, lang::tr("stats.short.secs"), sec);  return buf; }
    if (sec < 3600.0)       { swprintf_s(buf, lang::tr("stats.short.mins"), sec / 60.0); return buf; }
    if (sec < 36000.0)      { swprintf_s(buf, lang::tr("stats.short.hours1"), sec / 3600.0); return buf; }
    swprintf_s(buf, lang::tr("stats.short.hours"), sec / 3600.0);
    return buf;
}

// 最后阅读相对时间：今天 / 昨天 / N 天前；超过 30 天回退为日期（模板见 lang 键）
std::wstring fmt_relative_us(int64_t us, int64_t todayNum)
{
    if (us <= 0) return lang::tr("stats.rel.unknown");
    const int64_t diff = todayNum - local_day_num(us);
    if (diff <= 0) return lang::tr("stats.day.today");
    if (diff == 1) return lang::tr("stats.rel.yesterday");
    if (diff <= 30)
    {
        wchar_t buf[48]{};
        swprintf_s(buf, lang::tr("stats.rel.days_ago"), static_cast<long long>(diff));
        return buf;
    }
    const time_t secs = static_cast<time_t>(us / 1000000);
    struct tm ltm {};
    if (localtime_s(&ltm, &secs) != 0) return lang::tr("stats.rel.unknown");
    wchar_t buf[32]{};
    swprintf_s(buf, lang::tr("stats.rel.date"),
               ltm.tm_year + 1900, ltm.tm_mon + 1, ltm.tm_mday);
    return buf;
}

// 界面单行宽度有限：超长截断加省略号
std::wstring truncate_wide(const std::wstring& s, size_t maxChars)
{
    if (s.size() <= maxChars) return s;
    return s.substr(0, maxChars) + L"…";
}

// 取路径的文件名部分（书名缺省时兜底显示）
std::wstring path_leaf_wide(const std::wstring& p)
{
    const size_t pos = p.find_last_of(L"/\\");
    return pos == std::wstring::npos ? p : p.substr(pos + 1);
}

// 窗口 DPI 缩放系数（PerMonitorV2；96 = 100%）
float dpi_scale(HWND hwnd)
{
    return static_cast<float>(GetDpiForWindow(hwnd)) / 96.0f;
}

// COLORREF -> D2D1_COLOR_F（图表画刷用主题 token 时转换）
D2D1_COLOR_F colorref_to_d2d(COLORREF c)
{
    return D2D1::ColorF(GetRValue(c) / 255.0f, GetGValue(c) / 255.0f,
                        GetBValue(c) / 255.0f, 1.0f);
}

// B1：ColorRGBA8 token → COLORREF（GDI/D2D 使用处转换；头文件不依赖 Windows.h）
static inline COLORREF cr(const ColorRGBA8& c)
{
    return static_cast<COLORREF>(colorref_from_rgba8(c));
}

// ------------------------------------------------------------- 数据模型 ----

struct BookStat
{
    std::wstring title;        // books.title（为空时回退到路径文件名）
    int64_t      totalSec = 0; // books.total_time_s（单位：秒）
    int64_t      lastOpenUs = 0; // books.last_open_us（单位：微秒）
};

struct StatsData
{
    bool    timeOk  = false;   // Time.db 是否成功读取
    bool    booksOk = false;   // Books.db 是否成功读取
    int64_t totalSec = 0;      // 总阅读时长（秒）
    int64_t todaySec = 0;      // 今日阅读时长（秒）
    int     streak   = 0;      // 连续阅读天数
    int64_t weekTotalSec = 0;  // 近 7 日合计（秒）
    int     weekActiveDays = 0;// 近 7 日有阅读的天数（日均分母）
    double  day7Sec[7] = {};   // 近 7 日每日秒数（index 0 = 6 天前，6 = 今天）
    int64_t day7Num[7] = {};   // 近 7 日各自的"本地日序号"（与查询结果对齐）
    int64_t todayNum  = 0;     // 今天的本地日序号
    std::wstring day7Label[7]; // 图表日期标签（"今天" / "11/17" ...）
    std::vector<BookStat> books; // 每本书 Top 10
};

StatsData   g_data;        // 当前展示的数据
std::wstring g_dbDir;      // 数据目录（界面上提示用）

// ---------------------------------------------------------------- 数据库 ----

// 只读打开 sqlite 库；文件不存在时不创建（SQLITE_OPEN_READONLY）
bool open_db_readonly(const std::wstring& file, sqlite3** db)
{
    const std::string p = wide_to_utf8(file.c_str());
    if (sqlite3_open_v2(p.c_str(), db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK)
        return true;
    // 失败时 sqlite3 仍可能写出非空句柄（官方要求无论成败都 close），否则泄漏
    if (db && *db) { sqlite3_close(*db); *db = nullptr; }
    return false;
}

// 读取 Time.db 的 reading_time 表，汇总总/今日/连续天数/近 7 日时长。
// 前置条件：d.todayNum / d.day7Num 已由 build_day7() 填好。
bool load_time_db(const std::wstring& file, StatsData& d)
{
    sqlite3* db = nullptr;
    if (!open_db_readonly(file, &db)) return false;

    bool prepared = false;
    sqlite3_stmt* stmt = nullptr;
    // start_time / end_time / duration 均为微秒（详见 stats_report.md）
    const char* kSql =
        "SELECT start_time, end_time, duration FROM reading_time;";

    if (sqlite3_prepare_v2(db, kSql, -1, &stmt, nullptr) == SQLITE_OK)
    {
        prepared = true;
        std::map<int64_t, double> perDayUs;   // 本地日序号 -> 累计微秒
        int64_t totalUs = 0;

        while (sqlite3_step(stmt) == SQLITE_ROW)
        {
            const int64_t s   = sqlite3_column_int64(stmt, 0);
            const int64_t e   = sqlite3_column_int64(stmt, 1);
            int64_t       dur = sqlite3_column_int64(stmt, 2);
            if (dur <= 0 && e > s) dur = e - s;   // 兼容缺失 duration 的历史行
            if (dur <= 0) continue;
            totalUs += dur;
            split_days(s, e, dur, perDayUs);       // 跨午夜片段按本地日切分
        }

        d.totalSec = static_cast<int64_t>(totalUs / 1000000.0 + 0.5);
        for (int i = 0; i < 7; ++i)
        {
            auto it = perDayUs.find(d.day7Num[i]);
            d.day7Sec[i] = it == perDayUs.end() ? 0.0 : it->second / 1000000.0;
        }
        auto itToday = perDayUs.find(d.todayNum);
        d.todaySec = itToday == perDayUs.end()
                         ? 0 : static_cast<int64_t>(itToday->second / 1000000.0 + 0.5);

        // 连续阅读天数：今天有阅读则从今天往回数；否则从昨天起数（今天还没开始读）
        auto has = [&perDayUs](int64_t dayNum)
        {
            auto it = perDayUs.find(dayNum);
            return it != perDayUs.end() && it->second > 0.0;
        };
        int64_t cur = -1;
        if (has(d.todayNum))          cur = d.todayNum;
        else if (has(d.todayNum - 1)) cur = d.todayNum - 1;
        int streak = 0;
        while (cur > 0 && has(cur)) { ++streak; --cur; }
        d.streak = streak;
    }
    if (stmt) sqlite3_finalize(stmt);
    sqlite3_close(db);
    return prepared;
}

// 读取 Books.db 的 books 表：每本书累计时长 Top 10
bool load_books_top(const std::wstring& file, StatsData& d)
{
    sqlite3* db = nullptr;
    if (!open_db_readonly(file, &db)) return false;

    bool prepared = false;
    sqlite3_stmt* stmt = nullptr;
    // total_time_s 单位为秒；last_open_us 单位为微秒
    const char* kSql =
        "SELECT ifnull(title,''), ifnull(total_time_s,0), ifnull(last_open_us,0),"
        "       ifnull(path,'') "
        "FROM books ORDER BY total_time_s DESC LIMIT 10;";

    if (sqlite3_prepare_v2(db, kSql, -1, &stmt, nullptr) == SQLITE_OK)
    {
        prepared = true;
        while (sqlite3_step(stmt) == SQLITE_ROW)
        {
            BookStat b;
            b.title      = utf8_to_wide(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)));
            b.totalSec   = sqlite3_column_int64(stmt, 1);
            b.lastOpenUs = sqlite3_column_int64(stmt, 2);
            const std::wstring path =
                utf8_to_wide(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 3)));
            if (b.title.empty()) b.title = path_leaf_wide(path);   // 书名缺省兜底
            if (b.title.empty()) b.title = lang::tr("stats.book.unknown");
            d.books.push_back(std::move(b));
        }
        sqlite3_finalize(stmt);
    }
    sqlite3_close(db);
    return prepared;
}

// 生成近 7 日的本地日序号与日期标签（从"现在"回退，mktime 负责进位）
void build_day7(StatsData& d)
{
    const time_t now = static_cast<time_t>(now_us() / 1000000);
    struct tm ltm {};
    if (localtime_s(&ltm, &now) != 0) return;
    for (int i = 0; i < 7; ++i)
    {
        struct tm dt = ltm;
        dt.tm_hour = 12; dt.tm_min = 0; dt.tm_sec = 0;   // 取正午，避开 DST 边界
        dt.tm_mday -= (6 - i);
        const time_t t = mktime(&dt);                     // 归一化到目标日期
        d.day7Num[i] = t >= 0 ? local_day_num(static_cast<int64_t>(t) * 1000000) : 0;
        if (i == 6) d.day7Label[i] = lang::tr("stats.day.today");
        else
        {
            wchar_t buf[32]{};
            swprintf_s(buf, L"%02d/%02d", dt.tm_mon + 1, dt.tm_mday);
            d.day7Label[i] = buf;
        }
    }
    d.todayNum = d.day7Num[6];
}

// 重新查询数据库并更新全部界面
void refresh_all();

// 数据库目录：与 AppBootstrap.cpp 的 documents_dir()/g_cfg.appName/"data" 一致
std::wstring stats_data_dir()
{
    PWSTR psz = nullptr;
    std::wstring docs;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &psz)))
    {
        docs = psz;
        CoTaskMemFree(psz);
    }
    while (!docs.empty() && (docs.back() == L'\\' || docs.back() == L'/')) docs.pop_back();
    if (docs.empty()) return L"";
    return docs + L"\\" + kAppName + L"\\" + kDataSubDir;
}

// ------------------------------------------------- D2D 图表资源（自建）----

ID2D1Factory*          g_d2dFactory = nullptr;   // 独立 Factory，不复用 SimpleContainer
IDWriteFactory*        g_dwrite     = nullptr;
ID2D1HwndRenderTarget* g_rt         = nullptr;
ID2D1SolidColorBrush*  g_brBar      = nullptr;    // 柱体
ID2D1SolidColorBrush*  g_brStub     = nullptr;    // 零值占位短柱
ID2D1SolidColorBrush*  g_brAxis     = nullptr;    // 基线
ID2D1SolidColorBrush*  g_brText     = nullptr;    // 日期标签
ID2D1SolidColorBrush*  g_brCaption  = nullptr;    // 图表标题
ID2D1SolidColorBrush*  g_brValue    = nullptr;    // 数值标签
IDWriteTextFormat*     g_tfCaption  = nullptr;
IDWriteTextFormat*     g_tfValue    = nullptr;
IDWriteTextFormat*     g_tfDay      = nullptr;
int      g_themeId = -1;      // 已应用的 theme::id（WM_TIMER 检测切换用）
HBRUSH   g_bgBrush = nullptr; // 面板背景画刷（随主题重建）
COLORREF g_bgColor = static_cast<COLORREF>(-1);

// 面板背景画刷：主题变化时惰性重建
HBRUSH bg_brush()
{
    const COLORREF c = cr(theme::current().window_bg);
    if (!g_bgBrush || g_bgColor != c)
    {
        if (g_bgBrush) DeleteObject(g_bgBrush);
        g_bgBrush = CreateSolidBrush(c);
        g_bgColor = c;
    }
    return g_bgBrush;
}

bool ensure_d2d()
{
    static bool tried = false;
    if (tried) return g_d2dFactory != nullptr && g_dwrite != nullptr;
    tried = true;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_d2dFactory)))
        return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(&g_dwrite))))
        return false;
    return true;
}

// 图表字号随 DPI 缩放（PerMonitorV2；120% 下 18/14 -> 22.5/17.5）
// ui-spec §3.2 字号阶梯：图表标题 H2=18，数值/日期标签 Body-Small=14
bool create_text_formats(HWND hwnd)
{
    const float s = dpi_scale(hwnd);
    // 任一步失败时释放已建格式：否则残留的非空格式会让绘制条件
    // （三者全非空）永远不成立，图表永久空白且不会重试
    auto fail = []
    {
        safe_release(&g_tfCaption);
        safe_release(&g_tfValue);
        safe_release(&g_tfDay);
        return false;
    };
    if (FAILED(g_dwrite->CreateTextFormat(L"Microsoft YaHei UI", nullptr,
        DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
        18.0f * s, L"zh-CN", &g_tfCaption))) return fail();
    if (FAILED(g_dwrite->CreateTextFormat(L"Microsoft YaHei UI", nullptr,
        DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
        14.0f * s, L"zh-CN", &g_tfValue))) return fail();
    if (FAILED(g_dwrite->CreateTextFormat(L"Microsoft YaHei UI", nullptr,
        DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
        14.0f * s, L"zh-CN", &g_tfDay))) return fail();
    g_tfValue->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    g_tfDay->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    return true;
}

// 画刷全部取自 theme::current() token（柱体/数值用 accent，文字用 primary/secondary，
// 轴/占位用 border）；颜色在创建时固化，主题切换后由 refresh_theme() 销毁重建。
bool create_brushes()
{
    const theme::ThemeTokens& t = theme::current();
    auto solid = [](D2D1_COLOR_F c, ID2D1SolidColorBrush** out) -> HRESULT
    { return g_rt->CreateSolidColorBrush(c, out); };

    return SUCCEEDED(solid(colorref_to_d2d(cr(t.accent)), &g_brBar))          // 柱体：强调色
        && SUCCEEDED(solid(colorref_to_d2d(cr(t.border)), &g_brStub))         // 零值占位：边框色
        && SUCCEEDED(solid(colorref_to_d2d(cr(t.border)), &g_brAxis))         // 基线：边框色
        && SUCCEEDED(solid(colorref_to_d2d(cr(t.text_secondary)), &g_brText)) // 日期：次要文字
        && SUCCEEDED(solid(colorref_to_d2d(cr(t.text_primary)), &g_brCaption))// 标题：主文字
        && SUCCEEDED(solid(colorref_to_d2d(cr(t.accent)), &g_brValue));       // 数值：强调色
}

// 设备丢失 / 窗口销毁时释放（文字格式与 Factory 保留与否由调用方决定）
void release_rt_resources()
{
    safe_release(&g_rt);
    safe_release(&g_brBar);
    safe_release(&g_brStub);
    safe_release(&g_brAxis);
    safe_release(&g_brText);
    safe_release(&g_brCaption);
    safe_release(&g_brValue);
}

// 数值轴上取整：从常见刻度里挑第一个 >= maxSec 的值
double nice_max(double maxSec)
{
    static const double kSteps[] = {
        30, 60, 120, 300, 600, 900, 1800, 3600, 7200, 10800,
        21600, 43200, 86400, 172800, 604800, 2592000 };
    const double want = maxSec < 1.0 ? 1.0 : maxSec * 1.02;
    for (double v : kSteps)
        if (v >= want) return v;
    return (maxSec / 86400.0) < 1.0 ? 86400.0
           : (static_cast<double>(static_cast<int64_t>(maxSec / 86400.0)) + 1.0) * 86400.0;
}

// 图表窗口 WM_PAINT：全幅 D2D 自绘（标题 + 基线 + 7 根柱 + 数值/日期标签）
void draw_chart(HWND hwnd)
{
    PAINTSTRUCT ps {};
    const HDC hdc = BeginPaint(hwnd, &ps);
    if (!hdc) return;

    RECT rc {};
    GetClientRect(hwnd, &rc);
    const UINT w = static_cast<UINT>(rc.right > rc.left ? rc.right - rc.left : 1);
    const UINT h = static_cast<UINT>(rc.bottom > rc.top ? rc.bottom - rc.top : 1);

    if (!ensure_d2d()) { EndPaint(hwnd, &ps); return; }

    if (!g_rt)     // 惰性创建 HwndRenderTarget（窗口首次显示 / 设备重建后）
    {
        // 显式 96 DPI：让 1 DIP == 1 物理像素。dpiX/dpiY 传 0（默认）时 RT 会采用
        // 系统 DPI（如 120），其 1.25 倍坐标映射会与下方手写 *s 缩放叠加成 1.5625，
        // 且把物理客户区尺寸当 DIP 用，导致右侧柱子与日期标签被裁。
        // 固定 96 后 DIP 与像素 1:1，手动 *s 缩放就是唯一的 DPI 适配来源。
        const D2D1_RENDER_TARGET_PROPERTIES rtp = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(), 96.0f, 96.0f);
        D2D1_SIZE_U size = D2D1::SizeU(w, h);
        g_d2dFactory->CreateHwndRenderTarget(
            rtp,
            D2D1::HwndRenderTargetProperties(hwnd, size),
            &g_rt);
        if (g_rt && !create_brushes()) release_rt_resources();
        if (g_rt && g_tfCaption == nullptr && !create_text_formats(hwnd))
            release_rt_resources();   // 文字格式创建失败：放弃本次绘制，下次重建
    }
    else
    {
        const D2D1_SIZE_U cur = g_rt->GetPixelSize();
        if (cur.width != w || cur.height != h)
            g_rt->Resize(D2D1::SizeU(w, h));      // 兜底：WM_SIZE 之外的尺寸变化
    }

    bool    drew   = false;   // 本次是否成功 BeginDraw 过（设备丢失重绘的防死循环条件）
    HRESULT drawHr = S_OK;
    if (g_rt && g_tfCaption && g_tfValue && g_tfDay &&
        g_brBar && g_brStub && g_brAxis && g_brText && g_brCaption && g_brValue)
    {
        const float fw = static_cast<float>(w);
        const float fh = static_cast<float>(h);
        const float s  = dpi_scale(hwnd);   // 几何量随 DPI 缩放（字号已按 DPI 创建）

        g_rt->BeginDraw();
        drew = true;
        g_rt->Clear(colorref_to_d2d(cr(theme::current().window_bg)));   // 主题统计窗背景

        // 图表标题
        const std::wstring cap = lang::tr("stats.chart.title");
        g_rt->DrawText(cap.c_str(), static_cast<UINT32>(cap.size()), g_tfCaption,
                       D2D1::RectF(12.0f * s, 6.0f * s, fw - 12.0f * s, 30.0f * s), g_brCaption);

        // ui-spec §3.1：图表左右边距 14 -> 16（4×4 网格）
        const float px0 = 16.0f * s, px1 = fw - 16.0f * s;
        const float top = 40.0f * s, bottom = fh - 30.0f * s;

        double maxSec = 0.0;
        for (double v : g_data.day7Sec) if (v > maxSec) maxSec = v;

        if (bottom > top + 20.0f * s && px1 > px0 + 20.0f * s && maxSec <= 0.0)
        {
            // 7 天内没有任何阅读记录
            const std::wstring empty = g_data.timeOk
                ? lang::tr("stats.chart.empty") : lang::tr("stats.chart.no_db");
            g_rt->FillRectangle(D2D1::RectF(px0, bottom - 1.0f, px1, bottom), g_brAxis);
            g_rt->DrawText(empty.c_str(), static_cast<UINT32>(empty.size()), g_tfValue,
                           D2D1::RectF(px0, top, px1, bottom), g_brText);
        }
        else if (bottom > top + 20.0f * s && px1 > px0 + 20.0f * s)
        {
            const double nice = nice_max(maxSec);
            const float  plotH = bottom - top;
            // 柱与两类标签共用同一横向基准：client 宽（DIP/像素，RT 固定 96 DPI 后 1:1）
            // 减同一左右边距，再按 7 格均分。不要在任一分支另取宽度来源，否则两套间距。
            const float  slot  = (px1 - px0) / 7.0f;
            const auto   slotCenter = [&](int i) { return px0 + slot * (static_cast<float>(i) + 0.5f); };
            const auto   slotRect   = [&](int i) {
                return D2D1::RectF(px0 + slot * static_cast<float>(i), top,
                                   px0 + slot * static_cast<float>(i + 1), bottom);
            };
            // ui-spec §3.1：柱宽比例 slot*0.55 -> slot*0.5（留白更均衡）
            float barW = slot * 0.5f;
            if (barW > 70.0f * s) barW = 70.0f * s;

            g_rt->FillRectangle(D2D1::RectF(px0, bottom - 1.0f, px1, bottom), g_brAxis);

            for (int i = 0; i < 7; ++i)
            {
                const D2D1_RECT_F slotRc = slotRect(i);   // 本格：柱体与标签共用
                const float  cx = slotCenter(i);
                const double v  = g_data.day7Sec[i];
                float bh = static_cast<float>(v / nice * static_cast<double>(plotH));
                if (bh < 0.0f)          bh = 0.0f;
                if (bh > plotH - 1.0f)  bh = plotH - 1.0f;

                if (v > 0.0)
                {
                    g_rt->FillRectangle(
                        D2D1::RectF(cx - barW * 0.5f, bottom - bh, cx + barW * 0.5f, bottom - 1.0f),
                        g_brBar);
                }
                else   // 零值画一个 2px 占位短柱，保持 7 个槽位可见
                {
                    g_rt->FillRectangle(
                        D2D1::RectF(cx - barW * 0.5f, bottom - 3.0f, cx + barW * 0.5f, bottom - 1.0f),
                        g_brStub);
                }

                // 数值标签（柱顶上方，居中；宽度与本格一致；14pt 行高留 22 DIP）
                const std::wstring vs = fmt_short_duration(v);
                D2D1_RECT_F vr = D2D1::RectF(slotRc.left, bottom - bh - 22.0f * s,
                                             slotRc.right, bottom - bh - 2.0f * s);
                if (vr.top < 2.0f * s) { vr.top = 2.0f * s; vr.bottom = vr.top + 20.0f * s; }
                g_rt->DrawText(vs.c_str(), static_cast<UINT32>(vs.size()), g_tfValue,
                               vr, g_brValue);

                // 日期标签（基线下方，居中；与本格同宽同中心）
                const std::wstring& ds = g_data.day7Label[i];
                g_rt->DrawText(ds.c_str(), static_cast<UINT32>(ds.size()), g_tfDay,
                               D2D1::RectF(slotRc.left, bottom + 2.0f * s,
                                           slotRc.right, bottom + 26.0f * s),
                               g_brText);
            }
        }

        drawHr = g_rt->EndDraw();
    }

    EndPaint(hwnd, &ps);

    // 设备丢失：释放资源后必须主动触发重绘，否则图表一直空白（WM_PAINT 不会自己再来）。
    // 放在 EndPaint 之后，否则本次 EndPaint 会把刚失效的区域一并验证掉。
    if (drew && drawHr == static_cast<HRESULT>(D2DERR_RECREATE_TARGET))
    {
        release_rt_resources();
        InvalidateRect(hwnd, nullptr, FALSE);
    }
}

// ------------------------------------------------------------- 窗口实现 ----

HWND g_hPanel   = nullptr;   // 统计窗口（唯一）
HWND g_hSummary = nullptr;   // 顶部摘要静态文本
HWND g_hBooks   = nullptr;   // 底部 Top 10 区块标题静态文本
HWND g_hBookList = nullptr;  // ui-spec §4.2：Top 10 自绘列表（行高/选中/悬停/分隔线）
HWND g_hChart   = nullptr;   // D2D 柱状图子窗口
HWND g_hBtn     = nullptr;   // 「刷新」按钮
HWND g_hBtnExport = nullptr; // F2.5：「导出」按钮
HFONT g_fontUi   = nullptr;  // 摘要/按钮字体（Body 16）
HFONT g_fontList = nullptr;  // 列表字体（Body-Small 14）
WNDPROC g_listProc = nullptr; // 列表悬停跟踪原过程
int     g_bookHover = -1;    // 当前悬停行（-1 无）

// ---------- ui-spec §4.1/§4.2 自绘辅助（颜色一律取 theme token） ----------

// base 与 over 按 pct_over% 不透明度混合（selection 15%/20% 等半透明态）
COLORREF blend_color(COLORREF base, COLORREF over, int pct_over)
{
    const auto ch = [pct_over](int a, int b) {
        const int v = a + (b - a) * pct_over / 100;
        return v < 0 ? 0 : (v > 255 ? 255 : v);
    };
    return RGB(ch(GetRValue(base), GetRValue(over)),
               ch(GetGValue(base), GetGValue(over)),
               ch(GetBValue(base), GetBValue(over)));
}

// 按钮自绘（ui-spec §4.1）：高度 32 / 宽 88 由布局保证，4 DIP 圆角，
// 悬停 hover_bg + accent 边框、按下 selection_bg 15%、焦点环 2px accent 40%；
// 主按钮（导出/刷新）accent 底 + 白字。
void draw_owner_button(const DRAWITEMSTRUCT* dis)
{
    const theme::ThemeTokens& t = theme::current();
    const UINT dpi = GetDpiForWindow(dis->hwndItem);
    const auto dp = [dpi](int v) { return MulDiv(v, static_cast<int>(dpi), 96); };
    const bool hot   = (dis->itemState & ODS_HOTLIGHT) != 0;
    const bool down  = (dis->itemState & ODS_SELECTED) != 0;
    const bool focus = (dis->itemState & ODS_FOCUS) != 0;
    const bool dised = (dis->itemState & ODS_DISABLED) != 0;

    COLORREF bg, fg, edge;
    if (dised)   // 禁用态：底色 + 30% 文字（spec 4.1）
    {
        bg = cr(t.window_bg);
        fg = blend_color(cr(t.text_secondary), cr(t.window_bg), 70);
        edge = blend_color(cr(t.border), cr(t.window_bg), 70);
    }
    else if (down)
    {
        bg = blend_color(cr(t.accent), RGB(0, 0, 0), 15);
        fg = RGB(255, 255, 255);
        edge = bg;
    }
    else if (hot)
    {
        bg = blend_color(cr(t.accent), RGB(255, 255, 255), 15);
        fg = RGB(255, 255, 255);
        edge = bg;
    }
    else
    {
        bg = cr(t.accent);
        fg = RGB(255, 255, 255);
        edge = bg;   // 主按钮无边框
    }

    HDC dc = dis->hDC;
    RECT rc = dis->rcItem;
    HBRUSH bgBr = CreateSolidBrush(bg);
    HPEN edgePen = CreatePen(PS_SOLID, 1, edge);
    HGDIOBJ ob = SelectObject(dc, bgBr);
    HGDIOBJ op = SelectObject(dc, edgePen);
    const int rad = dp(4);
    RoundRect(dc, rc.left, rc.top, rc.right, rc.bottom, rad, rad);

    wchar_t txt[128]{};
    GetWindowTextW(dis->hwndItem, txt, 127);
    HFONT fnt = reinterpret_cast<HFONT>(SendMessageW(dis->hwndItem, WM_GETFONT, 0, 0));
    HGDIOBJ of = fnt ? SelectObject(dc, fnt) : nullptr;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, fg);
    RECT rt = rc;
    DrawTextW(dc, txt, -1, &rt, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    if (of) SelectObject(dc, of);

    if (focus && !dised)   // 焦点环：2px accent 40%
    {
        HPEN fp = CreatePen(PS_SOLID, dp(2), blend_color(bg, cr(t.accent), 40));
        HGDIOBJ ofp = SelectObject(dc, fp);
        HGDIOBJ ob2 = SelectObject(dc, GetStockObject(NULL_BRUSH));
        RECT rf{ rc.left + 1, rc.top + 1, rc.right - 1, rc.bottom - 1 };
        RoundRect(dc, rf.left, rf.top, rf.right, rf.bottom, rad, rad);
        SelectObject(dc, ob2);
        SelectObject(dc, ofp);
        DeleteObject(fp);
    }

    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(bgBr);
    DeleteObject(edgePen);
}

// Top 10 行自绘（ui-spec §4.2）：36 DIP 行高、左右 12 内边距、1px border
// 分割线（末行不画）、选中 selection_bg 20% + 主文字、悬停 hover_bg。
void draw_book_row(const DRAWITEMSTRUCT* dis)
{
    const theme::ThemeTokens& t = theme::current();
    const UINT dpi = GetDpiForWindow(dis->hwndItem);
    const auto dp = [dpi](int v) { return MulDiv(v, static_cast<int>(dpi), 96); };
    HDC dc = dis->hDC;
    const RECT& rc = dis->rcItem;
    const size_t idx = dis->itemID;
    const bool sel = (dis->itemState & ODS_SELECTED) != 0;
    const bool hot = !sel && static_cast<int>(idx) == g_bookHover;
    const bool empty = idx >= g_data.books.size();

    COLORREF bg = cr(t.window_bg);
    if (sel)      bg = blend_color(cr(t.window_bg), cr(t.selection_bg), 20);
    else if (hot) bg = cr(t.hover_bg);
    HBRUSH bgBr = CreateSolidBrush(bg);
    FillRect(dc, &dis->rcItem, bgBr);
    DeleteObject(bgBr);

    if (empty)
    {
        // 空状态：列表项为提示文字（次要色，左对齐 12 DIP）
        wchar_t txt[256]{};
        SendMessageW(dis->hwndItem, WM_GETTEXT, 255, reinterpret_cast<LPARAM>(txt));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, cr(t.text_secondary));
        RECT rt{ rc.left + dp(12), rc.top, rc.right - dp(12), rc.bottom };
        DrawTextW(dc, txt, -1, &rt, DT_END_ELLIPSIS | DT_SINGLELINE | DT_VCENTER);
        return;
    }

    const BookStat& bk = g_data.books[idx];
    SetBkMode(dc, TRANSPARENT);
    HFONT fnt = reinterpret_cast<HFONT>(SendMessageW(dis->hwndItem, WM_GETFONT, 0, 0));
    HGDIOBJ of = fnt ? SelectObject(dc, fnt) : nullptr;
    const int right = rc.right - dp(12);
    int x = rc.left + dp(12);

    // 排名（次要文字）
    wchar_t rank[16]{};
    swprintf_s(rank, L"%zu.", idx + 1);
    SetTextColor(dc, cr(t.text_secondary));
    RECT rr{ x, rc.top, x + dp(28), rc.bottom };
    DrawTextW(dc, rank, -1, &rr, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
    x += dp(28) + dp(12);

    // 固定列（右起）：最后阅读 150 / 时长 110 / 占比 48 / 比例条 88（DIP）
    const int wLast = dp(150), wDur = dp(110), wPct = dp(48), wBar = dp(88);
    const int xLast = right - wLast;
    const int xDur = xLast - dp(12) - wDur;
    const int xPct = xDur - dp(12) - wPct;
    const int xBar = xPct - dp(12) - wBar;

    // 书名（主文字，超出省略号）
    SetTextColor(dc, cr(t.text_primary));
    RECT rt{ x, rc.top, xBar - dp(12), rc.bottom };
    DrawTextW(dc, bk.title.c_str(), -1, &rt, DT_END_ELLIPSIS | DT_SINGLELINE | DT_VCENTER);

    // 比例条：轨道 = border 与背景 50% 混合，填充 = accent × 占比（相对第一名，
    // 与 refresh_all 同口径）；脏数据（负时长/零第一名）钳制
    const int barH = dp(8);
    const int by = (rc.top + rc.bottom - barH) / 2;
    HBRUSH trackBr = CreateSolidBrush(blend_color(cr(t.window_bg), cr(t.border), 50));
    RECT rTrack{ xBar, by, xBar + wBar, by + barH };
    FillRect(dc, &rTrack, trackBr);
    DeleteObject(trackBr);
    const int64_t first = g_data.books.front().totalSec;
    int pct = first > 0 ? static_cast<int>(bk.totalSec * 100.0 / first + 0.5) : 0;
    pct = std::clamp(pct, 0, 100);
    if (pct > 0)
    {
        HBRUSH fillBr = CreateSolidBrush(cr(t.accent));
        RECT rFill{ xBar, by, xBar + wBar * std::clamp(pct, 0, 100) / 100, by + barH };
        if (rFill.right < rFill.left + 1) rFill.right = rFill.left + 1;
        FillRect(dc, &rFill, fillBr);
        DeleteObject(fillBr);
    }

    // 占比 / 累计时长 / 最后阅读（次要文字）
    wchar_t cells[8]{};
    SetTextColor(dc, cr(t.text_secondary));
    swprintf_s(cells, L"%d%%", std::clamp(pct, 0, 100));
    RECT rp{ xPct, rc.top, xPct + wPct, rc.bottom };
    DrawTextW(dc, cells, -1, &rp, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
    const std::wstring dur = fmt_duration(bk.totalSec);
    RECT rd{ xDur, rc.top, xDur + wDur, rc.bottom };
    DrawTextW(dc, dur.c_str(), -1, &rd, DT_SINGLELINE | DT_VCENTER);
    const std::wstring rel = fmt_relative_us(bk.lastOpenUs, g_data.todayNum);
    RECT rl{ xLast, rc.top, xLast + wLast, rc.bottom };
    DrawTextW(dc, rel.c_str(), -1, &rl, DT_SINGLELINE | DT_VCENTER);

    if (of) SelectObject(dc, of);

    // 分隔线：1px border，最后一行不画
    int total = 0;
    if (g_hBookList) total = (int)SendMessageW(g_hBookList, LB_GETCOUNT, 0, 0);
    if (static_cast<int>(idx) + 1 < total)
    {
        RECT rcDiv{ rc.left + dp(12), rc.bottom - dp(1), rc.right - dp(12), rc.bottom };
        HBRUSH divBr = CreateSolidBrush(cr(t.border));
        FillRect(dc, &rcDiv, divBr);
        DeleteObject(divBr);
    }
}

// 列表悬停跟踪（ui-spec §4.2 悬停态）
LRESULT CALLBACK BookListProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m)
    {
    case WM_MOUSEMOVE:
    {
        TRACKMOUSEEVENT tme{ sizeof(TRACKMOUSEEVENT), TME_LEAVE, h, 0 };
        TrackMouseEvent(&tme);
        POINT pt{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        DWORD idx = static_cast<DWORD>(SendMessageW(h, LB_ITEMFROMPOINT, 0,
            MAKELPARAM(pt.x, pt.y)));
        const int item = HIWORD(idx) ? -1 : static_cast<int>(LOWORD(idx));
        if (item != g_bookHover)
        {
            g_bookHover = item;
            InvalidateRect(h, nullptr, FALSE);
        }
        break;
    }
    case WM_MOUSELEAVE:
        g_bookHover = -1;
        InvalidateRect(h, nullptr, FALSE);
        break;
    }
    return CallWindowProcW(g_listProc, h, m, w, l);
}

void release_all()
{
    release_rt_resources();
    safe_release(&g_tfCaption);
    safe_release(&g_tfValue);
    safe_release(&g_tfDay);
    safe_release(&g_d2dFactory);
    safe_release(&g_dwrite);
    if (g_fontUi)   { DeleteObject(g_fontUi);   g_fontUi   = nullptr; }
    if (g_fontList) { DeleteObject(g_fontList); g_fontList = nullptr; }
    if (g_bgBrush)  { DeleteObject(g_bgBrush);  g_bgBrush  = nullptr; }
    g_hSummary = g_hBooks = g_hChart = g_hBtn = g_hBtnExport = g_hBookList = nullptr;
    g_hPanel = nullptr;
}

// 主题切换（WM_TIMER 检测到 theme::id 变化）：画刷颜色已固化，销毁后
// 下一帧 WM_PAINT 按新 token 重建；STATIC 文字色由 WM_CTLCOLORSTATIC 实时取新值。
void refresh_theme()
{
    const int cur = theme::id();
    if (cur == g_themeId) return;
    g_themeId = cur;
    release_rt_resources();
    if (g_bgBrush) { DeleteObject(g_bgBrush); g_bgBrush = nullptr; g_bgColor = static_cast<COLORREF>(-1); }
    if (g_hPanel)   // InvalidateRect(g_hPanel) 不会重绘 STATIC 子控件，必须带 ALLCHILDREN
        RedrawWindow(g_hPanel, nullptr, nullptr,
                     RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

// 界面字体（随 DPI 缩放；失败时保留旧字体）
bool create_fonts(HWND panel)
{
    const UINT dpi = GetDpiForWindow(panel);
    HFONT fUi = CreateFontW(-MulDiv(16, static_cast<int>(dpi), 96), 0, 0, 0, FW_NORMAL,
                            FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                            L"Microsoft YaHei UI");
    HFONT fList = CreateFontW(-MulDiv(14, static_cast<int>(dpi), 96), 0, 0, 0, FW_NORMAL,
                              FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                              CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                              L"Microsoft YaHei UI");
    if (!fUi || !fList)
    {
        if (fUi)   DeleteObject(fUi);
        if (fList) DeleteObject(fList);
        return false;
    }
    if (g_fontUi)   DeleteObject(g_fontUi);
    if (g_fontList) DeleteObject(g_fontList);
    g_fontUi = fUi;
    g_fontList = fList;
    SendMessageW(g_hSummary,  WM_SETFONT, reinterpret_cast<WPARAM>(g_fontUi), TRUE);
    SendMessageW(g_hBtn,      WM_SETFONT, reinterpret_cast<WPARAM>(g_fontUi), TRUE);
    SendMessageW(g_hBtnExport,WM_SETFONT, reinterpret_cast<WPARAM>(g_fontUi), TRUE);
    SendMessageW(g_hBooks,    WM_SETFONT, reinterpret_cast<WPARAM>(g_fontUi), TRUE);
    if (g_hBookList) SendMessageW(g_hBookList, WM_SETFONT, reinterpret_cast<WPARAM>(g_fontList), TRUE);
    return true;
}

// 创建子控件：摘要静态文本 + 导出/刷新按钮（§4.1 自绘主按钮）+ 图表子窗口
// + Top 10 区块标题 + Top 10 自绘列表（§4.2）
bool create_children(HWND panel)
{
    const HINSTANCE inst = GetModuleHandleW(nullptr);
    // ui-spec §4.2：行高 36 DIP（LB_SETITEMHEIGHT 为像素，按窗口 DPI 换算）
    const UINT dpi = GetDpiForWindow(panel);
    const int rowH = MulDiv(36, static_cast<int>(dpi), 96);

    g_hSummary = CreateWindowExW(0, L"STATIC", lang::tr("stats.summary.loading"),
                                 WS_CHILD | WS_VISIBLE | SS_LEFT,
                                 16, 14, 500, 96, panel, nullptr, inst, nullptr);
    // ui-spec §4.1：主操作按钮自绘（accent 底 + 白字 + 悬停/按下/焦点态）
    g_hBtnExport = CreateWindowExW(0, L"BUTTON", lang::tr("export.stats"),
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                             508, 18, 88, 32, panel,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdExport)),
                             inst, nullptr);
    g_hBtn = CreateWindowExW(0, L"BUTTON", lang::tr("stats.refresh"),
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                             604, 18, 88, 32, panel,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdRefresh)),
                             inst, nullptr);
    g_hChart = CreateWindowExW(0, kChartClass, L"",
                               WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                               16, 120, 672, 186, panel, nullptr, inst, nullptr);
    g_hBooks = CreateWindowExW(0, L"STATIC", L"",
                               WS_CHILD | WS_VISIBLE | SS_LEFT,
                               16, 316, 672, 24, panel, nullptr, inst, nullptr);
    g_hBookList = CreateWindowExW(0, L"LISTBOX", L"",
                               WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_TABSTOP |
                               LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_NOINTEGRALHEIGHT,
                               16, 340, 672, 360, panel,
                               reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdBookList)),
                               inst, nullptr);
    if (!g_hSummary || !g_hBtn || !g_hBtnExport || !g_hChart || !g_hBooks || !g_hBookList) return false;

    SendMessageW(g_hBookList, LB_SETITEMHEIGHT, 0, MAKELPARAM(rowH, 0));
    g_listProc = (WNDPROC)SetWindowLongPtrW(g_hBookList, GWLP_WNDPROC, (LONG_PTR)BookListProc);

    return create_fonts(panel);
}

// 布局：摘要固定高、Top 10 标题/列表固定高，图表吸收剩余空间（全部数值乘 DPI）
// ui-spec §3.1 网格落地：控件垂直间距 12、摘要行高 24、按钮 32 高/间距 8、
// §4.2 列表行高 36（标题行 24 + 10 行 = 384）
void layout_children(HWND panel)
{
    if (!g_hSummary || !g_hBtn || !g_hBtnExport || !g_hChart || !g_hBooks || !g_hBookList) return;
    RECT rc {};
    if (!GetClientRect(panel, &rc) || rc.right <= rc.left) return;
    const int W = rc.right - rc.left;
    const int H = rc.bottom - rc.top;

    const UINT dpi = GetDpiForWindow(panel);
    const auto u = [dpi](int v) { return MulDiv(v, static_cast<int>(dpi), 96); };
    const int m      = u(16);   // 左右外边距
    const int topY   = u(14);
    const int lineH  = u(24);   // 摘要行高（16 字体 + 行距，4×6）
    // 摘要预留 5 行：两行统计 + 数据目录（长路径在窄窗口会折行，固定 3 行会裁掉）
    const int sumH   = lineH * 5 + u(4);
    const int gap    = u(12);   // 控件垂直间距（4×3）
    const int chartY = topY + sumH + gap;
    const int hdrH   = u(24);   // Top 10 标题行高（4×6）
    int booksH  = hdrH + u(36) * 10;   // 标题 + 10 行 × 36 DIP（§4.2）
    int chartH  = H - chartY - booksH - gap - u(12);
    if (chartH < u(140))        // 窗口过小：压缩列表区，保住图表最小高度
    {
        chartH = u(140);
        booksH = H - chartY - chartH - u(12);
        if (booksH < u(24) + u(36)) booksH = u(24) + u(36);   // 至少标题 + 1 行
    }

    MoveWindow(g_hSummary, m, topY, W - 2 * m - u(192), sumH, TRUE);
    MoveWindow(g_hBtn, W - m - u(88), topY + u(2), u(88), u(32), TRUE);
    MoveWindow(g_hBtnExport, W - m - u(88) - u(8) - u(88), topY + u(2), u(88), u(32), TRUE);
    MoveWindow(g_hChart, m, chartY, W - 2 * m, chartH, TRUE);
    MoveWindow(g_hBooks, m, chartY + chartH + gap, W - 2 * m, hdrH, TRUE);
    MoveWindow(g_hBookList, m, chartY + chartH + gap + hdrH, W - 2 * m,
               booksH - hdrH, TRUE);
}

// 重新查询数据库并更新全部界面文字
void refresh_all()
{
    StatsData d;
    build_day7(d);                                   // 先确定"今天"的日序号
    const std::wstring dir = stats_data_dir();       // 见下方定义
    d.timeOk  = load_time_db(dir + L"\\Time.db", d);
    d.booksOk = load_books_top(dir + L"\\Books.db", d);

    g_data  = std::move(d);
    g_dbDir = dir;

    // 本周合计 / 日均（纯内存计算：近 7 日求和 ÷ 有阅读天数）
    double weekSec = 0.0;
    int    weekDays = 0;
    for (double v : g_data.day7Sec)
    {
        if (v > 0.0) { weekSec += v; ++weekDays; }
    }
    g_data.weekTotalSec   = static_cast<int64_t>(weekSec + 0.5);
    g_data.weekActiveDays = weekDays;
    const int64_t dailyAvg = weekDays > 0
        ? static_cast<int64_t>(weekSec / weekDays + 0.5) : 0;

    // 摘要区：两行统计（总/今日/连续 + 本周合计/日均）+ 数据目录
    std::wstring s;
    s += lang::tr("stats.summary.total") + fmt_duration(g_data.totalSec)
       + lang::tr("stats.sep") + lang::tr("stats.summary.today") + fmt_duration(g_data.todaySec)
       + lang::tr("stats.sep") + lang::tr("stats.summary.streak")
       + std::to_wstring(g_data.streak) + lang::tr("stats.summary.streak_unit") + L"\r\n";
    s += lang::tr("stats.summary.week_total") + fmt_duration(g_data.weekTotalSec)
       + lang::tr("stats.sep") + lang::tr("stats.summary.daily_avg") + fmt_duration(dailyAvg)
       + L"\r\n";
    s += lang::tr("stats.summary.data_dir")
       + (dir.empty() ? lang::tr("stats.summary.dir_missing") : dir);
    if (g_hSummary) SetWindowTextW(g_hSummary, s.c_str());

    // Top 10（ui-spec §4.2 自绘列表：标题行 + 每行一项；绘制走 draw_book_row）
    if (g_hBooks) SetWindowTextW(g_hBooks, std::wstring(lang::tr("stats.books.title")).c_str());
    g_bookHover = -1;
    if (g_hBookList)
    {
        SendMessageW(g_hBookList, WM_SETREDRAW, FALSE, 0);
        SendMessageW(g_hBookList, LB_RESETCONTENT, 0, 0);
        if (g_data.books.empty())
        {
            // 空状态：占位行承载提示文字（避免 24 DIP 标题行塞两行被裁）
            SendMessageW(g_hBookList, LB_ADDSTRING, 0,
                         reinterpret_cast<LPARAM>(lang::tr("stats.books.empty")));
        }
        else
        {
            for (const BookStat& bk : g_data.books)
                SendMessageW(g_hBookList, LB_ADDSTRING, 0,
                             reinterpret_cast<LPARAM>(truncate_wide(bk.title, 32).c_str()));
        }
        SendMessageW(g_hBookList, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(g_hBookList, nullptr, TRUE);
    }

    if (g_hChart) InvalidateRect(g_hChart, nullptr, TRUE);   // 触发 D2D 重绘
}

// ------------------------------------------------- F2.5：导出阅读统计 ----

// Markdown 表格单元格转义：管道符转义、换行折叠为空格（防破坏表格结构）
std::wstring md_cell(std::wstring s)
{
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t c : s)
    {
        if (c == L'|')                     out += L"\\|";
        else if (c == L'\r' || c == L'\n') out += L' ';
        else                               out += c;
    }
    return out;
}

// 默认导出名：阅读统计-YYYYMMDD.md（模板来自 lang 键 export.stats.filename）
std::wstring export_default_name()
{
    const time_t now = static_cast<time_t>(now_us() / 1000000);
    struct tm ltm {};
    if (localtime_s(&ltm, &now) != 0) return L"export.md";
    wchar_t buf[96]{};
    swprintf_s(buf, lang::tr("export.stats.filename"),
               ltm.tm_year + 1900, ltm.tm_mon + 1, ltm.tm_mday);
    return buf;
}

// 生成 Markdown 文本（宽字符；写入时统一转 UTF-8 + BOM）。
// 数据源：g_data 现有字段（StatsData/BookStat），与界面展示同一份，无新增查询。
std::wstring build_export_md()
{
    std::wstring md;
    md += L"# " + std::wstring(lang::tr("stats.title")) + L"\n\n";
    {
        const time_t now = static_cast<time_t>(now_us() / 1000000);
        struct tm ltm {};
        if (localtime_s(&ltm, &now) == 0)
        {
            wchar_t tbuf[96]{};
            swprintf_s(tbuf, lang::tr("export.stats.gen"),
                       ltm.tm_year + 1900, ltm.tm_mon + 1, ltm.tm_mday,
                       ltm.tm_hour, ltm.tm_min, ltm.tm_sec);
            md += std::wstring(tbuf) + L"\n\n";
        }
    }

    // 总时长 / 今日 / 连续 / 本周合计 / 日均（日均与 refresh_all 同式求出）
    const int64_t dailyAvg = g_data.weekActiveDays > 0
        ? static_cast<int64_t>(static_cast<double>(g_data.weekTotalSec)
                               / g_data.weekActiveDays + 0.5) : 0;
    md += L"## " + std::wstring(lang::tr("export.stats.sec.overview")) + L"\n\n";
    md += L"- " + std::wstring(lang::tr("stats.summary.total"))
        + fmt_duration(g_data.totalSec) + L"\n";
    md += L"- " + std::wstring(lang::tr("stats.summary.today"))
        + fmt_duration(g_data.todaySec) + L"\n";
    md += L"- " + std::wstring(lang::tr("stats.summary.streak"))
        + std::to_wstring(g_data.streak)
        + std::wstring(lang::tr("stats.summary.streak_unit")) + L"\n";
    md += L"- " + std::wstring(lang::tr("stats.summary.week_total"))
        + fmt_duration(g_data.weekTotalSec) + L"\n";
    md += L"- " + std::wstring(lang::tr("stats.summary.daily_avg"))
        + fmt_duration(dailyAvg) + L"\n\n";

    // 近 7 日表格（日期标签复用图表标签：今天 / MM/DD）
    md += L"## " + std::wstring(lang::tr("stats.chart.title")) + L"\n\n";
    md += L"| " + std::wstring(lang::tr("export.stats.col.date")) + L" | "
        + std::wstring(lang::tr("export.stats.col.duration")) + L" |\n";
    md += L"| --- | --- |\n";
    for (int i = 0; i < 7; ++i)
        md += L"| " + g_data.day7Label[i] + L" | "
            + fmt_duration(static_cast<int64_t>(g_data.day7Sec[i])) + L" |\n";
    md += L"\n";

    // Top 10 表格（书名 / 时长 / 占比 / 最后阅读；占比与面板同口径：相对第一名）
    if (!g_data.books.empty())
    {
        md += L"## " + std::wstring(lang::tr("stats.books.title")) + L"\n\n";
        md += L"| " + std::wstring(lang::tr("export.stats.col.rank")) + L" | "
            + std::wstring(lang::tr("export.stats.col.book")) + L" | "
            + std::wstring(lang::tr("export.stats.col.duration")) + L" | "
            + std::wstring(lang::tr("export.stats.col.percent")) + L" | "
            + std::wstring(lang::tr("export.stats.col.last")) + L" |\n";
        md += L"| --- | --- | --- | --- | --- |\n";
        const int64_t first = g_data.books.front().totalSec;
        for (size_t i = 0; i < g_data.books.size(); ++i)
        {
            const BookStat& bk = g_data.books[i];
            const int pct = first > 0
                ? static_cast<int>(bk.totalSec * 100.0 / first + 0.5) : 0;
            md += L"| " + std::to_wstring(i + 1)
                + L" | " + md_cell(bk.title)
                + L" | " + fmt_duration(bk.totalSec)
                + L" | " + std::to_wstring(std::clamp(pct, 0, 100)) + L"%"
                + L" | " + fmt_relative_us(bk.lastOpenUs, g_data.todayNum) + L" |\n";
        }
        md += L"\n";
    }
    return md;
}

// F2.5：导出入口（「导出」按钮）。空库提示「暂无数据」（验收允许禁用或提示，
// 此处选择提示，保证入口始终可见）；路径含中文经宽字符 GetSaveFileNameW +
// _wfopen_s 天然支持；Markdown 表格在常见编辑器（Typora/VSCode/记事本）渲染正确。
void export_stats(HWND owner)
{
    if (g_data.totalSec <= 0 && g_data.books.empty())
    {
        MessageBoxW(owner, lang::tr("export.stats.empty"),
                    L"SimpleReader", MB_OK | MB_ICONINFORMATION);
        return;
    }

    wchar_t file[MAX_PATH]{};
    const std::wstring defName = export_default_name();
    if (defName.size() < MAX_PATH) wcscpy_s(file, defName.c_str());

    // 初始目录：文档（定位失败留空，由对话框记忆决定）
    std::wstring docs;
    {
        PWSTR psz = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &psz)))
        {
            docs = psz;
            CoTaskMemFree(psz);
        }
    }

    // 过滤器：双 null 结尾（Markdown 描述 + *.md + 所有文件 + *.*）
    std::wstring filter = std::wstring(lang::tr("export.stats.filter")) + L"\0*.md\0";
    filter += std::wstring(lang::tr("dlg.filter.all")) + L"\0*.*\0\0";

    OPENFILENAMEW ofn{};
    ofn.lStructSize     = sizeof(ofn);
    ofn.hwndOwner       = owner;
    ofn.lpstrFilter     = filter.c_str();
    ofn.lpstrFile       = file;
    ofn.nMaxFile        = MAX_PATH;
    ofn.lpstrInitialDir = docs.empty() ? nullptr : docs.c_str();
    ofn.lpstrDefExt     = L"md";
    ofn.lpstrTitle      = lang::tr("export.stats.title");
    ofn.Flags           = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;

    if (!GetSaveFileNameW(&ofn)) return;   // 用户取消

    const std::wstring md = build_export_md();
    // 统一转 UTF-8（utf8_to_wide 的逆转换，文件内书名/路径中文不乱码）
    std::string utf8;
    {
        const int need = WideCharToMultiByte(CP_UTF8, 0, md.c_str(), -1,
                                             nullptr, 0, nullptr, nullptr);
        if (need > 1)
        {
            utf8.assign(static_cast<size_t>(need) - 1, '\0');
            WideCharToMultiByte(CP_UTF8, 0, md.c_str(), -1, &utf8[0], need,
                                nullptr, nullptr);
        }
    }

    bool ok = !utf8.empty();
    if (ok)
    {
        FILE* f = nullptr;
        ok = _wfopen_s(&f, file, L"wb") == 0 && f != nullptr;
        if (ok && f)
        {
            // UTF-8 BOM：老编辑器（记事本旧版）也能正确识别中文书名编码
            static const unsigned char kUtf8Bom[3] = { 0xEF, 0xBB, 0xBF };
            ok = fwrite(kUtf8Bom, 1, 3, f) == 3
              && fwrite(utf8.data(), 1, utf8.size(), f) == utf8.size();
            fclose(f);
        }
    }

    if (ok)
    {
        wchar_t msg[MAX_PATH + 96]{};
        swprintf_s(msg, lang::tr("export.stats.ok"), file);
        MessageBoxW(owner, msg, L"SimpleReader", MB_OK | MB_ICONINFORMATION);
    }
    else
    {
        MessageBoxW(owner, lang::tr("export.stats.fail"),
                    L"SimpleReader", MB_OK | MB_ICONERROR);
    }
}

// 统计窗口过程
LRESULT CALLBACK panel_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
    case WM_SIZE:
        layout_children(hwnd);
        return 0;
    case WM_COMMAND:
        if (LOWORD(wParam) == kIdRefresh && HIWORD(wParam) == BN_CLICKED)
            refresh_all();                       // 手动刷新（唯一的再次查询入口）
        else if (LOWORD(wParam) == kIdExport && HIWORD(wParam) == BN_CLICKED)
            export_stats(hwnd);                  // F2.5：导出 Markdown 阅读统计
        return 0;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORLISTBOX:
        // 摘要 / Top10 文字色与背景随主题（背景用与窗口一致的画刷）
        SetTextColor(reinterpret_cast<HDC>(wParam), cr(theme::current().text_primary));
        SetBkColor(reinterpret_cast<HDC>(wParam), cr(theme::current().window_bg));
        return reinterpret_cast<LRESULT>(bg_brush());
    case WM_DRAWITEM:
        // ui-spec §4.1/§4.2：自绘主按钮与 Top 10 列表行（token 化状态色）
        if (wParam == kIdBookList) { draw_book_row(reinterpret_cast<DRAWITEMSTRUCT*>(lParam)); return TRUE; }
        if (wParam == kIdRefresh || wParam == kIdExport)
        { draw_owner_button(reinterpret_cast<DRAWITEMSTRUCT*>(lParam)); return TRUE; }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    case WM_ERASEBKGND:
    {
        RECT rc {};
        GetClientRect(hwnd, &rc);
        FillRect(reinterpret_cast<HDC>(wParam), &rc, bg_brush());
        return 1;
    }
    case WM_SHOWWINDOW:
        // 仅窗口可见时跑低频主题轮询（theme::apply 不广播，靠 id 变化触发重绘）
        if (wParam) SetTimer(hwnd, kIdThemePoll, 700, nullptr);
        else        KillTimer(hwnd, kIdThemePoll);
        return 0;
    case WM_TIMER:
        if (wParam == kIdThemePoll) refresh_theme();
        return 0;
    case WM_DPICHANGED:
    {
        const auto* pr = reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(hwnd, nullptr, pr->left, pr->top,
                     pr->right - pr->left, pr->bottom - pr->top,
                     SWP_NOACTIVATE | SWP_NOZORDER);
        create_fonts(hwnd);
        layout_children(hwnd);
        InvalidateRect(hwnd, nullptr, TRUE);
        return 0;
    }
    case WM_GETMINMAXINFO:
    {
        // 最小客户区为 kMinW x kMinH DIP：按当前窗口 DPI 换算并补上边框
        const UINT dpi = GetDpiForWindow(hwnd);
        RECT r { 0, 0, MulDiv(kMinW, static_cast<int>(dpi), 96),
                       MulDiv(kMinH, static_cast<int>(dpi), 96) };
        AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
        mmi->ptMinTrackSize.x = r.right - r.left;
        mmi->ptMinTrackSize.y = r.bottom - r.top;
        return 0;
    }
    case WM_CLOSE:
        // 关闭仅隐藏：幂等复用，下次 stats_show 直接前置激活
        ShowWindow(hwnd, SW_HIDE);
        return 0;
    case WM_DESTROY:
        release_all();                           // Owner 销毁（程序退出）时清理
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

// 图表子窗口过程：仅自绘
LRESULT CALLBACK chart_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
    case WM_PAINT:
        draw_chart(hwnd);
        return 0;
    case WM_SIZE:
        if (g_rt)
        {
            const UINT w = LOWORD(lParam), h = HIWORD(lParam);
            if (w > 0 && h > 0) g_rt->Resize(D2D1::SizeU(w, h));
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_ERASEBKGND:
        return 1;                                // 全幅 D2D 覆盖，关闭背景擦除防闪烁
    case WM_DPICHANGED_AFTERPARENT:
        // 子窗口收不到 WM_DPICHANGED（PMv2）：父窗口完成新 DPI 布局后收到本消息。
        // 释放字号与 RT，下一帧 WM_PAINT 按新 DPI 重建（RT 固定 96 DPI，仅几何/字号变）。
        release_rt_resources();
        safe_release(&g_tfCaption);
        safe_release(&g_tfValue);
        safe_release(&g_tfDay);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

// 注册两个窗口类（进程内一次）
bool ensure_classes()
{
    static bool done = false;
    if (done) return true;
    const HINSTANCE inst = GetModuleHandleW(nullptr);

    WNDCLASSEXW pc {};                            // 统计窗口
    pc.cbSize         = sizeof(pc);
    pc.style          = CS_HREDRAW | CS_VREDRAW;
    pc.lpfnWndProc    = panel_proc;
    pc.hInstance      = inst;
    pc.hCursor        = LoadCursor(nullptr, IDC_ARROW);   // 与工程其它面板一致（宏化 A 版）
    pc.hbrBackground  = reinterpret_cast<HBRUSH>(static_cast<INT_PTR>(COLOR_WINDOW + 1));
    pc.lpszClassName  = kPanelClass;

    WNDCLASSEXW cc = pc;                          // 图表子窗口
    cc.lpfnWndProc   = chart_proc;
    cc.hbrBackground = nullptr;                   // D2D 全幅绘制，无 GDI 背景
    cc.lpszClassName = kChartClass;               // 必须独立类名（否则与面板类重名注册失败）

    const bool okP = RegisterClassExW(&pc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    const bool okC = RegisterClassExW(&cc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    done = okP && okC;
    return done;
}

} // namespace

// --------------------------------------------------------------- 对外接口 ----

void stats_show(HWND hParent)
{
    if (!ensure_classes()) return;

    // 幂等：窗口仍存活 -> 仅前置激活
    if (g_hPanel && IsWindow(g_hPanel))
    {
        if (IsIconic(g_hPanel)) ShowWindow(g_hPanel, SW_RESTORE);
        ShowWindow(g_hPanel, SW_SHOW);
        SetForegroundWindow(g_hPanel);
        return;
    }

    // 客户区约 720 x 560 DIP：先按目标 DPI 换成物理像素，再按窗口样式补边框，
    // 保证 125% 下客户区仍是 720x560 DIP（布局常量均已乘 dpi_scale，客户区若按
    // 96 DPI 的原值创建会小 20%，Top10 折行、摘要被裁）。
    const UINT dpi = hParent ? GetDpiForWindow(hParent) : GetDpiForSystem();
    const auto u = [dpi](int v) { return MulDiv(v, static_cast<int>(dpi), 96); };
    RECT rc { 0, 0, u(kDefaultW), u(kDefaultH) };
    AdjustWindowRectExForDpi(&rc, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;

    g_hPanel = CreateWindowExW(0, kPanelClass, lang::tr("stats.title"), WS_OVERLAPPEDWINDOW,
                               CW_USEDEFAULT, CW_USEDEFAULT, w, h,
                               hParent, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!g_hPanel) {
        MessageBoxW(hParent, L"统计窗口创建失败（图表控件注册或系统资源不足）",
            L"SimpleReader", MB_ICONERROR);
        return;
    }

    if (!create_children(g_hPanel))
    {
        DestroyWindow(g_hPanel);
        g_hPanel = nullptr;
        return;
    }

    layout_children(g_hPanel);
    refresh_all();                 // 打开时查询一次（之后仅手动「刷新」）
    g_themeId = theme::id();       // 初始主题（WM_TIMER 轮询以此为基线）

    ShowWindow(g_hPanel, SW_SHOW);
    SetForegroundWindow(g_hPanel);
}
