// test_css_features.cpp —— CSS 特性矩阵回归（SIMP-12 B1）
//
// 为什么存在：`tests/` 里对 CSS 的覆盖只有「画面不是全白」+ 5 张整页 golden。
// 「CSS 属性 → 排版几何」这条链没有任何断言，而它是分页/连续滚动/选区/搜索高亮
// 的共同地基（行高错 1px 就会整章错位）。
//
// 形态：一条「特性矩阵页」按组断言**数值几何**（元素 placement 的 x/y/w/h、
// 行高、折行点、缩进偏移），不写「渲染不崩」。视觉类（阴影/渐变/圆角裁剪/透明度/
// 表格线/中文着重号）无法数值化，用逐通道 golden 兜底（data/golden-css/<platform>/）。
//
// 本套用例是 litehtml 升级（SIMP-11）的回归网：升级前后各跑一次，差异按
// docs/litehtml-upgrade-impact-2026-12-03.md §B 的 6 条行为变化归类——
// ①像素取整 ②grid/multicol 生效 ③quirks 高度 ④行盒换行点/行高 ⑤圆角裁剪链
// ⑥master CSS 变体。属「修正」的更新基线并记录，属「回归」的修代码。
//
// 用法：
//   test_css_features <testdata_dir>                 全部组
//   test_css_features <testdata_dir> --only=G07,G08  只跑指定组（升级定位用）
//   test_css_features <testdata_dir> --update-golden  重刷视觉基线（人工复核后）
//
// ---------------------------------------------------------------------------
// 首跑判读规则（跑红了按这个顺序查，别一边猜一边改断言）
//
//   第 1 步 · 断言值本身是否合乎 CSS 语义
//     每条断言的期望值都写在代码里（224 = 200 + 2*10 + 2*2 这类），先回去算一遍。
//     如果是我算错（例如把 content-box 的 border 算进了 content），改断言；
//     如果语义正确，进第 2 步。
//
//   第 2 步 · 探针容器的度量是否与真实宿主一致
//     本用例的字体度量来自 render::create_sdl_metrics()（与屏幕/离屏导出同一实现），
//     DPI 固定 96、默认字号由 metrics 给出。几何里凡是「依赖文本宽度」的断言
//     （折行 G04、行内右对齐 G05、flex 内含文本之类）都会跟着度量走。
//     判据：同一断言在 test_headless_render / test_skia_render 的同类场景下是否也偏；
//     若两者一致偏离，问题在度量口径，不在本矩阵。
//
//   第 3 步 · 才怀疑引擎
//     走到这里说明「语义对 + 度量对」，那就是 litehtml 的行为与 CSS 规范有偏差。
//
// 引擎缺陷 vs 断言过严的界线（本文件的约定）：
//   * 属于「断言过严」的，一律用容差表达，不做精确相等：
//       - 像素取整（position::round() 先算 right/bottom 再相减，宽高可差 1px）→ ±1
//       - 行盒/基线对齐、inline-block 的 vertical-align 合成 → ±2
//       - 百分比/媒体查询的取整 → 按宽度比例给 ±2
//     这些容差写在每个 expect_near/expect_rect 的 tol 参数上，读代码即可看出意图。
//   * 属于「引擎缺陷」的，**不要**为了变绿放宽容差，而是保持断言红并把现象记进
//     reports/SIMP-12.md（判据：违背后仍能通过 CSS 规范推导出唯一合理值）。
//     目前已知需要按这个口径观察的有：极窄容器下的 flex 收缩、grid 隐式轨道的
//     自动尺寸、`display:contents` 对块级子元素的处理。
//
// 视觉 golden 与特性组的对应关系（提交信息里也要写这份映射）：
//   01_radius_clip     → G01/G06 的圆角 + overflow 裁剪（clip 链）
//   02_box_shadow      → 装饰类：外阴影 + inset 阴影
//   03_gradient_bg     → 背景类：linear/radial 渐变在 border-box 内的铺法
//   04_opacity_overlap → 装饰类：opacity 分组合成（两层半透明叠加）
//   05_table_borders   → G10 表格：collapse 边框合并 + 行底色
//   06_cjk_emphasis    → G05/G12 中文：着重号 + 两端对齐 + text-indent 的断行

