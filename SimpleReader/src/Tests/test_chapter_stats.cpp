// F14：章节时长聚合回归（纯内存合并/排序 + 只读库缺失容错）。
#include "../Stats/ChapterStats.h"

#include <cstdio>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

int main()
{
    using namespace chapter_stats;

    // 同 spine+章名合并；不同章名/不同 spine 分开；按时长降序。
    std::vector<Fragment> frags = {
        {1, "第一章", 1000 * 1000},
        {1, "第一章", 2000 * 1000},   // 合并 → 3000s? 微秒：3,000,000us = 3s
        {1, "第二章", 500 * 1000},
        {2, "第一章", 9000 * 1000},   // 不同 spine，独立
    };
    auto agg = aggregate(frags);
    CHECK(agg.size() == 3);
    CHECK(agg[0].spineId == 2 && agg[0].title == "第一章");
    CHECK(agg[0].us == 9000 * 1000);
    CHECK(agg[0].sec == 9);
    CHECK(agg[0].fragments == 1);
    // 第一章(spine1) 合并两条 = 3,000,000us / 3s / 2 段。
    bool foundMerged = false;
    for (const auto& c : agg) {
        if (c.spineId == 1 && c.title == "第一章") {
            foundMerged = true;
            CHECK(c.us == 3000 * 1000);
            CHECK(c.sec == 3);
            CHECK(c.fragments == 2);
        }
    }
    CHECK(foundMerged);
    // 降序：9s > 3s > 0.5s。
    CHECK(agg[1].us >= agg[2].us);

    // 空输入不崩。
    CHECK(aggregate({}).empty());

    // 只读查询对空目录/不存在库返回空/0，不抛异常。
    CHECK(load_for_book("", "x.epub").empty());
    CHECK(load_for_book("C:/definitely/no/such/dir/e2/", "x.epub").empty());
    CHECK(today_seconds("") == 0);
    CHECK(today_seconds("C:/definitely/no/such/dir/e2/") == 0);
    CHECK(week_seconds("") == 0);

    if (g_fail == 0) { std::printf("test_chapter_stats: ALL PASS\n"); return 0; }
    std::printf("test_chapter_stats: %d FAILURE(S)\n", g_fail);
    return 1;
}
