// 状态栏字段自适应裁剪守护（纯标准库，SIMP-75 按 spec §22 重写）。
//   1) 放得下时原样保留；放不下时按 dropOrder 逆序丢弃可牺牲字段。
//   2) keepKeys（页码/总进度）永不丢弃，即使 dropOrder 里出现也不丢。
//   3) 三组（位置/排版/性能）：组内 sepGap，组间 groupGap（32 DIP）。
//   4) 降级三档：完整 → 短值（kShedDetail）→ 微形（kShedMicro）→ 丢弃。
//   5) 数字槽：槽宽与值无关（值 9 → 10 时本段宽度不变）。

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
    const auto width = status_fields::text_width(measure);
    const std::vector<std::string> drop = {
        "time", "format", "encoding", "doc_width", "line_height", "font_size", "zoom" };
    const std::vector<std::string> keep = { "page", "progress" };

    const std::vector<Seg> segs = {
        { "page", "12/49" },      // 50
        { "progress", "35%" },    // 30
        { "zoom", "100%" },       // 40
    };

    // 1) 宽裕：全部保留
    const auto all = status_fields::fit(segs, 1000, width, drop, keep, 0, 0);
    CHECK(all.size() == 3);

    // 2) 窄：zoom 被丢（dropOrder 中最后一个），page/progress 保留
    const auto narrow = status_fields::fit(segs, 60, width, drop, keep, 0, 0);
    CHECK(narrow.size() == 2);
    CHECK(narrow[0].key == "page");
    CHECK(narrow[1].key == "progress");

    // 3) keepKeys 保护：即使 dropOrder 明确要求丢 progress 也不丢
    const std::vector<std::string> badDrop = { "progress" };
    const auto protectedKeep = status_fields::fit(segs, 10, width, badDrop, keep, 0, 0);
    CHECK(protectedKeep.size() == 3);
    CHECK(protectedKeep[1].key == "progress");

    // 4) row_width 计入组间距：同组 sepGap、跨组 groupGap
    CHECK(status_fields::row_width(segs, width, 5, 5) == 50 + 30 + 40 + 2 * 5);
    CHECK(status_fields::row_width({}, width, 5, 9) == 0);
    // page(位置) → progress(位置) 用 sepGap；progress(位置) → zoom(排版) 用 groupGap
    CHECK(status_fields::row_width(segs, width, 5, 32) == 50 + 30 + 40 + 5 + 32);
    CHECK(status_fields::gap_between(segs[0], segs[1], 5, 32) == 5);
    CHECK(status_fields::gap_between(segs[1], segs[2], 5, 32) == 32);

    // 5) dropOrder 里不存在的字段不会误丢
    const auto noop = status_fields::fit(segs, 1000, width, { "none" }, keep, 0, 0);
    CHECK(noop.size() == 3);

    // 6) 明细先降级、再丢整段（C17：帧率/渲染是用户点名要看的字段）
    //    假测量 10px/字符：page=50，帧率长形 140 / 短形 30，渲染长形 180 / 短形 40。
    const std::vector<Seg> perf = {
        { "page", "12/49", "" },
        { "frame_rate", "F60 (59 62 55)", "F60" },          // 14 字符 = 140 / 3 字符 = 30
        { "render_speed", "R5.0 (5.1 6.3 4.2)", "R5.0" },   // 18 字符 = 180 / 4 字符 = 40
    };
    const std::vector<std::string> perfDrop = { "time", status_fields::kShedDetail,
                                               "render_speed", "frame_rate" };
    const std::vector<std::string> keepPP = { "page" };

    // 宽裕：三段都在，且**不降级**（明细保留）
    const auto wide = status_fields::fit(perf, 400, width, perfDrop, keepPP, 0, 0);
    CHECK(wide.size() == 3);
    CHECK(wide[1].text == "F60 (59 62 55)");
    CHECK(wide[2].text == "R5.0 (5.1 6.3 4.2)");

    // 中等：放不下长形（370 > 300），先省明细而不是丢段
    const auto mid = status_fields::fit(perf, 300, width, perfDrop, keepPP, 0, 0);
    CHECK(mid.size() == 3);                       // 段一个都没丢
    CHECK(mid[1].text == "F60");                  // 明细被省成短值
    CHECK(mid[2].text == "R5.0");
    CHECK(status_fields::row_width(mid, width, 0, 0) == 50 + 30 + 40);

    // 很窄：短值也放不下（120 > 100）⇒ 才轮到丢 render_speed
    const auto tiny = status_fields::fit(perf, 100, width, perfDrop, keepPP, 0, 0);
    CHECK(tiny.size() == 2);
    CHECK(tiny[0].key == "page");
    CHECK(tiny[1].key == "frame_rate");
    CHECK(tiny[1].text == "F60");

    // 没有 short_text 的段：明细哨兵是空操作——只给哨兵时一段都不丢（宁可溢出也不乱丢）
    const auto noShort = status_fields::fit(
        { { "page", "12/49", "" }, { "zoom", "100%", "" } }, 70, width,
        { status_fields::kShedDetail }, keepPP, 0, 0);
    CHECK(noShort.size() == 2);
    CHECK(status_fields::row_width(noShort, width, 0, 0) == 90);   // 仍 90 > 70：哨兵不丢字段

    // 7) open_time 排在明细哨兵之后：先降级成短值，再考虑整段丢弃（C18）
    const std::vector<Seg> openSegs = {
        { "page", "12/49", "" },
        { "open_time", "O1.20s (u.1 p.3 l.2 f.6)", "O1.20s" },   // 25 字符=250 / 6 字符=60
    };
    const std::vector<std::string> openDrop = { status_fields::kShedDetail, "open_time" };
    const auto openMid = status_fields::fit(openSegs, 200, width, openDrop, keepPP, 0, 0);
    CHECK(openMid.size() == 2);                    // 300 > 200：先降级，不丢段
    CHECK(openMid[1].text == "O1.20s");
    const auto openTiny = status_fields::fit(openSegs, 80, width, openDrop, keepPP, 0, 0);
    CHECK(openTiny.size() == 1);                   // 50+60=110 > 80 ⇒ 才丢 open_time
    CHECK(openTiny[0].key == "page");

    // 8) 微形档：短值仍放不下 ⇒ 先降成微形，微形也放不下才丢整段
    const std::vector<Seg> mi = {
        { "page", "12/49", "" },
        { "frame_rate", "F60 (avg 59 high 62 low 55)", "F60", "60" },   // 29字符=290 / 30 / 20
        { "render_speed", "R5.0 (5.1 6.3 4.2)", "R5.0", "5ms" },        // 180 / 40 / 30
    };
    const std::vector<std::string> miDrop = { status_fields::kShedDetail,
                                              status_fields::kShedMicro,
                                              "render_speed", "frame_rate" };
    // 290+180+50 = 520 > 400 ⇒ 明细；50+30+40=120 ≤ 400 ⇒ 停（不降微形）
    const auto miShort = status_fields::fit(mi, 400, width, miDrop, keepPP, 0, 0);
    CHECK(miShort.size() == 3);
    CHECK(miShort[1].text == "F60");
    CHECK(miShort[2].text == "R5.0");
    // 110 装不下短值（50+30+40 = 120）：降到微形（50+20+30 = 100 ≤ 110）⇒ 三段都在、都是微形
    const auto miMicro = status_fields::fit(mi, 110, width, miDrop, keepPP, 0, 0);
    CHECK(miMicro.size() == 3);
    CHECK(miMicro[1].text == "60");                // 帧率是微形、不是短值
    CHECK(miMicro[2].text == "5ms");
    // 95 连微形也放不下（100 > 95）⇒ 丢 render_speed（不丢帧率）
    const auto miDropRs = status_fields::fit(mi, 95, width, miDrop, keepPP, 0, 0);
    CHECK(miDropRs.size() == 2);
    CHECK(miDropRs[0].key == "page");
    CHECK(miDropRs[1].key == "frame_rate");
    CHECK(miDropRs[1].text == "60");

    // 9) 数字槽：槽宽只由模板与数字格宽决定，与当前值无关（值 9 → 10 不位移）
    CHECK(std::string(status_fields::numeric_slot("page")) == "99-99/999");
    CHECK(status_fields::numeric_slot("zoom") == nullptr);
    CHECK(status_fields::numeric_slot("frame_rate") != nullptr);
    // 假测量：每字符 10px ⇒ 数字格 10、非数字 10 ⇒ 槽宽 = 字符数 × 10
    const int slotA = status_fields::slot_width("99-99/999", 10, measure);
    CHECK(slotA == 9 * 10);
    const int slotB = status_fields::slot_width("999", 10, measure);
    CHECK(slotB == 30);

    if (g_fail == 0) std::printf("test_status_fields: OK\n");
    return g_fail == 0 ? 0 : 1;
}