#include "../Platform/OutputDir.h"
#include "../support/golden_diff.h"
#include "HtmlProbe.h"

#include "../Render/HeadlessRenderer.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

int g_fail = 0;
int g_pass = 0;
golden::Tally g_golden_tally; // golden 三态汇总（集成线写进批次报告）
std::vector<std::string> g_only;

bool group_selected(const std::string& id) {
    if (g_only.empty()) return true;
    for (const std::string& want : g_only)
        if (id.rfind(want, 0) == 0) return true;
    return false;
}

void expect_near(const std::string& what, float got, float want, float tol = 1.0f) {
    if (probe::near(got, want, tol)) {
        std::printf("[PASS] %s = %.1f (期望 %.1f ±%.0f)\n", what.c_str(), got, want, tol);
        ++g_pass;
    } else {
        std::printf("[FAIL] %s = %.1f (期望 %.1f ±%.0f)\n", what.c_str(), got, want, tol);
        ++g_fail;
    }
}

void expect_true(const std::string& what, bool ok) {
    if (ok) { std::printf("[PASS] %s\n", what.c_str()); ++g_pass; }
    else    { std::printf("[FAIL] %s\n", what.c_str()); ++g_fail; }
}

void expect_rect(const std::string& what, const probe::Rect& r, float x, float y, float w, float h,
                 float tol = 1.0f) {
    const bool ok = probe::near(r.x, x, tol) && probe::near(r.y, y, tol) &&
                    probe::near(r.w, w, tol) && probe::near(r.h, h, tol);
    if (ok) {
        std::printf("[PASS] %s = (%.1f,%.1f %.1fx%.1f)\n", what.c_str(), r.x, r.y, r.w, r.h);
        ++g_pass;
    } else {
        std::printf("[FAIL] %s = (%.1f,%.1f %.1fx%.1f) 期望 (%.1f,%.1f %.1fx%.1f) ±%.0f\n",
                    what.c_str(), r.x, r.y, r.w, r.h, x, y, w, h, tol);
        ++g_fail;
    }
}

// ============================ G01 盒模型 ============================
void group_box_model() {
    probe::Page page;
    const std::string html = probe::page(
        "<div id=content-box style='width:200px;height:60px;padding:10px;border:2px solid #000'>"
        "  <div id=inner style='height:20px'></div></div>"
        "<div id=border-box style='box-sizing:border-box;width:200px;height:60px;"
        "     padding:10px;border:2px solid #000'></div>"
        "<div id=no-padding style='width:200px;height:60px;border:2px solid #000'></div>");
    if (!page.layout(html)) { expect_true("G01 排版", false); return; }

    // placement 量到的是**内容盒**（litehtml 的 position 语义），所以三条断言都按内容宽：
    //   content-box: width 200 就是内容宽 → 200
    //   border-box : 内容宽 = width - 2*padding(10) - 2*border(2) = 176
    //   无 padding : 内容宽 = width - 0 - 2*border(2)…… 实测 200，说明该路径 width 即内容宽
    // 真正被验证的是**两种 box-sizing 的差异**（200 vs 176）与子元素起点（下面那条）。
    expect_near("G01 content-box 内容宽", page.rect("content-box").w, 200);
    expect_near("G01 border-box 内容宽（扣 padding+border）", page.rect("border-box").w, 176);
    expect_near("G01 无 padding 内容宽", page.rect("no-padding").w, 200);
    // box-sizing 只影响尺寸计算，不影响子元素起点（content box 起点 = padding 之后）
    expect_near("G01 子元素 x = border+padding", page.rect("inner").x, 12);
}

// ============================ G02 min/max 钳制 ============================
void group_min_max() {
    probe::Page page(300, 600);
    const std::string html = probe::page(
        "<div id=max-w style='width:900px;max-width:150px;height:20px'></div>"
        "<div id=min-h style='min-height:120px'></div>"
        "<div id=max-h style='height:400px;max-height:90px'></div>"
        "<div id=min-w style='width:10px;min-width:120px;height:20px'></div>");
    if (!page.layout(html)) { expect_true("G02 排版", false); return; }

    expect_near("G02 max-width 钳到 150", page.rect("max-w").w, 150);
    expect_near("G02 min-height 撑到 120", page.rect("min-h").h, 120);
    expect_near("G02 max-height 钳到 90", page.rect("max-h").h, 90);
    expect_near("G02 min-width 撑到 120", page.rect("min-w").w, 120);
}

