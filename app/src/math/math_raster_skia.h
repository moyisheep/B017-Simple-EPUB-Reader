// MathRasterSkia.h —— MathLayout 图元 → PNG data URI（Skia 离屏光栅）
//
// 仅在 Skia 后端构建编入；Software 后端下不可用（调用方应回退文本降级）。
#pragma once

#include <cstdint>
#include <string>

#include "math_layout.h"

namespace srmath {

// 把 layout 绘制到离屏 SkSurface，编码为 data:image/png;base64。
// fg 为 0xAARRGGBB 前景色；透明背景。失败返回 false。
bool raster_layout_png(const MathLayout& layout, uint32_t fg, std::string& data_uri_out);

// 内联 SVG 源码经 lunasvg 光栅为 PNG data URI；失败返回 false（调用方保留内联标记降级）。
bool raster_svg_png(const std::string& svg_text, std::string& data_uri_out);

} // namespace srmath
