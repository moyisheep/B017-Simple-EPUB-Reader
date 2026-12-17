// SdlCompatDraw.cpp —— wxDC / wxGraphicsContext / 字体度量 / 图像与位图编解码。
#include "sr_internal.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "include/core/SkCanvas.h"
#include "include/core/SkBlendMode.h"
#include "include/core/SkColor.h"
#include "include/core/SkData.h"
#include "include/core/SkFont.h"
#include "include/core/SkFontMetrics.h"
#include "include/core/SkFontMgr.h"
#include "include/core/SkFontStyle.h"
#include "include/core/SkImage.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPath.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkPoint.h"
#include "include/core/SkRect.h"
#include "include/core/SkRRect.h"
#include "include/core/SkStream.h"
#include "include/core/SkSurface.h"
#include "include/encode/SkPngEncoder.h"

#if defined(_WIN32)
#include "include/ports/SkTypeface_win.h"
#else
#include "include/ports/SkFontMgr_fontconfig.h"
#endif
#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86)
#include <immintrin.h>
#define SR_HAS_X86_SIMD 1
#endif
#include <chrono>
#include <cstdlib>

namespace {

const sk_sp<SkFontMgr>& sr_font_mgr()
{
    static const sk_sp<SkFontMgr> mgr = []() -> sk_sp<SkFontMgr> {
#if defined(_WIN32)
        return SkFontMgr_New_DirectWrite();
#else
        return SkFontMgr_New_FontConfig(nullptr);
#endif
    }();
    return mgr;
}

struct TypefaceKey {
    std::wstring face;
    int weight = 400;
    bool italic = false;
    bool operator==(const TypefaceKey& o) const {
        return weight == o.weight && italic == o.italic && face == o.face;
    }
};
struct TypefaceKeyHash {
    size_t operator()(const TypefaceKey& k) const {
        size_t h = std::hash<std::wstring>()(k.face);
        h ^= static_cast<size_t>(k.weight) * 1315423911u;
        h ^= k.italic ? 0x9e3779b9u : 0;
        return h;
    }
};

sk_sp<SkTypeface> sr_primary_typeface(const std::wstring& face, int weight, bool italic)
{
    static std::unordered_map<TypefaceKey, sk_sp<SkTypeface>, TypefaceKeyHash> cache;
    TypefaceKey key{face, weight, italic};
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    SkFontStyle style(weight, SkFontStyle::kNormal_Width,
                      italic ? SkFontStyle::kItalic_Slant : SkFontStyle::kUpright_Slant);
    sk_sp<SkTypeface> tf;
    if (!face.empty()) {
        const std::string f8 = sr_wide_to_utf8(face);
        tf = sr_font_mgr()->matchFamilyStyle(f8.c_str(), style);
    }
    if (!tf) tf = sr_font_mgr()->matchFamilyStyle(nullptr, style);
    if (!tf) tf = sr_font_mgr()->legacyMakeTypeface(nullptr, style);
    cache[key] = tf;
    return tf;
}

struct FallbackKey {
    uint32_t cp = 0;
    int weight = 400;
    bool italic = false;
    bool operator==(const FallbackKey& o) const {
        return cp == o.cp && weight == o.weight && italic == o.italic;
    }
};
struct FallbackKeyHash {
    size_t operator()(const FallbackKey& k) const {
        return static_cast<size_t>(k.cp) * 2654435761u ^ (static_cast<size_t>(k.weight) << 8) ^
               (k.italic ? 0x55u : 0);
    }
};

sk_sp<SkTypeface> sr_fallback_typeface(uint32_t cp, int weight, bool italic)
{
    static std::unordered_map<FallbackKey, sk_sp<SkTypeface>, FallbackKeyHash> cache;
    FallbackKey key{cp, weight, italic};
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    SkFontStyle style(weight, SkFontStyle::kNormal_Width,
                      italic ? SkFontStyle::kItalic_Slant : SkFontStyle::kUpright_Slant);
    sk_sp<SkTypeface> tf = sr_font_mgr()->matchFamilyStyleCharacter(
        nullptr, style, nullptr, 0, static_cast<SkUnichar>(cp));
    cache[key] = tf;
    return tf;
}

inline float sr_font_px(const wxFont& f)
{
    if (f.px_ > 0) return static_cast<float>(f.px_);
    return static_cast<float>(f.pt_ * 96.0 / 72.0);
}

inline SkColor sr_skcolor(const wxColour& c)
{
    return SkColorSetARGB(c.Alpha(), c.Red(), c.Green(), c.Blue());
}

// 遍历文本：按主字体/回退字体分段，调用 fn(typeface, utf8_run, utf8_len)
template <class Fn>
void sr_for_each_run(const std::wstring& text, sk_sp<SkTypeface> primary, int weight, bool italic,
                     const Fn& fn)
{
    const size_t n = text.size();
    if (n == 0) return;
    size_t i = 0;
    while (i < n) {
        uint32_t cp = static_cast<uint32_t>(text[i]);
        size_t adv = 1;
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < n) {
            uint32_t lo = static_cast<uint32_t>(text[i + 1]);
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                adv = 2;
            }
        }
        sk_sp<SkTypeface> use = primary;
        if (primary && cp >= 0x80 && primary->unicharToGlyph(static_cast<SkUnichar>(cp)) == 0) {
            if (sk_sp<SkTypeface> fb = sr_fallback_typeface(cp, weight, italic)) use = fb;
        }
        // 收集同一 typeface 的连续字符
        std::string run8;
        run8.reserve(adv * 3);
        run8.append(sr_wide_to_utf8(text.c_str() + i, adv));
        i += adv;
        while (i < n) {
            uint32_t c2 = static_cast<uint32_t>(text[i]);
            size_t a2 = 1;
            if (c2 >= 0xD800 && c2 <= 0xDBFF && i + 1 < n) {
                uint32_t lo = static_cast<uint32_t>(text[i + 1]);
                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                    c2 = 0x10000 + ((c2 - 0xD800) << 10) + (lo - 0xDC00);
                    a2 = 2;
                }
            }
            sk_sp<SkTypeface> use2 = primary;
            if (primary && c2 >= 0x80 && primary->unicharToGlyph(static_cast<SkUnichar>(c2)) == 0) {
                if (sk_sp<SkTypeface> fb = sr_fallback_typeface(c2, weight, italic)) use2 = fb;
            }
            if (use2 != use) break;
            run8.append(sr_wide_to_utf8(text.c_str() + i, a2));
            i += a2;
        }
        fn(use, run8.c_str(), run8.size());
    }
}

float sr_measure_text(const std::wstring& text, const wxFont& f)
{
    const float px = sr_font_px(f);
    if (px <= 0.0f || text.empty()) return 0.0f;
    sk_sp<SkTypeface> primary = sr_primary_typeface(f.face_, f.weight_, f.italic_);
    float total = 0.0f;
    sr_for_each_run(text, primary, f.weight_, f.italic_,
                    [&](const sk_sp<SkTypeface>& tf, const char* data, size_t len) {
        SkFont font(tf, px);
        font.setEdging(SkFont::Edging::kAntiAlias);
        font.setSubpixel(true);
        total += font.measureText(data, len, SkTextEncoding::kUTF8);
    });
    return total;
}

