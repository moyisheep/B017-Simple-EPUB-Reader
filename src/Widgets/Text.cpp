// Text.cpp —— SDL3 原生 UI 层绘制：Canvas（软件光栅）/ 文本（FreeType）/ 图像。
#include "Widgets.h"
#include "SoftCanvas.h"

#include "../Platform/FreeTypeFaceApi.h"
#include "../Platform/Platform.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(__has_include)
#if __has_include(<stb_image_write.h>)
#define SR_SDLUI_HAS_STB_WRITE 1
#include <stb_image_write.h>
#endif
#endif

namespace widgets {
namespace text_detail {

struct TypefaceKey {
    std::wstring face;
    int weight = 400;
    bool italic = false;
    bool operator==(const TypefaceKey& o) const
    {
        return weight == o.weight && italic == o.italic && face == o.face;
    }
};
struct TypefaceKeyHash {
    size_t operator()(const TypefaceKey& k) const
    {
        size_t h = std::hash<std::wstring>()(k.face);
        h ^= static_cast<size_t>(k.weight) * 1315423911u;
        h ^= k.italic ? 0x9e3779b9u : 0;
        return h;
    }
};

// 界面默认字体（Font::face 为空）的族解析：按 plat::ui_font_candidates() 的顺序取
// 第一个系统真装了的族（SIMP-123：设置页「UI 字体」；未设置时 Windows 落到
// Microsoft YaHei UI，其它平台沿用系统默认 sans-serif）。结果按「候选链 + 粗斜」缓存：
// 改设置 → 候选链变 → 换键重解析，不会把旧字面复用回来。
std::string ui_default_family(bool bold, bool italic)
{
    static std::mutex mtx;
    static std::unordered_map<std::string, std::string> cache;
    const std::vector<std::string> cands = plat::ui_font_candidates();
    std::string key;
    for (const std::string& c : cands) key += c + "|";
    key += bold ? "B" : "R";
    key += italic ? "I" : "N";
    {
        std::lock_guard<std::mutex> lk(mtx);
        auto it = cache.find(key);
        if (it != cache.end()) return it->second;
    }
    const std::string fam = cands.empty() ? std::string()
                                          : ftface::resolve_system_family(cands, bold, italic);
    {
        std::lock_guard<std::mutex> lk(mtx);
        cache.emplace(key, fam);
    }
    return fam;
}

FT_Face primary_typeface(const std::wstring& face, int weight, bool italic)
{
    static std::mutex cache_mtx;
    static std::unordered_map<TypefaceKey, FT_Face, TypefaceKeyHash> cache;
    static std::uint64_t cache_gen = 0;
    const std::uint64_t gen = ftface::face_generation();
    const bool bold = weight >= 600;
    // face 为空 = 界面文字：先解析成实际存在的族名再进缓存键，否则改「UI 字体」
    // 设置后空串键会把旧字面复用回来。
    std::wstring eff = face;
    if (eff.empty()) eff = to_wide(ui_default_family(bold, italic));
    TypefaceKey key{eff, weight, italic};
    {
        std::lock_guard<std::mutex> lk(cache_mtx);
        if (cache_gen != gen) { cache.clear(); cache_gen = gen; }
        auto it = cache.find(key);
        if (it != cache.end()) return it->second;
    }
    std::string file; int idx = 0;
    FT_Face tf = nullptr;
    const std::string f8 = eff.empty() ? std::string("sans-serif") : to_utf8(eff);
    if (ftface::match_system_face(f8, bold, italic, file, idx)) tf = ftface::system_face(file, idx);
    if (!tf && ftface::match_system_face("sans-serif", bold, italic, file, idx))
        tf = ftface::system_face(file, idx);
    if (!tf) return nullptr;
    std::lock_guard<std::mutex> lk(cache_mtx);
    if (cache_gen != gen) { cache.clear(); cache_gen = gen; }
    return cache.emplace(key, tf).first->second;
}

FT_Face fallback_typeface(uint32_t cp)
{
    return ftface::fallback_face_cp(cp);
}

template <class Fn>
void for_each_run(const std::wstring& text, FT_Face primary, int weight, bool italic, const Fn& fn)
{
    const size_t n = text.size();
    if (n == 0) return;
    auto face_for = [&](uint32_t cp) -> FT_Face {
        if (primary && (cp < 0x80 || ftface::char_index(primary, cp) != 0)) return primary;
        if (FT_Face fb = fallback_typeface(cp)) return fb;
        return primary;
    };
    size_t i = 0;
    while (i < n) {
        uint32_t cp = static_cast<uint32_t>(text[i]);
        size_t adv = 1;
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < n) {
            uint32_t lo = static_cast<uint32_t>(text[i + 1]);
            if (lo >= 0xDC00 && lo <= 0xDFFF) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); adv = 2; }
        }
        FT_Face use = face_for(cp);
        std::string run8 = to_utf8(text.c_str() + i, adv);
        i += adv;
        while (i < n) {
            uint32_t c2 = static_cast<uint32_t>(text[i]);
            size_t a2 = 1;
            if (c2 >= 0xD800 && c2 <= 0xDBFF && i + 1 < n) {
                uint32_t lo = static_cast<uint32_t>(text[i + 1]);
                if (lo >= 0xDC00 && lo <= 0xDFFF) { c2 = 0x10000 + ((c2 - 0xD800) << 10) + (lo - 0xDC00); a2 = 2; }
            }
            if (face_for(c2) != use) break;
            run8 += to_utf8(text.c_str() + i, a2);
            i += a2;
        }
        fn(use, run8.c_str(), run8.size(), weight, italic);
    }
}

