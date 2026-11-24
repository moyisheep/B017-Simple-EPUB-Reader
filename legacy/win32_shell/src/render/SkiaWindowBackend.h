// ============================================================
// SkiaWindowBackend.h —— Skia 后端的窗口通道（batch31 / 替换 R1）
//
// 背景：用户拍板"开始替换 SoftwareBackend，引入 skia，暂时取消 D2D 路径"。
// Windows app_wx 的绘制主体从 D2DBackend（D3D11/DXGI 交换链）切到 Skia 光栅；
// 上屏走 GDI StretchDIBits（无 D2D/DXGI 依赖）。
//
// 设计：
//   1. 组合 SkiaRenderTarget（离屏光栅本体零改动），本类只补三件事：
//      a) present()：RGBA straight 像素缓冲 → BGRA DIB → GDI 1:1 blit 到 HWND；
//      b) DPI 对齐：D2D 侧 doc 坐标经 DC SetDpi 放大 dpi_s 落到物理像素，
//         光栅缓冲无该环节，set_transform_scale 乘 dpi_s 保持坐标服务
//         （doc_scale() = zoom * dpi_s）与四层坐标契约不变；
//      c) get_desktop_dpi()：GetDeviceCaps(LOGPIXELSX/Y) 兜底。
//   2. 选区字符盒观察者：对齐 D2DBackend::set_text_observer 的容器侧契约，
//      但不回传 DWrite layout——回传 UTF-8 文本 + 每 code point 累计前进量
//      （与 SkTextBlob::MakeFromText 的逐 glyph 前进量同源）+ ascent + 字面族名，
//      UTF-8 → UTF-16 单元映射由容器完成。
//   3. hwnd 以 void* 传入（头文件不依赖 Windows.h；Windows 专属，非窗口平台
//      不编入构建）。
// ============================================================
#pragma once

#include "RenderInterfaces.h"
#include "SkiaBackend.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace render {

class SkiaWindowBackend final : public IRenderTarget {
public:
    // hwnd 为 HWND（void* 转交）；宽高为物理像素（客户区）
    SkiaWindowBackend(void* hwnd, int width_px, int height_px);
    ~SkiaWindowBackend() override;

    // D2DBackend::ok() 同语义：构造失败（缓冲创建失败/空 hwnd）返回 false
    bool ok() const { return hwnd_ != nullptr && rt_.width() > 0 && rt_.height() > 0; }

    // 选区字符盒观察者（SimpleContainer 注入；门控判定留在容器）：
    //   utf8_text      本次 draw_text 的 UTF-8 文本
    //   pos            doc 坐标绘制位（与 draw_text 参数一致）
    //   advance_cum    每 code point 的累计前进量（size = code point 数 + 1，
    //                  advance_cum[0] = 0；末项 = 全串总宽）
    //   ascent_px      基线以上高度（正数；基线 = pos.y + ascent）
    //   family_name    字面族名（typeface 派生；选区 CharBox.familyName 用）
    using TextObserver = std::function<void(
        const char* utf8_text,
        const litehtml::position& pos,
        const std::vector<float>& advance_cum,
        float ascent_px,
        const std::string& family_name)>;
    void set_text_observer(TextObserver obs) { observer_ = std::move(obs); }

    // ---- render::IRenderTarget（绘制原语纯转发离屏本体）----
    bool begin(int width_px, int height_px) override;
    void end() override;
    void present() override;                                   // GDI blit 上屏

    void set_transform_scale(float sx, float sy, float origin_x, float origin_y) override;
    void reset_transform() override;

    void set_dpi(float dpi_x, float dpi_y) override;
    void get_desktop_dpi(float& dpi_x, float& dpi_y) override;
    void resize(int width_px, int height_px) override;

    void clear_background(const litehtml::web_color& color) override;
    void clear_now(const litehtml::web_color& color) override;
    void fill_rect(float x, float y, float w, float h, const litehtml::web_color& color) override;

    void draw_text(litehtml::uint_ptr hFont, const char* text,
                   const litehtml::web_color& color,
                   const litehtml::position& pos) override;

    void draw_image(const litehtml::background_layer& layer, const std::string& key,
                    const std::uint8_t* rgba, std::size_t stride,
                    int img_w_px, int img_h_px) override;
    void draw_image_rgba(float x, float y, float w, float h,
                         const std::uint8_t* rgba, std::size_t stride) override;

    void draw_solid_fill(const litehtml::background_layer& layer,
                         const litehtml::web_color& color) override;
    void draw_borders(const litehtml::borders& bdrs,
                      const litehtml::position& draw_pos, bool root) override;
    void draw_list_marker(const litehtml::list_marker& marker) override;
    void draw_linear_gradient(const litehtml::background_layer::linear_gradient& g,
                              const litehtml::background_layer& layer) override;
    void draw_radial_gradient(const litehtml::background_layer::radial_gradient& g,
                              const litehtml::background_layer& layer) override;
    void draw_conic_gradient(const litehtml::background_layer::conic_gradient& g,
                             const litehtml::background_layer& layer) override;

    void push_clip(const litehtml::position& pos,
                   const litehtml::border_radiuses& radius) override;
    void pop_clip() override;

    void clear_device_caches() override;
    bool snapshot_png(const std::wstring& path) override;

private:
    void* hwnd_ = nullptr;   // HWND（避免头文件引入 Windows.h）
    SkiaRenderTarget rt_;    // 离屏光栅本体（组合复用）
    float dpi_scale_ = 1.0f; // dpi_x / 96（set_transform_scale 乘入）
    TextObserver observer_;
    mutable std::vector<std::uint8_t> bgra_;   // present 用 BGRA 交换缓冲
};

// 工厂：Windows app_wx 用（SIMPLEADER_SKIA 时 CMake 接线）。
// 返回具体类型：容器需 ok() / set_text_observer（不在 IRenderTarget 接口上）
std::unique_ptr<SkiaWindowBackend> create_skia_window_target(void* hwnd, int w, int h);

} // namespace render
