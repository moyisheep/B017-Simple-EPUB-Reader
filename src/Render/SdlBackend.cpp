// ============================================================
// SdlBackend.cpp —— IRenderTarget 的 SDL/软件光栅实现（替代 Skia）
// 渲染到 CPU RGBA8 straight 缓冲；FreeType 文本栅格 + 自实现矢量光栅。
// 与现有 baseFrame/displayFrame/条带缓存 CPU 架构一致，落屏走 SDL_Surface。
// ============================================================
#include "SdlBackend.h"
#include "SdlFont.h"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstring>
#include <fstream>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_BITMAP_H

// stb_image_write 实现归属本 TU（Skia 移除后）。
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#include <stb_image.h>   // 解码实现在 Engine/stb_image_impl.cpp（core 链接）

#include "../Platform/Platform.h"

namespace render {

// ---- SR_PAINT_STATS 绘制段计时（文本/图片）----
namespace {
DrawProfile g_sdl_prof;
inline double prof_ms(std::chrono::steady_clock::time_point a) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
}
} // namespace
DrawProfile take_draw_profile()
{
    DrawProfile p = g_sdl_prof;
    g_sdl_prof = DrawProfile{};
    return p;
}

namespace {
inline std::uint8_t clamp8(int v) { return static_cast<std::uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v)); }
// 快速 /255（0..65535 精确），替代逐像素整数除法。
inline int div255(int x) { return (x + 128 + ((x + 128) >> 8)) >> 8; }

struct RGBA { std::uint8_t r, g, b, a; };
inline RGBA to_rgba(const litehtml::web_color& c)
{
    return RGBA{ static_cast<std::uint8_t>(c.red), static_cast<std::uint8_t>(c.green),
                 static_cast<std::uint8_t>(c.blue), static_cast<std::uint8_t>(c.alpha) };
}

// 在 color_points（offset 0..1）间线性插值取色。
inline litehtml::web_color sample_gradient(const std::vector<litehtml::background_layer::color_point>& pts,
                                           float t)
{
    if (pts.empty()) return litehtml::web_color(0, 0, 0, 0);
    if (t <= pts.front().offset) return pts.front().color;
    if (t >= pts.back().offset) return pts.back().color;
    for (size_t s = 0; s + 1 < pts.size(); ++s) {
        const auto& a = pts[s]; const auto& b = pts[s + 1];
        if (t >= a.offset && t <= b.offset && b.offset > a.offset) {
            float f = (t - a.offset) / (b.offset - a.offset);
            return litehtml::web_color(
                static_cast<litehtml::byte>(a.color.red + (b.color.red - a.color.red) * f),
                static_cast<litehtml::byte>(a.color.green + (b.color.green - a.color.green) * f),
                static_cast<litehtml::byte>(a.color.blue + (b.color.blue - a.color.blue) * f),
                static_cast<litehtml::byte>(a.color.alpha + (b.color.alpha - a.color.alpha) * f));
        }
    }
    return pts.back().color;
}

// 裁剪栈条目：矩形 + 圆角半径（设备像素）。
struct ClipEntry {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    float rtl = 0, rtr = 0, rbr = 0, rbl = 0;   // 四角半径
    bool has_radius = false;
};
} // namespace

struct SdlRenderTarget::Impl {
    std::vector<std::uint8_t> buf;      // RGBA8 straight，width_*height_*4
    std::vector<ClipEntry> clips;
    std::vector<float> opacity_stack;
    // opacity/mask 隔离层：进入时快照底层，pop 时按 alpha 合成回。
    struct Layer {
        std::vector<std::uint8_t> backdrop;
        float opacity = 1.0f;
        bool is_mask = false;
        std::vector<MaskLayerPaint> masks;
    };
    std::vector<Layer> layers;
    ClipEntry full_clip() const { return ClipEntry{0, 0, 0, 0, 0, 0, 0, 0, false}; }
};

SdlRenderTarget::SdlRenderTarget(int width_px, int height_px)
    : m_impl(std::make_unique<Impl>())
{
    begin(width_px, height_px);
}
SdlRenderTarget::~SdlRenderTarget() = default;

bool SdlRenderTarget::begin(int width_px, int height_px)
{
    width_ = std::max(1, width_px);
    height_ = std::max(1, height_px);
    m_impl->buf.assign(static_cast<size_t>(width_) * height_ * 4, 0);
    m_impl->clips.clear();
    ClipEntry full{0, 0, width_, height_, 0, 0, 0, 0, false};
    m_impl->clips.push_back(full);
    m_impl->opacity_stack.clear();
    m_impl->layers.clear();
    pixels_dirty_ = true;
    return true;
}

void SdlRenderTarget::end()
{
    pixels_dirty_ = true;
    if (std::getenv("SR_BACKEND_TRACE")) {
        static int frames = 0;
        if ((frames++ % 100) == 0) {
            size_t dark = 0, nonwhite = 0;
            const size_t n = static_cast<size_t>(width_) * height_;
            for (size_t i = 0; i < n; ++i) {
                const std::uint8_t* p = m_impl->buf.data() + i * 4;
                if (p[0] < 120 && p[1] < 120 && p[2] < 120) ++dark;
                if (p[0] < 250 || p[1] < 250 || p[2] < 250) ++nonwhite;
            }
            std::fprintf(stderr, "[sdlbuf] frame#%d %dx%d dark=%zu nonwhite=%zu\n",
                         frames, width_, height_, dark, nonwhite);
            std::fflush(stderr);
        }
    }
}
void SdlRenderTarget::present() {}