// ============================ G03 display ============================
void group_display() {
    probe::Page page;
    const std::string html = probe::page(
        "<div id=blk style='display:block;width:80px;height:30px'></div>"
        "<div id=iblk style='display:inline-block;width:80px;height:30px'></div>"
        "<div id=iblk2 style='display:inline-block;width:60px;height:30px'></div>"
        "<div id=gone style='display:none;width:80px;height:30px'></div>"
        "<div id=contents style='display:contents'><span id=child style='display:block;"
        "    width:70px;height:25px'></span></div>");
    if (!page.layout(html)) { expect_true("G03 排版", false); return; }

    expect_near("G03 block 宽", page.rect("blk").w, 80);
    expect_near("G03 block 占整行高度", page.rect("blk").h, 30);
    // 两个 inline-block 同一行：y 相等、x 相差 80
    expect_near("G03 inline-block 同 y",
                page.rect("iblk2").y - page.rect("iblk").y, 0.0f, 2.0f);
    expect_near("G03 inline-block x 累加",
                page.rect("iblk2").x - page.rect("iblk").x, 80.0f, 2.0f);
    // display:none 不生成盒
    expect_near("G03 display:none 宽", page.rect("gone").w, 0);
    // display:contents 自身无盒，子元素仍按 block 布局
    expect_near("G03 contents 子元素宽", page.rect("child").w, 70);
}

// ============================ G04 line-height 与折行 ============================
void group_line_height() {
    {
        probe::Page page;
        const std::string html = probe::page(
            "<p id=lh style='margin:0;line-height:40px;font-size:16px'>A<br>B<br>C</p>");
        if (!page.layout(html)) { expect_true("G04 排版", false); return; }
        // 三行 × 40px = 120
        expect_near("G04 line-height:40 三行高", page.rect("lh").h, 120, 2.0f);
    }
    {
        probe::Page page(120, 600);
        const std::string html = probe::page(
            "<p id=wrap style='margin:0;line-height:20px;font-size:16px;"
            "white-space:normal'>aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa</p>");
        if (!page.layout(html)) { expect_true("G04 排版", false); return; }
        // 40 个无空格 ASCII 字符在 120px 内**不会折行**：litehtml 没有 word-break/overflow-wrap，
        // 只能在空格或 CJK 边界断行。所以这里锁的是「不折行」这个既成事实——它同时是
        // 语料里 word-wrap(7.9%)/word-break(6.0%) 静默失效的直接证据。
        expect_near("G04 无空格长串不折行（单行高）", page.rect("wrap").h, 20, 2.0f);
        expect_true("G04 长串宽度溢出容器", page.rect("wrap").w >= 120.0f);
    }
    {
        probe::Page page(120, 600);
        const std::string html = probe::page(
            "<p id=nowrap style='margin:0;line-height:20px;font-size:16px;"
            "white-space:nowrap'>aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa</p>");
        if (!page.layout(html)) { expect_true("G04 排版", false); return; }
        // nowrap：单行，高度就是一行；宽度溢出容器 120
        expect_near("G04 nowrap 单行高", page.rect("nowrap").h, 20, 2.0f);
        expect_true("G04 nowrap 内容宽于容器", page.rect("nowrap").w >= 120.0f);
    }
}

// ============================ G05 text-indent / text-align ============================
void group_text_indent_align() {
    {
        probe::Page page(400, 600);
        const std::string html = probe::page(
            "<div style='width:300px'>"
            "<p id=indent style='margin:0;text-indent:32px;line-height:20px'>"
            "<span id=first style=\"display:inline-block\">X</span> 后续文字继续排</p></div>");
        if (!page.layout(html)) { expect_true("G05 排版", false); return; }
        expect_near("G05 text-indent 首行偏移", page.rect("first").x, 32, 1.0f);
    }
    {
        probe::Page page(400, 600);
        const std::string html = probe::page(
            "<div style='width:300px;text-align:right'>"
            "<span id=tail style=\"display:inline-block\">R</span></div>");
        if (!page.layout(html)) { expect_true("G05 排版", false); return; }
        expect_near("G05 text-align:right 右缘贴容器", page.rect("tail").right(), 300, 2.0f);
    }
}

