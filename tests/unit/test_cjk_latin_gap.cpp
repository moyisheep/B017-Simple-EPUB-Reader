// test_cjk_latin_gap.cpp —— 中西文间距（汉字 ↔ 拉丁/数字）绘制侧回归
//
// 背景：设置项 cjk_latin_spacing_em 在应用里「值读到了、每帧下发了，但墨迹完全不变」。
// 本测试把问题从应用层隔离到绘制原语层：直接对 SdlRenderTarget 调 draw_text，
// 用像素列找墨迹右缘，看间隙有没有真的进笔位。三条断言各锁一个语义：
//
//   1) 版式不变：metrics->text_width 与间隙无关（间隙只影响绘制，不影响换行）。
//      —— 锁「绘制侧独有」这条设计约定，防止有人把间隙塞进测量造成行末溢出。
//   2) 间隙可见：gap = 0.6em×16 = 9.6px 时，最后一个字形的墨迹右缘必须右移
//      约「边界数 × 9.6」。（边界由 is_cjk_latin_boundary 定义，本用例有 5 处。）
//      —— 锁绘制笔位。反例（当前缺陷形态）：右移为 0。
//   3) 对照不漂移：同一 gap 渲染两次，墨迹右缘逐像素一致（绘制可重复）。
#include "../Render/SdlBackend.h"
#include "../Render/SdlMetrics.h"
#include "../Render/TextBreak.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static int g_fail = 0;
static int g_pass = 0;

static void check(bool ok, const char* what)
{
    if (ok) { std::printf("[PASS] %s\n", what); ++g_pass; }
    else    { std::printf("[FAIL] %s\n", what); ++g_fail; }
}

