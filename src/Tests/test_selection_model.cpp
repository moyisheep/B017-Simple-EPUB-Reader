// L1-b 选区/链接导航中性模型回归：客户区→文档坐标换算、选区归一化、矩形相交裁剪、
// 链接目标分类（书内/仅锚点/外部）、跨节点选区文本拼接。零第三方依赖，随默认构建编译。
#define NOMINMAX
#include "../Core/SelectionModel.h"

#include <cstdio>
#include <cmath>
#include <string>
#include <vector>

namespace {
int g_fail = 0;
int g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; }
    else ++g_pass;
}
bool near(float a, float b) { return std::fabs(a - b) < 0.01f; }
}

int main()
{
    // ---- 1. 客户区 → 文档坐标换算（zoom / 版心偏移 / 滚动同 on_paint 口径） ----
    {
        // C1：offset_x 是文档单位（已除 zoom），必须先除 zoom 再减；offset_y 同理。
        sel::ViewMapping vm{ 2.0f, 40.0f, 100.0f, 10.0f };
        const sel::Point p = sel::client_to_doc(120.0f, 300.0f, vm);
        check(near(p.x, 20.0f) && near(p.y, 240.0f),
              "client_to_doc divides zoom before subtracting doc-unit offsets");
        // 与 doc_to_client 互逆（overlay 与 doc->draw 共用口径）。
        const sel::Point back = sel::doc_to_client(p.x, p.y, vm);
        check(near(back.x, 120.0f) && near(back.y, 300.0f),
              "doc_to_client is inverse of client_to_doc");
        const sel::Point p0 = sel::client_to_doc(120.0f, 300.0f, sel::ViewMapping{2.0f, 40.0f, 100.0f, 0.0f});
        check(near(p0.y, 250.0f), "client_to_doc adds offset_y_doc on top of scroll");
        // zoom 兜底：非法 ≤0 按 1 处理，不除零。
        sel::ViewMapping bad{ 0.0f, 0.0f, 0.0f, 0.0f };
        const sel::Point q = sel::client_to_doc(50.0f, 60.0f, bad);
        check(near(q.x, 50.0f) && near(q.y, 60.0f), "client_to_doc guards non-positive zoom");
    }

    // ---- 2. 选区归一化：锚/焦点任意顺序 → 左上 / 右下；零长度判定；清空 ----
    {
        sel::Range r;
        r.begin({ 30.0f, 200.0f });
        r.update({ 10.0f, 120.0f });
        const sel::Point tl = r.top_left();
        const sel::Point br = r.bottom_right();
        check(near(tl.x, 10.0f) && near(tl.y, 120.0f), "range normalizes top-left");
        check(near(br.x, 30.0f) && near(br.y, 200.0f), "range normalizes bottom-right");
        check(!r.empty(), "non-zero-length selection not empty");

        sel::Range same;
        same.begin({ 5.0f, 5.0f });
        same.update({ 5.2f, 5.1f });
        check(same.empty(), "near-coincident selection is empty");

        r.clear();
        check(!r.valid && r.empty(), "clear invalidates selection");
    }

    // ---- 3. 矩形相交裁剪：完全在内 / 完全在外 / 顶底行裁剪 ----
    {
        sel::Range r;
        r.begin({ 20.0f, 20.0f });
        r.update({ 120.0f, 120.0f });

        const sel::Rect inside{ 30.0f, 30.0f, 40.0f, 40.0f };
        const sel::Rect hit = sel::intersect_box(inside, r);
        check(hit.valid && near(hit.x, 30.0f) && near(hit.w, 40.0f), "box fully inside selection");

        const sel::Rect above{ 30.0f, 0.0f, 40.0f, 10.0f };
        check(!sel::intersect_box(above, r).valid, "box above selection rejected");

        const sel::Rect topclip{ 0.0f, 0.0f, 200.0f, 40.0f };
        const sel::Rect h2 = sel::intersect_box(topclip, r);
        check(h2.valid && near(h2.y, 20.0f) && near(h2.h, 20.0f), "top-line clipped to selection");
    }

    // ---- 4. 链接目标分类 ----
    {
        const sel::LinkTarget a = sel::parse_link("chapter2.xhtml#sec1");
        check(a.kind == sel::LinkKind::Internal && a.path == "chapter2.xhtml" &&
              a.fragment == "sec1", "internal relative link with fragment");

        const sel::LinkTarget b = sel::parse_link("#intro");
        check(b.kind == sel::LinkKind::AnchorOnly && b.fragment == "intro" && b.path.empty(),
              "anchor-only link");

        const sel::LinkTarget c = sel::parse_link("https://example.com/a.html#x");
        check(c.kind == sel::LinkKind::External && c.fragment == "x", "https external link");

        const sel::LinkTarget d = sel::parse_link("mailto:reader@example.com");
        check(d.kind == sel::LinkKind::External, "mailto external link");

        const sel::LinkTarget e = sel::parse_link("plain.html");
        check(e.kind == sel::LinkKind::Internal && e.fragment.empty(), "internal link no fragment");

        const sel::LinkTarget f = sel::parse_link("   ");
        check(f.kind == sel::LinkKind::None, "blank link is none");

        check(sel::is_external_scheme("//cdn.example.com/x.css"), "protocol-relative external");
        check(sel::is_external_scheme("javascript:alert(1)"), "javascript scheme external");
    }

    // ---- 5. 跨节点选区文本拼接：段间补空格 / 空白折叠 / 块级分隔 ----
    {
        const std::vector<std::pair<std::string, bool>> segs = {
            { "Hello", false }, { "  world\t", false },
            { "First para", true }, { "Second para", true },
        };
        const std::string out = sel::join_selected_text(segs);
        check(out == "Hello world First para Second para", "segments joined with single spaces");

        const std::vector<std::pair<std::string, bool>> blank = {
            { "   ", false }, { "\t\n", false }
        };
        check(sel::join_selected_text(blank).empty(), "whitespace-only segments collapse empty");

        // 标点紧贴：下一段以 , . ; : ! ? 开头时不补前导空格。
        const std::vector<std::pair<std::string, bool>> punct = {
            { "chapter", false }, { ",", false }, { " go", false }, { ".", false }
        };
        check(sel::join_selected_text(punct) == "chapter, go.", "punctuation keeps tight spacing");
    }

    std::printf("selection_model: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