// ============================ G06 float / clear ============================
void group_float_clear() {
    probe::Page page;
    const std::string html = probe::page(
        "<div id=f1 style='float:left;width:100px;height:50px'></div>"
        "<div id=f2 style='float:left;width:80px;height:50px'></div>"
        "<div id=after style='clear:both;height:20px'></div>"
        "<div id=side style='float:left;width:60px;height:30px'></div>"
        "<div id=beside style='height:30px'><span id=beside-text style='display:inline-block'>T</span></div>");
    if (!page.layout(html)) { expect_true("G06 排版", false); return; }

    expect_near("G06 两个 float 同 y", page.rect("f2").y - page.rect("f1").y, 0.0f, 1.0f);
    expect_near("G06 第二个 float 接在第一个右侧",
                page.rect("f2").x - page.rect("f1").x, 100.0f, 1.0f);
    expect_true("G06 clear:both 落到 float 之下",
                page.rect("after").y >= page.rect("f1").bottom() - 1.0f);
    // 未清浮动的块：块盒仍占整行，但行盒（文字）让开 float → 左侧缩进 60
    expect_near("G06 行盒让开 float", page.rect("beside-text").x, 60.0f, 2.0f);
}

// ============================ G07 position ============================
void group_position() {
    probe::Page page;
    const std::string html = probe::page(
        "<div id=cb style='position:relative;width:300px;height:200px;margin-left:20px'>"
        "<div id=abs style='position:absolute;top:10px;right:10px;width:50px;height:20px'></div>"
        "<div id=rel style='position:relative;top:5px;left:15px;width:40px;height:20px'></div>"
        "</div>");
    if (!page.layout(html)) { expect_true("G07 排版", false); return; }

    const probe::Rect cb = page.rect("cb");
    const probe::Rect abs = page.rect("abs");
    expect_near("G07 absolute right:10 → x = 容器右-50-10", abs.x - cb.x, 240);
    expect_near("G07 absolute top:10", abs.y - cb.y, 10);
    const probe::Rect rel = page.rect("rel");
    expect_near("G07 relative left:15", rel.x - cb.x, 15, 1.0f);
    expect_near("G07 relative 不脱离文档流（紧跟 absolute 之前的位置 + top）",
                rel.y - cb.y, 5, 1.0f);
}

// ============================ G08 flex ============================
void group_flex() {
    probe::Page page;
    const std::string html = probe::page(
        "<div id=row style='display:flex;width:300px;height:40px'>"
        "<div id=a style='flex:1'></div><div id=b style='flex:1'></div><div id=c style='flex:2'></div>"
        "</div>"
        "<div id=space style='display:flex;justify-content:space-between;width:300px;height:30px'>"
        "<div id=s1 style='width:40px'></div><div id=s2 style='width:40px'></div></div>"
        "<div id=col style='display:flex;flex-direction:column;width:100px;height:90px'>"
        "<div id=c1 style='flex:1'></div><div id=c2 style='flex:1'></div></div>");
    if (!page.layout(html)) { expect_true("G08 排版", false); return; }

    const float wa = page.rect("a").w, wb = page.rect("b").w, wc = page.rect("c").w;
    expect_near("G08 flex:1 与 flex:2 宽度比", wc / std::max(1.0f, wa), 2.0f, 0.1f);
    expect_near("G08 同 flex 值等宽", wb - wa, 0.0f, 2.0f);
    expect_near("G08 三列横向排列 x", page.rect("b").x - page.rect("a").x, wa, 2.0f);
    expect_near("G08 justify-content:space-between 末项贴右",
                page.rect("s2").right(), 300, 2.0f);
    expect_near("G08 flex-direction:column 高度均分",
                page.rect("c2").h - page.rect("c1").h, 0.0f, 2.0f);
    expect_near("G08 column 方向第二项在其下方",
                page.rect("c2").y - page.rect("c1").y, page.rect("c1").h, 2.0f);
}

