// 内滚动容器（overflow:auto + calc(100vh - Npx)）无头回归：
// 探测/滚动/设位这三条核心 API 必须真的驱动 litehtml scroll_view，
// 否则长列表页会退化为整页滚动（导航栏跟着滚走）。
#include "../App/HtmlPanel.h"

#include <cstdio>
#include <string>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

int main()
{
    htmlpanel::HtmlDocumentView view(600, 400);

    const std::string html =
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\"></head><body>"
        "<div class=\"nav\">nav</div>"
        "<div class=\"scroller\"><div class=\"tall\">content</div></div>"
        "</body></html>";
    const std::string css =
        "body{margin:0;}"
        ".scroller{overflow:auto;height:calc(100vh - 120px);}"
        ".tall{height:1200px;}";
    CHECK(view.set_html(html, css));

    int pos = -1, max = -1, by = -1, bh = -1;
    CHECK(view.content_scroll_state(300, 200, pos, max, by, bh));
    CHECK(max > 0);
    CHECK(pos == 0);
    CHECK(bh > 0 && bh <= 400);

    const int consumed = view.scroll_content(300, 200, 60);
    CHECK(consumed == 60);
    CHECK(view.content_scroll_state(300, 200, pos, max, by, bh));
    CHECK(pos == 60);

    CHECK(view.set_content_scroll(300, 200, 300));
    CHECK(view.content_scroll_state(300, 200, pos, max, by, bh));
    CHECK(pos == 300);

    // 边界：设位自动 clamp，越界滚轮不消费。
    const bool clamp_ok = view.set_content_scroll(300, 200, 999999);
    CHECK(view.content_scroll_state(300, 200, pos, max, by, bh));
    std::printf("clamp_ok=%d pos=%d max=%d box=%d,%d\n", clamp_ok, pos, max, by, bh);
    CHECK(clamp_ok);
    CHECK(pos == max);
    CHECK(view.scroll_content(300, 200, 60) == 0);

    // 容器之外（导航区）不消费。
    CHECK(view.scroll_content(10, 10, 60) == 0);

    // 表格分栏形态（设置页真实结构）：单元格内的 calc 高度滚动区。
    {
        htmlpanel::HtmlDocumentView v2(600, 400);
        const std::string html2 =
            "<!DOCTYPE html><html><head><meta charset=\"utf-8\"></head><body>"
            "<table class=\"layout\"><tr><td class=\"nav\">nav</td>"
            "<td class=\"main\"><div class=\"scroller\"><div class=\"tall\">"
            "content</div></div></td></tr></table></body></html>";
        const std::string css2 =
            "body{margin:0;}"
            ".layout{width:100%;border-collapse:collapse;table-layout:fixed;}"
            ".nav{width:168px;vertical-align:top;}"
            ".main{vertical-align:top;padding-left:24px;}"
            ".scroller{overflow:auto;height:calc(100vh - 120px);}"
            ".tall{height:1200px;}";
        CHECK(v2.set_html(html2, css2));
        int p2 = -1, m2 = -1, y2 = -1, h2 = -1;
        const bool ok2 = v2.content_scroll_state(400, 200, p2, m2, y2, h2);
        std::printf("table: ok=%d pos=%d max=%d box=%d,%d\n", ok2, p2, m2, y2, h2);
        CHECK(ok2);
        CHECK(m2 > 0);
    }

    if (g_fail == 0) std::printf("test_inner_scroll: OK\n");
    return g_fail == 0 ? 0 : 1;
}