void sr_draw_text(SkCanvas* canvas, const std::wstring& text, float x, float yTop,
                  const wxFont& f, const wxColour& colour)
{
    if (!canvas || text.empty()) return;
    const float px = sr_font_px(f);
    if (px <= 0.0f) return;
    sk_sp<SkTypeface> primary = sr_primary_typeface(f.face_, f.weight_, f.italic_);
    SkFont baseFont(primary, px);
    SkFontMetrics fm{};
    baseFont.getMetrics(&fm);
    const float baseline = yTop - fm.fAscent;
    const float startX = x;
    float penX = startX;
    SkPaint paint;
    paint.setAntiAlias(true);
    paint.setColor(sr_skcolor(colour));
    sr_for_each_run(text, primary, f.weight_, f.italic_,
                    [&](const sk_sp<SkTypeface>& tf, const char* data, size_t len) {
        SkFont font(tf, px);
        font.setEdging(SkFont::Edging::kAntiAlias);
        font.setSubpixel(true);
        canvas->drawString(data, penX, baseline, font, paint);
        penX += font.measureText(data, len, SkTextEncoding::kUTF8);
    });
}

float sr_text_height(const wxFont& f)
{
    const float px = sr_font_px(f);
    if (px <= 0.0f) return 0.0f;
    sk_sp<SkTypeface> tf = sr_primary_typeface(f.face_, f.weight_, f.italic_);
    SkFont font(tf, px);
    SkFontMetrics fm{};
    font.getMetrics(&fm);
    return fm.fDescent - fm.fAscent;
}

struct FontMetricsInfo {
    float ascent = 0;
    float descent = 0;
    float height = 0;
};

sk_sp<SkImage> sr_image_from_rgba(const unsigned char* rgba, int w, int h)
{
    if (!rgba || w <= 0 || h <= 0) return nullptr;
    const size_t bytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4;
    std::vector<unsigned char> pm(bytes);
    for (size_t i = 0; i + 3 < bytes; i += 4) {
        const unsigned int a = rgba[i + 3];
        pm[i + 0] = static_cast<unsigned char>((rgba[i + 0] * a + 127) / 255);
        pm[i + 1] = static_cast<unsigned char>((rgba[i + 1] * a + 127) / 255);
        pm[i + 2] = static_cast<unsigned char>((rgba[i + 2] * a + 127) / 255);
        pm[i + 3] = static_cast<unsigned char>(a);
    }
    const SkImageInfo info = SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
    return SkImages::RasterFromPixmapCopy(SkPixmap(info, pm.data(), info.minRowBytes()));
}

sk_sp<SkImage> sr_image_from_pixels(const unsigned char* rgba_premul, int w, int h)
{
    if (!rgba_premul || w <= 0 || h <= 0) return nullptr;
    const SkImageInfo info = SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
    return SkImages::RasterFromPixmapCopy(SkPixmap(info, rgba_premul, info.minRowBytes()));
}

