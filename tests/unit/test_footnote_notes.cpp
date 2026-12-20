// 脚注识别回归：
//   1) 纯函数：attr_has_token / same_doc_fragment / is_note_fragment / 标记归一
//   2) 跨容器统一判定 classify()：EPUB3（epub:type）、EPUB2（#note 锚点 + 上标序号）、
//      单 HTML（#footnote）、以及「判不准就不接管」的反向用例（误判比漏判更糟）。
//
// 反向用例锁的语义（报告里逐条对应）：
//   * 普通站内链接（#sec2 + 章节标题）→ 不接管
//   * 外链（https://）→ 不接管（不是同章片段）
//   * 注释形态锚点但目标是正文段落 → 不接管
//   * noteref 指向目标缺失 → 不接管
//   * 目标包含引用自身（自指/父级）→ 不接管
#include "../Engine/FootnoteNotes.h"
#include "HtmlProbe.h"

#include <cstdio>
#include <functional>
#include <string>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

namespace {

litehtml::element::ptr find_href(litehtml::document* doc, const std::string& needle) {
    if (!doc) return nullptr;
    litehtml::element::ptr hit;
    std::function<void(const litehtml::element::ptr&)> find =
        [&](const litehtml::element::ptr& el) {
            if (!el || hit) return;
            const char* href = el->get_attr("href");
            if (href && std::string(href) == needle) { hit = el; return; }
            for (const auto& child : el->children()) find(child);
        };
    find(doc->root());
    return hit;
}

footnote::Decision decide(probe::Page& page, const std::string& href) {
    auto el = find_href(page.doc().get(), href);
    return footnote::classify(page.doc().get(), el, href);
}

std::string marker_of(probe::Page& page, const std::string& href) {
    return footnote::reference_marker(find_href(page.doc().get(), href));
}

} // namespace

