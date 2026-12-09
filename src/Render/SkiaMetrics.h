// ============================================================
// SkiaMetrics.h —— render::IMetrics 的 Skia 实现（batch26 / 跨平台步骤 5 阶段 A）
//
// 设计要点（docs/design/skia-integration.md §4）：
//   1. IMetrics 是布局唯一来源：Skia 后端屏幕与离屏通道必须共享同一 SkiaMetrics
//      实例，不得与其他后端度量实现混用（否则布局宽度漂移）。
//   2. SkTypeface/SkFont 度量（不依赖 DWrite）：Linux 经 vcpkg 默认 feature 集
//      （fontconfig+freetype）、Windows 走 Skia 内部 DWrite 后端，跨平台同一代码。
//   3. 粗斜体合成（batch22 缺口 #4）：SkFontStyle 显式请求 + 仿真回退
//      （embolden / skewX），FreeType/DWrite 无粗体/斜体面时由后端合成。
//   4. 字体句柄（hFont）→ SkiaFontRec 登记表由本模块持有；SkiaRenderTarget 经
//      skia_detail::lookup_font 消费（metrics 登记、target 查询的所有权模式）。
// ============================================================
#pragma once

#include "RenderInterfaces.h"

#include <cstdint>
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
    // CSS font-family 列表中排在 typeface 之后的候选字面（按声明顺序，去重）。
    // 缺字时先按此链逐个找覆盖该码点的字面，再退系统级回退——CSS 语义是
    // "逐字符取首个能显示的族"，只取列表第一项会让后续族（如包内宋体）永远不生效。
    std::vector<sk_sp<SkTypeface>> css_chain;
    // css_chain 的进程内唯一编号；参与宽度/blob 缓存键（同 base 字面但链不同的
    // 两个句柄分段结果不同，键必须区分）。
    std::uint32_t chain_id = 0;
    // A2-1：text-decoration 通道（create_font 时随描述登记，draw_text 消费）。
    // decoration_line 为 text_decoration_line 位掩码；thickness 0 = auto（1px）；
    // decoration_color.is_current_color 时线条色跟随文字色（N2 夜间 remap 兼容）。
    int         decoration_line = 0;
    int         decoration_style = 0;  // text_decoration_style（solid/double/…）
    float       decoration_thickness = 0.0f;
    litehtml::web_color decoration_color;
    // 阶段16：text-emphasis 着重号通道（create_font 登记，draw_text 按码点绘制）。
    // style 为空或 "none" = 不绘制；position 为 text_emphasis_position 位掩码。
    std::string emphasis_style;
    litehtml::web_color emphasis_color;
    int         emphasis_position = litehtml::text_emphasis_position_over;
};

// hFont → 登记记录的安全共享所有权句柄（未登记返回空 shared_ptr）。
// P2-13：按值返回 shared_ptr<const SkiaFontRec>，调用方在锁外仍持有引用，
// 记录（含内部 sk_sp<SkTypeface>）不会因并发 register/unregister 或 map 重哈希
// 而悬垂；旧的“持锁返回 map 内裸指针、解锁后使用”语义已移除（skia_detail 内部
// 细节，唯一消费方 skia_backend.cpp 已同步改为 shared_ptr）。
std::shared_ptr<const SkiaFontRec> lookup_font(litehtml::uint_ptr hFont);

// 登记表写入/摘除/清空（skia_metrics.cpp 实现；P2-13 起值为 shared_ptr）。
// 暴露给渲染域回归测试做并发所有权验证；生产路径由 SkiaMetrics::create_font/
// delete_font 内部调用。
litehtml::uint_ptr register_font(SkiaFontRec rec);
void unregister_font(litehtml::uint_ptr hFont);
void clear_font_registry();

