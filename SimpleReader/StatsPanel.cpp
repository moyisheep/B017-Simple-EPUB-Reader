// ============================================================================
// SimpleReader/StatsPanel.cpp —— 「阅读统计」窗口实现
//
// 职责：
//   * 用 sqlite3 C API 只读打开 ReadingRecorder 的统计库，查询并展示：
//       - 总阅读时长 / 今日阅读时长 / 连续阅读天数（Time.db: reading_time）
//       - 近 7 日每日时长柱状图（Direct2D 自绘，带数值标签）
//       - 每本书累计时长 Top 10（Books.db: books，含书名与最后阅读时间）
//   * 帧率无关：打开时查询一次 + 「刷新」按钮手动查询，无定时器/轮询。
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

#include <windows.h>
#include <shlobj.h>     // SHGetKnownFolderPath / FOLDERID_Documents
#include <d2d1.h>       // Direct2D 柱状图（独立自建 Factory / RenderTarget）
#include <dwrite.h>     // DirectWrite 图表文字
#include <sqlite3.h>    // sqlite3 C API（主程序已链接）
#include <chrono>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

// d2d1 / dwrite 在 main.h 中已由 #pragma comment 链接；此处重复声明仅保证
// 本文件在任意包含环境下可独立完成链接，不引入任何"新"库。
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")

