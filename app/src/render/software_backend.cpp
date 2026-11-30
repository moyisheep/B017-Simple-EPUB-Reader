#include "software_backend.h"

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

// 图片解码（batch22：batch7 缺口 #1 接线）：stb_image 声明。实现已在 core 的
// Book/stb_image_impl.cpp（STB_IMAGE_IMPLEMENTATION + STBI_NO_STDIO 唯一定义）
// ——本 TU 只取声明并链接，绝不能重复定义实现宏。STBI_NO_STDIO 与实现 TU 对齐
//（仅暴露内存接口 stbi_load_from_memory/stbi_info_from_memory）。
#if defined(__has_include)
#if __has_include(<stb_image.h>)
#define SR_HAS_STB_IMAGE 1
#define STBI_NO_STDIO
#include <stb_image.h>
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

// hFont → create_font 登记字号（SoftwareMetrics 与 SoftwareRenderTarget 同 TU
// 共享的注册表）。batch7 缺口 #5（字距漂移/空格塌缩）根因：draw_text 原先从
// pos.height*0.82 反推光栅字号，与 text_width 所用的 create_font 字号不一致
//（MSYH 行高 ≈1.29×字号 → 绘制比测量宽 ~5%，词墨迹吞掉后随空格宽）——draw_text
// 改从注册表取与 text_width 同源字号，两侧逐字 advance 累计口径一致（均 >>6 取整）。
// 进程级字体句柄注册表：SoftwareMetrics 登记、SoftwareRenderTarget 消费，生命周期
// 必须覆盖所有 litehtml 文档的析构——document::~document 会对每个字体回调
// delete_font()。若直接用函数内 static 容器，退出阶段它可能先于持有 document 的
// 全局 HostState 被析构（跨 TU 静态对象析构顺序不确定），随后 delete_font 访问已
// 销毁 map 的空桶而触发 c0000005（实测 sr_crash_20261130-203418.dmp）。故改为堆上
// 永不释放的单例：函数内 static 仅持有指针（其析构不 delete 堆对象），map 存活到
// 进程结束由 OS 回收，彻底消除静态析构顺序灾难。
std::unordered_map<litehtml::uint_ptr, float>& font_size_registry() {
    static auto* reg = new std::unordered_map<litehtml::uint_ptr, float>();
    return *reg;
}

// A2-1：hFont → text-decoration 登记（与字号注册表同所有权模式：metrics 登记、
// target 消费）。line 为 text_decoration_line 位掩码；thickness 0 = auto（1px）。
struct FontDeco {
    int   line = 0;
    int   style = 0;
    float thickness = 0.0f;
    litehtml::web_color color;
};
// 同 font_size_registry()：堆上永不释放，避免退出时先于 litehtml 文档析构。
std::unordered_map<litehtml::uint_ptr, FontDeco>& decoration_registry() {
    static auto* reg = new std::unordered_map<litehtml::uint_ptr, FontDeco>();
    return *reg;
}

// 渐变多 stop 排序 + 分段线性插值（straight alpha 同步插值，两端 CLAMP）；
// linear/radial/conic 三色标采样共用。
struct GradStops {
    std::vector<const litehtml::background_layer::color_point*> v;
    explicit GradStops(const std::vector<litehtml::background_layer::color_point>& cps) {
        v.reserve(cps.size());
        for (const auto& cp : cps) v.push_back(&cp);
        std::stable_sort(v.begin(), v.end(),
                         [](const auto* a, const auto* b) { return a->offset < b->offset; });
    }
    void sample(float t, std::uint8_t out[4]) const {
        if (v.empty()) { out[0] = out[1] = out[2] = out[3] = 0; return; }
        if (t <= v.front()->offset) {
            out[0] = v.front()->color.red; out[1] = v.front()->color.green;
            out[2] = v.front()->color.blue; out[3] = v.front()->color.alpha; return;
        }
        if (t >= v.back()->offset) {
            out[0] = v.back()->color.red; out[1] = v.back()->color.green;
            out[2] = v.back()->color.blue; out[3] = v.back()->color.alpha; return;
        }
        for (std::size_t i = 0; i + 1 < v.size(); ++i) {
            const float o0 = v[i]->offset, o1 = v[i + 1]->offset;
            if (t <= o1) {
                const float f = (o1 > o0) ? ((t - o0) / (o1 - o0)) : 1.0f;
                out[0] = static_cast<std::uint8_t>(std::lround(v[i]->color.red + (v[i + 1]->color.red - v[i]->color.red) * f));
                out[1] = static_cast<std::uint8_t>(std::lround(v[i]->color.green + (v[i + 1]->color.green - v[i]->color.green) * f));
                out[2] = static_cast<std::uint8_t>(std::lround(v[i]->color.blue + (v[i + 1]->color.blue - v[i]->color.blue) * f));
                out[3] = static_cast<std::uint8_t>(std::lround(v[i]->color.alpha + (v[i + 1]->color.alpha - v[i]->color.alpha) * f));
                return;
            }
        }
    }
};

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
        font_size_registry()[handle] = sz;   // batch22：draw_text 同源字号（缺口 #5）
        FontDeco deco;
        deco.line = descr.decoration_line;
        deco.style = static_cast<int>(descr.decoration_style);
        deco.thickness = descr.decoration_thickness.is_predefined()
            ? 0.0f : descr.decoration_thickness.val();
        deco.color = descr.decoration_color;
        decoration_registry()[handle] = std::move(deco);
        return handle;
    }

    void delete_font(litehtml::uint_ptr hFont) override {
        fonts_.erase(hFont);
        font_size_registry().erase(hFont);
        decoration_registry().erase(hFont);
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
            if (width_cache_.size() > 8192) width_cache_.clear();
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
        if (width_cache_.size() > 8192) width_cache_.clear();
        width_cache_.emplace(cache_key, w);
        return w;
    }

    litehtml::pixel_t pt_to_px(float pt) const override {
        return pt * 96.0f / 72.0f;
    }

    litehtml::pixel_t get_default_font_size() const override { return 16.0f; }
    const char* get_default_font_name() const override { return "DejaVu Sans"; }

    bool add_private_font_memory(const std::uint8_t* /*data*/, std::size_t /*size*/) override { return true; }
    bool add_private_font_file(const char* /*utf8_path*/) override { return true; }
    void reset_font_cache() override {
        fonts_.clear();
        width_cache_.clear();
        decoration_registry().clear();
        font_size_registry().clear();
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
    sx_ = sx * rsx_; sy_ = sy * rsy_; ox_ = origin_x; oy_ = origin_y;
}

