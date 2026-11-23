// ============================================================
// SkiaWindowBackend.cpp —— Skia 窗口通道实现（batch31 / 替换 R1）
// 见 SkiaWindowBackend.h 头注。Windows 专属（GDI 上屏）。
// ============================================================
#include "SkiaWindowBackend.h"

#define NOMINMAX
#include <Windows.h>

#include "SkiaMetrics.h"

#include "include/core/SkFont.h"
#include "include/core/SkFontStyle.h"
#include "include/core/SkFontTypes.h"   // SkTextEncoding（本 skia 版本无独立 SkTextEncoding.h）
#include "include/core/SkTypeface.h"

#include <cstring>
#include <utility>

namespace render {

SkiaWindowBackend::SkiaWindowBackend(void* hwnd, int width_px, int height_px)
    : hwnd_(hwnd), rt_(width_px > 0 ? width_px : 1, height_px > 0 ? height_px : 1) {
}

SkiaWindowBackend::~SkiaWindowBackend() = default;

bool SkiaWindowBackend::begin(int width_px, int height_px) {
    return rt_.begin(width_px, height_px);
}

void SkiaWindowBackend::end() {
    rt_.end();
}

void SkiaWindowBackend::set_transform_scale(float sx, float sy, float origin_x, float origin_y) {
    // DPI 对齐：D2D 侧 doc 坐标经 DC SetDpi 放大 dpi_s（= dpi_x/96）落到物理像素；
    // 光栅缓冲无该环节，此处乘入，坐标服务（doc_scale = zoom * dpi_s）契约不变
    rt_.set_transform_scale(sx * dpi_scale_, sy * dpi_scale_, origin_x, origin_y);
}

void SkiaWindowBackend::reset_transform() {
    rt_.reset_transform();
}

void SkiaWindowBackend::set_dpi(float dpi_x, float dpi_y) {
    dpi_scale_ = (dpi_x > 0.0f ? dpi_x : 96.0f) / 96.0f;
    rt_.set_dpi(dpi_x, dpi_y);
}

void SkiaWindowBackend::get_desktop_dpi(float& dpi_x, float& dpi_y) {
    if (!hwnd_) { rt_.get_desktop_dpi(dpi_x, dpi_y); return; }
    HDC dc = GetDC(static_cast<HWND>(hwnd_));
    if (!dc) { rt_.get_desktop_dpi(dpi_x, dpi_y); return; }
    dpi_x = static_cast<float>(GetDeviceCaps(dc, LOGPIXELSX));
    dpi_y = static_cast<float>(GetDeviceCaps(dc, LOGPIXELSY));
    ReleaseDC(static_cast<HWND>(hwnd_), dc);
    if (dpi_x <= 0.0f || dpi_y <= 0.0f) rt_.get_desktop_dpi(dpi_x, dpi_y);
}

void SkiaWindowBackend::resize(int width_px, int height_px) {
    rt_.resize(width_px, height_px);
}

void SkiaWindowBackend::clear_background(const litehtml::web_color& color) {
    rt_.clear_background(color);
}

void SkiaWindowBackend::clear_now(const litehtml::web_color& color) {
    rt_.clear_now(color);
}

void SkiaWindowBackend::fill_rect(float x, float y, float w, float h, const litehtml::web_color& color) {
    rt_.fill_rect(x, y, w, h, color);
}

void SkiaWindowBackend::draw_image(const litehtml::background_layer& layer, const std::string& key,
                                   const std::uint8_t* rgba, std::size_t stride,
                                   int img_w_px, int img_h_px) {
    rt_.draw_image(layer, key, rgba, stride, img_w_px, img_h_px);
}

void SkiaWindowBackend::draw_image_rgba(float x, float y, float w, float h,
                                        const std::uint8_t* rgba, std::size_t stride) {
    rt_.draw_image_rgba(x, y, w, h, rgba, stride);
}

void SkiaWindowBackend::draw_solid_fill(const litehtml::background_layer& layer,
                                        const litehtml::web_color& color) {
    rt_.draw_solid_fill(layer, color);
}

void SkiaWindowBackend::draw_borders(const litehtml::borders& bdrs,
                                     const litehtml::position& draw_pos, bool root) {
    rt_.draw_borders(bdrs, draw_pos, root);
}

void SkiaWindowBackend::draw_list_marker(const litehtml::list_marker& marker) {
    rt_.draw_list_marker(marker);
}

void SkiaWindowBackend::draw_linear_gradient(const litehtml::background_layer::linear_gradient& g,
                                             const litehtml::background_layer& layer) {
    rt_.draw_linear_gradient(g, layer);
}

void SkiaWindowBackend::draw_radial_gradient(const litehtml::background_layer::radial_gradient& g,
                                             const litehtml::background_layer& layer) {
    rt_.draw_radial_gradient(g, layer);
}

void SkiaWindowBackend::draw_conic_gradient(const litehtml::background_layer::conic_gradient& g,
                                            const litehtml::background_layer& layer) {
    rt_.draw_conic_gradient(g, layer);
}

void SkiaWindowBackend::push_clip(const litehtml::position& pos,
                                  const litehtml::border_radiuses& radius) {
    rt_.push_clip(pos, radius);
}

void SkiaWindowBackend::pop_clip() {
    rt_.pop_clip();
}

void SkiaWindowBackend::clear_device_caches() {
    rt_.clear_device_caches();
}

bool SkiaWindowBackend::snapshot_png(const std::wstring& path) {
    return rt_.snapshot_png(path);
}

void SkiaWindowBackend::present() {
    if (!hwnd_) return;
    const int w = rt_.width();
    const int h = rt_.height();
    if (w <= 0 || h <= 0) return;
    const std::vector<std::uint8_t>& px = rt_.rgba();   // RGBA straight（惰性同步）
    if (px.empty()) return;

    // RGBA → BGRA（GDI DIB 无 RGBA 布局；缓冲按帧复用）
    const std::size_t n = static_cast<std::size_t>(w) * h;
    bgra_.resize(n * 4);
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t o = i * 4;
        bgra_[o + 0] = px[o + 2];
        bgra_[o + 1] = px[o + 1];
        bgra_[o + 2] = px[o + 0];
        bgra_[o + 3] = px[o + 3];
    }

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;          // 负高 = top-down（与 rgba() 行序一致）
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    HDC dc = GetDC(static_cast<HWND>(hwnd_));
    if (!dc) return;
    StretchDIBits(dc, 0, 0, w, h, 0, 0, w, h, bgra_.data(), &bi,
                  DIB_RGB_COLORS, SRCCOPY);
    ReleaseDC(static_cast<HWND>(hwnd_), dc);
}

