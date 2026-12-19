// 宽度原语 SdlFontRec::advance_css 回归 + 等价性证明
//
//  1) 原语（逐码点 advance 累加，与绘制同源）与 metrics 路径 text_width 逐条相等；
//  2) 与旧口径（HarfBuzz 线性 advance 求和）的逐条偏差：打印最大值。
//     —— 这条是「口径是否真的变了」的证据，不是断言门槛：HB 会做 kerning、
//        且 advance 走 26.6 定点后取整，与逐字形 advance 在非整数缩放/带 kern 字面上会差。
//  3) 随机 200 条字符串，种子固定，可复算。
#include "../Render/SdlFont.h"
#include "../Render/SdlMetrics.h"
#include "../Render/TextBreak.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

namespace {

struct Rng {
    std::uint32_t s;
    explicit Rng(std::uint32_t seed) : s(seed ? seed : 1u) {}
    std::uint32_t next()
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    }
    std::size_t below(std::size_t n) { return n ? (next() % n) : 0; }
};

// 混合字母表：ASCII 单词/数字、CJK、中文标点、空格。
const char* const kUnits[] = {
    "a", "b", "Z", "0", "7", "Hello", "1000", "x",
    "你", "好", "中", "文", "排", "版", "世", "界",
    "，", "。", "、", "！", "？", "「", "」", "…",
    " ", " ", "abc", "xyz9", "，。",
};

} // namespace

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // 崩溃时也要看到进度
    auto metrics = render::create_sdl_metrics();
    CHECK(metrics != nullptr);
    if (!metrics) { std::printf("advance_css: FAIL (no metrics)\n"); return 1; }

    litehtml::font_description d;
    d.size = 16.0f;
    d.weight = 400;
    d.style = litehtml::font_style_normal;
    litehtml::font_metrics fm{};
    const litehtml::uint_ptr h = metrics->create_font(d, &fm);
    CHECK(h != 0);
    if (!h) { std::printf("advance_css: FAIL (no font)\n"); return 1; }

    const std::shared_ptr<const render::sdl_detail::SdlFontRec> rec =
        render::sdl_detail::lookup_font(h);
    CHECK(rec != nullptr);
    if (!rec) { std::printf("advance_css: FAIL (no rec)\n"); return 1; }

    Rng rng(0x5EED1234u);
    double maxMetricsDelta = 0.0;   // 原语 vs metrics 路径（重接线后应恒为 0）
    double maxHbDelta = 0.0;        // 原语 vs 旧 HarfBuzz 口径（口径差异证据）
    int nonZeroHb = 0;
    int samples = 0;
    double totalWidth = 0.0;

    for (int iter = 0; iter < 200; ++iter) {
        std::string s;
        const int parts = 1 + static_cast<int>(rng.below(6));
        for (int p = 0; p < parts; ++p) s += kUnits[rng.below(sizeof(kUnits) / sizeof(kUnits[0]))];
        if (s.empty()) s = "a";

        const float prim = rec->advance_css(s.c_str(), s.size());
        const double metric = static_cast<double>(metrics->text_width(s.c_str(), h));
        // 旧口径（HarfBuzz 线性 advance）**仅作对照基准**：它与绘制不同源，实测偏差可达数十
        // 像素，属被替换掉的错误口径。不得用于任何布局决策，也不要把它做成回退路径。
        const float hb = render::sdl_detail::shape_width(rec->base, s.c_str(), s.size(), rec->size);

        const double dMetrics = std::fabs(static_cast<double>(prim) - metric);
        const double dHb = std::fabs(static_cast<double>(prim) - static_cast<double>(hb));
        if (dMetrics > maxMetricsDelta) maxMetricsDelta = dMetrics;
        if (dHb > maxHbDelta) maxHbDelta = dHb;
        if (dHb > 0.5) ++nonZeroHb;
        totalWidth += prim;
        ++samples;
    }

    CHECK(maxMetricsDelta == 0.0);   // 重接线后 metrics 就是原语，必须逐条相等
    CHECK(samples == 200);
    CHECK(totalWidth > 0.0);         // 反向：不能全是 0 宽（字体没解析成功时会是 0）

    // 单码点入口与整串入口同口径
    {
        const float cp1 = rec->advance_css(U'H');
        const float str1 = rec->advance_css("H", 1);
        CHECK(std::fabs(cp1 - str1) < 1e-4f);
        CHECK(cp1 > 0.0f);
        // 整串 = 各码点之和（不可断言的过强假设，仅作参考打印）
        std::printf("advance_css: 'H' cp=%.4f str=%.4f\n", cp1, str1);
    }

    // 整数出口：ceil 语义（宁多留 1px 不裁字）
    {
        const char* probe = "Hello你好";
        const float f = rec->advance_css(probe, std::strlen(probe));
        const int px = rec->advance_css_px(probe, std::strlen(probe));
        CHECK(px == static_cast<int>(std::ceil(f)));
        CHECK(px >= static_cast<int>(f));
    }

    std::printf("advance_css: samples=%d max|prim-metrics|=%.6f max|prim-hb|=%.6f "
                "(hb 偏差>0.5px 的样本 %d 条) total=%.2f\n",
                samples, maxMetricsDelta, maxHbDelta, nonZeroHb, totalWidth);
    std::printf(g_fail ? "advance_css: %d FAIL\n" : "advance_css: OK\n", g_fail);
    metrics->delete_font(h);
    return g_fail ? 1 : 0;
}
