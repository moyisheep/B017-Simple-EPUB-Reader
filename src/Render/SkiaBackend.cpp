// ============================================================
// SkiaBackend.cpp —— render::IRenderTarget 的 Skia 实现（batch26 / 步骤 5 阶段 A）
//
// 离屏光栅（SkSurfaces::Raster→SkCanvas）：begin 分配/复用 Surface，绘制原语
// 绘制原语覆盖渐变/圆角/边框/列表符号/文本，present 为无操作
// （无交换链），snapshot_png 复用 stb 落盘。像素读回（rgba()/save_png）把
// N32 premul 缓冲转 RGBA straight（离屏读回统一 RGBA straight 像素契约）。
//
// 注意：本 TU 在 SR skia 目标里定义 STB_IMAGE_WRITE_IMPLEMENTATION（Skia 为唯一
// 渲染后端，不得与其他后端 TU 混链同一目标）。
// ============================================================
#include "SkiaBackend.h"
#include "SkiaMetrics.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <list>
#include <cstdlib>
#include <cstring>

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define SR_HAS_SSE2 1
#endif

#include "include/core/SkBitmap.h"
#include "include/core/SkBlendMode.h"
#include "include/core/SkBlurTypes.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColor.h"
#include "include/core/SkColorFilter.h"
#include "include/core/SkMaskFilter.h"
#include "include/core/SkShader.h"
#include "include/core/SkData.h"
#include "include/core/SkFont.h"
#include "include/core/SkFontMetrics.h"
#include "include/core/SkFontTypes.h"
#include "include/core/SkImage.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkPath.h"
#include "include/core/SkPathEffect.h"
#include "include/core/SkRRect.h"
#include "include/core/SkRect.h"
#include "include/core/SkStream.h"
#include "include/core/SkSurface.h"
#include "include/core/SkTextBlob.h"
#include "include/effects/SkDashPathEffect.h"
#include "include/effects/SkGradientShader.h"

#if defined(__has_include)
#if __has_include(<stb_image_write.h>)
#define SR_SKIA_HAS_STB_WRITE 1
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#endif
#if __has_include(<stb_image.h>)
#define SR_SKIA_HAS_STB_IMAGE 1
#define STBI_NO_STDIO
#include <stb_image.h>
#endif
#endif

