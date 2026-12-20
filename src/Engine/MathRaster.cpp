// MathRaster.cpp —— 见 MathRaster.h。FreeType 文本 + 软件画线 + stb 内存 PNG 编码。
#include "MathRaster.h"
#include "../Render/SvgCache.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <lunasvg.h>

#include "../Render/SdlFont.h"

// stb_image_write 实现由后端 TU 提供（避免 LNK2005）；此处仅声明 to_mem。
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

inline int div255(int x) { return (x + 128 + ((x + 128) >> 8)) >> 8; }

struct Buf {
    std::vector<uint8_t> px;
    int W = 0, H = 0;
    uint8_t* row(int y) { return px.data() + static_cast<size_t>(y) * W * 4; }
};

// 以 alpha 覆盖把纯色混合到 (x,y)。
inline void blend(Buf& b, int x, int y, int a, uint8_t r, uint8_t g, uint8_t bl) {
    if (x < 0 || x >= b.W || y < 0 || y >= b.H || a <= 0) return;
    uint8_t* p = b.row(y) + x * 4;
    if (a >= 255) { p[0]=r; p[1]=g; p[2]=bl; p[3]=255; return; }
    const int inv = 255 - a;
    p[0] = static_cast<uint8_t>(div255(r*a + p[0]*inv));
    p[1] = static_cast<uint8_t>(div255(g*a + p[1]*inv));
    p[2] = static_cast<uint8_t>(div255(bl*a + p[2]*inv));
    p[3] = static_cast<uint8_t>(div255(a*255 + p[3]*inv));
}

// 画一个字形（缓存位图），返回 advance。baseline 为基线 y。
float blit_glyph(Buf& b, FT_Face face, FT_UInt gi, float px, float penx, float baseline,
                 uint8_t r, uint8_t g, uint8_t bl) {
    const render::sdl_detail::CachedGlyphPtr cg = render::sdl_detail::get_glyph(face, gi, px);
    if (!cg) return 0.0f;
    if (!cg->valid) return cg->advance_x;
    const int gx = static_cast<int>(std::lround(penx)) + cg->bitmap_left;
    const int gy = static_cast<int>(std::lround(baseline)) - cg->bitmap_top;
    for (int rr = 0; rr < cg->rows; ++rr) {
        const int yy = gy + rr;
        if (yy < 0 || yy >= b.H) continue;
        const uint8_t* src = cg->bitmap.data() + static_cast<size_t>(rr) * cg->pitch;
        for (int cc = 0; cc < cg->width; ++cc) {
            const int xx = gx + cc;
            if (xx < 0 || xx >= b.W) continue;
            blend(b, xx, yy, src[cc], r, g, bl);
        }
    }
    return cg->advance_x;
}

// 画 UTF-8 文本，返回总 advance。
float draw_text(Buf& b, FT_Face face, const std::string& text, float px,
                float penx, float baseline, uint8_t r, uint8_t g, uint8_t bl) {
    if (!face) return 0.0f;
    float w = 0.0f;
    size_t i = 0, n = text.size();
    while (i < n) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        uint32_t cp = c; size_t adv = 1;
        if (c < 0x80) { cp = c; adv = 1; }
        else if ((c & 0xE0) == 0xC0 && i+1 < n) { cp = ((c&0x1Fu)<<6)|(text[i+1]&0x3Fu); adv=2; }
        else if ((c & 0xF0) == 0xE0 && i+2 < n) { cp=((c&0x0Fu)<<12)|((text[i+1]&0x3Fu)<<6)|(text[i+2]&0x3Fu); adv=3; }
        else if ((c & 0xF8) == 0xF0 && i+3 < n) { cp=((c&0x07u)<<18)|((text[i+1]&0x3Fu)<<12)|((text[i+2]&0x3Fu)<<6)|(text[i+3]&0x3Fu); adv=4; }
        FT_UInt gi = render::sdl_detail::char_index(face, cp);
        w += blit_glyph(b, face, gi, px, penx + w, baseline, r, g, bl);
        i += adv;
    }
    return w;
}

