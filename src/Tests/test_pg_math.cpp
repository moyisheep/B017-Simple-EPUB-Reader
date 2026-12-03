// §5.6：分页 pg_* 视口 zoom 感知口径回归（中性数学面 pg_math，无 wx）。
// 断言页映射在文档 px 口径下随 zoom 正确缩放：放大后可见文档高变小、总页数增大；
// 当前页/页顶位置钳制到合法区间。修复前 pg_* 混用物理 px，放大后页数偏小、末尾不可达。
#include "../App/PgMath.h"

#include <cmath>
#include <cstdio>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static bool feq(float a, float b) { return std::fabs(a - b) < 1e-3f; }

int main()
{
    using namespace pgmath;

    const float docH = 2123.33f;
    const float vhPx = 751.0f;

    // 可见文档高 = 物理视口红高 / zoom；zoom 钳 ≥0.25。
    CHECK(feq(view_h_doc(vhPx, 1.0f), 751.0f));
    CHECK(feq(view_h_doc(vhPx, 1.5f), 500.667f));
    CHECK(feq(view_h_doc(vhPx, 0.75f), 1001.333f));
    CHECK(feq(view_h_doc(vhPx, 0.1f), 3004.0f));  // zoom 钳到 0.25

    // zoom 感知：同一物理视口，放大后 vh_doc 变小、总页数增多（物理 px 口径下会恒为 3）。
    const int cntZ1 = page_count(docH, view_h_doc(vhPx, 1.0f));
    const int cntZ15 = page_count(docH, view_h_doc(vhPx, 1.5f));
    CHECK(cntZ1 == 3);
    CHECK(cntZ15 == 5);
    CHECK(cntZ15 > cntZ1);

    // 当前页：0 顶部；跨过一页进入第 2 页；越界钳到末页。
    const float vh = view_h_doc(vhPx, 1.0f);
    CHECK(page_for(0.0f, vh, cntZ1) == 0);
    CHECK(page_for(vh + 1.0f, vh, cntZ1) == 1);
    CHECK(page_for(docH, vh, cntZ1) == cntZ1 - 1);
    CHECK(page_for(-5.0f, vh, cntZ1) == 0);

    // 页顶：第 1 页顶 = vh；末页顶 = docH - vh_doc；n 越界钳制。
    CHECK(feq(page_top(1, vh, docH), vh));
    CHECK(feq(page_top(cntZ1 - 1, vh, docH), docH - vh));
    CHECK(feq(page_top(99, vh, docH), page_top(cntZ1 - 1, vh, docH)));

    // 短文档不足一页：恒 1 页，页顶 0。
    const int one = page_count(100.0f, vh);
    CHECK(one == 1);
    CHECK(page_for(50.0f, vh, one) == 0);
    CHECK(feq(page_top(0, vh, 100.0f), 0.0f));

    if (g_fail) { std::printf("pg_math: %d FAIL\n", g_fail); return 1; }
    std::printf("pg_math: OK\n");
    return 0;
}
