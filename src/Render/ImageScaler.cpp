#include "ImageScaler.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace render {
namespace {

inline std::uint8_t clamp8(int value) {
    return static_cast<std::uint8_t>(value < 0 ? 0 : (value > 255 ? 255 : value));
}

int source_width(const Surface& surface) {
    if (surface.width > 0) return surface.width;
    return static_cast<int>(surface.stride / 4);
}

struct Window {
    int left = 0;
    int top = 0;
    int width = 0;
    int height = 0;
};

Window resolve_window(const Surface& src, const RectF& src_rect) {
    const int src_w = source_width(src);
    Window window;
    if (src_w <= 0 || src.height <= 0) return window;

    int left = static_cast<int>(std::lround(src_rect.x));
    int top = static_cast<int>(std::lround(src_rect.y));
    int width = static_cast<int>(std::lround(src_rect.w));
    int height = static_cast<int>(std::lround(src_rect.h));
    if (width <= 0) width = src_w;
    if (height <= 0) height = src.height;

    left = std::clamp(left, 0, src_w - 1);
    top = std::clamp(top, 0, src.height - 1);
    width = std::min(width, src_w - left);
    height = std::min(height, src.height - top);
    window.left = left;
    window.top = top;
    window.width = width;
    window.height = height;
    return window;
}

// dst 上被裁剪后的目标区间（相对 dst 表面）。
struct Target {
    int left = 0;
    int top = 0;
    int width = 0;
    int height = 0;
    bool empty() const { return width <= 0 || height <= 0; }
};

Target clip_target(const Surface& dst, const RectI& dst_rect) {
    Target target;
    if (!dst.data || dst.width <= 0 || dst.height <= 0) return target;
    const int x0 = std::max(0, dst_rect.x);
    const int y0 = std::max(0, dst_rect.y);
    const int x1 = std::min(dst.width, dst_rect.x + dst_rect.w);
    const int y1 = std::min(dst.height, dst_rect.y + dst_rect.h);
    target.left = x0;
    target.top = y0;
    target.width = x1 - x0;
    target.height = y1 - y0;
    return target;
}

// 夜间图片调暗增益（线程内）：255 = 原样。夜间把纸白压到 0.85 / 0.75，黑场保持 0。
// 实现在匿名命名空间外（文件尾）：对外接口不能有内部链接。
static thread_local int g_dim_gain = 255;

// 单像素混合（straight alpha 源 → straight alpha 目标），与既有 draw_image_rgba 同式。

// gain<255 时先把源 RGB 线性压暗（黑场不动）；gain==255 时与旧实现逐位相同。
inline void blend_pixel(std::uint8_t* dst_pixel, const std::uint8_t* src_pixel, int opacity) {
    const int gain = g_dim_gain;
    const int sr = gain >= 255 ? src_pixel[0] : src_pixel[0] * gain / 255;
    const int sg = gain >= 255 ? src_pixel[1] : src_pixel[1] * gain / 255;
    const int sb = gain >= 255 ? src_pixel[2] : src_pixel[2] * gain / 255;
    const int a = src_pixel[3] * opacity / 255;
    if (a >= 255) {
        dst_pixel[0] = static_cast<std::uint8_t>(sr);
        dst_pixel[1] = static_cast<std::uint8_t>(sg);
        dst_pixel[2] = static_cast<std::uint8_t>(sb);
        dst_pixel[3] = 255;
        return;
    }
    if (a <= 0) return;
    const int inv = 255 - a;
    dst_pixel[0] = clamp8((sr * a + dst_pixel[0] * inv) / 255);
    dst_pixel[1] = clamp8((sg * a + dst_pixel[1] * inv) / 255);
    dst_pixel[2] = clamp8((sb * a + dst_pixel[2] * inv) / 255);
    dst_pixel[3] = clamp8(a + dst_pixel[3] * inv / 255);
}

// ---------------- 四条实现（内层无 switch，便于 MSVC 向量化） ----------------

void blit_nearest(const Surface& dst, const Target& target, const RectI& dst_rect,
                  const Surface& src, const Window& window, int opacity) {
    const int src_w = source_width(src);
    const auto* src_base = src.data;
    std::uint8_t* dst_base = dst.data;

    for (int row = 0; row < target.height; ++row) {
        const int dst_y = target.top + row;
        const int local_y = dst_y - dst_rect.y;
        const int sy = window.top + std::min(window.height - 1,
             static_cast<int>(static_cast<long long>(local_y) * window.height / dst_rect.h));
        const auto* src_row = src_base + static_cast<std::size_t>(sy) * src.stride;
        auto* dst_row = dst_base + static_cast<std::size_t>(dst_y) * dst.stride;
        for (int col = 0; col < target.width; ++col) {
            const int dst_x = target.left + col;
            const int local_x = dst_x - dst_rect.x;
            const int sx = window.left + std::min(window.width - 1,
                 static_cast<int>(static_cast<long long>(local_x) * window.width / dst_rect.w));
            blend_pixel(dst_row + static_cast<std::size_t>(dst_x) * 4,
                        src_row + static_cast<std::size_t>(sx) * 4, opacity);
        }
    }
    (void)src_w;
}

void blit_identity(const Surface& dst, const Target& target, const RectI& dst_rect,
                   const Surface& src, const Window& window, int opacity) {
    const int offset_x = dst_rect.x - window.left;
    const int offset_y = dst_rect.y - window.top;
    std::uint8_t* dst_base = dst.data;
    const auto* src_base = src.data;

    for (int row = 0; row < target.height; ++row) {
        const int dst_y = target.top + row;
        const int sy = dst_y - offset_y;
        if (sy < window.top || sy >= window.top + window.height) continue;
        const auto* src_row = src_base + static_cast<std::size_t>(sy) * src.stride;
        auto* dst_row = dst_base + static_cast<std::size_t>(dst_y) * dst.stride;
        for (int col = 0; col < target.width; ++col) {
            const int dst_x = target.left + col;
            const int sx = dst_x - offset_x;
            if (sx < window.left || sx >= window.left + window.width) continue;
            const auto* src_pixel = src_row + static_cast<std::size_t>(sx) * 4;
            auto* dst_pixel = dst_row + static_cast<std::size_t>(dst_x) * 4;
            if (opacity >= 255 && src_pixel[3] == 255 && g_dim_gain >= 255) {
                std::memcpy(dst_pixel, src_pixel, 4);
            } else {
                blend_pixel(dst_pixel, src_pixel, opacity);
            }
        }
    }
}

// 8.8 定点双线性：4 取样 → 水平两次 lerp → 垂直一次 lerp。
void blit_bilinear(const Surface& dst, const Target& target, const RectI& dst_rect,
                   const Surface& src, const Window& window, int opacity) {
    const int window_w = window.width - 1;
    const int window_h = window.height - 1;
    std::uint8_t* dst_base = dst.data;
    const auto* src_base = src.data;

    for (int row = 0; row < target.height; ++row) {
        const int dst_y = target.top + row;
        const int local_y = dst_y - dst_rect.y;
        const long long fixed_y = (static_cast<long long>(local_y) * 256 * window.height) / dst_rect.h - 128;
        int sy0 = static_cast<int>(fixed_y >> 8);
        int ty = static_cast<int>(fixed_y & 0xFF);
        if (sy0 < 0) { sy0 = 0; ty = 0; }
        if (sy0 > window_h) { sy0 = window_h; ty = 0; }
        const int sy1 = std::min(window_h, sy0 + 1);

        const auto* row0 = src_base + static_cast<std::size_t>(window.top + sy0) * src.stride;
        const auto* row1 = src_base + static_cast<std::size_t>(window.top + sy1) * src.stride;
        auto* dst_row = dst_base + static_cast<std::size_t>(dst_y) * dst.stride;

        for (int col = 0; col < target.width; ++col) {
            const int dst_x = target.left + col;
            const int local_x = dst_x - dst_rect.x;
            const long long fixed_x = (static_cast<long long>(local_x) * 256 * window.width) / dst_rect.w - 128;
            int sx0 = static_cast<int>(fixed_x >> 8);
            int tx = static_cast<int>(fixed_x & 0xFF);
            if (sx0 < 0) { sx0 = 0; tx = 0; }
            if (sx0 > window_w) { sx0 = window_w; tx = 0; }
            const int sx1 = std::min(window_w, sx0 + 1);

            const auto* p00 = row0 + static_cast<std::size_t>(window.left + sx0) * 4;
            const auto* p10 = row0 + static_cast<std::size_t>(window.left + sx1) * 4;
            const auto* p01 = row1 + static_cast<std::size_t>(window.left + sx0) * 4;
            const auto* p11 = row1 + static_cast<std::size_t>(window.left + sx1) * 4;

            std::uint8_t sample[4];
            for (int channel = 0; channel < 4; ++channel) {
                const int top_v = p00[channel] * (256 - tx) + p10[channel] * tx;
                const int bottom_v = p01[channel] * (256 - tx) + p11[channel] * tx;
                sample[channel] = clamp8((top_v * (256 - ty) + bottom_v * ty) >> 16);
            }
            blend_pixel(dst_row + static_cast<std::size_t>(dst_x) * 4, sample, opacity);
        }
    }
}

// 面积平均（盒式）：按覆盖面积加权，缩小任意比例都不丢行。
// 预乘空间累加，避免半透明边缘出现灰边/白边。
void blit_box(const Surface& dst, const Target& target, const RectI& dst_rect,
              const Surface& src, const Window& window, int opacity) {
    std::uint8_t* dst_base = dst.data;
    const auto* src_base = src.data;
    const double ratio_x = static_cast<double>(window.width) / dst_rect.w;
    const double ratio_y = static_cast<double>(window.height) / dst_rect.h;

    for (int row = 0; row < target.height; ++row) {
        const int dst_y = target.top + row;
        const int local_y = dst_y - dst_rect.y;
        const double src_y0 = window.top + local_y * ratio_y;
        const double src_y1 = src_y0 + ratio_y;
        const int iy0 = std::max(window.top, static_cast<int>(std::floor(src_y0)));
        const int iy1 = std::min(window.top + window.height, static_cast<int>(std::ceil(src_y1)));
        auto* dst_row = dst_base + static_cast<std::size_t>(dst_y) * dst.stride;

        for (int col = 0; col < target.width; ++col) {
            const int dst_x = target.left + col;
            const int local_x = dst_x - dst_rect.x;
            const double src_x0 = window.left + local_x * ratio_x;
            const double src_x1 = src_x0 + ratio_x;
            const int ix0 = std::max(window.left, static_cast<int>(std::floor(src_x0)));
            const int ix1 = std::min(window.left + window.width, static_cast<int>(std::ceil(src_x1)));

            double acc_r = 0.0, acc_g = 0.0, acc_b = 0.0, acc_a = 0.0, acc_w = 0.0;
            for (int sy = iy0; sy < iy1; ++sy) {
                const double cover_y = std::min(src_y1, sy + 1.0) - std::max(src_y0, static_cast<double>(sy));
                if (cover_y <= 0.0) continue;
                const auto* src_row = src_base + static_cast<std::size_t>(sy) * src.stride;
                for (int sx = ix0; sx < ix1; ++sx) {
                    const double cover_x = std::min(src_x1, sx + 1.0) - std::max(src_x0, static_cast<double>(sx));
                    if (cover_x <= 0.0) continue;
                    const double weight = cover_x * cover_y;
                    const auto* pixel = src_row + static_cast<std::size_t>(sx) * 4;
                    const double alpha = pixel[3] / 255.0;
                    acc_r += pixel[0] * weight * alpha;
                    acc_g += pixel[1] * weight * alpha;
                    acc_b += pixel[2] * weight * alpha;
                    acc_a += pixel[3] * weight;
                    acc_w += weight;
                }
            }

            std::uint8_t sample[4] = {0, 0, 0, 0};
            if (acc_w > 0.0) {
                const double alpha_divisor = acc_a / 255.0;
                if (alpha_divisor > 1e-9) {
                    sample[0] = clamp8(static_cast<int>(std::lround(acc_r / alpha_divisor)));
                    sample[1] = clamp8(static_cast<int>(std::lround(acc_g / alpha_divisor)));
                    sample[2] = clamp8(static_cast<int>(std::lround(acc_b / alpha_divisor)));
                }
                sample[3] = clamp8(static_cast<int>(std::lround(acc_a / acc_w)));
            }
            blend_pixel(dst_row + static_cast<std::size_t>(dst_x) * 4, sample, opacity);
        }
    }
}

} // namespace

