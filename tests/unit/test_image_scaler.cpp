// SIMP-14 S1：blit_scaled 像素行为单测（程序生成图案，不存二进制基准图）。
//
// 覆盖：1:1 退化逐行拷贝（三种采样器都必须逐字节相等）、dst_rect 偏移裁剪、
//       不透明度混合、盒式不丢行、双线性平滑、预乘求平均无灰边、灰阶渐变单调。
#include "../Render/ImageScaler.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace render;

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

namespace {

struct Image {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> pixels;

    Image(int w, int h, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a)
        : width(w), height(h), pixels(static_cast<std::size_t>(w) * h * 4) {
        for (int i = 0; i < w * h; ++i) {
            pixels[static_cast<std::size_t>(i) * 4 + 0] = r;
            pixels[static_cast<std::size_t>(i) * 4 + 1] = g;
            pixels[static_cast<std::size_t>(i) * 4 + 2] = b;
            pixels[static_cast<std::size_t>(i) * 4 + 3] = a;
        }
    }
    Surface surface() { return Surface{pixels.data(), width, height, static_cast<std::size_t>(width) * 4}; }
    void set(int x, int y, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
        auto* p = pixels.data() + (static_cast<std::size_t>(y) * width + x) * 4;
        p[0] = r; p[1] = g; p[2] = b; p[3] = a;
    }
    const std::uint8_t* at(int x, int y) const {
        return pixels.data() + (static_cast<std::size_t>(y) * width + x) * 4;
    }
};

RectF whole(const Image& image) {
    return RectF{0.0f, 0.0f, static_cast<float>(image.width), static_cast<float>(image.height)};
}

bool blit(Image& dst, const RectI& dst_rect, Image& src, Sampler sampler, int opacity = 255) {
    Surface dst_surface = dst.surface();
    Surface src_surface = src.surface();
    return blit_scaled(dst_surface, dst_rect, src_surface, whole(src), sampler, opacity);
}

} // namespace