void SoftwareRenderTarget::set_raster_scale(float sx, float sy) {
    rsx_ = sx > 0.0f ? sx : 1.0f;
    rsy_ = sy > 0.0f ? sy : 1.0f;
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

bool SoftwareRenderTarget::clip_contains(const ClipRect& c, int x, int y) const {
    if (x < c.x0 || x >= c.x1 || y < c.y0 || y >= c.y1) return false;
    const float px = static_cast<float>(x) + 0.5f;
    const float py = static_cast<float>(y) + 0.5f;
    if (c.rtl_x > 0.0f && c.rtl_y > 0.0f && px < c.x0 + c.rtl_x && py < c.y0 + c.rtl_y) {
        const float nx = (c.x0 + c.rtl_x - px) / c.rtl_x;
        const float ny = (c.y0 + c.rtl_y - py) / c.rtl_y;
        if (nx * nx + ny * ny > 1.0f) return false;
    }
    if (c.rtr_x > 0.0f && c.rtr_y > 0.0f && px > c.x1 - c.rtr_x && py < c.y0 + c.rtr_y) {
        const float nx = (px - (c.x1 - c.rtr_x)) / c.rtr_x;
        const float ny = (c.y0 + c.rtr_y - py) / c.rtr_y;
        if (nx * nx + ny * ny > 1.0f) return false;
    }
    if (c.rbr_x > 0.0f && c.rbr_y > 0.0f && px > c.x1 - c.rbr_x && py > c.y1 - c.rbr_y) {
        const float nx = (px - (c.x1 - c.rbr_x)) / c.rbr_x;
        const float ny = (py - (c.y1 - c.rbr_y)) / c.rbr_y;
        if (nx * nx + ny * ny > 1.0f) return false;
    }
    if (c.rbl_x > 0.0f && c.rbl_y > 0.0f && px < c.x0 + c.rbl_x && py > c.y1 - c.rbl_y) {
        const float nx = (c.x0 + c.rbl_x - px) / c.rbl_x;
        const float ny = (py - (c.y1 - c.rbl_y)) / c.rbl_y;
        if (nx * nx + ny * ny > 1.0f) return false;
    }
    return true;
}

void SoftwareRenderTarget::blend_pixel(int x, int y, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
    const ClipRect c = current_clip();
    if (!clip_contains(c, x, y)) return;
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

// batch22：solid_fill/渐变共用的设备像素遍历。用户空间矩形（可带 per-corner
// 圆角，语义对齐 D2DBackend 的 build_rounded_rect_path/FillRoundedRectangle——
// D2D 用 top_left 单半径，此处实现全 8 值 per-corner 为超集）先变换到设备
// 空间（x 半径随 sx_、y 半径随 sy_ 缩放），逐像素以中心采样做四角四分之一
// 椭圆内含检验，再以用户坐标回调 shader 取色（straight alpha 混合）。
void SoftwareRenderTarget::paint_box_pixels(float x, float y, float w, float h,
                                            const litehtml::border_radiuses& r,
                                            const PixelShader& shader) {
    if (!shader || w <= 0.0f || h <= 0.0f) return;

    const int dx0 = static_cast<int>(std::floor((x - ox_) * sx_ + ox_));
    const int dy0 = static_cast<int>(std::floor((y - oy_) * sy_ + oy_));
    const int dx1 = static_cast<int>(std::ceil((x + w - ox_) * sx_ + ox_));
    const int dy1 = static_cast<int>(std::ceil((y + h - oy_) * sy_ + oy_));

    // 设备空间圆角半径（clamp 到盒尺寸，防 div 0 / 超界）
    const float rtl_x = std::min(std::max(0.0f, static_cast<float>(r.top_left_x) * sx_), w * sx_);
    const float rtl_y = std::min(std::max(0.0f, static_cast<float>(r.top_left_y) * sy_), h * sy_);
    const float rtr_x = std::min(std::max(0.0f, static_cast<float>(r.top_right_x) * sx_), w * sx_);
    const float rtr_y = std::min(std::max(0.0f, static_cast<float>(r.top_right_y) * sy_), h * sy_);
    const float rbr_x = std::min(std::max(0.0f, static_cast<float>(r.bottom_right_x) * sx_), w * sx_);
    const float rbr_y = std::min(std::max(0.0f, static_cast<float>(r.bottom_right_y) * sy_), h * sy_);
    const float rbl_x = std::min(std::max(0.0f, static_cast<float>(r.bottom_left_x) * sx_), w * sx_);
    const float rbl_y = std::min(std::max(0.0f, static_cast<float>(r.bottom_left_y) * sy_), h * sy_);

    auto corner_contains = [&](float px, float py) -> bool {
        px += 0.5f; py += 0.5f;   // 像素中心采样
        if (rtl_x > 0.0f && rtl_y > 0.0f && px < dx0 + rtl_x && py < dy0 + rtl_y) {
            const float nx = (dx0 + rtl_x - px) / rtl_x;
            const float ny = (dy0 + rtl_y - py) / rtl_y;
            if (nx * nx + ny * ny > 1.0f) return false;
        }
        if (rtr_x > 0.0f && rtr_y > 0.0f && px > dx1 - rtr_x && py < dy0 + rtr_y) {
            const float nx = (px - (dx1 - rtr_x)) / rtr_x;
            const float ny = (dy0 + rtr_y - py) / rtr_y;
            if (nx * nx + ny * ny > 1.0f) return false;
        }
        if (rbr_x > 0.0f && rbr_y > 0.0f && px > dx1 - rbr_x && py > dy1 - rbr_y) {
            const float nx = (px - (dx1 - rbr_x)) / rbr_x;
            const float ny = (py - (dy1 - rbr_y)) / rbr_y;
            if (nx * nx + ny * ny > 1.0f) return false;
        }
        if (rbl_x > 0.0f && rbl_y > 0.0f && px < dx0 + rbl_x && py > dy1 - rbl_y) {
            const float nx = (dx0 + rbl_x - px) / rbl_x;
            const float ny = (py - (dy1 - rbl_y)) / rbl_y;
            if (nx * nx + ny * ny > 1.0f) return false;
        }
        return true;
    };

    const ClipRect c = current_clip();
    const int bx0 = std::max(dx0, c.x0), by0 = std::max(dy0, c.y0);
    const int bx1 = std::min(dx1, c.x1), by1 = std::min(dy1, c.y1);
    for (int py = by0; py < by1; ++py) {
        for (int px = bx0; px < bx1; ++px) {
            if (!corner_contains(static_cast<float>(px), static_cast<float>(py))) continue;
            const float ux = (static_cast<float>(px) + 0.5f - ox_) / sx_ + ox_;
            const float uy = (static_cast<float>(py) + 0.5f - oy_) / sy_ + oy_;
            std::uint8_t col[4];
            if (shader(ux, uy, col))
                blend_pixel(px, py, col[0], col[1], col[2], col[3]);
        }
    }
}

void SoftwareRenderTarget::fill_ellipse(float cx, float cy, float rx, float ry,
                                        const litehtml::web_color& color) {
    if (rx <= 0.0f || ry <= 0.0f || color.alpha == 0) return;
    const float dcx = (cx - ox_) * sx_ + ox_;
    const float dcy = (cy - oy_) * sy_ + oy_;
    const float drx = rx * sx_;
    const float dry = ry * sy_;
    const ClipRect c = current_clip();
    const int x0 = std::max(static_cast<int>(std::floor(dcx - drx)), c.x0);
    const int y0 = std::max(static_cast<int>(std::floor(dcy - dry)), c.y0);
    const int x1 = std::min(static_cast<int>(std::ceil(dcx + drx)), c.x1);
    const int y1 = std::min(static_cast<int>(std::ceil(dcy + dry)), c.y1);
    for (int py = y0; py < y1; ++py) {
        for (int px = x0; px < x1; ++px) {
            const float nx = (static_cast<float>(px) + 0.5f - dcx) / drx;
            const float ny = (static_cast<float>(py) + 0.5f - dcy) / dry;
            if (nx * nx + ny * ny <= 1.0f)
                blend_pixel(px, py, color.red, color.green, color.blue, color.alpha);
        }
    }
}

const DecodedImage* SoftwareRenderTarget::get_image(const std::string& url) {
    if (url.empty()) return nullptr;
    if (auto it = image_cache_.find(url); it != image_cache_.end())
        return it->second.width > 0 ? &it->second : nullptr;

    // 占位（失败也缓存，防逐帧重复拉取/解码）
    DecodedImage& img = image_cache_[url];
#ifdef SR_HAS_STB_IMAGE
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

void SoftwareRenderTarget::draw_text(litehtml::uint_ptr hFont, const char* text,
                                     const litehtml::web_color& color,
                                     const litehtml::position& pos) {
    // TODO(Skia 批次)：忽略 hFont 的 family/weight/style（共享单 FreeType face，
    // 粗斜体不合成）——batch7 缺口 #3 保持现状（字号已消费，见下）
    if (!text || !*text || static_cast<float>(pos.width) <= 0.0f || static_cast<float>(pos.height) <= 0.0f) return;

    // 字号与 text_width 同源（create_font 登记表，batch22 缺口 #5 修复）；
    // 直调原语无登记（测试场景）时回退原 pos.height 反推估计
    float reg_sz = 0.0f;
    if (const auto it = font_size_registry().find(hFont); it != font_size_registry().end())
        reg_sz = it->second;

    // A2-1：text-decoration 线条（下划线/删除线/上划线）；色随文字色（current_color）。
    auto draw_deco = [&]() {
        const auto it = decoration_registry().find(hFont);
        if (it == decoration_registry().end() || it->second.line == 0) return;
        const FontDeco& d = it->second;
        const litehtml::web_color col = d.color.is_current_color ? color : d.color;
        const float sz = reg_sz > 0.0f ? reg_sz : static_cast<float>(pos.height);
        const float thick = d.thickness > 0.0f ? d.thickness : std::max(1.0f, sz * 0.06f);
        const float x0 = static_cast<float>(pos.x);
        const float w = static_cast<float>(pos.width);
        const bool dbl = d.style == litehtml::text_decoration_style_double;
        auto strip = [&](float y) {
            fill_rect(x0, y, w, thick, col);
            if (dbl) fill_rect(x0, y + thick * 2.0f, w, thick, col);
        };
        if (d.line & litehtml::text_decoration_line_underline)
            strip(static_cast<float>(pos.y) + static_cast<float>(pos.height) * 0.82f);
        if (d.line & litehtml::text_decoration_line_line_through)
            strip(static_cast<float>(pos.y) + static_cast<float>(pos.height) * 0.42f);
        if (d.line & litehtml::text_decoration_line_overline)
            strip(static_cast<float>(pos.y));
    };

#ifdef SR_HAS_FREETYPE
    auto& ft = shared_ft();
    const float px_sz = std::max(8.0f, (reg_sz > 0.0f ? reg_sz : static_cast<float>(pos.height) * 0.82f) * sy_);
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
        draw_deco();
        return;
    }
#endif

    // 无 FreeType 时使用内置 5x7 ASCII 位图字体 + CJK 占位字框
    const float sz = std::max(8.0f, (reg_sz > 0.0f ? reg_sz : static_cast<float>(pos.height) / 1.2f));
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
    draw_deco();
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
    // batch22（batch7 缺口 #1 接线）：cover-fit 缩放绘制，对齐 D2DBackend::draw_image
    //（scale = max(dstW/imgW, dstH/imgH) 居中）；绘制区 ∩ border_box ∧ 当前裁剪。
    // batch27 阶段 B：background-repeat 平铺（repeat/repeat_x/repeat_y）——平铺几何
    // 直接采用 litehtml 烘进 layer.origin_box 的结果（background-size 尺寸化 +
    // background-position 定位后的图块矩形，见 litehtml background.cpp apply-to-layer）；
    // 绘制域 = border_box ∩ clip_box。no_repeat 保持 cover-fit 现状（<img> 元素恒为
    // no_repeat，见 litehtml el_image.cpp——现有用例行为零变化）。
    if (!rgba || img_w_px <= 0 || img_h_px <= 0) return;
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
    if (rep == litehtml::background_repeat_no_repeat) {
        draw_image_cover(layer, rgba, stride, img_w_px, img_h_px);
        return;
    }

    // 平铺：图块矩形 = origin_box（尺寸化+定位），绘制域 = border_box ∩ clip_box
    const float tw = static_cast<float>(layer.origin_box.width);
    const float th = static_cast<float>(layer.origin_box.height);
    const float ax = static_cast<float>(layer.origin_box.x);
    const float ay = static_cast<float>(layer.origin_box.y);
    if (tw <= 0.0f || th <= 0.0f) {
        draw_image_cover(layer, rgba, stride, img_w_px, img_h_px);  // 几何退化兜底
        return;
    }
    const float cx0 = static_cast<float>(layer.clip_box.x);
    const float cy0 = static_cast<float>(layer.clip_box.y);
    const float cx1 = cx0 + static_cast<float>(layer.clip_box.width);
    const float cy1 = cy0 + static_cast<float>(layer.clip_box.height);

    // 用户空间绘制域（非平铺轴限制到单图块）
    float ux0 = std::max(bx, cx0), uy0 = std::max(by, cy0);
    float ux1 = std::min(bx + bw, cx1), uy1 = std::min(by + bh, cy1);
    if (!tile_x) { ux0 = std::max(ux0, ax); ux1 = std::min(ux1, ax + tw); }
    if (!tile_y) { uy0 = std::max(uy0, ay); uy1 = std::min(uy1, ay + th); }
    // 设备像素域（含变换 + 当前裁剪）
    const ClipRect c = current_clip();
    const int x0 = std::max(static_cast<int>(std::floor((ux0 - ox_) * sx_ + ox_)), c.x0);
    const int y0 = std::max(static_cast<int>(std::floor((uy0 - oy_) * sy_ + oy_)), c.y0);
    const int x1 = std::min(static_cast<int>(std::ceil((ux1 - ox_) * sx_ + ox_)), c.x1);
    const int y1 = std::min(static_cast<int>(std::ceil((uy1 - oy_) * sy_ + oy_)), c.y1);
    if (x0 >= x1 || y0 >= y1) return;

    const float inv_tw = static_cast<float>(img_w_px) / tw;
    const float inv_th = static_cast<float>(img_h_px) / th;
    for (int py = y0; py < y1; ++py) {
        const float uy = (static_cast<float>(py) + 0.5f - oy_) / sy_ + oy_;
        float fy = uy - ay;
        if (tile_y) {
            fy = std::fmod(fy, th);
            if (fy < 0.0f) fy += th;
        }
        int sy_idx = static_cast<int>(fy * inv_th);
        sy_idx = std::clamp(sy_idx, 0, img_h_px - 1);
        const std::uint8_t* row = rgba + static_cast<std::size_t>(sy_idx) * stride;
        for (int px = x0; px < x1; ++px) {
            const float ux = (static_cast<float>(px) + 0.5f - ox_) / sx_ + ox_;
            float fx = ux - ax;
            if (tile_x) {
                fx = std::fmod(fx, tw);
                if (fx < 0.0f) fx += tw;
            }
            int sx_idx = static_cast<int>(fx * inv_tw);
            sx_idx = std::clamp(sx_idx, 0, img_w_px - 1);
            const std::uint8_t* p = row + static_cast<std::size_t>(sx_idx) * 4;
            blend_pixel(px, py, p[0], p[1], p[2], p[3]);
        }
    }
}

void SoftwareRenderTarget::draw_image_cover(const litehtml::background_layer& layer,
                                            const std::uint8_t* rgba, std::size_t stride,
                                            int img_w_px, int img_h_px) {
    const float bx = static_cast<float>(layer.border_box.x);
    const float by = static_cast<float>(layer.border_box.y);
    const float bw = static_cast<float>(layer.border_box.width);
    const float bh = static_cast<float>(layer.border_box.height);
    if (bw <= 0.0f || bh <= 0.0f) return;

    const float scale = std::max(bw / static_cast<float>(img_w_px),
                                 bh / static_cast<float>(img_h_px));
    const float bg_w = static_cast<float>(img_w_px) * scale;
    const float bg_h = static_cast<float>(img_h_px) * scale;
    const float bg_x = bx + (bw - bg_w) * 0.5f;
    const float bg_y = by + (bh - bg_h) * 0.5f;

    // 绘制范围 = cover 矩形 ∧ border_box（背景不外溢）∧ 当前裁剪（设备空间）
    const int cov_x0 = static_cast<int>(std::floor((bg_x - ox_) * sx_ + ox_));
    const int cov_y0 = static_cast<int>(std::floor((bg_y - oy_) * sy_ + oy_));
    const int cov_x1 = static_cast<int>(std::ceil((bg_x + bg_w - ox_) * sx_ + ox_));
    const int cov_y1 = static_cast<int>(std::ceil((bg_y + bg_h - oy_) * sy_ + oy_));
    const int box_x0 = static_cast<int>(std::floor((bx - ox_) * sx_ + ox_));
    const int box_y0 = static_cast<int>(std::floor((by - oy_) * sy_ + oy_));
    const int box_x1 = static_cast<int>(std::ceil((bx + bw - ox_) * sx_ + ox_));
    const int box_y1 = static_cast<int>(std::ceil((by + bh - oy_) * sy_ + oy_));
    const ClipRect c = current_clip();
    const int x0 = std::max({cov_x0, box_x0, c.x0});
    const int y0 = std::max({cov_y0, box_y0, c.y0});
    const int x1 = std::min({cov_x1, box_x1, c.x1});
    const int y1 = std::min({cov_y1, box_y1, c.y1});
    if (x0 >= x1 || y0 >= y1) return;

    for (int py = y0; py < y1; ++py) {
        const float uy = (static_cast<float>(py) + 0.5f - oy_) / sy_ + oy_;
        int sy_idx = static_cast<int>((uy - bg_y) / scale);
        sy_idx = std::clamp(sy_idx, 0, img_h_px - 1);
        const std::uint8_t* row = rgba + static_cast<std::size_t>(sy_idx) * stride;
        for (int px = x0; px < x1; ++px) {
            const float ux = (static_cast<float>(px) + 0.5f - ox_) / sx_ + ox_;
            int sx_idx = static_cast<int>((ux - bg_x) / scale);
            sx_idx = std::clamp(sx_idx, 0, img_w_px - 1);
            const std::uint8_t* p = row + static_cast<std::size_t>(sx_idx) * 4;
            blend_pixel(px, py, p[0], p[1], p[2], p[3]);
        }
    }
}

void SoftwareRenderTarget::draw_solid_fill(const litehtml::background_layer& layer,
                                           const litehtml::web_color& color) {
    // batch22（batch7 缺口 #2）：border_radius 圆角矩形填充——per-corner 四分之
    // 一椭圆近似（paint_box_pixels），零半径走原 fill_rect 快路径（行为不变）
    const auto& r = layer.border_radius;
    const bool no_radius = static_cast<float>(r.top_left_x) <= 0.0f &&
                           static_cast<float>(r.top_left_y) <= 0.0f &&
                           static_cast<float>(r.top_right_x) <= 0.0f &&
                           static_cast<float>(r.top_right_y) <= 0.0f &&
                           static_cast<float>(r.bottom_right_x) <= 0.0f &&
                           static_cast<float>(r.bottom_right_y) <= 0.0f &&
                           static_cast<float>(r.bottom_left_x) <= 0.0f &&
                           static_cast<float>(r.bottom_left_y) <= 0.0f;
    const float bx = static_cast<float>(layer.border_box.x);
    const float by = static_cast<float>(layer.border_box.y);
    const float bw = static_cast<float>(layer.border_box.width);
    const float bh = static_cast<float>(layer.border_box.height);
    if (no_radius) {
        fill_rect(bx, by, bw, bh, color);
        return;
    }
    const std::uint8_t rr = color.red, gg = color.green, bb = color.blue, aa = color.alpha;
    paint_box_pixels(bx, by, bw, bh, r,
                     [rr, gg, bb, aa](float, float, std::uint8_t out[4]) {
                         out[0] = rr; out[1] = gg; out[2] = bb; out[3] = aa;
                         return true;
                     });
}

void SoftwareRenderTarget::clear_device_caches() {
    // batch22：清理解码图片缓存（换书语义对齐 D2DBackend 的位图缓存清理；
    // image_provider_ 保留——通道仍可用）
    image_cache_.clear();
}

bool SoftwareRenderTarget::snapshot_png(const std::string& utf8_path) {
    // 软件光栅无交换链，直接落当前像素缓冲；路径已是 UTF-8 窄串。
    return save_png(utf8_path);
}

void SoftwareRenderTarget::draw_borders(const litehtml::borders& bdrs,
                                        const litehtml::position& draw_pos, bool /*root*/) {
    // A2-5：solid/dotted/dashed/double 跨后端一致性；groove/ridge/inset/outset 退化实色。
    struct Side { float w; litehtml::web_color color; litehtml::border_style style; };
    const Side sides[4] = {
        { static_cast<float>(bdrs.top.width),    bdrs.top.color,    bdrs.top.style },
        { static_cast<float>(bdrs.right.width), bdrs.right.color,  bdrs.right.style },
        { static_cast<float>(bdrs.bottom.width), bdrs.bottom.color, bdrs.bottom.style },
        { static_cast<float>(bdrs.left.width),   bdrs.left.color,   bdrs.left.style },
    };
    const float l = static_cast<float>(draw_pos.left());
    const float t = static_cast<float>(draw_pos.top());
    const float r = static_cast<float>(draw_pos.right());
    const float b = static_cast<float>(draw_pos.bottom());

    for (int i = 0; i < 4; ++i) {
        const Side& s = sides[i];
        if (s.w <= 0.0f) continue;
        // 边条基础矩形（用户坐标）：0 top / 1 right / 2 bottom / 3 left
        float sx = l, sy = t, sw = r - l, sh = s.w;
        if (i == 1) { sx = r - s.w; sw = s.w; sh = b - t; }
        else if (i == 2) { sy = b - s.w; sh = s.w; }
        else if (i == 3) { sw = s.w; sh = b - t; }

        if (s.style == litehtml::border_style_double) {
            const float w3 = s.w / 3.0f;
            if (i == 0 || i == 2) {
                fill_rect(sx, sy, sw, w3, s.color);
                fill_rect(sx, sy + 2 * w3, sw, w3, s.color);
            } else {
                fill_rect(sx, sy, w3, sh, s.color);
                fill_rect(sx + 2 * w3, sy, w3, sh, s.color);
            }
            continue;
        }
        if (s.style != litehtml::border_style_dotted &&
            s.style != litehtml::border_style_dashed) {
            fill_rect(sx, sy, sw, sh, s.color);
            continue;
        }
        // 点划：沿主轴分段（点 = 方点 1×w；划 = 3×w，空 2×w，与 Skia 段距口径一致）
        const bool dot = s.style == litehtml::border_style_dotted;
        const float on = dot ? s.w : s.w * 3.0f;
        const float period = on + (dot ? s.w : s.w * 2.0f);
        if (i == 0 || i == 2) {
            for (float x = sx; x < sx + sw; x += period) {
                const float seg = std::min(on, sx + sw - x);
                fill_rect(x, sy, seg, sh, s.color);
            }
        } else {
            for (float y = sy; y < sy + sh; y += period) {
                const float seg = std::min(on, sy + sh - y);
                fill_rect(sx, y, sw, seg, s.color);
            }
        }
    }
}

void SoftwareRenderTarget::draw_list_marker(const litehtml::list_marker& marker) {
    // batch22（batch7 缺口 #4）：disc/circle/square 基础符号，对齐
    // D2DBackend::draw_list_marker 的三类形状（circle 环带宽 0.1×尺寸对齐其线宽）。
    // default（decimal 等）litehtml 经 draw_text 自绘文本符号；image 符号两类
    // 后端均未画——保持一致，TODO(Skia 批次)。
    const float x = static_cast<float>(marker.pos.x);
    const float y = static_cast<float>(marker.pos.y);
    const float w = static_cast<float>(marker.pos.width);
    const float h = static_cast<float>(marker.pos.height);
    if (w <= 0.0f || h <= 0.0f) return;

    switch (marker.marker_type)
    {
    case litehtml::list_style_type_disc:
        fill_ellipse(x + w * 0.5f, y + h * 0.5f, w * 0.5f, h * 0.5f, marker.color);
        break;

    case litehtml::list_style_type_circle:
    {
        // 环带（近似 D2D DrawEllipse 线宽 0.1×sz，中心对称）：归一化半径 0.45..0.55
        const float dcx = (x + w * 0.5f - ox_) * sx_ + ox_;
        const float dcy = (y + h * 0.5f - oy_) * sy_ + oy_;
        const float drx = w * 0.5f * sx_;
        const float dry = h * 0.5f * sy_;
        if (drx <= 0.0f || dry <= 0.0f || marker.color.alpha == 0) break;
        const ClipRect c = current_clip();
        const int px0 = std::max(static_cast<int>(std::floor(dcx - drx)), c.x0);
        const int py0 = std::max(static_cast<int>(std::floor(dcy - dry)), c.y0);
        const int px1 = std::min(static_cast<int>(std::ceil(dcx + drx)), c.x1);
        const int py1 = std::min(static_cast<int>(std::ceil(dcy + dry)), c.y1);
        for (int py = py0; py < py1; ++py) {
            for (int px = px0; px < px1; ++px) {
                const float nx = (static_cast<float>(px) + 0.5f - dcx) / drx;
                const float ny = (static_cast<float>(py) + 0.5f - dcy) / dry;
                const float q = nx * nx + ny * ny;
                if (q <= 1.0f && q >= 0.45f * 0.45f)   // 环带（内 45% 半径空心）
                    blend_pixel(px, py, marker.color.red, marker.color.green,
                                marker.color.blue, marker.color.alpha);
            }
        }
        break;
    }

    case litehtml::list_style_type_square:
        fill_rect(x, y, w, h, marker.color);
        break;

    default:
        break;
    }
}

void SoftwareRenderTarget::draw_linear_gradient(const litehtml::background_layer::linear_gradient& g,
                                                const litehtml::background_layer& layer) {
    // batch22（batch7 缺口 #3）：多色 stop 真线性渐变——沿 g.start→g.end 轴向
    // 投影取 t，色标排序后分段线性插值（straight alpha 同步插值），两端 CLAMP
    //（对齐 D2DBackend 的 D2D1_EXTEND_MODE_CLAMP）；填充区支持 border_radius 圆角
    //（与 draw_solid_fill 同一近似路径）。
    if (g.color_points.empty()) return;

    // 色标按 offset 升序（稳定排序，offset 相等保持声明序）
    std::vector<const litehtml::background_layer::color_point*> stops;
    stops.reserve(g.color_points.size());
    for (const auto& cp : g.color_points) stops.push_back(&cp);
    std::stable_sort(stops.begin(), stops.end(),
                     [](const auto* a, const auto* b) { return a->offset < b->offset; });

    // 轴端点 → 设备空间（渐变随元素变换，与 D2D 画刷坐标口径一致）
    const float ax0 = (g.start.x - ox_) * sx_ + ox_;
    const float ay0 = (g.start.y - oy_) * sy_ + oy_;
    const float adx = (g.end.x - ox_) * sx_ + ox_ - ax0;
    const float ady = (g.end.y - oy_) * sy_ + oy_ - ay0;
    const float len2 = adx * adx + ady * ady;

    auto sample = [&](float t, std::uint8_t out[4]) {
        if (t <= stops.front()->offset || len2 <= 0.0f) {
            out[0] = stops.front()->color.red;  out[1] = stops.front()->color.green;
            out[2] = stops.front()->color.blue; out[3] = stops.front()->color.alpha;
            return;
        }
        if (t >= stops.back()->offset) {
            out[0] = stops.back()->color.red;  out[1] = stops.back()->color.green;
            out[2] = stops.back()->color.blue; out[3] = stops.back()->color.alpha;
            return;
        }
        for (std::size_t i = 0; i + 1 < stops.size(); ++i) {
            const float o0 = stops[i]->offset, o1 = stops[i + 1]->offset;
            if (t <= o1) {
                const float f = (o1 > o0) ? ((t - o0) / (o1 - o0)) : 1.0f;
                out[0] = static_cast<std::uint8_t>(std::lround(
                    stops[i]->color.red + (stops[i + 1]->color.red - stops[i]->color.red) * f));
                out[1] = static_cast<std::uint8_t>(std::lround(
                    stops[i]->color.green + (stops[i + 1]->color.green - stops[i]->color.green) * f));
                out[2] = static_cast<std::uint8_t>(std::lround(
                    stops[i]->color.blue + (stops[i + 1]->color.blue - stops[i]->color.blue) * f));
                out[3] = static_cast<std::uint8_t>(std::lround(
                    stops[i]->color.alpha + (stops[i + 1]->color.alpha - stops[i]->color.alpha) * f));
                return;
            }
        }
    };

    paint_box_pixels(static_cast<float>(layer.border_box.x), static_cast<float>(layer.border_box.y),
                     static_cast<float>(layer.border_box.width),
                     static_cast<float>(layer.border_box.height), layer.border_radius,
                     [&](float ux, float uy, std::uint8_t out[4]) {
                         const float px = (ux - ox_) * sx_ + ox_;
                         const float py = (uy - oy_) * sy_ + oy_;
                         const float t = (len2 > 0.0f)
                             ? ((px - ax0) * adx + (py - ay0) * ady) / len2
                             : 0.0f;
                         sample(t, out);
                         return true;
                     });
}

void SoftwareRenderTarget::draw_radial_gradient(const litehtml::background_layer::radial_gradient& g,
                                                const litehtml::background_layer& layer) {
    // A2-7：径向渐变——中心 g.position、椭圆半径 g.radius，归一化距离 t∈[0,1] 采样
    // 多 stop（CLAMP）；圆角盒走 paint_box_pixels 同一裁剪/圆角路径。
    if (g.color_points.empty()) return;
    const GradStops stops(g.color_points);
    const float cx = g.position.x, cy = g.position.y;
    const float rx = std::max(g.radius.x, 0.001f);
    const float ry = std::max(g.radius.y, 0.001f);
    paint_box_pixels(static_cast<float>(layer.border_box.x), static_cast<float>(layer.border_box.y),
                     static_cast<float>(layer.border_box.width),
                     static_cast<float>(layer.border_box.height), layer.border_radius,
                     [&](float ux, float uy, std::uint8_t out[4]) {
                         const float dx = (ux - cx) / rx;
                         const float dy = (uy - cy) / ry;
                         const float t = std::clamp(std::sqrt(dx * dx + dy * dy), 0.0f, 1.0f);
                         stops.sample(t, out);
                         return true;
                     });
}

void SoftwareRenderTarget::draw_conic_gradient(const litehtml::background_layer::conic_gradient& g,
                                               const litehtml::background_layer& layer) {
    // A2-7：锥形渐变——中心 g.position，角度自顶部顺时针 g.angle 度起；按角度分数
    // t∈[0,1) 环形采样多 stop（REPEAT 回绕）。
    if (g.color_points.empty()) return;
    const GradStops stops(g.color_points);
    const float cx = g.position.x, cy = g.position.y;
    paint_box_pixels(static_cast<float>(layer.border_box.x), static_cast<float>(layer.border_box.y),
                     static_cast<float>(layer.border_box.width),
                     static_cast<float>(layer.border_box.height), layer.border_radius,
                     [&](float ux, float uy, std::uint8_t out[4]) {
                         const float dx = ux - cx, dy = uy - cy;
                         // atan2：逆时针、+x 为 0°；转 CSS 口径：顶部 0°、顺时针
                         float deg = std::atan2(dy, dx) * 180.0f / 3.14159265358979323846f + 90.0f;
                         deg = std::fmod(deg - g.angle, 360.0f);
                         if (deg < 0.0f) deg += 360.0f;
                         stops.sample(deg / 360.0f, out);
                         return true;
                     });
}

void SoftwareRenderTarget::push_clip(const litehtml::position& pos,
                                     const litehtml::border_radiuses& radius) {
    // A2-8：圆角裁剪——矩形盒先与当前裁剪求交，per-corner 半径随 sx_/sy_ 缩放
    // 并钳到盒尺寸；角弧排除由 blend_pixel → clip_contains 统一执行。
    const ClipRect cur = current_clip();
    const int x0 = std::max(cur.x0, static_cast<int>(std::floor((static_cast<float>(pos.left()) - ox_) * sx_ + ox_)));
    const int y0 = std::max(cur.y0, static_cast<int>(std::floor((static_cast<float>(pos.top()) - oy_) * sy_ + oy_)));
    const int x1 = std::min(cur.x1, static_cast<int>(std::ceil((static_cast<float>(pos.right()) - ox_) * sx_ + ox_)));
    const int y1 = std::min(cur.y1, static_cast<int>(std::ceil((static_cast<float>(pos.bottom()) - oy_) * sy_ + oy_)));
    ClipRect rc;
    rc.x0 = x0; rc.y0 = y0; rc.x1 = std::max(x0, x1); rc.y1 = std::max(y0, y1);
    const float cw = static_cast<float>(rc.x1 - rc.x0);
    const float ch = static_cast<float>(rc.y1 - rc.y0);
    auto fit = [&](float rx, float ry, float& ox, float& oy) {
        ox = std::min(std::max(0.0f, rx * sx_), cw);
        oy = std::min(std::max(0.0f, ry * sy_), ch);
    };
    fit(radius.top_left_x,     radius.top_left_y,     rc.rtl_x, rc.rtl_y);
    fit(radius.top_right_x,    radius.top_right_y,    rc.rtr_x, rc.rtr_y);
    fit(radius.bottom_right_x, radius.bottom_right_y, rc.rbr_x, rc.rbr_y);
    fit(radius.bottom_left_x,  radius.bottom_left_y,  rc.rbl_x, rc.rbl_y);
    clips_.push_back(rc);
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