bool sr_write_png_rgba(const wxString& name, const unsigned char* rgba, int w, int h)
{
    if (!rgba || w <= 0 || h <= 0) return false;
    std::vector<unsigned char> pm(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    for (size_t i = 0; i + 3 < pm.size(); i += 4) {
        const unsigned int a = rgba[i + 3];
        pm[i + 0] = static_cast<unsigned char>((rgba[i + 0] * a + 127) / 255);
        pm[i + 1] = static_cast<unsigned char>((rgba[i + 1] * a + 127) / 255);
        pm[i + 2] = static_cast<unsigned char>((rgba[i + 2] * a + 127) / 255);
        pm[i + 3] = static_cast<unsigned char>(a);
    }
    const SkImageInfo info = SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
    SkDynamicMemoryWStream stream;
    SkPngEncoder::Options opts;
    if (!SkPngEncoder::Encode(&stream, SkPixmap(info, pm.data(), info.minRowBytes()), opts))
        return false;
    sk_sp<SkData> encoded = stream.detachAsData();
    if (!encoded || encoded->size() == 0) return false;
    std::ofstream ofs(std::filesystem::path(name.wstr()), std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(reinterpret_cast<const char*>(encoded->data()),
              static_cast<std::streamsize>(encoded->size()));
    return static_cast<bool>(ofs);
}

} // namespace

// ---------------------------------------------------------------------------
// wxGraphicsPath
// ---------------------------------------------------------------------------
struct wxGraphicsPath::Data {
    SkPath path;
};

wxGraphicsPath::wxGraphicsPath() {}
void wxGraphicsPath::MoveToPoint(double x, double y)
{
    if (!d_) d_ = std::make_shared<Data>();
    d_->path.moveTo(static_cast<SkScalar>(x), static_cast<SkScalar>(y));
}
void wxGraphicsPath::AddLineToPoint(double x, double y)
{
    if (!d_) d_ = std::make_shared<Data>();
    d_->path.lineTo(static_cast<SkScalar>(x), static_cast<SkScalar>(y));
}
void wxGraphicsPath::CloseSubpath()
{
    if (d_) d_->path.close();
}

// ---------------------------------------------------------------------------
// wxDC 内部数据
// ---------------------------------------------------------------------------
struct wxDC::Data {
    SkCanvas* canvas = nullptr;      // 借用（paint ctx）或 surface 的 canvas
    sk_sp<SkSurface> surface;        // 自有离屏表面
    double scale = 1.0;
    wxWindow* deferredWin = nullptr; // 需要在首次绘制时离屏渲染的窗口
    int clipDepth = 0;
    wxPen pen;
    wxBrush brush;
    wxFont font;
    wxColour textFg;
    wxColour textBg;
    wxBrush background;
    bool hasCanvas() const { return canvas != nullptr; }
};

static SkCanvas* dc_ensure_canvas(wxDC& dc);

void sr_render_deferred_window(wxDC::Data* d);

wxDC::wxDC() : d_(new Data())
{
    d_->pen = wxPen(wxColour(0, 0, 0), 1, wxPENSTYLE_SOLID);
    d_->brush = wxBrush(wxColour(0, 0, 0), wxBRUSHSTYLE_SOLID);
    d_->font = wxSystemSettings::GetFont(wxSYS_DEFAULT_GUI_FONT);
    d_->textFg = wxColour(0, 0, 0);
    d_->textBg = wxColour(255, 255, 255);
    d_->background = wxBrush(wxColour(255, 255, 255), wxBRUSHSTYLE_SOLID);
}

wxDC::~wxDC()
{
    if (d_) {
        if (d_->canvas) {
            while (d_->clipDepth > 0) {
                d_->canvas->restore();
                --d_->clipDepth;
            }
        }
        delete d_;
        d_ = nullptr;
    }
}

static void dc_restore_clips(wxDC::Data* d)
{
    if (!d || !d->canvas) return;
    while (d->clipDepth > 0) {
        d->canvas->restore();
        --d->clipDepth;
    }
}

static SkCanvas* dc_ensure_canvas(wxDC& dc)
{
    if (!dc.d_) return nullptr;
    if (dc.d_->canvas) return dc.d_->canvas;
    if (dc.d_->deferredWin) sr_render_deferred_window(dc.d_);
    return dc.d_->canvas;
}

void wxDC::SetPen(const wxPen& pen) { if (d_) d_->pen = pen; }
void wxDC::SetBrush(const wxBrush& brush) { if (d_) d_->brush = brush; }
void wxDC::SetFont(const wxFont& font) { if (d_) d_->font = font; }
void wxDC::SetTextForeground(const wxColour& c) { if (d_) d_->textFg = c; }
void wxDC::SetTextBackground(const wxColour& c) { if (d_) d_->textBg = c; }
void wxDC::SetBackground(const wxBrush& b) { if (d_) d_->background = b; }
void wxDC::SetBackgroundMode(int) {}
const wxPen& wxDC::GetPen() const { return d_->pen; }
const wxBrush& wxDC::GetBrush() const { return d_->brush; }
const wxFont& wxDC::GetFont() const { return d_->font; }
const wxColour& wxDC::GetTextForeground() const { return d_->textFg; }
const wxColour& wxDC::GetTextBackground() const { return d_->textBg; }

void wxDC::Clear()
{
    SkCanvas* c = dc_ensure_canvas(*this);
    if (!c || !d_) return;
    if (d_->background.IsTransparent()) return;
    SkPaint p;
    p.setColor(sr_skcolor(d_->background.GetColour()));
    c->drawPaint(p);
}

static void dc_fill_and_stroke(wxDC::Data* d, const SkPath& path)
{
    SkCanvas* c = d->canvas;
    if (!c) return;
    if (!d->brush.IsTransparent()) {
        SkPaint p;
        p.setAntiAlias(true);
        p.setStyle(SkPaint::kFill_Style);
        p.setColor(sr_skcolor(d->brush.GetColour()));
        c->drawPath(path, p);
    }
    if (!d->pen.IsTransparent()) {
        SkPaint p;
        p.setAntiAlias(true);
        p.setStyle(SkPaint::kStroke_Style);
        p.setColor(sr_skcolor(d->pen.GetColour()));
        p.setStrokeWidth(static_cast<SkScalar>(std::max(1, d->pen.GetWidth())));
        p.setStrokeJoin(SkPaint::kMiter_Join);
        c->drawPath(path, p);
    }
}

void wxDC::DrawRectangle(int x, int y, int w, int h)
{
    SkCanvas* c = dc_ensure_canvas(*this);
    if (!c) return;
    SkRect r = SkRect::MakeXYWH(static_cast<SkScalar>(x), static_cast<SkScalar>(y),
                                static_cast<SkScalar>(w), static_cast<SkScalar>(h));
    if (!d_->brush.IsTransparent()) {
        SkPaint p;
        p.setAntiAlias(false);
        p.setStyle(SkPaint::kFill_Style);
        p.setColor(sr_skcolor(d_->brush.GetColour()));
        c->drawRect(r, p);
    }
    if (!d_->pen.IsTransparent()) {
        const double pw = std::max(1, d_->pen.GetWidth());
        const double off = pw / 2.0;
        SkRect sr = SkRect::MakeXYWH(x + off, y + off,
                                     std::max(0.0, w - pw), std::max(0.0, h - pw));
        SkPaint p;
        p.setAntiAlias(false);
        p.setStyle(SkPaint::kStroke_Style);
        p.setColor(sr_skcolor(d_->pen.GetColour()));
        p.setStrokeWidth(static_cast<SkScalar>(pw));
        c->drawRect(sr, p);
    }
}

void wxDC::DrawRoundedRectangle(int x, int y, int w, int h, double radius)
{
    SkCanvas* c = dc_ensure_canvas(*this);
    if (!c) return;
    auto rr = SkRRect::MakeRectXY(SkRect::MakeXYWH(x, y, w, h),
                                  static_cast<SkScalar>(radius), static_cast<SkScalar>(radius));
    if (!d_->brush.IsTransparent()) {
        SkPaint p;
        p.setAntiAlias(true);
        p.setStyle(SkPaint::kFill_Style);
        p.setColor(sr_skcolor(d_->brush.GetColour()));
        c->drawRRect(rr, p);
    }
    if (!d_->pen.IsTransparent()) {
        SkPaint p;
        p.setAntiAlias(true);
        p.setStyle(SkPaint::kStroke_Style);
        p.setColor(sr_skcolor(d_->pen.GetColour()));
        p.setStrokeWidth(static_cast<SkScalar>(std::max(1, d_->pen.GetWidth())));
        c->drawRRect(rr, p);
    }
}

void wxDC::DrawLine(int x1, int y1, int x2, int y2)
{
    SkCanvas* c = dc_ensure_canvas(*this);
    if (!c || d_->pen.IsTransparent()) return;
    SkPaint p;
    p.setAntiAlias(true);
    p.setStyle(SkPaint::kStroke_Style);
    p.setColor(sr_skcolor(d_->pen.GetColour()));
    p.setStrokeWidth(static_cast<SkScalar>(std::max(1, d_->pen.GetWidth())));
    c->drawLine(static_cast<SkScalar>(x1), static_cast<SkScalar>(y1),
                static_cast<SkScalar>(x2), static_cast<SkScalar>(y2), p);
}

void wxDC::DrawCircle(int x, int y, int radius)
{
    SkCanvas* c = dc_ensure_canvas(*this);
    if (!c) return;
    if (!d_->brush.IsTransparent()) {
        SkPaint p;
        p.setAntiAlias(true);
        p.setStyle(SkPaint::kFill_Style);
        p.setColor(sr_skcolor(d_->brush.GetColour()));
        c->drawCircle(x, y, radius, p);
    }
    if (!d_->pen.IsTransparent()) {
        SkPaint p;
        p.setAntiAlias(true);
        p.setStyle(SkPaint::kStroke_Style);
        p.setColor(sr_skcolor(d_->pen.GetColour()));
        p.setStrokeWidth(static_cast<SkScalar>(std::max(1, d_->pen.GetWidth())));
        c->drawCircle(x, y, radius, p);
    }
}

void wxDC::DrawEllipse(int x, int y, int w, int h)
{
    SkCanvas* c = dc_ensure_canvas(*this);
    if (!c) return;
    SkRect r = SkRect::MakeXYWH(x, y, w, h);
    if (!d_->brush.IsTransparent()) {
        SkPaint p;
        p.setAntiAlias(true);
        p.setStyle(SkPaint::kFill_Style);
        p.setColor(sr_skcolor(d_->brush.GetColour()));
        c->drawOval(r, p);
    }
    if (!d_->pen.IsTransparent()) {
        SkPaint p;
        p.setAntiAlias(true);
        p.setStyle(SkPaint::kStroke_Style);
        p.setColor(sr_skcolor(d_->pen.GetColour()));
        p.setStrokeWidth(static_cast<SkScalar>(std::max(1, d_->pen.GetWidth())));
        c->drawOval(r, p);
    }
}

void wxDC::DrawPolygon(int n, const wxPoint* pts, int fillStyle)
{
    if (!pts || n <= 0) return;
    DrawPolygon(static_cast<size_t>(n), pts, 0, 0, fillStyle);
}

void wxDC::DrawPolygon(size_t n, const wxPoint* pts, int xoffset, int yoffset, int fillStyle)
{
    SkCanvas* c = dc_ensure_canvas(*this);
    if (!c || !pts || n == 0) return;
    SkPath path;
    path.setFillType(fillStyle == wxWINDING_RULE ? SkPathFillType::kWinding
                                                 : SkPathFillType::kEvenOdd);
    path.moveTo(static_cast<SkScalar>(pts[0].x + xoffset),
                static_cast<SkScalar>(pts[0].y + yoffset));
    for (size_t i = 1; i < n; ++i)
        path.lineTo(static_cast<SkScalar>(pts[i].x + xoffset),
                    static_cast<SkScalar>(pts[i].y + yoffset));
    path.close();
    dc_fill_and_stroke(d_, path);
}

void wxDC::DrawText(const wxString& text, int x, int y)
{
    SkCanvas* c = dc_ensure_canvas(*this);
    if (!c) return;
    sr_draw_text(c, text.wstr(), static_cast<float>(x), static_cast<float>(y),
                 d_->font, d_->textFg);
}

void wxDC::DrawBitmap(const wxBitmap& bmp, int x, int y, bool useMask)
{
    (void)useMask;
    const bool dbTrace = std::getenv("SR_PAINT_TRACE") != nullptr;
    const auto dbT0 = std::chrono::steady_clock::now();
    SkCanvas* c = dc_ensure_canvas(*this);
    if (!c || !bmp.IsOk()) return;
    const int w = bmp.GetWidth(), h = bmp.GetHeight();
    const unsigned char* data = bmp.sr_data();
    if (!data) return;
    sk_sp<SkImage> img;
    if (bmp.GetDepth() == 32) {
        img = sr_image_from_rgba(data, w, h);
    } else {
        // 24 位 RGB 位图 alpha 恒 255（不透明）：单遍直构 RGBA，跳过 sr_image_from_rgba
        // 的逐像素 premul 乘除（a==255 时 premul==straight，纯浪费）；用所有权转移
        // 替代 RasterFromPixmapCopy 再省一次整幅拷贝。滚动落屏每帧走此路径，是 60fps 关键。
        const size_t n = static_cast<size_t>(w) * h;
        // 复用静态 RGBA 缓冲：避免每帧 new 4.4MB（零初始化+堆分配实测 1.6-8.4ms 波动）。
        // SkImage 仅在本函数内同步 drawImageRect 消费（光栅立即执行），故引用静态缓冲、
        // 释放回调置空即可，无需拷贝/转移所有权。DrawBitmap 仅 UI 线程调用。
        static unsigned char* s_rgba = nullptr;
        static size_t s_cap = 0;
        const size_t need = n * 4;
        if (need > s_cap) {
            delete[] s_rgba;
            s_rgba = new unsigned char[need];   // POD 默认初始化，不清零
            s_cap = need;
        }
        unsigned char* dst = s_rgba;
        size_t i = 0;
#if SR_HAS_X86_SIMD
        // SSSE3：每指令展开 4 像素 RGB→RGBA（alpha=255）。逐字节循环在 1.1M 像素
        // 下约 4ms，是滚动落屏的主要开销；向量化后降到 ~0.5ms。i+6<=n 保证 16 字节
        // 读取不越界（每组读 16 字节但只用前 12）。
        const __m128i sh = _mm_setr_epi8(0,1,2,-128, 3,4,5,-128, 6,7,8,-128, 9,10,11,-128);
        const __m128i alpha = _mm_set1_epi32(static_cast<int>(0xFF000000u));
        for (; i + 6 <= n; i += 4) {
            const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i * 3));
            __m128i o = _mm_shuffle_epi8(v, sh);
            o = _mm_or_si128(o, alpha);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i * 4), o);
        }
