// test_plain_text —— booktext::from_html（全仓唯一纯文本口径）的单元回归。
//
// 锁死的语义（每条都有对应反向用例）：
//   1. 块级元素边界留一个段落分隔 '\n'（旧口径折叠成空格，段落全粘连）；
//   2. 注音不进正文：<rt>/<rtc>/<rp> 与 <span class="ruby-anno"> 的内容丢掉，
//      零宽空格（RubyMarkup 撑行盒用）也丢掉——否则会切断子串搜索；
//   3. <style>/<script> 整块不进正文；
//   4. 引号内的 '>' 不截断标签（旧口径会把属性值当正文）；
//   5. 常见实体解码、空白折叠、首尾无空白、无连续空行；
//   6. 边界：空串 / 只有标签 / 未闭合标签不崩。
#include "../../src/Book/PlainText.h"

#include <cstdio>
#include <string>

namespace {
int g_fail = 0;
int g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; }
    else ++g_pass;
}
} // namespace

int main()
{
    // 1. 段落保留 + 连续块不产生空行
    {
        const std::string p = booktext::from_html(
            "<p>第一段</p><p>第二段</p><div>第三段</div>");
        check(p == "第一段\n第二段\n第三段", "block tags become single paragraph breaks");
        check(p.find("\n\n") == std::string::npos, "consecutive blocks never emit double breaks");
        // 反向：行内标签不产生段落分隔（否则每个 <span> 都会断段）
        check(booktext::from_html("<p>前<span>中</span>后</p>") == "前中后",
              "inline tags do not break paragraphs");
    }

    // 2. 注音剔除（两种形状：源里的 <rt>/<rp>，以及 RubyMarkup 改写后的 span）
    {
        const std::string src = booktext::from_html(
            "<p>\u7a0b\u5341\u9aee<ruby>\u9aee<rp>(</rp><rt>f\u0101</rt><rp>)</rp></ruby>\u7ed8</p>");
        check(src.find("f\u0101") == std::string::npos, "<rt> reading does not leak");
        check(src.find("(") == std::string::npos, "<rp> fallback text does not leak");
        check(src.find("\u9aee") != std::string::npos, "ruby base text is kept");

        const std::string rewritten = booktext::from_html(
            "<p>\u9aee<span class=\"ruby-anno\" style=\"font-size:55%\">f\u0101</span>"
            "<span style=\"line-height:1.55\">&#8203;</span>\u7ed8</p>");
        check(rewritten.find("f\u0101") == std::string::npos,
              "class=\"ruby-anno\" span (RubyMarkup output) does not leak");
        check(rewritten.find("\u200b") == std::string::npos, "zero-width space is dropped");
        check(rewritten == "\u9aee\u7ed8", "base text survives the anno rewrite intact");
        // 反向：普通 span 的拉丁文本必须保留（证明剔除是定向的）
        check(booktext::from_html("<p>abc<span>def</span></p>") == "abcdef",
              "ordinary latin text survives (skipping is targeted)");
    }

    // 3. 不可见块整块跳过
    {
        const std::string p = booktext::from_html(
            "<style>p{color:red}</style><p>\u6b63\u6587</p><script>var a=1;</script>");
        check(p == "\u6b63\u6587", "style/script blocks are dropped entirely");
    }

    // 4. 引号内的 '>' 不截断标签（旧口径的缺陷：属性值会变成正文）
    {
        const std::string p = booktext::from_html("<p><img alt=\"a>b\" src=\"x.png\">\u56fe</p>");
        check(p == "\u56fe", "'>' inside a quoted attribute does not end the tag");
        check(p.find("b\"") == std::string::npos, "attribute value never leaks into plain text");
    }

    // 5. 空白折叠 + 实体解码
    {
        check(booktext::from_html("<p>  A\t\tB  \n C </p>") == "A B C",
              "inline whitespace collapses to single spaces");
        check(booktext::from_html("<p>a&amp;b&nbsp;c&lt;d&gt;e&quot;f&#39;g</p>") == "a&b c<d>e\"f'g",
              "named entities decode");
        check(booktext::from_html("<p>x</p>\n\n\n<p>y</p>") == "x\ny",
              "blank source lines do not multiply paragraph breaks");
    }

    // 5b. <head> 整块不进正文（含 <title>）：竖排按纯文本排版时标题只该出现一次
    {
        const std::string p = booktext::from_html(
            "<html><head><title>第一篇 計篇</title>"
            "<meta charset=\"utf-8\"/><link rel=\"stylesheet\" href=\"s.css\"/>"
            "<style>p{color:red}</style></head>"
            "<body><h1>第一篇 計篇</h1><p>孫子曰：兵者，國之大事。</p></body></html>");
        check(p == "第一篇 計篇\n孫子曰：兵者，國之大事。", "head block (title/meta/link/style) never reaches plain text");
        check(p.find("第一篇 計篇") == p.rfind("第一篇 計篇"),
              "chapter title appears exactly once after dropping head");
        // 反向：没有 head 的片段不受影响，正文里的正文照旧
        check(booktext::from_html("<title>t</title><p>正文</p>") == "正文",
              "bare title element outside head is dropped too");
        // 畸形①：把正文塞进 head —— 按既有 skip 语义整块丢弃，直到 </head>
        check(booktext::from_html(
                  "<head><title>t</title><div>藏在 head 里的正文</div></head><p>真正的正文</p>") ==
                  "真正的正文",
              "content misplaced inside head is dropped until </head> (documented behaviour)");
        // 畸形②：head 未闭合 —— 其后内容一并丢弃（与 script/style 同口径，不猜边界）
        check(booktext::from_html("<head><title>t</title><p>后面的正文</p>").empty(),
              "unclosed head drops the rest (same rule as unclosed script/style)");
        // 反向保护：注音口径不受这笔改动影响
        check(booktext::from_html("<p>漢<rt>かん</rt>字</p>") == "漢字",
              "ruby stripping unchanged by the head rule");
    }

    // 6. 边界与反向：空串 / 只有标签 / 未闭合标签
    {
        check(booktext::from_html("").empty(), "empty input yields empty text");
        check(booktext::from_html("<div><p></p></div>").empty(), "tag-only input yields empty text");
        check(booktext::from_html("<p>abc") == "abc", "unclosed tag does not eat the text");
        check(booktext::from_html("<p>abc</span></p>") == "abc",
              "stray closing tag does not open a skip region");
    }

    std::printf("test_plain_text：%d 通过，%d 失败\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
