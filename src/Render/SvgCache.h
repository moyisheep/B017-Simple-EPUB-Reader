// SvgCache.h —— 原生内联 SVG：解析一次、按 (尺寸, currentColor) 栅格缓存。
// 仅数据面：不含 wx / 渲染后端类型；rgba 由容器交给 IRenderTarget::draw_image_rgba。
#pragma once

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace lunasvg { class Document; }

namespace render {
// 删除器在 .cpp 中定义，头文件只需 lunasvg::Document 的前置声明。
void delete_svg_document(lunasvg::Document* doc);

// lunasvg 输出 ARGB32 预乘（小端字节序 B,G,R,A）→ 直通 RGBA（反预乘）。
// 供 SvgCache 与宿主外部 .svg 图片解码共用，避免颜色通道/半透明偏色。
void argb_premul_to_rgba(const std::uint8_t* src, std::size_t pixels, std::uint8_t* dst);

// lunasvg 的 <text>/<tspan> 需要宿主注册字体面，否则文字**静默渲染为空白**
// （不是崩、不是报错）。2026-12-19 实测：一个面都不注册时，Arial / serif /
// 不写 font-family / 未知族名 / 中文 / 数学符号的 opaque 像素全部为 0。
//
// init_fonts() 进程级只执行一次（call_once），且 SvgCache 的任何公开入口都会先
// 调它，所以不存在「先跑的那个线程恰好没注册」的竞态。
//   font_dir 为空：先看环境变量 SIMPLEADER_FONT_DIR，再退回 <exe>/fonts/。
// 返回实际注册成功的面数（0 = 一个字体文件都没找到）。
std::size_t init_fonts(const std::string& font_dir = std::string());
bool fonts_ready();

// 命名空间前缀归一：lunasvg 只认无前缀的 SVG 标签，而 Kobo/Adept 的封面章写的是
// `<svg:svg viewBox=...><svg:image xlink:href="…"/></svg:svg>`，直接交给 lunasvg
// 会解析失败（返回空文档 → 盒尺寸 0 → 整页空白）。这里只剥标签名位置上的 `svg:`
// 前缀，属性名（含 `xlink:href`）与文本内容一概不动。
std::string normalize_svg_namespace(const std::string& markup);

class SvgCache
{
public:
    struct Raster
    {
        int width  = 0;
        int height = 0;
        std::vector<std::uint8_t> rgba;   // RGBA8
        std::string color;                // 解析时的 currentColor（空=未替换）
        std::size_t bytes() const { return rgba.size(); }
    };

    // 析构在 .cpp 中定义：lunasvg::Document 仅前向声明，持有方无需包含其头文件。
    ~SvgCache();
    SvgCache() = default;
    SvgCache(const SvgCache&) = delete;
    SvgCache& operator=(const SvgCache&) = delete;

    // 解析 SVG 源码，返回非 0 id；失败返回 0。源码常驻（currentColor 在绘制时替换）。
    std::uint64_t load(const std::string& code);
    bool size(std::uint64_t id, int& w, int& h) const;
    // 按目标盒做 aspect-fit 居中渲染；css_color 用于 currentColor。
    const Raster* render(std::uint64_t id, int box_w, int box_h, const std::string& css_color);
    void clear();
    void set_budget(std::size_t bytes) { budget_ = bytes; }
    std::size_t bytes() const { return bytes_; }

private:
    struct Entry
    {
        std::string code;
        std::unique_ptr<lunasvg::Document, void (*)(lunasvg::Document*)> doc{nullptr, &delete_svg_document};
        float iw = 0.0f;
        float ih = 0.0f;
    };
    void evict();
    static std::string replace_current_color(const std::string& code, const std::string& color);

    std::unordered_map<std::uint64_t, Entry> docs_;
    std::deque<std::uint64_t> doc_order_;   // 文档 LRU（防大量内联 SVG 常驻）
    std::uint64_t next_id_ = 1;
    std::size_t doc_bytes_ = 0;

    std::unordered_map<std::string, Raster> rasters_;
    std::deque<std::string> order_;
    std::size_t bytes_ = 0;
    std::size_t budget_ = 32u * 1024u * 1024u;
};

} // namespace render
