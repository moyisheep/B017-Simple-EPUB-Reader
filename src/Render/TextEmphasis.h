// TextEmphasis.h —— text-emphasis: dot 的通用绘制助手（横排 under/over）
//
// 为什么放在这里：litehtml 只决定「要不要画」并把整段文本交给容器（见
// document_container::draw_text_emphasis 的注释），因为逐字位置必须用容器自己绘制
// 文本时的那份 advance 数据。本助手把「逐字居中 + 半径随字号」这套算法收敛到一处，
// 容器里只剩三行转发。
//
// 像素口径：半径 = max(1, round(font_size * 0.1))，取整到设备像素；点是填充方块
// （渲染目标只有 fill_rect 一种实心图元，2~3px 下与圆点视觉无差）。under 时点落在
// 文本运行框底部内侧；over 时落在顶部内侧。空白字符不画。
//
// 已知近似（不是疏漏）：渲染目标目前只有 fill_rect 一种实心图元，所以「点」是
// 2r×2r 的方块。16px 字号下 r≈1.6→3px，视觉上就是点；要画真圆需要先给
// IRenderTarget 增加椭圆/圆图元（Skia 侧 drawCircle），那是渲染层的一件事，
// 不在本助手范围内——改动时请同步 HeadlessRenderer 与 SdlBackend 两处实现。
#pragma once

#include "RenderInterfaces.h"

#include <cmath>
#include <cstddef>
#include <cstring>

namespace render {

inline void draw_emphasis_dots(IMetrics& metrics, IRenderTarget& rt, const char* text,
                               litehtml::uint_ptr font, const litehtml::position& pos,
                               litehtml::pixel_t font_size, int position,
                               const litehtml::web_color& color) {
    if (!text || !*text) return;
    const bool under = (position & litehtml::text_emphasis_position_under) != 0;
    // pixel_float_t 同时有 operator float() 和 int/float 两个构造，直接和 0 比较会
    // 三义（C2666）；先落到 float 再判断。
    const float font_px = static_cast<float>(font_size);
    const int radius = (font_px > 0.0f)
                           ? static_cast<int>(std::lround(static_cast<double>(font_px) * 0.1))
                           : 1;
    const int r = radius < 1 ? 1 : radius;
    const float cy = under ? (static_cast<float>(pos.y) + static_cast<float>(pos.height) - r - 1.0f)
                           : (static_cast<float>(pos.y) + r + 1.0f);

    const std::size_t len = std::strlen(text);
    std::size_t byte = 0;
    float prev = 0.0f;
    while (byte < len) {
        const unsigned char c = static_cast<unsigned char>(text[byte]);
        std::size_t step = 1;
        if ((c & 0x80) == 0) step = 1;
        else if ((c & 0xE0) == 0xC0) step = 2;
        else if ((c & 0xF0) == 0xE0) step = 3;
        else if ((c & 0xF8) == 0xF0) step = 4;
        if (byte + step > len) break;

        const bool blank = (c == ' ' || c == '\t' || c == '\n' || c == '\r');
        const std::size_t after = byte + step;
        const float adv = metrics.text_advance_prefix(text, font, after);
        if (!blank && adv > prev) {
            const float cx = static_cast<float>(pos.x) + (prev + adv) * 0.5f;
            rt.fill_rect(cx - static_cast<float>(r), cy - static_cast<float>(r),
                         static_cast<float>(r * 2), static_cast<float>(r * 2), color);
        }
        prev = adv;
        byte = after;
    }
}

} // namespace render