namespace
{

// ---------------------------------------------------------------- 常量 ----
constexpr wchar_t kPanelClass[]  = L"SimpleReader_StatsPanel";
constexpr wchar_t kChartClass[]  = L"SimpleReader_StatsChart";
constexpr wchar_t kWindowTitle[] = L"阅读统计";
constexpr int      kDefaultW     = 720;   // 客户区约 720 x 560
constexpr int      kDefaultH     = 560;
constexpr int      kMinW         = 560;
constexpr int      kMinH         = 500;
constexpr int      kIdRefresh    = 2001;  // 「刷新」按钮控件 ID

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
std::wstring fmt_duration(int64_t sec)
{
    if (sec <= 0) return L"0 秒";
    wchar_t buf[96]{};
    const int64_t dd = sec / 86400;
    const int64_t hh = (sec % 86400) / 3600;
    const int64_t mm = (sec % 3600) / 60;
    const int64_t ss = sec % 60;
    if (dd > 0)      swprintf_s(buf, L"%lld 天 %lld 小时", static_cast<long long>(dd), static_cast<long long>(hh));
    else if (hh > 0) swprintf_s(buf, L"%lld 小时 %02lld 分", static_cast<long long>(hh), static_cast<long long>(mm));
    else if (mm > 0) swprintf_s(buf, L"%lld 分 %02lld 秒", static_cast<long long>(mm), static_cast<long long>(ss));
    else             swprintf_s(buf, L"%lld 秒", static_cast<long long>(ss));
    return buf;
}

// 图表数值标签（短格式）
std::wstring fmt_short_duration(double sec)
{
    wchar_t buf[64]{};
    if (sec < 1.0)          return L"0";
    if (sec < 60.0)         { swprintf_s(buf, L"%.0f 秒", sec);  return buf; }
    if (sec < 3600.0)       { swprintf_s(buf, L"%.0f 分", sec / 60.0); return buf; }
    if (sec < 36000.0)      { swprintf_s(buf, L"%.1f 小时", sec / 3600.0); return buf; }
    swprintf_s(buf, L"%.0f 小时", sec / 3600.0);
    return buf;
}

// 微秒时间戳 -> "2026-11-18 21:04"；无效返回 "—"
std::wstring fmt_datetime_us(int64_t us)
{
    if (us <= 0) return L"—";
    const time_t secs = static_cast<time_t>(us / 1000000);
    struct tm ltm {};
    if (localtime_s(&ltm, &secs) != 0) return L"—";
    wchar_t buf[64]{};
    swprintf_s(buf, L"%04d-%02d-%02d %02d:%02d",
               ltm.tm_year + 1900, ltm.tm_mon + 1, ltm.tm_mday, ltm.tm_hour, ltm.tm_min);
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
    return sqlite3_open_v2(p.c_str(), db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK;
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
            if (b.title.empty()) b.title = L"（未知书名）";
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
        wchar_t buf[32]{};
        if (i == 6) swprintf_s(buf, L"今天");
        else        swprintf_s(buf, L"%02d/%02d", dt.tm_mon + 1, dt.tm_mday);
        d.day7Label[i] = buf;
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

bool create_text_formats()
{
    if (FAILED(g_dwrite->CreateTextFormat(L"Microsoft YaHei UI", nullptr,
        DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
        14.0f, L"zh-CN", &g_tfCaption))) return false;
    if (FAILED(g_dwrite->CreateTextFormat(L"Microsoft YaHei UI", nullptr,
        DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
        12.0f, L"zh-CN", &g_tfValue))) return false;
    if (FAILED(g_dwrite->CreateTextFormat(L"Microsoft YaHei UI", nullptr,
        DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
        12.0f, L"zh-CN", &g_tfDay))) return false;
    g_tfValue->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    g_tfDay->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    return true;
}

bool create_brushes()
{
    auto solid = [](float r, float g, float b, ID2D1SolidColorBrush** out) -> HRESULT
    { return g_rt->CreateSolidColorBrush(D2D1::ColorF(r, g, b, 1.0f), out); };

    return SUCCEEDED(solid(0.29f, 0.56f, 0.89f, &g_brBar))      // 柱体：蓝
        && SUCCEEDED(solid(0.82f, 0.85f, 0.90f, &g_brStub))     // 零值占位：浅灰
        && SUCCEEDED(solid(0.78f, 0.81f, 0.85f, &g_brAxis))     // 基线
        && SUCCEEDED(solid(0.36f, 0.39f, 0.44f, &g_brText))     // 日期
        && SUCCEEDED(solid(0.20f, 0.24f, 0.30f, &g_brCaption))  // 标题
        && SUCCEEDED(solid(0.13f, 0.40f, 0.75f, &g_brValue));   // 数值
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
        D2D1_SIZE_U size = D2D1::SizeU(w, h);
        g_d2dFactory->CreateHwndRenderTarget(
            D2D1::RenderTargetProperties(),
            D2D1::HwndRenderTargetProperties(hwnd, size),
            &g_rt);
        if (g_rt && !create_brushes()) release_rt_resources();
        if (g_rt && g_tfCaption == nullptr && !create_text_formats())
            release_rt_resources();   // 文字格式创建失败：放弃本次绘制，下次重建
    }
    else
    {
        const D2D1_SIZE_U cur = g_rt->GetPixelSize();
        if (cur.width != w || cur.height != h)
            g_rt->Resize(D2D1::SizeU(w, h));      // 兜底：WM_SIZE 之外的尺寸变化
    }

    if (g_rt && g_tfCaption && g_tfValue && g_tfDay &&
        g_brBar && g_brStub && g_brAxis && g_brText && g_brCaption && g_brValue)
    {
        const float fw = static_cast<float>(w);
        const float fh = static_cast<float>(h);

        g_rt->BeginDraw();
        g_rt->Clear(theme::current().content_bg);   // C2：主题统计窗背景

        // 图表标题
        const std::wstring cap = L"近 7 日每日阅读时长";
        g_rt->DrawText(cap.c_str(), static_cast<UINT32>(cap.size()), g_tfCaption,
                       D2D1::RectF(12.0f, 6.0f, fw - 12.0f, 30.0f), g_brCaption);

        const float px0 = 14.0f, px1 = fw - 14.0f;
        const float top = 40.0f, bottom = fh - 30.0f;

        double maxSec = 0.0;
        for (double v : g_data.day7Sec) if (v > maxSec) maxSec = v;

        if (bottom > top + 20.0f && px1 > px0 + 20.0f && maxSec <= 0.0)
        {
            // 7 天内没有任何阅读记录
            const std::wstring empty = g_data.timeOk
                ? L"近 7 日暂无阅读记录" : L"未找到 Time.db（暂无阅读数据）";
            g_rt->FillRectangle(D2D1::RectF(px0, bottom - 1.0f, px1, bottom), g_brAxis);
            g_rt->DrawText(empty.c_str(), static_cast<UINT32>(empty.size()), g_tfValue,
                           D2D1::RectF(px0, top, px1, bottom), g_brText);
        }
        else if (bottom > top + 20.0f && px1 > px0 + 20.0f)
        {
            const double nice = nice_max(maxSec);
            const float  plotH = bottom - top;
            const float  slot  = (px1 - px0) / 7.0f;
            float barW = slot * 0.55f;
            if (barW > 70.0f) barW = 70.0f;

            g_rt->FillRectangle(D2D1::RectF(px0, bottom - 1.0f, px1, bottom), g_brAxis);

            for (int i = 0; i < 7; ++i)
            {
                const float  cx = px0 + slot * static_cast<float>(i) + slot * 0.5f;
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

                // 数值标签（柱顶上方，居中）
                const std::wstring vs = fmt_short_duration(v);
                D2D1_RECT_F vr = D2D1::RectF(cx - slot * 0.5f, bottom - bh - 20.0f,
                                             cx + slot * 0.5f, bottom - bh - 2.0f);
                if (vr.top < 2.0f) { vr.top = 2.0f; vr.bottom = vr.top + 18.0f; }
                g_rt->DrawText(vs.c_str(), static_cast<UINT32>(vs.size()), g_tfValue,
                               vr, g_brValue);

                // 日期标签（基线下方，居中）
                const std::wstring& ds = g_data.day7Label[i];
                g_rt->DrawText(ds.c_str(), static_cast<UINT32>(ds.size()), g_tfDay,
                               D2D1::RectF(cx - slot * 0.5f, bottom + 2.0f,
                                           cx + slot * 0.5f, bottom + 26.0f),
                               g_brText);
            }
        }

        const HRESULT hr = g_rt->EndDraw();
        if (hr == static_cast<HRESULT>(D2DERR_RECREATE_TARGET))
            release_rt_resources();   // 设备丢失：下次 WM_PAINT 重建
    }

    EndPaint(hwnd, &ps);
}

// ------------------------------------------------------------- 窗口实现 ----

HWND g_hPanel   = nullptr;   // 统计窗口（唯一）
HWND g_hSummary = nullptr;   // 顶部摘要静态文本
HWND g_hBooks   = nullptr;   // 底部 Top 10 静态文本
HWND g_hChart   = nullptr;   // D2D 柱状图子窗口
HWND g_hBtn     = nullptr;   // 「刷新」按钮
HFONT g_fontUi   = nullptr;  // 摘要字体
HFONT g_fontList = nullptr;  // 列表字体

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
    g_hSummary = g_hBooks = g_hChart = g_hBtn = nullptr;
    g_hPanel = nullptr;
}

// 创建子控件：摘要静态文本 + 刷新按钮 + 图表子窗口 + Top 10 静态文本
bool create_children(HWND panel)
{
    const HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!g_fontUi)
        g_fontUi = CreateFontW(-16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                               L"Microsoft YaHei UI");
    if (!g_fontList)
        g_fontList = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                                 L"Microsoft YaHei UI");
    if (!g_fontUi || !g_fontList) return false;

    g_hSummary = CreateWindowExW(0, L"STATIC", L"正在读取统计数据库…",
                                 WS_CHILD | WS_VISIBLE | SS_LEFT,
                                 16, 14, 500, 96, panel, nullptr, inst, nullptr);
    g_hBtn = CreateWindowExW(0, L"BUTTON", L"刷新",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                             600, 18, 88, 30, panel,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdRefresh)),
                             inst, nullptr);
    g_hChart = CreateWindowExW(0, kChartClass, L"",
                               WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                               16, 120, 672, 186, panel, nullptr, inst, nullptr);
    g_hBooks = CreateWindowExW(0, L"STATIC", L"",
                               WS_CHILD | WS_VISIBLE | SS_LEFT,
                               16, 316, 672, 232, panel, nullptr, inst, nullptr);
    if (!g_hSummary || !g_hBtn || !g_hChart || !g_hBooks) return false;

    SendMessageW(g_hSummary, WM_SETFONT, reinterpret_cast<WPARAM>(g_fontUi), TRUE);
    SendMessageW(g_hBtn,     WM_SETFONT, reinterpret_cast<WPARAM>(g_fontUi), TRUE);
    SendMessageW(g_hBooks,   WM_SETFONT, reinterpret_cast<WPARAM>(g_fontList), TRUE);
    return true;
}

