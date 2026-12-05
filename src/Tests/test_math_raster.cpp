// Math 批：自有子集栅格化回归
//   1) 分数 / 根号 / 上下标 / 矩阵四类图元出图非空（Skia PNG data URI）
//   2) 超子集标签降级为可读文本并计数；非法 / 空输入不崩
//   3) rewrite_math 经光栅回调注入 <img>，不可用回退 <span> 文本
#include "../Engine/MathLayout.h"
#include "../Engine/MathRasterSkia.h"

#include <cstdio>
#include <string>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static int count_of(const std::string& hay, const std::string& needle) {
    int n = 0; size_t pos = 0;
    while ((pos = hay.find(needle, pos)) != std::string::npos) { ++n; pos += needle.size(); }
    return n;
}

static bool has_radical(const srmath::MathLayout& l) {
    for (const auto& op : l.ops) if (op.kind == srmath::OpKind::Radical) return true;
    return false;
}

int main() {
    const uint32_t fg = 0xFF1A1A1A;

    // 1) 分式：排版 + 光栅化 PNG 非空
    {
        const std::string m =
            "<mfrac><mrow><mi>a</mi><mo>+</mo><mi>b</mi></mrow><mi>c</mi></mfrac>";
        auto l = srmath::layout_mathml(m);
        CHECK(l.ok);
        CHECK(!l.ops.empty());
        std::string uri;
        CHECK(srmath::raster_layout_png(l, fg, uri));
        CHECK(uri.rfind("data:image/png;base64,", 0) == 0);
        CHECK(uri.size() > 40);
    }

    // 2) 根号：含 Radical 图元
    {
        const std::string m =
            "<msqrt><mrow><msup><mi>x</mi><mn>2</mn></msup><mo>+</mo>"
            "<msup><mi>y</mi><mn>2</mn></msup></mrow></msqrt>";
        auto l = srmath::layout_mathml(m);
        CHECK(l.ok);
        CHECK(has_radical(l));
        std::string uri;
        CHECK(srmath::raster_layout_png(l, fg, uri));
        CHECK(uri.size() > 40);
    }

    // 3) 上下标（msubsup）
    {
        const std::string m = "<msubsup><mi>x</mi><mi>i</mi><mn>2</mn></msubsup>";
        auto l = srmath::layout_mathml(m);
        CHECK(l.ok);
        CHECK(l.ops.size() >= 3);
        std::string uri;
        CHECK(srmath::raster_layout_png(l, fg, uri));
        CHECK(uri.size() > 40);
    }

    // 4) 矩阵 3×3：至少 9 个文本图元
    {
        const std::string m =
            "<mtable>"
            "<mtr><mtd><mn>1</mn></mtd><mtd><mn>2</mn></mtd><mtd><mn>3</mn></mtd></mtr>"
            "<mtr><mtd><mn>4</mn></mtd><mtd><mn>5</mn></mtd><mtd><mn>6</mn></mtd></mtr>"
            "<mtr><mtd><mn>7</mn></mtd><mtd><mn>8</mn></mtd><mtd><mn>9</mn></mtd></mtr>"
            "</mtable>";
        auto l = srmath::layout_mathml(m);
        CHECK(l.ok);
        int texts = 0;
        for (const auto& op : l.ops) if (op.kind == srmath::OpKind::Text) ++texts;
        CHECK(texts >= 9);
        std::string uri;
        CHECK(srmath::raster_layout_png(l, fg, uri));
        CHECK(uri.size() > 40);
    }

    // 5) 超子集未知标签：降级计数，alt 非空；空 / 非法不崩；mroot 已支持
    {
        const std::string m = "<math><mfoo><mi>x</mi></mfoo></math>";
        auto l = srmath::layout_mathml(m);
        CHECK(l.unsupported >= 1);
        CHECK(!l.alt.empty());

        auto root = srmath::layout_mathml("<mroot><mi>x</mi><mn>3</mn></mroot>");
        CHECK(root.ok);
        CHECK(root.unsupported == 0);
        CHECK(has_radical(root));

        auto empty = srmath::layout_mathml("");
        CHECK(!empty.ok);
        auto bogus = srmath::layout_mathml("<math><bogus a=\"1\"></bogus></math>");
        CHECK(bogus.unsupported >= 1);  // 未知标签计数；空元素无文本不崩即可
    }

    // 5b) 属性与新增元素：script 缩放 / mathvariant / mspace / mfenced / mover /
    //     mphantom / menclose / mmultiscripts / semantics
    {
        auto sup = srmath::layout_mathml("<msup><mi>x</mi><mn>2</mn></msup>");
        CHECK(sup.ok);
        int mainSize = 0, scriptSize = 0;
        for (const auto& op : sup.ops) {
            if (op.text == "x") mainSize = op.size;
            if (op.text == "2") scriptSize = op.size;
        }
        CHECK(mainSize > 0 && scriptSize > 0 && scriptSize < mainSize);

        auto bold = srmath::layout_mathml("<mi mathvariant=\"bold\">y</mi>");
        CHECK(bold.ok);
        bool sawBold = false;
        for (const auto& op : bold.ops) if (op.text == "y") sawBold = op.bold;
        CHECK(sawBold);
        auto italic = srmath::layout_mathml("<mi>x</mi>");
        bool sawItalic = false;
        for (const auto& op : italic.ops) if (op.text == "x") sawItalic = op.italic;
        CHECK(sawItalic);   // 单字符变量默认斜体

        auto space = srmath::layout_mathml("<mrow><mi>a</mi><mspace width=\"2em\"/><mi>b</mi></mrow>");
        CHECK(space.ok);
        auto narrow = srmath::layout_mathml("<mrow><mi>a</mi><mi>b</mi></mrow>");
        CHECK(space.width > narrow.width);

        auto fenced = srmath::layout_mathml("<mfenced open=\"[\" close=\"]\" separators=\";\">"
                                            "<mi>a</mi><mi>b</mi></mfenced>");
        CHECK(fenced.ok);
        CHECK(fenced.ops.size() >= 4);   // [ a ; b ]

        auto mover = srmath::layout_mathml("<mover><mi>x</mi><mo>^</mo></mover>");
        CHECK(mover.ok);
        auto munder = srmath::layout_mathml("<munder><mo>∑</mo><mi>i</mi></munder>");
        CHECK(munder.ok);

        auto phantom = srmath::layout_mathml("<mphantom><mi>x</mi></mphantom>");
        CHECK(phantom.ok);
        CHECK(phantom.width > 0 && phantom.height > 0);
        int phantomTexts = 0;
        for (const auto& op : phantom.ops) if (op.kind == srmath::OpKind::Text) ++phantomTexts;
        CHECK(phantomTexts == 0);   // 占位不可见

        auto enclosed = srmath::layout_mathml("<menclose notation=\"box\"><mi>x</mi></menclose>");
        CHECK(enclosed.ok);
        int lines = 0;
        for (const auto& op : enclosed.ops) if (op.kind == srmath::OpKind::HLine) ++lines;
        CHECK(lines == 4);   // 矩形四条边

        auto multi = srmath::layout_mathml(
            "<mmultiscripts><mi>T</mi><mi>i</mi><mn>2</mn>"
            "<mprescripts/><mi>j</mi><mn>3</mn></mmultiscripts>");
        CHECK(multi.ok);
        int multiTexts = 0;
        for (const auto& op : multi.ops) if (op.kind == srmath::OpKind::Text) ++multiTexts;
        CHECK(multiTexts >= 5);

        auto sem = srmath::layout_mathml(
            "<semantics><mi>x</mi><annotation encoding=\"TeX\">x</annotation></semantics>");
        CHECK(sem.ok);
        CHECK(sem.unsupported == 0);
        bool semX = false;
        for (const auto& op : sem.ops) if (op.text == "x") semX = true;
        CHECK(semX);
    }

    // 5c) 表格：columnspan/rowspan 与 columnalign 不崩且内容齐全
    {
        const std::string m =
            "<mtable columnalign=\"left right\">"
            "<mtr><mtd columnspan=\"2\"><mi>a</mi></mtd></mtr>"
            "<mtr><mtd rowspan=\"2\"><mi>b</mi></mtd><mtd><mi>c</mi></mtd></mtr>"
            "<mtr><mtd><mi>d</mi></mtd></mtr>"
            "</mtable>";
        auto l = srmath::layout_mathml(m);
        CHECK(l.ok);
        int texts = 0;
        for (const auto& op : l.ops) if (op.kind == srmath::OpKind::Text) ++texts;
        CHECK(texts >= 4);
        std::string uri;
        CHECK(srmath::raster_layout_png(l, fg, uri));
    }

    // 6) rewrite_math：可用回调注入 <img>；空回调回退文本 <span>
    {
        const std::string html =
            "<p>一 <math><mfrac><mi>a</mi><mi>b</mi></mfrac></math> 二</p>";

        auto ok_raster = [&](const srmath::MathLayout& l, std::string& out) {
            return srmath::raster_layout_png(l, fg, out);
        };
        auto r1 = srmath::rewrite_math(html, ok_raster);
        CHECK(r1.stats.mathml_blocks == 1);
        CHECK(r1.stats.rendered == 1);
        CHECK(count_of(r1.html, "<img class=\"sr-math\"") == 1);

        auto r2 = srmath::rewrite_math(html, nullptr);
        CHECK(r2.stats.fallback_text == 1);
        CHECK(count_of(r2.html, "sr-math-fallback") == 1);
    }

    // 6a) rewrite：img 逻辑宽高属性；display=block 块级包装；未知标签强制降级
    {
        auto ok_raster = [&](const srmath::MathLayout& l, std::string& out) {
            return srmath::raster_layout_png(l, fg, out);
        };
        auto r = srmath::rewrite_math("<math><mfrac><mi>a</mi><mi>b</mi></mfrac></math>",
                                      ok_raster);
        CHECK(r.stats.rendered == 1);
        CHECK(r.html.find("width=\"") != std::string::npos);
        CHECK(r.html.find("height=\"") != std::string::npos);
        CHECK(r.html.find("sr-math-block") == std::string::npos);   // 行内不包块

        auto rb = srmath::rewrite_math("<math display=\"block\"><mi>x</mi></math>", ok_raster);
        CHECK(rb.stats.rendered == 1);
        CHECK(rb.html.find("sr-math-block") != std::string::npos);

        auto ru = srmath::rewrite_math("<math><mfoo><mi>x</mi></mfoo></math>", ok_raster);
        CHECK(ru.stats.rendered == 0);
        CHECK(ru.stats.fallback_text == 1);
        CHECK(ru.html.find("sr-math-fallback") != std::string::npos);
    }

    // 6b) rewrite_math：首段前文保留，且整段 <math> 不残留外层标签
    {
        const std::string html =
            "<p>前文一段</p><h2>公式</h2>"
            "<math xmlns=\"http://www.w3.org/1998/Math/MathML\" display=\"block\">"
            "<mfrac><mi>a</mi><mi>b</mi></mfrac></math><p>后文一段</p>";
        auto r = srmath::rewrite_math(html, nullptr);
        CHECK(r.stats.mathml_blocks == 1);
        CHECK(r.html.find("前文一段") != std::string::npos);
        CHECK(r.html.find("后文一段") != std::string::npos);
        CHECK(r.html.find("公式") != std::string::npos);
        CHECK(count_of(r.html, "<math") == 0);
        CHECK(count_of(r.html, "</math>") == 0);
    }

    // 6c) TextMetrics 注入（原生 el_math 路径）：宽度/基线取真实度量
    {
        srmath::TextMetrics tm;
        tm.width = [](const std::string& t, int fs, bool, bool) {
            return static_cast<int>(t.size()) * fs;   // 每字符 = 1em
        };
        tm.ascent = [](int fs, bool, bool) { return fs; };
        tm.descent = [](int, bool, bool) { return 4; };

        auto est = srmath::layout_mathml("<mi>abc</mi>");
        auto real = srmath::layout_mathml("<mi>abc</mi>", &tm, 20);
        CHECK(est.ok && real.ok);
        CHECK(real.width >= 60);
        CHECK(real.width > est.width);
        CHECK(real.baseline == 20);
        CHECK(real.height == 24);

        bool sawBold = false, sawItalic = false;
        tm.width = [&](const std::string& t, int fs, bool b, bool i) {
            sawBold = sawBold || b;
            sawItalic = sawItalic || i;
            return static_cast<int>(t.size()) * fs;
        };
        auto styled = srmath::layout_mathml(
            "<mi mathvariant=\"bold-italic\">z</mi>", &tm, 18);
        CHECK(styled.ok);
        CHECK(sawBold && sawItalic);
    }

    // 7) rewrite_svg：可用回调注入 <img class="sr-svg">；空/失败回调保留原始内联标记
    {
        const std::string html =
            "<p>图一 <svg xmlns=\"http://www.w3.org/2000/svg\" width=\"40\" height=\"40\">"
            "<circle cx=\"20\" cy=\"20\" r=\"16\"/></svg> 尾</p>";

        auto ok_svg = [&](const std::string&, std::string& out) {
            out = "data:image/png;base64,AAA";
            return true;
        };
        auto r1 = srmath::rewrite_svg(html, ok_svg);
        CHECK(r1.stats.svg_blocks == 1);
        CHECK(r1.stats.rendered == 1);
        CHECK(count_of(r1.html, "<img class=\"sr-svg\"") == 1);
        CHECK(count_of(r1.html, "<svg") == 0);

        auto r2 = srmath::rewrite_svg(html, nullptr);
        CHECK(r2.stats.fallback == 1);
        CHECK(count_of(r2.html, "<svg") == 1);

        auto bad_svg = [&](const std::string&, std::string&) { return false; };
        auto r3 = srmath::rewrite_svg(html, bad_svg);
        CHECK(r3.stats.fallback == 1);
        CHECK(count_of(r3.html, "<svg") == 1);
    }

    // 8) raster_svg_png：真实 lunasvg 光栅内联 SVG → PNG data URI 非空；空/非法返回 false
    {
        const std::string svg =
            "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"64\" height=\"64\">"
            "<rect x=\"4\" y=\"4\" width=\"56\" height=\"56\" fill=\"#2a6\"/>"
            "<circle cx=\"32\" cy=\"32\" r=\"18\" fill=\"#fff\"/></svg>";
        std::string uri;
        CHECK(srmath::raster_svg_png(svg, uri));
        CHECK(uri.rfind("data:image/png;base64,", 0) == 0);
        CHECK(uri.size() > 40);

        std::string bad;
        CHECK(!srmath::raster_svg_png("<<<not svg>>>", bad));
        CHECK(!srmath::raster_svg_png("", bad));
    }

    if (g_fail == 0) std::printf("test_math_raster: OK\n");
    return g_fail == 0 ? 0 : 1;
}