int main()
{
    // ---- 1) 1:1 必须退化成逐行拷贝：三种采样器的结果都要与源逐字节相等 ----
    {
        Image src(16, 16, 0, 0, 0, 255);
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 16; ++x) {
                src.set(x, y, static_cast<std::uint8_t>(x * 16), static_cast<std::uint8_t>(y * 16), 128, 255);
            }
        }
        for (Sampler sampler : {Sampler::Nearest, Sampler::Bilinear, Sampler::Box}) {
            Image dst(16, 16, 0, 0, 0, 0);
            CHECK(blit(dst, RectI{0, 0, 16, 16}, src, sampler));
            CHECK(std::memcmp(dst.pixels.data(), src.pixels.data(), src.pixels.size()) == 0);
        }
        // 也校验 sample=Auto 在 1:1 下不被当成未知值（走 identity 分支）。
        Image dst_auto(16, 16, 0, 0, 0, 0);
        CHECK(blit(dst_auto, RectI{0, 0, 16, 16}, src, Sampler::Auto));
        CHECK(std::memcmp(dst_auto.pixels.data(), src.pixels.data(), src.pixels.size()) == 0);
    }

    // ---- 2) dst_rect 偏移 + 裁剪：矩形外一个像素都不能动 ----
    {
        Image src(8, 8, 200, 100, 50, 255);
        Image dst(16, 16, 0, 0, 0, 0);
        CHECK(blit(dst, RectI{4, 4, 8, 8}, src, Sampler::Nearest));
        CHECK(dst.at(3, 3)[3] == 0);
        CHECK(dst.at(12, 12)[3] == 0);
        CHECK(dst.at(4, 4)[0] == 200 && dst.at(4, 4)[3] == 255);
        CHECK(dst.at(11, 11)[0] == 200 && dst.at(11, 11)[3] == 255);
        // 部分越界：目标矩形超出右下边界时只画可见部分，且不崩。
        Image clipped(16, 16, 0, 0, 0, 0);
        CHECK(blit(clipped, RectI{12, 12, 8, 8}, src, Sampler::Nearest));
        CHECK(clipped.at(15, 15)[3] == 255);
    }

    // ---- 3) 不透明度：a = 255*opacity/255 ----
    {
        Image src(4, 4, 255, 255, 255, 255);
        Image dst(4, 4, 0, 0, 0, 0);
        CHECK(blit(dst, RectI{0, 0, 4, 4}, src, Sampler::Nearest, 128));
        const std::uint8_t* p = dst.at(1, 1);
        CHECK(p[0] >= 126 && p[0] <= 130);
        CHECK(p[3] >= 126 && p[3] <= 130);
    }

    // ---- 4) 盒式不丢行：1px 竖线阵列，r=4 下每一列都要有暗像素 ----
    {
        Image src(40, 4, 255, 255, 255, 255);
        for (int y = 0; y < 4; ++y) {
            for (int x = 0; x < 40; x += 5) src.set(x, y, 0, 0, 0, 255);
        }
        Image dst(10, 4, 255, 255, 255, 255);
        CHECK(blit(dst, RectI{0, 0, 10, 4}, src, Sampler::Box));
        int dark_columns = 0;
        for (int x = 0; x < 10; ++x) {
            if (dst.at(x, 1)[0] < 200) ++dark_columns;
        }
        // 黑线在 x = 0,5,...,35；目标每列覆盖源 4 列 [4k, 4k+4)。
        // 只有 k=4（[16,20) 不含 20）与 k=9（[36,40) 不含 40）两列完全无黑线。
        CHECK(dark_columns == 8);           // 面积平均保住 8/10 列；最近邻只剩 2 列

        // 反证：最近邻同比例会丢线（这正是现状的问题）。
        Image nearest_dst(10, 4, 255, 255, 255, 255);
        CHECK(blit(nearest_dst, RectI{0, 0, 10, 4}, src, Sampler::Nearest));
        int nearest_dark = 0;
        for (int x = 0; x < 10; ++x) {
            if (nearest_dst.at(x, 1)[0] < 200) ++nearest_dark;
        }
        CHECK(nearest_dark < dark_columns);
    }

    // ---- 5) 双线性放大必须产生中间值（不是块状） ----
    {
        Image src(2, 2, 0, 0, 0, 255);
        src.set(1, 0, 255, 255, 255, 255);
        src.set(0, 1, 255, 255, 255, 255);
        src.set(1, 1, 0, 0, 0, 255);
        Image bilinear_dst(8, 8, 0, 0, 0, 0);
        CHECK(blit(bilinear_dst, RectI{0, 0, 8, 8}, src, Sampler::Bilinear));
        int mid_tones = 0;
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 8; ++x) {
                const std::uint8_t v = bilinear_dst.at(x, y)[0];
                if (v > 30 && v < 225) ++mid_tones;
            }
        }
        CHECK(mid_tones > 20);

        Image nearest_dst(8, 8, 0, 0, 0, 0);
        CHECK(blit(nearest_dst, RectI{0, 0, 8, 8}, src, Sampler::Nearest));
        int nearest_mid = 0;
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 8; ++x) {
                const std::uint8_t v = nearest_dst.at(x, y)[0];
                if (v > 30 && v < 225) ++nearest_mid;
            }
        }
        CHECK(nearest_mid == 0);
    }

    // ---- 6) 预乘求平均：黑不透明 + 白全透明 → 黑，不能变灰 ----
    {
        Image src(2, 2, 255, 255, 255, 0);          // 全透明白
        src.set(0, 0, 0, 0, 0, 255);                // 一半是黑不透明
        src.set(1, 0, 0, 0, 0, 255);
        Image dst(1, 1, 0, 0, 0, 0);
        CHECK(blit(dst, RectI{0, 0, 1, 1}, src, Sampler::Box));
        const std::uint8_t* p = dst.at(0, 0);
        CHECK(p[0] <= 2 && p[1] <= 2 && p[2] <= 2);   // 未预乘会得到 ~127 的灰
        CHECK(p[3] >= 126 && p[3] <= 130);            // 覆盖率约 50%
    }

    // ---- 7) 灰阶渐变下采样：单调不减，端点不塌 ----
    {
        Image src(256, 1, 0, 0, 0, 255);
        for (int x = 0; x < 256; ++x) {
            const auto v = static_cast<std::uint8_t>(x);
            src.set(x, 0, v, v, v, 255);
        }
        Image dst(16, 1, 0, 0, 0, 0);
        CHECK(blit(dst, RectI{0, 0, 16, 1}, src, Sampler::Box));
        int previous = -1;
        for (int x = 0; x < 16; ++x) {
            const int v = dst.at(x, 0)[0];
            CHECK(v >= previous);
            previous = v;
        }
        CHECK(dst.at(0, 0)[0] <= 10);
        CHECK(dst.at(15, 0)[0] >= 246);
    }

    // ---- 8) 参数非法返回 false ----
    {
        Image src(4, 4, 1, 2, 3, 255);
        Image dst(4, 4, 0, 0, 0, 0);
        CHECK(!blit(dst, RectI{0, 0, 0, 4}, src, Sampler::Nearest));       // 宽 0
        Image empty(0, 0, 0, 0, 0, 0);
        CHECK(!blit(dst, RectI{0, 0, 4, 4}, empty, Sampler::Nearest));     // 空源
        // 完全落在 dst 之外的目标矩形：不崩，返回 false。
        CHECK(!blit(dst, RectI{100, 100, 4, 4}, src, Sampler::Nearest));
    }

    if (g_fail == 0) { std::printf("test_image_scaler: ALL PASS\n"); return 0; }
    std::printf("test_image_scaler: %d FAILURE(S)\n", g_fail);
    return 1;
}