#endif
        for (; i < n; ++i) {
            dst[i * 4 + 0] = data[i * 3 + 0];
            dst[i * 4 + 1] = data[i * 3 + 1];
            dst[i * 4 + 2] = data[i * 3 + 2];
            dst[i * 4 + 3] = 255;
        }
        const SkImageInfo info = SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kOpaque_SkAlphaType);
        img = SkImages::RasterFromPixmap(
            SkPixmap(info, dst, info.minRowBytes()),
            [](const void*, void*) {}, nullptr);
    }
    if (!img) return;
    const auto dbT1 = std::chrono::steady_clock::now();
    // wx 语义：带 scale 的窗口 DC 上，位图逻辑尺寸 = 像素尺寸 / dcScale
    //（present_display_frame 的 w_phys×h_phys 位图正好铺满逻辑 w×h 客户区）；
    // 内存 DC（scale=1）按像素 1:1。
    const float s = d_->scale > 0 ? static_cast<float>(d_->scale) : 1.0f;
    if (s > 1.001f || s < 0.999f) {
        SkPaint p;
        p.setBlendMode(SkBlendMode::kSrc);
        // 位图像素尺寸=w×h，逻辑目标=(w/s,h/s)，设备目标恰为 w×h（1:1）。复位矩阵
        // 按设备坐标整数直拷，避免 Skia 在 1.25 缩放矩阵下走逐像素采样（整帧 ~4-10ms
        // → ~1ms）。clip 已存于设备空间，resetMatrix 不影响裁剪。
        c->save();
        c->resetMatrix();
        c->drawImageRect(img, SkRect::MakeWH(static_cast<SkScalar>(w), static_cast<SkScalar>(h)),
                         SkRect::MakeXYWH(static_cast<SkScalar>(x) * s, static_cast<SkScalar>(y) * s,
                                          static_cast<SkScalar>(w), static_cast<SkScalar>(h)),
                         SkSamplingOptions(SkFilterMode::kNearest), &p,
                         SkCanvas::kStrict_SrcRectConstraint);
        c->restore();
    } else {
        SkPaint p;
        p.setBlendMode(SkBlendMode::kSrc);
        c->drawImage(img, static_cast<SkScalar>(x), static_cast<SkScalar>(y),
                     SkSamplingOptions(), &p);
    }
    if (dbTrace) {
        const auto dbT2 = std::chrono::steady_clock::now();
        auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
        std::fprintf(stderr, "[db] %dx%d prep=%.1f blit=%.1f scale=%.2f depth=%d\n",
                     w, h, ms(dbT0, dbT1), ms(dbT1, dbT2), s, bmp.GetDepth());
        std::fflush(stderr);
    }
}

void wxDC::SetClippingRegion(int x, int y, int w, int h)
{
    SkCanvas* c = dc_ensure_canvas(*this);
    if (!c) return;
    c->save();
    c->clipRect(SkRect::MakeXYWH(x, y, w, h), SkClipOp::kIntersect, false);
    ++d_->clipDepth;
}

void wxDC::DestroyClippingRegion()
{
    dc_restore_clips(d_);
}

wxSize wxDC::GetTextExtent(const wxString& text) const
{
    int w = 0, h = 0;
    GetTextExtent(text, &w, &h);
    return wxSize(w, h);
}

void wxDC::GetTextExtent(const wxString& text, int* w, int* h) const
{
    const float mw = sr_measure_text(text.wstr(), d_->font);
    const float mh = sr_text_height(d_->font);
    if (w) *w = static_cast<int>(std::ceil(mw));
    if (h) *h = static_cast<int>(std::ceil(mh));
}

int wxDC::GetCharHeight() const
{
    return std::max(1, static_cast<int>(std::ceil(sr_text_height(d_->font))));
}

