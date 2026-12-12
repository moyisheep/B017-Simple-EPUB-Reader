#pragma once
// MathFontBridge.h —— 数学字体接口桥接头（打破 Engine→Render 循环依赖）。
//
// SkiaMetrics.h 声明的 math_typeface() / math_font_available() 由 render 库实现，
// 但 Engine/MathRasterSkia.cpp 也需要调用。直接包含 SkiaMetrics.h 会造成
// Engine→Render 反向依赖。本头只提取数学字体相关的两个函数声明，
// 实现仍在 SkiaMetrics.cpp（render 库），Engine 通过本头消费。

#include "include/core/SkFontStyle.h"
#include "include/core/SkRefCnt.h"

class SkTypeface;

namespace render {
namespace skia_detail {

// 数学字面（STIX General，OFL 免费可商用；随应用部署于 exe_dir/fonts）。
// 进程级缓存四样式（regular/bold/italic/bolditalic）；文件缺失时回退默认字面。
sk_sp<SkTypeface> math_typeface(SkFontStyle style);

// 数学字体是否可用（STIX 文件成功加载）；el_math 据此决定族名优先级。
bool math_font_available();

} // namespace skia_detail
} // namespace render
