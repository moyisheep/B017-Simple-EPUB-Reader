// 字体容器解码回归：woff/woff2 → sfnt 表重建
//   1) 魔数识别：wOFF/wOF2 为容器，ttf 不是
//   2) 解码 KaTeX 同源三种格式：表集与 TTF 参考逐表一致（head 仅 checkSumAdjustment 不同）
//   3) 解码结果可被 FreeType 重新解析，字形数一致
#include "../Engine/FontDecode.h"

#include <ft2build.h>
#include FT_FREETYPE_H

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static std::string data_dir(int argc, char** argv) {
    if (argc > 1 && argv[1] && *argv[1]) return argv[1];
    if (const char* e = std::getenv("SR_TESTDATA_DIR")) return e;
#ifdef SR_FONT_TESTDATA_DIR
    return SR_FONT_TESTDATA_DIR;
#else
    return "../../data";
#endif
}

static std::vector<uint8_t> read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return {};
    const std::streamsize n = f.tellg();
    if (n <= 0) return {};
    std::vector<uint8_t> buf(static_cast<size_t>(n));
    f.seekg(0);
    f.read(reinterpret_cast<char*>(buf.data()), n);
    return f ? buf : std::vector<uint8_t>{};
}

static uint32_t be32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
           (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

struct Table {
    uint32_t tag = 0;
    std::vector<uint8_t> bytes;
};

static bool parse_tables(const std::vector<uint8_t>& font,
                         std::map<uint32_t, Table>& out) {
    out.clear();
    if (font.size() < 12) return false;
    const uint16_t num = uint16_t((font[4] << 8) | font[5]);
    if (font.size() < 12 + std::size_t(num) * 16) return false;
    for (uint16_t i = 0; i < num; ++i) {
        const uint8_t* rec = font.data() + 12 + std::size_t(i) * 16;
        const uint32_t tag = be32(rec);
        const uint32_t off = be32(rec + 8);
        const uint32_t len = be32(rec + 12);
        if (std::size_t(off) + len > font.size()) return false;
        Table t;
        t.tag = tag;
        t.bytes.assign(font.begin() + off, font.begin() + off + len);
        out[tag] = std::move(t);
    }
    return true;
}

static bool same_table(const Table& a, const Table& b) {
    if (a.bytes.size() != b.bytes.size()) return false;
    if (a.tag != 0x68656164u) return a.bytes == b.bytes;
    // head：checkSumAdjustment(8..11) 因 sfnt 重排而重算，其余逐字节一致。
    if (a.bytes.size() < 12) return a.bytes == b.bytes;
    return std::memcmp(a.bytes.data(), b.bytes.data(), 8) == 0 &&
           std::memcmp(a.bytes.data() + 12, b.bytes.data() + 12,
                       a.bytes.size() - 12) == 0;
}

static bool opens_in_freetype(const std::vector<uint8_t>& font, long& glyphs) {
    FT_Library lib = nullptr;
    if (FT_Init_FreeType(&lib)) return false;
    FT_Face face = nullptr;
    const bool ok = FT_New_Memory_Face(lib, font.data(),
                                       static_cast<FT_Long>(font.size()), 0, &face) == 0;
    glyphs = ok ? face->num_glyphs : 0;
    if (face) FT_Done_Face(face);
    FT_Done_FreeType(lib);
    return ok;
}

// WOFF2 的表变换重建允许字节级归一化（glyf 对齐填充、head 时间戳/标记重写），
// 因此以字形轮廓语义比对：轮廓点数/端点/坐标/on-curve 标记与步进宽度逐字形一致。
static bool same_outlines(const std::vector<uint8_t>& a,
                          const std::vector<uint8_t>& b,
                          std::string& why) {
    FT_Library lib = nullptr;
    if (FT_Init_FreeType(&lib)) return false;
    FT_Face fa = nullptr;
    FT_Face fb = nullptr;
    bool ok = FT_New_Memory_Face(lib, a.data(), static_cast<FT_Long>(a.size()), 0, &fa) == 0 &&
              FT_New_Memory_Face(lib, b.data(), static_cast<FT_Long>(b.size()), 0, &fb) == 0;
    if (ok && fa->num_glyphs != fb->num_glyphs) {
        why = "glyph count";
        ok = false;
    }
    for (FT_Long g = 0; ok && g < fa->num_glyphs; ++g) {
        if (FT_Load_Glyph(fa, FT_UInt(g), FT_LOAD_NO_SCALE | FT_LOAD_NO_BITMAP) ||
            FT_Load_Glyph(fb, FT_UInt(g), FT_LOAD_NO_SCALE | FT_LOAD_NO_BITMAP)) {
            why = "load glyph " + std::to_string(g);
            ok = false;
            break;
        }
        const FT_GlyphSlot ga = fa->glyph;
        const FT_GlyphSlot gb = fb->glyph;
        if (ga->advance.x != gb->advance.x || ga->advance.y != gb->advance.y ||
            ga->outline.n_points != gb->outline.n_points ||
            ga->outline.n_contours != gb->outline.n_contours) {
            why = "glyph " + std::to_string(g) + " metrics/outline count";
            ok = false;
            break;
        }
        for (int p = 0; p < ga->outline.n_points; ++p) {
            const FT_Vector& pa = ga->outline.points[p];
            const FT_Vector& pb = gb->outline.points[p];
            if (pa.x != pb.x || pa.y != pb.y ||
                ga->outline.tags[p] != gb->outline.tags[p]) {
                why = "glyph " + std::to_string(g) + " point " + std::to_string(p);
                ok = false;
                break;
            }
        }
    }
    if (fa) FT_Done_Face(fa);
    if (fb) FT_Done_Face(fb);
    FT_Done_FreeType(lib);
    return ok;
}

static uint16_t be16(const uint8_t* p) {
    return uint16_t((p[0] << 8) | p[1]);
}

int main(int argc, char** argv) {
    const std::string dir = data_dir(argc, argv) + "/tests/katex/fonts/";
    const std::string base = "KaTeX_Main-Regular";
    const auto ttf = read_file(dir + base + ".ttf");
    const auto woff = read_file(dir + base + ".woff");
    const auto woff2 = read_file(dir + base + ".woff2");
    CHECK(!ttf.empty() && !woff.empty() && !woff2.empty());
    if (ttf.empty() || woff.empty() || woff2.empty()) return 1;

    // 1) 魔数口径
    CHECK(!srfont::is_container_font(ttf.data(), ttf.size()));
    CHECK(srfont::is_container_font(woff.data(), woff.size()));
    CHECK(srfont::is_container_font(woff2.data(), woff2.size()));

    // 2) 解码 + 逐表比对
    std::map<uint32_t, Table> ref;
    CHECK(parse_tables(ttf, ref));
    long glyphsRef = 0;
    CHECK(opens_in_freetype(ttf, glyphsRef));

    for (const auto& [label, src] : std::vector<std::pair<std::string, std::vector<uint8_t>>>{
             {"woff", woff}, {"woff2", woff2}}) {
        std::vector<uint8_t> sfnt;
        std::string err;
        CHECK(srfont::decode_container_font(src, sfnt, &err));
        CHECK(!sfnt.empty());
        if (sfnt.empty()) {
            std::printf("  %s decode error: %s\n", label.c_str(), err.c_str());
            continue;
        }
        CHECK(be32(sfnt.data()) == be32(ttf.data()));   // 同 flavor
        std::map<uint32_t, Table> got;
        CHECK(parse_tables(sfnt, got));
        CHECK(got.size() == ref.size());
        // WOFF2 变换重建允许 glyf/loca 归一化与 head 时间戳/标记重写；其余表严格一致。
        const bool rebuild = (label == "woff2");
        for (const auto& [tag, t] : ref) {
            const auto it = got.find(tag);
            CHECK(it != got.end());
            if (it == got.end()) continue;
            const bool relaxed = rebuild &&
                (tag == 0x676c7966u || tag == 0x6c6f6361u || tag == 0x68656164u);
            if (!relaxed) {
                CHECK(same_table(t, it->second));
                continue;
            }
            if (tag != 0x68656164u) continue;
            // head 的等效字段必须保持：unitsPerEm / 包围盒 / loca 格式。
            CHECK(t.bytes.size() == it->second.bytes.size());
            CHECK(be16(t.bytes.data() + 18) == be16(it->second.bytes.data() + 18));
            CHECK(be16(t.bytes.data() + 50) == be16(it->second.bytes.data() + 50));
            CHECK(std::memcmp(t.bytes.data() + 36, it->second.bytes.data() + 36, 8) == 0);
        }
        if (rebuild) {
            std::string why;
            const bool outlineOk = same_outlines(sfnt, ttf, why);
            if (!outlineOk) std::printf("  [%s] outline mismatch: %s\n", label.c_str(), why.c_str());
            CHECK(outlineOk);
        }
        long glyphs = 0;
        CHECK(opens_in_freetype(sfnt, glyphs));
        CHECK(glyphs == glyphsRef);
        std::printf("  %s: sfnt %zu bytes, %zu tables, glyphs=%ld\n",
                    label.c_str(), sfnt.size(), got.size(), glyphs);
    }

    // 3) 非容器输入不被误解码
    {
        std::vector<uint8_t> out;
        CHECK(!srfont::decode_container_font(ttf, out, nullptr));
        CHECK(out.empty());
    }

    if (g_fail == 0) std::printf("test_font_decode: all passed\n");
    return g_fail ? 1 : 0;
}