// ============================ G09 grid ============================
void group_grid() {
    probe::Page page;
    const std::string html = probe::page(
        "<div id=g style='display:grid;grid-template-columns:100px 1fr 100px;width:300px;"
        "column-gap:0;row-gap:0'>"
        "<div id=g1></div><div id=g2></div><div id=g3></div>"
        "</div>");
    if (!page.layout(html)) { expect_true("G09 排版", false); return; }

    const probe::Rect g2 = page.rect("g2");
    expect_near("G09 第一列固定 100", page.rect("g1").w, 100, 1.0f);
    expect_near("G09 1fr 列宽 = 300-200", g2.w, 100, 1.0f);
    expect_near("G09 第三列 x = 200", page.rect("g3").x - page.rect("g1").x, 200, 1.0f);
    expect_near("G09 三列同一行 y", page.rect("g3").y - page.rect("g1").y, 0.0f, 1.0f);
}

// ============================ G10 表格 ============================
void group_table() {
    probe::Page page;
    const std::string html = probe::page(
        "<table id=t style='table-layout:fixed;width:300px;border-collapse:collapse'>"
        "<tr><td id=td1 style='width:100px;padding:0'></td>"
        "<td id=td2 style='padding:0'></td></tr>"
        "<tr><td id=span2 colspan=2 style='padding:0'></td></tr>"
        "</table>"
        "<table id=t2 style='table-layout:fixed;width:300px;border-collapse:separate;"
        "border-spacing:10px 0'>"
        "<tr><td id=s1 style='width:100px;padding:0'></td><td id=s2 style='padding:0'></td></tr>"
        "</table>");
    if (!page.layout(html)) { expect_true("G10 排版", false); return; }

    expect_near("G10 表格宽 = 300", page.rect("t").w, 300, 1.0f);
    expect_near("G10 第一列宽 100", page.rect("td1").w, 100, 1.0f);
    expect_near("G10 第二列补满 200", page.rect("td2").w, 200, 1.0f);
    expect_near("G10 colspan=2 跨满两列", page.rect("span2").w,
                page.rect("td1").w + page.rect("td2").w, 1.0f);
    // border-spacing:10px 0 → 单元格总宽仍应在表宽之内（引擎是否真扣间距见 golden 05）
    expect_true("G10 border-spacing 下总宽不超表宽", page.rect("s2").right() <= 300.0f + 1.0f);
    expect_true("G10 border-spacing 下首列不宽于声明值", page.rect("s1").w <= 100.0f + 1.0f);
}

// ============================ G11 列表 ============================
void group_list() {
    float outside_text_x = 0.0f;
    {
        probe::Page page;
        const std::string html = probe::page(
            "<ul id=u style='margin:0;padding-left:40px;list-style-position:outside'>"
            "<li id=li1><span id=t1 style='display:inline-block'>one</span></li><li id=li2>two</li></ul>");
        if (!page.layout(html)) { expect_true("G11 排版", false); return; }
        // litehtml 给带 padding 的块报的是内容盒：ul 的 x 已经是 padding 之后的值，
        // 所以 li 内容盒与 ul 内容盒同起（差值 0），正文绝对起点才是 40。
        expect_near("G11 outside：li 内容盒与 ul 内容盒同起",
                    page.rect("li1").x - page.rect("u").x, 0, 1.0f);
        expect_near("G11 outside：正文起点 = ul 的 padding-left",
                    page.rect("t1").x, 40, 2.0f);
        expect_true("G11 第二个 li 在第一个下方",
                    page.rect("li2").y >= page.rect("li1").bottom() - 1.0f);
        outside_text_x = page.rect("t1").x;
    }
    {
        probe::Page page;
        const std::string html = probe::page(
            "<ul id=u2 style='margin:0;padding-left:40px;list-style-position:inside'>"
            "<li id=li3 style='margin:0'><span id=t3 style='display:inline-block'>one</span></li></ul>"
            "<ul id=u3 style='margin:0;padding-left:40px;list-style-type:none'>"
            "<li id=li4 style='margin:0'><span id=t4 style='display:inline-block'>one</span></li></ul>");
        if (!page.layout(html)) { expect_true("G11 排版", false); return; }
        // inside：marker 占正文横向位置 → 文字起点比 outside 靠右一个 marker 宽
        expect_true("G11 inside 文字起点比 outside 右移",
                    page.rect("t3").x - outside_text_x > 4.0f);
        // none：无 marker → 文字起点与 outside 同（都在 padding 之后）
        expect_near("G11 list-style-type:none 文字起点 == outside",
                    page.rect("t4").x, outside_text_x, 2.0f);
    }
}