void set_dim_gain(int gain) { g_dim_gain = std::clamp(gain, 0, 255); }
int dim_gain() { return g_dim_gain; }

Sampler pick_sampler(float ratio, ScaleContext context) {
    if (!(ratio > 0.0f)) return Sampler::Nearest;      // NaN / 0 / 负值
    const bool upscale_small = ratio < 0.95f;
    const bool identity = ratio >= 0.95f && ratio <= 1.05f;
    const bool slight = ratio > 1.05f && ratio < 1.33f;
    const bool moderate = ratio >= 1.33f && ratio <= 2.5f;

    switch (context) {
    case ScaleContext::PageBitmap:
    case ScaleContext::SpreadSlot:
    case ScaleContext::InlinePhoto:
        if (upscale_small) return Sampler::Bilinear;
        if (identity) return Sampler::Nearest;
        if (slight) return Sampler::Bilinear;
        if (moderate) return Sampler::Box;
        return Sampler::Box;                            // > 2.5
    case ScaleContext::InlineLineArt:
        if (upscale_small || identity) return Sampler::Nearest;
        if (slight) return Sampler::Bilinear;
        return Sampler::Box;
    case ScaleContext::Background:
        if (upscale_small || identity || slight || moderate) return Sampler::Bilinear;
        return Sampler::Box;
    case ScaleContext::Thumbnail:
        if (upscale_small) return Sampler::Bilinear;
        if (identity) return Sampler::Nearest;
        return Sampler::Box;
    case ScaleContext::Marker:
        if (upscale_small || identity) return Sampler::Nearest;
        return Sampler::Bilinear;
    }
    return Sampler::Bilinear;
}

