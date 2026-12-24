// UIUX2：首页模板渲染回归。
//   1) 合法语料：全部 {{key}} 占位符被 Vars 替换，无残留占位符，token/文案/统计落位。
//   2) 回退路径：空串 / 损坏模板（缺 {{title}} 标记）均回退内置最简版，不崩溃。
//   3) 人话时长格式化（已并入 Core/DurationFormat.h）：中/英两语，零值分段省略。

#include "../App/HomepageTemplate.h"
#include "../Core/DurationFormat.h"

#include <cstdio>
#include <string>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static homepage::Vars sample_vars()
{
    homepage::Vars v;
    v.bg = "#FAFAFA";
    v.text = "#222222";
    v.text2 = "#666666";
    v.accent = "#E8915A";
    v.border = "#E2E2E6";
    v.card = "#FFFFFF";
    v.title = "Simple Reader";
    v.subtitle = "轻量本地图书阅读器";
    v.secTime = "总阅读时长";
    v.secBooks = "收藏书目";
    v.secGuide = "如何开始阅读";
    v.hint = "双击主页空白处即可打开文件";
    v.totalTime = "2 小时 15 分钟";
    v.bookCount = "7";
    v.guideMenu = "菜单栏打开";
    v.guideDrag = "拖放打开";
    v.guideDblclick = "双击打开";
    return v;
}

static bool contains(const std::string& s, const std::string& needle)
{
    return s.find(needle) != std::string::npos;
}

static void test_render_valid()
{
    const std::string tpl =
        "<!DOCTYPE html><html><head><style>"
        "body{background:{{bg}};color:{{text}};}</style></head><body>"
        "<div class=\"logo\">{{title}}</div>"
        "<div class=\"subtitle\">{{subtitle}}</div>"
        "<h2>{{sec_time}}</h2><div>{{total_time}}</div><div>{{sec_books}} · {{book_count}}</div>"
        "<h2>{{sec_guide}}</h2><ul><li>{{guide_menu}}</li><li>{{guide_drag}}</li>"
        "<li>{{guide_dblclick}}</li></ul><div>{{hint}}</div>"
        "</body></html>";
    const std::string out = homepage::render(tpl, sample_vars());

    CHECK(!contains(out, "{{"));                 // 无残留占位符
    CHECK(contains(out, "#FAFAFA"));
    CHECK(contains(out, "#E8915A") == false);   // 本模板未用 accent，仅校验已注入键不丢
    CHECK(contains(out, "Simple Reader"));
    CHECK(contains(out, "2 小时 15 分钟"));
    CHECK(contains(out, "收藏书目 · 7"));
    CHECK(contains(out, "双击主页空白处即可打开文件"));
    std::printf("[RENDER_VALID] %s\n", g_fail == 0 ? "OK" : "FAIL");
}

static void test_fallback()
{
    const homepage::Vars v = sample_vars();

    // 空模板 → 兜底
    const std::string empty = homepage::render("", v);
    CHECK(contains(empty, "Simple Reader"));
    CHECK(contains(empty, v.totalTime));
    CHECK(contains(empty, "#FAFAFA"));

    // 损坏模板（缺 {{title}} 结构标记）→ 兜底，不抛异常、不残留坏语料
    const std::string corrupt = "<html><body>broken <<not a template>></body></html>";
    const std::string out = homepage::render(corrupt, v);
    CHECK(contains(out, "Simple Reader"));
    CHECK(!contains(out, "broken <<not a template>>"));
    std::printf("[FALLBACK] %s\n", g_fail == 0 ? "OK" : "FAIL");
}

static void test_format_time()
{
    const duration_format::TotalTimeWords zh{ "%lld 小时 %lld 分钟", "%lld 分钟 %lld 秒", "%lld 秒" };
    const duration_format::TotalTimeWords en{ "%lldh %lldm", "%lldm %llds", "%llds" };
    CHECK(duration_format::format_total_time(0, zh) == "0 秒");
    CHECK(duration_format::format_total_time(95, zh) == "1 分钟 35 秒");
    CHECK(duration_format::format_total_time(3600 * 2 + 15 * 60, zh) == "2 小时 15 分钟");
    CHECK(duration_format::format_total_time(0, en) == "0s");
    CHECK(duration_format::format_total_time(95, en) == "1m 35s");
    CHECK(duration_format::format_total_time(3600 * 2 + 15 * 60, en) == "2h 15m");
    CHECK(duration_format::format_total_time(-10, zh) == "0 秒");
    std::printf("[FORMAT_TIME] %s\n", g_fail == 0 ? "OK" : "FAIL");
}

int main(int /*argc*/, char** /*argv*/)
{
    test_render_valid();
    test_fallback();
    test_format_time();
    std::printf("TEST_HOMEPAGE_TEMPLATE: %s (failures=%d)\n", g_fail == 0 ? "ALL PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
