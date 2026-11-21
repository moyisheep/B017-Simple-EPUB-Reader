#include "SoftwareBackend.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unordered_map>

#if defined(__has_include)
#if __has_include(<ft2build.h>)
#define SR_HAS_FREETYPE 1
#include <ft2build.h>
#include FT_FREETYPE_H
#endif
#endif

// PNG 导出：stb_image_write（vcpkg stb 端口）。实现宏只在本 TU 定义一次。
#if defined(__has_include)
#if __has_include(<stb_image_write.h>)
#define SR_HAS_STB_WRITE 1
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#endif
#endif

namespace render {

namespace {

// 5x7 ASCII bitmap font (0x20..0x7E), 5 columns per char, bit 0 = top row, bit 6 = bottom row
static const std::uint8_t kFont5x7[95][5] = {
    {0x00,0x00,0x00,0x00,0x00}, // ' '
    {0x00,0x00,0x5F,0x00,0x00}, // '!'
    {0x00,0x07,0x00,0x07,0x00}, // '"'
    {0x14,0x7F,0x14,0x7F,0x14}, // '#'
    {0x24,0x2A,0x7F,0x2A,0x12}, // '$'
    {0x23,0x13,0x08,0x64,0x62}, // '%'
    {0x36,0x49,0x55,0x22,0x50}, // '&'
    {0x00,0x05,0x03,0x00,0x00}, // "'"
    {0x00,0x1C,0x22,0x41,0x00}, // '('
    {0x00,0x41,0x22,0x1C,0x00}, // ')'
    {0x14,0x08,0x3E,0x08,0x14}, // '*'
    {0x08,0x08,0x3E,0x08,0x08}, // '+'
    {0x00,0x50,0x30,0x00,0x00}, // ','
    {0x08,0x08,0x08,0x08,0x08}, // '-'
    {0x00,0x60,0x60,0x00,0x00}, // '.'
    {0x20,0x10,0x08,0x04,0x02}, // '/'
    {0x3E,0x51,0x49,0x45,0x3E}, // '0'
    {0x00,0x42,0x7F,0x40,0x00}, // '1'
    {0x42,0x61,0x51,0x49,0x46}, // '2'
    {0x21,0x41,0x45,0x4B,0x31}, // '3'
    {0x18,0x14,0x12,0x7F,0x10}, // '4'
    {0x27,0x45,0x45,0x45,0x39}, // '5'
    {0x3C,0x4A,0x49,0x49,0x30}, // '6'
    {0x01,0x71,0x09,0x05,0x03}, // '7'
    {0x36,0x49,0x49,0x49,0x36}, // '8'
    {0x06,0x49,0x49,0x29,0x1E}, // '9'
    {0x00,0x36,0x36,0x00,0x00}, // ':'
    {0x00,0x56,0x36,0x00,0x00}, // ';'
    {0x08,0x14,0x22,0x41,0x00}, // '<'
    {0x14,0x14,0x14,0x14,0x14}, // '='
    {0x00,0x41,0x22,0x14,0x08}, // '>'
    {0x02,0x01,0x51,0x09,0x06}, // '?'
    {0x32,0x49,0x79,0x41,0x3E}, // '@'
    {0x7E,0x11,0x11,0x11,0x7E}, // 'A'
    {0x7F,0x49,0x49,0x49,0x36}, // 'B'
    {0x3E,0x41,0x41,0x41,0x22}, // 'C'
    {0x7F,0x41,0x41,0x22,0x1C}, // 'D'
    {0x7F,0x49,0x49,0x49,0x41}, // 'E'
    {0x7F,0x09,0x09,0x09,0x01}, // 'F'
    {0x3E,0x41,0x49,0x49,0x7A}, // 'G'
    {0x7F,0x08,0x08,0x08,0x7F}, // 'H'
    {0x00,0x41,0x7F,0x41,0x00}, // 'I'
    {0x20,0x40,0x41,0x3F,0x01}, // 'J'
    {0x7F,0x08,0x14,0x22,0x41}, // 'K'
    {0x7F,0x40,0x40,0x40,0x40}, // 'L'
    {0x7F,0x02,0x0C,0x02,0x7F}, // 'M'
    {0x7F,0x04,0x08,0x10,0x7F}, // 'N'
    {0x3E,0x41,0x41,0x41,0x3E}, // 'O'
    {0x7F,0x09,0x09,0x09,0x06}, // 'P'
    {0x3E,0x41,0x51,0x21,0x5E}, // 'Q'
    {0x7F,0x09,0x19,0x29,0x46}, // 'R'
    {0x46,0x49,0x49,0x49,0x31}, // 'S'
    {0x01,0x01,0x7F,0x01,0x01}, // 'T'
    {0x3F,0x40,0x40,0x40,0x3F}, // 'U'
    {0x1F,0x20,0x40,0x20,0x1F}, // 'V'
    {0x3F,0x40,0x38,0x40,0x3F}, // 'W'
    {0x63,0x14,0x08,0x14,0x63}, // 'X'
    {0x07,0x08,0x70,0x08,0x07}, // 'Y'
    {0x61,0x51,0x49,0x45,0x43}, // 'Z'
    {0x00,0x7F,0x41,0x41,0x00}, // '['
    {0x02,0x04,0x08,0x10,0x20}, // '\'
    {0x00,0x41,0x41,0x7F,0x00}, // ']'
    {0x04,0x02,0x01,0x02,0x04}, // '^'
    {0x40,0x40,0x40,0x40,0x40}, // '_'
    {0x00,0x01,0x02,0x04,0x00}, // '`'
    {0x20,0x54,0x54,0x54,0x78}, // 'a'
    {0x7F,0x48,0x44,0x44,0x38}, // 'b'
    {0x38,0x44,0x44,0x44,0x20}, // 'c'
    {0x38,0x44,0x44,0x48,0x7F}, // 'd'
    {0x38,0x54,0x54,0x54,0x18}, // 'e'
    {0x08,0x7E,0x09,0x01,0x02}, // 'f'
    {0x0C,0x52,0x52,0x52,0x3E}, // 'g'
    {0x7F,0x08,0x04,0x04,0x78}, // 'h'
    {0x00,0x44,0x7D,0x40,0x00}, // 'i'
    {0x20,0x40,0x44,0x3D,0x00}, // 'j'
    {0x7F,0x10,0x28,0x44,0x00}, // 'k'
    {0x00,0x41,0x7F,0x40,0x00}, // 'l'
    {0x7C,0x04,0x18,0x04,0x78}, // 'm'
    {0x7C,0x08,0x04,0x04,0x78}, // 'n'
    {0x38,0x44,0x44,0x44,0x38}, // 'o'
    {0x7C,0x14,0x14,0x14,0x08}, // 'p'
    {0x08,0x14,0x14,0x18,0x7C}, // 'q'
    {0x7C,0x08,0x04,0x04,0x08}, // 'r'
    {0x48,0x54,0x54,0x54,0x20}, // 's'
    {0x04,0x3F,0x44,0x40,0x20}, // 't'
    {0x3C,0x40,0x40,0x20,0x7C}, // 'u'
    {0x1C,0x20,0x40,0x20,0x1C}, // 'v'
    {0x3C,0x40,0x30,0x40,0x3C}, // 'w'
    {0x44,0x28,0x10,0x28,0x44}, // 'x'
    {0x0C,0x50,0x50,0x50,0x3C}, // 'y'
    {0x44,0x64,0x54,0x4C,0x44}, // 'z'
    {0x00,0x08,0x36,0x41,0x00}, // '{'
    {0x00,0x00,0x7F,0x00,0x00}, // '|'
    {0x00,0x41,0x36,0x08,0x00}, // '}'
    {0x10,0x08,0x08,0x10,0x08}  // '~'
};

uint32_t next_utf8_cp(const char*& p) {
    const unsigned char c = static_cast<unsigned char>(*p);
    if (c < 0x80) { ++p; return c; }
    if ((c & 0xE0) == 0xC0 && p[1]) {
        uint32_t cp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(p[1]) & 0x3F);
        p += 2;
        return cp;
    }
    if ((c & 0xF0) == 0xE0 && p[1] && p[2]) {
        uint32_t cp = ((c & 0x0F) << 12) |
                      ((static_cast<unsigned char>(p[1]) & 0x3F) << 6) |
                      (static_cast<unsigned char>(p[2]) & 0x3F);
        p += 3;
        return cp;
    }
    if ((c & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
        uint32_t cp = ((c & 0x07) << 18) |
                      ((static_cast<unsigned char>(p[1]) & 0x3F) << 12) |
                      ((static_cast<unsigned char>(p[2]) & 0x3F) << 6) |
                      (static_cast<unsigned char>(p[3]) & 0x3F);
        p += 4;
        return cp;
    }
    ++p;
    return 0xFFFD;
}

#ifdef SR_HAS_FREETYPE
struct SharedFreeType {
    FT_Library lib = nullptr;
    FT_Face    face = nullptr;