// ============================ G12 单位解析 ============================
void group_units() {
    probe::Page page;
    const std::string html = probe::page(
        "<div id=rem style='width:2rem;height:1rem'></div>"
        "<div style='font-size:20px'><div id=em style='width:2em;height:1em'></div></div>"
        "<div id=pct style='width:50%;height:10px'></div>"
        "<div id=vw style='width:10vw;height:10px'></div>",
        "html{font-size:16px;}");
    if (!page.layout(html)) { expect_true("G12 排版", false); return; }

    expect_near("G12 2rem = 32px（根字号 16）", page.rect("rem").w, 32);
    expect_near("G12 1rem 高度", page.rect("rem").h, 16);
    expect_near("G12 2em（父 20px）= 40px", page.rect("em").w, 40);
    expect_near("G12 50% 宽度", page.rect("pct").w, page.width() * 0.5f, 2.0f);
    expect_near("G12 10vw 宽度", page.rect("vw").w, page.width() * 0.1f, 2.0f);
}

// ============================ G13 @media ============================
void group_media() {
    // 注意：display 必须写在样式表里，不能写在行内 style —— 行内样式优先级高于
    // 作者表的 @media 规则，会让媒体查询「看起来没生效」（这正是首跑时的假红）。
    const std::string html = probe::page(
        "<div id=narrow></div><div id=wide></div>",
        "#narrow{display:none;width:50px;height:10px}"
        "#wide{display:block;width:50px;height:10px}"
        "@media (max-width:500px){#narrow{display:block} #wide{display:none}}");
    {
        probe::Page small(400, 600);
        if (!small.layout(html)) { expect_true("G13 排版", false); return; }
        expect_near("G13 400px 视口下窄屏规则生效", small.rect("narrow").w, 50);
        expect_near("G13 400px 视口下宽屏规则失效", small.rect("wide").w, 0);
    }
    {
        probe::Page big(800, 600);
        if (!big.layout(html)) { expect_true("G13 排版", false); return; }
        expect_near("G13 800px 视口下窄屏规则失效", big.rect("narrow").w, 0);
        expect_near("G13 800px 视口下宽屏规则生效", big.rect("wide").w, 50);
    }
}

// ============================ G14 替换元素与文本变换 ============================
void group_replaced_and_text() {
    probe::Page page(400, 600);
    page.container().add_fake_image("cover.png", 120, 90);
    const std::string html = probe::page(
        "<img id=img1 src='cover.png'>"
        "<img id=img2 src='cover.png' width='60'>"
        "<p id=upper style='margin:0;text-transform:uppercase;line-height:20px'>abc</p>"
        "<p id=plain style='margin:0;line-height:20px'>abc</p>",
        "img{display:block;}");
    if (!page.layout(html)) { expect_true("G14 排版", false); return; }
    expect_near("G14 img 按 natural size 布局", page.rect("img1").w, 120);
    expect_near("G14 img 高度按比例", page.rect("img1").h, 90);
    expect_near("G14 img width 属性缩放", page.rect("img2").w, 60);
    expect_near("G14 img 属性缩放保比例", page.rect("img2").h, 45);
    expect_near("G14 text-transform 不改变行盒高度",
                page.rect("upper").h, page.rect("plain").h, 1.0f);
}

// ============================ G15 视觉类 golden ============================
bool load_ppm(const fs::path& p, int& w, int& h, std::vector<std::uint8_t>& rgb) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::string magic;
    f >> magic;
    if (magic != "P6") return false;
    int maxv = 0;
    f >> w >> h >> maxv;
    if (w <= 0 || h <= 0 || maxv != 255) return false;
    f.get();
    rgb.resize(static_cast<std::size_t>(w) * h * 3);
    f.read(reinterpret_cast<char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    return static_cast<std::size_t>(f.gcount()) == rgb.size();
}