namespace render {

namespace {
struct DrawProfState
{
    double text_ms = 0.0;
    double text_pre_ms = 0.0;
    double text_blit_ms = 0.0;
    double image_ms = 0.0;
    double image_prep_ms = 0.0;
    double image_scale_ms = 0.0;
    double image_scale_surf_ms = 0.0;
    double image_scale_draw_ms = 0.0;
    double image_scale_snap_ms = 0.0;
    double image_scale_put_ms = 0.0;
    double image_blit_ms = 0.0;
    long long text_calls = 0;
    long long image_calls = 0;
    char last_image_key[96] = {0};
    int last_image_src_w = 0, last_image_src_h = 0;
    int last_image_dst_w = 0, last_image_dst_h = 0;
    int last_image_prescaled = 0;
    bool enabled = std::getenv("SR_PAINT_STATS") != nullptr;
};
DrawProfState& draw_prof()
{
    static DrawProfState st;
    return st;
}
inline double prof_now_ms()
{
    return std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
} // namespace

DrawProfile take_draw_profile()
{
    DrawProfile out;
    if (!draw_prof().enabled) return out;
    DrawProfState& st = draw_prof();
    out.text_ms = st.text_ms;
    out.text_pre_ms = st.text_pre_ms;
    out.text_blit_ms = st.text_blit_ms;
    out.image_ms = st.image_ms;
    out.image_prep_ms = st.image_prep_ms;
    out.image_scale_ms = st.image_scale_ms;
    out.image_scale_surf_ms = st.image_scale_surf_ms;
    out.image_scale_draw_ms = st.image_scale_draw_ms;
    out.image_scale_snap_ms = st.image_scale_snap_ms;
    out.image_scale_put_ms = st.image_scale_put_ms;
    out.image_blit_ms = st.image_blit_ms;
    out.text_calls = st.text_calls;
    out.image_calls = st.image_calls;
    std::memcpy(out.last_image_key, st.last_image_key, sizeof(out.last_image_key));
    out.last_image_src_w = st.last_image_src_w;
    out.last_image_src_h = st.last_image_src_h;
    out.last_image_dst_w = st.last_image_dst_w;
    out.last_image_dst_h = st.last_image_dst_h;
    out.last_image_prescaled = st.last_image_prescaled;
    st.text_ms = st.text_pre_ms = st.text_blit_ms = st.image_ms = 0.0;
    st.image_prep_ms = st.image_scale_ms = st.image_blit_ms = 0.0;
    st.image_scale_surf_ms = st.image_scale_draw_ms = 0.0;
    st.image_scale_snap_ms = st.image_scale_put_ms = 0.0;
    st.text_calls = st.image_calls = 0;
    return out;
}

namespace {

inline SkColor to_sk(const litehtml::web_color& c)
{
    return SkColorSetARGB(c.alpha, c.red, c.green, c.blue);
}

inline SkPoint to_sk(const litehtml::pointF& p)
{
    return SkPoint::Make(p.x, p.y);
}

bool is_all_zero(const litehtml::border_radiuses& r)
{
    return static_cast<float>(r.top_left_x) <= 0.0f &&
        static_cast<float>(r.top_left_y) <= 0.0f &&
        static_cast<float>(r.top_right_x) <= 0.0f &&
        static_cast<float>(r.top_right_y) <= 0.0f &&
        static_cast<float>(r.bottom_right_x) <= 0.0f &&
        static_cast<float>(r.bottom_right_y) <= 0.0f &&
        static_cast<float>(r.bottom_left_x) <= 0.0f &&
        static_cast<float>(r.bottom_left_y) <= 0.0f;
}

// 边框盒 + 每角半径 → SkRRect。半径全零时返回 false（调用方走直角路径）。
// 统一出口：纯色填充 / 各类渐变 / 图片裁剪 / 裁剪栈共用同一套每角半径口径，
// 避免「背景圆了、渐变却是方角」「图片不裁圆角」这类同页不一致。
bool make_rrect(const litehtml::position& box, const litehtml::border_radiuses& r, SkRRect& out)
{
    if (is_all_zero(r)) return false;
    const SkRect rc = SkRect::MakeLTRB(static_cast<float>(box.left()),
                                       static_cast<float>(box.top()),
                                       static_cast<float>(box.right()),
                                       static_cast<float>(box.bottom()));
    SkVector radii[4] = {
        SkPoint::Make(static_cast<float>(r.top_left_x), static_cast<float>(r.top_left_y)),
        SkPoint::Make(static_cast<float>(r.top_right_x), static_cast<float>(r.top_right_y)),
        SkPoint::Make(static_cast<float>(r.bottom_right_x), static_cast<float>(r.bottom_right_y)),
        SkPoint::Make(static_cast<float>(r.bottom_left_x), static_cast<float>(r.bottom_left_y)),
    };
    out.setRectRadii(rc, radii);
    return true;
}

// 边框样式明暗调整（按亮度因子缩放）
inline void adjust_side_color(const litehtml::web_color& in, float factor, litehtml::web_color& out)
{
    out.red   = static_cast<std::uint8_t>(std::clamp<float>(in.red * factor, 0.0f, 255.0f));
    out.green = static_cast<std::uint8_t>(std::clamp<float>(in.green * factor, 0.0f, 255.0f));
    out.blue  = static_cast<std::uint8_t>(std::clamp<float>(in.blue * factor, 0.0f, 255.0f));
    out.alpha = in.alpha;
}

// 按 offset 升序排列的色标（渐变构造公用；offset 相等保持声明序）
std::vector<const litehtml::background_layer::color_point*> sorted_stops(
    const std::vector<litehtml::background_layer::color_point>& src)
{
    std::vector<const litehtml::background_layer::color_point*> out;
    out.reserve(src.size());
    for (const auto& cp : src) out.push_back(&cp);
    std::stable_sort(out.begin(), out.end(),
                     [](const auto* a, const auto* b) { return a->offset < b->offset; });
    return out;
}

// 色标数组 → Skia colors/pos（colors 为 ARGB；litehtml straight alpha 直接 ARGB）
void build_stop_arrays(const std::vector<const litehtml::background_layer::color_point*>& stops,
                       std::vector<SkColor>& colors, std::vector<SkScalar>& pos)
{
    colors.reserve(stops.size());
    pos.reserve(stops.size());
    for (const auto* s : stops) {
        colors.push_back(to_sk(s->color));
        pos.push_back(std::clamp(s->offset, 0.0f, 1.0f));
    }
    // Skia 要求 pos 单调；相邻重复 pos 形成硬停（允许），但 SkGradientShader
    // 要求严格逻辑：首个 pos 若 >0 以首色 CLAMP 兜底，无需调整。
}

inline SkRect to_sk_rect(const litehtml::position& p)
{
    return SkRect::MakeLTRB(static_cast<float>(p.left()), static_cast<float>(p.top()),
                            static_cast<float>(p.right()), static_cast<float>(p.bottom()));
}

SkRect intersect_rect(const SkRect& a, const SkRect& b)
{
    return a.isEmpty() ? a : SkRect::MakeLTRB(std::max(a.fLeft, b.fLeft), std::max(a.fTop, b.fTop),
                                              std::min(a.fRight, b.fRight), std::min(a.fBottom, b.fBottom));
}

// mask-mode: luminance 把图像亮度移入 alpha 通道（DstIn 只看 alpha）。
sk_sp<SkColorFilter> luminance_to_alpha_filter()
{
    const float row[20] = {
        1, 0, 0, 0, 0,
        0, 1, 0, 0, 0,
        0, 0, 1, 0, 0,
        0.2126f, 0.7152f, 0.0722f, 0, 0};
    return SkColorFilters::Matrix(row);
}

SkBlendMode mask_composite_blend(litehtml::mask_composite c)
{
    switch (c) {
    case litehtml::mask_composite_subtract: return SkBlendMode::kDstOut;
    case litehtml::mask_composite_intersect: return SkBlendMode::kDstIn;
    case litehtml::mask_composite_exclude: return SkBlendMode::kXor;
    case litehtml::mask_composite_add:
    default: return SkBlendMode::kSrcOver;
    }
}

sk_sp<SkShader> make_mask_image_shader(const render::MaskLayerPaint& L,
                                       SkTileMode tx, SkTileMode ty)
{
    if (!L.rgba || L.img_w <= 0 || L.img_h <= 0) return nullptr;
    const std::size_t stride = L.stride ? L.stride : static_cast<std::size_t>(L.img_w) * 4;
    std::vector<std::uint8_t> premul(static_cast<std::size_t>(L.img_w) * L.img_h * 4, 0);
    for (int y = 0; y < L.img_h; ++y) {
        const std::uint8_t* src = L.rgba + static_cast<std::size_t>(y) * stride;
        std::uint8_t* dst = premul.data() + static_cast<std::size_t>(y) * L.img_w * 4;
        for (int x = 0; x < L.img_w; ++x) {
            const unsigned a = src[x * 4 + 3];
            dst[x * 4 + 0] = static_cast<std::uint8_t>(src[x * 4 + 0] * a / 255u);
            dst[x * 4 + 1] = static_cast<std::uint8_t>(src[x * 4 + 1] * a / 255u);
            dst[x * 4 + 2] = static_cast<std::uint8_t>(src[x * 4 + 2] * a / 255u);
            dst[x * 4 + 3] = static_cast<std::uint8_t>(a);
        }
    }
    auto img = SkImages::RasterFromPixmapCopy(SkPixmap(
        SkImageInfo::Make(L.img_w, L.img_h, kRGBA_8888_SkColorType, kPremul_SkAlphaType),
        premul.data(), static_cast<std::size_t>(L.img_w) * 4));
    if (!img) return nullptr;
    SkMatrix m;
    m.setScale(static_cast<float>(L.origin_box.width) / L.img_w,
               static_cast<float>(L.origin_box.height) / L.img_h);
    m.postTranslate(static_cast<float>(L.origin_box.x), static_cast<float>(L.origin_box.y));
    return img->makeShader(tx, ty, SkSamplingOptions(SkFilterMode::kLinear), &m);
}

// 渐变 mask：借 litehtml::background 的解析结果（origin 已在绝对文档坐标）。
sk_sp<SkShader> make_mask_gradient_shader(const litehtml::image& source,
                                          const litehtml::position& origin)
{
    if (source.type != litehtml::image::type_gradient || source.m_gradient.is_empty())
        return nullptr;
    litehtml::background bg;
    bg.m_image = { source };
    litehtml::background_layer layer;
    layer.origin_box = origin;
    layer.border_box = origin;
    const litehtml::gradient& g = source.m_gradient;
    if (g.is_linear()) {
        auto resolved = bg.get_linear_gradient_layer(0, layer);
        if (!resolved || resolved->color_points.empty()) return nullptr;
        const auto stops = sorted_stops(resolved->color_points);
        std::vector<SkColor> colors;
        std::vector<SkScalar> pos;
        build_stop_arrays(stops, colors, pos);
        const SkPoint pts[2] = { to_sk(resolved->start), to_sk(resolved->end) };
        return SkGradientShader::MakeLinear(pts, colors.data(), pos.data(),
                                            static_cast<int>(colors.size()), SkTileMode::kClamp);
    }
    if (g.is_radial()) {
        auto resolved = bg.get_radial_gradient_layer(0, layer);
        if (!resolved || resolved->color_points.empty()) return nullptr;
        const auto stops = sorted_stops(resolved->color_points);
        std::vector<SkColor> colors;
        std::vector<SkScalar> pos;
        build_stop_arrays(stops, colors, pos);
        const SkScalar rx = std::max(resolved->radius.x, 0.001f);
        const SkScalar ry = std::max(resolved->radius.y, 0.001f);
        const SkPoint center = to_sk(resolved->position);
        SkMatrix local;
        if (std::abs(resolved->radius.x - resolved->radius.y) > 1e-6f && resolved->radius.x > 0.0f) {
            local.setTranslate(center.fX, center.fY);
            local.preScale(ry / rx, 1.0f);
            local.preTranslate(-center.fX, -center.fY);
        }
        return SkGradientShader::MakeRadial(center, ry, colors.data(), pos.data(),
                                            static_cast<int>(colors.size()),
                                            SkTileMode::kClamp, 0, &local);
    }
    if (g.is_conic()) {
        auto resolved = bg.get_conic_gradient_layer(0, layer);
        if (!resolved || resolved->color_points.empty()) return nullptr;
        const auto stops = sorted_stops(resolved->color_points);
        std::vector<SkColor> colors;
        std::vector<SkScalar> pos;
        build_stop_arrays(stops, colors, pos);
        const SkScalar start = 180.0f + resolved->angle;
        return SkGradientShader::MakeSweep(resolved->position.x, resolved->position.y,
                                           colors.data(), pos.data(),
                                           static_cast<int>(colors.size()),
                                           SkTileMode::kRepeat, start, start + 360.0f, 0, nullptr);
    }
    return nullptr;
}

bool mask_repeat_x(litehtml::background_repeat r)
{
    return r == litehtml::background_repeat_repeat || r == litehtml::background_repeat_repeat_x;
}

bool mask_repeat_y(litehtml::background_repeat r)
{
    return r == litehtml::background_repeat_repeat || r == litehtml::background_repeat_repeat_y;
}

} // namespace

// ------------------------------------------------------------
// Impl —— SkSurface/SkCanvas/SkImage 缓存
// ------------------------------------------------------------
struct SkiaRenderTarget::Impl
{
    sk_sp<SkSurface> surface;
    std::unordered_map<std::string, sk_sp<SkImage>> image_cache;   // draw_image URL 键缓存
    // 缓存条目绑定的源像素尺寸。同一 URL 键的内容可能被更换（DjVu 渐进页：先
    // 低清预览后补全为全量，键不变），若只按键命中会把旧预览 SkImage 永远贴在
    // 页面上；dims 不一致即视为失效并重新上传。
    std::unordered_map<std::string, std::pair<int, int>> image_cache_dims;
    // A2-7 图片性能：image_cache 字节预算 + LRU（此前无界，图册书第二份全分辨率
    // premul 副本随滚动无限增长 → 内存压力/换页拖慢）。与容器 RGBA 缓存同量级上限。
    std::unordered_map<std::string, std::size_t> image_cache_bytes;
    std::list<std::string> image_cache_order;
    std::unordered_map<std::string, std::list<std::string>::iterator> image_cache_pos;
    std::size_t image_cache_total = 0;
    static constexpr std::size_t kImageCacheBytesMax = 128ull << 20;   // 128MB
    void image_cache_evict() {
        while (!image_cache_order.empty() && image_cache_total > kImageCacheBytesMax) {
            const std::string k = image_cache_order.front();
            image_cache_order.pop_front();
            image_cache_pos.erase(k);
            auto b = image_cache_bytes.find(k);
            if (b != image_cache_bytes.end()) {
                image_cache_total -= std::min(image_cache_total, b->second);
                image_cache_bytes.erase(b);
            }
            image_cache_dims.erase(k);
            image_cache.erase(k);
        }
    }
    void image_cache_put(const std::string& k, sk_sp<SkImage> img, std::size_t bytes,
                         int src_w, int src_h) {
        auto old = image_cache_bytes.find(k);
        if (old != image_cache_bytes.end()) {
            image_cache_total -= std::min(image_cache_total, old->second);
            image_cache_bytes.erase(old);
            auto pit = image_cache_pos.find(k);
            if (pit != image_cache_pos.end()) {
                image_cache_order.erase(pit->second);
                image_cache_pos.erase(pit);
            }
        }
        image_cache_dims[k] = { src_w, src_h };
        image_cache[k] = std::move(img);
        image_cache_bytes[k] = bytes;
        image_cache_total += bytes;
        image_cache_order.push_back(k);
        image_cache_pos[k] = std::prev(image_cache_order.end());
        image_cache_evict();
    }
    void image_cache_touch(const std::string& k) {
        auto pit = image_cache_pos.find(k);
        if (pit == image_cache_pos.end()) return;
        image_cache_order.splice(image_cache_order.end(), image_cache_order, pit->second);
        pit->second = std::prev(image_cache_order.end());
    }
    // 图片性能：设备像素级预缩放缓存——大图按 cover-fit 缩小显示时每帧线性重采样
    // 是 doc 绘制段的头号开销（实测单张 ≈22ms/帧）。按 (URL 键, 设备宽, 设备高)
    // 缓存一次缩放结果，滚动/重绘帧直接 1:1 落位（kNone 采样，不再重采样）。
    struct ScaledImg {
        sk_sp<SkImage> img;
        std::size_t bytes = 0;
    };
    std::unordered_map<std::string, ScaledImg> scaled_cache;
    std::list<std::string> scaled_order;
    std::unordered_map<std::string, std::list<std::string>::iterator> scaled_pos;
    std::size_t scaled_total = 0;
    static constexpr std::size_t kScaledCacheBytesMax = 96ull << 20;   // 96MB
    void scaled_cache_evict() {
        while (!scaled_order.empty() && scaled_total > kScaledCacheBytesMax) {
            const std::string k = scaled_order.front();
            scaled_order.pop_front();
            scaled_pos.erase(k);
            auto it = scaled_cache.find(k);
            if (it != scaled_cache.end()) {
                scaled_total -= std::min(scaled_total, it->second.bytes);
                scaled_cache.erase(it);
            }
        }
    }
    sk_sp<SkImage> scaled_cache_get(const std::string& k) {
        auto it = scaled_cache.find(k);
        if (it == scaled_cache.end()) return nullptr;
        auto pit = scaled_pos.find(k);
        if (pit != scaled_pos.end()) {
            scaled_order.splice(scaled_order.end(), scaled_order, pit->second);
            pit->second = std::prev(scaled_order.end());
        }
        return it->second.img;
    }
    void scaled_cache_put(const std::string& k, sk_sp<SkImage> img, std::size_t bytes) {
        auto it = scaled_cache.find(k);
        if (it != scaled_cache.end()) {
            scaled_total -= std::min(scaled_total, it->second.bytes);
            scaled_cache.erase(it);
            auto pit = scaled_pos.find(k);
            if (pit != scaled_pos.end()) {
                scaled_order.erase(pit->second);
                scaled_pos.erase(pit);
            }
        }
        scaled_cache[k] = ScaledImg{ std::move(img), bytes };
        scaled_total += bytes;
        scaled_order.push_back(k);
        scaled_pos[k] = std::prev(scaled_order.end());
        scaled_cache_evict();
    }

    std::unordered_map<std::string, sk_sp<SkTextBlob>> blob_cache;  // draw_text: 字形参数+文本 → blob

    // draw_text 覆盖分段路径：同一 run 内不同码点用不同字面时，按段缓存 blob/起点。
    struct SegDraw {
        std::vector<sk_sp<SkTextBlob>> blobs;
        std::vector<float> x;                // 段起点相对 pos.x 的偏移
        std::vector<std::uint32_t> begin;    // 段字节起点（着重号逐码点 advance 定位用）
        std::vector<std::uint32_t> end;
        std::vector<SkFont> fonts;
    };
    std::unordered_map<std::string, SegDraw> seg_cache;

