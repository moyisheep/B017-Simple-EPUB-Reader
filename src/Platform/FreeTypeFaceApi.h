// ============================================================
// FreeTypeFaceApi.h —— 下层（platform / engine）可用的字体原语接口
//
// D6：Platform/SdlCompat/SdlCompatDraw.cpp 与 Engine/MathRaster.cpp 曾经直接
// include Render/SdlFont.h —— 下层引用上层头，把分层搅成环（render 公开依赖
// platform，platform 侧又反向引 render 头）。这里只把两处**真正用到的少数原语**
// 抽成下层头，声明与实现仍留在上层字体服务（Render/SdlFont.cpp）里：
// 本次不做实现搬迁（那是大规模重构），只把**包含方向**掰直。
// ============================================================
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <ft2build.h>
#include FT_FREETYPE_H

namespace ftface {

// 字形位图（灰度覆盖 + 定位 + 推进）。与上层 CachedGlyph 同一份数据：
// 上层用 `using CachedGlyph = ftface::GlyphBitmap;` 别名过来，字段名必须一致。
struct GlyphBitmap {
    std::vector<std::uint8_t> bitmap;
    int width = 0, rows = 0, pitch = 0;
    int bitmap_left = 0, bitmap_top = 0;
    float advance_x = 0.0f;             // 设备像素
    bool valid = false;
};
using GlyphBitmapPtr = std::shared_ptr<const GlyphBitmap>;

// 数学字面（STIX General，随 exe_dir/fonts 部署），四样式缓存。
FT_Face math_face(bool bold, bool italic);
// 按码点的系统回退字面（fontconfig charset 匹配，进程级缓存）。
FT_Face fallback_face_cp(std::uint32_t cp);
// 码点 → 字形号（字面无覆盖时返回 0）。
FT_UInt char_index(FT_Face face, std::uint32_t cp);
// 设置 FT_Face 像素尺寸（含仿真粗斜前的基础尺寸）。
void set_face_size(FT_Face face, float px);
// 字号 px 下的行度量（1/64 像素换算为 px，ascender 正、descender 负）。
bool face_line_metrics(FT_Face face, float px, float* ascender, float* descender);
// 字形位图缓存：同一 (字面, 字形, 字号) 不重复栅格化。
GlyphBitmapPtr get_glyph(FT_Face face, FT_UInt glyph, float px);
// 系统族名匹配（fontconfig）与按 file+index 取/建字面。
bool match_system_face(const std::string& family, bool bold, bool italic,
                       std::string& file, int& face_index);
FT_Face system_face(const std::string& file, int face_index);

} // namespace ftface
