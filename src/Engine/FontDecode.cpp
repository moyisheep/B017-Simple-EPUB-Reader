// FontDecode.cpp — 见 FontDecode.h；重建逻辑遵循 OpenType sfnt 表目录规范。
#include "FontDecode.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_TRUETYPE_TABLES_H

#include <algorithm>
#include <cstring>

namespace srfont {
namespace {

constexpr uint32_t kTagHead = 0x68656164u;   // 'head'
constexpr uint32_t kChecksumMagic = 0xB1B0AFBAu;

uint32_t rd32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
           (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

void wr32(std::vector<uint8_t>& v, std::size_t off, uint32_t x) {
    v[off + 0] = uint8_t(x >> 24);
    v[off + 1] = uint8_t(x >> 16);
    v[off + 2] = uint8_t(x >> 8);
    v[off + 3] = uint8_t(x);
}

void wr16(std::vector<uint8_t>& v, std::size_t off, uint16_t x) {
    v[off + 0] = uint8_t(x >> 8);
    v[off + 1] = uint8_t(x);
}

// 表校验和：按 4 字节大端字求和，末段补零。
uint32_t table_checksum(const uint8_t* p, std::size_t n) {
    uint32_t sum = 0;
    std::size_t i = 0;
    for (; i + 4 <= n; i += 4) sum += rd32(p + i);
    if (i < n) {
        uint32_t last = 0;
        for (std::size_t k = 0; k < 4; ++k)
            last = (last << 8) | (i + k < n ? p[i + k] : 0u);
        sum += last;
    }
    return sum;
}

std::size_t align4(std::size_t n) { return (n + 3u) & ~std::size_t(3); }

} // namespace

bool is_container_font(const uint8_t* data, std::size_t size) {
    if (!data || size < 8) return false;
    if (data[0] != 'w' || data[1] != 'O' || data[2] != 'F') return false;
    return data[3] == 'F' || data[3] == '2';
}

bool decode_container_font(const std::vector<uint8_t>& in,
                           std::vector<uint8_t>& out,
                           std::string* error) {
    out.clear();
    auto fail = [&](const char* msg) {
        if (error) *error = msg;
        return false;
    };
    if (!is_container_font(in.data(), in.size())) return fail("not a woff container");
    // WOFF/WOFF2 头 offset 4..7 均为 sfnt flavor（0x00010000 / 'OTTO'）。
    const uint32_t flavor = rd32(in.data() + 4);

    FT_Library lib = nullptr;
    if (FT_Init_FreeType(&lib)) return fail("FT_Init_FreeType failed");
    FT_Face face = nullptr;
    FT_Error err = FT_New_Memory_Face(lib, in.data(), static_cast<FT_Long>(in.size()),
                                      0, &face);
    if (err || !face) {
        if (face) FT_Done_Face(face);
        FT_Done_FreeType(lib);
        return fail("freetype rejected woff container");
    }

    struct Tbl {
        uint32_t tag = 0;
        std::vector<uint8_t> bytes;
    };
    std::vector<Tbl> tables;
    bool loadOk = true;
    for (FT_UInt i = 0; i < 512; ++i) {
        FT_ULong tag = 0;
        FT_ULong len = 0;
        if (FT_Sfnt_Table_Info(face, i, &tag, &len) != 0 || tag == 0) break;
        std::vector<uint8_t> buf(len ? len : 1, 0);
        FT_ULong got = len;
        if (FT_Load_Sfnt_Table(face, tag, 0, buf.data(), &got) != 0 || got > len) {
            loadOk = false;
            break;
        }
        buf.resize(got);
        tables.push_back(Tbl{static_cast<uint32_t>(tag), std::move(buf)});
    }
    FT_Done_Face(face);
    FT_Done_FreeType(lib);
    if (!loadOk) return fail("sfnt table dump failed");
    if (tables.empty()) return fail("woff container has no sfnt tables");

    std::sort(tables.begin(), tables.end(),
              [](const Tbl& a, const Tbl& b) { return a.tag < b.tag; });
    // head.checkSumAdjustment 先清零：目录校验和按清零后的 head 计算。
    for (Tbl& t : tables) {
        if (t.tag == kTagHead && t.bytes.size() >= 12)
            std::fill(t.bytes.begin() + 8, t.bytes.begin() + 12, uint8_t(0));
    }

    const uint16_t numTables = static_cast<uint16_t>(tables.size());
    uint16_t entrySelector = 0;
    while ((1u << (entrySelector + 1)) <= numTables) ++entrySelector;
    const uint16_t searchRange = static_cast<uint16_t>((1u << entrySelector) * 16u);
    const uint16_t rangeShift = static_cast<uint16_t>(numTables * 16u - searchRange);

    std::size_t offset = 12 + std::size_t(numTables) * 16;
    std::vector<uint32_t> tableOffset(tables.size());
    std::vector<uint32_t> tableChecksum(tables.size());
    for (std::size_t i = 0; i < tables.size(); ++i) {
        tableOffset[i] = static_cast<uint32_t>(offset);
        tableChecksum[i] = table_checksum(tables[i].bytes.data(), tables[i].bytes.size());
        offset += align4(tables[i].bytes.size());
    }

    out.assign(offset, 0);
    wr32(out, 0, flavor);
    wr16(out, 4, numTables);
    wr16(out, 6, searchRange);
    wr16(out, 8, entrySelector);
    wr16(out, 10, rangeShift);
    std::size_t rec = 12;
    std::size_t dataPos = 12 + std::size_t(numTables) * 16;
    for (std::size_t i = 0; i < tables.size(); ++i) {
        wr32(out, rec + 0, tables[i].tag);
        wr32(out, rec + 4, tableChecksum[i]);
        wr32(out, rec + 8, tableOffset[i]);
        wr32(out, rec + 12, static_cast<uint32_t>(tables[i].bytes.size()));
        std::memcpy(out.data() + dataPos, tables[i].bytes.data(), tables[i].bytes.size());
        dataPos += align4(tables[i].bytes.size());
        rec += 16;
    }

    for (std::size_t i = 0; i < tables.size(); ++i) {
        if (tables[i].tag != kTagHead || tables[i].bytes.size() < 12) continue;
        const uint32_t whole = table_checksum(out.data(), out.size());
        wr32(out, tableOffset[i] + 8, kChecksumMagic - whole);
        break;
    }
    return true;
}

} // namespace srfont