    // CSS opacity/mask 合成栈（push/pop 成对；begin() 重置）
    struct MaskLayerShader {
        sk_sp<SkShader> shader;
        SkRect origin;                              // origin_box（渐变/非重复限域用）
        SkRect area;                                // 实际绘制域（border∩clip∩非重复轴）
        SkBlendMode composite = SkBlendMode::kSrcOver;
        bool luminance = false;
    };
    struct MaskFrame {
        std::vector<MaskLayerShader> layers;        // 最上 → 最下
        bool saved = false;                         // 是否已为内容开层
    };
    std::vector<MaskFrame> mask_stack;
    // CSS opacity 乘子栈：逐绘制 paint 的 alpha 相乘，替代全画布 saveLayer
    // （SkCanvas::saveLayer 在光栅后端每层约百毫秒级，首页 4 层即 ~500ms/帧）。
    std::vector<float> opacity_stack;
};

SkiaRenderTarget::SkiaRenderTarget(int width_px, int height_px)
    : m_impl(std::make_unique<Impl>())
{
    begin(width_px, height_px);
}

SkiaRenderTarget::~SkiaRenderTarget() = default;

SkCanvas* SkiaRenderTarget::canvas() {
    return (m_impl && m_impl->surface) ? m_impl->surface->getCanvas() : nullptr;
}

bool SkiaRenderTarget::begin(int width_px, int height_px) {
    width_ = std::max(1, width_px);
    height_ = std::max(1, height_px);
    const bool need_rebuild =
        !m_impl->surface ||
        m_impl->surface->width() != width_ ||
        m_impl->surface->height() != height_;
    if (need_rebuild) {
        // 显式 kRGBA_8888（不用 N32）：离屏读回契约 = RGBA straight，
        // 且不同平台/构建配置下 N32 可能落到 BGRA（batch26 Linux 实测：R/B 互换）
        // kOpaque：窗口帧恒为不透明（begin 清成白底，clear_background 再整幅覆盖），
        // 读回契约同为不透明。旧 kPremul 让 readPixels(kUnpremul) 走 Skia 逐像素
        // premul→straight 软转换（900x680 实测 ~42ms/帧，占整帧 2/3）；不透明表面
        // 的读回退化为直接拷贝，语义不变（屏幕/AI 导出均无透明通道需求）。
        m_impl->surface = SkSurfaces::Raster(
            SkImageInfo::Make(width_, height_, kRGBA_8888_SkColorType, kOpaque_SkAlphaType));
        if (!m_impl->surface) return false;
        pixels_.assign(static_cast<std::size_t>(width_) * height_ * 4, 255);
    }
    // begin：每帧重置变换与整幅缓冲（视觉一致）
    SkCanvas* c = m_impl->surface->getCanvas();
    c->restoreToCount(1);
    m_impl->mask_stack.clear();   // restoreToCount 已弹掉未配对层，栈同步清空
    m_impl->opacity_stack.clear();
    // 不透明表面下透明清屏等价于黑色，改为白底：未被 clear_background 覆盖的
    // 区域与旧实现（pixels_ 预填 255）观感一致。
    c->clear(SK_ColorWHITE);   // clear_background 随后覆盖整幅
    // P2-1：clear 改变了表面像素，标记读回缓冲脏（重建分支同样落到这里）。
    pixels_dirty_ = true;
    reset_transform();
    return true;
}

void SkiaRenderTarget::end() {
    if (m_impl && m_impl->surface) pixels_dirty_ = true;
}

void SkiaRenderTarget::present() {
    // 离屏通道无交换链（D2D/软件同语义：窗口帧由壳层负责）
}

void SkiaRenderTarget::set_transform_scale(float sx, float sy, float origin_x, float origin_y) {
    sx_ = sx; sy_ = sy; ox_ = origin_x; oy_ = origin_y;
    if (SkCanvas* c = canvas()) {
        SkMatrix m = SkMatrix::Translate(origin_x, origin_y);
        m.postScale(sx * rsx_, sy * rsy_);
        m.postTranslate(-origin_x, -origin_y);
        c->setMatrix(m);
    }
}

void SkiaRenderTarget::set_raster_scale(float sx, float sy) {
    rsx_ = sx > 0.0f ? sx : 1.0f;
    rsy_ = sy > 0.0f ? sy : 1.0f;
}

void SkiaRenderTarget::reset_transform() {
    sx_ = 1.0f; sy_ = 1.0f; ox_ = 0.0f; oy_ = 0.0f;
    if (SkCanvas* c = canvas()) c->setMatrix(SkMatrix::I());
}

void SkiaRenderTarget::set_dpi(float dpi_x, float dpi_y) {
    // 光栅像素缓冲无 DPI 缩放概念（set_dpi 仅记录，不改变像素缓冲）
    dpi_x_ = dpi_x; dpi_y_ = dpi_y;
}

void SkiaRenderTarget::get_desktop_dpi(float& dpi_x, float& dpi_y) {
    dpi_x = dpi_x_ > 0 ? dpi_x_ : 96.0f;
    dpi_y = dpi_y_ > 0 ? dpi_y_ : 96.0f;
}

void SkiaRenderTarget::resize(int width_px, int height_px) {
    begin(width_px, height_px);
}

void SkiaRenderTarget::clear_background(const litehtml::web_color& color) {
    if (SkCanvas* c = canvas()) c->clear(to_sk(color));
    pixels_dirty_ = true;
}

void SkiaRenderTarget::clear_now(const litehtml::web_color& color) {
    clear_background(color);
}

void SkiaRenderTarget::fill_rect(float x, float y, float w, float h, const litehtml::web_color& color) {
    if (w <= 0.0f || h <= 0.0f) return;
    SkPaint p;
    p.setColor(to_sk(color));
    apply_opacity(p);
    p.setAntiAlias(false);          // 软件后端对矩形无 AA（对照口径一致）
    if (SkCanvas* c = canvas()) c->drawRect(SkRect::MakeLTRB(x, y, x + w, y + h), p);
    pixels_dirty_ = true;
}

void SkiaRenderTarget::draw_text(litehtml::uint_ptr hFont, const char* text,
                                 const litehtml::web_color& color,
                                 const litehtml::position& pos) {
    if (!text || !*text) return;
    const double prof_t0 = draw_prof().enabled ? prof_now_ms() : 0.0;
    struct ProfScope {
        double t0;
        ~ProfScope() {
            if (!draw_prof().enabled) return;
            draw_prof().text_ms += prof_now_ms() - t0;
            ++draw_prof().text_calls;
        }
    } prof_scope{prof_t0};
    const double prof_pre_t0 = draw_prof().enabled ? prof_now_ms() : 0.0;
    // P2-13：lookup_font 返回 shared_ptr，锁外使用安全（记录保活）。
    auto rec = skia_detail::lookup_font(hFont);
    SkFont font;
    float baseline = 0.0f;
    if (rec) {
        font = SkFont(rec->typeface, rec->size);
        font.setEmbolden(rec->faux_bold);
        font.setSkewX(rec->faux_italic ? kSkiaFauxItalicSkew : 0.0f);
        baseline = static_cast<float>(pos.y) + rec->ascent;
    } else {
        // 直调原语（未登记句柄）回退：以 pos.height 反推字号
        const float sz = std::max(8.0f, static_cast<float>(pos.height) * 0.82f);
        font = SkFont(skia_detail::default_typeface(SkFontStyle::Normal()), sz);
        baseline = static_cast<float>(pos.y) + static_cast<float>(pos.height) * 0.8f;
    }
    font.setEdging(SkFont::Edging::kAntiAlias);
    font.setSubpixel(true);

    // 每帧每 run 重建 SkTextBlob 开销大：按 (字形参数 + 文本) 缓存，命中复用。
    // 键复用 make_width_cache_key（字面 uniqueID + 字号 + 仿真粗/斜 + 文本），
    // 已覆盖全部影响字形的参数；覆盖分段由 (字面,text) 确定性决定、edging/subpixel
    // 为固定值，故无需重复入键。未登记句柄路径按原样直建（少见，不入缓存）。
    sk_sp<SkTextBlob> blob;
    const Impl::SegDraw* seg = nullptr;
    if (rec) {
        const std::uint32_t tf_id = rec->typeface ? rec->typeface->uniqueID() : 0u;
        const std::string key = skia_detail::make_width_cache_key(
            tf_id, rec->size, rec->faux_bold, rec->faux_italic, text, rec->chain_id);
        auto it = m_impl->blob_cache.find(key);
        if (it != m_impl->blob_cache.end()) {
            blob = it->second;
        } else if (auto sit = m_impl->seg_cache.find(key); sit != m_impl->seg_cache.end()) {
            seg = &sit->second;
        } else {
            const std::size_t n = std::strlen(text);
            const std::vector<skia_detail::FontSegment> segs =
                skia_detail::plan_font_segments(rec->typeface.get(), text, n, &rec->css_chain);
            if (segs.empty()) {
                blob = SkTextBlob::MakeFromText(text, n, font, SkTextEncoding::kUTF8);
                if (blob) {
                    // 带缓存下每屏带渲染有上千 run；跨带复用 blob 免重复建形。
                    if (m_impl->blob_cache.size() > 16384) m_impl->blob_cache.clear();
                    m_impl->blob_cache.emplace(key, blob);
                }
            } else {
                Impl::SegDraw entry;
                float acc = 0.0f;
                for (const skia_detail::FontSegment& s : segs) {
                    SkFont f(s.typeface ? s.typeface : rec->typeface, rec->size);
                    f.setEmbolden(rec->faux_bold);
                    f.setSkewX(rec->faux_italic ? kSkiaFauxItalicSkew : 0.0f);
                    f.setEdging(SkFont::Edging::kAntiAlias);
                    f.setSubpixel(true);
                    sk_sp<SkTextBlob> b = SkTextBlob::MakeFromText(
                        text + s.begin, s.end - s.begin, f, SkTextEncoding::kUTF8);
                    entry.x.push_back(acc);
                    entry.begin.push_back(s.begin);
                    entry.end.push_back(s.end);
                    entry.fonts.push_back(f);
                    entry.blobs.push_back(std::move(b));
                    acc += f.measureText(text + s.begin, s.end - s.begin, SkTextEncoding::kUTF8);
                }
                if (m_impl->seg_cache.size() > 8192) m_impl->seg_cache.clear();
                auto res = m_impl->seg_cache.emplace(key, std::move(entry));
                seg = &res.first->second;
            }
        }
    } else {
        blob = SkTextBlob::MakeFromText(text, std::strlen(text), font, SkTextEncoding::kUTF8);
    }
    if (!blob && !seg) return;
    if (draw_prof().enabled) draw_prof().text_pre_ms += prof_now_ms() - prof_pre_t0;
    const double prof_blit_t0 = draw_prof().enabled ? prof_now_ms() : 0.0;
    {
        SkPaint p;
        p.setColor(to_sk(color));
        apply_opacity(p);
        p.setAntiAlias(true);
        if (SkCanvas* c = canvas()) {
            if (seg) {
                for (std::size_t i = 0; i < seg->blobs.size(); ++i) {
                    if (!seg->blobs[i]) continue;
                    c->drawTextBlob(seg->blobs[i].get(),
                                    static_cast<float>(pos.x) + seg->x[i], baseline, p);
                }
            } else {
                c->drawTextBlob(blob.get(), static_cast<float>(pos.x), baseline, p);
            }
        }
    }
    if (draw_prof().enabled) draw_prof().text_blit_ms += prof_now_ms() - prof_blit_t0;

    // A2-1：text-decoration 下划线 / 删除线 / 上划线。线条色默认随文字色
    //（decoration_color 为 current_color 时），与 N2 夜间 remap 后的文字色同源；
    // 几何以基线 + 字体度量定位，宽度 = 文本盒宽。
    if (rec && rec->decoration_line != 0) {
        SkCanvas* c = canvas();
        if (c) {
            SkFontMetrics fm;
            font.getMetrics(&fm);
            const float sz = rec->size;
            const float thick = rec->decoration_thickness > 0.0f
                ? rec->decoration_thickness : std::max(1.0f, sz * 0.06f);
            const litehtml::web_color deco = rec->decoration_color.is_current_color
                ? color : rec->decoration_color;
            SkPaint dp;
            dp.setColor(to_sk(deco));
            apply_opacity(dp);
            dp.setAntiAlias(false);
            const float x0 = static_cast<float>(pos.x);
            const float x1 = x0 + static_cast<float>(pos.width);
            const bool dbl = rec->decoration_style ==
                litehtml::text_decoration_style_double;
            auto draw_line = [&](float y) {
                c->drawRect(SkRect::MakeLTRB(x0, y, x1, y + thick), dp);
                if (dbl) c->drawRect(SkRect::MakeLTRB(x0, y + thick * 2.0f, x1, y + thick * 3.0f), dp);
            };
            if (rec->decoration_line & litehtml::text_decoration_line_underline)
                draw_line(baseline + std::max(1.0f, fm.fDescent * 0.25f));
            if (rec->decoration_line & litehtml::text_decoration_line_line_through)
                draw_line(baseline - fm.fAscent * 0.4f);
            if (rec->decoration_line & litehtml::text_decoration_line_overline)
                draw_line(static_cast<float>(pos.y));
        }
    }

    // 阶段16：text-emphasis 着重号（水平排版；竖排走 ReadingLayout 独立通道）。
    // 每个非空白码点画一个标记：dot/circle 用圆、triangle 用三角、sesame 用小椭圆
    // 近似、double-circle 用双圆近似；open 走描边。位置贴行盒上/下缘（近似排版，
    // 不撑开行高），颜色默认随文字色（N2 夜间 remap 同源）。
    if (rec && !rec->emphasis_style.empty() && rec->emphasis_style != "none") {
        if (SkCanvas* c = canvas()) {
            const std::string& es = rec->emphasis_style;
            const bool open = es.find("open") != std::string::npos;
            enum EmpShape { EmpDot, EmpCircle, EmpDoubleCircle, EmpTriangle, EmpSesame };
            EmpShape shape = EmpDot;
            if (es.find("triangle") != std::string::npos) shape = EmpTriangle;
            else if (es.find("double-circle") != std::string::npos) shape = EmpDoubleCircle;
            else if (es.find("circle") != std::string::npos) shape = EmpCircle;
            else if (es.find("sesame") != std::string::npos) shape = EmpSesame;
            const float sz = rec->size;
            float r = 0.10f * sz;
            if (shape == EmpCircle || shape == EmpDoubleCircle) r = 0.16f * sz;
            else if (shape == EmpTriangle) r = 0.18f * sz;
            const litehtml::web_color mc = rec->emphasis_color.is_current_color
                ? color : rec->emphasis_color;
            const bool under =
                (rec->emphasis_position & litehtml::text_emphasis_position_under) != 0;
            const float edge = std::max(2.0f, 0.14f * sz);
            const float cy = under
                ? static_cast<float>(pos.y) + static_cast<float>(pos.height) - edge
                : static_cast<float>(pos.y) + edge;
            SkPaint mp;
            mp.setColor(to_sk(mc));
            apply_opacity(mp);
            mp.setAntiAlias(true);
            if (open || shape == EmpDoubleCircle) {
                mp.setStyle(SkPaint::kStroke_Style);
                mp.setStrokeWidth(std::max(1.0f, 0.05f * sz));
            }
            // 单码点推进（含多字节 UTF-8）；拉丁字内逐字符，CJK 通常一段一码点。
            // 分段路径下 advance 必须取该码点所属段的字面，否则标记会与字形错位。
            auto adv_of = [&](std::ptrdiff_t off, const char* t, std::size_t len) -> float {
                for (std::size_t i = 0; i < seg->fonts.size(); ++i) {
                    const std::uint32_t o = static_cast<std::uint32_t>(off);
                    if (o >= seg->begin[i] && o < seg->end[i]) {
                        return seg->fonts[i].measureText(t, len, SkTextEncoding::kUTF8);
                    }
                }
                return font.measureText(t, len, SkTextEncoding::kUTF8);
            };
            const char* t = text;
            const char* t_end = text + std::strlen(text);
            float pen = static_cast<float>(pos.x);
            while (t < t_end) {
                const unsigned char b0 = static_cast<unsigned char>(t[0]);
                int n = 1;
                SkUnichar cp = b0;
                if (b0 >= 0xF0) { n = 4; cp = b0 & 0x07; }
                else if (b0 >= 0xE0) { n = 3; cp = b0 & 0x0F; }
                else if (b0 >= 0xC0) { n = 2; cp = b0 & 0x1F; }
                if (t + n > t_end) n = 1;
                else {
                    for (int i = 1; i < n; ++i)
                        cp = (cp << 6) | (static_cast<unsigned char>(t[i]) & 0x3F);
                }
                const float adv = (seg ? adv_of(t - text, t, static_cast<std::size_t>(n))
                                       : font.measureText(t, static_cast<std::size_t>(n),
                                                         SkTextEncoding::kUTF8));
                const bool ws = cp == 0x20 || cp == 0x09 || cp == 0x0A || cp == 0x0D ||
                                cp == 0xA0 || cp == 0x3000;
                if (!ws) {
                    const float cx = pen + adv * 0.5f;
                    switch (shape) {
                        case EmpTriangle: {
                            SkPath tri;
                            tri.moveTo(cx, cy - r);
                            tri.lineTo(cx + r, cy + r);
                            tri.lineTo(cx - r, cy + r);
                            tri.close();
                            c->drawPath(tri, mp);
                            break;
                        }
                        case EmpDoubleCircle: {
                            c->drawCircle(cx, cy, r, mp);
                            SkPaint inner = mp;
                            inner.setStyle(SkPaint::kFill_Style);
                            c->drawCircle(cx, cy, r * 0.45f, inner);
                            break;
                        }
                        case EmpSesame: {
                            SkPaint sp = mp;
                            sp.setStyle(SkPaint::kFill_Style);
                            c->drawOval(SkRect::MakeLTRB(cx - r * 0.7f, cy - r * 1.4f,
                                                         cx + r * 0.7f, cy + r * 1.4f), sp);
                            break;
                        }
                        case EmpCircle:
                        case EmpDot:
                        default:
                            c->drawCircle(cx, cy, r, mp);
                            break;
                    }
                }
                pen += adv;
                t += n;
            }
        }
    }
    pixels_dirty_ = true;
}

namespace {
// 图片背景裁剪：直角走 clipRect，圆角走 clipRRect（CSS 背景图按 border-radius 裁切）。
void clip_to_box_radius(SkCanvas* c, const litehtml::background_layer& layer)
{
    const litehtml::position& box = layer.border_box;
    SkRRect rrect;
    if (!make_rrect(box, layer.border_radius, rrect)) {
        c->clipRect(SkRect::MakeLTRB(static_cast<float>(box.left()),
                                     static_cast<float>(box.top()),
                                     static_cast<float>(box.right()),
                                     static_cast<float>(box.bottom())));
        return;
    }
    c->clipRRect(rrect, SkClipOp::kIntersect, true);
}

#ifdef SR_HAS_SSE2
inline __m128i load_rgba4_16(const std::uint8_t* p) {
    int v;
    std::memcpy(&v, p, 4);
    return _mm_unpacklo_epi8(_mm_cvtsi32_si128(v), _mm_setzero_si128());
}
#endif

// 定点双线性缩放（直通 RGBA → 预乘 RGBA）。本 vcpkg skia 构建的采样管线约
// 300ns/目标像素（整页 ~240ms），自实现 ~10ms；premul=false 仅用于不透明图。
// 行/列映射与权重预先算好，内层只做加载与乘加（无除法、无可变步进误差）。
// 16 位域安全：两权重和为 256，乘加和 ≤255×256+128 < 65536。
void scale_rgba_bilinear(const std::uint8_t* src, int sw, int sh, std::uint8_t* dst,
                         int dw, int dh, bool premul) {
    std::vector<std::uint32_t> x0_off(static_cast<std::size_t>(dw));
    std::vector<std::uint32_t> x1_off(static_cast<std::size_t>(dw));
    std::vector<unsigned> xw(static_cast<std::size_t>(dw));
    for (int x = 0; x < dw; ++x) {
        const std::uint64_t fx = static_cast<std::uint64_t>(x) * 256u *
                                 static_cast<std::uint64_t>(sw) /
                                 static_cast<std::uint64_t>(dw);
        const int x0 = static_cast<int>(fx >> 8);
        const int x1 = x0 + 1 < sw ? x0 + 1 : x0;
        x0_off[x] = static_cast<std::uint32_t>(x0 * 4);
        x1_off[x] = static_cast<std::uint32_t>(x1 * 4);
        xw[x] = static_cast<unsigned>(fx & 255u);
    }
    for (int y = 0; y < dh; ++y) {
        const std::uint64_t fy = static_cast<std::uint64_t>(y) * 256u *
                                 static_cast<std::uint64_t>(sh) /
                                 static_cast<std::uint64_t>(dh);
        const int y0 = static_cast<int>(fy >> 8);
        const int wy = static_cast<int>(fy & 255u);
        const int y1 = y0 + 1 < sh ? y0 + 1 : y0;
        const std::uint8_t* r0 = src + static_cast<std::size_t>(y0) * sw * 4;
        const std::uint8_t* r1 = src + static_cast<std::size_t>(y1) * sw * 4;
        std::uint8_t* out = dst + static_cast<std::size_t>(y) * dw * 4;
        const int iwy0 = 256 - wy;
#ifdef SR_HAS_SSE2
        const __m128i iwy0v = _mm_set1_epi16(static_cast<short>(iwy0));
        const __m128i wyv = _mm_set1_epi16(static_cast<short>(wy));
        const __m128i rnd = _mm_set1_epi16(128);
        const __m128i one = _mm_set1_epi16(1);
        for (int x = 0; x < dw; ++x) {
            const int wx = static_cast<int>(xw[x]);
            const __m128i iwxv = _mm_set1_epi16(static_cast<short>(256 - wx));
            const __m128i wxv = _mm_set1_epi16(static_cast<short>(wx));
            const __m128i top = _mm_add_epi16(
                _mm_mullo_epi16(load_rgba4_16(r0 + x0_off[x]), iwxv),
                _mm_mullo_epi16(load_rgba4_16(r0 + x1_off[x]), wxv));
            const __m128i bot = _mm_add_epi16(
                _mm_mullo_epi16(load_rgba4_16(r1 + x0_off[x]), iwxv),
                _mm_mullo_epi16(load_rgba4_16(r1 + x1_off[x]), wxv));
            const __m128i hs = _mm_srli_epi16(_mm_add_epi16(top, rnd), 8);
            const __m128i hb = _mm_srli_epi16(_mm_add_epi16(bot, rnd), 8);
            __m128i c = _mm_srli_epi16(_mm_add_epi16(
                _mm_add_epi16(_mm_mullo_epi16(hs, iwy0v), _mm_mullo_epi16(hb, wyv)),
                rnd), 8);
            if (premul) {
                // y = (c*a + (c*a>>8) + 1) >> 8 即精确的 c*a/255。
                const __m128i a = _mm_shufflelo_epi16(c, _MM_SHUFFLE(3, 3, 3, 3));
                const __m128i x0 = _mm_mullo_epi16(c, a);
                __m128i acc = _mm_srli_epi16(x0, 8);
                acc = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(x0, acc), one), 8);
                c = _mm_insert_epi16(acc, _mm_extract_epi16(c, 3), 3);
            }
            const __m128i packed = _mm_packus_epi16(c, c);
            const int v = _mm_cvtsi128_si32(packed);
            std::memcpy(out + x * 4, &v, 4);
        }
#else
        for (int x = 0; x < dw; ++x) {
            const std::uint8_t* p00 = r0 + x0_off[x];
            const std::uint8_t* p01 = r0 + x1_off[x];
            const std::uint8_t* p10 = r1 + x0_off[x];
            const std::uint8_t* p11 = r1 + x1_off[x];
            const int wx = static_cast<int>(xw[x]);
            const int iwx0 = 256 - wx;
            unsigned c[4];
            for (int ch = 0; ch < 4; ++ch) {
                const int top = p00[ch] * iwx0 + p01[ch] * wx;
                const int bot = p10[ch] * iwx0 + p11[ch] * wx;
                c[ch] = static_cast<unsigned>((top * iwy0 + bot * wy) >> 16);
            }
            std::uint8_t* o = out + x * 4;
            if (premul && c[3] != 0u && c[3] != 255u) {
                o[0] = static_cast<std::uint8_t>(c[0] * c[3] / 255u);
                o[1] = static_cast<std::uint8_t>(c[1] * c[3] / 255u);
                o[2] = static_cast<std::uint8_t>(c[2] * c[3] / 255u);
                o[3] = static_cast<std::uint8_t>(c[3]);
            } else {
                o[0] = static_cast<std::uint8_t>(c[0]);
                o[1] = static_cast<std::uint8_t>(c[1]);
                o[2] = static_cast<std::uint8_t>(c[2]);
                o[3] = static_cast<std::uint8_t>(c[3]);
            }
        }
#endif
    }
}
} // namespace