void SdlRenderTarget::set_transform_scale(float sx, float sy, float ox, float oy)
{
    sx_ = sx; sy_ = sy; ox_ = ox; oy_ = oy;
}
void SdlRenderTarget::set_raster_scale(float sx, float sy)
{
    rsx_ = sx > 0 ? sx : 1.0f;
    rsy_ = sy > 0 ? sy : 1.0f;
}
void SdlRenderTarget::reset_transform() { sx_ = sy_ = 1.0f; ox_ = oy_ = 0.0f; }
void SdlRenderTarget::set_dpi(float dx, float dy) { dpi_x_ = dx; dpi_y_ = dy; }
void SdlRenderTarget::get_desktop_dpi(float& dx, float& dy) { dx = dpi_x_; dy = dpi_y_; }
void SdlRenderTarget::resize(int w, int h) { begin(w, h); }

// ---- 像素写入辅助（含裁剪/opacity）----
namespace {
// 当前有效裁剪 = 栈顶（简化：取交集矩形）。圆角裁剪在形状绘制处单独处理。
ClipEntry intersect_clip(const std::vector<ClipEntry>& clips)
{
    if (clips.empty()) return ClipEntry{0, 0, 0, 0, 0, 0, 0, 0, false};
    ClipEntry c = clips.back();
    for (const auto& e : clips) {
        c.x0 = std::max(c.x0, e.x0); c.y0 = std::max(c.y0, e.y0);
        c.x1 = std::min(c.x1, e.x1); c.y1 = std::min(c.y1, e.y1);
    }
    return c;
}
// 是否有任一裁剪带圆角（无圆角时像素循环走纯矩形快路径）。
bool clips_have_radius(const std::vector<ClipEntry>& clips)
{
    for (const auto& c : clips) if (c.has_radius) return true;
    return false;
}
// 圆角裁剪命中：矩形界内 + 四角按半径圆弧剔除。仅 has_radius 时调用。
bool clip_pixel(const std::vector<ClipEntry>& clips, int x, int y)
{
    for (const auto& c : clips) {
        if (x < c.x0 || x >= c.x1 || y < c.y0 || y >= c.y1) return false;
        if (!c.has_radius) continue;
        float r = 0.0f;
        if (x < c.x0 + c.rtl && y < c.y0 + c.rtl) r = c.rtl;
        else if (x >= c.x1 - c.rtr && y < c.y0 + c.rtr) r = c.rtr;
        else if (x >= c.x1 - c.rbr && y >= c.y1 - c.rbr) r = c.rbr;
        else if (x < c.x0 + c.rbl && y >= c.y1 - c.rbl) r = c.rbl;
        if (r > 0.0f) {
            const float cx = (x < c.x0 + r) ? c.x0 + r : c.x1 - r;
            const float cy = (y < c.y0 + r) ? c.y0 + r : c.y1 - r;
            const float dx = x - cx, dy = y - cy;
            if (dx * dx + dy * dy > r * r) return false;
        }
    }
    return true;
}
} // namespace

void SdlRenderTarget::clear_background(const litehtml::web_color& color)
{
    RGBA c = to_rgba(color);
    if (width_ <= 0 || height_ <= 0) return;
    const size_t rowBytes = static_cast<size_t>(width_) * 4;
    std::uint8_t* row = m_impl->buf.data();
    if (rowBytes > 0) {
        if (c.r == c.g && c.g == c.b) {
            std::memset(row, c.r, rowBytes);
        } else {
            for (int x = 0; x < width_; ++x) {
                std::uint8_t* p = row + static_cast<size_t>(x) * 4;
                p[0] = c.r; p[1] = c.g; p[2] = c.b; p[3] = 255;
            }
        }
        for (int y = 1; y < height_; ++y) {
            std::memcpy(m_impl->buf.data() + static_cast<size_t>(y) * rowBytes, row, rowBytes);
        }
    }
    pixels_dirty_ = true;
}
void SdlRenderTarget::clear_now(const litehtml::web_color& color) { clear_background(color); }