// 布局：摘要固定高、Top 10 固定高，图表吸收剩余空间
void layout_children(HWND panel)
{
    if (!g_hSummary || !g_hBtn || !g_hChart || !g_hBooks) return;
    RECT rc {};
    if (!GetClientRect(panel, &rc) || rc.right <= rc.left) return;
    const int W = rc.right - rc.left;
    const int H = rc.bottom - rc.top;

    const int m      = 16;    // 左右外边距
    const int topY   = 14;
    const int sumH   = 96;    // 摘要 4 行
    const int gap    = 10;
    const int chartY = topY + sumH + gap;
    int booksH  = 232;        // Top 10：表头 + 10 行
    int chartH  = H - chartY - booksH - gap - 12;
    if (chartH < 140)         // 窗口过小：压缩列表区，保住图表最小高度
    {
        chartH = 140;
        booksH = H - chartY - chartH - 12;
        if (booksH < 80) booksH = 80;
    }

    MoveWindow(g_hSummary, m, topY, W - 2 * m - 100, sumH, TRUE);
    MoveWindow(g_hBtn, W - m - 88, topY + 2, 88, 30, TRUE);
    MoveWindow(g_hChart, m, chartY, W - 2 * m, chartH, TRUE);
    MoveWindow(g_hBooks, m, chartY + chartH + gap, W - 2 * m, booksH, TRUE);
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

    // 摘要区
    std::wstring s;
    s += L"总阅读时长：" + fmt_duration(g_data.totalSec) + L"\r\n";
    s += L"今日阅读时长：" + fmt_duration(g_data.todaySec) + L"\r\n";
    s += L"连续阅读天数：" + std::to_wstring(g_data.streak) + L" 天\r\n";
    s += L"数据目录：" + (dir.empty() ? L"（无法定位「文档」目录）" : dir);
    if (g_hSummary) SetWindowTextW(g_hSummary, s.c_str());

    // 每本书 Top 10（书名 + 累计时长 + 最后阅读时间）
    std::wstring b = L"每本书累计阅读时长 Top 10";
    if (g_data.books.empty())
    {
        b += L"\r\n（Books.db 无记录或不可读）";
    }
    else
    {
        for (size_t i = 0; i < g_data.books.size(); ++i)
        {
            const BookStat& bk = g_data.books[i];
            wchar_t line[512]{};
            swprintf_s(line, L"%zu. 《%s》  累计：%s ｜ 最后阅读：%s",
                       i + 1,
                       truncate_wide(bk.title, 14).c_str(),
                       fmt_duration(bk.totalSec).c_str(),
                       fmt_datetime_us(bk.lastOpenUs).c_str());
            b += L"\r\n";
            b += line;
        }
    }
    if (g_hBooks) SetWindowTextW(g_hBooks, b.c_str());

    if (g_hChart) InvalidateRect(g_hChart, nullptr, TRUE);   // 触发 D2D 重绘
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
        return 0;
    case WM_GETMINMAXINFO:
    {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
        mmi->ptMinTrackSize.x = kMinW;
        mmi->ptMinTrackSize.y = kMinH;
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

    // 客户区约 720 x 560
    RECT rc { 0, 0, kDefaultW, kDefaultH };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;

    g_hPanel = CreateWindowExW(0, kPanelClass, kWindowTitle, WS_OVERLAPPEDWINDOW,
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

    ShowWindow(g_hPanel, SW_SHOW);
    SetForegroundWindow(g_hPanel);
}
