// ============================================================
// SdlBackend.cpp —— IRenderTarget 的 SDL/软件光栅实现（替代 Skia）
// 渲染到 CPU RGBA8 straight 缓冲；FreeType 文本栅格 + 自实现矢量光栅。
// 与现有 baseFrame/displayFrame/条带缓存 CPU 架构一致，落屏走 SDL_Surface。
// ============================================================
#include "SdlBackend.h"
#include "SdlFont.h"
#include "TextBreak.h"   // is_cjk_char：中西文间隙的边界判定

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstring>
#include <fstream>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_BITMAP_H

// stb_image_write 实现归属本 TU（Skia 移除后）。
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#include "../Book/ImageBudget.h"
#include <stb_image.h>   // 解码实现在 Engine/stb_image_impl.cpp（core 链接）

#include "../Platform/Platform.h"

namespace render {

// ---- SR_PAINT_STATS 绘制段计时（文本/图片）----
namespace {
DrawProfile g_sdl_prof;
inline bool backend_trace_on() { static const bool on = std::getenv("SR_BACKEND_TRACE") != nullptr; return on; }
inline double prof_ms(std::chrono::steady_clock::time_point a) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
}

// ---- SIMP-50：首帧 text 段分段计时（SR_TEXT_PROF=1）----
// 只读取证。关掉时每次绘制只多一次静态布尔判断；开着时把 draw_text 内部的
// plan / set_face_size / char_index / 字形取用 / 步进 / 混合分段累加，连同
// 前 10 个高频字符串与码点，写到 SR_TEXT_PROF_FILE（未给则在 settings 目录
// 无法访问时不落盘，只留 stderr）。
struct TextProfAccum {
    long long calls = 0;
    long long glyphs = 0;
    double plan_ms = 0.0;
    double setface_ms = 0.0;
    double charidx_ms = 0.0;
    double getglyph_ms = 0.0;
    double step_ms = 0.0;
    double blend_ms = 0.0;
    std::unordered_map<std::string, long long> strings;
    std::unordered_map<std::uint32_t, long long> cps;
};
TextProfAccum g_text_prof;

void text_prof_dump()
{
    if (!sdl_detail::text_path_prof_on()) return;
    const char* path = std::getenv("SR_TEXT_PROF_FILE");
    if (!path || !*path) return;
    const sdl_detail::TextPathStats tp = sdl_detail::take_text_path_stats();
    double prep = g_sdl_prof.text_ms - (g_text_prof.plan_ms + g_text_prof.setface_ms +
                                       g_text_prof.charidx_ms + g_text_prof.getglyph_ms +
                                       g_text_prof.step_ms + g_text_prof.blend_ms);
    if (prep < 0.0) prep = 0.0;
    FILE* fp = std::fopen(path, "ab");
    if (!fp) return;
    std::fprintf(fp,
                 "P calls=%lld glyphs=%lld text_ms=%.1f plan=%.1f setface=%.1f charidx=%.1f "
                 "getglyph=%.1f(miss=%lld hit=%lld) step=%.1f blend=%.1f prep=%.1f "
                 "cover=%.1f(n=%lld lock=%.1f fc=%lld) lease=%.1f(n=%lld) raster=%.1f(n=%lld)\n",
                 g_text_prof.calls, g_text_prof.glyphs, g_sdl_prof.text_ms,
                 g_text_prof.plan_ms, g_text_prof.setface_ms, g_text_prof.charidx_ms,
                 g_text_prof.getglyph_ms, tp.glyph_miss, tp.glyph_hit, g_text_prof.step_ms,
                 g_text_prof.blend_ms, prep,
                 tp.cover_ms, tp.cover_n, tp.cover_lock_ms, tp.cover_fc,
                 tp.lease_lock_ms, tp.lease_n, tp.raster_ms, tp.raster_n);
    auto top_write = [fp](const char* tag,
                          const std::vector<std::pair<long long, std::string>>& v) {
        std::fprintf(fp, "TOP%s", tag);
        for (std::size_t i = 0; i < v.size() && i < 10; ++i)
            std::fprintf(fp, " %s x%lld", v[i].second.c_str(), v[i].first);
        std::fputc(0x0A, fp);
    };
    {
        std::vector<std::pair<long long, std::string>> v;
        v.reserve(g_text_prof.cps.size());
        for (const auto& kv : g_text_prof.cps) {
            char b[16];
            std::snprintf(b, sizeof(b), "U+%04X", static_cast<unsigned>(kv.first));
            v.emplace_back(kv.second, b);
        }
        std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        top_write("CP", v);
    }
    {
        std::vector<std::pair<long long, std::string>> v;
        v.reserve(g_text_prof.strings.size());
        for (const auto& kv : g_text_prof.strings) v.emplace_back(kv.second, kv.first);
        std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        top_write("STR", v);
    }
    std::fclose(fp);
    g_text_prof = TextProfAccum{};
}
} // namespace
DrawProfile take_draw_profile()
{
    if (g_sdl_prof.text_calls > 0) text_prof_dump();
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
    // backdrop 只保存 push 时刻裁剪栈允许的包围盒（x0..x1, y0..y1 设备像素），
    // 组内绘制不可能超出该裁剪，所以局部快照与整帧快照语义等价，但省掉每层
    // 一次全帧拷贝 + pop 时一次全帧遍历（1080p 每层约 8MB 内存带宽）。
    struct Layer {
        std::vector<std::uint8_t> backdrop;
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;        // 快照矩形（push 时裁剪栈包围盒）
        int tx0 = 0, ty0 = 0, tx1 = 0, ty1 = 0;    // 组内实际绘制包围盒（空：tx0>=tx1）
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

bool SdlRenderTarget::begin(int width_px, int height_px) { return begin(width_px, height_px, true); }

bool SdlRenderTarget::begin(int width_px, int height_px, bool clear)
{
    width_ = std::max(1, width_px);
    height_ = std::max(1, height_px);
    const size_t need = static_cast<size_t>(width_) * height_ * 4;
    if (clear) {
        m_impl->buf.assign(need, 0);
    } else if (m_impl->buf.size() != need) {
        // 尺寸变化必须扩容；内容由调用方负责首屏覆盖（帧首随即 clear_background）。
        m_impl->buf.assign(need, 0);
    }
    // 尺寸未变且调用方声明自行覆盖时保留上一帧像素：省掉每帧一次全缓冲清零。
    // 跨 draw_text 的「上一个字形」只在同一帧内有效：帧首复位，避免上一帧行尾影响本帧行首。
    last_text_cp_      = 0;
    last_text_end_x_   = -1.0f;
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
    if (backend_trace_on()) {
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

void SdlRenderTarget::set_cjk_latin_spacing(float css_px)
{
    cjk_latin_px_ = css_px > 0.0f ? css_px : 0.0f;
    // 同一份值也进测量口径（advance_sum_css 读进程级单值）：盒宽与笔位必须同源，
    // 否则开启间隙后整行右移、行末超出行盒，命中/选区按盒算会与字错开。
    sdl_detail::set_cjk_latin_gap_px(cjk_latin_px_);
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
// 裁剪栈交集并 clamp 到帧内（可能为空：x0 >= x1）。
ClipEntry clamp_clip_to_frame(const std::vector<ClipEntry>& clips, int w, int h)
{
    ClipEntry c = intersect_clip(clips);
    c.x0 = std::max(c.x0, 0); c.y0 = std::max(c.y0, 0);
    c.x1 = std::min(c.x1, w); c.y1 = std::min(c.y1, h);
    return c;
}
// 是否有任一裁剪带圆角（无圆角时像素循环走纯矩形快路径）。
bool clips_have_radius(const std::vector<ClipEntry>& clips)
{
    for (const auto& c : clips) if (c.has_radius) return true;
    return false;
}
// 单条目圆角命中：矩形界内 + 四角按半径圆弧剔除。has_radius==false 时等价矩形。
bool rounded_hit(const ClipEntry& c, int x, int y)
{
    if (x < c.x0 || x >= c.x1 || y < c.y0 || y >= c.y1) return false;
    if (!c.has_radius) return true;
    float r = 0.0f;
    if (x < c.x0 + c.rtl && y < c.y0 + c.rtl) r = c.rtl;
    else if (x >= c.x1 - c.rtr && y < c.y0 + c.rtr) r = c.rtr;
    else if (x >= c.x1 - c.rbr && y >= c.y1 - c.rbr) r = c.rbr;
    else if (x < c.x0 + c.rbl && y >= c.y1 - c.rbl) r = c.rbl;
    if (r > 0.0f) {
        const float ccx = (x < c.x0 + r) ? c.x0 + r : c.x1 - r;
        const float ccy = (y < c.y0 + r) ? c.y0 + r : c.y1 - r;
        const float dx = x - ccx, dy = y - ccy;
        if (dx * dx + dy * dy > r * r) return false;
    }
    return true;
}
// 圆角裁剪命中（裁剪栈全条目）。
bool clip_pixel(const std::vector<ClipEntry>& clips, int x, int y)
{
    for (const auto& c : clips) if (!rounded_hit(c, x, y)) return false;
    return true;
}
// 由 layer 的 border_box + border_radius 构造设备像素裁剪条目（渐变/边框自裁用）。
ClipEntry layer_clip_entry(const litehtml::background_layer& layer, float kx, float ky,
                           float ox, float oy)
{
    ClipEntry e;
    const auto& box = layer.border_box;
    e.x0 = static_cast<int>((box.x - ox) * kx);
    e.y0 = static_cast<int>((box.y - oy) * ky);
    e.x1 = static_cast<int>((box.x + box.width - ox) * kx);
    e.y1 = static_cast<int>((box.y + box.height - oy) * ky);
    e.rtl = static_cast<float>(layer.border_radius.top_left_x) * kx;
    e.rtr = static_cast<float>(layer.border_radius.top_right_x) * kx;
    e.rbr = static_cast<float>(layer.border_radius.bottom_right_x) * kx;
    e.rbl = static_cast<float>(layer.border_radius.bottom_left_x) * kx;
    e.has_radius = e.rtl > 0 || e.rtr > 0 || e.rbr > 0 || e.rbl > 0;
    return e;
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
    // 文本色自带 alpha：CSS `color:transparent`（例如 DjVu 的透明文字层）必须完全不画，
    // 半透明色按 alpha 混合。原先只吃 opacity 栈、把颜色 alpha 丢掉，透明文字层会
    // 以实心黑压在扫描图上（页面文字「重影」）。
    if (c.a == 0) return;
    const float op = m_impl->opacity_stack.empty() ? 1.0f : m_impl->opacity_stack.back();
    const int a = static_cast<int>(c.a * op);
    const bool rounded = clips_have_radius(m_impl->clips);
    if (dx0 >= dx1 || dy0 >= dy1) { pixels_dirty_ = true; return; }
    layer_touch(dx0, dy0, dx1, dy1);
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

// 逐码点遍历（字面, 字形）：绘制与 advance 探针共用同一份解码/回退规则。
template <typename Fn>
static void for_each_glyph(const sdl_detail::SdlFontRec& rec, const char* text,
                           std::size_t n, Fn&& fn)
{
    const auto segs = sdl_detail::plan_segments(rec, text, n);
    for (const auto& seg : segs) {
        FT_Face face = seg.face ? seg.face : rec.base;
        if (!face) continue;
        for (std::size_t i = seg.begin; i < seg.end; ) {
            const unsigned char ch = static_cast<unsigned char>(text[i]);
            const std::size_t adv = (ch < 0x80) ? 1
                : ((ch & 0xE0) == 0xC0 ? 2 : ((ch & 0xF0) == 0xE0 ? 3 : 4));
            std::uint32_t cp = ch;
            if (adv == 2 && i + 1 < seg.end) cp = ((ch & 0x1Fu) << 6) | (text[i + 1] & 0x3Fu);
            else if (adv == 3 && i + 2 < seg.end)
                cp = ((ch & 0x0Fu) << 12) | ((text[i + 1] & 0x3Fu) << 6) | (text[i + 2] & 0x3Fu);
            else if (adv == 4 && i + 3 < seg.end)
                cp = ((ch & 0x07u) << 18) | ((text[i + 1] & 0x3Fu) << 12) |
                     ((text[i + 2] & 0x3Fu) << 6) | (text[i + 3] & 0x3Fu);
            fn(face, sdl_detail::char_index(face, cp), cp);
            i += adv;
        }
    }
}

float draw_advance_sum(litehtml::uint_ptr hFont, const char* text, float raster_scale)
{
    const std::shared_ptr<const sdl_detail::SdlFontRec> rec = sdl_detail::lookup_font(hFont);
    if (!rec || !text || !*text) return 0.0f;
    float sum = 0.0f;
    std::uint32_t prev_cp = 0;
    for_each_glyph(*rec, text, std::strlen(text),
                   [&](FT_Face face, FT_UInt glyph, std::uint32_t cp) {
                       sum += sdl_detail::glyph_step_css(face, glyph, rec->size,
                                                         rec->letter_spacing, prev_cp, cp,
                                                         0.0f) * raster_scale;
                       prev_cp = cp;
                   });
    return sum;
}

// ---- 文本：FreeType 栅格化 + 逐码点回退 + 装饰线 ----
void SdlRenderTarget::draw_text(litehtml::uint_ptr hFont, const char* text,
                                const litehtml::web_color& color,
                                const litehtml::position& pos)
{
    sdl_detail::note_draw_text_call();
    // 记录可能在别的线程被 delete_font 摘除：共享所有权保证本次绘制期间有效。
    const std::shared_ptr<const sdl_detail::SdlFontRec> rec =
        sdl_detail::lookup_font(hFont);
    if (!rec || !text || !*text) return;
    const auto profT0 = std::chrono::steady_clock::now();
    const bool tprof = sdl_detail::text_path_prof_on();
    sdl_detail::TextDrawScope tprof_scope;
    const auto tpMark = [tprof]() {
        return tprof ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    };
    const auto tpAdd = [tprof](double& acc, std::chrono::steady_clock::time_point t0) {
        if (tprof)
            acc += std::chrono::duration<double, std::milli>(
                       std::chrono::steady_clock::now() - t0)
                       .count();
    };
    if (tprof) {
        ++g_text_prof.calls;
        ++g_text_prof.strings[std::string(text)];
    }
    if (backend_trace_on()) {
        static int calls = 0;
        if ((calls++ % 200) == 0) {
            std::fprintf(stderr, "[sdltext] call#%d text='%.20s' pos=(%.1f,%.1f) base=%p size=%.1f kx=%.2f\n",
                         calls, text, (float)pos.x, (float)pos.y, (void*)rec->base, rec->size, sx_*rsx_);
            std::fflush(stderr);
        }
    }
    const float kx = sx_ * rsx_, ky = sy_ * rsy_;
    const float px = rec->size * ky;                 // 物理像素字号
    // 隔离层内绘制需记录实际触碰区域（pop 时只合成这一块）；按文本盒粗记。
    layer_touch(static_cast<int>(std::floor((pos.x - ox_) * kx)),
                static_cast<int>(std::floor((pos.y - oy_) * ky)),
                static_cast<int>(std::ceil((pos.x + pos.width - ox_) * kx)),
                static_cast<int>(std::ceil((pos.y + pos.height - oy_) * ky)));
    RGBA c = to_rgba(color);
    const float op = m_impl->opacity_stack.empty() ? 1.0f : m_impl->opacity_stack.back();
    ClipEntry clip = intersect_clip(m_impl->clips);
    // 负 text-indent（悬挂缩进）让首行文本盒左缘落在内容盒左侧，litehtml 的内容盒裁剪
    // 会把首字整块切掉（实测「悬」字整个丢失）。只放宽**左**边界到文本盒起点，右/上/下
    // 仍按容器裁剪：正文横向溢出不会画到别的控件上（画布本身还有边界）。
    {
        const int srTextLeft = static_cast<int>(std::floor((pos.x - ox_) * kx));
        if (srTextLeft < clip.x0) clip.x0 = std::max(0, srTextLeft);
    }

    const std::size_t n = std::strlen(text);
    auto tPlan0 = tpMark();
    auto segs = sdl_detail::plan_segments(*rec, text, n);
    tpAdd(g_text_prof.plan_ms, tPlan0);
    // 基线：pos.y 是文本盒顶，ascent 下移为基线（设备像素）。
    float baseline = (pos.y - oy_) * ky + rec->ascent * ky;
    float penx = (pos.x - ox_) * kx;

    // 字形位图缓存命中 + 快速 /255 混合；op==1 走纯色快路径。
    const bool opaque_pass = (op >= 0.999f);
    const bool rounded = clips_have_radius(m_impl->clips);
    // 中西文间隙跨 draw_text 生效：litehtml 按词元（el_text / el_space）逐段调用，汉字与
    // 拉丁/数字往往落在两个相邻调用里；每次调用都把 prevCp 归零，边界就永远判不出来
    // （实测「设置生效、下发正确、像素却完全不变」的直接原因）。
    // 只有「本段起点紧接上一段终点」时才继承上一个字形，换行/换元素时自然回落为 0
    // （litehtml 的行首 x 不会等于上一行行尾 x）。
    std::uint32_t prevCp = 0;
    if (last_text_cp_ != 0 && std::fabs(penx - last_text_end_x_) <= 0.75f) prevCp = last_text_cp_;
    auto blit_glyph = [&](FT_Face face, FT_UInt glyph, std::uint32_t cp) {
        auto tv0 = tpMark();
        const sdl_detail::CachedGlyphPtr cg = sdl_detail::get_glyph(face, glyph, px);
        tpAdd(g_text_prof.getglyph_ms, tv0);
        if (tprof) ++g_text_prof.cps[cp];
        // 步进走唯一求和点 glyph_step_css（基础 advance + 字距 + 中西文间隙），再乘
        // 光栅缩放。cg->advance_x 是 hinting 后的整像素值，等宽字面下 16px 的每个字形
        // 都被取整成同一个整数，与线性值累加会按字形漂移（11px 44 字符实测 264.0 vs
        // 283.6）。位图仍用 px 下的 hinted 栅格（字形要清晰）。
        auto ts0 = tpMark();
        const float step = sdl_detail::glyph_step_css(face, glyph, rec->size,
                                                      rec->letter_spacing, prevCp, cp,
                                                      sdl_detail::cjk_latin_gap_px()) * kx;
        tpAdd(g_text_prof.step_ms, ts0);
        prevCp = cp;
        if (!cg) { penx += step; return; }
        if (!cg->valid) { penx += step; return; }
        auto tb0 = tpMark();
        struct BlendScope {
            TextProfAccum& acc; bool on; std::chrono::steady_clock::time_point t0;
            ~BlendScope() {
                if (on)
                    acc.blend_ms += std::chrono::duration<double, std::milli>(
                                        std::chrono::steady_clock::now() - t0)
                                        .count();
            }
        } blend_scope{g_text_prof, tprof, tb0};
        if (tprof) ++g_text_prof.glyphs;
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
                const int a = c.a >= 255
                    ? (opaque_pass ? src[col] : static_cast<int>(src[col] * op))
                    : static_cast<int>(src[col] * op * (c.a / 255.0f));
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
        penx += step;
    };

    if (segs.empty()) {
        if (rec->base) {
            auto tsf0 = tpMark();
            sdl_detail::set_face_size(rec->base, px);
            tpAdd(g_text_prof.setface_ms, tsf0);
            for (std::size_t i = 0; i < n; ) {
                unsigned char ch = static_cast<unsigned char>(text[i]);
                std::size_t adv = (ch < 0x80) ? 1 : ((ch & 0xE0) == 0xC0 ? 2 : ((ch & 0xF0) == 0xE0 ? 3 : 4));
                auto tci0 = tpMark();
                FT_UInt gi = sdl_detail::char_index(rec->base, static_cast<std::uint32_t>(ch));
                tpAdd(g_text_prof.charidx_ms, tci0);
                blit_glyph(rec->base, gi, static_cast<std::uint32_t>(ch));
                i += adv;
            }
        }
    } else {
        for (auto& seg : segs) {
            FT_Face face = seg.face ? seg.face : rec->base;
            if (!face) continue;
            auto tsf0 = tpMark();
            sdl_detail::set_face_size(face, px);
            tpAdd(g_text_prof.setface_ms, tsf0);
            for (std::size_t i = seg.begin; i < seg.end; ) {
                unsigned char ch = static_cast<unsigned char>(text[i]);
                std::size_t adv = (ch < 0x80) ? 1 : ((ch & 0xE0) == 0xC0 ? 2 : ((ch & 0xF0) == 0xE0 ? 3 : 4));
                // 多字节码点需完整解码
                std::uint32_t cp = ch;
                if (adv == 2 && i + 1 < seg.end) cp = ((ch & 0x1Fu) << 6) | (text[i+1] & 0x3Fu);
                else if (adv == 3 && i + 2 < seg.end) cp = ((ch & 0x0Fu) << 12) | ((text[i+1] & 0x3Fu) << 6) | (text[i+2] & 0x3Fu);
                else if (adv == 4 && i + 3 < seg.end) cp = ((ch & 0x07u) << 18) | ((text[i+1] & 0x3Fu) << 12) | ((text[i+2] & 0x3Fu) << 6) | (text[i+3] & 0x3Fu);
                auto tci0 = tpMark();
                FT_UInt gi = sdl_detail::char_index(face, cp);
                tpAdd(g_text_prof.charidx_ms, tci0);
                blit_glyph(face, gi, cp);
                i += adv;
            }
        }
    }
    // 记录本段末尾，供下一次 draw_text 判断是否紧邻（跨词元的 CJK↔Latin 边界）。
    last_text_cp_    = prevCp;
    last_text_end_x_ = penx;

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

    // text-emphasis 着重号（阶段16 语义，自 Skia 后端移植）：每个非空白码点一个标记，
    // dot/circle/triangle 用圆与三角、sesame 用小椭圆近似、double-circle 双圆，open 走描边；
    // 位置贴行盒上/下缘（近似排版，不撑开行高），颜色缺省随文字色（夜间 remap 同源）。
    if (!rec->emphasis_style.empty() && rec->emphasis_style != "none") {
        const std::string& es = rec->emphasis_style;
        const bool open = es.find("open") != std::string::npos;
        enum EmpShape { EmpDot, EmpCircle, EmpDoubleCircle, EmpTriangle, EmpSesame };
        EmpShape shape = EmpDot;
        if (es.find("triangle") != std::string::npos) shape = EmpTriangle;
        else if (es.find("double-circle") != std::string::npos) shape = EmpDoubleCircle;
        else if (es.find("circle") != std::string::npos) shape = EmpCircle;
        else if (es.find("sesame") != std::string::npos) shape = EmpSesame;
        float r = 0.10f * rec->size;
        if (shape == EmpCircle || shape == EmpDoubleCircle) r = 0.16f * rec->size;
        else if (shape == EmpTriangle) r = 0.18f * rec->size;
        const RGBA mc = to_rgba(rec->emphasis_color.is_current_color ? color
                                                                   : rec->emphasis_color);
        const bool under = (rec->emphasis_position & litehtml::text_emphasis_position_under) != 0;
        const float edge = std::max(2.0f, 0.14f * rec->size);
        const float cyDev = ((under ? static_cast<float>(pos.y + pos.height) - edge
                                    : static_cast<float>(pos.y) + edge) - oy_) * ky;
        const float rDev = std::max(0.5f, r * kx);
        const float strokeDev = std::max(1.0f, 0.05f * rec->size) * kx;
        const bool stroke_style = open || shape == EmpDoubleCircle;

        auto blend_dot = [&](int x, int y, int a) {
            if (a <= 0 || x < clip.x0 || x >= clip.x1 || y < clip.y0 || y >= clip.y1 ||
                x < 0 || x >= width_ || y < 0 || y >= height_) return;
            if (rounded && !clip_pixel(m_impl->clips, x, y)) return;
            if (!opaque_pass) a = static_cast<int>(a * op);
            if (a <= 0) return;
            std::uint8_t* p = m_impl->buf.data() + (static_cast<size_t>(y) * width_ + x) * 4;
            if (a >= 255) { p[0] = mc.r; p[1] = mc.g; p[2] = mc.b; p[3] = 255; return; }
            const int inv = 255 - a;
            p[0] = static_cast<std::uint8_t>(div255(mc.r * a + p[0] * inv));
            p[1] = static_cast<std::uint8_t>(div255(mc.g * a + p[1] * inv));
            p[2] = static_cast<std::uint8_t>(div255(mc.b * a + p[2] * inv));
            p[3] = static_cast<std::uint8_t>(div255(a * 255 + p[3] * inv));
        };
        auto coverage = [](float d) {   // 1px 抗锯齿过渡
            return static_cast<int>(255.0f * std::clamp(0.5f - d, 0.0f, 1.0f));
        };
        // ellipse：rx/ry 归一化距离，d<0 为内部
        auto draw_ellipse = [&](float cxd, float cyd, float rx, float ry, bool ring) {
            const int x0 = static_cast<int>(std::floor(cxd - rx)) - 1;
            const int x1 = static_cast<int>(std::ceil(cxd + rx)) + 1;
            const int y0 = static_cast<int>(std::floor(cyd - ry)) - 1;
            const int y1 = static_cast<int>(std::ceil(cyd + ry)) + 1;
            for (int y = y0; y <= y1; ++y) {
                for (int x = x0; x <= x1; ++x) {
                    const float nx = (static_cast<float>(x) + 0.5f - cxd) / rx;
                    const float ny = (static_cast<float>(y) + 0.5f - cyd) / ry;
                    const float nd = std::sqrt(nx * nx + ny * ny);
                    const float scale = std::min(rx, ry);
                    const float dist = (nd - 1.0f) * scale;   // <0 内部
                    const int cov = ring
                        ? coverage(std::fabs(dist) - strokeDev * 0.5f)
                        : coverage(dist);
                    blend_dot(x, y, cov);
                }
            }
        };
        auto draw_triangle = [&](float cxd, float cyd, float rd) {
            const int x0 = static_cast<int>(std::floor(cxd - rd));
            const int x1 = static_cast<int>(std::ceil(cxd + rd));
            const int y0 = static_cast<int>(std::floor(cyd - rd));
            const int y1 = static_cast<int>(std::ceil(cyd + rd));
            const float apexY = cyd - rd, baseY = cyd + rd;
            for (int y = y0; y <= y1; ++y) {
                const float fy = static_cast<float>(y) + 0.5f;
                if (fy < apexY || fy > baseY) continue;
                const float t = (fy - apexY) / std::max(1e-3f, baseY - apexY);
                const float halfW = rd * t;
                for (int x = x0; x <= x1; ++x) {
                    const float fx = static_cast<float>(x) + 0.5f;
                    const float d = std::fabs(fx - cxd) - halfW;
                    blend_dot(x, y, stroke_style ? coverage(std::fabs(d) - strokeDev * 0.5f)
                                                 : coverage(d));
                }
            }
        };

        // 第二次逐码点遍历只为取推进量（字形缓存命中，开销小）。
        auto place_marks = [&](FT_Face face, std::size_t begin, std::size_t end) {
            if (!face) return;
            sdl_detail::set_face_size(face, px);
            for (std::size_t i = begin; i < end;) {
                const unsigned char ch = static_cast<unsigned char>(text[i]);
                std::size_t adv = (ch < 0x80) ? 1
                                : ((ch & 0xE0) == 0xC0 ? 2 : ((ch & 0xF0) == 0xE0 ? 3 : 4));
                if (i + adv > end) adv = 1;
                std::uint32_t cp = ch;
                if (adv >= 2) {
                    cp = ch & (adv == 2 ? 0x1Fu : (adv == 3 ? 0x0Fu : 0x07u));
                    for (std::size_t k = 1; k < adv; ++k)
                        cp = (cp << 6) | (static_cast<unsigned char>(text[i + k]) & 0x3Fu);
                }
                const FT_UInt gi = sdl_detail::char_index(face, cp);
                const float advPx = sdl_detail::glyph_step_css(face, gi, rec->size,
                                                               rec->letter_spacing, prevCp, cp,
                                                               sdl_detail::cjk_latin_gap_px()) * kx;
                prevCp = cp;
                const bool ws = cp == 0x20 || cp == 0x09 || cp == 0x0A || cp == 0x0D ||
                                cp == 0xA0 || cp == 0x3000;
                if (!ws && advPx > 0.0f) {
                    const float cxd = penx + advPx * 0.5f;
                    if (shape == EmpTriangle) {
                        draw_triangle(cxd, cyDev, rDev);
                    } else if (shape == EmpSesame) {
                        draw_ellipse(cxd, cyDev, rDev * 0.7f, rDev * 1.4f, stroke_style);
                    } else if (shape == EmpDoubleCircle) {
                        draw_ellipse(cxd, cyDev, rDev, rDev, true);
                        draw_ellipse(cxd, cyDev, rDev * 0.45f, rDev * 0.45f, false);
                    } else {
                        draw_ellipse(cxd, cyDev, rDev, rDev, stroke_style);
                    }
                }
                penx += advPx;
                i += adv;
            }
        };
        penx = (pos.x - ox_) * kx;   // 标记按逐码点推进重新定位
        prevCp = 0;
        if (segs.empty()) {
            place_marks(rec->base, 0, n);
        } else {
            for (auto& seg : segs) place_marks(seg.face ? seg.face : rec->base, seg.begin, seg.end);
        }
    }
    g_sdl_prof.text_ms += prof_ms(profT0);
    ++g_sdl_prof.text_calls;
    pixels_dirty_ = true;
}

// ---- 竖排单字形（三回退）：OpenType 竖排字形 / Unicode 竖排表现形 / 旋转 90° ----
void SdlRenderTarget::draw_text_vertical(litehtml::uint_ptr hFont, std::uint32_t cp,
                                         std::uint32_t gid, int form,
                                         const litehtml::web_color& color,
                                         const litehtml::position& pos)
{
    // 直立原字形与 FE 表现形走既有 draw_text 全链（裁剪/透明度/装饰一致）。
    if (form == 0 || form == 2 || cp == 0) {
        char buf[8];
        int n = 0;
        if (cp < 0x80) { buf[n++] = static_cast<char>(cp); }
        else if (cp < 0x800) {
            buf[n++] = static_cast<char>(0xC0 | (cp >> 6));
            buf[n++] = static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            buf[n++] = static_cast<char>(0xE0 | (cp >> 12));
            buf[n++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            buf[n++] = static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            buf[n++] = static_cast<char>(0xF0 | (cp >> 18));
            buf[n++] = static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            buf[n++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            buf[n++] = static_cast<char>(0x80 | (cp & 0x3F));
        }
        buf[n] = 0;
        draw_text(hFont, buf, color, pos);
        return;
    }
    const auto profT0 = std::chrono::steady_clock::now();
    const std::shared_ptr<const sdl_detail::SdlFontRec> rec = sdl_detail::lookup_font(hFont);
    if (!rec || !rec->base) return;
    sdl_detail::note_draw_text_call();
    sdl_detail::TextDrawScope tprof_scope;
    const float kx = sx_ * rsx_, ky = sy_ * rsy_;
    const float px = rec->size * ky;
    const RGBA c = to_rgba(color);
    const float op = m_impl->opacity_stack.empty() ? 1.0f : m_impl->opacity_stack.back();
    const bool opaque_pass = (op >= 0.999f);
    const bool rounded = clips_have_radius(m_impl->clips);
    ClipEntry clip = intersect_clip(m_impl->clips);
    const float boxLeft = (static_cast<float>(pos.x) - ox_) * kx;
    const float boxTop = (static_cast<float>(pos.y) - oy_) * ky;
    layer_touch(static_cast<int>(std::floor(boxLeft)),
                static_cast<int>(std::floor(boxTop)),
                static_cast<int>(std::ceil(boxLeft + static_cast<float>(pos.width) * kx)),
                static_cast<int>(std::ceil(boxTop + static_cast<float>(pos.height) * ky)));

    FT_Face face = sdl_detail::font_library().covering_face(*rec, cp);
    if (!face) face = rec->base;
    sdl_detail::set_face_size(face, px);
    FT_UInt glyph = gid;
    if (form != 1 || glyph == 0) glyph = sdl_detail::char_index(face, cp);
    const sdl_detail::CachedGlyphPtr cg = sdl_detail::get_glyph(face, glyph, px);
    if (!cg || !cg->valid) return;

    auto blend_px = [&](int dx, int dy, std::uint8_t src) {
        if (dy < clip.y0 || dy >= clip.y1 || dy < 0 || dy >= height_) return;
        if (dx < clip.x0 || dx >= clip.x1 || dx < 0 || dx >= width_) return;
        if (rounded && !clip_pixel(m_impl->clips, dx, dy)) return;
        const int a = c.a >= 255 ? (opaque_pass ? src : static_cast<int>(src * op))
                                 : static_cast<int>(src * op * (c.a / 255.0f));
        if (a <= 0) return;
        std::uint8_t* p = m_impl->buf.data() + (static_cast<size_t>(dy) * width_ + dx) * 4;
        if (a >= 255) { p[0] = c.r; p[1] = c.g; p[2] = c.b; p[3] = 255; return; }
        const int inv = 255 - a;
        p[0] = static_cast<std::uint8_t>(div255(c.r * a + p[0] * inv));
        p[1] = static_cast<std::uint8_t>(div255(c.g * a + p[1] * inv));
        p[2] = static_cast<std::uint8_t>(div255(c.b * a + p[2] * inv));
        p[3] = static_cast<std::uint8_t>(div255(a * 255 + p[3] * inv));
    };

    const float baseline = boxTop + rec->ascent * ky;
    const int gx = static_cast<int>(std::lround(boxLeft)) + cg->bitmap_left;
    const int gy = static_cast<int>(std::lround(baseline)) - cg->bitmap_top;
    if (form == 1) {
        for (int r = 0; r < cg->rows; ++r) {
            const std::uint8_t* src = cg->bitmap.data() + static_cast<size_t>(r) * cg->pitch;
            for (int col = 0; col < cg->width; ++col)
                if (src[col]) blend_px(gx + col, gy + r, src[col]);
        }
    } else {   // form == 3：绕字框中心顺时针旋转 90°（竖排括号/破折号兜底）
        const int bw = std::max(1, static_cast<int>(std::lround(static_cast<float>(pos.width) * kx)));
        const int bh = std::max(1, static_cast<int>(std::lround(static_cast<float>(pos.height) * ky)));
        const int cx2 = 2 * static_cast<int>(std::lround(boxLeft)) + bw;
        const int cy2 = 2 * static_cast<int>(std::lround(boxTop)) + bh;
        for (int r = 0; r < cg->rows; ++r) {
            const std::uint8_t* src = cg->bitmap.data() + static_cast<size_t>(r) * cg->pitch;
            for (int col = 0; col < cg->width; ++col) {
                const std::uint8_t a = src[col];
                if (!a) continue;
                const int sx = gx + col, sy = gy + r;
                const int dx2 = cx2 - (2 * sy + 1 - cy2);
                const int dy2 = cy2 + (2 * sx + 1 - cx2);
                blend_px((dx2 - 1) / 2, (dy2 - 1) / 2, a);
            }
        }
    }
    g_sdl_prof.text_ms += prof_ms(profT0);
    ++g_sdl_prof.text_calls;
    pixels_dirty_ = true;
}

// ---- 图片 ----
void SdlRenderTarget::draw_image_rgba(float x, float y, float w, float h,
                                      const std::uint8_t* rgba, std::size_t stride, int src_h,
                                      render::ScaleContext ctx, render::Sampler sampler)
{
    if (!rgba || w <= 0 || h <= 0) return;
    const auto profT0 = std::chrono::steady_clock::now();
    // 夜间图片调暗：与本次缩放采样同一次遍历（不拷额外位图）。公式图/线稿/小标记不参与
    // ——它们按矢量观感设计，压暗会变成灰色块；文字走字形栅格化，不经本函数。
    const int dim = (ctx == render::ScaleContext::InlineLineArt ||
                     ctx == render::ScaleContext::Marker)
                        ? 255
                        : sdl_detail::image_dim_gain();
    render::DimScope dim_scope(dim);
    const int dim_gain = render::dim_gain();
    const int src_w = static_cast<int>(stride / 4);
    const float kx = sx_ * rsx_, ky = sy_ * rsy_;
    int dx0 = static_cast<int>(std::lround((x - ox_) * kx));
    int dy0 = static_cast<int>(std::lround((y - oy_) * ky));
    int dw = static_cast<int>(std::lround(w * kx));
    int dh = static_cast<int>(std::lround(h * ky));
    ClipEntry clip = intersect_clip(m_impl->clips);
    const float op = m_impl->opacity_stack.empty() ? 1.0f : m_impl->opacity_stack.back();
    const bool rounded = clips_have_radius(m_impl->clips);
    layer_touch(dx0, dy0, dx0 + dw, dy0 + dh);

    // S2（SIMP-14）：整幅不透明且无圆角时，缩放统一走 render::ImageScaler 的唯一漏斗。
    // 传入「未裁剪的完整目标矩形 + 裁剪视口视图」，内部整数取整公式与下面的旧循环
    // 逐像素等价（golden diff 必须为 0）。圆角裁切与半透明叠加暂留旧路径：
    // 圆角需要逐像素 clip_pixel，半透明需要把 op 改成 0..255 整数会带来 ≤1/255 的差，
    // 两者在 S3 收口时一并处理。
    const int clip_left = std::max(0, clip.x0);
    const int clip_top = std::max(0, clip.y0);
    const int clip_right = std::min(width_, clip.x1);
    const int clip_bottom = std::min(height_, clip.y1);
    if (!rounded && op >= 0.999f && clip_right > clip_left && clip_bottom > clip_top) {
        Surface dst_view;
        dst_view.data = m_impl->buf.data() +
            (static_cast<std::size_t>(clip_top) * static_cast<std::size_t>(width_) +
             static_cast<std::size_t>(clip_left)) * 4;
        dst_view.width = clip_right - clip_left;
        dst_view.height = clip_bottom - clip_top;
        dst_view.stride = static_cast<std::size_t>(width_) * 4;
        Surface src_view;
        src_view.data = const_cast<std::uint8_t*>(rgba);   // 只读使用
        src_view.width = src_w;
        src_view.height = src_h;
        src_view.stride = stride;
        const RectI dst_rect{dx0 - clip_left, dy0 - clip_top, dw, dh};
        const RectF src_rect{0.0f, 0.0f, static_cast<float>(src_w), static_cast<float>(src_h)};
        // Auto 档位必须用「源像素 / 目标设备像素」的比值：目标盒是 DIP，含 dsf 时
        // 直接取 dw/src_w 会在 150% 下把 1.5 倍下采样误判成接近 1:1。
        const float ratio = dw > 0 ? static_cast<float>(src_w) / static_cast<float>(dw) : 1.0f;
        const render::Sampler chosen = (sampler == render::Sampler::Auto)
            ? pick_sampler(ratio, ctx) : sampler;
        blit_scaled(dst_view, dst_rect, src_view, src_rect, chosen, 255);
        g_sdl_prof.image_ms += prof_ms(profT0);
        g_sdl_prof.image_blit_ms += prof_ms(profT0);
        ++g_sdl_prof.image_calls;
        pixels_dirty_ = true;
        return;
    }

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
            const int sr = dim_gain >= 255 ? s[0] : s[0] * dim_gain / 255;
            const int sg = dim_gain >= 255 ? s[1] : s[1] * dim_gain / 255;
            const int sb = dim_gain >= 255 ? s[2] : s[2] * dim_gain / 255;
            std::uint8_t* p = drow + xx * 4;
            if (a >= 255) { p[0]=static_cast<std::uint8_t>(sr); p[1]=static_cast<std::uint8_t>(sg); p[2]=static_cast<std::uint8_t>(sb); p[3]=255; }
            else if (a > 0) {
                const int inv = 255 - a;
                p[0] = clamp8((sr*a + p[0]*inv)/255);
                p[1] = clamp8((sg*a + p[1]*inv)/255);
                p[2] = clamp8((sb*a + p[2]*inv)/255);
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
                                 int img_w_px, int img_h_px, render::ScaleContext ctx,
                                 render::Sampler sampler)
{
    if (!rgba || img_w_px <= 0 || img_h_px <= 0) return;
    (void)key;
    // litehtml 语义：origin_box 是背景图（单块）实际绘制矩形，border_box 是裁切边界；
    // <img> 的 origin_box=内容盒、border_box 含 padding/border。旧实现一律拉伸到
    // border_box，导致 <img> 偏移且 CSS background-repeat 平铺退化成整幅拉伸。
    const litehtml::position& clip_box = layer.border_box;
    litehtml::position tile = layer.origin_box;
    const float clipX = static_cast<float>(clip_box.x);
    const float clipY = static_cast<float>(clip_box.y);
    float clipW = static_cast<float>(clip_box.width);
    float clipH = static_cast<float>(clip_box.height);
    if (clipW <= 0.0f || clipH <= 0.0f) return;
    float tileX = static_cast<float>(tile.x);
    float tileY = static_cast<float>(tile.y);
    float tileW = static_cast<float>(tile.width);
    float tileH = static_cast<float>(tile.height);
    if (tileW <= 0.0f || tileH <= 0.0f) {
        tileX = clipX; tileY = clipY; tileW = clipW; tileH = clipH;
    }
    if (tileW <= 0.0f || tileH <= 0.0f) return;

    push_clip(clip_box, layer.border_radius);
    const bool rx = layer.repeat == litehtml::background_repeat_repeat ||
                    layer.repeat == litehtml::background_repeat_repeat_x;
    const bool ry = layer.repeat == litehtml::background_repeat_repeat ||
                    layer.repeat == litehtml::background_repeat_repeat_y;

    // 平铺起点向左上回退到能覆盖 border_box，避免 origin_box 偏移时左上留白。
    float x0 = tileX;
    float y0 = tileY;
    if (rx && x0 > clipX) {
        const float span = std::max(1.0f, tileW);
        x0 -= std::ceil((x0 - clipX) / span) * span;
    }
    if (ry && y0 > clipY) {
        const float span = std::max(1.0f, tileH);
        y0 -= std::ceil((y0 - clipY) / span) * span;
    }
    const float xEnd = rx ? clipX + clipW : tileX + tileW;
    const float yEnd = ry ? clipY + clipH : tileY + tileH;
    const float stepX = rx ? tileW : std::max(1.0f, xEnd - x0);
    const float stepY = ry ? tileH : std::max(1.0f, yEnd - y0);
    // 防御性上限：极小图块×超大元素时避免一次帧卡死（限制单轴 tile 数）。
    int nx = 1, ny = 1;
    if (rx) nx = std::clamp(static_cast<int>(std::ceil(clipW / stepX)) + 2, 1, 4096);
    if (ry) ny = std::clamp(static_cast<int>(std::ceil(clipH / stepY)) + 2, 1, 4096);
    for (int iy = 0; iy < ny; ++iy) {
        const float y = ry ? y0 + static_cast<float>(iy) * stepY : y0;
        for (int ix = 0; ix < nx; ++ix) {
            const float x = rx ? x0 + static_cast<float>(ix) * stepX : x0;
            if (x >= clipX + clipW || y >= clipY + clipH) continue;
            draw_image_rgba(x, y,
                            rx ? tileW : std::min(tileW, xEnd - x),
                            ry ? tileH : std::min(tileH, yEnd - y),
                            rgba, stride, img_h_px, ctx, sampler);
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
    (void)root;
    // 四边宽度/颜色可各自不同：按设备像素判定所属边着色；有圆角时取「外圆角 - 内圆角」
    // 的环形带，四角弧连续无缺口（旧实现四个直边矩形，圆角处留缝）。
    const float kx = sx_ * rsx_, ky = sy_ * rsy_;
    const float x = static_cast<float>(draw_pos.x), y = static_cast<float>(draw_pos.y);
    const float w = static_cast<float>(draw_pos.width), h = static_cast<float>(draw_pos.height);
    const float lw = static_cast<float>(bdrs.left.width), rw = static_cast<float>(bdrs.right.width);
    const float tw = static_cast<float>(bdrs.top.width), bw = static_cast<float>(bdrs.bottom.width);
    if (w <= 0 || h <= 0) return;
    if (lw <= 0 && rw <= 0 && tw <= 0 && bw <= 0) return;

    auto dev = [&](float v, float o, float k) { return static_cast<int>(std::lround((v - o) * k)); };
    ClipEntry outer;
    outer.x0 = dev(x, ox_, kx);
    outer.y0 = dev(y, oy_, ky);
    outer.x1 = dev(x + w, ox_, kx);
    outer.y1 = dev(y + h, oy_, ky);
    outer.rtl = static_cast<float>(bdrs.radius.top_left_x) * kx;
    outer.rtr = static_cast<float>(bdrs.radius.top_right_x) * kx;
    outer.rbr = static_cast<float>(bdrs.radius.bottom_right_x) * kx;
    outer.rbl = static_cast<float>(bdrs.radius.bottom_left_x) * kx;
    outer.has_radius = outer.rtl > 0 || outer.rtr > 0 || outer.rbr > 0 || outer.rbl > 0;

    ClipEntry inner = outer;
    inner.x0 = dev(x + lw, ox_, kx);
    inner.y0 = dev(y + tw, oy_, ky);
    inner.x1 = dev(x + w - rw, ox_, kx);
    inner.y1 = dev(y + h - bw, oy_, ky);
    inner.rtl = std::max(0.0f, outer.rtl - lw * kx);
    inner.rtr = std::max(0.0f, outer.rtr - rw * kx);
    inner.rbr = std::max(0.0f, outer.rbr - std::max(lw, rw) * kx);
    inner.rbl = std::max(0.0f, outer.rbl - std::max(lw, bw) * kx);
    inner.has_radius = inner.rtl > 0 || inner.rtr > 0 || inner.rbr > 0 || inner.rbl > 0;
    const bool has_inner = inner.x1 > inner.x0 && inner.y1 > inner.y0;

    const ClipEntry clip = intersect_clip(m_impl->clips);
    const float op = m_impl->opacity_stack.empty() ? 1.0f : m_impl->opacity_stack.back();
    const bool stacked_rounded = clips_have_radius(m_impl->clips);
    const RGBA ctop = to_rgba(bdrs.top.color), cright = to_rgba(bdrs.right.color);
    const RGBA cbottom = to_rgba(bdrs.bottom.color), cleft = to_rgba(bdrs.left.color);

    const int y0 = std::max({outer.y0, clip.y0, 0});
    const int y1 = std::min({outer.y1, clip.y1, height_});
    const int x0 = std::max({outer.x0, clip.x0, 0});
    const int x1 = std::min({outer.x1, clip.x1, width_});
    layer_touch(x0, y0, x1, y1);
    for (int yy = y0; yy < y1; ++yy) {
        std::uint8_t* row = m_impl->buf.data() + (static_cast<size_t>(yy) * width_) * 4;
        for (int xx = x0; xx < x1; ++xx) {
            if (!rounded_hit(outer, xx, yy)) continue;
            if (has_inner && rounded_hit(inner, xx, yy)) continue;   // 环内空
            if (stacked_rounded && !clip_pixel(m_impl->clips, xx, yy)) continue;
            // 所属边：先按直边区判定；四角弧带（既在内矩形内、又在内圆角外）按到
            // 内边界的最小距离取最近边，保证角弧连续、不留缝也不丢色。
            RGBA c{};   // 由下方 has_c 守卫后才使用；显式零初始化，避免读未初始化内存
            bool has_c = false;
            if (tw > 0 && yy < inner.y0) { c = ctop; has_c = true; }
            else if (bw > 0 && yy >= inner.y1) { c = cbottom; has_c = true; }
            else if (lw > 0 && xx < inner.x0) { c = cleft; has_c = true; }
            else if (rw > 0 && xx >= inner.x1) { c = cright; has_c = true; }
            if (!has_c) {
                int best = std::numeric_limits<int>::max();
                if (tw > 0) { const int d = std::abs(yy - inner.y0); if (d < best) { best = d; c = ctop; has_c = true; } }
                if (bw > 0) { const int d = std::abs(yy - inner.y1); if (d < best) { best = d; c = cbottom; has_c = true; } }
                if (lw > 0) { const int d = std::abs(xx - inner.x0); if (d < best) { best = d; c = cleft; has_c = true; } }
                if (rw > 0) { const int d = std::abs(xx - inner.x1); if (d < best) { best = d; c = cright; has_c = true; } }
            }
            if (!has_c) continue;
            const int a = static_cast<int>(c.a * op);
            if (a <= 0) continue;
            std::uint8_t* p = row + xx * 4;
            if (a >= 255) { p[0] = c.r; p[1] = c.g; p[2] = c.b; p[3] = 255; continue; }
            const int inv = 255 - a;
            p[0] = clamp8(div255(c.r * a + p[0] * inv));
            p[1] = clamp8(div255(c.g * a + p[1] * inv));
            p[2] = clamp8(div255(c.b * a + p[2] * inv));
            p[3] = clamp8(a + div255(p[3] * inv));
        }
    }
    pixels_dirty_ = true;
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
    layer_touch(dx0, dy0, dx1, dy1);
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
    layer_touch(dx0, dy0, dx1, dy1);
    // 渐变按 border-radius 自裁（同一张卡片从纯色换成渐变后四角不能突变方角）。
    const ClipEntry lb = layer_clip_entry(layer, kx, ky, ox_, oy_);
    const float x0 = g.start.x, y0 = g.start.y;
    const float x1 = g.end.x, y1 = g.end.y;
    const float vx = x1 - x0, vy = y1 - y0;
    const float len2 = vx*vx + vy*vy;
    for (int yy = dy0; yy < dy1; ++yy) {
        const float docy = yy / ky + oy_;
        std::uint8_t* row = m_impl->buf.data() + (static_cast<size_t>(yy) * width_) * 4;
        for (int xx = dx0; xx < dx1; ++xx) {
            if (lb.has_radius && !rounded_hit(lb, xx, yy)) continue;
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
    layer_touch(dx0, dy0, dx1, dy1);
    const ClipEntry lb = layer_clip_entry(layer, kx, ky, ox_, oy_);
    for (int yy = dy0; yy < dy1; ++yy) {
        const float docy = yy / ky + oy_;
        std::uint8_t* row = m_impl->buf.data() + (static_cast<size_t>(yy) * width_) * 4;
        for (int xx = dx0; xx < dx1; ++xx) {
            if (lb.has_radius && !rounded_hit(lb, xx, yy)) continue;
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
    layer_touch(dx0, dy0, dx1, dy1);
    const float start = g.angle * 3.14159265f / 180.0f;   // 度→弧度
    const ClipEntry lb = layer_clip_entry(layer, kx, ky, ox_, oy_);
    for (int yy = dy0; yy < dy1; ++yy) {
        const float docy = yy / ky + oy_;
        std::uint8_t* row = m_impl->buf.data() + (static_cast<size_t>(yy) * width_) * 4;
        for (int xx = dx0; xx < dx1; ++xx) {
            if (lb.has_radius && !rounded_hit(lb, xx, yy)) continue;
            const float docx = xx / kx + ox_;
            // 角度口径同 Direct2D/CSS：t=0 指向左侧（-x），顺时针递增（屏幕 y 向下）。
            float ang = std::atan2(-(docy - cy), -(docx - cx)) - start;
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
void SdlRenderTarget::layer_touch(int x0, int y0, int x1, int y1)
{
    if (m_impl->layers.empty()) return;
    x0 = std::max(x0, 0); y0 = std::max(y0, 0);
    x1 = std::min(x1, width_); y1 = std::min(y1, height_);
    if (x0 >= x1 || y0 >= y1) return;
    // 嵌套组：内层绘制也要让外层知道那块区域被改过（外层按自己的快照合成）。
    for (auto& l : m_impl->layers) {
        if (l.tx0 >= l.tx1 || l.ty0 >= l.ty1) {
            l.tx0 = x0; l.ty0 = y0; l.tx1 = x1; l.ty1 = y1;
        } else {
            l.tx0 = std::min(l.tx0, x0); l.ty0 = std::min(l.ty0, y0);
            l.tx1 = std::max(l.tx1, x1); l.ty1 = std::max(l.ty1, y1);
        }
    }
}

void SdlRenderTarget::push_opacity(float opacity)
{
    // 隔离层内按全不透明绘制，pop 时一次性按 opacity 合成回 backdrop，
    // 避免「绘制时乘一次 + 合成再乘一次」的双重衰减。
    Impl::Layer layer;
    const ClipEntry c = clamp_clip_to_frame(m_impl->clips, width_, height_);
    layer.x0 = c.x0; layer.y0 = c.y0; layer.x1 = c.x1; layer.y1 = c.y1;
    const int lw = std::max(0, c.x1 - c.x0), lh = std::max(0, c.y1 - c.y0);
    layer.backdrop.resize(static_cast<size_t>(lw) * lh * 4);
    for (int y = 0; y < lh; ++y) {
        std::memcpy(layer.backdrop.data() + static_cast<size_t>(y) * lw * 4,
                    m_impl->buf.data() + (static_cast<size_t>(y + c.y0) * width_ + c.x0) * 4,
                    static_cast<size_t>(lw) * 4);
    }
    layer.opacity = opacity;
    m_impl->layers.push_back(std::move(layer));
}
void SdlRenderTarget::pop_opacity()
{
    if (m_impl->layers.empty()) return;
    Impl::Layer layer = std::move(m_impl->layers.back());
    m_impl->layers.pop_back();
    if (layer.is_mask) return;   // mask 由 pop_mask 处理
    // 把隔离层内容按 opacity 合成回 backdrop：只遍历组内实际绘制过的矩形
    // （与快照矩形的交集），没被绘制的地方 buf 与 backdrop 相同，合成是恒等操作。
    const int cx0 = std::max(layer.x0, layer.tx0), cy0 = std::max(layer.y0, layer.ty0);
    const int cx1 = std::min(layer.x1, layer.tx1), cy1 = std::min(layer.y1, layer.ty1);
    if (cx0 >= cx1 || cy0 >= cy1) return;
    const int lw = layer.x1 - layer.x0;   // 快照行跨度（backdrop 行跨度为它）
    const float op = layer.opacity;
    for (int y = cy0; y < cy1; ++y) {
        std::uint8_t* row = m_impl->buf.data() + (static_cast<size_t>(y) * width_ + cx0) * 4;
        const std::uint8_t* bd = layer.backdrop.data() +
            (static_cast<size_t>(y - layer.y0) * lw + (cx0 - layer.x0)) * 4;
        for (int x = 0; x < cx1 - cx0; ++x) {
            std::uint8_t* p = row + static_cast<size_t>(x) * 4;
            const std::uint8_t* b = bd + static_cast<size_t>(x) * 4;
            const int a = static_cast<int>(p[3] * op);
            const int inv = 255 - a;
            p[0] = clamp8(div255(p[0]*a + b[0]*inv));
            p[1] = clamp8(div255(p[1]*a + b[1]*inv));
            p[2] = clamp8(div255(p[2]*a + b[2]*inv));
            p[3] = clamp8(a + div255(b[3]*inv));
        }
    }
    pixels_dirty_ = true;
}
void SdlRenderTarget::push_mask(const std::vector<MaskLayerPaint>& layers)
{
    Impl::Layer layer;
    const ClipEntry c = clamp_clip_to_frame(m_impl->clips, width_, height_);
    layer.x0 = c.x0; layer.y0 = c.y0; layer.x1 = c.x1; layer.y1 = c.y1;
    const int lw = std::max(0, c.x1 - c.x0), lh = std::max(0, c.y1 - c.y0);
    layer.backdrop.resize(static_cast<size_t>(lw) * lh * 4);
    for (int y = 0; y < lh; ++y) {
        std::memcpy(layer.backdrop.data() + static_cast<size_t>(y) * lw * 4,
                    m_impl->buf.data() + (static_cast<size_t>(y + c.y0) * width_ + c.x0) * 4,
                    static_cast<size_t>(lw) * 4);
    }
    layer.is_mask = true;
    layer.masks = layers;
    m_impl->layers.push_back(std::move(layer));
}
void SdlRenderTarget::pop_mask()
{
    if (m_impl->layers.empty()) return;
    Impl::Layer layer = std::move(m_impl->layers.back());
    m_impl->layers.pop_back();
    // 蒙版按各自 mask 盒（origin_box 的设备像素矩形）拉伸取样，多图层 alpha 相乘；
    // mask-mode: alpha 取源 alpha，luminance 取亮度×alpha（旧实现只取首层 alpha 且按
    // 整帧坐标取样，导致 mask 图与元素错位、luminance 蒙版完全失效）。
    const float kx = sx_ * rsx_, ky = sy_ * rsy_;
    struct MaskBox {
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        int w = 0, h = 0;
        std::size_t stride = 0;
        const std::uint8_t* px = nullptr;
        bool luminance = false;
    };
    std::vector<MaskBox> boxes;
    boxes.reserve(layer.masks.size());
    for (const auto& m : layer.masks) {
        if (!m.rgba || m.img_w <= 0 || m.img_h <= 0) continue;
        MaskBox b;
        const litehtml::position& o = static_cast<float>(m.origin_box.width) > 0.0f
                                          ? m.origin_box : m.border_box;
        b.x0 = static_cast<int>(std::lround((static_cast<float>(o.x) - ox_) * kx));
        b.y0 = static_cast<int>(std::lround((static_cast<float>(o.y) - oy_) * ky));
        b.x1 = static_cast<int>(std::lround((static_cast<float>(o.x + o.width) - ox_) * kx));
        b.y1 = static_cast<int>(std::lround((static_cast<float>(o.y + o.height) - oy_) * ky));
        b.w = m.img_w; b.h = m.img_h;
        b.stride = m.stride ? m.stride : static_cast<std::size_t>(m.img_w) * 4;
        b.px = m.rgba;
        b.luminance = m.mode == litehtml::mask_mode_luminance;
        boxes.push_back(b);
    }
    // 只处理组内实际绘制过的矩形（与快照矩形的交集）：没画过的地方蒙版合成是恒等。
    const int cx0 = std::max(layer.x0, layer.tx0), cy0 = std::max(layer.y0, layer.ty0);
    const int cx1 = std::min(layer.x1, layer.tx1), cy1 = std::min(layer.y1, layer.ty1);
    const int lw = std::max(0, layer.x1 - layer.x0);   // 快照行跨度
    for (int y = cy0; y < cy1; ++y) {
        const std::uint8_t* bdRow = layer.backdrop.data() +
            (static_cast<size_t>(y - layer.y0) * lw + (cx0 - layer.x0)) * 4;
        for (int xx = 0; xx < cx1 - cx0; ++xx) {
            const int x = cx0 + xx;
            int ma = 255;
            for (const auto& b : boxes) {
                int la = 0;
                if (x >= b.x0 && x < b.x1 && y >= b.y0 && y < b.y1 && b.x1 > b.x0 && b.y1 > b.y0) {
                    const int sx = std::min(b.w - 1, (x - b.x0) * b.w / (b.x1 - b.x0));
                    const int sy = std::min(b.h - 1, (y - b.y0) * b.h / (b.y1 - b.y0));
                    const std::uint8_t* s = b.px + static_cast<std::size_t>(sy) * b.stride +
                                            static_cast<std::size_t>(sx) * 4;
                    if (b.luminance) {
                        const int luma = (2126 * s[0] + 7152 * s[1] + 722 * s[2]) / 10000;
                        la = luma * s[3] / 255;
                    } else {
                        la = s[3];
                    }
                }
                ma = ma * la / 255;   // 多图层相乘
            }
            const std::size_t i = static_cast<std::size_t>(y) * width_ + x;
            const std::size_t bi = static_cast<std::size_t>(xx) * 4;
            const int a = m_impl->buf[i * 4 + 3] * ma / 255;
            if (a <= 0) {
                m_impl->buf[i * 4 + 0] = bdRow[bi + 0];
                m_impl->buf[i * 4 + 1] = bdRow[bi + 1];
                m_impl->buf[i * 4 + 2] = bdRow[bi + 2];
                m_impl->buf[i * 4 + 3] = bdRow[bi + 3];
                continue;
            }
            const int inv = 255 - a;
            for (int ch = 0; ch < 4; ++ch) {
                m_impl->buf[i * 4 + ch] = clamp8(div255(
                    m_impl->buf[i * 4 + ch] * a + bdRow[bi + ch] * inv));
            }
        }
    }
    pixels_dirty_ = true;
}

void SdlRenderTarget::draw_box_shadow(const litehtml::position& box,
                                      const litehtml::border_radiuses& radius,
                                      const litehtml::shadow_paint& shadow)
{
    // 外阴影（outset）：offset+spread 后的圆角矩形，向模糊带内多层衰减；盒内不着色
    //   （CSS 规定 outset 阴影位于元素盒之后，盒内由元素自身背景覆盖）。
    // 内阴影（inset）：盒内沿边缘的内环（外边界=盒，内边界=盒内缩 spread），中心不留色。
    const float kx = sx_ * rsx_, ky = sy_ * rsy_;
    const float bx = static_cast<float>(box.x), by = static_cast<float>(box.y);
    const float bw = static_cast<float>(box.width), bh = static_cast<float>(box.height);
    if (bw <= 0.0f || bh <= 0.0f) return;
    const float spread = static_cast<float>(shadow.spread);
    const float blur = std::max(0.0f, static_cast<float>(shadow.blur));
    const RGBA c = to_rgba(shadow.color);
    if (c.a == 0) return;
    const float op = m_impl->opacity_stack.empty() ? 1.0f : m_impl->opacity_stack.back();
    const ClipEntry clip = intersect_clip(m_impl->clips);
    const bool stacked_rounded = clips_have_radius(m_impl->clips);

    auto make_box = [&](float x, float y, float w, float h, float r) {
        ClipEntry e;
        e.x0 = static_cast<int>(std::lround((x - ox_) * kx));
        e.y0 = static_cast<int>(std::lround((y - oy_) * ky));
        e.x1 = static_cast<int>(std::lround((x + w - ox_) * kx));
        e.y1 = static_cast<int>(std::lround((y + h - oy_) * ky));
        e.rtl = e.rtr = e.rbr = e.rbl = std::max(0.0f, r) * kx;
        e.has_radius = e.rtl > 0.0f;
        return e;
    };
    const float base_r = static_cast<float>(std::max(
        std::max(radius.top_left_x, radius.top_right_x),
        std::max(radius.bottom_left_x, radius.bottom_right_x)));
    const ClipEntry boxEntry = make_box(bx, by, bw, bh, base_r);

    if (!shadow.inset) {
        // 模糊以多层外扩圆角矩形近似，层数随 blur 增大（每层 alpha = 总 alpha/层数）。
        const int layers = blur > 0.0f ? std::clamp(static_cast<int>(blur / 2.0f) + 2, 2, 10) : 1;
        const int a = std::max(1, static_cast<int>(c.a * op) / layers);
        for (int li = 0; li < layers; ++li) {
            const float t = layers > 1 ? static_cast<float>(li) / static_cast<float>(layers - 1) : 0.0f;
            const float grow = spread + blur * t;
            const ClipEntry e = make_box(bx + static_cast<float>(shadow.x) - grow,
                                         by + static_cast<float>(shadow.y) - grow,
                                         bw + 2.0f * grow, bh + 2.0f * grow, base_r + grow);
            const int y0 = std::max({e.y0, clip.y0, 0});
            const int y1 = std::min({e.y1, clip.y1, height_});
            const int x0 = std::max({e.x0, clip.x0, 0});
            const int x1 = std::min({e.x1, clip.x1, width_});
            layer_touch(x0, y0, x1, y1);
            for (int yy = y0; yy < y1; ++yy) {
                std::uint8_t* row = m_impl->buf.data() + (static_cast<size_t>(yy) * width_) * 4;
                for (int xx = x0; xx < x1; ++xx) {
                    if (!rounded_hit(e, xx, yy)) continue;
                    if (rounded_hit(boxEntry, xx, yy)) continue;   // 盒内不着色
                    if (stacked_rounded && !clip_pixel(m_impl->clips, xx, yy)) continue;
                    std::uint8_t* p = row + xx * 4;
                    const int inv = 255 - a;
                    p[0] = clamp8(div255(c.r * a + p[0] * inv));
                    p[1] = clamp8(div255(c.g * a + p[1] * inv));
                    p[2] = clamp8(div255(c.b * a + p[2] * inv));
                    p[3] = clamp8(a + div255(p[3] * inv));
                }
            }
        }
    } else {
        const float innerR = std::max(0.0f, base_r - std::max(0.0f, spread));
        const ClipEntry inner = make_box(bx + static_cast<float>(shadow.x) + spread,
                                         by + static_cast<float>(shadow.y) + spread,
                                         bw - 2.0f * spread, bh - 2.0f * spread, innerR);
        const bool has_inner = inner.x1 > inner.x0 && inner.y1 > inner.y0;
        const float ringW = std::max(1.0f, (blur + std::max(0.0f, spread)) * kx);
        const int a = std::max(1, static_cast<int>(c.a * op));
        const int y0 = std::max({boxEntry.y0, clip.y0, 0});
        const int y1 = std::min({boxEntry.y1, clip.y1, height_});
        const int x0 = std::max({boxEntry.x0, clip.x0, 0});
        const int x1 = std::min({boxEntry.x1, clip.x1, width_});
        layer_touch(x0, y0, x1, y1);
        for (int yy = y0; yy < y1; ++yy) {
            std::uint8_t* row = m_impl->buf.data() + (static_cast<size_t>(yy) * width_) * 4;
            for (int xx = x0; xx < x1; ++xx) {
                if (!rounded_hit(boxEntry, xx, yy)) continue;
                if (has_inner && rounded_hit(inner, xx, yy)) {
                    // 内环外沿：只有距内边界 ringW 内的像素着色，中心保持干净。
                    const int dxIn = std::min(std::abs(xx - inner.x0), std::abs(xx - inner.x1));
                    const int dyIn = std::min(std::abs(yy - inner.y0), std::abs(yy - inner.y1));
                    if (static_cast<float>(std::min(dxIn, dyIn)) > ringW) continue;
                }
                if (stacked_rounded && !clip_pixel(m_impl->clips, xx, yy)) continue;
                std::uint8_t* p = row + xx * 4;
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

void SdlRenderTarget::clear_device_caches()
{
    image_cache_.clear();
    image_pin_.reset();
}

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
    std::shared_ptr<DecodedImage> img;
    if (!image_cache_.get(url, img) || !img) {
        if (!image_provider_) return nullptr;
        auto bytes = image_provider_(url);
        if (bytes.empty()) return nullptr;
        // S5：解码前按头声明尺寸预检（80MP 上限），超大图不进入解码分配。
        const bookutil::ImageHeader hdr = bookutil::probe_image_header(bytes.data(), bytes.size());
        if (!hdr.ok) return nullptr;
        int w = 0, h = 0, comp = 0;
        unsigned char* px = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()),
                                                  &w, &h, &comp, 4);
        if (!px || w <= 0 || h <= 0) { if (px) stbi_image_free(px); return nullptr; }
        img = std::make_shared<DecodedImage>();
        img->width = w;
        img->height = h;
        // S5：内存紧张时降级为「没有这张图」（原因记进拒绝槽），不许 terminate。
        if (!bookutil::copy_decoded_pixels(px, w, h, img->rgba)) {
            stbi_image_free(px);
            return nullptr;
        }
        stbi_image_free(px);
        image_cache_.put(url, img, img->rgba.size() + sizeof(DecodedImage));
    }
    image_pin_ = img;
    return img.get();
}

std::unique_ptr<SdlRenderTarget> create_sdl_target(int width_px, int height_px)
{
    return std::make_unique<SdlRenderTarget>(width_px, height_px);
}

} // namespace render
