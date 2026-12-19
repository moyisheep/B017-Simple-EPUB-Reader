// SIMP-14 S2：draw_image_rgba 漏斗化前后的逐像素等价测试。
//
// 参照实现 = S2 之前那段内联循环（语义逐条照抄，不共享新实现任何假设）。
// 被测 = 现在的 SdlRenderTarget::draw_image_rgba（内部走 render::ImageScaler::blit_scaled）。
//
// 只覆盖「整幅不透明 + 无圆角」这条 S2 真正替换的路径；圆角裁切与半透明叠加
// 仍走旧分支，这里只做冒烟（不崩、中心有像素）。
//
// SIMP-19 P1 之后：采样器由调用方按上下文选（Auto → pick_sampler），本文件的参照
// 实现是**最近邻**，因此等价用例显式传 Sampler::Nearest —— 锁的是几何/裁剪/混合
// 语义，不是采样策略。Auto 的档位选择另有一组断言（见文件末尾 Auto 段）。
#include "SdlBackend.h"
#include "ImageScaler.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

namespace {

struct Clip {
    int x0, y0, x1, y1;
};

void reference_blit(std::vector<std::uint8_t>& buf, int width, int height, const Clip& clip,
                    int dx0, int dy0, int dw, int dh,
                    const std::uint8_t* src, int src_w, int src_h, std::size_t stride) {
    for (int j = 0; j < dh; ++j) {
        const int yy = dy0 + j;
        if (yy < clip.y0 || yy >= clip.y1 || yy < 0 || yy >= height) continue;
        const int syi = std::min(src_h - 1, static_cast<int>(static_cast<long long>(j) * src_h / dh));
        const std::uint8_t* srow = src + static_cast<std::size_t>(syi) * stride;
        std::uint8_t* drow = buf.data() + (static_cast<std::size_t>(yy) * width) * 4;
        for (int i = 0; i < dw; ++i) {
            const int xx = dx0 + i;
            if (xx < clip.x0 || xx >= clip.x1 || xx < 0 || xx >= width) continue;
            const int sxi = std::min(src_w - 1, static_cast<int>(static_cast<long long>(i) * src_w / dw));
            const std::uint8_t* s = srow + sxi * 4;
            const int a = static_cast<int>(s[3] * 1.0f);       // op == 1
            std::uint8_t* p = drow + xx * 4;
            if (a >= 255) { p[0] = s[0]; p[1] = s[1]; p[2] = s[2]; p[3] = 255; }
            else if (a > 0) {
                const int inv = 255 - a;
                p[0] = static_cast<std::uint8_t>(std::clamp((s[0] * a + p[0] * inv) / 255, 0, 255));
                p[1] = static_cast<std::uint8_t>(std::clamp((s[1] * a + p[1] * inv) / 255, 0, 255));
                p[2] = static_cast<std::uint8_t>(std::clamp((s[2] * a + p[2] * inv) / 255, 0, 255));
                p[3] = static_cast<std::uint8_t>(std::clamp(a + p[3] * inv / 255, 0, 255));
            }
        }
    }
}

// 源图：16×11，四通道都有变化且含半透明像素（检验 alpha 分支）。
std::vector<std::uint8_t> make_source(int src_w, int src_h) {
    std::vector<std::uint8_t> src(static_cast<std::size_t>(src_w) * src_h * 4);
    for (int y = 0; y < src_h; ++y) {
        for (int x = 0; x < src_w; ++x) {
            auto* p = src.data() + (static_cast<std::size_t>(y) * src_w + x) * 4;
            p[0] = static_cast<std::uint8_t>(x * 13);
            p[1] = static_cast<std::uint8_t>(y * 21);
            p[2] = static_cast<std::uint8_t>((x * y) & 0xFF);
            p[3] = static_cast<std::uint8_t>((x + y) % 4 == 0 ? 128 : 255);   // 每 4 个一个半透明
        }
    }
    return src;
}

struct Case {
    const char* name;
    float x, y, w, h;
    bool clipped;          // 是否 push 一个矩形裁剪
    int clip_x, clip_y, clip_w, clip_h;
};

const Case kCases[] = {
    {"放大 4x 满幅",        0.0f, 0.0f, 64.0f, 48.0f, false, 0, 0, 0, 0},
    {"恒等 1:1",            0.0f, 0.0f, 16.0f, 11.0f, false, 0, 0, 0, 0},
    {"非整数缩放 + 偏移",    5.0f, 3.0f, 27.0f, 19.0f, false, 0, 0, 0, 0},
    {"负原点（左上出界）",  -8.0f, -6.0f, 40.0f, 30.0f, false, 0, 0, 0, 0},
    {"超出右下边界",        40.0f, 30.0f, 60.0f, 40.0f, false, 0, 0, 0, 0},
    {"矩形裁剪内放大",      0.0f, 0.0f, 64.0f, 48.0f, true, 10, 8, 40, 30},
    {"裁剪 + 偏移 + 缩小",  6.0f, 4.0f, 20.0f, 14.0f, true, 4, 2, 30, 26},
};

} // namespace

