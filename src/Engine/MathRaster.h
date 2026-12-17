// MathRaster.h —— MathLayout 图元 → PNG data URI（后端无关软件光栅）
#pragma once

#include <cstdint>
#include <string>

#include "MathLayout.h"

namespace srmath {

// 把 layout 绘制到离屏 RGBA 缓冲（FreeType 文本 + 软件画线），编码为 data:image/png;base64。
// fg 为 0xAARRGGBB 前景色；透明背景。失败返回 false。
bool raster_layout_png(const MathLayout& layout, uint32_t fg, std::string& data_uri_out);

// 内联 SVG 源码经 lunasvg 光栅为 PNG data URI；失败返回 false。
bool raster_svg_png(const std::string& svg_text, std::string& data_uri_out);

} // namespace srmath