    SharedFreeType() {
        if (FT_Init_FreeType(&lib) != 0) return;
        static const char* kCandidates[] = {
            "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
            "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
            "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc",
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
            "C:/Windows/Fonts/msyh.ttc",
            "C:/Windows/Fonts/segoeui.ttf"
        };
        for (const char* path : kCandidates) {
            if (std::filesystem::exists(path) && FT_New_Face(lib, path, 0, &face) == 0)
                break;
        }
    }
    ~SharedFreeType() {
        if (face) FT_Done_Face(face);
        if (lib) FT_Done_FreeType(lib);
    }
};

SharedFreeType& shared_ft() {
    static SharedFreeType ft;
    return ft;
}
#endif

class SoftwareMetrics final : public IMetrics {
public:
    litehtml::uint_ptr create_font(const litehtml::font_description& descr,
                                   litehtml::font_metrics* fm) override
    {
        if (!fm) return 0;
        const float sz = (static_cast<float>(descr.size) > 0.0f) ? static_cast<float>(descr.size) : 16.0f;

#ifdef SR_HAS_FREETYPE
        auto& ft = shared_ft();
        if (ft.face && FT_Set_Pixel_Sizes(ft.face, 0, static_cast<FT_UInt>(std::max(1.0f, sz))) == 0) {
            const auto& m = ft.face->size->metrics;
            fm->font_size = sz;
            fm->ascent = static_cast<float>(m.ascender >> 6);
            fm->descent = static_cast<float>(-m.descender >> 6);
            fm->height = static_cast<float>(m.height >> 6);
            if (static_cast<float>(fm->height) <= 0.0f) fm->height = sz * 1.2f;
            fm->x_height = sz * 0.5f;
            fm->ch_width = sz * 0.6f;
            fm->sub_shift = sz / 5.0f;
            fm->super_shift = sz / 3.0f;
            fm->draw_spaces = true;
        } else
#endif
        {
            fm->font_size = sz;
            fm->ascent = sz * 0.8f;
            fm->descent = sz * 0.2f;
            fm->height = sz * 1.2f;
            fm->x_height = sz * 0.5f;
            fm->ch_width = sz * 0.6f;
            fm->sub_shift = sz / 5.0f;
            fm->super_shift = sz / 3.0f;
            fm->draw_spaces = true;
        }

        const litehtml::uint_ptr handle = next_id_++;
        FontEntry entry;
        entry.size = sz;
        entry.key = descr.family + "|" + std::to_string(static_cast<int>(sz)) + "|" +
                    std::to_string(descr.weight) + "|" + std::to_string(static_cast<int>(descr.style));
        fonts_.emplace(handle, std::move(entry));
        return handle;
    }