int wxDC::GetCharWidth() const
{
    return std::max(1, static_cast<int>(std::ceil(sr_measure_text(L"0", d_->font))));
}

bool wxDC::Blit(int xdest, int ydest, int w, int h, wxDC* source, int xsrc, int ysrc)
{
    if (!source || !source->d_) return false;
    SkCanvas* dc = dc_ensure_canvas(*this);
    SkCanvas* sc = dc_ensure_canvas(*source);
    if (!dc || !sc || w <= 0 || h <= 0) return false;

    const double sscale = source->d_->scale > 0 ? source->d_->scale : 1.0;
    int srcWDev = static_cast<int>(std::lround(w * sscale));
    int srcHDev = static_cast<int>(std::lround(h * sscale));
    int srcXDev = static_cast<int>(std::lround(xsrc * sscale));
    int srcYDev = static_cast<int>(std::lround(ysrc * sscale));
    if (srcWDev <= 0 || srcHDev <= 0) return false;

    const SkImageInfo info = SkImageInfo::Make(srcWDev, srcHDev, kRGBA_8888_SkColorType,
                                               kPremul_SkAlphaType);
    std::vector<unsigned char> buf(static_cast<size_t>(info.minRowBytes()) * srcHDev);
    bool ok = false;
    if (source->d_->surface) {
        ok = source->d_->surface->readPixels(info, buf.data(), info.minRowBytes(), srcXDev, srcYDev);
    }
    if (!ok) {
        ok = sc->readPixels(info, buf.data(), info.minRowBytes(), srcXDev, srcYDev);
    }
    if (!ok) {
        buf.assign(static_cast<size_t>(info.minRowBytes()) * srcHDev, 0);
    }
    sk_sp<SkImage> img = sr_image_from_pixels(buf.data(), srcWDev, srcHDev);
    if (!img) return false;
    SkPaint p;
    p.setBlendMode(SkBlendMode::kSrc);
    dc->drawImageRect(img.get(), SkRect::MakeWH(static_cast<SkScalar>(srcWDev), static_cast<SkScalar>(srcHDev)),
                      SkRect::MakeXYWH(static_cast<SkScalar>(xdest), static_cast<SkScalar>(ydest),
                                       static_cast<SkScalar>(w), static_cast<SkScalar>(h)),
                      SkSamplingOptions(SkFilterMode::kNearest), &p,
                      SkCanvas::kStrict_SrcRectConstraint);
    return true;
}

// ---------------------------------------------------------------------------
// wxWindowDC / wxClientDC / wxPaintDC
// ---------------------------------------------------------------------------
wxWindowDC::wxWindowDC(wxWindow* window) : wxDC()
{
    if (!window) return;
    SrPaintCtx* ctx = sr_current_paint_ctx();
    if (ctx && ctx->canvas && ctx->window == window) {
        d_->canvas = ctx->canvas;
        d_->scale = ctx->scale > 0 ? ctx->scale : 1.0;
    } else {
        d_->deferredWin = window;
        d_->scale = window->GetContentScaleFactor();
        if (d_->scale <= 0) d_->scale = 1.0;
    }
}

