// ============================================================
// SdlMetrics.h —— render::IMetrics 的 FreeType + HarfBuzz + fontconfig 实现
//
// 目标：完全替代 SkiaMetrics，移除 Skia 依赖（跨平台 Windows/Linux 同源）。
//   - 字面解析/系统字体枚举：fontconfig（族名+风格匹配、逐码点覆盖回退）。
//   - 书内私有字体 / @font-face 别名：FreeType 内存/文件字面（与 Skia 版同语义）。
//   - 度量：FT_Face size metrics（ascent/descent/x_height 等，正号约定与 Skia 版一致）。
//   - 文本宽度：HarfBuzz shaping（含 kerning/liga）+ 逐码点字体链回退，带缓存。
// 字体句柄（FontHandle）由本实现分配/解释，IRenderTarget::draw_text 经句柄取字面。
// 本头不引入 FreeType/HarfBuzz/fontconfig 头（实现 TU 引入），仅依赖 RenderInterfaces。
// ============================================================
#pragma once

#include "RenderInterfaces.h"

#include <memory>

namespace render {

class SdlMetrics final : public IMetrics {
public:
    SdlMetrics();
    ~SdlMetrics() override;

    litehtml::uint_ptr create_font(const litehtml::font_description& descr,
                                   litehtml::font_metrics* fm) override;
    void delete_font(litehtml::uint_ptr hFont) override;
    litehtml::pixel_t text_width(const char* text, litehtml::uint_ptr hFont) override;
    litehtml::pixel_t text_advance_prefix(const char* text, litehtml::uint_ptr hFont,
                                          std::size_t byte) override;
    litehtml::pixel_t pt_to_px(float pt) const override;
    litehtml::pixel_t get_default_font_size() const override;
    const char* get_default_font_name() const override;

    bool add_private_font_memory(const std::uint8_t* data, std::size_t size) override;
    bool add_private_font_file(const char* utf8_path) override;
    bool build_font_collection() override;
    void reset_font_cache() override;

    void set_font_alias_map(const FontAliasMap* map) override;
    void set_font_memory_alias_map(const FontMemoryAliasMap* map) override;
    void set_font_local_alias_map(const FontLocalAliasMap* map) override;
    void clear_private_fonts() override;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

std::unique_ptr<IMetrics> create_sdl_metrics();

} // namespace render