    void delete_font(litehtml::uint_ptr hFont) override {
        fonts_.erase(hFont);
    }

    litehtml::pixel_t text_width(const char* text, litehtml::uint_ptr hFont) override {
        if (!text || !*text || !hFont) return 0;
        auto it = fonts_.find(hFont);
        if (it == fonts_.end()) return 0;

        const std::string cache_key = it->second.key + "|" + text;
        if (auto cit = width_cache_.find(cache_key); cit != width_cache_.end())
            return cit->second;

        const float sz = it->second.size;
        float w = 0.0f;

#ifdef SR_HAS_FREETYPE
        auto& ft = shared_ft();
        if (ft.face && FT_Set_Pixel_Sizes(ft.face, 0, static_cast<FT_UInt>(std::max(1.0f, sz))) == 0) {
            const char* p = text;
            while (*p) {
                const uint32_t cp = next_utf8_cp(p);
                if (FT_Load_Char(ft.face, cp, FT_LOAD_DEFAULT) == 0) {
                    w += static_cast<float>(ft.face->glyph->advance.x >> 6);
                } else {
                    w += (cp < 0x80) ? (sz * 0.55f) : sz;
                }
            }
            width_cache_.emplace(cache_key, w);
            return w;
        }
#endif

        const char* p = text;
        while (*p) {
            const uint32_t cp = next_utf8_cp(p);
            if (cp < 0x80) w += (cp == ' ') ? (sz * 0.3f) : (sz * 0.55f);
            else w += sz;
        }
        width_cache_.emplace(cache_key, w);
        return w;
    }

