// ============================================================
// SkiaMetrics.h —— render::IMetrics 的 Skia 实现（batch26 / 跨平台步骤 5 阶段 A）
//
// 设计要点（docs/design/skia-integration.md §4）：
//   1. IMetrics 是布局唯一来源：Skia 后端屏幕与离屏通道必须共享同一 SkiaMetrics
//      实例，不得与 DWriteMetrics/SoftwareMetrics 混用（否则布局宽度漂移）。
//   2. SkTypeface/SkFont 度量（不依赖 DWrite）：Linux 经 vcpkg 默认 feature 集
//      （fontconfig+freetype）、Windows 走 Skia 内部 DWrite 后端，跨平台同一代码。
//   3. 粗斜体合成（batch22 缺口 #4）：SkFontStyle 显式请求 + 仿真回退
//      （embolden / skewX），FreeType/DWrite 无粗体/斜体面时由后端合成。
//   4. 字体句柄（hFont）→ SkiaFontRec 登记表由本模块持有；SkiaRenderTarget 经
//      skia_detail::lookup_font 消费（与 SoftwareBackend 的 font_size_registry
//      同一所有权模式：metrics 登记、target 查询）。
// ============================================================
#pragma once

#include "render_interfaces.h"

#include <memory>
#include <string>
#include <vector>

#include "include/core/SkTypeface.h"

namespace render {

// 仿真斜体横向剪切（对齐 Skia skparagraph OneLineShaper：-SK_Scalar1/4）
inline constexpr float kSkiaFauxItalicSkew = -0.25f;

// ---- hFont ↔ SkTypeface 登记表（SkiaMetrics 写、SkiaRenderTarget 读）----
namespace skia_detail {

struct SkiaFontRec
{
    sk_sp<SkTypeface> typeface;   // create_font 解析出的字面（私有字体优先，回退系统）
    float size = 16.0f;           // px（96 基准），text_width 与 draw_text 同源
    float ascent = 0.0f;          // 基线以上（正数），draw_text 基线 = pos.y + ascent
    bool  faux_bold = false;      // 字面无粗体时由 SkPaint/embolden 合成
    bool  faux_italic = false;   // 字面无斜体时由 skewX 合成
    // A2-1：text-decoration 通道（create_font 时随描述登记，draw_text 消费）。
    // decoration_line 为 text_decoration_line 位掩码；thickness 0 = auto（1px）；
    // decoration_color.is_current_color 时线条色跟随文字色（N2 夜间 remap 兼容）。
    int         decoration_line = 0;
    int         decoration_style = 0;  // text_decoration_style（solid/double/…）
    float       decoration_thickness = 0.0f;
    litehtml::web_color decoration_color;
};

// hFont → 登记记录（未登记返回 nullptr）
const SkiaFontRec* lookup_font(litehtml::uint_ptr hFont);

// 平台默认字面（Skia 134 无 SkTypeface::MakeDefault；经 SkFontMgr 解析）
sk_sp<SkTypeface> default_typeface(SkFontStyle style);

// CJK 字形覆盖回退（batch32）：文本含 CJK 码点且字面无覆盖时返回进程级缓存
// 的 CJK 兜底字面（常规体），否则返回 nullptr（按原字面使用）。
// 度量（SkiaMetrics::text_width）与绘制（SkiaRenderTarget::draw_text）同源调用，
// 保证换字面后布局与显示一致。DWrite 侧由 IDWriteFontFallback 自动完成，
// Skia 直绘无此机制，此处按 run 粒度补齐。
sk_sp<SkTypeface> cjk_fallback_for(const SkTypeface* tf, const char* text);

} // namespace render::skia_detail

// ------------------------------------------------------------
// SkiaMetrics —— IMetrics 实现（Skia 字体栈）
// ------------------------------------------------------------
class SkiaMetrics final : public IMetrics
{
public:
    SkiaMetrics();
    ~SkiaMetrics() override;

    // ---- render::IMetrics ----
    litehtml::uint_ptr create_font(const litehtml::font_description& descr,
                                   litehtml::font_metrics* fm) override;
    void delete_font(litehtml::uint_ptr hFont) override;
    litehtml::pixel_t text_width(const char* text, litehtml::uint_ptr hFont) override;
    litehtml::pixel_t pt_to_px(float pt) const override;
    litehtml::pixel_t get_default_font_size() const override;
    const char* get_default_font_name() const override;
    bool add_private_font_memory(const std::uint8_t* data, std::size_t size) override;
    bool add_private_font_file(const char* utf8_path) override;
    void reset_font_cache() override;

    // ---- EPUB @font-face 别名索引（batch31 已知缺口修复）----
    // family → 字体文件路径列表；CSS 族名在系统/私有字体中未命中时，逐路径加载
    // 别名字体文件解析字面。set 时拷贝，容器换书后重新注入。
    void set_font_alias_map(const FontAliasMap* map) override;
    // 换书隔离：清空后端登记的私有字体与别名表。
    void clear_private_fonts() override;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

// ---- 工厂（Skia 后端通道统一入口；SIMPLEADER_BACKEND=skia 时 CMake 生效）----
std::unique_ptr<IMetrics> create_skia_metrics();

} // namespace render