void sr_render_deferred_window(wxDC::Data* d)
{
    if (!d || !d->deferredWin) return;
    wxWindow* win = d->deferredWin;
    wxSize sz = win->GetClientSize();
    int w = std::max(1, sz.x), h = std::max(1, sz.y);
    double scale = d->scale > 0 ? d->scale : 1.0;
    int pw = std::max(1, static_cast<int>(std::ceil(w * scale)));
    int ph = std::max(1, static_cast<int>(std::ceil(h * scale)));
    const SkImageInfo info = SkImageInfo::Make(pw, ph, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
    sk_sp<SkSurface> surf = SkSurfaces::Raster(info);
    if (!surf) return;
    SkCanvas* canvas = surf->getCanvas();
    canvas->clear(SK_ColorTRANSPARENT);
    canvas->save();
    canvas->scale(static_cast<SkScalar>(scale), static_cast<SkScalar>(scale));
    sr_render_window_tree_to_canvas(win, canvas, scale, w, h);
    canvas->restore();
    d->surface = surf;
    d->canvas = canvas;
    d->deferredWin = nullptr;
    d->scale = scale;
}

// ---------------------------------------------------------------------------
// wxMemoryDC / wxAutoBufferedPaintDC
// ---------------------------------------------------------------------------
namespace {
void sr_mem_sync(wxDC::Data* d, wxBitmap* bound);
void sr_mem_bind(wxDC::Data* d, wxBitmap* bound, const wxBitmap& bmp);
}

// 额外状态挂到全局映射：为简化，wxMemoryDC 在派生类中通过 d_ 字段管理 bitmap。
// bound bitmap 以 shared_ptr 拷贝保存在 Data 之外：用静态小结构保存。
struct SrMemState {
    wxDC::Data* d = nullptr;
    wxBitmap bound;
};
static std::unordered_map<wxDC::Data*, SrMemState> g_mem_states;

wxMemoryDC::wxMemoryDC() : wxDC()
{
    g_mem_states[d_];
    g_mem_states[d_].d = d_;
}

wxMemoryDC::wxMemoryDC(wxBitmap& bmp) : wxDC()
{
    g_mem_states[d_];
    g_mem_states[d_].d = d_;
    SelectObject(bmp);
}

wxMemoryDC::wxMemoryDC(wxWindow* window) : wxDC()
{
    sr_auto_window_ = window;
    g_mem_states[d_];
    g_mem_states[d_].d = d_;
    wxSize sz = window ? window->GetClientSize() : wxSize(1, 1);
    int w = std::max(1, sz.x), h = std::max(1, sz.y);
    double scale = window ? window->GetContentScaleFactor() : 1.0;
    if (scale <= 0) scale = 1.0;
    int pw = std::max(1, static_cast<int>(std::ceil(w * scale)));
    int ph = std::max(1, static_cast<int>(std::ceil(h * scale)));
    const SkImageInfo info = SkImageInfo::Make(pw, ph, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
    d_->surface = SkSurfaces::Raster(info);
    d_->scale = scale;
    if (d_->surface) {
        d_->canvas = d_->surface->getCanvas();
        d_->canvas->clear(SK_ColorTRANSPARENT);
        d_->canvas->save();
        d_->canvas->scale(static_cast<SkScalar>(scale), static_cast<SkScalar>(scale));
    }
}

wxMemoryDC::~wxMemoryDC()
{
    if (!d_) return;
    auto it = g_mem_states.find(d_);
    if (it != g_mem_states.end()) {
        if (it->second.bound.IsOk()) sr_mem_sync(d_, &it->second.bound);
        g_mem_states.erase(it);
    }
}

namespace {
void sr_mem_sync(wxDC::Data* d, wxBitmap* bound)
{
    if (!d || !d->surface || !bound) return;
    const int w = bound->GetWidth(), h = bound->GetHeight();
    if (w <= 0 || h <= 0) return;
    unsigned char* dst = bound->sr_data();
    if (!dst) return;
    const SkImageInfo info = SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
    std::vector<unsigned char> buf(static_cast<size_t>(info.minRowBytes()) * h);
    if (!d->surface->readPixels(info, buf.data(), info.minRowBytes(), 0, 0)) return;
    if (bound->GetDepth() == 32) {
        const size_t n = static_cast<size_t>(w) * h;
        for (size_t i = 0; i < n; ++i) {
            const unsigned int a = buf[i * 4 + 3];
            for (int k = 0; k < 3; ++k) {
                const unsigned int c = buf[i * 4 + k];
                dst[i * 4 + k] = (a == 0) ? 0
                    : static_cast<unsigned char>(std::min<unsigned int>(255, (c * 255 + a / 2) / a));
            }
            dst[i * 4 + 3] = static_cast<unsigned char>(a);
        }
    } else {
        const size_t n = static_cast<size_t>(w) * h;
        for (size_t i = 0; i < n; ++i) {
            dst[i * 3 + 0] = buf[i * 4 + 0];
            dst[i * 3 + 1] = buf[i * 4 + 1];
            dst[i * 3 + 2] = buf[i * 4 + 2];
        }
    }
}

void sr_mem_bind(wxDC::Data* d, wxBitmap* bound, const wxBitmap& bmp)
{
    if (!d) return;
    if (d->canvas && d->clipDepth > 0) {
        while (d->clipDepth > 0) {
            d->canvas->restore();
            --d->clipDepth;
        }
    }
    d->canvas = nullptr;
    d->surface.reset();
    d->scale = 1.0;
    if (bound) *bound = bmp;
    if (!bmp.IsOk()) return;
    const int w = bmp.GetWidth(), h = bmp.GetHeight();
    if (w <= 0 || h <= 0) return;
    const SkImageInfo info = SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
    sk_sp<SkSurface> surf = SkSurfaces::Raster(info);
    if (!surf) return;
    std::vector<unsigned char> rgba(static_cast<size_t>(w) * h * 4, 0);
    const unsigned char* src = bmp.sr_data();
    if (src) {
        const size_t n = static_cast<size_t>(w) * h;
        if (bmp.GetDepth() == 32) {
            for (size_t i = 0; i < n; ++i) {
                const unsigned int a = src[i * 4 + 3];
                rgba[i * 4 + 0] = static_cast<unsigned char>((src[i * 4 + 0] * a + 127) / 255);
                rgba[i * 4 + 1] = static_cast<unsigned char>((src[i * 4 + 1] * a + 127) / 255);
                rgba[i * 4 + 2] = static_cast<unsigned char>((src[i * 4 + 2] * a + 127) / 255);
                rgba[i * 4 + 3] = static_cast<unsigned char>(a);
            }
        } else {
            for (size_t i = 0; i < n; ++i) {
                rgba[i * 4 + 0] = src[i * 3 + 0];
                rgba[i * 4 + 1] = src[i * 3 + 1];
                rgba[i * 4 + 2] = src[i * 3 + 2];
                rgba[i * 4 + 3] = 255;
            }
        }
    }
    surf->writePixels(SkPixmap(info, rgba.data(), info.minRowBytes()), 0, 0);
    d->surface = surf;
    d->canvas = surf->getCanvas();
}

} // namespace

void wxMemoryDC::SelectObject(wxBitmap& bmp)
{
    auto it = g_mem_states.find(d_);
    if (it == g_mem_states.end()) {
        g_mem_states[d_].d = d_;
        it = g_mem_states.find(d_);
    }
    SrMemState& st = it->second;
    if (st.bound.IsOk()) sr_mem_sync(d_, &st.bound);
    if (!st.bound.IsOk() && d_->surface) {
        // 自动缓冲 DC（无宿主位图）：释放表面
        if (d_->canvas && d_->clipDepth > 0) {
            while (d_->clipDepth > 0) { d_->canvas->restore(); --d_->clipDepth; }
        }
        d_->surface.reset();
        d_->canvas = nullptr;
    }
    sr_mem_bind(d_, &st.bound, bmp);
}

wxAutoBufferedPaintDC::wxAutoBufferedPaintDC(wxWindow* window) : wxMemoryDC(window) {}

wxAutoBufferedPaintDC::~wxAutoBufferedPaintDC()
{
    if (!d_ || !d_->surface) return;
    const bool tr = std::getenv("SR_PAINT_TRACE") != nullptr;
    const auto t0 = std::chrono::steady_clock::now();
    if (d_->canvas && d_->clipDepth > 0) {
        while (d_->clipDepth > 0) { d_->canvas->restore(); --d_->clipDepth; }
    }
    SrPaintCtx* ctx = sr_current_paint_ctx();
    if (ctx && ctx->canvas && sr_auto_window_) {
        sk_sp<SkImage> img = d_->surface->makeImageSnapshot();
        const auto t1 = std::chrono::steady_clock::now();
        if (img) {
            wxSize sz = sr_auto_window_->GetClientSize();
            // 窗口自绘内容恒不透明且整幅覆盖客户区：用 kSrc 直拷替代默认 src-over。
            // 软件光栅下 src-over 逐像素混合约 150ns/px，整窗(1100x875)一次 ~150ms，
            // 是设置/统计页悬浮高亮延迟的主因；kSrc 跳过读回混合，降到 ~1ms。
            SkPaint blitPaint;
            blitPaint.setBlendMode(SkBlendMode::kSrc);
            ctx->canvas->drawImageRect(img, SkRect::MakeWH(static_cast<SkScalar>(sz.x),
                                                           static_cast<SkScalar>(sz.y)),
                                       SkSamplingOptions(SkFilterMode::kNearest), &blitPaint);
        }
        if (tr) {
            const auto t2 = std::chrono::steady_clock::now();
            auto ms = [](auto a, auto b) {
                return std::chrono::duration<double, std::milli>(b - a).count();
            };
            std::fprintf(stderr, "[abdc] snap=%.1f blit=%.1f %dx%d\n", ms(t0, t1), ms(t1, t2),
                         d_->surface->width(), d_->surface->height());
            std::fflush(stderr);
        }
    }
    d_->canvas = nullptr;
    d_->surface.reset();
    g_mem_states.erase(d_);
}

// wxDC / wxMemoryDC 析构时清理状态表
namespace {
struct SrMemCleanup {
    ~SrMemCleanup() {}
};
} // namespace

wxScreenDC::wxScreenDC() : wxDC() {}
wxScreenDC::~wxScreenDC() {}
wxPrinterDC::wxPrinterDC() : wxDC() {}
wxPrinterDC::~wxPrinterDC() {}

// ---------------------------------------------------------------------------
// wxGraphicsContext
// ---------------------------------------------------------------------------
struct wxGraphicsContext::Impl {
    SkCanvas* canvas = nullptr;
    double scale = 1.0;
    wxPen pen;
    wxBrush brush;
};

wxGraphicsContext::wxGraphicsContext() : impl_(new Impl()) {}
wxGraphicsContext::~wxGraphicsContext()
{
    delete impl_;
    impl_ = nullptr;
}

static wxGraphicsContext* sr_create_gc(wxDC& dc)
{
    SkCanvas* c = dc_ensure_canvas(dc);
    if (!c) return nullptr;
    wxGraphicsContext* gc = new wxGraphicsContext();
    gc->impl_->canvas = c;
    gc->impl_->scale = dc.d_ ? dc.d_->scale : 1.0;
    gc->impl_->pen = dc.d_ ? dc.d_->pen : wxPen(wxColour(0, 0, 0), 1);
    gc->impl_->brush = dc.d_ ? dc.d_->brush : wxBrush(wxColour(0, 0, 0));
    return gc;
}

wxGraphicsContext* wxGraphicsContext::Create(const wxMemoryDC& dc)
{
    return sr_create_gc(const_cast<wxMemoryDC&>(dc));
}
wxGraphicsContext* wxGraphicsContext::Create(const wxWindowDC& dc)
{
    return sr_create_gc(const_cast<wxWindowDC&>(dc));
}
wxGraphicsContext* wxGraphicsContext::Create(const wxPrinterDC& dc)
{
    return sr_create_gc(const_cast<wxPrinterDC&>(dc));
}

void wxGraphicsContext::Flush() {}
void wxGraphicsContext::SetPen(const wxPen& pen) { if (impl_) impl_->pen = pen; }
void wxGraphicsContext::SetBrush(const wxBrush& brush) { if (impl_) impl_->brush = brush; }

static void sr_gc_fill_stroke(wxGraphicsContext::Impl* impl, const SkPath& path)
{
    if (!impl || !impl->canvas) return;
    if (!impl->brush.IsTransparent()) {
        SkPaint p;
        p.setAntiAlias(true);
        p.setStyle(SkPaint::kFill_Style);
        p.setColor(sr_skcolor(impl->brush.GetColour()));
        impl->canvas->drawPath(path, p);
    }
    if (!impl->pen.IsTransparent()) {
        SkPaint p;
        p.setAntiAlias(true);
        p.setStyle(SkPaint::kStroke_Style);
        p.setColor(sr_skcolor(impl->pen.GetColour()));
        p.setStrokeWidth(static_cast<SkScalar>(std::max(1, impl->pen.GetWidth())));
        p.setStrokeJoin(SkPaint::kRound_Join);
        p.setStrokeCap(SkPaint::kRound_Cap);
        impl->canvas->drawPath(path, p);
    }
}

void wxGraphicsContext::DrawRectangle(double x, double y, double w, double h)
{
    SkPath path;
    path.addRect(SkRect::MakeXYWH(static_cast<SkScalar>(x), static_cast<SkScalar>(y),
                                  static_cast<SkScalar>(w), static_cast<SkScalar>(h)));
    sr_gc_fill_stroke(impl_, path);
}

void wxGraphicsContext::DrawRoundedRectangle(double x, double y, double w, double h, double radius)
{
    SkPath path;
    path.addRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(static_cast<SkScalar>(x), static_cast<SkScalar>(y),
                                                       static_cast<SkScalar>(w), static_cast<SkScalar>(h)),
                                      static_cast<SkScalar>(radius), static_cast<SkScalar>(radius)));
    sr_gc_fill_stroke(impl_, path);
}