void SkiaRenderTarget::draw_image(const litehtml::background_layer& layer, const std::string& key,
                                  const std::uint8_t* rgba, std::size_t /*stride*/,
                                  int img_w_px, int img_h_px) {
    if (!rgba || img_w_px <= 0 || img_h_px <= 0) return;
    const double prof_t0 = draw_prof().enabled ? prof_now_ms() : 0.0;
    struct ProfScope {
        double t0;
        ~ProfScope() {
            if (!draw_prof().enabled) return;
            draw_prof().image_ms += prof_now_ms() - t0;
            ++draw_prof().image_calls;
        }
    } prof_scope{prof_t0};
    const double t_prep0 = prof_t0;
    const litehtml::position& box = layer.border_box;
    const float bx = static_cast<float>(box.x);
    const float by = static_cast<float>(box.y);
    const float bw = static_cast<float>(box.width);
    const float bh = static_cast<float>(box.height);
    if (bw <= 0.0f || bh <= 0.0f) return;

    SkCanvas* c = canvas();
    if (!c) return;
    sk_sp<SkImage> img;
    if (auto it = m_impl->image_cache.find(key); it != m_impl->image_cache.end()) {
        const auto dim = m_impl->image_cache_dims.find(key);
        if (dim != m_impl->image_cache_dims.end() &&
            dim->second.first == img_w_px && dim->second.second == img_h_px) {
            img = it->second;
            m_impl->image_cache_touch(key);
        } else {
            // 源像素尺寸变了（同一 URL 键换了内容，如 DjVu 渐进补全）：丢弃旧
            // SkImage 与其缩放缓存，按新像素重建。
            m_impl->image_cache.erase(it);
            m_impl->image_cache_dims.erase(key);
        }
    }
    if (!img) {
        // straight RGBA → premul N32 复制（SkImage 不接受 unpremul）。
        // 不透明图（a==255 恒成立，扫描/照片常见）premul==straight，跳过逐像素乘除。
        const std::size_t px = static_cast<std::size_t>(img_w_px) * img_h_px;
        std::vector<std::uint8_t> premul(px * 4, 0);
        bool opaque = true;
        for (std::size_t i = 0; i < px; ++i)
            if (rgba[i * 4 + 3] != 255) { opaque = false; break; }
        if (opaque) {
            std::memcpy(premul.data(), rgba, px * 4);
        } else {
            for (std::size_t i = 0; i < px; ++i) {
                const std::size_t o = i * 4;
                const unsigned a = rgba[o + 3];
                premul[o + 0] = static_cast<std::uint8_t>(rgba[o + 0] * a / 255u);
                premul[o + 1] = static_cast<std::uint8_t>(rgba[o + 1] * a / 255u);
                premul[o + 2] = static_cast<std::uint8_t>(rgba[o + 2] * a / 255u);
                premul[o + 3] = static_cast<std::uint8_t>(a);
            }
        }
        const std::size_t row_bytes = static_cast<std::size_t>(img_w_px) * 4;
        // 缓冲所有权交给 SkImage，省掉一次整幅 memcpy（FromPixmapCopy 会再拷一遍）。
        // 不透明图以 kOpaque 声明，落位时可用 kSrc（本构建 src-over 整页 ~120ms）。
        auto* buf = new std::vector<std::uint8_t>(std::move(premul));
        img = SkImages::RasterFromPixmap(
            SkPixmap(SkImageInfo::Make(img_w_px, img_h_px, kRGBA_8888_SkColorType,
                                       opaque ? kOpaque_SkAlphaType : kPremul_SkAlphaType),
                     buf->data(), row_bytes),
            [](const void*, void* ctx) { delete static_cast<std::vector<std::uint8_t>*>(ctx); }, buf);
        if (!img) delete buf;
        else m_impl->image_cache_put(key, img, px * 4, img_w_px, img_h_px);
    }
    if (!img) return;
    if (draw_prof().enabled) draw_prof().image_prep_ms += prof_now_ms() - t_prep0;

    // batch27 阶段 B：repeat 平铺（no_repeat 保持 cover-fit；<img> 元素恒为
    // no_repeat，见 litehtml el_image.cpp——现有用例行为零变化）
    const litehtml::background_repeat rep = layer.repeat;
    if (rep != litehtml::background_repeat_no_repeat) {
        draw_image_repeat(layer, img.get(), img_w_px, img_h_px);
        return;
    }

    // contain-fit（scale = min，居中）：no_repeat 用于 <img> 元素与
    // background-repeat:no-repeat，不应裁切内容。cover-fit 会在盒宽高比偏离
    // 原图时裁掉上/下或左/右，EPUB 内 max-height:100% 场景尤为明显。
    const float scale = std::min(bw / static_cast<float>(img_w_px),
                                 bh / static_cast<float>(img_h_px));
    const float bg_w = static_cast<float>(img_w_px) * scale;
    const float bg_h = static_cast<float>(img_h_px) * scale;
    const float bg_x = bx + (bw - bg_w) * 0.5f;
    const float bg_y = by + (bh - bg_h) * 0.5f;

    // 设备像素预缩放 + 设备坐标 1:1 落位。skia 采样/混合管线在本构建约 300ns/目标
    // 像素（整页缩放 ~240ms、src-over 直落 ~120ms），故缩放改自实现定点双线性，
    // 落位重置到设备坐标后按整数矩形绘制；不透明图用 kSrc（~1ms），透明图退回 kSrcOver。
    const SkRect dst = SkRect::MakeLTRB(bg_x, bg_y, bg_x + bg_w, bg_y + bg_h);
    const float eff_sx = std::abs(sx_ * rsx_);
    const float eff_sy = std::abs(sy_ * rsy_);
    const int dev_w = std::max(1, static_cast<int>(std::lround(bg_w * eff_sx)));
    const int dev_h = std::max(1, static_cast<int>(std::lround(bg_h * eff_sy)));
    const bool opaque = img->isOpaque();

    const double t_scale0 = draw_prof().enabled ? prof_now_ms() : 0.0;
    const SkImage* draw_img = img.get();
    int draw_w = img_w_px, draw_h = img_h_px;
    if (dev_w != img_w_px || dev_h != img_h_px) {
        // 缩放缓存键必须包含「源像素尺寸」：同一 URL 键的源内容可能更换（DjVu
        // 渐进页先预览后补全），而显示盒几乎不变——只按设备尺寸作键会让补全后
        // 命中旧预览的缩放副本，表现为页面永远停在低清/灰阶。
        const std::string skey = key + "@" + std::to_string(img_w_px) + "x" +
                                 std::to_string(img_h_px) + ">" +
                                 std::to_string(dev_w) + "x" + std::to_string(dev_h);
        sk_sp<SkImage> small = m_impl->scaled_cache_get(skey);
        if (!small) {
            const double t_sdraw0 = draw_prof().enabled ? prof_now_ms() : 0.0;
            auto* buf = new std::vector<std::uint8_t>(
                static_cast<std::size_t>(dev_w) * dev_h * 4);
            scale_rgba_bilinear(rgba, img_w_px, img_h_px, buf->data(), dev_w, dev_h, !opaque);
            if (draw_prof().enabled) draw_prof().image_scale_draw_ms += prof_now_ms() - t_sdraw0;
            small = SkImages::RasterFromPixmap(
                SkPixmap(SkImageInfo::Make(dev_w, dev_h, kRGBA_8888_SkColorType,
                                           opaque ? kOpaque_SkAlphaType : kPremul_SkAlphaType),
                         buf->data(), static_cast<std::size_t>(dev_w) * 4),
                [](const void*, void* ctx) {
                    delete static_cast<std::vector<std::uint8_t>*>(ctx);
                },
                buf);
            if (!small) delete buf;
            else m_impl->scaled_cache_put(skey, small,
                                          static_cast<std::size_t>(dev_w) * dev_h * 4);
        }
        if (small) {
            draw_img = small.get();
            draw_w = dev_w;
            draw_h = dev_h;
        }
    }
    if (draw_prof().enabled) draw_prof().image_scale_ms += prof_now_ms() - t_scale0;

    const double t_blit0 = draw_prof().enabled ? prof_now_ms() : 0.0;
    SkPaint p;
    p.setAntiAlias(false);
    if (opaque && current_opacity() >= 0.999f) p.setBlendMode(SkBlendMode::kSrc);
    apply_opacity(p);
    c->save();
    clip_to_box_radius(c, layer);   // 背景不外溢 border_box（圆角时按半径裁角）
    SkRect dev_rect;
    c->getTotalMatrix().mapRect(&dev_rect, dst);
    dev_rect = SkRect::MakeLTRB(std::lround(dev_rect.fLeft), std::lround(dev_rect.fTop),
                                std::lround(dev_rect.fRight), std::lround(dev_rect.fBottom));
    c->resetMatrix();   // 设备坐标整数 1:1（clip 已按设备空间保存，不受影响）
    c->drawImageRect(draw_img,
                     SkRect::MakeWH(static_cast<float>(draw_w), static_cast<float>(draw_h)),
                     dev_rect, SkSamplingOptions(SkFilterMode::kNearest), &p,
                     SkCanvas::kFast_SrcRectConstraint);
    c->restore();
    if (draw_prof().enabled) draw_prof().image_blit_ms += prof_now_ms() - t_blit0;
    pixels_dirty_ = true;   // P2-1：图像绘制改变表面，标记读回缓冲脏
    if (draw_prof().enabled) {
        std::snprintf(draw_prof().last_image_key, sizeof(draw_prof().last_image_key),
                      "%s", key.c_str());
        draw_prof().last_image_src_w = img_w_px;
        draw_prof().last_image_src_h = img_h_px;
        draw_prof().last_image_dst_w = dev_w;
        draw_prof().last_image_dst_h = dev_h;
        draw_prof().last_image_prescaled = (draw_w != img_w_px || draw_h != img_h_px) ? 1 : 0;
    }
}

