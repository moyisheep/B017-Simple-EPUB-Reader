#pragma once
// MathFontBridge.h —— 数学字体可用性轻量桥接（打破 App→Render 重型头依赖）。
// 仅声明 bool，不引入 FreeType/HarfBuzz/Skia 头；实现在 render 库 SdlFont.cpp。

namespace render {
namespace sdl_detail {
// 数学字体（STIX General，随 exe_dir/fonts 部署）是否成功加载。
bool math_font_available();
} // namespace sdl_detail
} // namespace render
