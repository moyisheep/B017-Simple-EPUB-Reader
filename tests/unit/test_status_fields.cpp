// UI 重设计批 5：状态栏字段自适应裁剪守护（纯标准库）。
//   1) 放得下时原样保留；放不下时按 dropOrder 逆序丢弃可牺牲字段。
//   2) keepKeys（页码/总进度）永不丢弃，即使 dropOrder 里出现也不丢。
//   3) total_width 计入段间 gap。

#include "../App/StatusFields.h"

#include <cstdio>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

using status_fields::Seg;

int main()
{
    // 每字符 10px 的假测量
    const status_fields::Measure measure =
        [](const std::string& t) { return static_cast<int>(t.size()) * 10; };
    const std::vector<std::string> drop = {
        "time", "format", "encoding", "doc_width", "line_height", "font_size", "zoom" };
    const std::vector<std::string> keep = { "page", "progress" };

    const std::vector<Seg> segs = {
        { "page", "12/49" },      // 50
        { "progress", "35%" },    // 30
        { "zoom", "100%" },       // 40
    };

    // 1) 宽裕：全部保留
    const auto all = status_fields::fit(segs, 1000, measure, drop, keep, 0);
    CHECK(all.size() == 3);

    // 2) 窄：zoom 被丢（dropOrder 中最后一个），page/progress 保留
    const auto narrow = status_fields::fit(segs, 60, measure, drop, keep, 0);
    CHECK(narrow.size() == 2);
    CHECK(narrow[0].key == "page");
    CHECK(narrow[1].key == "progress");

    // 3) keepKeys 保护：即使 dropOrder 明确要求丢 progress 也不丢
    const std::vector<std::string> badDrop = { "progress" };
    const auto protectedKeep = status_fields::fit(segs, 10, measure, badDrop, keep, 0);
    CHECK(protectedKeep.size() == 3);
    CHECK(protectedKeep[1].key == "progress");

    // 4) total_width 计入 gap
    CHECK(status_fields::total_width(segs, measure, 5) == 50 + 30 + 40 + 2 * 5);
    CHECK(status_fields::total_width({}, measure, 5) == 0);

    // 5) dropOrder 里不存在的字段不会误丢
    const auto noop = status_fields::fit(segs, 1000, measure, { "none" }, keep, 0);
    CHECK(noop.size() == 3);

    if (g_fail == 0) std::printf("test_status_fields: OK\n");
    return g_fail == 0 ? 0 : 1;
}