void SkiaRenderTarget::draw_image_repeat(const litehtml::background_layer& layer,
                                         const SkImage* img,
                                         int /*img_w_px*/, int /*img_h_px*/) {
    // batch27 阶段 B：background-repeat 平铺——平铺几何直接采用 litehtml 烘进
    // layer.origin_box 的结果（background-size 尺寸化 + background-position 定位后
    // 的图块矩形）；绘制域 = border_box ∩ clip_box。tile 模式：平铺轴 kRepeat，
    // 非平铺轴限制到单图块（[ax, ax+tw)）。
    SkCanvas* c = canvas();
    if (!c) return;
    const float bx = static_cast<float>(layer.border_box.x);
    const float by = static_cast<float>(layer.border_box.y);
    const float bw = static_cast<float>(layer.border_box.width);
    const float bh = static_cast<float>(layer.border_box.height);
    if (bw <= 0.0f || bh <= 0.0f) return;
    const litehtml::background_repeat rep = layer.repeat;
    const bool tile_x = (rep == litehtml::background_repeat_repeat ||
                         rep == litehtml::background_repeat_repeat_x);
    const bool tile_y = (rep == litehtml::background_repeat_repeat ||
                         rep == litehtml::background_repeat_repeat_y);
    const float tw = static_cast<float>(layer.origin_box.width);
    const float th = static_cast<float>(layer.origin_box.height);
    const float ax = static_cast<float>(layer.origin_box.x);
    const float ay = static_cast<float>(layer.origin_box.y);
    if (tw <= 0.0f || th <= 0.0f) return;
    const float cx0 = static_cast<float>(layer.clip_box.x);
    const float cy0 = static_cast<float>(layer.clip_box.y);
    const float cx1 = cx0 + static_cast<float>(layer.clip_box.width);
    const float cy1 = cy0 + static_cast<float>(layer.clip_box.height);

    float ux0 = std::max(bx, cx0), uy0 = std::max(by, cy0);
    float ux1 = std::min(bx + bw, cx1), uy1 = std::min(by + bh, cy1);
    if (!tile_x) { ux0 = std::max(ux0, ax); ux1 = std::min(ux1, ax + tw); }
    if (!tile_y) { uy0 = std::max(uy0, ay); uy1 = std::min(uy1, ay + th); }
    if (ux0 >= ux1 || uy0 >= uy1) return;

    SkMatrix m = SkMatrix::Translate(ax, ay);
    auto shader = img->makeShader(tile_x ? SkTileMode::kRepeat : SkTileMode::kClamp,
                                  tile_y ? SkTileMode::kRepeat : SkTileMode::kClamp,
                                  SkSamplingOptions(SkFilterMode::kLinear), &m);
    if (!shader) return;
    SkPaint p;
    p.setAntiAlias(false);
    p.setShader(std::move(shader));
    apply_opacity(p);
    c->save();
    c->clipRect(SkRect::MakeLTRB(bx, by, bx + bw, by + bh));   // 背景不外溢 border_box
    c->clipRect(SkRect::MakeLTRB(ux0, uy0, ux1, uy1));          // 绘制域（含单图块限制）
    c->drawRect(SkRect::MakeLTRB(ux0, uy0, ux1, uy1), p);
    c->restore();
    pixels_dirty_ = true;   // P2-1：平铺绘制改变表面
}