    litehtml::pixel_t pt_to_px(float pt) const override {
        return pt * 96.0f / 72.0f;
    }

    litehtml::pixel_t get_default_font_size() const override { return 16.0f; }
    const char* get_default_font_name() const override { return "DejaVu Sans"; }

    bool add_private_font_memory(const std::uint8_t* /*data*/, std::size_t /*size*/) override { return true; }
    bool add_private_font_file(const wchar_t* /*path*/) override { return true; }
    void reset_font_cache() override {
        fonts_.clear();
        width_cache_.clear();
    }

private:
    struct FontEntry {
        float size = 16.0f;
        std::string key;
    };
    litehtml::uint_ptr next_id_ = 1;
    std::unordered_map<litehtml::uint_ptr, FontEntry> fonts_;
    std::unordered_map<std::string, float> width_cache_;
};

} // namespace

SoftwareRenderTarget::SoftwareRenderTarget(int width_px, int height_px) {
    begin(width_px, height_px);
}

bool SoftwareRenderTarget::begin(int width_px, int height_px) {
    width_ = std::max(1, width_px);
    height_ = std::max(1, height_px);
    pixels_.assign(static_cast<std::size_t>(width_) * height_ * 4, 255);
    clips_.clear();
    reset_transform();
    return true;
}

void SoftwareRenderTarget::end() {}
void SoftwareRenderTarget::present() {}

void SoftwareRenderTarget::set_transform_scale(float sx, float sy, float origin_x, float origin_y) {
    sx_ = sx; sy_ = sy; ox_ = origin_x; oy_ = origin_y;
}

void SoftwareRenderTarget::reset_transform() {
    sx_ = 1.0f; sy_ = 1.0f; ox_ = 0.0f; oy_ = 0.0f;
}

void SoftwareRenderTarget::set_dpi(float /*dpi_x*/, float /*dpi_y*/) {
    // 软件光栅按像素缓冲工作，无 DPI 概念（对齐 D2DBackend::set_dpi 的接口位）
}

void SoftwareRenderTarget::get_desktop_dpi(float& dpi_x, float& dpi_y) {
    dpi_x = 96.0f; dpi_y = 96.0f;   // 无头通道恒 96 基准
}

void SoftwareRenderTarget::resize(int width_px, int height_px) {
    // 重建像素缓冲（D2D 侧为 ResizeBuffers + 重绑目标位图）
    begin(width_px, height_px);
}

SoftwareRenderTarget::ClipRect SoftwareRenderTarget::current_clip() const {
    if (clips_.empty()) return { 0, 0, width_, height_ };
    return clips_.back();
}

void SoftwareRenderTarget::blend_pixel(int x, int y, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
    const ClipRect c = current_clip();
    if (x < c.x0 || x >= c.x1 || y < c.y0 || y >= c.y1) return;
    if (a == 0) return;
    std::size_t idx = (static_cast<std::size_t>(y) * width_ + x) * 4;
    if (a == 255) {
        pixels_[idx + 0] = r;
        pixels_[idx + 1] = g;
        pixels_[idx + 2] = b;
        pixels_[idx + 3] = 255;
    } else {
        const float af = a / 255.0f;
        const float inv = 1.0f - af;
        pixels_[idx + 0] = static_cast<std::uint8_t>(r * af + pixels_[idx + 0] * inv);
        pixels_[idx + 1] = static_cast<std::uint8_t>(g * af + pixels_[idx + 1] * inv);
        pixels_[idx + 2] = static_cast<std::uint8_t>(b * af + pixels_[idx + 2] * inv);
        pixels_[idx + 3] = 255;
    }
}

void SoftwareRenderTarget::clear_background(const litehtml::web_color& color) {
    for (std::size_t i = 0; i < pixels_.size(); i += 4) {
        pixels_[i + 0] = color.red;
        pixels_[i + 1] = color.green;
        pixels_[i + 2] = color.blue;
        pixels_[i + 3] = color.alpha;
    }
}

void SoftwareRenderTarget::clear_now(const litehtml::web_color& color) {
    // 对齐 D2DBackend::clear_now（独立 BeginDraw/Clear/EndDraw）——软件侧同整幅填充
    clear_background(color);
}

void SoftwareRenderTarget::fill_rect(float x, float y, float w, float h, const litehtml::web_color& color) {
    const int x0 = static_cast<int>(std::floor((x - ox_) * sx_ + ox_));
    const int y0 = static_cast<int>(std::floor((y - oy_) * sy_ + oy_));
    const int x1 = static_cast<int>(std::ceil((x + w - ox_) * sx_ + ox_));
    const int y1 = static_cast<int>(std::ceil((y + h - oy_) * sy_ + oy_));
    const ClipRect c = current_clip();
    const int cx0 = std::max(x0, c.x0), cy0 = std::max(y0, c.y0);
    const int cx1 = std::min(x1, c.x1), cy1 = std::min(y1, c.y1);
    for (int py = cy0; py < cy1; ++py)
        for (int px = cx0; px < cx1; ++px)
            blend_pixel(px, py, color.red, color.green, color.blue, color.alpha);
}

void SoftwareRenderTarget::draw_text(litehtml::uint_ptr /*hFont*/, const char* text,
                                     const litehtml::web_color& color,
                                     const litehtml::position& pos) {
    // TODO(Skia 批次)：忽略 hFont 的 family/weight/style（共享单 FreeType face，
    // 粗斜体不合成）——batch7 缺口 #3 保持现状
    if (!text || !*text || static_cast<float>(pos.width) <= 0.0f || static_cast<float>(pos.height) <= 0.0f) return;

#ifdef SR_HAS_FREETYPE
    auto& ft = shared_ft();
    const float px_sz = std::max(8.0f, static_cast<float>(pos.height) * 0.82f * sy_);
    if (ft.face && FT_Set_Pixel_Sizes(ft.face, 0, static_cast<FT_UInt>(px_sz)) == 0) {
        float pen_x = (static_cast<float>(pos.x) - ox_) * sx_ + ox_;
        const float baseline_y = ((static_cast<float>(pos.y) + static_cast<float>(pos.height) * 0.8f) - oy_) * sy_ + oy_;
        const char* p = text;
        while (*p) {
            const uint32_t cp = next_utf8_cp(p);
            if (FT_Load_Char(ft.face, cp, FT_LOAD_RENDER) != 0) continue;
            const FT_GlyphSlot g = ft.face->glyph;
            const int gx = static_cast<int>(std::round(pen_x)) + g->bitmap_left;
            const int gy = static_cast<int>(std::round(baseline_y)) - g->bitmap_top;
            for (unsigned int row = 0; row < g->bitmap.rows; ++row) {
                for (unsigned int col = 0; col < g->bitmap.width; ++col) {
                    const std::uint8_t cov = g->bitmap.buffer[row * g->bitmap.pitch + col];
                    if (cov > 0) {
                        const std::uint8_t a = static_cast<std::uint8_t>((static_cast<unsigned>(cov) * color.alpha) / 255u);
                        blend_pixel(gx + static_cast<int>(col), gy + static_cast<int>(row),
                                    color.red, color.green, color.blue, a);
                    }
                }
            }
            pen_x += static_cast<float>(g->advance.x >> 6);
        }
        return;
    }
#endif

    // 无 FreeType 时使用内置 5x7 ASCII 位图字体 + CJK 占位字框
    const float sz = std::max(8.0f, static_cast<float>(pos.height) / 1.2f);
    const float glyph_h = std::max(7.0f, sz * 0.85f);
    const float gy0 = static_cast<float>(pos.y) + (static_cast<float>(pos.height) - glyph_h) * 0.5f;
    float pen_x = static_cast<float>(pos.x);
    const char* p = text;
    while (*p) {
        const uint32_t cp = next_utf8_cp(p);
        if (cp == ' ') {
            pen_x += sz * 0.3f;
        } else if (cp >= 0x20 && cp <= 0x7E) {
            const float adv = sz * 0.55f;
            const float gw = std::max(5.0f, adv * 0.88f);
            const auto& cols = kFont5x7[cp - 0x20];
            for (int c = 0; c < 5; ++c) {
                for (int r = 0; r < 7; ++r) {
                    if (cols[c] & (1u << r)) {
                        const float px = pen_x + (static_cast<float>(c) / 5.0f) * gw;
                        const float py = gy0 + (static_cast<float>(r) / 7.0f) * glyph_h;
                        const float pw = std::max(1.0f, gw / 5.0f);
                        const float ph = std::max(1.0f, glyph_h / 7.0f);
                        fill_rect(px, py, pw, ph, color);
                    }
                }
            }
            pen_x += adv;
        } else if (cp < 0x80) {
            pen_x += sz * 0.55f;
        } else {
            // CJK / 非 ASCII 字符：绘制标准字框以便观察换行与排版
            const float gw = std::max(6.0f, sz * 0.82f);
            const float pad = (sz - gw) * 0.5f;
            const float bx = pen_x + pad;
            const float by = gy0;
            const float t = std::max(1.0f, sz * 0.10f);
            fill_rect(bx, by, gw, t, color);
            fill_rect(bx, by + glyph_h - t, gw, t, color);
            fill_rect(bx, by, t, glyph_h, color);
            fill_rect(bx + gw - t, by, t, glyph_h, color);
            fill_rect(bx + gw * 0.25f, by + glyph_h * 0.45f, gw * 0.5f, t, color);
            pen_x += sz;
        }
    }
}

void SoftwareRenderTarget::draw_image_rgba(float x, float y, float w, float h,
                                           const std::uint8_t* rgba_src, std::size_t stride) {
    if (!rgba_src || w <= 0 || h <= 0) return;
    const int dst_w = static_cast<int>(w * sx_);
    const int dst_h = static_cast<int>(h * sy_);
    const int dx0 = static_cast<int>((x - ox_) * sx_ + ox_);
    const int dy0 = static_cast<int>((y - oy_) * sy_ + oy_);
    for (int py = 0; py < dst_h; ++py) {
        const int sy_idx = static_cast<int>(py / sy_);
        const std::uint8_t* row = rgba_src + static_cast<std::size_t>(sy_idx) * stride;
        for (int px = 0; px < dst_w; ++px) {
            const int sx_idx = static_cast<int>(px / sx_);
            const std::uint8_t* p = row + sx_idx * 4;
            blend_pixel(dx0 + px, dy0 + py, p[0], p[1], p[2], p[3]);
        }
    }
}

void SoftwareRenderTarget::draw_image(const litehtml::background_layer& layer, const std::string& key,
                                      const std::uint8_t* rgba, std::size_t stride,
                                      int img_w_px, int img_h_px) {
    // TODO(Skia 批次)：带图章节离屏导出（batch7 缺口 #1 保持现状）——
    // 容器侧 draw_image 已把解码帧送达后端，此处补 cover-fit 缩放绘制即可。
    (void)layer; (void)key; (void)rgba; (void)stride; (void)img_w_px; (void)img_h_px;
}

void SoftwareRenderTarget::draw_solid_fill(const litehtml::background_layer& layer,
                                           const litehtml::web_color& color) {
    // TODO(Skia 批次)：border_radius 圆角未实现（batch7 缺口 #2）——按矩形填充
    fill_rect(static_cast<float>(layer.border_box.x), static_cast<float>(layer.border_box.y),
              static_cast<float>(layer.border_box.width), static_cast<float>(layer.border_box.height),
              color);
}

void SoftwareRenderTarget::clear_device_caches() {
    // 无 GPU 位图/画刷缓存（像素缓冲由 begin 重建）；对齐接口位，无操作
}

bool SoftwareRenderTarget::snapshot_png(const std::wstring& path) {
    // 接口统一宽字符入口；软件光栅无交换链，直接落当前像素缓冲
    std::string narrow;
    narrow.reserve(path.size());
    for (wchar_t ch : path) narrow.push_back(static_cast<char>(ch));
    return save_png(narrow);
}

void SoftwareRenderTarget::draw_borders(const litehtml::borders& bdrs,
                                        const litehtml::position& draw_pos, bool /*root*/) {
    // TODO(Skia 批次)：忽略圆角半径与边框样式（batch7 缺口 #2）——矩形色带保持现状
    if (static_cast<float>(bdrs.top.width) > 0.0f)
        fill_rect(static_cast<float>(draw_pos.left()), static_cast<float>(draw_pos.top()),
                  static_cast<float>(draw_pos.width), static_cast<float>(bdrs.top.width), bdrs.top.color);
    if (static_cast<float>(bdrs.bottom.width) > 0.0f)
        fill_rect(static_cast<float>(draw_pos.left()), static_cast<float>(draw_pos.bottom() - bdrs.bottom.width),
                  static_cast<float>(draw_pos.width), static_cast<float>(bdrs.bottom.width), bdrs.bottom.color);
    if (static_cast<float>(bdrs.left.width) > 0.0f)
        fill_rect(static_cast<float>(draw_pos.left()), static_cast<float>(draw_pos.top()),
                  static_cast<float>(bdrs.left.width), static_cast<float>(draw_pos.height), bdrs.left.color);
    if (static_cast<float>(bdrs.right.width) > 0.0f)
        fill_rect(static_cast<float>(draw_pos.right() - bdrs.right.width), static_cast<float>(draw_pos.top()),
                  static_cast<float>(bdrs.right.width), static_cast<float>(draw_pos.height), bdrs.right.color);
}

void SoftwareRenderTarget::draw_list_marker(const litehtml::list_marker& marker) {
    // TODO(Skia 批次)：仅画矩形色块（batch7 缺口 #4）——disc/circle/other 未区分
    fill_rect(static_cast<float>(marker.pos.x), static_cast<float>(marker.pos.y),
              static_cast<float>(marker.pos.width), static_cast<float>(marker.pos.height), marker.color);
}

void SoftwareRenderTarget::draw_linear_gradient(const litehtml::background_layer::linear_gradient& g,
                                                const litehtml::background_layer& layer) {
    // TODO(Skia 批次)：只填首色 stop，无真实渐变（batch7 缺口 #2）
    if (!g.color_points.empty())
        fill_rect(static_cast<float>(layer.border_box.x), static_cast<float>(layer.border_box.y),
                  static_cast<float>(layer.border_box.width), static_cast<float>(layer.border_box.height),
                  g.color_points.front().color);
}

void SoftwareRenderTarget::draw_radial_gradient(const litehtml::background_layer::radial_gradient& g,
                                                const litehtml::background_layer& layer) {
    // TODO(Skia 批次)：只填首色 stop，无真实径向渐变（batch7 缺口 #2）
    if (!g.color_points.empty())
        fill_rect(static_cast<float>(layer.border_box.x), static_cast<float>(layer.border_box.y),
                  static_cast<float>(layer.border_box.width), static_cast<float>(layer.border_box.height),
                  g.color_points.front().color);
}

void SoftwareRenderTarget::draw_conic_gradient(const litehtml::background_layer::conic_gradient& g,
                                               const litehtml::background_layer& layer) {
    // TODO(Skia 批次)：只填首色 stop，无真实锥形渐变（batch7 缺口 #2）
    if (!g.color_points.empty())
        fill_rect(static_cast<float>(layer.border_box.x), static_cast<float>(layer.border_box.y),
                  static_cast<float>(layer.border_box.width), static_cast<float>(layer.border_box.height),
                  g.color_points.front().color);
}

void SoftwareRenderTarget::push_clip(const litehtml::position& pos,
                                     const litehtml::border_radiuses& /*radius*/) {
    // TODO(Skia 批次)：忽略圆角半径（batch7 缺口 #2）——矩形裁剪保持现状
    const ClipRect cur = current_clip();
    const int x0 = std::max(cur.x0, static_cast<int>(std::floor((static_cast<float>(pos.left()) - ox_) * sx_ + ox_)));
    const int y0 = std::max(cur.y0, static_cast<int>(std::floor((static_cast<float>(pos.top()) - oy_) * sy_ + oy_)));
    const int x1 = std::min(cur.x1, static_cast<int>(std::ceil((static_cast<float>(pos.right()) - ox_) * sx_ + ox_)));
    const int y1 = std::min(cur.y1, static_cast<int>(std::ceil((static_cast<float>(pos.bottom()) - oy_) * sy_ + oy_)));
    clips_.push_back({ x0, y0, std::max(x0, x1), std::max(y0, y1) });
}

void SoftwareRenderTarget::pop_clip() {
    if (!clips_.empty()) clips_.pop_back();
}

bool SoftwareRenderTarget::save_ppm(const std::string& path) const {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f << "P6\n" << width_ << " " << height_ << "\n255\n";
    for (std::size_t i = 0; i < pixels_.size(); i += 4) {
        f.put(static_cast<char>(pixels_[i + 0]));
        f.put(static_cast<char>(pixels_[i + 1]));
        f.put(static_cast<char>(pixels_[i + 2]));
    }
    return true;
}

bool SoftwareRenderTarget::save_png(const std::string& path) const {
#ifdef SR_HAS_STB_WRITE
    if (pixels_.empty() || width_ <= 0 || height_ <= 0) return false;
    return stbi_write_png(path.c_str(), width_, height_, 4,
                          pixels_.data(), width_ * 4) != 0;
#else
    (void)path;
    return false;
#endif
}

std::unique_ptr<IMetrics> create_software_metrics() {
    return std::make_unique<SoftwareMetrics>();
}

std::unique_ptr<SoftwareRenderTarget> create_software_target(int width_px, int height_px) {
    return std::make_unique<SoftwareRenderTarget>(width_px, height_px);
}

} // namespace render
