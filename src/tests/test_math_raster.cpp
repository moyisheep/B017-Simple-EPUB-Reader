// Math 批：自有子集栅格化回归
//   1) 分数 / 根号 / 上下标 / 矩阵四类图元出图非空（Skia PNG data URI）
//   2) 超子集标签降级为可读文本并计数；非法 / 空输入不崩
//   3) rewrite_math 经光栅回调注入 <img>，不可用回退 <span> 文本
#include "MathLayout.h"
#include "MathRasterSkia.h"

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

    // 5) 超子集 mroot：降级计数，alt 非空；空 / 非法不崩
    {
        const std::string m = "<mroot><mi>x</mi><mn>3</mn></mroot>";
        auto l = srmath::layout_mathml(m);
        CHECK(l.unsupported >= 1);
        CHECK(!l.alt.empty());

        auto empty = srmath::layout_mathml("");
        CHECK(!empty.ok);
        auto bogus = srmath::layout_mathml("<math><bogus a=\"1\"></bogus></math>");
        CHECK(bogus.unsupported >= 1);  // 未知标签计数；空元素无文本不崩即可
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

    if (g_fail == 0) std::printf("test_math_raster: OK\n");
    return g_fail == 0 ? 0 : 1;
}