struct GlyphRef {
    const ftface::GlyphBitmapPtr* p = nullptr;
};

}  // namespace text_detail

using namespace text_detail;   // 本 TU 内部实现细节（原先靠匿名 namespace 的隐式 using）

std::string resolved_family(const Font& f)
{
    FT_Face tf = primary_typeface(f.face, f.weight, f.italic);
    return tf ? ftface::face_family_name(tf) : std::string();
}

// ---------------------------------------------------------------------------
// 文本测量 / 绘制（与 SdlCompatDraw 的算法一致：逐码点走字形缓存，物理分辨率栅格化）
// ---------------------------------------------------------------------------
Size measure_text(const std::wstring& text, const Font& f)
{
    if (text.empty() || f.px <= 0) return Size(0, 0);
    FT_Face primary = primary_typeface(f.face, f.weight, f.italic);
    if (!primary) return Size(0, f.px);
    static std::mutex cache_mtx;
    static std::unordered_map<std::string, float> cache;
    const ftface::FaceCacheKey fid = ftface::face_cache_key(primary);
    const std::string key = std::to_string(fid.serial) + ":" + std::to_string(fid.generation) +
                            "|" + std::to_string(f.px) + "|" + to_utf8(text);
    {
        std::lock_guard<std::mutex> lk(cache_mtx);
        auto it = cache.find(key);
        if (it != cache.end()) return Size(static_cast<int>(std::lround(it->second)), f.px);
    }
    float total = 0.0f;
    const float px = static_cast<float>(f.px);
    for_each_run(text, primary, f.weight, f.italic, [&](FT_Face tf, const char* data, size_t len, int, bool) {
        if (!tf) return;
        ftface::set_face_size(tf, px);
        size_t i = 0;
        while (i < len) {
            unsigned char c = static_cast<unsigned char>(data[i]);
            uint32_t cp = c; size_t adv = 1;
            if (c < 0x80) { cp = c; adv = 1; }
            else if ((c & 0xE0) == 0xC0 && i + 1 < len) { cp = ((c & 0x1Fu) << 6) | (data[i + 1] & 0x3Fu); adv = 2; }
            else if ((c & 0xF0) == 0xE0 && i + 2 < len) { cp = ((c & 0x0Fu) << 12) | ((data[i + 1] & 0x3Fu) << 6) | (data[i + 2] & 0x3Fu); adv = 3; }
            else if ((c & 0xF8) == 0xF0 && i + 3 < len) { cp = ((c & 0x07u) << 18) | ((data[i + 1] & 0x3Fu) << 12) | ((data[i + 2] & 0x3Fu) << 6) | (data[i + 3] & 0x3Fu); adv = 4; }
            FT_UInt gi = ftface::char_index(tf, cp);
            const ftface::GlyphBitmapPtr cg = ftface::get_glyph(tf, gi, px);
            if (cg) total += cg->advance_x;
            i += adv;
        }
    });
    {
        std::lock_guard<std::mutex> lk(cache_mtx);
        if (cache.size() > 8192) {
            auto ev_it = cache.begin();
            for (int ev = 0; ev < 2048 && ev_it != cache.end(); ++ev) ev_it = cache.erase(ev_it);
        }
        cache.emplace(key, total);
    }
    return Size(static_cast<int>(std::lround(total)), f.px);
}