void SkiaRenderTarget::draw_image_rgba(float x, float y, float w, float h,
                                       const std::uint8_t* rgba, std::size_t stride,
                                       int src_h) {
    if (!rgba || w <= 0.0f || h <= 0.0f || stride < 4 || src_h <= 0) return;
    SkCanvas* c = canvas();
    if (!c) return;
    // 源网格只能由 stride（= 源宽×4）与 src_h 决定。用目标盒 w/h 反推会让 CSS 放大
    // 绘制（marker 图标、整页扫描）按目标网格索引源缓冲，读越界。
    const int iw = static_cast<int>(stride / 4);
    const int ih = src_h;
    const std::size_t px = static_cast<std::size_t>(iw) * static_cast<std::size_t>(ih);
    std::vector<std::uint8_t> premul(px * 4, 0);
    bool opaque = true;
    for (std::size_t i = 0; i < px; ++i)
        if (rgba[i * 4 + 3] != 255) { opaque = false; break; }
    if (opaque) {
        std::memcpy(premul.data(), rgba, px * 4);
    } else {
        for (std::size_t i = 0; i < px; ++i) {
            const std::size_t o = i * 4;
            const unsigned a = rgba[o + 3];
            premul[o + 0] = static_cast<std::uint8_t>(rgba[o + 0] * a / 255u);
            premul[o + 1] = static_cast<std::uint8_t>(rgba[o + 1] * a / 255u);
            premul[o + 2] = static_cast<std::uint8_t>(rgba[o + 2] * a / 255u);
            premul[o + 3] = static_cast<std::uint8_t>(a);
        }
    }
    // 缓冲所有权交给 SkImage，省掉一次整幅 memcpy（FromPixmapCopy 会再拷一遍）。
    auto* buf = new std::vector<std::uint8_t>(std::move(premul));
    auto img = SkImages::RasterFromPixmap(
        SkPixmap(SkImageInfo::Make(iw, ih, kRGBA_8888_SkColorType, kPremul_SkAlphaType),
                 buf->data(), static_cast<std::size_t>(iw) * 4),
        [](const void*, void* ctx) { delete static_cast<std::vector<std::uint8_t>*>(ctx); }, buf);
    if (!img) { delete buf; return; }
    SkPaint p;
    apply_opacity(p);
    c->drawImageRect(img.get(), SkRect::MakeXYWH(0.0f, 0.0f, static_cast<float>(iw),
                                                 static_cast<float>(ih)),
                     SkRect::MakeLTRB(x, y, x + w, y + h),
                     SkSamplingOptions(SkFilterMode::kLinear), &p,
                     SkCanvas::kFast_SrcRectConstraint);
    pixels_dirty_ = true;   // P2-1：图像绘制改变表面
}

void SkiaRenderTarget::draw_solid_fill(const litehtml::background_layer& layer,
                                       const litehtml::web_color& color) {
    const litehtml::position& box = layer.border_box;
    const float bx = static_cast<float>(box.left());
    const float by = static_cast<float>(box.top());
    const float br = static_cast<float>(box.right());
    const float bb = static_cast<float>(box.bottom());
    if (br <= bx || bb <= by) return;
    SkPaint p;
    p.setColor(to_sk(color));
    apply_opacity(p);
    p.setAntiAlias(false);
    SkCanvas* c = canvas();
    if (!c) return;
    SkRRect rrect;
    if (!make_rrect(layer.border_box, layer.border_radius, rrect)) {
        c->drawRect(SkRect::MakeLTRB(bx, by, br, bb), p);
    } else {
        // 圆角边缘走抗锯齿：非整数半径在无 AA 时呈锯齿状角点（圆角"看起来不圆"）。
        p.setAntiAlias(true);
        c->drawRRect(rrect, p);
    }
    pixels_dirty_ = true;   // P2-1：填充改变表面
}

void SkiaRenderTarget::draw_borders(const litehtml::borders& bdrs,
                                    const litehtml::position& draw_pos, bool /*root*/) {
    struct Side { float width; litehtml::web_color color; litehtml::border_style style; };
    const Side sides[4] = {
        { static_cast<float>(bdrs.top.width),    bdrs.top.color,    bdrs.top.style },
        { static_cast<float>(bdrs.right.width),  bdrs.right.color,  bdrs.right.style },
        { static_cast<float>(bdrs.bottom.width), bdrs.bottom.color, bdrs.bottom.style },
        { static_cast<float>(bdrs.left.width),   bdrs.left.color,   bdrs.left.style },
    };
    if (std::all_of(std::begin(sides), std::end(sides), [](const Side& s) { return s.width <= 0; }))
        return;

    SkCanvas* c = canvas();
    if (!c) return;
    const float l = static_cast<float>(draw_pos.left());
    const float t = static_cast<float>(draw_pos.top());
    const float r = static_cast<float>(draw_pos.right());
    const float b = static_cast<float>(draw_pos.bottom());

    // A2-6 圆角修复：有 border-radius 时直边+角弧必须连续。旧实现只画偏移直边、
    // 不画角弧 → 四角缺口。改为整环 rounded-rect（外 RRect − 内 RRect，even-odd）
    // 一次填充，角部自然闭合。仅处理四边同宽同色的常见圆角场景；逐边异色/虚线
    // 仍走下方直边路径（圆角+异色组合少见，保持旧行为不回归）。
    const bool has_radius = !is_all_zero(bdrs.radius);
    bool uniform = true;
    for (int i = 1; i < 4; ++i)
        if (sides[i].width != sides[0].width ||
            sides[i].color != sides[0].color ||
            sides[i].style != sides[0].style) uniform = false;
    const bool simple_style = sides[0].style == litehtml::border_style_solid ||
                              sides[0].style == litehtml::border_style_none;
    if (has_radius && uniform && simple_style && sides[0].width > 0) {
        const float w = sides[0].width;
        const litehtml::border_radiuses& rr = bdrs.radius;
        SkVector outer[4] = {
            SkPoint::Make((float)rr.top_left_x, (float)rr.top_left_y),
            SkPoint::Make((float)rr.top_right_x, (float)rr.top_right_y),
            SkPoint::Make((float)rr.bottom_right_x, (float)rr.bottom_right_y),
            SkPoint::Make((float)rr.bottom_left_x, (float)rr.bottom_left_y),
        };
        SkRRect ro; ro.setRectRadii(SkRect::MakeLTRB(l, t, r, b), outer);
        SkVector inner[4];
        for (int i = 0; i < 4; ++i)
            inner[i] = SkPoint::Make(std::max(0.0f, outer[i].fX - w),
                                     std::max(0.0f, outer[i].fY - w));
        SkRRect ri; ri.setRectRadii(SkRect::MakeLTRB(l + w, t + w, r - w, b - w), inner);
        SkPath ring;
        ring.addRRect(ro);
        ring.addRRect(ri);
        ring.setFillType(SkPathFillType::kEvenOdd);
        SkPaint fp;
        fp.setColor(to_sk(sides[0].color));
        apply_opacity(fp);
        fp.setAntiAlias(true);
        c->drawPath(ring, fp);
        pixels_dirty_ = true;
        return;
    }

    for (int i = 0; i < 4; ++i) {
        if (sides[i].width <= 0) continue;
        litehtml::web_color col = sides[i].color;
        switch (sides[i].style) {
        case litehtml::border_style_groove: adjust_side_color(col, 0.75f, col); break;
        case litehtml::border_style_ridge:  adjust_side_color(col, 1.25f, col); break;
        case litehtml::border_style_inset:  adjust_side_color(col, 0.60f, col); break;
        case litehtml::border_style_outset: adjust_side_color(col, 1.40f, col); break;
        default: break;
        }
        // A2-5：double 边框——三等分两条实线条带（外边 + 内边，中间留空带）。
        if (sides[i].style == litehtml::border_style_double) {
            const float w3 = sides[i].width / 3.0f;
            SkPaint fp;
            fp.setColor(to_sk(col));
            apply_opacity(fp);
            fp.setAntiAlias(false);
            switch (i) {
            case 0: c->drawRect(SkRect::MakeLTRB(l, t, r, t + w3), fp);
                    c->drawRect(SkRect::MakeLTRB(l, t + 2 * w3, r, t + sides[i].width), fp); break;
            case 1: c->drawRect(SkRect::MakeLTRB(r - w3, t, r, b), fp);
                    c->drawRect(SkRect::MakeLTRB(r - sides[i].width, t, r - 2 * w3, b), fp); break;
            case 2: c->drawRect(SkRect::MakeLTRB(l, b - w3, r, b), fp);
                    c->drawRect(SkRect::MakeLTRB(l, b - sides[i].width, r, b - 2 * w3), fp); break;
            case 3: c->drawRect(SkRect::MakeLTRB(l, t, l + w3, b), fp);
                    c->drawRect(SkRect::MakeLTRB(l + 2 * w3, t, l + sides[i].width, b), fp); break;
            }
            continue;
        }
        SkPaint p;
        p.setColor(to_sk(col));
        apply_opacity(p);
        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(sides[i].width);
        p.setAntiAlias(false);
        if (sides[i].style == litehtml::border_style_dotted ||
            sides[i].style == litehtml::border_style_dashed) {
            const SkScalar dash = sides[i].style == litehtml::border_style_dotted
                ? sides[i].width : sides[i].width * 3.0f;
            const SkScalar intervals[2] = { dash, dash };
            p.setPathEffect(SkDashPathEffect::Make(intervals, 2, 0.0f));
            p.setStrokeCap(SkPaint::kRound_Cap);
        }
        SkPath path;
        switch (i) {
        case 0: path.moveTo(l + bdrs.radius.top_left_x, t);
                path.lineTo(r - bdrs.radius.top_right_x, t); break;          // top
        case 1: path.moveTo(r, t + bdrs.radius.top_right_x);
                path.lineTo(r, b - bdrs.radius.bottom_right_x); break;        // right
        case 2: path.moveTo(r - bdrs.radius.bottom_right_x, b);
                path.lineTo(l + bdrs.radius.bottom_left_x, b); break;         // bottom
        case 3: path.moveTo(l, b - bdrs.radius.bottom_left_x);
                path.lineTo(l, t + bdrs.radius.top_left_x); break;            // left
        }
        c->drawPath(path, p);
    }
    pixels_dirty_ = true;   // P2-1：边框绘制改变表面
}

