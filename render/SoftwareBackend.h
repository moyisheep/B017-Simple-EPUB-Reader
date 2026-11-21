// ============================================================
// SoftwareBackend.h —— 跨平台离线软件光栅与度量后端（E6 / 步骤 5）
// 实现 render::IMetrics 与 render::IRenderTarget，不依赖 Win32/D2D。
// 可用于 Linux 无头排版验证、离线渲染导出与跨平台后端基线。
// M-2：与 D2DBackend 对齐同一 IRenderTarget 接口（缺口见各 TODO(Skia 批次) 注）
// ============================================================
#pragma once

#include "RenderInterfaces.h"
#include <memory>
#include <string>
#include <vector>

namespace render {

class SoftwareRenderTarget final : public IRenderTarget {
public:
    SoftwareRenderTarget(int width_px, int height_px);
    ~SoftwareRenderTarget() override = default;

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

    int width() const { return width_; }
    int height() const { return height_; }
    const std::vector<std::uint8_t>& rgba() const { return pixels_; }
    bool save_ppm(const std::string& path) const;
    // PNG 导出（stb_image_write，可用性见 render-split-plan 步骤 5）。
    // 不可用（无 <stb_image_write.h>）时返回 false，调用方回退 save_ppm。
    bool save_png(const std::string& path) const;

private:
    struct ClipRect { int x0, y0, x1, y1; };
    void blend_pixel(int x, int y, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a);
    ClipRect current_clip() const;

    int width_ = 0;
    int height_ = 0;
    float sx_ = 1.0f;
    float sy_ = 1.0f;
    float ox_ = 0.0f;
    float oy_ = 0.0f;
    std::vector<std::uint8_t> pixels_;
    std::vector<ClipRect> clips_;
};

std::unique_ptr<IMetrics> create_software_metrics();
std::unique_ptr<SoftwareRenderTarget> create_software_target(int width_px, int height_px);

} // namespace render