void draw_text_run(SoftCanvas* canvas, const std::wstring& text, float x, float yTop,
                   const Font& f, SDL_Color colour)
{
    if (!canvas || text.empty() || f.px <= 0) return;
    FT_Face primary = primary_typeface(f.face, f.weight, f.italic);
    if (!primary) return;
    const double ds = canvas->curScale();
    const float devpx = static_cast<float>(f.px * ds);
    float ascMetric = 0.0f;
    ftface::face_line_metrics(primary, devpx, &ascMetric, nullptr);
    const double baseline = canvas->mapY(yTop) + ascMetric;
    double penX = canvas->mapX(x);
    for_each_run(text, primary, f.weight, f.italic, [&](FT_Face tf, const char* data, size_t len, int, bool) {
        if (!tf) return;
        size_t i = 0;
        while (i < len) {
            unsigned char c = static_cast<unsigned char>(data[i]);
            uint32_t cp = c; size_t adv = 1;
            if (c < 0x80) { cp = c; adv = 1; }
            else if ((c & 0xE0) == 0xC0 && i + 1 < len) { cp = ((c & 0x1Fu) << 6) | (data[i + 1] & 0x3Fu); adv = 2; }
            else if ((c & 0xF0) == 0xE0 && i + 2 < len) { cp = ((c & 0x0Fu) << 12) | ((data[i + 1] & 0x3Fu) << 6) | (data[i + 2] & 0x3Fu); adv = 3; }
            else if ((c & 0xF8) == 0xF0 && i + 3 < len) { cp = ((c & 0x07u) << 18) | ((data[i + 1] & 0x3Fu) << 12) | ((data[i + 2] & 0x3Fu) << 6) | (data[i + 3] & 0x3Fu); adv = 4; }
            FT_UInt gi = ftface::char_index(tf, cp);
            const ftface::GlyphBitmapPtr cg = ftface::get_glyph(tf, gi, devpx);
            if (cg && cg->valid) {
                canvas->blendCoverage(cg->bitmap.data(), cg->width, cg->rows, cg->pitch,
                                      static_cast<int>(std::lround(penX)) + cg->bitmap_left,
                                      static_cast<int>(std::lround(baseline)) - cg->bitmap_top, colour);
            }
            if (cg) penX += cg->advance_x;
            i += adv;
        }
    });
}

void draw_text_rot90_run(SoftCanvas* canvas, const std::wstring& text, float x, float yTop,
                         const Font& f, SDL_Color colour)
{
    if (!canvas || text.empty() || f.px <= 0) return;
    FT_Face primary = primary_typeface(f.face, f.weight, f.italic);
    if (!primary) return;
    const double ds = canvas->curScale();
    const float devpx = static_cast<float>(f.px * ds);
    float ascMetric = 0.0f;
    ftface::face_line_metrics(primary, devpx, &ascMetric, nullptr);
    const double originX = canvas->mapX(x) + ascMetric;
    double penY = canvas->mapY(yTop);
    for_each_run(text, primary, f.weight, f.italic, [&](FT_Face tf, const char* data, size_t len, int, bool) {
        if (!tf) return;
        size_t i = 0;
        while (i < len) {
            unsigned char c = static_cast<unsigned char>(data[i]);
            uint32_t cp = c; size_t adv = 1;
            if (c < 0x80) { cp = c; adv = 1; }
            else if ((c & 0xE0) == 0xC0 && i + 1 < len) { cp = ((c & 0x1Fu) << 6) | (data[i + 1] & 0x3Fu); adv = 2; }
            else if ((c & 0xF0) == 0xE0 && i + 2 < len) { cp = ((c & 0x0Fu) << 12) | ((data[i + 1] & 0x3Fu) << 6) | (data[i + 2] & 0x3Fu); adv = 3; }
            else if ((c & 0xF8) == 0xF0 && i + 3 < len) { cp = ((c & 0x07u) << 18) | ((data[i + 1] & 0x3Fu) << 12) | ((data[i + 2] & 0x3Fu) << 6) | (data[i + 3] & 0x3Fu); adv = 4; }
            FT_UInt gi = ftface::char_index(tf, cp);
            const ftface::GlyphBitmapPtr cg = ftface::get_glyph(tf, gi, devpx);
            if (cg && cg->valid) {
                canvas->blendCoverageRot90(cg->bitmap.data(), cg->width, cg->rows, cg->pitch,
                                           static_cast<int>(std::lround(originX + cg->bitmap_top)),
                                           static_cast<int>(std::lround(penY)) + cg->bitmap_left, colour);
            }
            if (cg) penY += cg->advance_x;
            i += adv;
        }
    });
}