void SkiaRenderTarget::draw_list_marker(const litehtml::list_marker& marker) {
    const float x = static_cast<float>(marker.pos.x);
    const float y = static_cast<float>(marker.pos.y);
    const float w = static_cast<float>(marker.pos.width);
    const float h = static_cast<float>(marker.pos.height);
    if (w <= 0.0f || h <= 0.0f) return;
    SkCanvas* c = canvas();
    if (!c) return;
    SkPaint p;
    p.setColor(to_sk(marker.color));
    apply_opacity(p);
    p.setAntiAlias(true);
    switch (marker.marker_type) {
    case litehtml::list_style_type_disc:
        c->drawCircle(x + w * 0.5f, y + h * 0.5f, w * 0.5f, p);
        break;
    case litehtml::list_style_type_circle: {
        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(w * 0.1f);
        c->drawCircle(x + w * 0.5f, y + h * 0.5f, w * 0.5f, p);
        break;
    }
    case litehtml::list_style_type_square:
        p.setAntiAlias(false);
        c->drawRect(SkRect::MakeLTRB(x, y, x + w, y + h), p);
        break;
    default:
        break;   // decimal 等文本符号由 draw_text 自绘；image 符号两侧同现状（未实现）
    }
    pixels_dirty_ = true;   // P2-1：列表符号绘制改变表面
}

void SkiaRenderTarget::draw_linear_gradient(
    const litehtml::background_layer::linear_gradient& g,
    const litehtml::background_layer& layer)
{
    if (g.color_points.empty()) return;
    SkCanvas* c = canvas();
    if (!c) return;
    const auto stops = sorted_stops(g.color_points);
    std::vector<SkColor> colors;
    std::vector<SkScalar> pos;
    build_stop_arrays(stops, colors, pos);
    const SkPoint pts[2] = { to_sk(g.start), to_sk(g.end) };
    auto shader = SkGradientShader::MakeLinear(pts, colors.data(), pos.data(),
                                               static_cast<int>(colors.size()),
                                               SkTileMode::kClamp);
    if (!shader) return;
    SkPaint p;
    p.setShader(std::move(shader));
    apply_opacity(p);
    p.setAntiAlias(true);
    const litehtml::position& box = layer.border_box;
    SkRRect rrect;
    if (!make_rrect(box, layer.border_radius, rrect)) {
        c->drawRect(SkRect::MakeLTRB(static_cast<float>(box.left()),
                                     static_cast<float>(box.top()),
                                     static_cast<float>(box.right()),
                                     static_cast<float>(box.bottom())), p);
    } else {
        c->drawRRect(rrect, p);
    }
    pixels_dirty_ = true;   // P2-1：线性渐变绘制改变表面
}

void SkiaRenderTarget::draw_radial_gradient(
    const litehtml::background_layer::radial_gradient& g,
    const litehtml::background_layer& layer)
{
    if (g.color_points.empty()) return;
    SkCanvas* c = canvas();
    if (!c) return;
    const auto stops = sorted_stops(g.color_points);
    std::vector<SkColor> colors;
    std::vector<SkScalar> pos;
    build_stop_arrays(stops, colors, pos);

    const SkScalar rx = std::max(g.radius.x, 0.001f);
    const SkScalar ry = std::max(g.radius.y, 0.001f);
    const SkPoint center = to_sk(g.position);
    SkMatrix local;
    if (std::abs(g.radius.x - g.radius.y) > 1e-6f && g.radius.x > 0.0f) {
        // 椭圆径向（D2D CreateRadialGradientBrush 支持 rx/ry 双半径）：
        // 渐变空间 q = T(c)·S(ry/rx, 1)·T(-c)·p，t = |q-c|/ry 与椭圆几何一致
        local.setTranslate(center.fX, center.fY);
        local.preScale(ry / rx, 1.0f);
        local.preTranslate(-center.fX, -center.fY);
    }
    auto shader = SkGradientShader::MakeRadial(center, ry, colors.data(), pos.data(),
                                               static_cast<int>(colors.size()),
                                               SkTileMode::kClamp,
                                               0, &local);
    if (!shader) return;
    SkPaint p;
    p.setShader(std::move(shader));
    apply_opacity(p);
    p.setAntiAlias(true);
    const litehtml::position& box = layer.border_box;
    // 圆角背景：渐变同样按 border-radius 裁圆角（旧实现恒为方角，
    // 同一张卡片换渐变后四角突变）。
    SkRRect rrect;
    if (!make_rrect(box, layer.border_radius, rrect)) {
        c->drawRect(SkRect::MakeLTRB(static_cast<float>(box.left()),
                                     static_cast<float>(box.top()),
                                     static_cast<float>(box.right()),
                                     static_cast<float>(box.bottom())), p);
    } else {
        c->drawRRect(rrect, p);
    }
    pixels_dirty_ = true;   // P2-1：渐变绘制改变表面
}

void SkiaRenderTarget::draw_conic_gradient(
    const litehtml::background_layer::conic_gradient& g,
    const litehtml::background_layer& layer)
{
    if (g.color_points.empty()) return;
    SkCanvas* c = canvas();
    if (!c) return;
    const auto stops = sorted_stops(g.color_points);
    std::vector<SkColor> colors;
    std::vector<SkScalar> pos;
    build_stop_arrays(stops, colors, pos);
    // t=0 起始方向为 -x（左侧），随 g.angle 度顺时针旋转。
    // 注意：Skia sweep 的 t=(θ-start)/(end-start) 不做角度回绕，kClamp 会把
    // start 一侧的负 t 全部钳到 0（整面首色）；角度环必须用 kRepeat。
    const SkScalar start = 180.0f + g.angle;
    const SkScalar end = start + 360.0f;
    auto shader = SkGradientShader::MakeSweep(g.position.x, g.position.y,
                                              colors.data(), pos.data(),
                                              static_cast<int>(colors.size()),
                                              SkTileMode::kRepeat,
                                              start, end, 0, nullptr);
    if (!shader) return;
    SkPaint p;
    p.setShader(std::move(shader));
    apply_opacity(p);
    p.setAntiAlias(true);
    const litehtml::position& box = layer.border_box;
    // 圆角背景：渐变同样按 border-radius 裁圆角（旧实现恒为方角，
    // 同一张卡片换渐变后四角突变）。
    SkRRect rrect;
    if (!make_rrect(box, layer.border_radius, rrect)) {
        c->drawRect(SkRect::MakeLTRB(static_cast<float>(box.left()),
                                     static_cast<float>(box.top()),
                                     static_cast<float>(box.right()),
                                     static_cast<float>(box.bottom())), p);
    } else {
        c->drawRRect(rrect, p);
    }
    pixels_dirty_ = true;   // P2-1：渐变绘制改变表面
}

void SkiaRenderTarget::push_clip(const litehtml::position& pos,
                                 const litehtml::border_radiuses& radius) {
    SkCanvas* c = canvas();
    if (!c) return;
    c->save();
    const SkRect rc = SkRect::MakeLTRB(static_cast<float>(pos.left()),
                                       static_cast<float>(pos.top()),
                                       static_cast<float>(pos.right()),
                                       static_cast<float>(pos.bottom()));
    SkRRect rrect;
    if (!make_rrect(pos, radius, rrect)) {
        c->clipRect(rc);
    } else {
        c->clipRRect(rrect, SkClipOp::kIntersect, true);
    }
}

void SkiaRenderTarget::pop_clip() {
    if (SkCanvas* c = canvas()) c->restore();
}

void SkiaRenderTarget::push_opacity(float opacity) {
    if (!m_impl) return;
    const float cur = m_impl->opacity_stack.empty() ? 1.0f : m_impl->opacity_stack.back();
    m_impl->opacity_stack.push_back(cur * std::clamp(opacity, 0.0f, 1.0f));
}

void SkiaRenderTarget::pop_opacity() {
    if (!m_impl || m_impl->opacity_stack.empty()) return;
    m_impl->opacity_stack.pop_back();
}

float SkiaRenderTarget::current_opacity() const {
    if (!m_impl || m_impl->opacity_stack.empty()) return 1.0f;
    return m_impl->opacity_stack.back();
}

void SkiaRenderTarget::apply_opacity(SkPaint& p) const {
    const float o = current_opacity();
    if (o < 0.999f) p.setAlphaf(p.getAlphaf() * std::clamp(o, 0.0f, 1.0f));
}

void SkiaRenderTarget::push_mask(const std::vector<MaskLayerPaint>& layers) {
    Impl::MaskFrame frame;
    if (SkCanvas* c = canvas()) {
        for (const auto& L : layers) {
            Impl::MaskLayerShader ml;
            ml.origin = to_sk_rect(L.origin_box);
            ml.area = to_sk_rect(L.border_box);   // 蒙版只在元素 border box 内绘制
            if (!L.no_clip) ml.area = intersect_rect(ml.area, to_sk_rect(L.clip_box));
            const bool rx = mask_repeat_x(L.repeat);
            const bool ry = mask_repeat_y(L.repeat);
            if (!rx) {
                ml.area.fLeft = std::max(ml.area.fLeft, ml.origin.fLeft);
                ml.area.fRight = std::min(ml.area.fRight, ml.origin.fRight);
            }
            if (!ry) {
                ml.area.fTop = std::max(ml.area.fTop, ml.origin.fTop);
                ml.area.fBottom = std::min(ml.area.fBottom, ml.origin.fBottom);
            }
            if (L.rgba) {
                ml.shader = make_mask_image_shader(L, rx ? SkTileMode::kRepeat : SkTileMode::kClamp,
                                                   ry ? SkTileMode::kRepeat : SkTileMode::kClamp);
            } else if (L.source) {
                // 渐变 shader 只在 origin_box 内有效，绘制域同步收窄。
                ml.shader = make_mask_gradient_shader(*L.source, L.origin_box);
                ml.area = intersect_rect(ml.area, ml.origin);
            }
            if (!ml.shader || ml.area.isEmpty()) continue;
            ml.composite = mask_composite_blend(L.composite);
            ml.luminance = (L.mode == litehtml::mask_mode_luminance);
            frame.layers.push_back(std::move(ml));
        }
        if (!frame.layers.empty()) {
            c->saveLayer(nullptr, nullptr);   // 内容层：随后被 mask 以 DstIn 裁切
            frame.saved = true;
        }
    }
    m_impl->mask_stack.push_back(std::move(frame));
}

