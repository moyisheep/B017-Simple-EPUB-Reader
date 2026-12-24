// ============================================================
// SdlBackend.h —— render::IRenderTarget 的 SDL/软件光栅实现（替代 SkiaRenderTarget）
//
// 设计：渲染到 CPU RGBA8 straight 缓冲（SDL_Surface 承载/落屏），与现有
// baseFrame/displayFrame/条带缓存 的 CPU 缓冲架构一致。文本用 FreeType 栅格化，
// 矢量（矩形/圆角/渐变/边框）用自实现光栅，图片缩放用定点双线性。
// 移除 Skia 后仍保持窗口/离屏同构、截图 PNG 导出、度量与绘制共享字面。
// 具体类型面（rgba()/pixel_sync_count()/save_png）与 SkiaRenderTarget 对齐，
// 供 UI 宿主/无头渲染/落屏通道无缝替换。
// ============================================================
#pragma once

#include "RenderInterfaces.h"
#include "../Platform/BoundedLruCache.h"
#include "../Platform/CachePolicy.h"

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace render {

using SdlDecodedImage = DecodedImage;

class SdlRenderTarget final : public IRenderTarget {
public:
    SdlRenderTarget(int width_px, int height_px);
    ~SdlRenderTarget() override;

    bool begin(int width_px, int height_px) override;
    bool begin(int width_px, int height_px, bool clear) override;
    void end() override;
    void present() override;

    void set_transform_scale(float sx, float sy, float origin_x, float origin_y) override;
    void set_raster_scale(float sx, float sy) override;
    // 图片解码目标用：当前内容倍率 = transform × raster（两者相乘才是「1 CSS px 画几个设备像素」）。
    float paint_scale() const override { return sx_ * rsx_; }
    // 汉字 ↔ 拉丁字母/数字 之间的额外间隙（CSS px，0 = 关）。
    // 只影响绘制笔位，不进入版式测量：开启后换行结果与关闭时完全一致，
    // 代价是行末最多累积「边界数 × 间隙」的溢出（默认 0 时无任何影响）。
    void set_cjk_latin_spacing(float css_px) override;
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
    void draw_text_vertical(litehtml::uint_ptr hFont, std::uint32_t cp,
                            std::uint32_t gid, int form,
                            const litehtml::web_color& color,
                            const litehtml::position& pos) override;

    void draw_image(const litehtml::background_layer& layer, const std::string& key,
                    const std::uint8_t* rgba, std::size_t stride,
                    int img_w_px, int img_h_px,
                    render::ScaleContext ctx = render::ScaleContext::InlinePhoto,
                    render::Sampler sampler = render::Sampler::Auto) override;
    void draw_image_rgba(float x, float y, float w, float h,
                         const std::uint8_t* rgba, std::size_t stride,
                         int src_h,
                         render::ScaleContext ctx = render::ScaleContext::InlinePhoto,
                    render::Sampler sampler = render::Sampler::Auto) override;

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

    // ---- 具体类型面（与 SkiaRenderTarget 对齐）----
    int width() const override { return width_; }
    int height() const override { return height_; }
    const std::vector<std::uint8_t>& rgba() override;
    std::uint64_t pixel_sync_count() const override { return pixel_sync_count_; }
    bool save_ppm(const std::string& path) const override;
    bool save_png(const std::string& path) const override;

    using ImageProvider = render::ImageProvider;
    void set_image_provider(ImageProvider provider) override { image_provider_ = std::move(provider); }
    const DecodedImage* get_image(const std::string& url) override;
    void clear_image_cache() override { image_cache_.clear(); image_pin_.reset(); }

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;

    // 记录「隔离层内实际被绘制到的设备像素矩形」：pop_opacity/pop_mask 只在该矩形内
    // 合成，避免整帧遍历（组内元素通常只占视口一小块）。
    void layer_touch(int x0, int y0, int x1, int y1);

    int width_ = 0;
    int height_ = 0;
    float sx_ = 1.0f, sy_ = 1.0f, ox_ = 0.0f, oy_ = 0.0f;
    float rsx_ = 1.0f, rsy_ = 1.0f;
    float cjk_latin_px_ = 0.0f;   // ③ han/latin 间隙（CSS px，仅绘制）
    // 跨 draw_text 的上一个字形与笔位末尾：litehtml 逐词元调用绘制，汉字与拉丁常分属两次
    // 调用，只靠单次调用内的 prevCp 判不出边界。帧首（begin）复位。
    std::uint32_t last_text_cp_    = 0;
    float         last_text_end_x_ = -1.0f;
    float dpi_x_ = 96.0f, dpi_y_ = 96.0f;

    mutable std::vector<std::uint8_t> pixels_;
    mutable bool pixels_dirty_ = false;
    mutable std::uint64_t pixel_sync_count_ = 0;

    ImageProvider image_provider_;
    // 解码图缓存：按字节计入全局内存预算（原来是无界 unordered_map，
    // 连翻 100 页 2000×3000 扫描件理论增长 2.4GB）。
    // 额度取 mem::policy::kSdlImage（18%：一张 2000×3000 扫描页解码后 22.9MB，
    // 46MB 留得住两页）；图片类五个客户合计超订的理由与证据见 CachePolicy.h。
    mem::BoundedLruCache<std::string, std::shared_ptr<DecodedImage>> image_cache_{
        "sdl-image", mem::policy::kSdlImage, 256};
    // 上一张交出去的图：get_image 返回裸指针，靠它续命到下一次取图，
    // 即使该条刚被预算淘汰也不会悬垂。
    std::shared_ptr<DecodedImage> image_pin_;
};

// 诊断/测试探针：按 draw_text 的同一份步进口径，返回该文本在 raster_scale 下的
// 绘制宽度（设备像素）。契约：draw_advance_sum(font, text, scale) 必须等于
// text_width(text, font) × scale（差 ≤ 单字 1/64 量级的舍入），否则版式盒宽、选区/
// 命中几何与字形会在行内累进错开（P0 回归守卫）。
float draw_advance_sum(litehtml::uint_ptr hFont, const char* text, float raster_scale);

std::unique_ptr<IMetrics> create_sdl_metrics();
std::unique_ptr<SdlRenderTarget> create_sdl_target(int width_px, int height_px);

// 诊断/测试探针：按 draw_text 的同一份步进口径，返回该文本在 raster_scale 下的
// 绘制宽度（设备像素）。契约：draw_advance_sum(font, text, scale) 必须等于
// text_width(text, font) × scale（差 ≤ 单字 1/64 量级的舍入），否则版式盒宽、选区/
// 命中几何与字形会在行内累进错开（P0 回归守卫）。
float draw_advance_sum(litehtml::uint_ptr hFont, const char* text, float raster_scale);

} // namespace render