void SkiaWindowBackend::draw_text(litehtml::uint_ptr hFont, const char* text,
                                  const litehtml::web_color& color,
                                  const litehtml::position& pos) {
    rt_.draw_text(hFont, text, color, pos);   // 绘制本体（含变换/DPI 缩放）

    if (!observer_ || !text || !*text) return;

    // 字体解析与 SkiaRenderTarget::draw_text 同口径（registered → fallback）
    const skia_detail::SkiaFontRec* rec = skia_detail::lookup_font(hFont);
    sk_sp<SkTypeface> face;
    float size = 16.0f;
    float ascent = 0.0f;
    if (rec && rec->typeface) {
        face = rec->typeface;
        size = rec->size;
        ascent = rec->ascent;
    } else {
        face = skia_detail::default_typeface(SkFontStyle::Normal());
        size = std::max(8.0f, static_cast<float>(pos.height) * 0.82f);
        ascent = size * 0.8f;
    }
    if (!face) return;

    // 每 code point 前进量：与 SkTextBlob::MakeFromText(kUTF8) 的逐 glyph
    // 前进量同源（逐字 measureText；单 code point 无 kerning 干扰）
    const std::size_t bytes = std::strlen(text);
    std::vector<float> cum;
    cum.reserve(bytes + 1);
    cum.push_back(0.0f);
    float acc = 0.0f;
    SkFont font(face, size);
    for (std::size_t i = 0; i < bytes; ) {
        const std::size_t len = [&]() -> std::size_t {
            const unsigned char c = static_cast<unsigned char>(text[i]);
            if (c < 0x80) return 1;
            if ((c & 0xE0) == 0xC0) return 2;
            if ((c & 0xF0) == 0xE0) return 3;
            if ((c & 0xF8) == 0xF0) return 4;
            return 1;   // 非法首字节：按 1 字节吞掉（对齐 UTF-8 容错）
        }();
        const std::size_t take = (i + len <= bytes) ? len : (bytes - i);
        acc += font.measureText(text + i, take, SkTextEncoding::kUTF8);
        cum.push_back(acc);
        i += take;
    }

    SkString fam;
    face->getFamilyName(&fam);
    observer_(text, pos, cum, ascent, fam.c_str());
}

std::unique_ptr<SkiaWindowBackend> create_skia_window_target(void* hwnd, int w, int h) {
    return std::make_unique<SkiaWindowBackend>(hwnd, w, h);
}

} // namespace render
