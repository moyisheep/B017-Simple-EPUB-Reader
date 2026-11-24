// ============================================================
// D2DBackend.h —— render::IRenderTarget 的 Direct2D 实现（M-2）
//
// 自 SimpleContainer 搬移的绘制主体（行为零变化，docs/render-split-plan.md
// 步骤 2 / 跨平台批次 M-2）：
//   - 设备链：D2D 工厂 / D3D11 设备 / DXGI 交换链（FLIP_DISCARD，batch9 修复
//     保持：恒整帧重绘）/ ID2D1DeviceContext / 目标位图（原容器构造 1)-7) 段）
//   - 帧生命周期：begin（BeginDraw + SetDpi[C-6 每帧] + 变换保存 + 文本 AA）/
//     end（EndDraw + 设备丢失登记）/ present（Present(1,0)，丢失帧跳过）
//   - 绘制原语：draw_text（brush 池 + DWriteMetrics 共享 layout 缓存）/ draw_image
//     （URL 键位图缓存 + cover-fit）/ draw_solid_fill / 三种渐变 / draw_borders /
//     draw_list_marker / push_clip / pop_clip（clip 栈）/ build_rounded_rect_path
//   - 缓存：m_brushPool（颜色键画刷池）/ m_d2dBmpCache（图片 URL 键）/
//     s_conicBmpCache（P2-4 conic 渐变位图缓存）
//   - 截图：snapshot_png（原 save_screenshot 的 D3D staging + GDI+ 落盘部分）
//
// hdc 契约（M-2）：litehtml document::draw 的 hdc 不再透传——实现自持 m_dc，
// SimpleContainer 绘制回调纯转发。draw_text 的 layout 缓存经构造注入的
// IMetrics（DWriteMetrics，与 text_width 共享同一缓存）；选区字符盒收集经
// set_text_observer 回传容器（原 draw_text 尾部的 P2-2 门控逻辑）。
// ============================================================
#pragma once

#include "RenderInterfaces.h"
#include "DWriteMetrics.h"      // draw_text 的 layout 缓存（构造注入 IMetrics 的具体实现）

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#define NOMINMAX
#include <Windows.h>
#include <wrl/client.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <dxgi1_2.h>

namespace render {

// 文本绘制观察者：D2D 实现在 DrawTextLayout 后回传原生 layout 与缓存内宽文本，
// 供容器做选区字符盒收集（原 SimpleContainer::draw_text 尾部逻辑随迁为钩子）。
// native_layout 释义：Windows 下为 IDWriteTextLayout*（观察者侧下行转换）。
using TextDrawObserver = std::function<void(const void* native_layout,
                                            const std::wstring& text_utf16,
                                            const litehtml::position& pos)>;

class D2DBackend final : public IRenderTarget
{
public:
    // hwnd：交换链宿主窗口（原 SimpleContainer 构造参数）；metrics：度量实现
    //（draw_text 经它取 layout 缓存；限定 DWriteMetrics——D2D/DWrite 同为
    // Windows 专属实现，跨平台无头通道走 SoftwareBackend）
    D2DBackend(HWND hwnd, IMetrics* metrics);
    ~D2DBackend() override;

    // 设备链创建是否成功（原容器构造对 D2D1CreateFactory 失败的早退判定）
    bool ok() const { return m_dc != nullptr; }

    // 选区字符盒收集钩子（SimpleContainer 构造时注入；每帧文本绘制后回调）
    void set_text_observer(TextDrawObserver obs) { m_textObserver = std::move(obs); }

    // ---- render::IRenderTarget ----
    bool begin(int width_px, int height_px) override;
    void end() override;
    void present() override;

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
    // 画刷池（原 SimpleContainer::getBrush：颜色键缓存）
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> getBrush(const litehtml::web_color& c);
    // 圆角矩形路径（原 SimpleContainer::build_rounded_rect_path；set_clip 用）
    void build_rounded_rect_path(Microsoft::WRL::ComPtr<ID2D1GeometrySink>& sink,
                                 const litehtml::position& pos,
                                 const litehtml::border_radiuses& bdr);
    // 圆角全零判定（原 SimpleContainer::is_all_zero）
    static bool is_all_zero(const litehtml::border_radiuses& r);

    // ---- 设备链（原 SimpleContainer 成员随迁）----
    Microsoft::WRL::ComPtr<ID2D1Factory1>     m_d2dFactory;
    Microsoft::WRL::ComPtr<ID2D1Device>       m_d2dDevice;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> m_dc;   // 自持渲染目标（hdc 契约的承载者）
    Microsoft::WRL::ComPtr<IDXGISwapChain1>   m_swapChain;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1>      m_targetBmp;
    HWND m_hwnd = nullptr;

    // ---- 帧状态 ----
    D2D1_MATRIX_3X2_F m_oldMatrix{};
    float m_dpi_x = 96.0f;
    float m_dpi_y = 96.0f;
    float m_zoom_sx = 1.0f;     // begin/clear_background 的 doc 坐标换算用
    int   m_w = 0;
    int   m_h = 0;
    bool  m_deviceLost = false; // end() 登记的 D2DERR_RECREATE_TARGET（present 跳过）

    // ---- 缓存（原 SimpleContainer 成员随迁）----
    std::unordered_map<std::uint32_t, Microsoft::WRL::ComPtr<ID2D1SolidColorBrush>> m_brushPool;
    std::vector<Microsoft::WRL::ComPtr<ID2D1Layer>> m_clipStack;
    std::unordered_map<std::string, Microsoft::WRL::ComPtr<ID2D1Bitmap>> m_d2dBmpCache;

    // ---- 度量（构造注入；draw_text 的 layout 缓存）----
    DWriteMetrics* m_metricsDw = nullptr;

    // ---- 选区字符盒观察者 ----
    TextDrawObserver m_textObserver;
};

// 工厂（SimpleContainer 直接构造 D2DBackend 以注入文本观察者；本工厂供后续壳/
// 导出通道接入——render-split-plan 步骤 4 的 create_offscreen_target 落地后对齐）
std::unique_ptr<IRenderTarget> create_window_target(void* hwnd, IMetrics* metrics);

} // namespace render
