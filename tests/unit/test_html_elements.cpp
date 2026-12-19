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
                            "b-bq", "b-pre", "b-addr", "b-dl", "b-dt", "b-dd", "b-ul", "b-li",
                            "b-ol", "b-hr", "b-section", "b-article", "b-aside", "b-nav",
                            "b-header", "b-footer", "b-main", "b-figure", "b-figcap", "b-center",
                            "b-dir", "b-form", "b-fs", "b-legend"};
    for (const char* id : blocks) has_box(p, id, std::string("E1 <") + id + ">");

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
        "<span id=i-span>span</span><a id=i-a href='#'>a</a><b id=i-b>b</b><i id=i-i>i</i>"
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
    // 同一行：所有行内元素共享基线（|y 差| ≤ 2）
    const float base_y = p.rect("i-span").y;
    int off_line = 0;
    for (const char* id : inlines)
        if (std::abs(p.rect(id).y - base_y) > 2.0f) ++off_line;
    check(off_line == 0, "E2 31 个行内元素同行（偏离基线 " + std::to_string(off_line) + " 个）");

    // 行内元素横向依次排开
    check(p.rect("i-a").x > p.rect("i-span").x, "E2 行内元素 x 递增");
    // sub/sup 相对基线有垂直偏移
    const float base2 = p.rect("i-ref").y;
    check(std::abs(p.rect("i-sub").y - base2) > 1.0f, "E2 <sub> 垂直偏移非 0");
    check(std::abs(p.rect("i-sup").y - base2) > 1.0f, "E2 <sup> 垂直偏移非 0");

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
    near("E3 表格宽 = 320", p.rect("t").w, 320);
    near("E3 fixed 布局首列宽 120", p.rect("t-th").w, 120);
    check(p.by_id("t-col") != nullptr, "E3 <colgroup>/<col> 解析进 DOM");
    near("E3 第二列补满", p.rect("t-td2").w, 200);
    check(p.rect("t-cap").y <= p.rect("t-th").y, "E3 <caption> 在表体之前/之上");
    near("E3 colspan 跨满两列", p.rect("t-span").w, 320);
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
                              "f-submit", "f-btn", "f-select", "f-area", "f-label2", "f-out"};
    for (const char* id : controls) has_box(p, id, std::string("E4 <") + id + ">");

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
        "<noscript>NOSCRIPT_MARKER</noscript>"
        "</head><body>"
        "<div id=m-first style='height:20px'></div>"
        "<template id=m-template><div>TEMPLATE_MARKER</div></template>"
        "</body></html>";
    if (!p.layout(html)) { check(false, "E6 排版"); return; }

    near("E6 正文首元素从 y=0 起（元数据不占位）", p.rect("m-first").y, 0, 1.0f);
    // 若 <script>/<label>/<title> 的文本落进正文，文档高度会明显超过一个 20px 块
    check(p.content_height() <= 40.0f,
          "E6 body 高度仅由 20px 块决定（脚本/标题/模板未落文字），实测 " +
              std::to_string(static_cast<int>(p.content_height())));
    check(p.by_id("m-first") != nullptr, "E6 正文元素存在");
}

// ==================== E7 未知元素降级 ====================
void group_unknown() {
    probe::Page p;
    const std::string body =
        "<p id=u-p style='margin:0;line-height:24px'><span id=u-ref>ref</span>"
        "<foobar id=u-foobar>fb</foobar><my-card id=u-card>card</my-card></p>";
    if (!p.layout(probe::page(body))) { check(false, "E7 排版"); return; }

    check(p.by_id("u-foobar") != nullptr, "E7 未知标签仍进入 DOM");
    check(p.rect("u-foobar").w > 0.0f, "E7 未知标签有盒（按 inline 降级）");
    check(std::abs(p.rect("u-foobar").y - p.rect("u-ref").y) <= 2.0f,
          "E7 未知标签与行内元素同基线（未变成块级）");
    check(p.rect("u-card").x > p.rect("u-foobar").x, "E7 自定义元素在同一行内依次排开");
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
    // 脚本内容本身不落文字：两段正文 + 无附加行 → 高度 ≤ 2 行 + 余量
    check(p.content_height() <= 50.0f,
          "E8 脚本内容未落文字（body 高 " +
              std::to_string(static_cast<int>(p.content_height())) + "）");

    // 注释与 CDATA 不产生盒
    probe::Page c;
    const std::string with_comments =
        "<!DOCTYPE html><html><body>"
        "<!-- COMMENT_MARKER --><div id=c-first style='height:10px'></div>"
        "<![CDATA[CDATA_MARKER]]><p id=c-p style='margin:0;line-height:20px'>x</p></body></html>";
    if (c.layout(with_comments)) {
        near("E8 注释后元素仍在 y=0", c.rect("c-first").y, 0, 1.0f);
        check(c.content_height() <= 40.0f, "E8 注释/CDATA 未落文字");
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