// 粗线段：bbox 内按到线段距离 ≤ thick/2 覆盖（数学线条短，开销可接受）。
void draw_line(Buf& b, float x1, float y1, float x2, float y2, float thick,
               uint8_t r, uint8_t g, uint8_t bl) {
    const float half = std::max(0.5f, thick * 0.5f);
    const int bx0 = static_cast<int>(std::floor(std::min(x1,x2)-half));
    const int bx1 = static_cast<int>(std::ceil(std::max(x1,x2)+half));
    const int by0 = static_cast<int>(std::floor(std::min(y1,y2)-half));
    const int by1 = static_cast<int>(std::ceil(std::max(y1,y2)+half));
    const float dx = x2-x1, dy = y2-y1;
    const float len2 = dx*dx + dy*dy;
    for (int y = std::max(0,by0); y <= std::min(b.H-1,by1); ++y) {
        for (int x = std::max(0,bx0); x <= std::min(b.W-1,bx1); ++x) {
            const float px = x+0.5f, py = y+0.5f;
            float t = len2 > 0 ? ((px-x1)*dx + (py-y1)*dy)/len2 : 0.0f;
            t = std::clamp(t, 0.0f, 1.0f);
            const float cx = x1 + t*dx, cy = y1 + t*dy;
            const float ddx = px-cx, ddy = py-cy;
            const float dist = std::sqrt(ddx*ddx + ddy*ddy);
            if (dist <= half) blend(b, x, y, 255, r, g, bl);
            else if (dist < half+1.0f) blend(b, x, y, static_cast<int>((half+1.0f-dist)*255), r, g, bl);
        }
    }
}

} // namespace

