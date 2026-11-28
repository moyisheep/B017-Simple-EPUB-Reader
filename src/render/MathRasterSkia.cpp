// MathRasterSkia.cpp —— 见 MathRasterSkia.h。Skia 离屏光栅 + stb 内存 PNG 编码。
#include "MathRasterSkia.h"

#include <cstdlib>
#include <cstring>
#include <vector>

#include "include/core/SkCanvas.h"
#include "include/core/SkColor.h"
#include "SkiaMetrics.h"
#include "include/core/SkFont.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRect.h"
#include "include/core/SkSurface.h"
#include "include/core/SkFontTypes.h"
#include "include/core/SkTypeface.h"

#if defined(__has_include)
#if __has_include(<stb_image_write.h>)
#define SR_MATH_HAS_STB_WRITE 1
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#endif
#endif

namespace srmath {
namespace {

std::string b64_encode(const std::string& in) {
    static const char* T =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    const auto* p = reinterpret_cast<const unsigned char*>(in.data());
    size_t n = in.size();
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = p[i] << 16;
        if (i + 1 < n) v |= p[i + 1] << 8;
        if (i + 2 < n) v |= p[i + 2];
        out.push_back(T[(v >> 18) & 63]);
        out.push_back(T[(v >> 12) & 63]);
        out.push_back(i + 1 < n ? T[(v >> 6) & 63] : '=');
        out.push_back(i + 2 < n ? T[v & 63] : '=');
    }
    return out;
}

} // namespace

bool raster_layout_png(const MathLayout& layout, uint32_t fg, std::string& data_uri_out) {
#if !defined(SR_MATH_HAS_STB_WRITE)
    (void)layout; (void)fg;
    return false;
#else
    if (!layout.ok || layout.width <= 0 || layout.height <= 0) return false;

    const int pad = 6;
    const int W = layout.width + pad * 2;
    const int H = layout.height + pad * 2;

    auto surface = SkSurfaces::Raster(
        SkImageInfo::Make(W, H, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType));
    if (!surface) return false;
    SkCanvas* c = surface->getCanvas();
    c->clear(SK_ColorTRANSPARENT);

    const uint8_t a = static_cast<uint8_t>(fg >> 24);
    const uint8_t r = static_cast<uint8_t>((fg >> 16) & 0xFF);
    const uint8_t g = static_cast<uint8_t>((fg >> 8) & 0xFF);
    const uint8_t b = static_cast<uint8_t>(fg & 0xFF);

    SkPaint paint;
    paint.setColor(SkColorSetARGB(a, r, g, b));
    paint.setAntiAlias(true);

    sk_sp<SkTypeface> tf = render::skia_detail::default_typeface(SkFontStyle::Normal());
    SkFont font(tf);

    for (const auto& op : layout.ops) {
        switch (op.kind) {
            case OpKind::Text: {
                font.setSize(SkIntToScalar(op.size));
                c->drawSimpleText(op.text.data(), op.text.size(),
                                  SkTextEncoding::kUTF8,
                                  SkIntToScalar(op.x + pad), SkIntToScalar(op.y + pad),
                                  font, paint);
                break;
            }
            case OpKind::HLine: {
                c->drawLine(SkIntToScalar(op.x1 + pad), SkIntToScalar(op.y1 + pad),
                            SkIntToScalar(op.x2 + pad), SkIntToScalar(op.y2 + pad), paint);
                break;
            }
            case OpKind::Radical: {
                // √ 字形 + 覆盖被开方体的顶线。
                font.setSize(SkIntToScalar(layout.height));
                const int base_y = op.y2 + pad - 4;
                c->drawSimpleText("√", 1, SkTextEncoding::kUTF8,
                                  SkIntToScalar(op.x + pad), SkIntToScalar(base_y),
                                  font, paint);
                c->drawLine(SkIntToScalar(op.x + pad + 14), SkIntToScalar(op.y + pad),
                            SkIntToScalar(op.x2 + pad), SkIntToScalar(op.y + pad), paint);
                break;
            }
        }
    }

    std::vector<uint8_t> px(static_cast<size_t>(W) * H * 4);
    SkImageInfo info = SkImageInfo::Make(W, H, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType);
    if (!surface->readPixels(info, px.data(), W * 4, 0, 0)) return false;

    int png_len = 0;
    unsigned char* png = stbi_write_png_to_mem(px.data(), W * 4, W, H, 4, &png_len);
    if (!png || png_len <= 0) return false;
    std::string png_bytes(reinterpret_cast<const char*>(png), static_cast<size_t>(png_len));
    std::free(png);

    data_uri_out = "data:image/png;base64," + b64_encode(png_bytes);
    return true;
#endif
}

} // namespace srmath
