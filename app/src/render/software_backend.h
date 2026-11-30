// ============================================================
// SoftwareBackend.h —— 跨平台离线软件光栅与度量后端（E6 / 步骤 5）
// 实现 render::IMetrics 与 render::IRenderTarget，不依赖 Win32/D2D。
// 可用于 Linux 无头排版验证、离线渲染导出与跨平台后端基线。
// M-2：与 D2DBackend 对齐同一 IRenderTarget 接口（缺口见各 TODO(Skia 批次) 注）
// ============================================================
#pragma once

#include "render_interfaces.h"
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace render {

// 解码后的位图帧（RGBA8，straight alpha，stride = width*4）。
// batch22：SoftwareBackend 图片原语接线（batch7 缺口 #1）的缓存单元。
struct DecodedImage
{
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
};

class SoftwareRenderTarget final : public IRenderTarget {
public:
    SoftwareRenderTarget(int width_px, int height_px);
    ~SoftwareRenderTarget() override = default;

    bool begin(int width_px, int height_px) override;
    void end() override;
    void present() override;

    void set_transform_scale(float sx, float sy, float origin_x, float origin_y) override;
    void set_raster_scale(float sx, float sy) override;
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
    // cover-fit 单次绘制（no_repeat 路径与平铺几何退化兜底；batch27 阶段 B 从
    // draw_image 拆出，行为与拆分前完全一致）
    void draw_image_cover(const litehtml::background_layer& layer,
                          const std::uint8_t* rgba, std::size_t stride,
                          int img_w_px, int img_h_px);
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
    bool snapshot_png(const std::string& utf8_path) override;

    int width() const { return width_; }
    int height() const { return height_; }
    const std::vector<std::uint8_t>& rgba() const { return pixels_; }
    bool save_ppm(const std::string& path) const;
    // PNG 导出（stb_image_write，可用性见 render-split-plan 步骤 5）。
    // 不可用（无 <stb_image_write.h>）时返回 false，调用方回退 save_ppm。
    bool save_png(const std::string& path) const;

    // ---- 图片（batch22：batch7 缺口 #1 接线）----
    // URL → 编码字节（PNG/JPEG/BMP/…）由调用方注入（HeadlessRenderer 场景无
    // Book 容器缓存/网络层——文件路径、内存表或自定义解析均可）；返回空 vector
    // = 图片不可用。解码走 stb_image 内存接口（实现已在 core 的
    // Book/stb_image_impl.cpp——STBI_NO_STDIO 形态，本 TU 只声明不重复定义）。
    using ImageProvider = std::function<std::vector<std::uint8_t>(const std::string& url)>;
    void set_image_provider(ImageProvider provider) { image_provider_ = std::move(provider); }
    // 取/解码（provider 拉字节 → stb 解码 → 按 URL 缓存）。失败返回 nullptr
    //（空结果同样占位缓存，防重复拉取）；URL 为空返回 nullptr。
    const DecodedImage* get_image(const std::string& url);

private:
    struct ClipRect {
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        // A2-8：圆角裁剪半径（设备像素；0 = 直角）。per-corner 椭圆近似，
        // 与 paint_box_pixels 圆角填充同口径。
        float rtl_x = 0, rtl_y = 0, rtr_x = 0, rtr_y = 0;
        float rbr_x = 0, rbr_y = 0, rbl_x = 0, rbl_y = 0;
    };
    void blend_pixel(int x, int y, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a);
    bool clip_contains(const ClipRect& c, int x, int y) const;
    ClipRect current_clip() const;
    // 设备像素着色遍历：对用户空间矩形（可带 border_radius 圆角）覆盖的每个
    // 设备像素调用 shader(用户坐标 x, y, 出参 RGBA)——solid_fill / 渐变共用
    // 同一变换+裁剪+圆角路径（batch22：缺口 #2 圆角近似 + 缺口 #3 多色 stop）。
    // shader 返回 false = 该像素不着色；RGBA 为 straight alpha。
    using PixelShader = std::function<bool(float, float, std::uint8_t[4])>;
    void paint_box_pixels(float x, float y, float w, float h,
                          const litehtml::border_radiuses& r, const PixelShader& shader);
    void fill_ellipse(float cx, float cy, float rx, float ry, const litehtml::web_color& color);

    int width_ = 0;
    int height_ = 0;
    float sx_ = 1.0f;
    float sy_ = 1.0f;
    float rsx_ = 1.0f;   // 光栅（DPI）缩放，与 sx_/sy_ 相乘
    float rsy_ = 1.0f;
    float ox_ = 0.0f;
    float oy_ = 0.0f;
    std::vector<std::uint8_t> pixels_;
    std::vector<ClipRect> clips_;
    ImageProvider image_provider_;
    std::unordered_map<std::string, DecodedImage> image_cache_;
};

std::unique_ptr<IMetrics> create_software_metrics();
std::unique_ptr<SoftwareRenderTarget> create_software_target(int width_px, int height_px);

} // namespace render