// P2-3：文本宽度缓存稳定键（地址无关）。typeface_unique_id 取 SkTypeface::uniqueID()
// （Skia 进程内单调分配、不回收复用），叠加字号 / 仿真粗斜体 / 文本内容；
// 禁止再拼接 SkTypeface 裸指针地址（释放后地址复用会污染宽度缓存）。
// chain_id 为 CSS 族名链编号（同 base 字面、不同链 → 分段不同，键须区分）。
std::string make_width_cache_key(std::uint32_t typeface_unique_id, float size_px,
                                 bool faux_bold, bool faux_italic, const char* text,
                                 std::uint32_t chain_id = 0);

// CSS 族名链 → 进程内唯一编号（按链上字面 uniqueID 序列去重登记；空链恒为 0）。
std::uint32_t font_chain_id(const std::vector<sk_sp<SkTypeface>>& chain);

// 平台默认字面（Skia 134 无 SkTypeface::MakeDefault；经 SkFontMgr 解析）
sk_sp<SkTypeface> default_typeface(SkFontStyle style);

// 数学字面（STIX General，OFL 免费可商用；随应用部署于 exe_dir/fonts）。
// 进程级缓存四样式（regular/bold/italic/bolditalic）；文件缺失时回退 default_typeface。
// MathML 原生 el_math 与栅格 MathRasterSkia 共用，保证度量/绘制同字面。
sk_sp<SkTypeface> math_typeface(SkFontStyle style);
// 数学字体是否可用（STIX 文件成功加载）；el_math 据此决定族名优先级。
bool math_font_available();

// CJK 字形覆盖回退（batch32）的兼容入口：整串在 base 字面下存在缺字码点时，返回
// 其中第一个缺字码点的回退字面，否则返回 nullptr。单码点调用方（竖排标点度量）
// 仍可用；整串度量/绘制请改用 plan_font_segments（按码点分段，不再整词换字）。
// chain 为 CSS font-family 后续候选字面（可空），优先于系统级回退。
sk_sp<SkTypeface> cjk_fallback_for(const SkTypeface* tf, const char* text,
                                   const std::vector<sk_sp<SkTypeface>>* chain = nullptr);

// 单码点回退字面：base 缺该码点时返回覆盖它的字面（进程级缓存；可能为 nullptr，
// 表示系统内找不到任何含该字形的字体，此时仍按 base 绘制 .notdef）。
sk_sp<SkTypeface> fallback_typeface_for(const SkTypeface* base, SkUnichar cp);

// 覆盖感知的字体分段：把 [text, text+len) 按码点切成若干 (字面, 字节区间) 段，
// 每个码点使用首个能覆盖它的字面（base 优先，其次 chain，再次系统回退）。base 全覆盖
// 时返回空 vector，调用方沿用单字面快路径（零额外开销）。
// 度量（text_width / text_advance_prefix）与绘制（draw_text）必须同用此 helper，
// 否则换字面后布局宽度与落墨位置漂移。
struct FontSegment
{
    sk_sp<SkTypeface> typeface;   // nullptr = 使用 base 字面
    std::uint32_t begin = 0;      // 字节起点
    std::uint32_t end = 0;        // 字节终点（不含）
};
std::vector<FontSegment> plan_font_segments(const SkTypeface* base, const char* text,
                                            std::size_t len,
                                            const std::vector<sk_sp<SkTypeface>>* chain = nullptr);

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
    // 整串解析一次字面回退 + 一次 textToGlyphs/getWidths，前缀 advance 走数组查表。
    // 与 draw_text 的 advance 口径一致（无 shaping/kerning），不受 width_cache 抖动影响。
    litehtml::pixel_t text_advance_prefix(const char* text, litehtml::uint_ptr hFont,
                                          std::size_t byte) override;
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
    void set_font_memory_alias_map(const FontMemoryAliasMap* map) override;
    void set_font_local_alias_map(const FontLocalAliasMap* map) override;
    // 换书隔离：清空后端登记的私有字体与别名表。
    void clear_private_fonts() override;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

// ---- 工厂（Skia 后端通道统一入口；SIMPLEADER_BACKEND=skia 时 CMake 生效）----
std::unique_ptr<IMetrics> create_skia_metrics();

} // namespace render