int main() {
    // ---- 纯函数 ----
    CHECK(footnote::attr_has_token("noteref", "noteref"));
    CHECK(footnote::attr_has_token(" footnote   NoteRef ", "noteref"));
    CHECK(!footnote::attr_has_token("noteref2", "noteref"));
    CHECK(!footnote::attr_has_token("", "noteref"));
    CHECK(!footnote::attr_has_token(nullptr, "noteref"));
    CHECK(footnote::attr_has_token("doc-noteref", "doc-noteref"));

    CHECK(footnote::same_doc_fragment("#fn1") == "fn1");
    CHECK(footnote::same_doc_fragment("ch2.xhtml#fn1").empty());
    CHECK(footnote::same_doc_fragment("#").empty());
    CHECK(footnote::same_doc_fragment("").empty());

    // 锚点形态（边界：只有数字 / 非注释前缀 / 前缀后面还有字母 都不算）
    CHECK(footnote::is_note_fragment("fn1"));
    CHECK(footnote::is_note_fragment("fn-1"));
    CHECK(footnote::is_note_fragment("note12"));
    CHECK(footnote::is_note_fragment("footnote3"));
    CHECK(footnote::is_note_fragment("n2"));
    CHECK(footnote::is_note_fragment("FN7"));          // 大小写不敏感
    CHECK(!footnote::is_note_fragment("1"));           // 只有数字不是形态
    CHECK(!footnote::is_note_fragment("fn"));
    CHECK(!footnote::is_note_fragment("fn1x"));
    CHECK(!footnote::is_note_fragment("sky1"));
    CHECK(!footnote::is_note_fragment(""));

    // 目标以同一标记开头（去括号/全角/上标/带圈数字都归一）
    CHECK(footnote::target_starts_with_marker("1 注释正文", "1"));
    CHECK(footnote::target_starts_with_marker("[1] 注释正文", "1"));
    CHECK(footnote::target_starts_with_marker("（1）注释正文", "1"));
    CHECK(footnote::target_starts_with_marker("\xE2\x91\xA0 注释正文", "1"));   // ①
    CHECK(footnote::target_starts_with_marker("* 星号注", "*"));
    CHECK(!footnote::target_starts_with_marker("第二章 正文", "1"));
    CHECK(!footnote::target_starts_with_marker("", "1"));

    // ---- 跨容器统一判定 ----
    {
        // EPUB3：epub:type=noteref → aside epub:type=footnote
        probe::Page page;
        CHECK(page.layout(probe::page(
            "<p>正文一<a epub:type=\"noteref\" href=\"#fn1\"><sup>1</sup></a>继续。</p>"
            "<aside epub:type=\"footnote\" id=\"fn1\"><p>注释一的正文。</p></aside>")));
        CHECK(marker_of(page, "#fn1") == "1");
        const auto d = decide(page, "#fn1");
        CHECK(d.handled);
        CHECK(d.target_id == "fn1");
        // 目标序列化非空（浮层展示所需）
        CHECK(!footnote::note_html_by_id(page.doc().get(), "fn1").empty());
    }
    {
        // EPUB3 role=doc-noteref + role=doc-footnote（非 epub:type 的写法）
        probe::Page page;
        CHECK(page.layout(probe::page(
            "<p>正文<a role=\"doc-noteref\" href=\"#note2\"><sup>2</sup></a>。</p>"
            "<div role=\"doc-footnote\" id=\"note2\"><p>2 注释二的正文。</p></div>")));
        const auto d = decide(page, "#note2");
        CHECK(d.handled);
        CHECK(d.target_id == "note2");
    }
    {
        // EPUB2：无 epub:type，靠 #note 锚点 + 上标序号 + 目标以同一序号开头
        probe::Page page;
        CHECK(page.layout(probe::page(
            "<p>正文二<a href=\"#note1\"><sup>1</sup></a>继续。</p>"
            "<div id=\"note1\"><p>1 注释一的正文。</p></div>")));
        const auto d = decide(page, "#note1");
        CHECK(d.handled);
        CHECK(d.target_id == "note1");
    }
    {
        // EPUB2：<sup> 在锚点外侧（另一种常见写法，验证两种包裹方向都识别）
        probe::Page page;
        CHECK(page.layout(probe::page(
            "<p>正文<sup><a href=\"#note4\">4</a></sup>继续。</p>"
            "<div id=\"note4\"><p>4 注释四的正文。</p></div>")));
        CHECK(decide(page, "#note4").handled);
    }
    {
        // 单 HTML：vertical-align:super 而不是 <sup>，锚点 #footnote1
        probe::Page page;
        CHECK(page.layout(probe::page(
            "<p>正文三<a href=\"#footnote1\" style=\"vertical-align:super;font-size:70%\">3</a>继续。</p>"
            "<div id=\"footnote1\">[3] 注释三的正文。</div>")));
        const auto d = decide(page, "#footnote1");
        CHECK(d.handled);
        CHECK(d.target_id == "footnote1");
    }
    {
        // 反向：普通站内链接（#sec2 → 章节标题）绝不接管
        probe::Page page;
        CHECK(page.layout(probe::page(
            "<p>见<a href=\"#sec2\">下一节</a>。</p><h2 id=\"sec2\">第二章 起点</h2>")));
        CHECK(!decide(page, "#sec2").handled);
    }
    {
        // 反向：外链不是同章片段
        probe::Page page;
        CHECK(page.layout(probe::page(
            "<p><a href=\"https://example.com/x\">外链</a></p>")));
        CHECK(!decide(page, "https://example.com/x").handled);
    }
    {
        // 反向：#fn1 形态但目标是正文段落，且不以标记开头
        probe::Page page;
        CHECK(page.layout(probe::page(
            "<p>正文<a href=\"#fn1\"><sup>1</sup></a>。</p>"
            "<div id=\"fn1\"><p>这一段是正文，不是注释。</p></div>")));
        CHECK(!decide(page, "#fn1").handled);
    }
    {
        // 反向：注释形态锚点 + 上标，但链接文本不是短标记（"看注释"）
        probe::Page page;
        CHECK(page.layout(probe::page(
            "<p>正文<a href=\"#note1\" style=\"vertical-align:super\">看注释</a>。</p>"
            "<div id=\"note1\"><p>1 注释一的正文。</p></div>")));
        CHECK(!decide(page, "#note1").handled);
    }
    {
        // 反向：noteref 但目标缺失 → 回落导航
        probe::Page page;
        CHECK(page.layout(probe::page(
            "<p>正文<a epub:type=\"noteref\" href=\"#fn9\"><sup>9</sup></a>。</p>")));
        CHECK(!decide(page, "#fn9").handled);
    }
    {
        // 反向：目标就是引用自身所在容器（自指），不接管
        probe::Page page;
        CHECK(page.layout(probe::page(
            "<div id=\"fn1\" epub:type=\"footnote\"><p>"
            "<a epub:type=\"noteref\" href=\"#fn1\">1</a> 注释自指。</p></div>")));
        CHECK(!decide(page, "#fn1").handled);
    }
    {
        // 反向：注释锚点存在但引用没有上标/标记（普通文本链接），不接管
        probe::Page page;
        CHECK(page.layout(probe::page(
            "<p><a href=\"#fn1\">参见注释</a></p>"
            "<div id=\"fn1\"><p>1 注释一的正文。</p></div>")));
        CHECK(!decide(page, "#fn1").handled);
    }

    if (g_fail == 0) std::printf("test_footnote_notes: all passed\n");
    return g_fail ? 1 : 0;
}
