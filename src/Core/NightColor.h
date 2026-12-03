#pragma once

// ============================================================================
// N2 夜间模式：文档颜色亮度反转（应用侧中性模块）。
//
// 背景：夜间开关只把正文清屏底色换成深色（Theme token content_bg），书内
// CSS/默认色（默认黑字、书内浅色卡片底）未跟随变化，出现黑字黑底不可读。
// 本模块在消费侧容器回调通道对「文字 / 纯色填充 / 边框 / 列表标记」颜色做
// 亮度反转：HSL 空间反转 Lightness，色相 H 与饱和度 S 保持，alpha 不动；
// 图片通道（draw_image / draw_image_rgba）不经此模块，图片不变色、不反相。
//
// 平台中性：仅标准库 + litehtml web_color 类型（布局引擎 ABI，非平台依赖），
// 不含任何 Win32 / wx / 后端引擎头。冻结禁区：third_party/litehtml 与
// Skia/SoftwareBackend 引擎 TU 均未改动。
// ============================================================================

#include <litehtml/web_color.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace nightcolor {

namespace {

// 透明色与 current_color 占位色原样透传（不参与反转）。
inline bool passthrough(const litehtml::web_color& c)
{
    return c.alpha == 0 || c.is_current_color;
}

inline double clamp01(double v)
{
    return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
}

inline int round_byte(double v)
{
    const int i = static_cast<int>(std::round(v * 255.0));
    return std::clamp(i, 0, 255);
}

// HSL 色相分量 → RGB 分量（p/q 为 HSL 反推中间量，t 为色相偏移）。
inline double hue_to_rgb(double p, double q, double t)
{
    if (t < 0.0) t += 1.0;
    if (t > 1.0) t -= 1.0;
    if (t < 1.0 / 6.0) return p + (q - p) * 6.0 * t;
    if (t < 1.0 / 2.0) return q;
    if (t < 2.0 / 3.0) return p + (q - p) * (2.0 / 3.0 - t) * 6.0;
    return p;
}

} // anonymous namespace

// 亮度反转：RGB → HSL，L' = 1 - L，保持 H/S 回到 RGB；alpha 原样保留。
inline litehtml::web_color invert_lightness(const litehtml::web_color& c)
{
    if (passthrough(c)) return c;

    const double r = c.red / 255.0;
    const double g = c.green / 255.0;
    const double b = c.blue / 255.0;

    const double mx = std::max({ r, g, b });
    const double mn = std::min({ r, g, b });
    const double d = mx - mn;
    double h = 0.0;
    double s = 0.0;
    double l = (mx + mn) / 2.0;

    if (d > 1e-9) {
        s = l > 0.5 ? d / (2.0 - mx - mn) : d / (mx + mn);
        if (mx == r)      h = std::fmod((g - b) / d, 6.0);
        else if (mx == g) h = (b - r) / d + 2.0;
        else              h = (r - g) / d + 4.0;
        h *= 60.0;
        if (h < 0.0) h += 360.0;
    }

    l = 1.0 - l;   // 亮度反转：深字 → 浅字，浅底 → 深底

    const double q = l < 0.5 ? l * (1.0 + s) : l + s - l * s;
    const double p = 2.0 * l - q;
    const double hr = h / 360.0;

    const litehtml::web_color out(
        static_cast<litehtml::byte>(round_byte(hue_to_rgb(p, q, hr + 1.0 / 3.0))),
        static_cast<litehtml::byte>(round_byte(hue_to_rgb(p, q, hr))),
        static_cast<litehtml::byte>(round_byte(hue_to_rgb(p, q, hr - 1.0 / 3.0))),
        c.alpha);
    return out;
}

// 夜间开关门控：night=true 时反转，否则原样返回。
inline litehtml::web_color remap(const litehtml::web_color& c, bool night)
{
    return night ? invert_lightness(c) : c;
}

} // namespace nightcolor
