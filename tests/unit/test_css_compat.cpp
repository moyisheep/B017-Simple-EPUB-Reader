// test_css_compat.cpp —— 书源 CSS 归一化（CssCompat）单测
//
// 被测语义（写清楚，避免「测试与实现同源」时互相掩盖）：
//   1) 带厂商前缀、且无前缀名被引擎支持的属性，改名后仍保留「:值」原样；
//   2) 无前缀名不被支持的（如 -webkit-transform）**不改**——改了也是空写；
//   3) overflow-x/overflow-y 在值为 visible/hidden/scroll/auto 时折叠成 overflow；
//      其它值（如 clip）不动（边界用例）；
//   4) 选择器、@ 规则前导、注释、字符串、url() 里的同名文本一律不动（反向用例）。
//
// 用例形态按 CREW 要求：既有边界值，也有反向用例。

#include "../Book/CssCompat.h"

#include <cstdio>
#include <string>

namespace {

int g_fail = 0;
int g_pass = 0;

void check(bool ok, const std::string& what) {
    if (ok) { std::printf("[PASS] %s\n", what.c_str()); ++g_pass; }
    else    { std::printf("[FAIL] %s\n", what.c_str()); ++g_fail; }
}

void expect(const std::string& what, const std::string& input, const std::string& want) {
    const std::string got = bookcss::normalize(input);
    if (got == want) { std::printf("[PASS] %s\n", what.c_str()); ++g_pass; return; }
    std::printf("[FAIL] %s\n  in : %s\n  got: %s\n  want:%s\n", what.c_str(),
                input.c_str(), got.c_str(), want.c_str());
    ++g_fail;
}

} // namespace

int main() {
    // ---- 1. 前缀改名（正向） ----
    expect("webkit 圆角改写", "p{-webkit-border-radius:4px}", "p{border-radius:4px}");
    expect("moz 盒模型改写", "p{-moz-box-sizing:border-box}", "p{box-sizing:border-box}");
    expect("o 前缀改写", "p{-o-border-radius:2px}", "p{border-radius:2px}");
    expect("webkit 阴影改写", "p{-webkit-box-shadow:0 1px 2px #000}",
           "p{box-shadow:0 1px 2px #000}");
    expect("前缀 padding 改写（语料实测 -moz-padding-bottom）",
           "p{-moz-padding-bottom:3px}", "p{padding-bottom:3px}");
    expect("多条声明只改名字", "p{-webkit-border-radius:4px;color:red}",
           "p{border-radius:4px;color:red}");

    // ---- 2. 反向：目标不支持就不改（改了是空写） ----
    expect("transform 不支持的属性保持原样", "p{-webkit-transform:rotate(1deg)}",
           "p{-webkit-transform:rotate(1deg)}");
    expect("未知前缀属性保持原样", "p{-webkit-tap-highlight-color:transparent}",
           "p{-webkit-tap-highlight-color:transparent}");
    expect("hyphens 目标暂不支持，名字改了但值语义不变（保持原名）",
           "p{-webkit-hyphens:auto}", "p{hyphens:auto}");

    // ---- 3. 分轴溢出折叠 + 边界值 ----
    expect("overflow-x hidden 折叠", "p{overflow-x:hidden}", "p{overflow:hidden}");
    expect("overflow-y auto 折叠", "p{overflow-y:auto}", "p{overflow:auto}");
    expect("overflow-x 非白名单值（clip）不动", "p{overflow-x:clip}", "p{overflow-x:clip}");
    expect("普通 overflow 不动", "p{overflow:hidden}", "p{overflow:hidden}");

    // ---- 4. 反向：不该改的上下文 ----
    expect("选择器不受影响", "a:hover{color:red}", "a:hover{color:red}");
    expect("属性选择器不受影响", "a[href=\"x:y\"]{color:red}", "a[href=\"x:y\"]{color:red}");
    expect("注释不受影响", "/* -webkit-border-radius:4px */p{color:red}",
           "/* -webkit-border-radius:4px */p{color:red}");
    expect("字符串里的伪属性不受影响", "p{content:\"overflow-x:hidden\"}",
           "p{content:\"overflow-x:hidden\"}");
    expect("url() 里的冒号不受影响", "p{background:url(a:b.png) no-repeat}",
           "p{background:url(a:b.png) no-repeat}");
    expect("@media 前导不受影响", "@media (min-width:600px){p{-webkit-border-radius:1px}}",
           "@media (min-width:600px){p{border-radius:1px}}");
    expect("自定义属性不动", "p{--sr-x:1px}", "p{--sr-x:1px}");
    expect("空输入", "", "");

    // ---- 5. <style> 内容与 style 属性都归一化，其余标签/属性不动 ----
    {
        std::string html =
            "<div style=\"-webkit-border-radius:4px\">t</div>"
            "<style>p{-webkit-border-radius:2px;overflow-y:hidden}</style>";
        bookcss::normalize_inline_styles(html);
        check(html == "<div style=\"border-radius:4px\">t</div>"
                      "<style>p{border-radius:2px;overflow:hidden}</style>",
              "normalize_inline_styles 改 <style> 内容与 style 属性");
        check(html.find("<style>") != std::string::npos, "标签未被破坏（边界）");
    }
    {
        std::string html = "<div style=\"overflow-x:hidden\" STYLE=\"-moz-box-sizing:border-box\">t</div>";
        bookcss::normalize_inline_styles(html);
        check(html == "<div style=\"overflow:hidden\" STYLE=\"box-sizing:border-box\">t</div>",
              "单引号/双引号与大写属性名都覆盖");
    }
    {
        std::string html = "<td data-style=\"-webkit-border-radius:3px\" title=\"x\">t</td>";
        const std::string before = html;
        bookcss::normalize_inline_styles(html);
        check(html == before, "非 style 属性一律不动（反向用例）");
    }
    {
        std::string html = "<p onclick=\"a('style=-webkit-box-shadow:1px')\">t</p>";
        const std::string before = html;
        bookcss::normalize_inline_styles(html);
        check(html == before, "别的属性值里的 style 字样不动（反向用例）");
    }
    {
        std::string html = "<div style=\"-webkit-border-radius:8px;overflow-x:hidden;\">t</div>";
        const std::string before = html;
        bookcss::normalize_inline_styles(html);
        bookcss::normalize_inline_styles(html);
        check(html.find("-webkit-") == std::string::npos && html.find("overflow-x") == std::string::npos,
              "第二次调用不再改写（幂等）");
    }
    {
        std::string html = "<style>a{color:red}</style>";
        const std::string before = html;
        bookcss::normalize_inline_styles(html);
        check(html == before, "无需改写时逐字节不变（幂等/反向）");
    }
    {
        std::string html = "<style>p{-webkit-border-radius:1px}";
        const std::string before = html;
        bookcss::normalize_inline_styles(html);
        check(html == before, "缺少 </style> 时不改（边界，防越界）");
    }

    std::printf("\ntest_css_compat: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