Sampler resolve_sampler(Sampler requested, float ratio, ScaleContext context) {
    if (requested == Sampler::Auto) return pick_sampler(ratio, context);
    return requested;
}

bool blit_scaled(const Surface& dst, const RectI& dst_rect,
                 const Surface& src, const RectF& src_rect,
                 Sampler sampler, int opacity) {
    if (!src.data || dst_rect.w <= 0 || dst_rect.h <= 0) return false;
    const Target target = clip_target(dst, dst_rect);
    if (target.empty()) return false;
    const Window window = resolve_window(src, src_rect);
    if (window.width <= 0 || window.height <= 0) return false;

    const int clamped_opacity = std::clamp(opacity, 0, 255);
    const Sampler resolved = (sampler == Sampler::Auto || sampler == Sampler::Mipmap)
        ? Sampler::Nearest : sampler;

    if (window.width == dst_rect.w && window.height == dst_rect.h) {
        blit_identity(dst, target, dst_rect, src, window, clamped_opacity);
        return true;
    }
    if (resolved == Sampler::Box) {
        blit_box(dst, target, dst_rect, src, window, clamped_opacity);
        return true;
    }
    if (resolved == Sampler::Bilinear) {
        blit_bilinear(dst, target, dst_rect, src, window, clamped_opacity);
        return true;
    }
    blit_nearest(dst, target, dst_rect, src, window, clamped_opacity);
    return true;
}

} // namespace render
