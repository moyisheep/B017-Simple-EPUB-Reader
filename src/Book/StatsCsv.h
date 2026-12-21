// StatsCsv.h — P5：阅读统计 CSV 导出（中性纯标准库模块，双平台同源）。
//
// 编码/格式约定（对齐 Excel 兼容口径）：
//   - UTF-8 with BOM（EF BB BF），Excel 双击打开中文不乱码；
//   - CRLF（\r\n）行尾；逗号分隔；
//   - 字段含逗号 / 双引号 / 回车 / 换行时按 RFC 4180 双引号包裹，内部引号翻倍；
//   - 空数据仍输出 BOM + 表头，不崩。
//
// 本模块只做「中性数据面 → CSV 文本」拼装，不接触 wx / sqlite / 平台路径；
// 宿主侧把 StatsData 映射为 Report 后调用 build_report() 落盘。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace stats_csv {

struct BookRow {
    std::string title;        // 书名（为空时宿主已回退文件名/未知书名）
    std::string author;       // 作者（可空）
    std::string path;         // 书籍绝对路径（UTF-8，可空）
    int64_t     totalSec = 0; // 累计阅读秒数
    std::string lastRead;     // 最后阅读日期（YYYY-MM-DD；未知为空串）
    int         openCount = 0;
    int         totalWords = 0;
    int         sessions = 0;       // 会话段数（30 分钟间隔切分，近似）
    int64_t     avgSessionSec = 0;   // 累计时长 / 会话数
};

struct DayRow {
    std::string date;         // YYYY-MM-DD
    int64_t     sec = 0;
};

struct Report {
    std::string generatedAt;   // YYYY-MM-DD HH:MM:SS（宿主本地时区）
    int64_t totalSec = 0;
    int64_t todaySec = 0;
    // 口径（2026-12-20 统一）：所有时间窗口一律滚动，不用自然周/自然月。
    int64_t last7Sec = 0;    // 含今天在内的近 7 个本地日
    int64_t last30Sec = 0;   // 含今天在内的近 30 个本地日
    int     streak = 0;
    int     bookCount = 0;
    int     activeDays = 0;   // 近 7 日有阅读的天数
    int64_t dayAvgSec = 0;
    int64_t longestSessionSec = 0;
    // 平均读速（字/分）。<0 = 缺数据：导出写空，不写 0（缺失 ≠ 0）。
    double  speedCpm = -1.0;
    // speedCpm < 0 时的说明（"样本不足" / 空 = 不适用）。页面与导出必须同一句话。
    std::string speedNote;
    std::vector<BookRow> books;
    std::vector<DayRow>  days;
};

// RFC 4180 字段转义：需要包裹时返回带双引号的字段；否则原样返回。
std::string escape_field(const std::string& raw);

// 拼装完整 CSV（含 BOM 与 CRLF 行尾）。
std::string build_report(const Report& r);

} // namespace stats_csv