void wxGraphicsContext::DrawEllipse(double x, double y, double w, double h)
{
    SkPath path;
    path.addOval(SkRect::MakeXYWH(static_cast<SkScalar>(x), static_cast<SkScalar>(y),
                                  static_cast<SkScalar>(w), static_cast<SkScalar>(h)));
    sr_gc_fill_stroke(impl_, path);
}

void wxGraphicsContext::DrawLine(double x1, double y1, double x2, double y2)
{
    if (!impl_ || !impl_->canvas || impl_->pen.IsTransparent()) return;
    SkPaint p;
    p.setAntiAlias(true);
    p.setStyle(SkPaint::kStroke_Style);
    p.setColor(sr_skcolor(impl_->pen.GetColour()));
    p.setStrokeWidth(static_cast<SkScalar>(std::max(1, impl_->pen.GetWidth())));
    p.setStrokeCap(SkPaint::kRound_Cap);
    impl_->canvas->drawLine(static_cast<SkScalar>(x1), static_cast<SkScalar>(y1),
                            static_cast<SkScalar>(x2), static_cast<SkScalar>(y2), p);
}

wxGraphicsPath wxGraphicsContext::CreatePath()
{
    return wxGraphicsPath();
}

void wxGraphicsContext::StrokePath(const wxGraphicsPath& path)
{
    if (!impl_ || !impl_->canvas || !path.d_ || impl_->pen.IsTransparent()) return;
    SkPaint p;
    p.setAntiAlias(true);
    p.setStyle(SkPaint::kStroke_Style);
    p.setColor(sr_skcolor(impl_->pen.GetColour()));
    p.setStrokeWidth(static_cast<SkScalar>(std::max(1, impl_->pen.GetWidth())));
    p.setStrokeJoin(SkPaint::kRound_Join);
    p.setStrokeCap(SkPaint::kRound_Cap);
    impl_->canvas->drawPath(path.d_->path, p);
}

void wxGraphicsContext::FillPath(const wxGraphicsPath& path)
{
    if (!impl_ || !impl_->canvas || !path.d_ || impl_->brush.IsTransparent()) return;
    SkPaint p;
    p.setAntiAlias(true);
    p.setStyle(SkPaint::kFill_Style);
    p.setColor(sr_skcolor(impl_->brush.GetColour()));
    impl_->canvas->drawPath(path.d_->path, p);
}

// ---------------------------------------------------------------------------
// 图像 / 位图
// ---------------------------------------------------------------------------
void wxImage::InitAlpha()
{
    if (!ok_) return;
    hasAlpha_ = true;
    alpha_.assign(static_cast<size_t>(w_) * static_cast<size_t>(h_), 255);
}

wxImage wxImage::Scale(int w, int h, int quality) const
{
    (void)quality;
    if (!ok_) return wxImage();
    if (w <= 0) w = 1;
    if (h <= 0) h = 1;
    if (w == w_ && h == h_) return *this;
    wxImage out(w, h, false);
    if (!out.ok_) return out;
    if (hasAlpha_ && !alpha_.empty()) out.InitAlpha();
    const float sx = static_cast<float>(w_) / static_cast<float>(w);
    const float sy = static_cast<float>(h_) / static_cast<float>(h);
    for (int y = 0; y < h; ++y) {
        float fy = (y + 0.5f) * sy - 0.5f;
        if (fy < 0) fy = 0;
        int y0 = static_cast<int>(std::floor(fy));
        int y1 = std::min(y0 + 1, h_ - 1);
        if (y0 >= h_) y0 = h_ - 1;
        float ty = fy - y0;
        if (ty < 0) ty = 0;
        for (int x = 0; x < w; ++x) {
            float fx = (x + 0.5f) * sx - 0.5f;
            if (fx < 0) fx = 0;
            int x0 = static_cast<int>(std::floor(fx));
            int x1 = std::min(x0 + 1, w_ - 1);
            if (x0 >= w_) x0 = w_ - 1;
            float tx = fx - x0;
            if (tx < 0) tx = 0;
            for (int c = 0; c < 3; ++c) {
                const int i00 = (y0 * w_ + x0) * 3 + c;
                const int i10 = (y0 * w_ + x1) * 3 + c;
                const int i01 = (y1 * w_ + x0) * 3 + c;
                const int i11 = (y1 * w_ + x1) * 3 + c;
                const float top = rgb_[i00] * (1 - tx) + rgb_[i10] * tx;
                const float bot = rgb_[i01] * (1 - tx) + rgb_[i11] * tx;
                out.rgb_[(y * w + x) * 3 + c] = static_cast<unsigned char>(
                    std::clamp(top * (1 - ty) + bot * ty + 0.5f, 0.0f, 255.0f));
            }
            if (out.hasAlpha_) {
                const int a00 = y0 * w_ + x0, a10 = y0 * w_ + x1;
                const int a01 = y1 * w_ + x0, a11 = y1 * w_ + x1;
                const float top = alpha_[a00] * (1 - tx) + alpha_[a10] * tx;
                const float bot = alpha_[a01] * (1 - tx) + alpha_[a11] * tx;
                out.alpha_[y * w + x] = static_cast<unsigned char>(
                    std::clamp(top * (1 - ty) + bot * ty + 0.5f, 0.0f, 255.0f));
            }
        }
    }
    return out;
}