int text_height(const Font& f)
{
    if (f.px <= 0) return 0;
    FT_Face tf = primary_typeface(f.face, f.weight, f.italic);
    if (!tf) return static_cast<int>(f.px * 1.2f);
    float asc = 0.0f, desc = 0.0f;
    if (!ftface::face_line_metrics(tf, static_cast<float>(f.px), &asc, &desc))
        return static_cast<int>(f.px * 1.2f);
    return static_cast<int>(asc - desc);
}

// ---------------------------------------------------------------------------
// Canvas
// ---------------------------------------------------------------------------
struct Canvas::Impl {
    SoftCanvas soft;
    double scale = 1.0;
    SDL_Color pen{0, 0, 0, 255};
    int pen_w = 1;
    SDL_Color brush{0, 0, 0, 255};
    Font font;
    SDL_Color text_fg{0, 0, 0, 255};
    explicit Impl(int w, int h) : soft(w, h) {}
};

Canvas::Canvas(SDL_Surface* target, double scale) : impl_(new Impl(target ? target->w : 1,
                                                                    target ? target->h : 1))
{
    impl_->scale = scale;
    impl_->soft.scale(scale);
}

Canvas::~Canvas() = default;

void Canvas::set_pen(Color c, int width) { impl_->pen = c; impl_->pen_w = std::max(1, width); }
void Canvas::set_brush(Color c) { impl_->brush = c; }
void Canvas::set_font(const Font& f) { impl_->font = f; }
void Canvas::set_text_color(Color c) { impl_->text_fg = c; }
void Canvas::clear(Color c) { impl_->soft.drawPaint(c); }

void Canvas::fill_rect(Rect r)
{
    impl_->soft.fillRect(r.x, r.y, r.w, r.h, impl_->brush);
}

void Canvas::stroke_rect(Rect r)
{
    impl_->soft.strokeRect(r.x, r.y, r.w, r.h, impl_->pen_w, impl_->pen);
}

void Canvas::fill_round(Rect r, double radius)
{
    impl_->soft.fillRRect(r.x, r.y, r.w, r.h, radius, impl_->brush);
}

void Canvas::stroke_round(Rect r, double radius)
{
    impl_->soft.strokeRRect(r.x, r.y, r.w, r.h, radius, impl_->pen_w, impl_->pen);
}

void Canvas::line(int x1, int y1, int x2, int y2)
{
    impl_->soft.line(x1, y1, x2, y2, impl_->pen_w, impl_->pen);
}

void Canvas::circle(int cx, int cy, int r)
{
    impl_->soft.fillCircle(cx, cy, r, impl_->brush);
}

void Canvas::circle_stroke(int cx, int cy, int r, int width)
{
    impl_->soft.strokeCircle(cx, cy, r, width, impl_->pen);
}

void Canvas::draw_text(const std::wstring& text, int x, int y)
{
    draw_text_run(&impl_->soft, text, static_cast<float>(x), static_cast<float>(y),
                  impl_->font, impl_->text_fg);
}

void Canvas::draw_text_rot90(const std::wstring& text, int x, int y)
{
    draw_text_rot90_run(&impl_->soft, text, static_cast<float>(x), static_cast<float>(y),
                        impl_->font, impl_->text_fg);
}

Size Canvas::measure_text(const std::wstring& text) const
{
    return widgets::measure_text(text, impl_->font);
}

void Canvas::present(SDL_Surface* dst)
{
    if (!dst || !dst->pixels) return;
    const int w = std::min(dst->w, impl_->soft.width());
    const int h = std::min(dst->h, impl_->soft.height());
    if (w <= 0 || h <= 0) return;
    SDL_ConvertPixels(w, h, SDL_PIXELFORMAT_RGBA32, impl_->soft.pixels(), impl_->soft.width() * 4,
                      dst->format, dst->pixels, dst->pitch);
}

