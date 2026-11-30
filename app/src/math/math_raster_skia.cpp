// MathRasterSkia.cpp —— 见 MathRasterSkia.h。Skia 离屏光栅 + stb 内存 PNG 编码。
#include "math_raster_skia.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <lunasvg.h>

#include "include/core/SkCanvas.h"
#include "include/core/SkColor.h"
#include "skia_metrics.h"
#include "include/core/SkFont.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRect.h"
#include "include/core/SkSurface.h"
#include "include/core/SkFontTypes.h"
#include "include/core/SkTypeface.h"
#include "include/core/SkTextBlob.h"

// stb_image_write 实现归属后端 TU（SkiaBackend/SoftwareBackend）或独立 stb_write_impl.cpp；
// 本 TU 不定义实现，避免同链时 LNK2005 多重定义。to_mem 为 impl-only 辅助函数，
// 头文件在未开 IMPLEMENTATION 时不暴露原型，这里手动声明，符号由实现 TU 提供。
#if defined(__has_include)
#if __has_include(<stb_image_write.h>)
#define SR_MATH_HAS_STB_WRITE 1
extern "C" unsigned char* stbi_write_png_to_mem(const unsigned char* pixels,
                                                int stride_bytes, int x, int y,
                                                int n, int* out_len);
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

    // 布局图元基线坐标在嵌套 seq/分式对齐时会出现负值（相对各自盒子原点）；
    // 光栅侧归一化到非负，避免整段被画布顶部/左侧裁掉。
    int minX = 0, minY = 0;
    for (const auto& op : layout.ops) {
        minX = std::min(minX, std::min(op.x, std::min(op.x1, op.x2)));
        minY = std::min(minY, std::min(op.y, std::min(op.y1, op.y2)));
    }

    for (const auto& op : layout.ops) {
        switch (op.kind) {
            case OpKind::Text: {
                font.setSize(SkIntToScalar(op.size));
                auto blob = SkTextBlob::MakeFromText(op.text.data(), op.text.size(),
                                                     font, SkTextEncoding::kUTF8);
                if (blob)
                    c->drawTextBlob(blob.get(), SkIntToScalar(op.x - minX + pad),
                                    SkIntToScalar(op.y - minY + pad), paint);
                break;
            }
            case OpKind::HLine: {
                c->drawLine(SkIntToScalar(op.x1 - minX + pad), SkIntToScalar(op.y1 - minY + pad),
                            SkIntToScalar(op.x2 - minX + pad), SkIntToScalar(op.y2 - minY + pad), paint);
                break;
            }
            case OpKind::Radical: {
                // √ 字形 + 覆盖被开方体的顶线。
                font.setSize(SkIntToScalar(layout.height));
                auto blob = SkTextBlob::MakeFromText("√", 3, font, SkTextEncoding::kUTF8);
                if (blob)
                    c->drawTextBlob(blob.get(), SkIntToScalar(op.x - minX + pad),
                                    SkIntToScalar(op.y2 - minY + pad - 4), paint);
                c->drawLine(SkIntToScalar(op.x - minX + pad + 14), SkIntToScalar(op.y - minY + pad),
                            SkIntToScalar(op.x2 - minX + pad), SkIntToScalar(op.y - minY + pad), paint);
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

bool raster_svg_png(const std::string& svg_text, std::string& data_uri_out) {
#if !defined(SR_MATH_HAS_STB_WRITE)
    (void)svg_text;
    return false;
#else
    if (svg_text.empty()) return false;
    auto doc = lunasvg::Document::loadFromData(svg_text.data(), svg_text.size());
    if (!doc) return false;
    auto bmp = doc->renderToBitmap();
    if (!bmp.valid() || bmp.width() <= 0 || bmp.height() <= 0) return false;
    const int W = bmp.width();
    const int H = bmp.height();
    std::vector<uint8_t> px(bmp.data(), bmp.data() + static_cast<size_t>(W) * H * 4);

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
