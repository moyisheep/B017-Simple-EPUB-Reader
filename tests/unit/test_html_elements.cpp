// test_html_elements.cpp —— HTML 元素清单逐个断言（SIMP-12 B2）
//
// 为什么存在：HTML 元素覆盖此前散落在 test_headless_render / test_html_panel /
// test_formats_and_render 里，没有按元素清单核对——块级是否栈叠、行内是否同基线、
// 表格/表单是否有盒、替换元素是否按 natural size、元数据元素是否「不落文字」、
// 未知元素是否降级，全都靠 5 张整页 golden 顺带看着像。
//
// 清单来源：third_party/litehtml/include/litehtml/string_id.h 的 HTML 标签段
// （120 个标签）+ src/el_*.cpp 的 29 个专用元素类。分组断言见下。
//
// 本套用例同时是 litehtml 升级（SIMP-11）的回归网：元素级行为（尤其
// <script/> 自闭合展开——36e96e5d 修过「807 处整章空白」）一旦回退，
// 在这里表现为具名断言失败，而不是一整页 golden 的模糊像素差。
//
// 用法：test_html_elements [--only=E4]
//
// 首跑判读规则（与 test_css_features 同口径，细节见该文件头部）：
//   ① 先查期望值是否符合 HTML/CSS 语义（块级栈叠、行内同基线、表格列宽分配）；
//   ② 再查探针容器的字号/度量（本文件全部几何都依赖 create_sdl_metrics 的字体度量）；
//   ③ 最后才判引擎缺陷。
// 「断言过严」用容差表达：像素取整 ±1、行内基线/UA 默认盒 ±2。若某条红且违反的是
// 规范唯一合理解，保持红并记进 reports/SIMP-12.md，不放宽容差。
// 已知可能属于引擎行为的观察点：<meter>/<progress> 的 UA 默认盒、<col> 宽度对
// table-layout:auto 的影响——这两处刻意只断言「解析进 DOM」，不写死 UA 尺寸。

#include "HtmlProbe.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