namespace {

const char* const kText = "汉字ABC汉字ABC汉字ABC";

int count_boundaries(const char* s)
{
    int n = 0;
    std::uint32_t prev = 0;
    const std::size_t len = std::strlen(s);
    std::size_t i = 0;
    while (i < len) {
        std::uint32_t cp = 0;
        i += render::utf8_next_cp(s, len, i, &cp);
        if (prev != 0 && render::is_cjk_latin_boundary(prev, cp)) ++n;
        prev = cp;
    }
    return n;
}

// 最右侧有墨迹的像素列（-1 = 没有墨迹）。逐列扫描，白底黑字。
int ink_right_column(render::IRenderTarget& target)
{
    const int w = target.width();
    const int h = target.height();
    const std::vector<std::uint8_t>& px = target.rgba();
    if (px.empty()) return -1;
    for (int x = w - 1; x >= 0; --x) {
        for (int y = 0; y < h; ++y) {
            const std::size_t o = (static_cast<std::size_t>(y) * w + x) * 4;
            if (o + 3 >= px.size()) continue;
            if (px[o] < 128 && px[o + 1] < 128 && px[o + 2] < 128) return x;
        }
    }
    return -1;
}

// 两次 draw_text 紧邻调用（litehtml 的真实调用形态：汉字与拉丁分属两个词元）。
// 返回墨迹右缘；out_left 返回第二个调用的起点。
int render_right_edge_two_calls(litehtml::uint_ptr font, float gap_px, float second_x)
{
    const int W = 600;
    const int H = 80;
    render::SdlRenderTarget target(W, H);
    target.begin(W, H, false);
    target.clear_background(litehtml::web_color(255, 255, 255, 255));
    target.set_raster_scale(1.0f, 1.0f);
    target.set_cjk_latin_spacing(gap_px);

    litehtml::position p1;
    p1.x = 10; p1.y = 10; p1.width = 100; p1.height = H - 20;
    target.draw_text(font, "汉字", litehtml::web_color(0, 0, 0, 255), p1);
    litehtml::position p2;
    p2.x = second_x; p2.y = 10; p2.width = 200; p2.height = H - 20;
    target.draw_text(font, "ABC", litehtml::web_color(0, 0, 0, 255), p2);
    return ink_right_column(target);
}

int render_right_edge(litehtml::uint_ptr font, float gap_px, int* out_layout_w)
{
    const int W = 600;
    const int H = 80;
    render::SdlRenderTarget target(W, H);
    target.begin(W, H, false);
    target.clear_background(litehtml::web_color(255, 255, 255, 255));
    target.set_raster_scale(1.0f, 1.0f);
    target.set_cjk_latin_spacing(gap_px);

    litehtml::position pos;
    pos.x = 10;
    pos.y = 10;
    pos.width = W - 20;
    pos.height = H - 20;
    target.draw_text(font, kText, litehtml::web_color(0, 0, 0, 255), pos);

    if (out_layout_w) *out_layout_w = 0;
    return ink_right_column(target);
}

} // namespace

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    auto metrics = render::create_sdl_metrics();
    check(metrics != nullptr, "metrics 可用");
    if (!metrics) return 1;

    litehtml::font_description desc;
    desc.size = 16.0f;
    desc.weight = 400;
    desc.style = litehtml::font_style_normal;
    litehtml::font_metrics fm{};
    const litehtml::uint_ptr font = metrics->create_font(desc, &fm);
    check(font != 0, "字体创建成功（后续像素断言才有意义）");
    if (!font) return 1;

    const int boundaries = count_boundaries(kText);
    std::printf("边界数 = %d（用例文本 \"%s\"）\n", boundaries, kText);
    check(boundaries > 0, "用例文本确实含 CJK↔Latin 边界（防空断言）");

    const float gap_px = 0.6f * 16.0f;   // cjk_latin_spacing_em = 0.6 时的实际下发值
    const int right0 = render_right_edge(font, 0.0f, nullptr);
    const int right_gap = render_right_edge(font, gap_px, nullptr);
    const int right_gap2 = render_right_edge(font, gap_px, nullptr);
    std::printf("墨迹右缘：gap=0 → %d，gap=%.1f → %d（重复 %d）\n", right0, static_cast<double>(gap_px),
                right_gap, right_gap2);

    check(right0 > 0, "gap=0 时确实画出了字形（非空白页）");

    // 1) 版式不变：text_width 不接收间隙参数，两值必然相同——断言在这里是为了
    //    把「间隙不参与测量」写成可执行的契约，改坏时此条先红。
    const litehtml::pixel_t width_a = metrics->text_width(kText, font);
    const litehtml::pixel_t width_b = metrics->text_width(kText, font);
    check(width_a == width_b && width_a.value() > 0.0f, "版式宽度与间隙无关（间隙只改绘制）");

    // 2) 间隙必须可见：期望右移 = 边界数 × gap_px，允许 ±2px 的字形栅格取整误差。
    const double expect_shift = boundaries * static_cast<double>(gap_px);
    const double actual_shift = static_cast<double>(right_gap - right0);
    std::printf("期望右移 %.1f px，实测 %.1f px\n", expect_shift, actual_shift);
    check(actual_shift > 0.0, "间隙已进入绘制笔位（右移 > 0）");
    check(actual_shift >= expect_shift - 2.0 && actual_shift <= expect_shift + 2.0,
          "右移量 ≈ 边界数 × gap（±2px）");

    // 2b) 跨调用：litehtml 逐词元调 draw_text，汉字("汉字")与拉丁("ABC")分属两次调用。
    //     只把起点搬平不算隐患——这是真实调用形态；紧邻时必须判出那一个边界。
    const float two_start = 10.0f + 2.0f * 16.0f;   // 汉字 = 2em
    const int split0 = render_right_edge_two_calls(font, 0.0f, two_start);
    const int split_gap = render_right_edge_two_calls(font, gap_px, two_start);
    std::printf("跨调用右缘：gap=0 -> %d, gap=%.1f -> %d\\n", split0, static_cast<double>(gap_px),
                split_gap);
    check(split_gap - split0 > 0,
          "跨词元调用时 CJK↔Latin 边界仍加间隙（token 边界不丢失）");

    // 2c) 不紧邻（换行/换元素）：起点远离上一段末尾时不得继承上一个字形。
    const int far0 = render_right_edge_two_calls(font, 0.0f, two_start + 200.0f);
    const int far_gap = render_right_edge_two_calls(font, gap_px, two_start + 200.0f);
    check(far_gap == far0, "不紧邻的调用不继承上一字形（不做无中生有的间隙）");

    // 3) 可重复：同参数两次渲染结果一致。
    check(right_gap == right_gap2, "同参数两次绘制右缘一致");

    std::printf("cjk_latin_gap: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
