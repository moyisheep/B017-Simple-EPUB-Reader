#pragma once
// MathFontBridge.h —— 数学字体可用性轻量桥接（打破 App→Render 重型头依赖）。
// 仅声明少量 POD 接口，不引入 FreeType/HarfBuzz/Skia 头；实现在 render 库 SdlFont.cpp。

#include <litehtml/types.h>

namespace render {
namespace sdl_detail {
// 数学字体（STIX General，随 exe_dir/fonts 部署）是否成功加载。
bool math_font_available();

// 文本墨迹包围盒（CSS px，相对笔位原点：x 自起笔位、y 自基线、向下为正）。
// 逐码点取字形 ink box（FT_Glyph bbox，与绘制同一字面链）后并集；没有任何可见墨迹
// （纯空格）返回 false。**这是「盒 ≠ 墨迹」的唯一修法**：间隔、顶线右端、重音贴合
// 都必须按墨迹量，按 ascent/advance 量会随字形差 0.3em（SIMP-52/59）。
bool text_ink_box(litehtml::uint_ptr font, const char* text, float px,
                  float* left, float* top, float* right, float* bottom);
} // namespace sdl_detail
} // namespace render
