// ============================================================
// RenderInterfaces.h —— 渲染抽象层接口（E6 / 迁移步骤 2-3）
//
// 设计要点（docs/render-split-plan.md + docs/cross-platform-plan.md）：
//   1. 度量与绘制分离：IMetrics 是布局正确性的唯一来源，两后端（D2D/Skia）
//      必须共享同一实例，否则导出图与屏幕渲染不一致。
//   2. 接口允许使用 litehtml 数据类型（web_color/borders/position 等）——
//      litehtml 是布局引擎 ABI，不是平台依赖。
//   3. 现有 SimpleContainer 的 D2D 代码按"搬移不改语义"原则填入 D2DBackend；
//      每个方法注释标注了来源（SimpleContainer.cpp 的行号区间）。
//   4. 字体句柄（FontHandle）由 IMetrics 分配/解释，IRenderTarget 仅透传——
//      两层通过 SimpleContainer 的回调转发串联。
// ============================================================
#pragma once

#include <cstdint>
#include <string>
#include "litehtml.h"          // litehtml/include（CMake PUBLIC include，与 SimpleContainer.h 同风格）
#include "document_container.h"

namespace render {

// ------------------------------------------------------------
// IMetrics —— 字体度量（布局输入，唯一实现跨后端共享）
// 实现一：DWriteMetrics（render/DWriteMetrics.h，Windows，M-1 自 SimpleContainer
//         搬移——create_font/text_width/私有字体集合/度量缓存，行为零变化）
// 实现二：SoftwareMetrics（render/SoftwareBackend.cpp，FreeType/软件，Linux 无头）
// 与 SimpleContainer 旧方法的对应：AddPrivateFont→add_private_font_file、
// BuildFontCollection→build_font_collection、clear_font_cache→reset_font_cache。
// ------------------------------------------------------------
struct IMetrics
{
    virtual ~IMetrics() = default;

    // 创建字体并填充 metrics（SimpleContainer::create_font 全量搬移）。
    // 返回 0 = 无效句柄（litehtml 契约：调用方使用默认度量；D2 修复后仅在
    // 回退 CreateTextFormat 与回退字体 metrics 均失败时才返回 0）。
    virtual litehtml::uint_ptr create_font(const litehtml::font_description& descr,
                                           litehtml::font_metrics* fm) = 0;
    virtual void delete_font(litehtml::uint_ptr hFont) = 0;

    // 文本宽度（DIP，96 基准）。实现必须带缓存；缓存键不得包含句柄地址
    //（D9：键 = create_font 登记的 size/family + 字重/斜体 + text，地址无关）。
    virtual litehtml::pixel_t text_width(const char* text, litehtml::uint_ptr hFont) = 0;

    // pt → px，统一 96 基准（14pt = 18.67px，不随屏幕 DPI 放大——M4 修复口径）
    virtual litehtml::pixel_t pt_to_px(float pt) const = 0;

    virtual litehtml::pixel_t    get_default_font_size() const = 0;
    virtual const char*          get_default_font_name() const = 0;

    // 书内字体：内存加载（EPUB 解压/解密产物不落盘——字体内存加载方案；
    // DWriteMetrics 走 IDWriteFactory3::CreateInMemoryFontFileReference）
    virtual bool add_private_font_memory(const std::uint8_t* data, std::size_t size) = 0;
    // 用户字体：文件路径加载（系统字体文件；与旧 AddPrivateFont 一致——
    // 只登记字体文件，集合在后续 build_font_collection 时统一重建）
    virtual bool add_private_font_file(const wchar_t* path) = 0;
    // 私有字体集合重建（旧 BuildFontCollection；添加字体文件后由调用方触发）。
    // 带默认实现：软件后端无集合概念（字体句柄即描述），无需重建。
    virtual bool build_font_collection() { return false; }
    // 使度量缓存失效（旧 clear_font_cache：layout 缓存 + 文本宽度缓存；
    // 不注销仍存活的字体句柄描述）。换书/加载书内字体后调用。
    virtual void reset_font_cache() = 0;
};

// ------------------------------------------------------------
// IRenderTarget —— 绘制原语（窗口 / 离屏两后端同构）
// 后端实现：D2DBackend（现交换链）/ SkiaBackend（Linux + 离屏导出）
// ------------------------------------------------------------
struct IRenderTarget
{
    virtual ~IRenderTarget() = default;

    // ---- 帧生命周期 ----
    virtual bool begin(int width_px, int height_px) = 0;      // BeginDraw + 清屏
    virtual void end() = 0;                                   // EndDraw（含设备丢失重置）
    virtual void present() = 0;                               // 窗口后端：交换链 Present；离屏：无操作

    // ---- 变换（present() 的 Scale(zoom) 主体，SimpleContainer.cpp:318-322）----
    virtual void set_transform_scale(float sx, float sy, float origin_x, float origin_y) = 0;
    virtual void reset_transform() = 0;

    // ---- 背景/矩形 ----
    virtual void clear_background(const litehtml::web_color& color) = 0;
    virtual void fill_rect(float x, float y, float w, float h, const litehtml::web_color& color) = 0;

    // ---- 文本（draw_text，SimpleContainer.cpp:2850+）----
    virtual void draw_text(litehtml::uint_ptr hFont, const char* text,
                           const litehtml::web_color& color,
                           const litehtml::position& pos) = 0;

    // ---- 图片（容器负责解码/缓存，把 RGBA 帧交给后端绘制）----
    virtual void draw_image_rgba(float x, float y, float w, float h,
                                 const std::uint8_t* rgba, std::size_t stride) = 0;

    // ---- 矢量装饰 ----
    virtual void draw_borders(const litehtml::borders& bdrs,
                              const litehtml::position& draw_pos, bool root) = 0;
    virtual void draw_list_marker(const litehtml::list_marker& marker) = 0;
    virtual void draw_linear_gradient(const litehtml::background_layer::linear_gradient& g,
                                      const litehtml::background_layer& layer) = 0;
    virtual void draw_radial_gradient(const litehtml::background_layer::radial_gradient& g,
                                      const litehtml::background_layer& layer) = 0;
    virtual void draw_conic_gradient(const litehtml::background_layer::conic_gradient& g,
                                     const litehtml::background_layer& layer) = 0;

    // ---- 裁剪栈（set_clip/del_clip，SimpleContainer.cpp:2831-2877）----
    virtual void push_clip(const litehtml::position& pos,
                           const litehtml::border_radiuses& radius) = 0;
    virtual void pop_clip() = 0;
};

// ------------------------------------------------------------
// 工厂（步骤 4 后由各后端 .cpp 提供）
//   std::unique_ptr<IRenderTarget> create_window_target(void* hwnd, int w, int h);
//   std::unique_ptr<IRenderTarget> create_offscreen_target(int w, int h);  // → 导出 PNG
//   std::unique_ptr<IMetrics>      create_metrics();
// M-1 已提供：render::create_dwrite_metrics()（render/DWriteMetrics.h，Windows）
//             render::create_software_metrics()（render/SoftwareBackend.h）
// ------------------------------------------------------------

} // namespace render