void SdlRenderTarget::fill_rect(float x, float y, float w, float h, const litehtml::web_color& color)
{
    const float kx = sx_ * rsx_, ky = sy_ * rsy_;
    int dx0 = static_cast<int>(std::lround((x - ox_) * kx));
    int dy0 = static_cast<int>(std::lround((y - oy_) * ky));
    int dx1 = static_cast<int>(std::lround((x + w - ox_) * kx));
    int dy1 = static_cast<int>(std::lround((y + h - oy_) * ky));
    ClipEntry clip = intersect_clip(m_impl->clips);
    dx0 = std::max(dx0, clip.x0); dy0 = std::max(dy0, clip.y0);
    dx1 = std::min(dx1, clip.x1); dy1 = std::min(dy1, clip.y1);
    dx0 = std::max(0, dx0); dy0 = std::max(0, dy0);
    dx1 = std::min(width_, dx1); dy1 = std::min(height_, dy1);
    RGBA c = to_rgba(color);
    const float op = m_impl->opacity_stack.empty() ? 1.0f : m_impl->opacity_stack.back();
    const int a = static_cast<int>(c.a * op);
    const bool rounded = clips_have_radius(m_impl->clips);
    if (dx0 >= dx1 || dy0 >= dy1) { pixels_dirty_ = true; return; }
    if (!rounded && a >= 255) {
        // 不透明纯色快路径：填首行 + memcpy 其余行，避免逐像素四字节写入。
        std::uint8_t* first = m_impl->buf.data() +
            (static_cast<size_t>(dy0) * width_ + dx0) * 4;
        for (int xx = dx0; xx < dx1; ++xx) {
            std::uint8_t* p = first + static_cast<size_t>(xx - dx0) * 4;
            p[0] = c.r; p[1] = c.g; p[2] = c.b; p[3] = 255;
        }
        const size_t rowBytes = static_cast<size_t>(dx1 - dx0) * 4;
        for (int yy = dy0 + 1; yy < dy1; ++yy) {
            std::memcpy(m_impl->buf.data() + (static_cast<size_t>(yy) * width_ + dx0) * 4,
                        first, rowBytes);
        }
        pixels_dirty_ = true;
        return;
    }
    for (int yy = dy0; yy < dy1; ++yy) {
        std::uint8_t* row = m_impl->buf.data() + (static_cast<size_t>(yy) * width_) * 4;
        for (int xx = dx0; xx < dx1; ++xx) {
            if (rounded && !clip_pixel(m_impl->clips, xx, yy)) continue;
            std::uint8_t* p = row + xx * 4;
            if (a >= 255) { p[0]=c.r; p[1]=c.g; p[2]=c.b; p[3]=255; }
            else {
                const int inv = 255 - a;
                p[0] = clamp8(div255(c.r * a + p[0] * inv));
                p[1] = clamp8(div255(c.g * a + p[1] * inv));
                p[2] = clamp8(div255(c.b * a + p[2] * inv));
                p[3] = clamp8(a + div255(p[3] * inv));
            }
        }
    }
    pixels_dirty_ = true;
}

// ---- 文本：FreeType 栅格化 + 逐码点回退 + 装饰线 ----
void SdlRenderTarget::draw_text(litehtml::uint_ptr hFont, const char* text,
                                const litehtml::web_color& color,
                                const litehtml::position& pos)
{
    const auto* rec = sdl_detail::lookup_font(hFont);
    if (!rec || !text || !*text) return;
    const auto profT0 = std::chrono::steady_clock::now();
    if (std::getenv("SR_BACKEND_TRACE")) {
        static int calls = 0;
        if ((calls++ % 200) == 0) {
            std::fprintf(stderr, "[sdltext] call#%d text='%.20s' pos=(%.1f,%.1f) base=%p size=%.1f kx=%.2f\n",
                         calls, text, (float)pos.x, (float)pos.y, (void*)rec->base, rec->size, sx_*rsx_);
            std::fflush(stderr);
        }
    }
    const float kx = sx_ * rsx_, ky = sy_ * rsy_;
    const float px = rec->size * ky;                 // 物理像素字号
    RGBA c = to_rgba(color);
    const float op = m_impl->opacity_stack.empty() ? 1.0f : m_impl->opacity_stack.back();
    ClipEntry clip = intersect_clip(m_impl->clips);

    const std::size_t n = std::strlen(text);
    auto segs = sdl_detail::plan_segments(*rec, text, n);
    // 基线：pos.y 是文本盒顶，ascent 下移为基线（设备像素）。
    float baseline = (pos.y - oy_) * ky + rec->ascent * ky;
    float penx = (pos.x - ox_) * kx;

    // 字形位图缓存命中 + 快速 /255 混合；op==1 走纯色快路径。
    const bool opaque_pass = (op >= 0.999f);
    const bool rounded = clips_have_radius(m_impl->clips);
    auto blit_glyph = [&](FT_Face face, FT_UInt glyph) {
        const sdl_detail::CachedGlyph* cg = sdl_detail::get_glyph(face, glyph, px);
        if (!cg) return;
        if (!cg->valid) { penx += cg->advance_x; return; }
        const int gx = static_cast<int>(std::lround(penx)) + cg->bitmap_left;
        const int gy = static_cast<int>(std::lround(baseline)) - cg->bitmap_top;
        const int cr = c.r, cg_ = c.g, cb = c.b;
        for (int r = 0; r < cg->rows; ++r) {
            const int yy = gy + r;
            if (yy < clip.y0 || yy >= clip.y1 || yy < 0 || yy >= height_) continue;
            const std::uint8_t* src = cg->bitmap.data() + static_cast<size_t>(r) * cg->pitch;
            std::uint8_t* dst = m_impl->buf.data() + (static_cast<size_t>(yy) * width_) * 4;
            const int xlo = std::max(clip.x0, 0) - gx;
            const int xhi = std::min(clip.x1, width_) - gx;
            const int c0 = std::max(0, xlo), c1 = std::min(cg->width, xhi);
            for (int col = c0; col < c1; ++col) {
                if (rounded && !clip_pixel(m_impl->clips, gx + col, yy)) continue;
                const int a = opaque_pass ? src[col] : static_cast<int>(src[col] * op);
                if (a <= 0) continue;
                std::uint8_t* p = dst + (gx + col) * 4;
                if (a >= 255) { p[0]=cr; p[1]=cg_; p[2]=cb; p[3]=255; continue; }
                const int inv = 255 - a;
                p[0] = static_cast<std::uint8_t>(div255(cr * a + p[0] * inv));
                p[1] = static_cast<std::uint8_t>(div255(cg_ * a + p[1] * inv));
                p[2] = static_cast<std::uint8_t>(div255(cb * a + p[2] * inv));
                p[3] = static_cast<std::uint8_t>(div255(a * 255 + p[3] * inv));
            }
        }
        penx += cg->advance_x;
    };

    if (segs.empty()) {
        if (rec->base) {
            sdl_detail::set_face_size(rec->base, px);
            for (std::size_t i = 0; i < n; ) {
                unsigned char ch = static_cast<unsigned char>(text[i]);
                std::size_t adv = (ch < 0x80) ? 1 : ((ch & 0xE0) == 0xC0 ? 2 : ((ch & 0xF0) == 0xE0 ? 3 : 4));
                FT_UInt gi = FT_Get_Char_Index(rec->base, static_cast<FT_ULong>(ch));
                blit_glyph(rec->base, gi);
                i += adv;
            }
        }
    } else {
        for (auto& seg : segs) {
            FT_Face face = seg.face ? seg.face : rec->base;
            if (!face) continue;
            sdl_detail::set_face_size(face, px);
            for (std::size_t i = seg.begin; i < seg.end; ) {
                unsigned char ch = static_cast<unsigned char>(text[i]);
                std::size_t adv = (ch < 0x80) ? 1 : ((ch & 0xE0) == 0xC0 ? 2 : ((ch & 0xF0) == 0xE0 ? 3 : 4));
                // 多字节码点需完整解码
                std::uint32_t cp = ch;
                if (adv == 2 && i + 1 < seg.end) cp = ((ch & 0x1Fu) << 6) | (text[i+1] & 0x3Fu);
                else if (adv == 3 && i + 2 < seg.end) cp = ((ch & 0x0Fu) << 12) | ((text[i+1] & 0x3Fu) << 6) | (text[i+2] & 0x3Fu);
                else if (adv == 4 && i + 3 < seg.end) cp = ((ch & 0x07u) << 18) | ((text[i+1] & 0x3Fu) << 12) | ((text[i+2] & 0x3Fu) << 6) | (text[i+3] & 0x3Fu);
                FT_UInt gi = FT_Get_Char_Index(face, cp);
                blit_glyph(face, gi);
                i += adv;
            }
        }
    }
    // text-decoration 下划线/删除线/上划线（几何对齐 Skia：基线+度量定位，宽=文本盒宽）。
    if (rec->decoration_line != 0) {
        const float sz = rec->size;
        const float thick = rec->decoration_thickness > 0.0f
            ? rec->decoration_thickness : std::max(1.0f, sz * 0.06f);
        const litehtml::web_color deco = rec->decoration_color.is_current_color
            ? color : rec->decoration_color;
        const float x0 = static_cast<float>(pos.x);
        const float wdt = static_cast<float>(pos.width);
        const float base_doc = static_cast<float>(pos.y) + rec->ascent;
        const float descent = std::max(1.0f, sz - rec->ascent);
        const bool dbl = rec->decoration_style == litehtml::text_decoration_style_double;
        auto draw_line = [&](float y) {
            fill_rect(x0, y, wdt, thick, deco);
            if (dbl) fill_rect(x0, y + thick * 2.0f, wdt, thick, deco);
        };
        if (rec->decoration_line & litehtml::text_decoration_line_underline)
            draw_line(base_doc + std::max(1.0f, descent * 0.25f));
        if (rec->decoration_line & litehtml::text_decoration_line_line_through)
            draw_line(base_doc - rec->ascent * 0.4f);
        if (rec->decoration_line & litehtml::text_decoration_line_overline)
            draw_line(static_cast<float>(pos.y));
    }
    g_sdl_prof.text_ms += prof_ms(profT0);
    ++g_sdl_prof.text_calls;
    pixels_dirty_ = true;
}

