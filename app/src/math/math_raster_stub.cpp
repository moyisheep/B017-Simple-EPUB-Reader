// MathRasterStub.cpp —— Software 后端数学光栅占位实现。
//
// 自有子集栅格化位图仅在 Skia 后端落地（见 MathRasterSkia.cpp）；Software 构建下
// 提供同名符号链接桩，返回 false，调用方（rewrite_math 回调）据此走可读纯文本降级，
// 不在软件后端强行绘制图元。中性桩，无平台 / 后端依赖。
#include "math_raster_skia.h"

namespace srmath {

bool raster_layout_png(const MathLayout&, uint32_t, std::string&) {
    return false;
}

bool raster_svg_png(const std::string&, std::string&) {
    return false;
}

} // namespace srmath
