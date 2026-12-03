// KaTeX 批：MathML → TeX 最小子集转换器回归
//   1) 正常转换：分式 / 根号 / 上下标 / 求和 / 矩阵 / 运算符映射
//   2) 嵌套结构分组正确
//   3) 超子集标签降级为纯文本并计数，不崩
//   4) 空 / 非法输入不崩，ok=false
#include "../Engine/MathMlToTex.h"

#include <cstdio>
#include <string>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static bool contains(const std::string& hay, const std::string& needle) {
    return hay.find(needle) != std::string::npos;
}

int main() {
    // 1) 分式
    {
        const std::string m =
            "<mfrac><mrow><mi>a</mi><mo>+</mo><mi>b</mi></mrow><mi>c</mi></mfrac>";
        auto r = srmath::mathml_to_tex(m);
        CHECK(r.ok);
        CHECK(r.unsupported == 0);
        CHECK(contains(r.tex, "\\frac{") && contains(r.tex, "}{"));
        CHECK(contains(r.tex, "a+b") || contains(r.tex, "a + b"));
        CHECK(contains(r.tex, "c"));
    }

    // 2) 根号嵌套上标
    {
        const std::string m =
            "<msqrt><mrow><msup><mi>x</mi><mn>2</mn></msup>"
            "<mo>+</mo><msup><mi>y</mi><mn>2</mn></msup></mrow></msqrt>";
        auto r = srmath::mathml_to_tex(m);
        CHECK(r.ok);
        CHECK(contains(r.tex, "\\sqrt{"));
        CHECK(contains(r.tex, "x") && contains(r.tex, "^{2}"));
    }

    // 3) msubsup
    {
        const std::string m = "<msubsup><mi>x</mi><mi>i</mi><mn>2</mn></msubsup>";
        auto r = srmath::mathml_to_tex(m);
        CHECK(r.ok);
        CHECK(contains(r.tex, "_{i}") && contains(r.tex, "^{2}"));
    }

    // 4) 求和 munderover
    {
        const std::string m =
            "<munderover><mo>∑</mo><mrow><mi>i</mi><mo>=</mo><mn>1</mn></mrow><mi>n</mi></munderover>";
        auto r = srmath::mathml_to_tex(m);
        CHECK(r.ok);
        CHECK(contains(r.tex, "\\sum"));
        CHECK(contains(r.tex, "_{") && contains(r.tex, "^{"));
    }

    // 5) 矩阵
    {
        const std::string m =
            "<mtable><mtr><mtd><mn>1</mn></mtd><mtd><mn>2</mn></mtd></mtr>"
            "<mtr><mtd><mn>3</mn></mtd><mtd><mn>4</mn></mtd></mtr></mtable>";
        auto r = srmath::mathml_to_tex(m);
        CHECK(r.ok);
        CHECK(contains(r.tex, "\\begin{matrix}"));
        CHECK(contains(r.tex, "1 & 2"));
        CHECK(contains(r.tex, "3 & 4"));
    }

    // 6) 运算符 / 希腊字母映射
    {
        const std::string m = "<mrow><mi>a</mi><mo>≤</mo><mi>b</mi><mo>π</mo></mrow>";
        auto r = srmath::mathml_to_tex(m);
        CHECK(r.ok);
        CHECK(contains(r.tex, "\\le"));
        CHECK(contains(r.tex, "\\pi"));
    }

    // 7) 超子集标签（mroot）降级：不崩，计数，plain 非空
    {
        const std::string m = "<mroot><mi>x</mi><mn>3</mn></mroot>";
        auto r = srmath::mathml_to_tex(m);
        CHECK(!r.ok);
        CHECK(r.unsupported >= 1);
        CHECK(!r.plain.empty());
        CHECK(r.tex.empty());
    }

    // 8) 空 / 非法输入不崩
    {
        auto e = srmath::mathml_to_tex("");
        CHECK(!e.ok);
        // 缺分母的不平衡分式：转换器保持宽松不崩，plain 可读；是否产出 TeX 不做强断言。
        auto bad = srmath::mathml_to_tex("<math><mfrac><mi>a</mi></mfrac>");
        CHECK(!bad.plain.empty());
    }

    if (g_fail) { std::printf("mathml_to_tex: %d FAIL\n", g_fail); return 1; }
    std::printf("mathml_to_tex: OK\n");
    return 0;
}