bool raster_layout_png(const MathLayout& layout, uint32_t fg, std::string& data_uri_out) {
#if !defined(SR_MATH_HAS_STB_WRITE)
    (void)layout; (void)fg; (void)data_uri_out;
    return false;
#else
    if (!layout.ok || layout.width <= 0 || layout.height <= 0) return false;
    constexpr int kSS = 2;
    const int pad = kRasterPad;
    const int W = (layout.width + pad*2) * kSS;
    const int H = (layout.height + pad*2) * kSS;
    Buf b; b.W = W; b.H = H;
    b.px.assign(static_cast<size_t>(W)*H*4, 0);   // 透明背景

    const uint8_t a = static_cast<uint8_t>(fg >> 24);
    const uint8_t r = static_cast<uint8_t>((fg >> 16) & 0xFF);
    const uint8_t g = static_cast<uint8_t>((fg >> 8) & 0xFF);
    const uint8_t bl = static_cast<uint8_t>(fg & 0xFF);
    (void)a;

    FT_Face tfs[2][2];
    for (int bo = 0; bo < 2; ++bo)
        for (int it = 0; it < 2; ++it)
            tfs[bo][it] = render::sdl_detail::math_face(bo != 0, it != 0);

    int minX = 0, minY = 0;
    for (const auto& op : layout.ops) {
        switch (op.kind) {
            case OpKind::Text: minX = std::min(minX, op.x); minY = std::min(minY, op.y); break;
            case OpKind::HLine:
                minX = std::min(minX, std::min(op.x1, op.x2));
                minY = std::min(minY, std::min(op.y1, op.y2)); break;
            case OpKind::Radical:
                minX = std::min(minX, std::min(op.x, op.x2));
                minY = std::min(minY, std::min(op.y, op.y2)); break;
        }
    }
    auto sx = [&](int x) { return static_cast<float>((x - minX + pad) * kSS); };
    auto sy = [&](int y) { return static_cast<float>((y - minY + pad) * kSS); };

    // mathcolor：op 自带颜色优先（0 = 用调用方前景色）。
    auto op_rgb = [&](const MathOp& op, uint8_t& rr, uint8_t& gg, uint8_t& bb) {
        if (op.color == 0) { rr = r; gg = g; bb = bl; return; }
        rr = static_cast<uint8_t>((op.color >> 16) & 0xFF);
        gg = static_cast<uint8_t>((op.color >> 8) & 0xFF);
        bb = static_cast<uint8_t>(op.color & 0xFF);
    };

    for (const auto& op : layout.ops) {
        uint8_t orr = r, ogg = g, obb = bl;
        op_rgb(op, orr, ogg, obb);
        switch (op.kind) {
            case OpKind::Text: {
                FT_Face face = tfs[op.bold?1:0][op.italic?1:0];
                draw_text(b, face, op.text, static_cast<float>(op.size*kSS),
                          sx(op.x), sy(op.y), orr, ogg, obb);
                break;
            }
            case OpKind::HLine:
                draw_line(b, sx(op.x1), sy(op.y1), sx(op.x2), sy(op.y2),
                          static_cast<float>(std::max(1, op.thick)*kSS), orr, ogg, obb);
                break;
            case OpKind::Radical: {
                const int boxH = std::max(8, op.y2 - op.y);
                const int headW = std::max(10, op.size > 0 ? op.size : boxH);
                const int glyphFs = std::clamp(boxH, 10, headW*4/5);
                FT_Face face = tfs[0][0];
                const float fs = static_cast<float>(glyphFs*kSS);
                const float gw = draw_text(b, face, "\xE2\x88\x9A", fs,
                                           sx(op.x), sy(op.y2), orr, ogg, obb);
                const int glyphW = std::max(6, static_cast<int>(std::ceil(gw/kSS)));
                const int stemX = op.x + std::min(headW-2, std::max(2, glyphW-1));
                const int lineY = op.y + 1;
                int ascPx = glyphFs;   // 近似 ascent
                if (face) {
                    float asc = 0.0f;
                    if (render::sdl_detail::face_line_metrics(face, fs, &asc, nullptr))
                        ascPx = static_cast<int>(std::ceil(asc/kSS));
                }
                draw_line(b, sx(stemX), sy(lineY), sx(op.x2), sy(lineY),
                          static_cast<float>(kSS), orr, ogg, obb);
                const int glyphTop = op.y2 - std::max(2, ascPx);
                if (glyphTop > lineY + 2)
                    draw_line(b, sx(stemX), sy(lineY), sx(stemX), sy(glyphTop),
                              static_cast<float>(kSS), orr, ogg, obb);
                break;
            }
        }
    }

    int png_len = 0;
    unsigned char* png = stbi_write_png_to_mem(b.px.data(), W*4, W, H, 4, &png_len);
    if (!png || png_len <= 0) return false;
    std::string png_bytes(reinterpret_cast<const char*>(png), static_cast<size_t>(png_len));
    std::free(png);
    data_uri_out = "data:image/png;base64," + b64_encode(png_bytes);
    return true;
#endif
}

bool raster_svg_png(const std::string& svg_text, std::string& data_uri_out) {
#if !defined(SR_MATH_HAS_STB_WRITE)
    (void)svg_text; (void)data_uri_out;
    return false;
#else
    if (svg_text.empty()) return false;
    // 命名空间前缀（<svg:svg>）lunasvg 不认，与 SvgCache 同口径先归一
    const std::string normalized = render::normalize_svg_namespace(svg_text);
    auto doc = lunasvg::Document::loadFromData(normalized.data(), normalized.size());
    if (!doc) return false;
    auto bmp = doc->renderToBitmap();
    if (!bmp.valid() || bmp.width() <= 0 || bmp.height() <= 0) return false;
    const int W = bmp.width(), H = bmp.height();
    std::vector<uint8_t> px(bmp.data(), bmp.data() + static_cast<size_t>(W)*H*4);
    int png_len = 0;
    unsigned char* png = stbi_write_png_to_mem(px.data(), W*4, W, H, 4, &png_len);
    if (!png || png_len <= 0) return false;
    std::string png_bytes(reinterpret_cast<const char*>(png), static_cast<size_t>(png_len));
    std::free(png);
    data_uri_out = "data:image/png;base64," + b64_encode(png_bytes);
    return true;
#endif
}

} // namespace srmath