// ---- 图片 ----
void SdlRenderTarget::draw_image_rgba(float x, float y, float w, float h,
                                      const std::uint8_t* rgba, std::size_t stride, int src_h)
{
    if (!rgba || w <= 0 || h <= 0) return;
    const auto profT0 = std::chrono::steady_clock::now();
    const int src_w = static_cast<int>(stride / 4);
    const float kx = sx_ * rsx_, ky = sy_ * rsy_;
    int dx0 = static_cast<int>(std::lround((x - ox_) * kx));
    int dy0 = static_cast<int>(std::lround((y - oy_) * ky));
    int dw = static_cast<int>(std::lround(w * kx));
    int dh = static_cast<int>(std::lround(h * ky));
    ClipEntry clip = intersect_clip(m_impl->clips);
    const float op = m_impl->opacity_stack.empty() ? 1.0f : m_impl->opacity_stack.back();
    const bool rounded = clips_have_radius(m_impl->clips);
    for (int j = 0; j < dh; ++j) {
        int yy = dy0 + j;
        if (yy < clip.y0 || yy >= clip.y1 || yy < 0 || yy >= height_) continue;
        int syi = std::min(src_h - 1, static_cast<int>(static_cast<long long>(j) * src_h / dh));
        const std::uint8_t* srow = rgba + static_cast<size_t>(syi) * stride;
        std::uint8_t* drow = m_impl->buf.data() + (static_cast<size_t>(yy) * width_) * 4;
        for (int i = 0; i < dw; ++i) {
            int xx = dx0 + i;
            if (xx < clip.x0 || xx >= clip.x1 || xx < 0 || xx >= width_) continue;
            if (rounded && !clip_pixel(m_impl->clips, xx, yy)) continue;
            int sxi = std::min(src_w - 1, static_cast<int>(static_cast<long long>(i) * src_w / dw));
            const std::uint8_t* s = srow + sxi * 4;
            int a = static_cast<int>(s[3] * op);
            std::uint8_t* p = drow + xx * 4;
            if (a >= 255) { p[0]=s[0]; p[1]=s[1]; p[2]=s[2]; p[3]=255; }
            else if (a > 0) {
                const int inv = 255 - a;
                p[0] = clamp8((s[0]*a + p[0]*inv)/255);
                p[1] = clamp8((s[1]*a + p[1]*inv)/255);
                p[2] = clamp8((s[2]*a + p[2]*inv)/255);
                p[3] = clamp8(a + p[3]*inv/255);
            }
        }
    }
    g_sdl_prof.image_ms += prof_ms(profT0);
    g_sdl_prof.image_blit_ms += prof_ms(profT0);
    ++g_sdl_prof.image_calls;
    pixels_dirty_ = true;
}

