// SIMP-14 S1：pick_sampler 期望表（纯函数，49 条断言）。
//
// 这张表就是 Auto 的规格书：改任何阈值都必须同步改这里。
// 期望值来自 handoffs/SIMP-14/image-scaler-general-plan.md §3。
#include "../Render/ImageScaler.h"

#include <cstdio>

using namespace render;

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

namespace {

struct Row {
    ScaleContext context;
    const char* name;
    Sampler expected[7];   // 对应 ratios 数组
};

const float kRatios[7] = {0.5f, 0.9f, 1.0f, 1.2f, 2.0f, 3.0f, 4.0f};

const Row kRows[] = {
    // 放大 0.5 / 0.9 | 同一档 1.0 | 轻微缩小 1.2 | 中缩小 2.0 | 大缩小 3.0 / 4.0
    {ScaleContext::PageBitmap, "PageBitmap",
     {Sampler::Bilinear, Sampler::Bilinear, Sampler::Nearest, Sampler::Bilinear,
      Sampler::Box, Sampler::Box, Sampler::Box}},
    {ScaleContext::SpreadSlot, "SpreadSlot",
     {Sampler::Bilinear, Sampler::Bilinear, Sampler::Nearest, Sampler::Bilinear,
      Sampler::Box, Sampler::Box, Sampler::Box}},
    {ScaleContext::InlinePhoto, "InlinePhoto",
     {Sampler::Bilinear, Sampler::Bilinear, Sampler::Nearest, Sampler::Bilinear,
      Sampler::Box, Sampler::Box, Sampler::Box}},
    {ScaleContext::InlineLineArt, "InlineLineArt",
     {Sampler::Nearest, Sampler::Nearest, Sampler::Nearest, Sampler::Bilinear,
      Sampler::Box, Sampler::Box, Sampler::Box}},
    {ScaleContext::Background, "Background",
     {Sampler::Bilinear, Sampler::Bilinear, Sampler::Bilinear, Sampler::Bilinear,
      Sampler::Bilinear, Sampler::Box, Sampler::Box}},
    {ScaleContext::Thumbnail, "Thumbnail",
     {Sampler::Bilinear, Sampler::Bilinear, Sampler::Nearest, Sampler::Box,
      Sampler::Box, Sampler::Box, Sampler::Box}},
    {ScaleContext::Marker, "Marker",
     {Sampler::Nearest, Sampler::Nearest, Sampler::Nearest, Sampler::Bilinear,
      Sampler::Bilinear, Sampler::Bilinear, Sampler::Bilinear}},
};

} // namespace

int main()
{
    // ---- 49 条：7 context × 7 ratio ----
    int checked = 0;
    for (const Row& row : kRows) {
        for (int i = 0; i < 7; ++i) {
            const Sampler got = pick_sampler(kRatios[i], row.context);
            if (got != row.expected[i]) {
                std::printf("FAIL pick_sampler(context=%s, ratio=%.2f): 期望 %d，实际 %d\n",
                            row.name, kRatios[i], static_cast<int>(row.expected[i]),
                            static_cast<int>(got));
                ++g_fail;
            }
            ++checked;
        }
    }
    CHECK(checked == 49);

    // ---- 边界与非法值 ----
    CHECK(pick_sampler(0.0f, ScaleContext::PageBitmap) == Sampler::Nearest);
    CHECK(pick_sampler(-1.0f, ScaleContext::PageBitmap) == Sampler::Nearest);
    CHECK(pick_sampler(0.949f, ScaleContext::PageBitmap) == Sampler::Bilinear);   // < 0.95
    CHECK(pick_sampler(0.95f, ScaleContext::PageBitmap) == Sampler::Nearest);
    CHECK(pick_sampler(1.05f, ScaleContext::PageBitmap) == Sampler::Nearest);     // 含上界
    CHECK(pick_sampler(1.051f, ScaleContext::PageBitmap) == Sampler::Bilinear);
    CHECK(pick_sampler(1.33f, ScaleContext::PageBitmap) == Sampler::Box);         // 含下界
    CHECK(pick_sampler(2.5f, ScaleContext::PageBitmap) == Sampler::Box);          // 含上界
    CHECK(pick_sampler(2.51f, ScaleContext::PageBitmap) == Sampler::Box);

    // ---- resolve_sampler：非 Auto 原样返回（用户手选优先） ----
    CHECK(resolve_sampler(Sampler::Nearest, 4.0f, ScaleContext::PageBitmap) == Sampler::Nearest);
    CHECK(resolve_sampler(Sampler::Box, 1.0f, ScaleContext::Marker) == Sampler::Box);
    CHECK(resolve_sampler(Sampler::Auto, 4.0f, ScaleContext::PageBitmap) == Sampler::Box);
    CHECK(resolve_sampler(Sampler::Auto, 1.0f, ScaleContext::InlineLineArt) == Sampler::Nearest);

    if (g_fail == 0) { std::printf("test_image_scaler_pick: ALL PASS (49 表 + 13 边界)\n"); return 0; }
    std::printf("test_image_scaler_pick: %d FAILURE(S)\n", g_fail);
    return 1;
}