bool wxImage::SaveFile(const wxString& name, int type) const
{
    (void)type;
    if (!ok_ || rgb_.empty()) return false;
    const size_t n = static_cast<size_t>(w_) * static_cast<size_t>(h_);
    std::vector<unsigned char> rgba(n * 4);
    const bool useAlpha = hasAlpha_ && alpha_.size() == n;
    for (size_t i = 0; i < n; ++i) {
        rgba[i * 4 + 0] = rgb_[i * 3 + 0];
        rgba[i * 4 + 1] = rgb_[i * 3 + 1];
        rgba[i * 4 + 2] = rgb_[i * 3 + 2];
        rgba[i * 4 + 3] = useAlpha ? alpha_[i] : 255;
    }
    return sr_write_png_rgba(name, rgba.data(), w_, h_);
}

wxBitmap::wxBitmap(int w, int h, int depth)
    : w_(w), h_(h), depth_(depth == 32 ? 32 : 24), ok_(w > 0 && h > 0)
{
    if (ok_) {
        const size_t bytes = static_cast<size_t>(w) * static_cast<size_t>(h) *
                             static_cast<size_t>(depth_ == 32 ? 4 : 3);
        data_ = std::make_shared<std::vector<unsigned char>>(bytes, 0);
    }
}

wxBitmap::wxBitmap(const wxImage& img)
    : w_(img.GetWidth()), h_(img.GetHeight()),
      depth_(img.HasAlpha() ? 32 : 24), ok_(img.IsOk() && img.GetData() != nullptr)
{
    if (!ok_) { w_ = h_ = 0; return; }
    const size_t n = static_cast<size_t>(w_) * static_cast<size_t>(h_);
    if (depth_ == 32) {
        data_ = std::make_shared<std::vector<unsigned char>>(n * 4, 0);
        const unsigned char* rgb = img.GetData();
        const unsigned char* a = img.GetAlpha();
        for (size_t i = 0; i < n; ++i) {
            (*data_)[i * 4 + 0] = rgb[i * 3 + 0];
            (*data_)[i * 4 + 1] = rgb[i * 3 + 1];
            (*data_)[i * 4 + 2] = rgb[i * 3 + 2];
            (*data_)[i * 4 + 3] = a ? a[i] : 255;
        }
    } else {
        data_ = std::make_shared<std::vector<unsigned char>>(
            img.GetData(), img.GetData() + n * 3);
    }
}

wxImage wxBitmap::ConvertToImage() const
{
    if (!ok_ || !data_) return wxImage();
    wxImage img(w_, h_, false);
    if (!img.IsOk()) return img;
    const size_t n = static_cast<size_t>(w_) * static_cast<size_t>(h_);
    unsigned char* rgb = img.GetData();
    if (depth_ == 32) {
        img.InitAlpha();
        unsigned char* a = img.GetAlpha();
        for (size_t i = 0; i < n; ++i) {
            rgb[i * 3 + 0] = (*data_)[i * 4 + 0];
            rgb[i * 3 + 1] = (*data_)[i * 4 + 1];
            rgb[i * 3 + 2] = (*data_)[i * 4 + 2];
            if (a) a[i] = (*data_)[i * 4 + 3];
        }
    } else if (!data_->empty()) {
        std::memcpy(rgb, data_->data(), n * 3);
    }
    return img;
}

bool wxBitmap::SaveFile(const wxString& name, int type) const
{
    (void)type;
    if (!ok_ || !data_) return false;
    const size_t n = static_cast<size_t>(w_) * static_cast<size_t>(h_);
    std::vector<unsigned char> rgba(n * 4);
    if (depth_ == 32) {
        std::memcpy(rgba.data(), data_->data(), n * 4);
    } else {
        for (size_t i = 0; i < n; ++i) {
            rgba[i * 4 + 0] = (*data_)[i * 3 + 0];
            rgba[i * 4 + 1] = (*data_)[i * 3 + 1];
            rgba[i * 4 + 2] = (*data_)[i * 3 + 2];
            rgba[i * 4 + 3] = 255;
        }
    }
    return sr_write_png_rgba(name, rgba.data(), w_, h_);
}

wxNativePixelData::wxNativePixelData(wxBitmap& bmp)
{
    if (bmp.IsOk() && bmp.GetDepth() == 24 && bmp.sr_data()) {
        bmp_ = &bmp;
        w_ = bmp.GetWidth();
        h_ = bmp.GetHeight();
        stride_ = w_ * 3;
        data_ = bmp.sr_data();
    }
}

// ---------------------------------------------------------------------------
// 字体枚举 / 系统设置 / Ellipsize
// ---------------------------------------------------------------------------
wxArrayString wxFontEnumerator::GetFacenames()
{
    wxArrayString out;
    sk_sp<SkFontMgr> mgr = sr_font_mgr();
    if (!mgr) return out;
    const int n = mgr->countFamilies();
    out.reserve(static_cast<size_t>(std::max(0, n)));
    for (int i = 0; i < n; ++i) {
        SkString name;
        mgr->getFamilyName(i, &name);
        if (name.size() == 0) continue;
        out.push_back(wxString::FromUTF8(name.c_str()));
    }
    return out;
}

wxFont wxSystemSettings::GetFont(int index)
{
    (void)index;
    return wxFont(9, wxFONTFAMILY_DEFAULT, wxFONTSTYLE_NORMAL, wxFONTWEIGHT_NORMAL);
}

int wxSystemSettings::GetMetric(int index)
{
    if (index == wxSYS_VSCROLL_X) return 17;
    return 0;
}

wxString wxControlBase::Ellipsize(const wxString& label, const wxDC& dc, int mode, int maxWidth)
{
    (void)mode;
    if (maxWidth <= 0) return wxEmptyString;
    if (dc.GetTextExtent(label).x <= maxWidth) return label;
    const wxString ell(wxUniChar(0x2026));
    const std::wstring& s = label.wstr();
    size_t lo = 0, hi = s.size();
    wxString best;
    while (lo <= hi) {
        const size_t mid = (lo + hi) / 2;
        wxString cand(s.substr(0, mid) + ell.wstr());
        if (dc.GetTextExtent(cand).x <= maxWidth) {
            best = cand;
            lo = mid + 1;
        } else {
            if (mid == 0) break;
            hi = mid - 1;
        }
    }
    return best;
}