void SdlRenderTarget::draw_image(const litehtml::background_layer& layer, const std::string& key,
                                 const std::uint8_t* rgba, std::size_t stride,
                                 int img_w_px, int img_h_px)
{
    if (!rgba || img_w_px <= 0 || img_h_px <= 0) return;
    (void)key;
    // litehtml 语义：origin_box 是背景图（单块）实际绘制矩形，border_box 是裁切边界；
    // <img> 的 origin_box=内容盒、border_box 含 padding/border。旧实现一律拉伸到
    // border_box，导致 <img> 偏移且 CSS background-repeat 平铺退化成整幅拉伸。
    const litehtml::position& clip_box = layer.border_box;
    litehtml::position tile = layer.origin_box;
    if (tile.width <= 0 || tile.height <= 0) tile = clip_box;
    if (tile.width <= 0 || tile.height <= 0) return;

    push_clip(clip_box, layer.border_radius);
    const bool rx = layer.repeat == litehtml::background_repeat_repeat ||
                    layer.repeat == litehtml::background_repeat_repeat_x;
    const bool ry = layer.repeat == litehtml::background_repeat_repeat ||
                    layer.repeat == litehtml::background_repeat_repeat_y;

    // 平铺起点向左上回退到能覆盖 border_box，避免 origin_box 偏移时左上留白。
    float x0 = tile.x;
    float y0 = tile.y;
    if (rx && x0 > clip_box.x) {
        const float span = std::max(1.0f, tile.width);
        x0 -= std::ceil((x0 - clip_box.x) / span) * span;
    }
    if (ry && y0 > clip_box.y) {
        const float span = std::max(1.0f, tile.height);
        y0 -= std::ceil((y0 - clip_box.y) / span) * span;
    }
    const float xEnd = rx ? clip_box.x + clip_box.width : tile.x + tile.width;
    const float yEnd = ry ? clip_box.y + clip_box.height : tile.y + tile.height;
    const float stepX = rx ? tile.width : std::max(1.0f, xEnd - x0);
    const float stepY = ry ? tile.height : std::max(1.0f, yEnd - y0);
    // 防御性上限：极小图块×超大元素时避免一次帧卡死（限制单轴 tile 数）。
    int nx = 1, ny = 1;
    if (rx) nx = std::clamp(static_cast<int>(std::ceil(clip_box.width / stepX)) + 2, 1, 4096);
    if (ry) ny = std::clamp(static_cast<int>(std::ceil(clip_box.height / stepY)) + 2, 1, 4096);
    for (int iy = 0; iy < ny; ++iy) {
        const float y = ry ? y0 + static_cast<float>(iy) * stepY : y0;
        for (int ix = 0; ix < nx; ++ix) {
            const float x = rx ? x0 + static_cast<float>(ix) * stepX : x0;
            if (x >= clip_box.x + clip_box.width || y >= clip_box.y + clip_box.height) continue;
            draw_image_rgba(x, y,
                            rx ? tile.width : std::min(tile.width, xEnd - x),
                            ry ? tile.height : std::min(tile.height, yEnd - y),
                            rgba, stride, img_h_px);
        }
    }
    pop_clip();
}

void SdlRenderTarget::draw_solid_fill(const litehtml::background_layer& layer,
                                      const litehtml::web_color& color)
{
    const auto& box = layer.border_box;
    // 圆角实心填充：以 border_radius 裁剪后填充（角弧外不绘制）。
    push_clip(box, layer.border_radius);
    fill_rect(static_cast<float>(box.x), static_cast<float>(box.y),
              static_cast<float>(box.width), static_cast<float>(box.height), color);
    pop_clip();
}

void SdlRenderTarget::draw_borders(const litehtml::borders& bdrs,
                                   const litehtml::position& draw_pos, bool root)
{
    // 简化：四边按各自宽度/颜色画矩形（圆角边框后续完善）。
    const float x = static_cast<float>(draw_pos.x), y = static_cast<float>(draw_pos.y);
    const float w = static_cast<float>(draw_pos.width), h = static_cast<float>(draw_pos.height);
    const float lw = static_cast<float>(bdrs.left.width), rw = static_cast<float>(bdrs.right.width);
    const float tw = static_cast<float>(bdrs.top.width), bw = static_cast<float>(bdrs.bottom.width);
    if (lw > 0) fill_rect(x, y, lw, h, bdrs.left.color);
    if (rw > 0) fill_rect(x + w - rw, y, rw, h, bdrs.right.color);
    if (tw > 0) fill_rect(x, y, w, tw, bdrs.top.color);
    if (bw > 0) fill_rect(x, y + h - bw, w, bw, bdrs.bottom.color);
}