int main()
{
    const int width = 64;
    const int height = 48;
    const int src_w = 16;
    const int src_h = 11;
    const std::vector<std::uint8_t> source = make_source(src_w, src_h);
    const std::size_t stride = static_cast<std::size_t>(src_w) * 4;

    int case_index = 0;
    for (const Case& item : kCases) {
        render::SdlRenderTarget target(width, height);
        CHECK(target.begin(width, height));

        litehtml::border_radiuses radius{};
        if (item.clipped) {
            litehtml::position clip;
            clip.x = item.clip_x;
            clip.y = item.clip_y;
            clip.width = item.clip_w;
            clip.height = item.clip_h;
            target.push_clip(clip, radius);
        }

        // 参照实现固定最近邻：显式给采样器，避免 Auto 档位把等价断言变成采样对比。
        target.draw_image_rgba(item.x, item.y, item.w, item.h, source.data(), stride, src_h,
                               render::ScaleContext::InlinePhoto, render::Sampler::Nearest);

        // 参照实现从同一初始缓冲出发（begin 后的清屏结果）。
        render::SdlRenderTarget reference(width, height);
        CHECK(reference.begin(width, height));
        std::vector<std::uint8_t> expected = reference.rgba();

        Clip clip{0, 0, width, height};
        if (item.clipped) clip = Clip{item.clip_x, item.clip_y,
                                      item.clip_x + item.clip_w, item.clip_y + item.clip_h};
        reference_blit(expected, width, height, clip,
                       static_cast<int>(std::lround(item.x)), static_cast<int>(std::lround(item.y)),
                       static_cast<int>(std::lround(item.w)), static_cast<int>(std::lround(item.h)),
                       source.data(), src_w, src_h, stride);

        const std::vector<std::uint8_t>& actual = target.rgba();
        int diff_pixels = 0;
        for (std::size_t i = 0; i < expected.size(); i += 4) {
            if (std::memcmp(&expected[i], &actual[i], 4) != 0) ++diff_pixels;
        }
        if (diff_pixels != 0) {
            std::printf("FAIL [%s]: 与参照实现有 %d 个像素不同\n", item.name, diff_pixels);
            ++g_fail;
        }
        ++case_index;
    }
    CHECK(case_index == 7);

    // 圆角裁剪：仍走旧分支，只冒烟（中心必须画上，四角不能画）。
    {
        render::SdlRenderTarget target(width, height);
        CHECK(target.begin(width, height));
        litehtml::border_radiuses radius{};
        radius.top_left_x = 8;
        radius.top_left_y = 8;
        radius.bottom_left_x = 8;
        radius.bottom_left_y = 8;
        radius.top_right_x = 8;
        radius.top_right_y = 8;
        radius.bottom_right_x = 8;
        radius.bottom_right_y = 8;
        litehtml::position pos;
        pos.x = 0;
        pos.y = 0;
        pos.width = width;
        pos.height = height;
        target.push_clip(pos, radius);
        target.draw_image_rgba(0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height),
                               source.data(), stride, src_h);
        const std::vector<std::uint8_t>& pixels = target.rgba();
        const auto* center = pixels.data() + (static_cast<std::size_t>(height / 2) * width + width / 2) * 4;
        CHECK(center[3] == 255);
        const auto* corner = pixels.data();   // (0,0) 在圆角外
        CHECK(corner[3] == 0);
    }

    // Auto 档位接线：4× 放大 + InlinePhoto 必须解析成 Bilinear（与直接 blit_scaled
    // 逐像素一致），证明「按设备像素比值 + 上下文」这条链路真的接上了。
    {
        const int dw4 = width, dh4 = height;   // 目标 = 满幅 = 源图 4× (16×11 → 64×44)
        render::SdlRenderTarget up_target(width, height);
        CHECK(up_target.begin(width, height));
        up_target.draw_image_rgba(0.0f, 0.0f, static_cast<float>(dw4), static_cast<float>(dh4),
                                  source.data(), stride, src_h,
                                  render::ScaleContext::InlinePhoto, render::Sampler::Auto);

        render::SdlRenderTarget ref_target(width, height);
        CHECK(ref_target.begin(width, height));
        std::vector<std::uint8_t> buf_ref = ref_target.rgba();
        render::Surface dst_view;
        dst_view.data = buf_ref.data();
        dst_view.width = width;
        dst_view.height = height;
        dst_view.stride = static_cast<std::size_t>(width) * 4;
        render::Surface src_view;
        src_view.data = const_cast<std::uint8_t*>(source.data());
        src_view.width = src_w;
        src_view.height = src_h;
        src_view.stride = stride;
        const render::RectI dst_rect{ 0, 0, dw4, dh4 };
        const render::RectF src_rect{ 0.0f, 0.0f, static_cast<float>(src_w),
                                      static_cast<float>(src_h) };
        const float ratio = static_cast<float>(src_w) / static_cast<float>(dw4);   // 0.25 → 放大
        CHECK(render::pick_sampler(ratio, render::ScaleContext::InlinePhoto) == render::Sampler::Bilinear);
        CHECK(render::blit_scaled(dst_view, dst_rect, src_view, src_rect,
                                  render::Sampler::Bilinear, 255));
        int diff = 0;
        const auto& got = up_target.rgba();
        for (std::size_t i = 0; i < buf_ref.size(); i += 4)
            if (std::memcmp(&buf_ref[i], &got[i], 4) != 0) ++diff;
        if (diff != 0) {
            std::printf("FAIL [Auto 4x]: 与 Bilinear 参照有 %d 像素不同\n", diff);
            ++g_fail;
        }
    }

    if (g_fail == 0) { std::printf("test_image_funnel_match: ALL PASS (7 等价 + 1 圆角冒烟 + Auto 档位)\n"); return 0; }
    std::printf("test_image_funnel_match: %d FAILURE(S)\n", g_fail);
    return 1;
}
