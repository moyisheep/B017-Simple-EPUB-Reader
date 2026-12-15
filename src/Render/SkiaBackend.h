// ============================================================
// SkiaBackend.h —— render::IRenderTarget 的 Skia 实现（2026-11-30 起为唯一渲染后端）
//
// 离屏光栅后端（SkSurfaces::Raster）：Windows/Linux 同源，GUI 宿主与无头渲染共用。
// 绘制原语实现 RenderInterfaces.h 冻结接口，Skia 原生 API 覆盖：
//   #1 radial/conic 渐变（MakeRadial / MakeSweep）
//   #2 圆角裁剪 + repeat（clipRRect / SkTileMode::kRepeat）
//   #3 边框圆角（stroke path + 圆角）
//   #4 粗斜体合成（SkFontStyle + embolden/skewX 仿真）
//   #6 AA（Skia 默认 AA 光栅）
// 具体类型面（rgba()/save_png/get_image/set_image_provider）为 SkiaRenderTarget 自有，
// 由 create_skia_target() 工厂构造；SoftwareBackend 退役后无转发头/别名机制。
// ============================================================
#pragma once

#include "RenderInterfaces.h"

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class SkCanvas;   // 前置声明（成员 canvas() 返回指针；skia 头由实现 TU 引入）
class SkImage;    // 前置声明（draw_image_repeat 平铺参数；batch27 阶段 B）
class SkPaint;    // 前置声明（apply_opacity 参数；skia 头由实现 TU 引入）

namespace render {

// SR_PAINT_STATS 诊断：doc 绘制段内文本/图片耗时累计（毫秒），仅统计当前帧。
// 取走后清零；未开启 env 时各调用只做一次 static 判定，开销可忽略。
struct DrawProfile
{
    double text_ms = 0.0;      // draw_text 总耗时
    double text_pre_ms = 0.0;  // 其中：取字面/建键/查 blob 缓存
    double text_blit_ms = 0.0; // 其中：drawTextBlob 栅格落位
    double image_ms = 0.0;
    double image_prep_ms = 0.0;   // 其中：缓存查找 / straight→premul / 建 SkImage
    double image_scale_ms = 0.0;  // 其中：设备像素预缩放（建小图 + 就近落位）
    double image_scale_surf_ms = 0.0;   // 预缩放细分：建离屏表面
    double image_scale_draw_ms = 0.0;   // 预缩放细分：线性缩小绘制
    double image_scale_snap_ms = 0.0;   // 预缩放细分：快照 + 入缓存
    double image_scale_put_ms = 0.0;    // 预缩放细分：就近落位到画布
    double image_blit_ms = 0.0;   // 其中：未预缩放时的直接 drawImageRect
    long long text_calls = 0;
    long long image_calls = 0;
    // 诊断：最近一次图片绘制的 URL 键与源/目标尺寸（定位慢图）
    char last_image_key[96] = {0};
    int last_image_src_w = 0, last_image_src_h = 0;
    int last_image_dst_w = 0, last_image_dst_h = 0;
    int last_image_prescaled = 0;
};
DrawProfile take_draw_profile();

// 解码后的位图帧（RGBA8，straight alpha，stride = width*4）。
// 解码后的位图帧（RGBA8，straight alpha，stride = width*4），由本头提供定义。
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
    // 几何取 litehtml 烘进 origin_box 的图块矩形；cover-fit + border_box 内裁剪语义
    void draw_image_repeat(const litehtml::background_layer& layer, const SkImage* img,
                           int img_w_px, int img_h_px);
    void draw_image_rgba(float x, float y, float w, float h,
                         const std::uint8_t* rgba, std::size_t stride,
                         int src_h) override;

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

    void push_opacity(float opacity) override;
    void pop_opacity() override;
    void push_mask(const std::vector<MaskLayerPaint>& layers) override;
    void pop_mask() override;
    void draw_box_shadow(const litehtml::position& box,
                         const litehtml::border_radiuses& radius,
                         const litehtml::shadow_paint& shadow) override;

    void clear_device_caches() override;
    bool snapshot_png(const std::string& utf8_path) override;

    // ---- 具体类型面（UI 宿主 / 无头渲染用）----
    int width() const { return width_; }
    int height() const { return height_; }
    // RGBA8 straight 像素缓冲；首次调用把 SkSurface 光栅同步进来（惰性）
    const std::vector<std::uint8_t>& rgba();
    // P2-1：实际执行全缓冲像素同步（premul→straight 读回）的次数。缓存命中
    // （帧内重复 rgba()/save_* 且缓冲未脏）不增加计数；仅供回归测试/诊断，
    // 不改变任何既有公共签名。
    std::uint64_t pixel_sync_count() const { return pixel_sync_count_; }
    bool save_ppm(const std::string& path) const;
    // PNG 导出（stb_image_write；实现宏在本 TU 定义）
    bool save_png(const std::string& path) const;

    using ImageProvider = std::function<std::vector<std::uint8_t>(const std::string& url)>;
    void set_image_provider(ImageProvider provider) { image_provider_ = std::move(provider); }
    // 取/解码（provider 拉字节 → stb 解码 → 按 URL 缓存）。失败返回 nullptr。
    const SkiaDecodedImage* get_image(const std::string& url);
    // 换书清零图片解码缓存（审计/批量场景防跨书累积；宿主单书阅读无需调）。
    void clear_image_cache() { image_cache_.clear(); }

private:
    void sync_pixels() const;   // N32 premul → RGBA straight 读回
    SkCanvas* canvas();         // 当前帧画布（impl 内部；未初始化返回 nullptr）
    float current_opacity() const;
    void apply_opacity(SkPaint& p) const;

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
    mutable std::uint64_t pixel_sync_count_ = 0;  // P2-1：实际全缓冲同步次数（缓存命中不增）

    ImageProvider image_provider_;
    std::unordered_map<std::string, SkiaDecodedImage> image_cache_;
};

// ---- 工厂 ----
std::unique_ptr<IMetrics> create_skia_metrics();
std::unique_ptr<SkiaRenderTarget> create_skia_target(int width_px, int height_px);

} // namespace render