Size Canvas::measure_ink(const std::wstring& text) const
{
    const Size adv = measure_text(text);
    if (text.empty() || adv.x <= 0 || adv.y <= 0) return Size(0, adv.y);
    SoftCanvas tmp(adv.x + 4, adv.y + 4);
    draw_text_run(&tmp, text, 0.0f, 0.0f, impl_->font, SDL_Color{0, 0, 0, 255});
    const std::uint8_t* px = tmp.pixels();
    const int w = tmp.width();
    const int h = tmp.height();
    int left = w;
    int right = -1;
    for (int x = 0; x < w; ++x) {
        bool ink = false;
        for (int y = 0; y < h; ++y) {
            if (px[(static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4 + 3] > 0) {
                ink = true;
                break;
            }
        }
        if (ink) {
            if (x < left) left = x;
            right = x;
        }
    }
    if (right < 0) return Size(0, adv.y);
    return Size(right - left + 1, adv.y);
}

void Canvas::set_clip(Rect r)
{
    impl_->soft.save();
    impl_->soft.clipRect(r.x, r.y, r.w, r.h);
}

void Canvas::clear_clip() { impl_->soft.restore(); }

void Canvas::translate(double dx, double dy) { impl_->soft.translate(dx, dy); }

void Canvas::draw_bitmap(const Bitmap& bmp, int x, int y, bool use_mask)
{
    (void)use_mask;
    if (!bmp.ok()) return;
    impl_->soft.blitRGBA(bmp.rgba(), bmp.width(), bmp.height(), x, y);
}

void Canvas::draw_bitmap_device(const Bitmap& bmp, int x, int y)
{
    if (!bmp.ok()) return;
    const int px = static_cast<int>(std::lround(impl_->soft.mapX(x)));
    const int py = static_cast<int>(std::lround(impl_->soft.mapY(y)));
    impl_->soft.blitDevice(bmp.rgba(), bmp.width(), bmp.height(), px, py, false);
}

void Canvas::blit_from(Canvas& src, int x, int y, int w, int h, int sx, int sy)
{
    (void)src; (void)x; (void)y; (void)w; (void)h; (void)sx; (void)sy;
}

// ---------------------------------------------------------------------------
// Image / Bitmap
// ---------------------------------------------------------------------------
Image::Image(int w, int h) : w_(w), h_(h), rgb_(static_cast<size_t>(std::max(0, w)) * std::max(0, h) * 3, 0)
{
}

void Image::ensure_alpha()
{
    if (!alpha_.empty() || !ok()) return;
    alpha_.assign(static_cast<size_t>(w_) * static_cast<size_t>(h_), 255);
}

bool Image::save_png(const std::string& path) const
{
#if defined(SR_SDLUI_HAS_STB_WRITE)
    if (!ok()) return false;
    return stbi_write_png(path.c_str(), w_, h_, 3, rgb_.data(), w_ * 3) != 0;
#else
    (void)path;
    return false;
#endif
}

Bitmap::Bitmap(int w, int h)
    : w_(w), h_(h), px_(static_cast<size_t>(std::max(0, w)) * std::max(0, h) * 4, 0)
{
}

Bitmap::Bitmap(const Image& img) : w_(img.width()), h_(img.height())
{
    if (!img.ok()) return;
    px_.assign(static_cast<size_t>(w_) * static_cast<size_t>(h_) * 4, 255);
    for (int i = 0; i < w_ * h_; ++i) {
        px_[static_cast<size_t>(i) * 4 + 0] = img.data()[static_cast<size_t>(i) * 3 + 0];
        px_[static_cast<size_t>(i) * 4 + 1] = img.data()[static_cast<size_t>(i) * 3 + 1];
        px_[static_cast<size_t>(i) * 4 + 2] = img.data()[static_cast<size_t>(i) * 3 + 2];
        px_[static_cast<size_t>(i) * 4 + 3] = img.alpha() ? img.alpha()[i] : 255;
    }
}

Image Bitmap::to_image() const
{
    Image out(w_, h_);
    if (!ok() || !out.ok()) return out;
    for (int i = 0; i < w_ * h_; ++i) {
        out.data()[static_cast<size_t>(i) * 3 + 0] = px_[static_cast<size_t>(i) * 4 + 0];
        out.data()[static_cast<size_t>(i) * 3 + 1] = px_[static_cast<size_t>(i) * 4 + 1];
        out.data()[static_cast<size_t>(i) * 3 + 2] = px_[static_cast<size_t>(i) * 4 + 2];
    }
    return out;
}

}  // namespace widgets
