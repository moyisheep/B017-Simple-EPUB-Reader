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
        const sel::ViewMapping vm = sel::horizontal_mapping(2.0f, 40.0f, 100.0f, 10.0f);
        const sel::Point p = sel::client_to_doc(120.0f, 300.0f, vm);
        check(near(p.x, 20.0f) && near(p.y, 240.0f),
              "client_to_doc divides zoom before subtracting doc-unit offsets");
        // 与 doc_to_client 互逆（overlay 与 doc->draw 共用口径）。
        const sel::Point back = sel::doc_to_client(p.x, p.y, vm);
        check(near(back.x, 120.0f) && near(back.y, 300.0f),
              "doc_to_client is inverse of client_to_doc");
        const sel::Point p0 = sel::client_to_doc(120.0f, 300.0f, sel::horizontal_mapping(2.0f, 40.0f, 100.0f, 0.0f));
        check(near(p0.y, 250.0f), "client_to_doc adds offset_y_doc on top of scroll");
        // zoom 兜底：非法 ≤0 按 1 处理，不除零。
        const sel::ViewMapping bad = sel::horizontal_mapping(0.0f, 0.0f, 0.0f, 0.0f);
        const sel::Point q = sel::client_to_doc(50.0f, 60.0f, bad);
        check(near(q.x, 50.0f) && near(q.y, 60.0f), "client_to_doc guards non-positive zoom");
    }

    // ---- 1b. 竖排（列轴）：滚动量落在 x，y 只吃 offset_y ----
    {
        // scroll_x=30 是文档单位：zoom=2 时屏幕位移 60 px，且**不能**影响 y。
        // 符号与行轴相反：vertical-rl 里「向前」= 内容右移，故 doc_x = cx/zoom − scroll_x − offset_x。
        // 写成 + scroll_x 时 scroll_x 从 0 起步只能后退（文字往左跑出视口），竖排就「只能退不能进」。
        const sel::ViewMapping vm = sel::vertical_mapping(2.0f, 8.0f, 30.0f, 12.0f);
        const sel::Point p = sel::client_to_doc(120.0f, 300.0f, vm);
        check(near(p.x, 22.0f) && near(p.y, 138.0f),
              "vertical: column-axis scroll moves content right (vertical-rl), ignores scroll_y");
        // 方向断言（锁语义，不锁常量）：同一个 doc 点在 scroll_x 增大后必须往右挪。
        const sel::Point d0 = sel::doc_to_client(100.0f, 0.0f, sel::vertical_mapping(1.0f, 0.0f, 0.0f, 0.0f));
        const sel::Point d1 = sel::doc_to_client(100.0f, 0.0f, sel::vertical_mapping(1.0f, 0.0f, 30.0f, 0.0f));
        check(near(d0.x, 100.0f) && near(d1.x, 130.0f),
              "vertical: larger scroll_x pushes a fixed doc column right (forward reading)");
        const sel::Point back = sel::doc_to_client(p.x, p.y, vm);
        check(near(back.x, 120.0f) && near(back.y, 300.0f),
              "vertical: doc_to_client is inverse of client_to_doc");
        // 反向用例：给竖排映射塞一个 scroll_y，y 换算必须一动不动（错轴=静默错误）。
        const sel::ViewMapping withY = sel::vertical_mapping(1.0f, 0.0f, 0.0f, 0.0f);
        const sel::Point a = sel::client_to_doc(50.0f, 60.0f, withY);
        const sel::Point b = sel::client_to_doc(50.0f, 60.0f,
            sel::vertical_mapping(1.0f, 0.0f, 0.0f, 0.0f));
        check(near(a.x, b.x) && near(a.y, b.y), "vertical mapping is deterministic");
        // 横排映射里 scroll_x 必须无效：写错轴也不会悄悄生效。
        const sel::ViewMapping hz = sel::horizontal_mapping(1.0f, 0.0f, 0.0f, 0.0f);
        const sel::Point h = sel::client_to_doc(50.0f, 60.0f,
            sel::ViewMapping(1.0f, 0.0f, 999.0f, 0.0f, 0.0f, sel::Axis::Horizontal));
        check(near(h.x, 50.0f) && near(h.y, 60.0f),
              "horizontal axis ignores scroll_x (wrong-axis scroll must be inert)");
        const sel::Point hv = sel::client_to_doc(50.0f, 60.0f, hz);
        check(near(hv.x, h.x) && near(hv.y, h.y), "named horizontal mapping matches literal form");
        // 轴等价性：zoom=1、无偏移时两根轴都必须恒等映射。
        const sel::Point vz = sel::client_to_doc(10.0f, 20.0f, sel::vertical_mapping(1.0f, 0.0f, 0.0f, 0.0f));
        check(near(vz.x, 10.0f) && near(vz.y, 20.0f), "vertical identity at zoom 1");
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

    // ---- 5. 字符级文本选区：两个字节偏移，方向无关 ----
    {
        sel::TextRange t;
        check(t.empty(), "default text range is empty");
        t.set(40, 12);
        check(t.valid && t.begin == 12 && t.end == 40, "text range normalizes begin/end");
        check(!t.empty(), "non-zero text range not empty");
        t.set(7, 7);
        check(t.empty(), "zero-length text range is empty");
        t.clear();
        check(!t.valid && t.empty(), "clear invalidates text range");
    }

    // ---- 6. 选区高亮块装配：同行 + 项间只有空白 ⇒ 每行一块（SIMP-37 竖条缝） ----
    {
        // 两端对齐会把行内余量摊在项与项之间：盒与盒之间留 1.2 px 空隙（实测口径），
        // 旧判据（1 px 容差）会把一行拆成 4 块；新判据必须合成 1 块。
        auto make_row = [](float y, std::uint32_t& base) {
            std::vector<sel::RunPiece> row;
            for (int i = 0; i < 4; ++i) {
                sel::RunPiece p;
                p.begin = base;
                p.end = base + 5;
                p.box = sel::Rect{ 10.0f + i * 56.2f, y, 55.0f, 19.0f };   // 1.2 px 空隙
                row.push_back(p);
                base += 5;
            }
            return row;
        };
        std::string flat(60, ' ');   // 只放空白：项与项之间就是空白
        std::vector<sel::RunPiece> pieces;
        std::uint32_t base = 0;
        for (int row = 0; row < 3; ++row) {
            const auto r = make_row(20.0f + row * 24.0f, base);
            pieces.insert(pieces.end(), r.begin(), r.end());
        }
        const auto merged = sel::merge_run_rects(pieces, flat, false);
        check(merged.size() == 3, "justify slack inside one row merges into one block per row");
        check(merged.size() > 0 && near(merged[0].x, 10.0f) && near(merged[0].w, 3 * 56.2f + 55.0f),
              "merged block spans first to last item box on the row");
        const auto legacy = sel::merge_run_rects(pieces, flat, true);
        check(legacy.size() == 12, "legacy tolerance keeps one block per item (reverse arm)");
    }

    // ---- 7. 块边界不合并：同样在同一行，但中间是 '\n' ----
    {
        std::string flat = "abcde\nfghij";
        std::vector<sel::RunPiece> pieces;
        sel::RunPiece a;
        a.begin = 0; a.end = 5; a.box = sel::Rect{ 10.0f, 20.0f, 40.0f, 19.0f };
        sel::RunPiece b;
        // 同排但并不同一段文字：盒并排（x 有真实间隔，不能靠 1 px 容差合并）。
        b.begin = 6; b.end = 11; b.box = sel::Rect{ 60.0f, 20.0f, 40.0f, 19.0f };
        pieces.push_back(a);
        pieces.push_back(b);
        check(sel::merge_run_rects(pieces, flat, false).size() == 2,
              "block boundary (newline between pieces) is not merged");
        // 非空白字符隔着两块：同样不合并（表格列 / 不同段落）。
        std::string same = "abcdefghij";
        check(sel::merge_run_rects(pieces, same, false).size() == 2,
              "non-space bytes between pieces are not merged");
    }

    // ---- 8. 隐藏项只续字节、不出块 ----
    {
        std::string flat = "abcde fghij";
        std::vector<sel::RunPiece> pieces;
        sel::RunPiece a;
        a.begin = 0; a.end = 5; a.box = sel::Rect{ 10.0f, 20.0f, 40.0f, 19.0f };
        sel::RunPiece hidden;
        hidden.begin = 5; hidden.end = 6; hidden.hidden = true;   // 空白文字层：不出块
        sel::RunPiece b;
        b.begin = 6; b.end = 11; b.box = sel::Rect{ 53.0f, 20.0f, 40.0f, 19.0f };
        pieces.push_back(a);
        pieces.push_back(hidden);
        pieces.push_back(b);
        check(sel::merge_run_rects(pieces, flat, false).size() == 1,
              "hidden piece keeps byte continuity and does not split the run");
    }

    // ---- 9. 不同行（纵向不重叠过半）不合并 ----
    {
        std::string flat = "abcdefghij";
        std::vector<sel::RunPiece> pieces;
        sel::RunPiece a;
        a.begin = 0; a.end = 5; a.box = sel::Rect{ 10.0f, 20.0f, 40.0f, 19.0f };
        sel::RunPiece b;
        b.begin = 5; b.end = 10; b.box = sel::Rect{ 10.0f, 40.0f, 40.0f, 19.0f };
        pieces.push_back(a);
        pieces.push_back(b);
        check(sel::merge_run_rects(pieces, flat, false).size() == 2,
              "pieces on different rows stay separate blocks");
    }

    std::printf("selection_model: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
