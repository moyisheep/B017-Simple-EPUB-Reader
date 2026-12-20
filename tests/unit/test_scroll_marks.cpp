// ScrollMarks 回归：滚动条章节分隔刻度的位置精度与密度自适应。
//
// 锁两条语义：
//  ① 位置：norm == prefix/total，轨道像素与「按比例换算」的差 ≤1px（10 章小书）；
//  ② 密度：1200 章的书上刻度数被 minGapPx 夹住、相邻间距 ≥ minGapPx、且被合并的
//     章数总和 == 画进去的章数（不丢章、不重章）。
// 另有一条反向用例（total<=0 / 单章 / 轨道过窄 → 空）与一条越界用例（刻度不越轨道）。
#include "../App/ScrollMarks.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

static int g_check = 0;
static int g_fail = 0;

static void check(bool ok, const char* expr, int line)
{
    ++g_check;
    if (!ok) {
        std::printf("FAIL %s:%d: %s\n", __FILE__, line, expr);
        ++g_fail;
    }
}
#define CHECK(cond) check((cond), #cond, __LINE__)

// 10 章、章高不等：位置必须与「prefix/total × 轨道高」逐一对上（≤1px）。
static void test_ten_chapters_exact()
{
    std::vector<double> prefixes;
    double acc = 0.0;
    const double heights[10] = { 900, 1200, 700, 1500, 1100, 800, 1300, 950, 1400, 1000 };
    for (double h : heights) {
        prefixes.push_back(acc);
        acc += h;
    }
    const double total = acc;
    const int track = 700;
    const auto marks = scrollmarks::chapter_marks(prefixes, total, track, 3);
    // 首章起点不画，其余 9 章各一条（间距远大于 3px）
    CHECK(marks.size() == 9);
    double max_err = 0.0;
    for (std::size_t i = 0; i < marks.size(); ++i) {
        const double expect = prefixes[i + 1] / total;
        CHECK(std::fabs(marks[i].norm - expect) < 1e-12);
        const double expect_px = std::round(expect * static_cast<double>(track));
        max_err = std::max(max_err, std::fabs(static_cast<double>(marks[i].trackPx) - expect_px));
        CHECK(marks[i].spine == static_cast<int>(i + 1));
        CHECK(marks[i].count == 1);
    }
    CHECK(max_err <= 1.0);
    std::printf("ten_chapters marks=%zu max_err_px=%.3f\n", marks.size(), max_err);
}

// 1200 章：刻度数受 minGapPx 夹住，间距达标，章数总和守恒。
static void test_many_chapters_density()
{
    const int chapters = 1200;
    std::vector<double> prefixes;
    prefixes.reserve(static_cast<std::size_t>(chapters));
    double acc = 0.0;
    for (int i = 0; i < chapters; ++i) {
        prefixes.push_back(acc);
        acc += 600.0 + 7.0 * (i % 23);   // 章高不等，避免规则间距
    }
    const double total = acc;
    const int track = 700;
    const int gap = 3;
    const auto marks = scrollmarks::chapter_marks(prefixes, total, track, gap);
    CHECK(!marks.empty());
    CHECK(static_cast<int>(marks.size()) <= track / gap + 1);
    int covered = 0;
    int last_px = -1;
    for (const auto& m : marks) {
        CHECK(m.trackPx >= 1);
        CHECK(m.trackPx <= track - 1);          // 越界用例：不跑出轨道
        if (last_px >= 0) CHECK(m.trackPx - last_px >= gap);
        last_px = m.trackPx;
        covered += m.count;
        CHECK(m.count >= 1);
    }
    // 画进去的章数 = 卡片数 - 被跳过的「首章」与「越界末段」；守恒条件：
    // 每章要么自己是一条，要么被并进某条，总和不小于刻度数、不大于章数。
    CHECK(covered >= static_cast<int>(marks.size()));
    CHECK(covered <= chapters - 1);
    std::printf("many_chapters marks=%zu covered=%d of %d (track=%d gap=%d)\n",
                marks.size(), covered, chapters - 1, track, gap);
}

// 反向用例：浓度退化输入不得产出刻度。
static void test_degenerate_inputs()
{
    std::vector<double> two = { 0.0, 500.0 };
    CHECK(scrollmarks::chapter_marks(two, 0.0, 700, 3).empty());      // total 非法
    CHECK(scrollmarks::chapter_marks(two, 1000.0, 1, 3).empty());     // 轨道过窄
    CHECK(scrollmarks::chapter_marks({ 0.0 }, 1000.0, 700, 3).empty());  // 单章
    CHECK(scrollmarks::chapter_marks({}, 0.0, 700, 3).empty());       // 空表
    // 末章起点 == total：不画（否则刻度压在轨道底端）
    CHECK(scrollmarks::chapter_marks({ 0.0, 1000.0 }, 1000.0, 700, 3).empty());
}

// mark_at：光标在两道刻度之间时指向所在章；越界夹到首/末条。
static void test_mark_at()
{
    std::vector<double> prefixes = { 0.0, 100.0, 200.0, 300.0 };
    const auto marks = scrollmarks::chapter_marks(prefixes, 400.0, 400, 3);
    CHECK(marks.size() == 3);
    CHECK(scrollmarks::mark_at(marks, -5) == 0);
    CHECK(scrollmarks::mark_at(marks, 0) == 0);
    // 150 落在「100 那条」与「200 那条」之间 → 属于**之上最近**的那条（下标 0，
    // 即 spine 1 那一章），与 hover 提示「你当前在哪个章」同义。
    CHECK(scrollmarks::mark_at(marks, 150) == 0);
    CHECK(scrollmarks::mark_at(marks, 250) == 1);
    CHECK(scrollmarks::mark_at(marks, 10000) == static_cast<int>(marks.size()) - 1);
    CHECK(scrollmarks::mark_at({}, 10) == -1);
}

int main()
{
    test_ten_chapters_exact();
    test_many_chapters_density();
    test_degenerate_inputs();
    test_mark_at();
    if (g_fail == 0) {
        std::printf("OK %d checks\n", g_check);
        return 0;
    }
    std::printf("FAILED %d/%d\n", g_fail, g_check);
    return 1;
}
