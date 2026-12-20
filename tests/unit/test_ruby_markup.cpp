// test_ruby_markup.cpp —— <ruby> 注音改写（bookcss::rewrite_ruby）单测
//
// 锁四件事：注音不进正文、<rp> 不出现、基字块不写 font-size（基字 advance 不变）、
// 失衡输入整段原样（不做半截改写）。
#include "../Book/RubyMarkup.h"

#include <cstdio>
#include <string>

namespace {

int g_fail = 0;

void check(bool ok, const char* what)
{
    if (ok) return;
    std::printf("[FAIL] %s\n", what);
    ++g_fail;
}

bool has(const std::string& s, const char* needle)
{
    return s.find(needle) != std::string::npos;
}

std::string rewrite(std::string html)
{
    bookcss::rewrite_ruby(html);
    return html;
}

} // namespace

int main()
{
    // 1. 基本形状：基字是普通行内文本（宽度/字形不变），注音是抬到上方、压回基字范围的小字，
    //    不含原子行内块（inline-block 在两端对齐的行里会错位），末尾有撑行盒的零宽空格。
    {
        const std::string out =
            rewrite("<html><body><p><ruby>髮<rt>fā</rt></ruby>绘</p></body></html>");
        check(!has(out, "<rt") && !has(out, "</rt"), "1 注音标签不得残留");
        check(!has(out, "inline-block"), "1 不得产生原子行内块（两端对齐下会错位）");
        check(has(out, "class=\"ruby-anno\"") && has(out, "font-size:55%"), "1 注音是小字");
        check(has(out, "top:-1.40em"), "1 注音抬到基字上方（position:relative 的 top）");
        check(has(out, "left:-") && has(out, "position:relative;top:-1.40em"),
              "1 注音横向压回基字范围（left 负偏移）");
        check(has(out, "white-space:nowrap"), "1 注音不换行");
        check(has(out, "line-height:1.55"), "1 有撑行盒的零宽空格");
        // 基字必须在注音之前，且不包在任何额外块里（基字 advance 才不会被改）
        const std::size_t han = out.find("髮");
        const std::size_t anno = out.find("class=\"ruby-anno\"");
        check(han != std::string::npos && anno != std::string::npos && han < anno,
              "1 基字先于注音且是普通行内文本");
        check(!has(out, "ruby-base"), "1 基字不套额外盒子");
    }

    // 2. <rp> 的内容必须消失（它是给不支持 ruby 的浏览器的括号）。
    {
        const std::string out = rewrite("<p><ruby>\u6F22<rp>(</rp><rt>kan</rt><rp>)</rp></ruby></p>");
        check(!has(out, "<rp") && !has(out, "(</"), "2 rp 标签与其内容一起丢弃");
        check(has(out, "kan"), "2 注音保留");
        check(has(out, "\u6F22"), "2 基字保留");
    }

    // 3. 没有 <rt> 时只留基字（不产生空的注音块）。
    {
        const std::string out = rewrite("<p><ruby>\u6F22</ruby></p>");
        check(!has(out, "display:inline-block"), "3 无注音不产生内联块");
        check(has(out, "\u6F22"), "3 基字保留");
    }

    // 4. 缺 </ruby>：整段原样，不做半截改写（宁可浏览器按普通行内文本处理）。
    {
        const std::string in = "<p><ruby>\u6F22<rt>kan</rt></p>";
        check(rewrite(in) == in, "4 未闭合 ruby 原样保留");
    }

    // 5. 嵌套 ruby：内层先展开，外层再拆；不得留下任何 <rt>。
    {
        const std::string out =
            rewrite("<p><ruby>\u6F22<rt>kan<ruby>\u5B57<rt>ji</rt></ruby></rt></ruby></p>");
        check(!has(out, "<rt") && !has(out, "</rt"), "5 嵌套后无 rt 残留");
        check(has(out, "kan") && has(out, "ji"), "5 两层注音都在");
    }

    // 6. 大小写不敏感（XHTML 里偶见 <RUBY>/<RT>）。
    {
        const std::string out = rewrite("<p><RUBY>\u6F22<RT>kan</RT></RUBY></p>");
        check(!has(out, "<RT") && !has(out, "<RUBY"), "6 大写标签同样改写");
    }

    // 7. 基字里的行内标记保留（注音改写不得吞掉 <a>/<span> 等）。
    {
        const std::string out = rewrite("<p><ruby><a href=\"#n1\">\u6F22</a><rt>kan</rt></ruby></p>");
        check(has(out, "href=\"#n1\""), "7 基字内的链接保留");
    }

    // 8. 不含 ruby 的 HTML 必须逐字节不变（幂等/性能保护）。
    {
        const std::string in = "<p>\u666E\u901A\u6B63\u6587 <b>\u52A0\u7C97</b></p>";
        check(rewrite(in) == in, "8 无 ruby 时原文不变");
    }

    // 9. 幂等：改写结果再过一遍不再变化。
    {
        const std::string once = rewrite("<p><ruby>\u6F22<rt>kan</rt></ruby></p>");
        const std::string twice = rewrite(once);
        check(once == twice, "9 改写幂等");
    }

    std::printf("test_ruby_markup: %s（失败 %d）\n", g_fail ? "FAILED" : "OK", g_fail);
    return g_fail ? 1 : 0;
}