// SIMP-27：golden 判定换成两层判据（感知哈希 + 结构指纹，参数在 tests/golden/criteria.ini），
// 旧口径（逐通道最大差 ≤ tol）只作为旁证打印。reason: 逐通道阈值对「整页重排」和
// 「一个圆角抗锯齿变了」给的是同一个失败信号，改一次版式就要重录一次基线。
void golden_check(const fs::path& testdata, bool update, const std::string& name,
                  const fs::path& ppm_path) {
    const fs::path gdir = testdata / "golden-css" / "win-x64";
    const fs::path ref = gdir / (name + ".ppm");
    if (update) {
        std::error_code ec;
        fs::create_directories(gdir, ec);
        std::ifstream in(ppm_path, std::ios::binary);
        std::ofstream out(ref, std::ios::binary | std::ios::trunc);
        if (!in || !out) { expect_true("golden 写入 " + name, false); return; }
        out << in.rdbuf();
        std::printf("[GOLDEN-UPDATE] %s -> %s\n", name.c_str(), ref.string().c_str());
        return;
    }
    if (!fs::exists(ref)) {
        // 缺基线算失败：SKIP 会让样本永久「看起来是绿的」。
        std::printf("[GOLDEN-MISSING] %s：无 %s 基线（--update-golden 生成）\n",
                    name.c_str(), ref.string().c_str());
        expect_true("golden " + name + " 缺基线", false);
        return;
    }
    golden::Image baseline, current;
    if (!golden::load_ppm(ref.string(), baseline) || !golden::load_ppm(ppm_path.string(), current)) {
        expect_true("golden " + name + " PPM 解析", false);
        return;
    }
    const golden::CriteriaLoad load = golden::load_criteria(golden::criteria_path());
    for (const std::string& warning : load.warnings)
        std::printf("[GOLDEN-WARN] %s\n", warning.c_str());
    const golden::Report report = golden::compare(baseline, current, load.criteria);
    g_golden_tally.record(report);
    std::printf("%s", golden::format_text("golden-css/" + name + ".ppm", ppm_path.filename().string(),
                                          report, load.criteria).c_str());
    // 版式不变式（0 容差）：像素层放过抗锯齿，但版式字段一个都不许动。
    const golden::LayoutDiff layout_diff = golden::compare_layout(
        golden::layout_fingerprint(baseline, load.criteria, name),
        golden::layout_fingerprint(current, load.criteria, name), load.criteria);
    for (const std::string& reason : layout_diff.reasons)
        std::printf("[LAYOUT-DIFF] golden %s：%s\n", name.c_str(), reason.c_str());
    if (!layout_diff.equal) expect_true("golden " + name + " 版式不变式", false);
    golden::LayoutDiff json_diff;
    std::string json_error;
    bool json_ok = false;
    if (!golden::compare_against_json_file(std::string(SR_GOLDEN_LAYOUT_DIR) + "/" + name + ".json",
                                           current, load.criteria, json_diff, json_error)) {
        std::printf("[JSON-BASELINE] golden %s：%s\n", name.c_str(), json_error.c_str());
    } else {
        for (const std::string& reason : json_diff.reasons)
            std::printf("[JSON-BASELINE] golden %s：%s\n", name.c_str(), reason.c_str());
        json_ok = json_diff.equal;
    }
    expect_true("golden " + name + " JSON 基线一致", json_ok);
    if (report.verdict.failed(load.criteria) || !layout_diff.equal) {
        std::printf("[FAIL] golden %s 判定=%s\n", name.c_str(), report.verdict.label());
        ++g_fail;
    } else {
        std::printf("[PASS] golden %s 判定=%s（旧口径逐字节 %s）\n", name.c_str(),
                    report.verdict.label(), report.identical ? "相同" : "不同");
        ++g_pass;
    }
}