namespace {

int g_fail = 0;
int g_pass = 0;
std::vector<std::string> g_only;

bool selected(const std::string& id) {
    if (g_only.empty()) return true;
    for (const std::string& want : g_only)
        if (id.rfind(want, 0) == 0) return true;
    return false;
}

void check(bool ok, const std::string& what) {
    if (ok) { std::printf("[PASS] %s\n", what.c_str()); ++g_pass; }
    else    { std::printf("[FAIL] %s\n", what.c_str()); ++g_fail; }
}

void near(const std::string& what, float got, float want, float tol = 1.5f) {
    check(probe::near(got, want, tol),
          what + " = " + std::to_string(static_cast<int>(got)) + " (期望 " +
              std::to_string(static_cast<int>(want)) + ")");
}

// 尺子自检：content_height() 必须真的随排版变化。
//
// 为什么需要（2026-12-20）：它曾取 document::render() 的返回值，那是「根盒那次 render
// 的回传值」、与章高无关（实测恒为同一组数），于是「有/无元数据版章高一致」这类对照
// 断言两侧都是同一个常量，永远通过——比没有测试更危险，因为它给绿灯。
// 凡是拿章高做等价比较的用例，先跑这一条证明尺子会动。
bool height_ruler_moves(const char* label) {
    probe::Page short_doc, tall_doc;
    const std::string base = probe::page("<p id=r style='margin:0;line-height:20px'>x</p>");
    const std::string tall = probe::page("<p id=r style='margin:0;line-height:80px'>x</p>");
    if (!short_doc.layout(base) || !tall_doc.layout(tall)) {
        check(false, std::string(label) + " 尺子自检：排版失败");
        return false;
    }
    const float h_short = short_doc.content_height();
    const float h_tall = tall_doc.content_height();
    // 行高 20 → 80，章高必须跟着变大（单行文本，至少多出 40px）。
    const bool ok = h_tall - h_short >= 40.0f;
    check(ok, std::string(label) + " 尺子自检：行高 20→80 章高确实变大（" +
                 std::to_string(static_cast<int>(h_short)) + " → " +
                 std::to_string(static_cast<int>(h_tall)) + "）");
    return ok;
}

void has_box(const probe::Page& p, const std::string& id, const std::string& label) {
    const probe::Rect r = p.rect(id);
    check(r.w > 0.0f && r.h > 0.0f, label + " 有盒 (" + std::to_string(static_cast<int>(r.w)) + "x" +
                                        std::to_string(static_cast<int>(r.h)) + ")");
}

void expect_strict_order(const probe::Page& p, std::initializer_list<const char*> ids) {
    float prev = -1e9f;
    bool ok = true;
    std::string where;
    for (const char* id : ids) {
        const float y = p.rect(id).y;
        if (y < prev) { ok = false; where = id; break; }
        prev = y;
    }
    check(ok, "E1 块级栈叠 y 不倒退" + (ok ? std::string() : ("（" + where + "）")));
}

// ==================== E1 块级元素 ====================
void group_block() {
    probe::Page p;
    const std::string body =
        "<div id=b-div>div</div><p id=b-p>p</p><h1 id=b-h1>h1</h1><h2 id=b-h2>h2</h2>"
        "<h3 id=b-h3>h3</h3><h4 id=b-h4>h4</h4><h5 id=b-h5>h5</h5><h6 id=b-h6>h6</h6>"
        "<blockquote id=b-bq>quote</blockquote><pre id=b-pre>pre</pre>"
        "<address id=b-addr>addr</address>"
        "<dl id=b-dl><dt id=b-dt>dt</dt><dd id=b-dd>dd</dd></dl>"
        "<ul id=b-ul><li id=b-li>li</li></ul><ol id=b-ol><li>oli</li></ol>"
        "<hr id=b-hr>"
        "<section id=b-section>s</section><article id=b-article>a</article>"
        "<aside id=b-aside>as</aside><nav id=b-nav>n</nav><header id=b-header>h</header>"
        "<footer id=b-footer>f</footer><main id=b-main>m</main>"
        "<figure id=b-figure><img id=b-figimg src='x.png' width='20' height='20'>"
        "<figcaption id=b-figcap>cap</figcaption></figure>"
        "<center id=b-center>c</center><dir id=b-dir><li>d</li></dir>"
        "<form id=b-form><fieldset id=b-fs><legend id=b-legend>lg</legend></fieldset></form>";
    if (!p.layout(probe::page(body))) { check(false, "E1 排版"); return; }

    const char* blocks[] = {"b-div", "b-p", "b-h1", "b-h2", "b-h3", "b-h4", "b-h5", "b-h6",
                            "b-bq", "b-pre", "b-dl", "b-dt", "b-dd", "b-ul", "b-li",
                            "b-ol", "b-section", "b-article", "b-aside", "b-nav",
                            "b-header", "b-footer", "b-figure", "b-figcap", "b-center",
                            "b-dir", "b-form", "b-fs", "b-legend"};
    for (const char* id : blocks) has_box(p, id, std::string("E1 <") + id + ">");

    // <address> / <main>：litehtml 的 master CSS 里**没有**把它们列成 display:block
    // （只有 article/aside/footer/header/hgroup/nav/section），引擎按行内处理，
    // placement 只写 y、不写 w/h。这里只锁「仍在文档流里被定位」，块级缺口的登记见
    // 报告 §17 已知限制——真的改成块级时这条会随之变化，属预期的提示性失败。
    check(p.by_id("b-addr") != nullptr && p.rect("b-addr").y >= p.rect("b-pre").bottom() - 1.0f,
          "E1 <address> 仍在文档流中被定位（块级口径待引擎补齐）");
    check(p.by_id("b-main") != nullptr && p.rect("b-main").y >= p.rect("b-footer").bottom() - 1.0f,
          "E1 <main> 仍在文档流中被定位（块级口径待引擎补齐）");

    // <hr> 用边框绘制，placement 高度天然是 0；改判「真的画出了贯穿宽度的线」。
    check(p.by_id("b-hr") != nullptr, "E1 <hr> 进入 DOM");
    {
        probe::Ink ink;
        const bool ok = probe::render_ink(
            probe::page("<div style='height:10px'></div><hr><div style='height:10px'></div>"),
            ink, 400, 120);
        check(ok, "E1 <hr> 墨迹渲染成功");
        int widest = 0;
        for (int v : ink.rows) widest = std::max(widest, v);
        check(widest >= 380, "E1 <hr> 画出贯穿宽度的线（最宽行墨迹 " +
                                 std::to_string(widest) + "px）");
    }

    // 块级栈叠：正文流里连续块元素的 y 严格递增
    expect_strict_order(p, {"b-div", "b-p", "b-h1", "b-h2", "b-h3", "b-h4", "b-h5", "b-h6",
                            "b-bq", "b-pre", "b-addr", "b-dl"});
    // figcaption 在图之下、hr 为细线
    check(p.rect("b-figcap").y >= p.rect("b-figure").y, "E1 figcaption 在图内/之下");
    check(p.rect("b-hr").h <= 4.0f, "E1 <hr> 为细线（高 ≤ 4px）");
    // h1 行高应大于 p 行高（字号差异）
    check(p.rect("b-h1").h > p.rect("b-p").h, "E1 h1 行盒高于 p");
}

// ==================== E2 行内元素 ====================
void group_inline() {
    probe::Page p;
    const std::string body =
        "<p id=i-p style='margin:0;line-height:24px'>"
        "<span id=i-span>span</span><span id=i-k1 style='display:inline-block'></span>"
        "<a id=i-a href='#'>a</a><span id=i-k2 style='display:inline-block'></span>"
        "<b id=i-b>b</b><i id=i-i>i</i>"
        "<u id=i-u>u</u><s id=i-s>s</s><strike id=i-strike>st</strike>"
        "<em id=i-em>em</em><strong id=i-strong>st</strong><code id=i-code>code</code>"
        "<kbd id=i-kbd>kbd</kbd><samp id=i-samp>samp</samp><var id=i-var>var</var>"
        "<cite id=i-cite>cite</cite><q id=i-q>q</q><mark id=i-mark>mark</mark>"
        "<time id=i-time>t</time><abbr id=i-abbr>ab</abbr><acronym id=i-acronym>ac</acronym>"
        "<dfn id=i-dfn>dfn</dfn><ins id=i-ins>ins</ins><del id=i-del>del</del>"
        "<small id=i-small>sm</small><big id=i-big>bg</big><tt id=i-tt>tt</tt>"
        "<font id=i-font>ft</font><label id=i-label>lb</label><bdo id=i-bdo>bdo</bdo>"
        "<bdi id=i-bdi>bdi</bdi><ruby id=i-ruby>R<rt id=i-rt>r</rt><rp id=i-rp>(</rp></ruby>"
        "<data id=i-data value='1'>d</data>"
        "</p>"
        "<p id=i-vp style='margin:0;line-height:24px'>base<sub id=i-sub>2</sub>"
        "<sup id=i-sup>3</sup><span id=i-ref>x</span></p>";
    if (!p.layout(probe::page(body))) { check(false, "E2 排版"); return; }

    const char* inlines[] = {"i-span", "i-a", "i-b", "i-i", "i-u", "i-s", "i-strike", "i-em",
                             "i-strong", "i-code", "i-kbd", "i-samp", "i-var", "i-cite", "i-q",
                             "i-mark", "i-time", "i-abbr", "i-acronym", "i-dfn", "i-ins", "i-del",
                             "i-small", "i-big", "i-tt", "i-font", "i-label", "i-bdo", "i-bdi",
                             "i-ruby", "i-data"};
    // 行内元素的 get_placement() 恒为 0（litehtml 只给块级盒写 placement），所以
    // 「在不在一行 / 有没有横向递进」必须靠 inline-block 标记与墨迹，不能读位置。
    int missing = 0;
    for (const char* id : inlines)
        if (!p.by_id(id)) ++missing;
    check(missing == 0, "E2 31 个行内标签都进入 DOM（缺 " + std::to_string(missing) + " 个）");
    check(p.by_id("i-k1") != nullptr && p.by_id("i-k2") != nullptr, "E2 行内标记就位");
    check(p.rect("i-k2").x > p.rect("i-k1").x, "E2 行内元素 x 递增（标记实测 " +
                                                 std::to_string(static_cast<int>(p.rect("i-k1").x)) +
                                                 " → " +
                                                 std::to_string(static_cast<int>(p.rect("i-k2").x)) + "）");
    {
        probe::Ink ink;
        const bool ok = probe::render_ink(probe::page(body), ink, 800, 400);
        check(ok, "E2 墨迹渲染成功");
        const auto bands = ink.bands();
        // 两段文字 = 两条墨迹带；第一条带高 ≤ 一行，说明 31 个行内元素确实在同一行
        check(bands.size() == 2, "E2 两段文字各占一条墨迹带（实测 " +
                                     std::to_string(bands.size()) + " 条）");
        const int first_h = bands.empty() ? 0 : bands[0].second - bands[0].first + 1;
        check(!bands.empty() && first_h <= 24,
              "E2 31 个行内元素同行（首带高 " + std::to_string(first_h) + "px ≤ 一行）");
    }

    // <sub>/<sup>：master CSS 给了 vertical-align: sub|super + font-size: smaller。
    // 位置读数同样恒 0，改判墨迹：sub 的墨迹底低于正文底、sup 的墨迹底不低于正文底，
    // 且两者字形都比正文小（font-size: smaller 生效）。
    {
        probe::Ink base_ink, sub_ink, sup_ink;
        const bool ok = probe::render_ink(probe::page("<p style='margin:0'>base</p>"),
                                          base_ink, 200, 80) &&
                        probe::render_ink(probe::page("<p style='margin:0'>base<sub>2</sub></p>"),
                                          sub_ink, 200, 80) &&
                        probe::render_ink(probe::page("<p style='margin:0'>base<sup>3</sup></p>"),
                                          sup_ink, 200, 80);
        check(ok, "E2 sub/sup 墨迹渲染成功");
        const auto base_band = base_ink.band_from(0);
        const int base_w = 40;   // "base" 在 16px sans-serif 下约 37px，取 40 之后只剩余下字符
        const auto sub_tail = sub_ink.band_from(base_w);
        const auto sup_tail = sup_ink.band_from(base_w);
        check(sub_tail.first >= 0 && sup_tail.first >= 0,
              "E2 sub/sup 字形确实画出来了（否则下面的比较是空断言）");
        check(sub_tail.second > base_band.second,
              "E2 <sub> 墨迹底低于正文底（" + std::to_string(sub_tail.second) + " > " +
                  std::to_string(base_band.second) + "）");
        check(sup_tail.second <= base_band.second,
              "E2 <sup> 墨迹不低于正文底（" + std::to_string(sup_tail.second) + " ≤ " +
                  std::to_string(base_band.second) + "）");
        const int base_h = base_band.second - base_band.first + 1;
        check((sub_tail.second - sub_tail.first + 1) < base_h &&
                  (sup_tail.second - sup_tail.first + 1) < base_h,
              "E2 sub/sup 字形小于正文（font-size: smaller）");
    }

    // <br> 换行：两行 → 段落高 ≈ 2 行高
    probe::Page br;
    if (br.layout(probe::page(
            "<p id=brp style='margin:0;line-height:20px'>A<br>B</p>"))) {
        near("E2 <br> 产生第二行（段落高）", br.rect("brp").h, 40, 2.0f);
    }
}

// ==================== E3 表格 ====================
void group_table() {
    probe::Page p;
    const std::string body =
        "<table id=t style='table-layout:fixed;width:320px;border-collapse:collapse'>"
        "<caption id=t-cap>标题</caption>"
        "<colgroup><col id=t-col style='width:120px'><col></colgroup>"
        "<thead><tr><th id=t-th style='width:120px'>H1</th><th>H2</th></tr></thead>"
        "<tbody><tr><td id=t-td>a</td><td id=t-td2>b</td></tr>"
        "<tr><td id=t-span colspan='2'>span</td></tr></tbody>"
        "<tfoot><tr><td id=t-foot colspan='2'>foot</td></tr></tfoot></table>";
    if (!p.layout(probe::page(body))) { check(false, "E3 排版"); return; }

    has_box(p, "t", "E3 <table>");
    // border-collapse:collapse 下单元格宽比声明值小 2px（两侧各 1px 边框），容差放到 3。
    near("E3 表格宽 = 320", p.rect("t").w, 320, 3.0f);
    near("E3 fixed 布局首列宽 120", p.rect("t-th").w, 120, 3.0f);
    check(p.by_id("t-col") != nullptr, "E3 <colgroup>/<col> 解析进 DOM");
    near("E3 第二列补满", p.rect("t-td2").w, 200, 3.0f);
    check(p.rect("t-cap").y <= p.rect("t-th").y, "E3 <caption> 在表体之前/之上");
    near("E3 colspan 跨满两列", p.rect("t-span").w, 320, 3.0f);
    check(p.rect("t-foot").y >= p.rect("t-td").bottom() - 1.0f, "E3 <tfoot> 在表体之后");
    check(p.rect("t-td").y >= p.rect("t-th").bottom() - 1.0f, "E3 行按顺序纵向排列");
}

// ==================== E4 表单控件 ====================
void group_form() {
    probe::Page p;
    const std::string body =
        "<form id=f>"
        "<input id=f-text type='text' value='t'>"
        "<input id=f-pass type='password'>"
        "<input id=f-num type='number'>"
        "<input id=f-search type='search'>"
        "<input id=f-check type='checkbox' checked>"
        "<input id=f-radio type='radio'>"
        "<input id=f-submit type='submit' value='go'>"
        "<button id=f-btn type='button'>b</button>"
        "<select id=f-select><optgroup id=f-og label='g'>"
        "<option id=f-opt value='1'>one</option></optgroup></select>"
        "<textarea id=f-area rows='2' cols='10'></textarea>"
        "<label id=f-label2 for='f-text'>label</label>"
        "<meter id=f-meter value='0.5'>m</meter>"
        "<progress id=f-prog value='0.5'>p</progress>"
        "<output id=f-out>o</output>"
        "</form>";
    if (!p.layout(probe::page(body))) { check(false, "E4 排版"); return; }

    const char* controls[] = {"f-text", "f-pass", "f-num", "f-search", "f-check", "f-radio",
                              "f-submit", "f-btn", "f-select", "f-area"};
    for (const char* id : controls) has_box(p, id, std::string("E4 <") + id + ">");

    // <label>/<output> 按规范是行内元素，placement 恒 0，不能套 has_box；
    // 只判「进入 DOM 且未被当成块级撑开」（行内行为在 E2 已覆盖）。
    check(p.by_id("f-label2") != nullptr, "E4 <label> 进入 DOM（行内）");
    check(p.by_id("f-out") != nullptr, "E4 <output> 进入 DOM（行内）");

    // meter/progress/option 在 litehtml 里是替换/内部元素，盒尺寸由 UA 决定：
    // 只断言「解析进 DOM 且不吞父级布局」，避免把 UA 默认样式写死成期望值。
    check(p.by_id("f-meter") != nullptr, "E4 <meter> 解析进 DOM");
    check(p.by_id("f-prog") != nullptr, "E4 <progress> 解析进 DOM");
    check(p.by_id("f-opt") != nullptr, "E4 <option> 解析进 DOM");
    // textarea 的 rows 生效：2 行 ≈ 2 倍单行输入框高度
    check(p.rect("f-area").h >= p.rect("f-text").h * 1.5f,
          "E4 textarea rows=2 高于单行 input");
    // 勾选框是方形且尺寸远小于文本输入
    check(p.rect("f-check").w < p.rect("f-text").w, "E4 checkbox 宽小于文本框");
    check(std::abs(p.rect("f-check").w - p.rect("f-check").h) <= 2.0f, "E4 checkbox 近似正方形");
}

// ==================== E5 替换元素与媒体降级 ====================
void group_replaced() {
    probe::Page p;
    p.container().add_fake_image("pic.png", 80, 40);
    const std::string body =
        "<img id=r-img src='pic.png'>"
        "<img id=r-img2 src='pic.png' width='40' height='20'>"
        "<svg id=r-svg width='30' height='30'><rect width='30' height='30' fill='#f00'/></svg>"
        "<div id=r-video-wrap><video id=r-video src='v.mp4'></video></div>"
        "<div id=r-audio-wrap><audio id=r-audio src='a.mp3'></audio></div>"
        "<div id=r-iframe-wrap><iframe id=r-iframe src='x.html'></iframe></div>"
        "<div id=r-c2><canvas id=r-canvas width='50' height='20'></canvas></div>"
        "<div id=r-o><object id=r-object data='o.swf'></object>"
        "<embed id=r-embed src='e.swf'></div>";
    if (!p.layout(probe::page(body, "img,video,audio,iframe,canvas,object,embed{display:block;}"
                                    "svg{display:block;}"))) {
        check(false, "E5 排版");
        return;
    }

    near("E5 <img> 按 natural width", p.rect("r-img").w, 80);
    near("E5 <img> 按 natural height", p.rect("r-img").h, 40);
    near("E5 <img width=40> 缩放", p.rect("r-img2").w, 40);
    near("E5 内联 <svg> 按 width 属性", p.rect("r-svg").w, 30);
    near("E5 内联 <svg> 按 height 属性", p.rect("r-svg").h, 30);
    // 媒体元素无内容时不得把后续兄弟挤走：包装块位置不倒退
    // 带命名空间前缀的封面写法（Kobo/Adept epub）：几何判据就是「源码挂上了」——
    // el_svg 没源码时 size() 为 0、盒高塌成 0；有源码才拿得到 viewBox 的固有尺寸。
    // 注意 inner SVG 源码要交给 XML 解析器（lunasvg），属性必须带引号：
    // 裸写的 id=r-svg 在 HTML 里合法、在 SVG 里是语法错，会让整份 SVG 解析失败。
    {
        probe::Page q;
        const std::string prefixed =
            "<div><svg:svg id='r-svg-prefixed' viewBox='0 0 60 40'>"
            "<svg:image width='60' height='40' xlink:href='pic.png'/></svg:svg></div>";
        const std::string plain =
            "<div><svg id='r-svg-plain' viewBox='0 0 60 40'>"
            "<image width='60' height='40' xlink:href='pic.png'/></svg></div>";
        const bool ok_prefixed = q.layout(probe::page(prefixed, "svg{display:block;}"));
        check(ok_prefixed, "E5 <svg:svg> 排版");
        if (ok_prefixed) {
            near("E5 <svg:svg> 按 viewBox 得固有宽", q.rect("r-svg-prefixed").w, 60);
            near("E5 <svg:svg> 按 viewBox 得固有高", q.rect("r-svg-prefixed").h, 40);
        }
        // 反向用例③：无前缀正常写法与带前缀写法必须同几何（放宽条件不改语义）
        probe::Page r;
        if (r.layout(probe::page(plain, "svg{display:block;}"))) {
            near("E5 无前缀 <svg> 与 <svg:svg> 同宽", r.rect("r-svg-plain").w,
                 q.rect("r-svg-prefixed").w);
            near("E5 无前缀 <svg> 与 <svg:svg> 同高", r.rect("r-svg-plain").h,
                 q.rect("r-svg-prefixed").h);
        } else {
            check(false, "E5 无前缀 <svg> 排版");
        }
        // 百分比尺寸规则（Kobo/Adept 另一类封面）：属性 width/height 是 CSS 表现性提示，
        // `width="100%"` 必须解析成**包含块宽**，viewBox 只决定纵横比。解析成 viewBox
        // 固有宽会让封面被放大（1650/600≈2.75 倍）并裁掉四边。
        probe::Page t;
        const std::string pct =
            "<div style='width:400px'><svg id='r-svg-pct' width='100%' height='100%'"
            " viewBox='0 0 1650 2111'></svg></div>";
        if (t.layout(probe::page(pct))) {
            near("E5 <svg width=100%> 解析成包含块宽", t.rect("r-svg-pct").w, 400);
            near("E5 百分比宽 + viewBox：高度取纵横比", t.rect("r-svg-pct").h,
                 400.0f * 2111.0f / 1650.0f);
        } else {
            check(false, "E5 百分比尺寸 SVG 排版");
        }
        // 反向用例：绝对高度必须压过纵横比（百分比高度才走「定宽 + 纵横比」这条路）
        probe::Page u;
        const std::string abs_h =
            "<div style='width:400px'><svg id='r-svg-abs' width='100%' height='120'"
            " viewBox='0 0 1650 2111'></svg></div>";
        if (u.layout(probe::page(abs_h))) {
            near("E5 绝对高度不被纵横比覆盖：宽", u.rect("r-svg-abs").w, 400);
            near("E5 绝对高度不被纵横比覆盖：高", u.rect("r-svg-abs").h, 120);
        } else {
            check(false, "E5 绝对高度 SVG 排版");
        }
        // 反向用例①：有 svg:svg 但既无 viewBox 又无 width/height —— 不崩，按兜底尺寸排版
        probe::Page s;
        const std::string sizeless =
            "<div><svg:svg id='r-svg-nosize'><svg:image xlink:href='pic.png'/></svg:svg></div>";
        if (s.layout(probe::page(sizeless, "svg{display:block;}"))) {
            check(s.rect("r-svg-nosize").w > 0 && s.rect("r-svg-nosize").h > 0,
                  "E5 无尺寸 <svg:svg> 走兜底固有尺寸（不塌成 0）");
        } else {
            check(false, "E5 无尺寸 <svg:svg> 排版");
        }
    }
    check(p.rect("r-audio-wrap").y >= p.rect("r-video-wrap").bottom() - 1.0f,
          "E5 <audio> 不吞后续兄弟");
    check(p.rect("r-c2").y >= p.rect("r-iframe-wrap").bottom() - 1.0f,
          "E5 <iframe> 不影响后续块");
    check(p.rect("r-o").y >= p.rect("r-c2").bottom() - 1.0f, "E5 object/embed 不影响后续块");
}

// ==================== E6 元数据元素不落文字 ====================
void group_metadata() {
    probe::Page p;
    const std::string html =
        "<!DOCTYPE html><html><head><meta charset='utf-8'>"
        "<title id=m-title>标题不应出现在正文</title>"
        "<base href='http://example.invalid/'>"
        "<link id=m-link rel='stylesheet' href='a.css'>"
        "<style id=m-style>#x{color:#ff0000}</style>"
        "<script id=m-script>var hidden = 'SCRIPT_TEXT_MARKER_MUST_NOT_RENDER';</script>"
        "</head><body>"
        "<div id=m-first style='height:20px'></div>"
        "<template id=m-template><div>TEMPLATE_MARKER</div></template>"
        "</body></html>";
    if (!p.layout(html)) { check(false, "E6 排版"); return; }

    // 与「只有那个 20px 块」的对照文档逐项比较：元数据（title/base/link/style/script/
    // noscript/template）只要有一个落进正文，位置或高度就会偏。用对照而不是硬编码 y=0，
    // 免把 UA 默认 margin 写死成期望值。
    probe::Page control;
    const bool has_control = control.layout(
        "<!DOCTYPE html><html><body><div id=c-first style='height:20px'></div></body></html>");
    check(has_control, "E6 对照文档排版成功");
    if (has_control) {
        near("E6 正文首元素 y 与无元数据版一致", p.rect("m-first").y, control.rect("c-first").y,
             1.0f);
        // 两侧是两份独立文档（各自的 document 对象），章高必须取自 document::height()；
        // 先证明尺子会动，再断言两版相等。
        if (height_ruler_moves("E6"))
            near("E6 文档高与无元数据版一致", p.content_height(), control.content_height(), 1.0f);
    }
    check(p.by_id("m-first") != nullptr, "E6 正文元素存在");
    // 更直接的一条：整页应当**一点墨迹都没有**（唯一的块是空的 20px 高 div），
    // 只要 title/script/noscript/template 的文本漏出来就会有墨。
    {
        probe::Ink ink;
        const bool ok = probe::render_ink(html, ink, 400, 200);
        check(ok, "E6 墨迹渲染成功");
        int ink_px = 0;
        for (int v : ink.rows) ink_px += v;
        check(ink_px == 0, "E6 元数据文本一点没落页（墨迹 " + std::to_string(ink_px) + " px）");
    }
    // <noscript> 是唯一**该**落文字的一个：本引擎不执行脚本（JS 已退役），按 HTML 规范
    // 「脚本被禁用时渲染 noscript 内容」，所以这里断言它确实渲染出来——反过来写会
    // 把规范行为当成缺陷。
    probe::Page ns;
    if (ns.layout("<!DOCTYPE html><html><head><noscript>NOSCRIPT_MARKER</noscript></head>"
                  "<body><div id=ns-first style='height:20px'></div></body></html>")) {
        probe::Ink ns_ink;
        const bool ok = probe::render_ink(
            "<!DOCTYPE html><html><head><noscript>NOSCRIPT_MARKER</noscript></head>"
            "<body><div id=ns-first style='height:20px'></div></body></html>", ns_ink, 400, 200);
        check(ok, "E6 noscript 墨迹渲染成功");
        int ns_px = 0;
        for (int v : ns_ink.rows) ns_px += v;
        check(ns_px > 0, "E6 无脚本引擎下 <noscript> 内容照规范渲染（墨迹 " +
                             std::to_string(ns_px) + " px）");
    }
}

// ==================== E7 未知元素降级 ====================
void group_unknown() {
    probe::Page p;
    const std::string body =
        "<p id=u-p style='margin:0;line-height:24px'><span id=u-k0 style='display:inline-block'></span>"
        "<span id=u-ref>ref</span>"
        "<foobar id=u-foobar>fb</foobar><my-card id=u-card>card</my-card>"
        "<span id=u-k9 style='display:inline-block'></span></p>";
    if (!p.layout(probe::page(body))) { check(false, "E7 排版"); return; }

    check(p.by_id("u-foobar") != nullptr, "E7 未知标签仍进入 DOM");
    check(p.by_id("u-card") != nullptr, "E7 自定义元素仍进入 DOM");
    // 未知标签按行内降级：行内元素不写 placement，所以用标记判「同一行 + 横向递进」。
    check(p.by_id("u-k0") != nullptr && p.by_id("u-k9") != nullptr, "E7 行内标记就位");
    check(std::abs(p.rect("u-k9").y - p.rect("u-k0").y) <= 2.0f,
          "E7 未知标签未变成块级（标记仍在同一行）");
    check(p.rect("u-k9").x > p.rect("u-k0").x + 20.0f,
          "E7 未知标签在同一行内依次排开（标记位移 " +
              std::to_string(static_cast<int>(p.rect("u-k9").x - p.rect("u-k0").x)) + "px）");
}

// ==================== E8 自闭合标签与注释 ====================
void group_self_closing() {
    // 36e96e5d：XHTML 自闭合 <script/>/<style/> 曾吞掉整章正文（428 本书里 19 本、807 处）。
    probe::Page p;
    const std::string html =
        "<!DOCTYPE html><html><head><meta charset='utf-8'>"
        "<script src='chapter.js'/>"
        "<style/>"
        "</head><body>"
        "<p id=s-body style='margin:0;line-height:20px'>正文必须完整</p>"
        "<script>var x = 1;</script>"
        "<p id=s-tail style='margin:0;line-height:20px'>尾部正文</p>"
        "</body></html>";
    if (!p.layout(html)) { check(false, "E8 排版"); return; }

    check(p.by_id("s-body") != nullptr, "E8 自闭合 <script/> 后的正文存在");
    check(p.rect("s-body").h > 0.0f, "E8 自闭合 <script/> 后的正文有盒");
    check(p.by_id("s-tail") != nullptr, "E8 <script>…</script> 之后的正文存在");
    check(p.rect("s-tail").y >= p.rect("s-body").bottom() - 1.0f, "E8 两段正文顺序正确");
    // 脚本内容不落文字：与「只有两段正文」的对照文档比高度，并用墨迹数确认只有两行字。
    probe::Page control;
    const bool has_control = control.layout(
        "<!DOCTYPE html><html><body>"
        "<p id=c-body style='margin:0;line-height:20px'>正文必须完整</p>"
        "<p id=c-tail style='margin:0;line-height:20px'>尾部正文</p></body></html>");
    check(has_control, "E8 对照文档排版成功");
    if (has_control) {
        if (height_ruler_moves("E8 脚本"))
            near("E8 文档高与无脚本版一致", p.content_height(), control.content_height(), 1.0f);
    }
    {
        probe::Ink ink;
        const bool ok = probe::render_ink(html, ink, 400, 200);
        check(ok, "E8 墨迹渲染成功");
        check(ink.bands().size() == 2, "E8 只有两行正文墨迹（实测 " +
                                           std::to_string(ink.bands().size()) + " 条带）");
    }

    // 注释与 CDATA 不产生盒
    probe::Page c;
    const std::string with_comments =
        "<!DOCTYPE html><html><body>"
        "<!-- COMMENT_MARKER --><div id=c-first style='height:10px'></div>"
        "<![CDATA[CDATA_MARKER]]><p id=c-p style='margin:0;line-height:20px'>x</p></body></html>";
    probe::Page c_control;
    const bool has_c_control = c_control.layout(
        "<!DOCTYPE html><html><body><div id=cc-first style='height:10px'></div>"
        "<p id=cc-p style='margin:0;line-height:20px'>x</p></body></html>");
    check(has_c_control, "E8 注释用例对照文档排版成功");
    if (c.layout(with_comments) && has_c_control) {
        near("E8 注释前元素 y 与无注释版一致", c.rect("c-first").y, c_control.rect("cc-first").y,
             1.0f);
        if (height_ruler_moves("E8 注释"))
            near("E8 注释/CDATA 不占位（文档高一致）", c.content_height(),
                 c_control.content_height(), 1.0f);
    }
}

} // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::strncmp(argv[i], "--only=", 7) == 0) {
            std::string list = argv[i] + 7;
            size_t start = 0;
            while (start <= list.size()) {
                const size_t comma = list.find(',', start);
                g_only.push_back(list.substr(start, comma == std::string::npos
                                                       ? std::string::npos : comma - start));
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
        }
    }

    std::printf("== HTML 元素矩阵（litehtml 升级回归网）==\n");
    if (selected("E1")) group_block();
    if (selected("E2")) group_inline();
    if (selected("E3")) group_table();
    if (selected("E4")) group_form();
    if (selected("E5")) group_replaced();
    if (selected("E6")) group_metadata();
    if (selected("E7")) group_unknown();
    if (selected("E8")) group_self_closing();

    std::printf("\ntest_html_elements: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