void SdlRenderTarget::draw_list_marker(const litehtml::list_marker& marker)
{
    const float mw = static_cast<float>(marker.pos.width), mh = static_cast<float>(marker.pos.height);
    const float cx = static_cast<float>(marker.pos.x) + mw / 2.0f;
    const float cy = static_cast<float>(marker.pos.y) + mh / 2.0f;
    // square：实心方块（略内缩）；disc/circle：圆（实心 / 空心环）。
    if (marker.marker_type == litehtml::list_style_type_square) {
        fill_rect(static_cast<float>(marker.pos.x) + 1, static_cast<float>(marker.pos.y) + 1,
                  mw - 2, mh - 2, marker.color);
        pixels_dirty_ = true;
        return;
    }
    const bool hollow = (marker.marker_type == litehtml::list_style_type_circle);
    const float r = std::max(1.5f, std::min(mw, mh) / 2.0f);
    const float band = std::max(1.0f, r * 0.22f);
    const float inner = std::max(0.0f, r - band);
    const float kx = sx_ * rsx_, ky = sy_ * rsy_;
    int dx0 = static_cast<int>((cx - r - ox_) * kx), dx1 = static_cast<int>((cx + r - ox_) * kx);
    int dy0 = static_cast<int>((cy - r - oy_) * ky), dy1 = static_cast<int>((cy + r - oy_) * ky);
    dx1 += 1; dy1 += 1;   // 含边界像素（圆环恰触外缘）
    ClipEntry clip = intersect_clip(m_impl->clips);
    RGBA c = to_rgba(marker.color);
    for (int yy = std::max(dy0, clip.y0); yy < std::min(dy1, clip.y1); ++yy) {
        if (yy < 0 || yy >= height_) continue;
        for (int xx = std::max(dx0, clip.x0); xx < std::min(dx1, clip.x1); ++xx) {
            if (xx < 0 || xx >= width_) continue;
            float ddx = (xx / kx + ox_) - cx, ddy = (yy / ky + oy_) - cy;
            const float d2 = ddx * ddx + ddy * ddy;
            if (d2 > r * r) continue;
            if (hollow && d2 < inner * inner) continue;
            std::uint8_t* p = m_impl->buf.data() + (static_cast<size_t>(yy) * width_ + xx) * 4;
            p[0]=c.r; p[1]=c.g; p[2]=c.b; p[3]=255;
        }
    }
    pixels_dirty_ = true;
}

// ---- 渐变（线性/径向/锥形）----
void SdlRenderTarget::draw_linear_gradient(const litehtml::background_layer::linear_gradient& g,
                                           const litehtml::background_layer& layer)
{
    const auto& box = layer.border_box;
    const float kx = sx_ * rsx_, ky = sy_ * rsy_;
    int dx0 = static_cast<int>((box.x - ox_) * kx), dy0 = static_cast<int>((box.y - oy_) * ky);
    int dx1 = static_cast<int>((box.x + box.width - ox_) * kx), dy1 = static_cast<int>((box.y + box.height - oy_) * ky);
    ClipEntry clip = intersect_clip(m_impl->clips);
    dx0 = std::max({dx0, clip.x0, 0}); dy0 = std::max({dy0, clip.y0, 0});
    dx1 = std::min({dx1, clip.x1, width_}); dy1 = std::min({dy1, clip.y1, height_});
    const float x0 = g.start.x, y0 = g.start.y;
    const float x1 = g.end.x, y1 = g.end.y;
    const float vx = x1 - x0, vy = y1 - y0;
    const float len2 = vx*vx + vy*vy;
    for (int yy = dy0; yy < dy1; ++yy) {
        const float docy = yy / ky + oy_;
        std::uint8_t* row = m_impl->buf.data() + (static_cast<size_t>(yy) * width_) * 4;
        for (int xx = dx0; xx < dx1; ++xx) {
            const float docx = xx / kx + ox_;
            float t = len2 > 0 ? ((docx - x0)*vx + (docy - y0)*vy) / len2 : 0.0f;
            t = std::clamp(t, 0.0f, 1.0f);
            RGBA c = to_rgba(sample_gradient(g.color_points, t));
            std::uint8_t* p = row + xx*4;
            const int a = c.a, inv = 255 - a;
            p[0]=clamp8((c.r*a + p[0]*inv)/255); p[1]=clamp8((c.g*a + p[1]*inv)/255);
            p[2]=clamp8((c.b*a + p[2]*inv)/255); p[3]=clamp8(a + p[3]*inv/255);
        }
    }
    pixels_dirty_ = true;
}