void SkiaRenderTarget::pop_mask() {
    if (!m_impl || m_impl->mask_stack.empty()) return;
    Impl::MaskFrame frame = std::move(m_impl->mask_stack.back());
    m_impl->mask_stack.pop_back();
    SkCanvas* c = canvas();
    if (!c || !frame.saved) return;

    // 蒙版单独成层，以 DstIn 合成到内容层；层间复合从底到顶累加。
    SkPaint layerPaint;
    layerPaint.setBlendMode(SkBlendMode::kDstIn);
    c->saveLayer(nullptr, &layerPaint);
    for (std::size_t i = frame.layers.size(); i-- > 0;) {
        const Impl::MaskLayerShader& L = frame.layers[i];
        const bool bottom = (i + 1 == frame.layers.size());
        SkPaint p;
        p.setAntiAlias(true);
        p.setShader(L.shader);
        p.setBlendMode(bottom ? SkBlendMode::kSrcOver : L.composite);
        if (L.luminance) p.setColorFilter(luminance_to_alpha_filter());
        c->save();
        c->clipRect(L.area);
        c->drawRect(L.area, p);
        c->restore();
    }
    c->restore();   // 蒙版层 → DstIn 到内容层
    c->restore();   // 内容层 → 正常合成回页面
    pixels_dirty_ = true;
}

void SkiaRenderTarget::draw_box_shadow(const litehtml::position& box,
                                       const litehtml::border_radiuses& radius,
                                       const litehtml::shadow_paint& shadow) {
    if (shadow.color.alpha == 0) return;
    const float bw = static_cast<float>(box.width);
    const float bh = static_cast<float>(box.height);
    if (bw <= 0.0f || bh <= 0.0f) return;
    SkCanvas* c = canvas();
    if (!c) return;

    auto make_rrect = [](const SkRect& rc, const litehtml::border_radiuses& r, float delta) {
        SkVector radii[4] = {
            SkPoint::Make(std::max(0.0f, static_cast<float>(r.top_left_x) + delta),
                          std::max(0.0f, static_cast<float>(r.top_left_y) + delta)),
            SkPoint::Make(std::max(0.0f, static_cast<float>(r.top_right_x) + delta),
                          std::max(0.0f, static_cast<float>(r.top_right_y) + delta)),
            SkPoint::Make(std::max(0.0f, static_cast<float>(r.bottom_right_x) + delta),
                          std::max(0.0f, static_cast<float>(r.bottom_right_y) + delta)),
            SkPoint::Make(std::max(0.0f, static_cast<float>(r.bottom_left_x) + delta),
                          std::max(0.0f, static_cast<float>(r.bottom_left_y) + delta)),
        };
        SkRRect rr;
        rr.setRectRadii(rc, radii);
        return rr;
    };

    const SkRect boxRc = to_sk_rect(box);
    const SkRRect boxRr = make_rrect(boxRc, radius, 0.0f);
    const float ox = static_cast<float>(shadow.x);
    const float oy = static_cast<float>(shadow.y);
    const float spread = static_cast<float>(shadow.spread);
    const float blur = static_cast<float>(shadow.blur);

    SkPaint p;
    p.setAntiAlias(true);
    p.setColor(to_sk(shadow.color));
    apply_opacity(p);
    if (blur > 0.01f) p.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, blur * 0.5f));

    if (!shadow.inset) {
        // outset：盒外可见，盒内被抠除（CSS 语义）。
        const SkRect sr = SkRect::MakeLTRB(boxRc.left() + ox - spread, boxRc.top() + oy - spread,
                                           boxRc.right() + ox + spread, boxRc.bottom() + oy + spread);
        c->save();
        c->clipRRect(boxRr, SkClipOp::kDifference, true);
        c->drawRRect(make_rrect(sr, radius, spread), p);
        c->restore();
    } else {
        // inset：盒内可见；外盒与内盒（偏移+spread 收缩）之间成环。
        const SkRect inner = SkRect::MakeLTRB(boxRc.left() + ox + spread, boxRc.top() + oy + spread,
                                              boxRc.right() + ox - spread, boxRc.bottom() + oy - spread);
        SkPath path;
        path.setFillType(SkPathFillType::kEvenOdd);
        path.addRRect(boxRr);
        if (!inner.isEmpty()) path.addRRect(make_rrect(inner, radius, -spread));
        c->save();
        c->clipRRect(boxRr, SkClipOp::kIntersect, true);
        c->drawPath(path, p);
        c->restore();
    }
    pixels_dirty_ = true;
}

void SkiaRenderTarget::clear_device_caches() {
    // 换书清理：图片缓存（draw_image URL 键）与快照
    if (m_impl) {
        m_impl->image_cache.clear();
        m_impl->image_cache_bytes.clear();
        m_impl->scaled_cache.clear();
        m_impl->scaled_order.clear();
        m_impl->scaled_pos.clear();
        m_impl->scaled_total = 0;
        m_impl->image_cache_order.clear();
        m_impl->image_cache_pos.clear();
        m_impl->image_cache_total = 0;
    }
    pixels_dirty_ = true;
}

bool SkiaRenderTarget::snapshot_png(const std::string& utf8_path) {
    return save_png(utf8_path);
}

// ---- 像素读回 / 导出 ----

void SkiaRenderTarget::sync_pixels() const {
    if (!m_impl || !m_impl->surface) return;
    const int w = m_impl->surface->width();
    const int h = m_impl->surface->height();
    const std::size_t need = static_cast<std::size_t>(w) * h * 4;
    // P2-1：转换结果缓存。帧内重复 rgba()/save_ppm/save_png 且缓冲未脏时直接复用
    // 上一次 straight 结果，不再每次都全缓冲遍历（旧实现无视 pixels_dirty_ 每次重算）。
    if (!pixels_dirty_ && pixels_.size() == need) return;

    pixels_.assign(need, 255);
    // 优先“输出即目标格式”：让 Skia 直接读回 kRGBA_8888 + kUnpremul，由 Skia 内部
    // 完成 premul→straight 转换（原生优化），避免本 TU 逐像素除法循环；失败再回退
    // 下方手工 peekPixels 转换（保留旧平台字节序判定，行为兜底）。
    // 表面为 kOpaque：直接请求不透明读回（无 premul→straight 逐像素转换）。
    const SkImageInfo straight_info =
        SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kOpaque_SkAlphaType);
    if (m_impl->surface->readPixels(straight_info, pixels_.data(),
                                    static_cast<std::size_t>(w) * 4, 0, 0)) {
        pixels_dirty_ = false;
        ++pixel_sync_count_;
        return;
    }

    SkPixmap pm;
    if (!m_impl->surface->peekPixels(&pm)) return;
    // 按表面实际 colorType 运行期判定字节序（batch27 修复：原编译期 kN32 判定在
    // Windows（N32=BGRA）上对显式 kRGBA_8888 表面（9136009 引入）多交换了一次
    // R/B——Linux N32=RGBA 掩盖了该缺陷，Windows skia 树回归实测暴露）
    const bool bgra = (pm.info().colorType() == kBGRA_8888_SkColorType);
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* row = static_cast<const std::uint8_t*>(pm.addr(0, y));
        for (int x = 0; x < w; ++x) {
            const std::uint8_t* px = row + static_cast<std::size_t>(x) * 4;
            const std::size_t di = (static_cast<std::size_t>(y) * w + x) * 4;
            std::uint8_t pr, pg, pb, pa;
            if (bgra) {
                pr = px[2]; pg = px[1]; pb = px[0]; pa = px[3];
            } else {
                pr = px[0]; pg = px[1]; pb = px[2]; pa = px[3];
            }
            // premul → straight（离屏读回 straight 契约）
            if (pa == 0) {
                pixels_[di + 0] = pixels_[di + 1] = pixels_[di + 2] = 0;
                pixels_[di + 3] = 0;
            } else if (pa != 255) {
                pixels_[di + 0] = static_cast<std::uint8_t>(pr * 255u / pa);
                pixels_[di + 1] = static_cast<std::uint8_t>(pg * 255u / pa);
                pixels_[di + 2] = static_cast<std::uint8_t>(pb * 255u / pa);
                pixels_[di + 3] = pa;
            } else {
                pixels_[di + 0] = pr;
                pixels_[di + 1] = pg;
                pixels_[di + 2] = pb;
                pixels_[di + 3] = pa;
            }
        }
    }
    pixels_dirty_ = false;
    ++pixel_sync_count_;
}

const std::vector<std::uint8_t>& SkiaRenderTarget::rgba() {
    sync_pixels();
    return pixels_;
}

bool SkiaRenderTarget::save_ppm(const std::string& path) const {
    sync_pixels();
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    std::fprintf(f, "P6\n%d %d\n255\n", width_, height_);
    for (std::size_t i = 0; i < pixels_.size(); i += 4) {
        std::fputc(pixels_[i + 0], f);
        std::fputc(pixels_[i + 1], f);
        std::fputc(pixels_[i + 2], f);
    }
    std::fclose(f);
    return true;
}

bool SkiaRenderTarget::save_png(const std::string& path) const {
    sync_pixels();
#ifdef SR_SKIA_HAS_STB_WRITE
    if (pixels_.empty() || width_ <= 0 || height_ <= 0) return false;
    return stbi_write_png(path.c_str(), width_, height_, 4,
                          pixels_.data(), width_ * 4) != 0;
#else
    (void)path;
    return false;
#endif
}

const SkiaDecodedImage* SkiaRenderTarget::get_image(const std::string& url) {
    if (url.empty()) return nullptr;
    if (auto it = image_cache_.find(url); it != image_cache_.end())
        return it->second.width > 0 ? &it->second : nullptr;

    SkiaDecodedImage& img = image_cache_[url];
#ifdef SR_SKIA_HAS_STB_IMAGE
    std::vector<std::uint8_t> bytes;
    if (image_provider_) bytes = image_provider_(url);
    if (!bytes.empty()) {
        int w = 0, h = 0, n = 0;
        if (stbi_uc* dec = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()),
                                                 &w, &h, &n, 4)) {
            img.width = w;
            img.height = h;
            img.rgba.assign(dec, dec + static_cast<std::size_t>(w) * h * 4);
            stbi_image_free(dec);
        }
    }
#else
    (void)image_provider_;
#endif
    return img.width > 0 ? &img : nullptr;
}

std::unique_ptr<SkiaRenderTarget> create_skia_target(int width_px, int height_px) {
    return std::make_unique<SkiaRenderTarget>(width_px, height_px);
}

} // namespace render
