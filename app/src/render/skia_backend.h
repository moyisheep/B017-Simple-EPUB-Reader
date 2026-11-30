// ============================================================
// SkiaBackend.h —— render::IRenderTarget 的 Skia 实现（batch26 / 步骤 5 阶段 A）
//
// 离屏光栅后端（SkSurfaces::Raster）：Linux 无头渲染主后端 / Windows 对照测试。
// 绘制原语与 D2DBackend、SoftwareRenderTarget 同构（RenderInterfaces.h 冻结接口），
// 其中 Skia 原生 API 直接覆盖 batch22 保留缺口：
//   #1 radial/conic 渐变（MakeRadial / MakeSweep）
//   #2 圆角裁剪 + repeat（clipRRect / SkTileMode::kRepeat）——repeat 本批按
//      SoftwareBackend 现状实现（cover-fit + border_box 内裁剪），tile 平铺留阶段 B
//   #3 边框圆角（stroke path + 圆角）
//   #4 粗斜体合成（SkFontStyle + embolden/skewX 仿真）
//   #6 AA（Skia 默认 AA 光栅）
// 具体类型面（rgba()/save_png/get_image/set_image_provider）与 SoftwareRenderTarget
// 一致：SIMPLEADER_BACKEND=skia 时 CMake 生成的转发头把 SoftwareRenderTarget 别名到
// 本类（ui/wx_portable_host.cpp 等源码零改动切换后端，见 CMakeLists.txt skia 分支）。
// ============================================================
#pragma once

#include "render_interfaces.h"

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class SkCanvas;   // 前置声明（成员 canvas() 返回指针；skia 头由实现 TU 引入）
class SkImage;    // 前置声明（draw_image_repeat 平铺参数；batch27 阶段 B）

namespace render {

// 解码后的位图帧（RGBA8，straight alpha，stride = width*4）。
// 与 SoftwareBackend::DecodedImage 同形状——skia 转发头模式下由本头提供定义。
struct SkiaDecodedImage
{
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
};

class SkiaRenderTarget final : public IRenderTarget {
public:
    SkiaRenderTarget(int width_px, int height_px);
    ~SkiaRenderTarget() override;

    // ---- render::IRenderTarget ----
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
    // background-repeat 平铺（batch27 阶段 B）：平铺轴 SkTileMode::kRepeat，
    // 几何取 litehtml 烘进 origin_box 的图块矩形；与 SoftwareBackend::draw_image 同语义
    void draw_image_repeat(const litehtml::background_layer& layer, const SkImage* img,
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

    // ---- 与 SoftwareRenderTarget 一致的具体类型面（转发头/UI 宿主用）----
    int width() const { return width_; }
    int height() const { return height_; }
    // RGBA8 straight 像素缓冲；首次调用把 SkSurface 光栅同步进来（惰性）
    const std::vector<std::uint8_t>& rgba();
    bool save_ppm(const std::string& path) const;
    // PNG 导出（stb_image_write；本 TU 定义实现宏——skia 目标不编 SoftwareBackend.cpp）
    bool save_png(const std::string& path) const;

    using ImageProvider = std::function<std::vector<std::uint8_t>(const std::string& url)>;
    void set_image_provider(ImageProvider provider) { image_provider_ = std::move(provider); }
    // 取/解码（provider 拉字节 → stb 解码 → 按 URL 缓存）。失败返回 nullptr。
    const SkiaDecodedImage* get_image(const std::string& url);

private:
    void sync_pixels() const;   // N32 premul → RGBA straight 读回
    SkCanvas* canvas();         // 当前帧画布（impl 内部；未初始化返回 nullptr）

    int width_ = 0;
    int height_ = 0;
    float sx_ = 1.0f;
    float sy_ = 1.0f;
    float ox_ = 0.0f;
    float oy_ = 0.0f;
    float rsx_ = 1.0f;   // 光栅（DPI）缩放，与 sx_/sy_ 相乘
    float rsy_ = 1.0f;
    float dpi_x_ = 96.0f;
    float dpi_y_ = 96.0f;

    struct Impl;                       // SkSurface/SkCanvas/SkImage 缓存
    std::unique_ptr<Impl> m_impl;

    mutable std::vector<std::uint8_t> pixels_;   // RGBA8 straight（读回缓冲）
    mutable bool pixels_dirty_ = false;

    ImageProvider image_provider_;
    std::unordered_map<std::string, SkiaDecodedImage> image_cache_;
};

// ---- 工厂 ----
std::unique_ptr<IMetrics> create_skia_metrics();
std::unique_ptr<SkiaRenderTarget> create_skia_target(int width_px, int height_px);

} // namespace render