void SdlRenderTarget::draw_radial_gradient(const litehtml::background_layer::radial_gradient& g,
                                           const litehtml::background_layer& layer)
{
    const auto& box = layer.border_box;
    const float cx = g.position.x, cy = g.position.y;
    const float rad = std::max(1.0f, std::max(g.radius.x, g.radius.y));
    const float kx = sx_ * rsx_, ky = sy_ * rsy_;
    int dx0 = static_cast<int>((box.x - ox_) * kx), dy0 = static_cast<int>((box.y - oy_) * ky);
    int dx1 = static_cast<int>((box.x + box.width - ox_) * kx), dy1 = static_cast<int>((box.y + box.height - oy_) * ky);
    ClipEntry clip = intersect_clip(m_impl->clips);
    dx0 = std::max({dx0, clip.x0, 0}); dy0 = std::max({dy0, clip.y0, 0});
    dx1 = std::min({dx1, clip.x1, width_}); dy1 = std::min({dy1, clip.y1, height_});
    for (int yy = dy0; yy < dy1; ++yy) {
        const float docy = yy / ky + oy_;
        std::uint8_t* row = m_impl->buf.data() + (static_cast<size_t>(yy) * width_) * 4;
        for (int xx = dx0; xx < dx1; ++xx) {
            const float docx = xx / kx + ox_;
            float t = std::clamp(std::sqrt((docx-cx)*(docx-cx) + (docy-cy)*(docy-cy)) / rad, 0.0f, 1.0f);
            RGBA c = to_rgba(sample_gradient(g.color_points, t));
            std::uint8_t* p = row + xx*4;
            const int a = c.a, inv = 255 - a;
            p[0]=clamp8((c.r*a + p[0]*inv)/255); p[1]=clamp8((c.g*a + p[1]*inv)/255);
            p[2]=clamp8((c.b*a + p[2]*inv)/255); p[3]=clamp8(a + p[3]*inv/255);
        }
    }
    pixels_dirty_ = true;
}

void SdlRenderTarget::draw_conic_gradient(const litehtml::background_layer::conic_gradient& g,
                                          const litehtml::background_layer& layer)
{
    const auto& box = layer.border_box;
    const float cx = g.position.x, cy = g.position.y;
    const float kx = sx_ * rsx_, ky = sy_ * rsy_;
    int dx0 = static_cast<int>((box.x - ox_) * kx), dy0 = static_cast<int>((box.y - oy_) * ky);
    int dx1 = static_cast<int>((box.x + box.width - ox_) * kx), dy1 = static_cast<int>((box.y + box.height - oy_) * ky);
    ClipEntry clip = intersect_clip(m_impl->clips);
    dx0 = std::max({dx0, clip.x0, 0}); dy0 = std::max({dy0, clip.y0, 0});
    dx1 = std::min({dx1, clip.x1, width_}); dy1 = std::min({dy1, clip.y1, height_});
    const float start = g.angle * 3.14159265f / 180.0f;   // 度→弧度
    for (int yy = dy0; yy < dy1; ++yy) {
        const float docy = yy / ky + oy_;
        std::uint8_t* row = m_impl->buf.data() + (static_cast<size_t>(yy) * width_) * 4;
        for (int xx = dx0; xx < dx1; ++xx) {
            const float docx = xx / kx + ox_;
            float ang = std::atan2(docy - cy, docx - cx) - start;
            float t = std::fmod(ang / (2.0f * 3.14159265f), 1.0f); if (t < 0) t += 1.0f;
            RGBA c = to_rgba(sample_gradient(g.color_points, t));
            std::uint8_t* p = row + xx*4;
            const int a = c.a, inv = 255 - a;
            p[0]=clamp8((c.r*a + p[0]*inv)/255); p[1]=clamp8((c.g*a + p[1]*inv)/255);
            p[2]=clamp8((c.b*a + p[2]*inv)/255); p[3]=clamp8(a + p[3]*inv/255);
        }
    }
    pixels_dirty_ = true;
}

// ---- 裁剪栈 ----
void SdlRenderTarget::push_clip(const litehtml::position& pos, const litehtml::border_radiuses& radius)
{
    const float kx = sx_ * rsx_, ky = sy_ * rsy_;
    ClipEntry e;
    e.x0 = static_cast<int>((pos.x - ox_) * kx);
    e.y0 = static_cast<int>((pos.y - oy_) * ky);
    e.x1 = static_cast<int>((pos.x + pos.width - ox_) * kx);
    e.y1 = static_cast<int>((pos.y + pos.height - oy_) * ky);
    e.rtl = static_cast<float>(radius.top_left_x) * kx;
    e.rtr = static_cast<float>(radius.top_right_x) * kx;
    e.rbr = static_cast<float>(radius.bottom_right_x) * kx;
    e.rbl = static_cast<float>(radius.bottom_left_x) * kx;
    e.has_radius = e.rtl > 0 || e.rtr > 0 || e.rbr > 0 || e.rbl > 0;
    m_impl->clips.push_back(e);
}
void SdlRenderTarget::pop_clip()
{
    if (m_impl->clips.size() > 1) m_impl->clips.pop_back();
}