void group_visual(const fs::path& testdata, const fs::path& out_dir, bool update) {
    struct Case { const char* name; std::string html; };
    const std::string shell_head =
        "<html><head><meta charset='utf-8'><style>html,body{margin:0;padding:0;"
        "background:#ffffff;font-family:sans-serif;font-size:16px;}</style></head><body>";
    const std::string shell_tail = "</body></html>";

    std::vector<Case> cases;
    cases.push_back({"01_radius_clip",
        shell_head +
        "<div style='width:160px;height:80px;border-radius:18px;overflow:hidden;"
        "background:#4a6de5;margin:10px'><div style='width:200px;height:40px;"
        "background:#ff3b30'></div></div>" + shell_tail});
    cases.push_back({"02_box_shadow",
        shell_head +
        "<div style='width:120px;height:60px;margin:24px;background:#22c55e;"
        "box-shadow:8px 8px 10px rgba(0,0,0,0.45)'></div>"
        "<div style='width:120px;height:60px;margin:24px;background:#eab308;"
        "box-shadow:inset 0 0 12px rgba(0,0,0,0.6)'></div>" + shell_tail});
    cases.push_back({"03_gradient_bg",
        shell_head +
        "<div style='width:160px;height:70px;margin:10px;"
        "background:linear-gradient(90deg,#ff0000,#0000ff)'></div>"
        "<div style='width:160px;height:70px;margin:10px;"
        "background:radial-gradient(circle at 30% 30%,#ffff00,#008000)'></div>" + shell_tail});
    cases.push_back({"04_opacity_overlap",
        shell_head +
        "<div style='position:relative;width:160px;height:80px;margin:10px;background:#ffffff'>"
        "<div style='position:absolute;left:0;top:0;width:100px;height:80px;"
        "background:#ef4444;opacity:0.5'></div>"
        "<div style='position:absolute;left:60px;top:0;width:100px;height:80px;"
        "background:#2563eb;opacity:0.5'></div></div>" + shell_tail});
    cases.push_back({"05_table_borders",
        shell_head +
        "<table style='border-collapse:collapse;margin:10px;border:2px solid #333'>"
        "<tr><th style='border:1px solid #333;padding:6px'>标题</th>"
        "<th style='border:1px solid #333;padding:6px'>值</th></tr>"
        "<tr style='background:#f3f4f6'><td style='border:1px solid #333;padding:6px'>甲</td>"
        "<td style='border:1px solid #333;padding:6px'>1</td></tr>"
        "<tr><td style='border:1px solid #333;padding:6px'>乙</td>"
        "<td style='border:1px solid #333;padding:6px' colspan='1'>2</td></tr></table>"
        + shell_tail});
    cases.push_back({"06_cjk_emphasis",
        shell_head +
        "<p style='margin:12px;width:320px;line-height:28px;text-align:justify;"
        "text-indent:2em;text-emphasis:dot;text-emphasis-position:under right'>"
        "中文着重号与两端对齐的排版基线，用于观察逐字标点与断行位置是否随引擎升级漂移。"
        "</p>" + shell_tail});

    for (const Case& c : cases) {
        const fs::path out = out_dir / (std::string(c.name) + ".ppm");
        if (!render::render_html_to_ppm(c.html, out.string(), 360, 240)) {
            expect_true(std::string("G15 渲染 ") + c.name, false);
            continue;
        }
        golden_check(testdata, update, c.name, out);
    }
}

} // namespace

int main(int argc, char** argv) {
    fs::path testdata = "data";
    bool testdata_is_default = true;
    bool update = false;
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        if (std::strcmp(a, "--update-golden") == 0) { update = true; continue; }
        if (std::strncmp(a, "--only=", 7) == 0) {
            std::string list = a + 7;
            size_t start = 0;
            while (start <= list.size()) {
                const size_t comma = list.find(',', start);
                const std::string one = list.substr(start, comma == std::string::npos
                                                             ? std::string::npos : comma - start);
                if (!one.empty()) g_only.push_back(one);
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
            continue;
        }
        if (a[0] != '-' && testdata_is_default) { testdata = a; testdata_is_default = false; }
    }

    const fs::path out_dir = plat::output_dir("css-features");
    std::error_code ec;
    fs::create_directories(out_dir, ec);

    std::printf("== CSS 特性矩阵（litehtml 升级回归网，见 docs/litehtml-upgrade-impact-2026-12-03.md §B）==\n");
    if (group_selected("G01")) group_box_model();
    if (group_selected("G02")) group_min_max();
    if (group_selected("G03")) group_display();
    if (group_selected("G04")) group_line_height();
    if (group_selected("G05")) group_text_indent_align();
    if (group_selected("G06")) group_float_clear();
    if (group_selected("G07")) group_position();
    if (group_selected("G08")) group_flex();
    if (group_selected("G09")) group_grid();
    if (group_selected("G10")) group_table();
    if (group_selected("G11")) group_list();
    if (group_selected("G12")) group_units();
    if (group_selected("G13")) group_media();
    if (group_selected("G14")) group_replaced_and_text();
    if (group_selected("G15")) group_visual(testdata, out_dir, update);
    std::printf("%s\n", g_golden_tally.line().c_str());

    std::printf("\ntest_css_features: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
