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
// 字面身份 =（登记序号, 面代际）。**不要用 FT_Face 指针当缓存键**：指针会在
// release_all()/克隆池淘汰后被重新分配到同一地址，指针相等 ≠ 同一个面
// （SdlFont.h 的 FaceSource 注释是同一句话）。字形缓存已按这个身份做键，
// 其他以字面为键的派生表（例如测量宽度）必须同口径，否则会命中已释放面的旧值。
struct FaceCacheKey {
    std::uint64_t serial = 0;
    std::uint64_t generation = 0;
    bool operator==(const FaceCacheKey& o) const {
        return serial == o.serial && generation == o.generation;
    }
};
FaceCacheKey face_cache_key(FT_Face face);
// 字面代际：release_all()/面重建后递增。以字面为键的缓存发现代际变化即整体失效。
std::uint64_t face_generation();

// 系统族名匹配（fontconfig）与按 file+index 取/建字面。
bool match_system_face(const std::string& family, bool bold, bool italic,
                       std::string& file, int& face_index);
FT_Face system_face(const std::string& file, int face_index);
// 候选族里第一个「系统真装了」的族名（fontconfig 匹配结果的 FC_FAMILY 与请求一致，
// 忽略大小写）；都不存在返回空串。FcFontMatch 找不到请求族时仍会返回「最佳」字面，
// 所以不能用 match_system_face 的成败代表这个族存在（UI 字体回退链靠它逐级下探）。
std::string resolve_system_family(const std::vector<std::string>& candidates, bool bold,
                                  bool italic);
// 字面自身的族名（FT_Face::family_name，UTF-8）；取不到返回空串。
std::string face_family_name(FT_Face face);

} // namespace ftface