// ---- opacity / mask 合成层 ----
void SdlRenderTarget::push_opacity(float opacity)
{
    // 隔离层内按全不透明绘制，pop 时一次性按 opacity 合成回 backdrop，
    // 避免「绘制时乘一次 + 合成再乘一次」的双重衰减。
    Impl::Layer layer;
    layer.backdrop = m_impl->buf;
    layer.opacity = opacity;
    m_impl->layers.push_back(std::move(layer));
}
void SdlRenderTarget::pop_opacity()
{
    if (m_impl->layers.empty()) return;
    Impl::Layer layer = std::move(m_impl->layers.back());
    m_impl->layers.pop_back();
    if (layer.is_mask) return;   // mask 由 pop_mask 处理
    // 把隔离层内容按 opacity 合成回 backdrop。
    const size_t n = m_impl->buf.size();
    const float op = layer.opacity;
    for (size_t i = 0; i < n; i += 4) {
        const int a = static_cast<int>(m_impl->buf[i+3] * op);
        const int inv = 255 - a;
        m_impl->buf[i+0] = clamp8((m_impl->buf[i+0]*a + layer.backdrop[i+0]*inv)/255);
        m_impl->buf[i+1] = clamp8((m_impl->buf[i+1]*a + layer.backdrop[i+1]*inv)/255);
        m_impl->buf[i+2] = clamp8((m_impl->buf[i+2]*a + layer.backdrop[i+2]*inv)/255);
        m_impl->buf[i+3] = clamp8(a + layer.backdrop[i+3]*inv/255);
    }
    pixels_dirty_ = true;
}
void SdlRenderTarget::push_mask(const std::vector<MaskLayerPaint>& layers)
{
    Impl::Layer layer;
    layer.backdrop = m_impl->buf;
    layer.is_mask = true;
    layer.masks = layers;
    m_impl->layers.push_back(std::move(layer));
}
void SdlRenderTarget::pop_mask()
{
    if (m_impl->layers.empty()) return;
    Impl::Layer layer = std::move(m_impl->layers.back());
    m_impl->layers.pop_back();
    // 按首层 url 图源 alpha 把隔离层内容合成回 backdrop（渐变 mask 后续完善）。
    const size_t n = static_cast<size_t>(width_) * height_;
    const bool has_img = !layer.masks.empty() && layer.masks[0].rgba &&
                         layer.masks[0].img_w > 0 && layer.masks[0].img_h > 0;
    for (size_t i = 0; i < n; ++i) {
        int ma = 255;
        if (has_img) {
            const auto& m = layer.masks[0];
            const int mx = static_cast<int>(i % width_), my = static_cast<int>(i / width_);
            const int sx = std::min(m.img_w - 1, mx), sy = std::min(m.img_h - 1, my);
            const std::size_t st = m.stride ? m.stride : static_cast<std::size_t>(m.img_w) * 4;
            ma = m.rgba[static_cast<size_t>(sy) * st + sx * 4 + 3];
        }
        const int a = m_impl->buf[i*4+3] * ma / 255;
        const int inv = 255 - a;
        m_impl->buf[i*4+0] = clamp8((m_impl->buf[i*4+0]*a + layer.backdrop[i*4+0]*inv)/255);
        m_impl->buf[i*4+1] = clamp8((m_impl->buf[i*4+1]*a + layer.backdrop[i*4+1]*inv)/255);
        m_impl->buf[i*4+2] = clamp8((m_impl->buf[i*4+2]*a + layer.backdrop[i*4+2]*inv)/255);
        m_impl->buf[i*4+3] = clamp8(a + layer.backdrop[i*4+3]*inv/255);
    }
    pixels_dirty_ = true;
}

void SdlRenderTarget::draw_box_shadow(const litehtml::position& box,
                                      const litehtml::border_radiuses& radius,
                                      const litehtml::shadow_paint& shadow)
{
    // 简化：以偏移+模糊近似（盒外阴影用半透明填充，后续完善高斯模糊）。
    const float ox = static_cast<float>(shadow.x), oy = static_cast<float>(shadow.y);
    litehtml::web_color c = shadow.color;
    c.alpha = static_cast<unsigned char>(c.alpha * 0.6f);
    fill_rect(static_cast<float>(box.x) + ox, static_cast<float>(box.y) + oy,
              static_cast<float>(box.width), static_cast<float>(box.height), c);
}

void SdlRenderTarget::clear_device_caches() { image_cache_.clear(); }

const std::vector<std::uint8_t>& SdlRenderTarget::rgba()
{
    // 直接返回内部帧缓冲，避免每帧一次全屏 RGBA 拷贝（旧实现 pixels_ = m_impl->buf）。
    // m_impl->buf 在下次 begin() 前保持稳定；调用方按帧内只读使用。
    if (pixels_dirty_) {
        pixels_dirty_ = false;
        ++pixel_sync_count_;
    }
    return m_impl->buf;
}

bool SdlRenderTarget::save_ppm(const std::string& path) const
{
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f << "P6\n" << width_ << " " << height_ << "\n255\n";
    for (size_t i = 0; i < static_cast<size_t>(width_) * height_; ++i) {
        f.put(static_cast<char>(m_impl->buf[i*4+0]));
        f.put(static_cast<char>(m_impl->buf[i*4+1]));
        f.put(static_cast<char>(m_impl->buf[i*4+2]));
    }
    return true;
}

bool SdlRenderTarget::save_png(const std::string& path) const
{
    return stbi_write_png(path.c_str(), width_, height_, 4, m_impl->buf.data(), width_ * 4) != 0;
}
bool SdlRenderTarget::snapshot_png(const std::string& utf8_path) { return save_png(utf8_path); }

const SdlDecodedImage* SdlRenderTarget::get_image(const std::string& url)
{
    auto it = image_cache_.find(url);
    if (it != image_cache_.end()) return &it->second;
    if (!image_provider_) return nullptr;
    auto bytes = image_provider_(url);
    if (bytes.empty()) return nullptr;
    int w = 0, h = 0, comp = 0;
    unsigned char* px = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()),
                                              &w, &h, &comp, 4);
    if (!px || w <= 0 || h <= 0) { if (px) stbi_image_free(px); return nullptr; }
    SdlDecodedImage img;
    img.width = w; img.height = h;
    img.rgba.assign(px, px + static_cast<size_t>(w) * h * 4);
    stbi_image_free(px);
    auto res = image_cache_.emplace(url, std::move(img));
    return &res.first->second;
}

std::unique_ptr<SdlRenderTarget> create_sdl_target(int width_px, int height_px)
{
    return std::make_unique<SdlRenderTarget>(width_px, height_px);
}

} // namespace render
