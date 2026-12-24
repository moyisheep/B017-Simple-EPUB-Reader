// F13：统计 Markdown 导出回归。
//   1) 样例 Report → MD 含标题/总览表/书目表/近 7 日表与既有字段（书名/时长/占比）；
//   2) 表格单元格竖线被转义，不破坏列结构；
//   3) 空 Report 不崩且仍输出表头。

#include "../Book/StatsMarkdown.h"
#include "../Book/StatsCsv.h"

#include <cstdio>
#include <string>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static duration_format::Words zh_duration_words()
{
    return duration_format::Words{ "0 秒", "%lld 天 %lld 小时", "%lld 小时 %02lld 分",
                                   "%lld 分 %02lld 秒", "%lld 秒" };
}

static bool contains(const std::string& s, const std::string& needle)
{
    return s.find(needle) != std::string::npos;
}

static stats_csv::Report sample_report()
{
    stats_csv::Report r;
    r.generatedAt = "2026-12-01 10:00:00";
    r.totalSec = 3600;
    r.todaySec = 600;
    r.last7Sec = 1800;
    r.last30Sec = 7200;
    r.streak = 3;
    r.bookCount = 2;
    r.activeDays = 4;
    r.dayAvgSec = 450;
    r.longestSessionSec = 1200;

    stats_csv::BookRow b1;
    b1.title = "活着";
    b1.author = "余华";
    b1.path = "C:/books/huozhe.epub";
    b1.totalSec = 2400;
    b1.openCount = 5;
    b1.totalWords = 80000;
    b1.sessions = 4;
    b1.avgSessionSec = 600;
    b1.lastRead = "2026-12-01";
    r.books.push_back(b1);

    stats_csv::BookRow b2;
    b2.title = "A|B 测试";
    b2.author = "X";
    b2.path = "C:/books/a.epub";
    b2.totalSec = 1200;
    b2.openCount = 2;
    b2.totalWords = 30000;
    b2.sessions = 2;
    b2.avgSessionSec = 600;
    b2.lastRead = "2026-11-30";
    r.books.push_back(b2);

    for (int i = 0; i < 7; ++i) {
        stats_csv::DayRow d;
        d.date = "2026-11-2" + std::to_string(i);
        d.sec = i * 100;
        r.days.push_back(d);
    }
    return r;
}

static void test_sample()
{
    const std::string md = stats_markdown::build_report(sample_report(), zh_duration_words());
    CHECK(contains(md, "# SimpleReader 阅读统计"));
    CHECK(contains(md, "## 总览"));
    CHECK(contains(md, "## 书目明细"));
    CHECK(contains(md, "## 近 7 日阅读"));
    CHECK(contains(md, "活着"));
    CHECK(contains(md, "余华"));
    CHECK(contains(md, "C:/books/huozhe.epub"));
    CHECK(contains(md, "2026-12-01"));
    // 书目表头含既有字段。
    CHECK(contains(md, "书名"));
    CHECK(contains(md, "累计时长"));
    CHECK(contains(md, "占比"));
    CHECK(contains(md, "最后阅读"));
    // 占比：2400/3600 = 67%（四舍五入）。
    CHECK(contains(md, "67%"));
    // 竖线转义。
    CHECK(contains(md, "A\\|B 测试"));
    CHECK(!contains(md, "A|B 测试"));
    // 近 7 日日期落表。
    CHECK(contains(md, "2026-11-20"));
}

static void test_empty()
{
    stats_csv::Report empty;
    const std::string md = stats_markdown::build_report(empty, zh_duration_words());
    CHECK(contains(md, "# SimpleReader 阅读统计"));
    CHECK(contains(md, "## 总览"));
    CHECK(contains(md, "## 书目明细"));
    CHECK(contains(md, "## 近 7 日阅读"));
    // 空书目占位行存在，不崩。
    CHECK(contains(md, "暂无书目记录"));
}

int main()
{
    test_sample();
    test_empty();
    if (g_fail == 0) { std::printf("test_stats_markdown: ALL PASS\n"); return 0; }
    std::printf("test_stats_markdown: %d FAILURE(S)\n", g_fail);
    return 1;
}
