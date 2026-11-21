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
// 后端实现：D2DBackend（render/D2DBackend.h，M-2 自 SimpleContainer 搬移的
//           D2D 绘制主体——brush 池/clip 栈/位图缓存/交换链管线，行为零变化）/
//           SoftwareRenderTarget（render/SoftwareBackend.h，CPU 光栅，Linux 无头）
// hdc 契约（M-2）：litehtml 回调的 hdc 参数不再透传——实现自持渲染目标
//（D2D: m_dc；软件: 像素缓冲），SimpleContainer 绘制回调变纯转发。
// ------------------------------------------------------------
struct IRenderTarget
{
    virtual ~IRenderTarget() = default;

    // ---- 帧生命周期 ----
    virtual bool begin(int width_px, int height_px) = 0;      // BeginDraw + SetDpi（C-6 每帧）+ 变换保存 + 文本 AA
    virtual void end() = 0;                                   // EndDraw（D2D：D2DERR_RECREATE_TARGET 登记，设备丢失帧跳过 Present）
    virtual void present() = 0;                               // 窗口后端：交换链 Present(1,0)；离屏：无操作

    // ---- 变换（present() 的 Scale(zoom) 主体，原 SimpleContainer.cpp:386-393）----
    virtual void set_transform_scale(float sx, float sy, float origin_x, float origin_y) = 0;
    virtual void reset_transform() = 0;                       // 恢复 begin() 保存的矩阵

    // ---- DPI / 尺寸 ----
    virtual void set_dpi(float dpi_x, float dpi_y) = 0;       // 原容器 m_dpi_x/y（init_dpi/构造后同步）
    virtual void get_desktop_dpi(float& dpi_x, float& dpi_y) = 0;  // init_dpi 兜底（原 GetDesktopDpi）
    virtual void resize(int width_px, int height_px) = 0;     // 原容器 resize 的设备链部分
                                                              //（D2D：ResizeBuffers+重绑目标位图+SetDpi；软件：重建像素缓冲）

    // ---- 背景/矩形 ----
    // clear_background：整屏背景填充（原 present() 的 FillRectangle(rc, backgroundBrush)——
    // D2D 按 doc 坐标全视口矩形；软件按整幅像素缓冲，视觉覆盖一致）
    virtual void clear_background(const litehtml::web_color& color) = 0;
    // 独立清屏（原 SimpleContainer::clear_background()：BeginDraw+Clear+EndDraw，非帧内调用）
    virtual void clear_now(const litehtml::web_color& color) = 0;
    virtual void fill_rect(float x, float y, float w, float h, const litehtml::web_color& color) = 0;

    // ---- 文本（原 SimpleContainer::draw_text 绘制主体；hFont 由 IMetrics 分配/解释，
    //      D2D 实现经构造注入的 IMetrics 取共享 layout 缓存）----
    virtual void draw_text(litehtml::uint_ptr hFont, const char* text,
                           const litehtml::web_color& color,
                           const litehtml::position& pos) = 0;

    // ---- 图片（容器负责解码/缓存（m_img_cache），把 RGBA 帧交给后端绘制）----
    // key：容器图片缓存键（URL）。D2D 实现据此缓存 GPU 位图；软件实现现状 no-op
    //（batch7 缺口 #1，Skia 批次输入）。
    virtual void draw_image(const litehtml::background_layer& layer, const std::string& key,
                            const std::uint8_t* rgba, std::size_t stride,
                            int img_w_px, int img_h_px) = 0;
    // 基础原语：无缓存、无 cover-fit，直接拉伸绘制到 (x,y,w,h)（HeadlessRenderer/导出通道用）
    virtual void draw_image_rgba(float x, float y, float w, float h,
                                 const std::uint8_t* rgba, std::size_t stride) = 0;

    // ---- 矢量装饰（litehtml 类型参数保持）----
    virtual void draw_solid_fill(const litehtml::background_layer& layer,
                                 const litehtml::web_color& color) = 0;
    virtual void draw_borders(const litehtml::borders& bdrs,
                              const litehtml::position& draw_pos, bool root) = 0;
    virtual void draw_list_marker(const litehtml::list_marker& marker) = 0;
    virtual void draw_linear_gradient(const litehtml::background_layer::linear_gradient& g,
                                      const litehtml::background_layer& layer) = 0;
    virtual void draw_radial_gradient(const litehtml::background_layer::radial_gradient& g,
                                      const litehtml::background_layer& layer) = 0;
    virtual void draw_conic_gradient(const litehtml::background_layer::conic_gradient& g,
                                     const litehtml::background_layer& layer) = 0;

    // ---- 裁剪栈（原 SimpleContainer::set_clip/del_clip 本体）----
    virtual void push_clip(const litehtml::position& pos,
                           const litehtml::border_radiuses& radius) = 0;
    virtual void pop_clip() = 0;

    // ---- 换书清理（原 SimpleContainer::clear() 的位图/画刷/裁剪栈清理行）----
    virtual void clear_device_caches() = 0;

    // ---- 截图（原 SimpleContainer::save_screenshot 的设备读取部分；落盘 PNG）----
    virtual bool snapshot_png(const std::wstring& path) = 0;
};

// ------------------------------------------------------------
// 工厂（M-2 落地 create_window_target；离屏 D2DImageTarget 留待步骤 4）
//   std::unique_ptr<IRenderTarget> create_window_target(void* hwnd, IMetrics* metrics);
//   std::unique_ptr<IRenderTarget> create_offscreen_target(int w, int h);  // → 导出 PNG（步骤 4）
// M-1 已提供：render::create_dwrite_metrics()（render/DWriteMetrics.h，Windows）
//             render::create_software_metrics()（render/SoftwareBackend.h）
// SimpleContainer 直接构造 render::D2DBackend（需 set_text_observer 注入选区
// 字符盒收集钩子与 ok() 判定），工厂供后续壳/导出通道接入。
// ------------------------------------------------------------

} // namespace render
