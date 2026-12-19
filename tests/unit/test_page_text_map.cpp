// SIMP-14 T1：页文本 + 稀疏锚点映射单测（纯模型，零 pdfium 依赖）。
//
// 覆盖：ASCII / 多字节 / 代理对 / CRLF 归一 / 孤立 '\r' / U+0000 / 锚点密度 /
//       byte↔char 双向往返与单调性 / 越界钳制 / 切片 / IPageTextSource 假实现。
#include "../Book/PageTextMap.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace pagetext;

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

namespace {

std::vector<std::uint16_t> ascii(const std::string& text) {
    std::vector<std::uint16_t> units;
    units.reserve(text.size());
    for (char c : text) units.push_back(static_cast<std::uint16_t>(static_cast<unsigned char>(c)));
    return units;
}

PageText build(const std::vector<std::uint16_t>& units) {
    return build_from_utf16(units.data(), units.size());
}

// 单调性 + 起点往返：对每个字符索引，取它的字节起点再反查，必须落在它自己或更靠后的字符上。
void check_roundtrip(const PageText& page_text) {
    std::uint32_t previous = 0;
    for (std::uint32_t c = 0; c <= page_text.char_count; ++c) {
        const std::uint32_t byte = byte_at_char_index(page_text, c);
        CHECK(byte <= page_text.text_bytes);
        CHECK(byte >= previous);                       // 单调不减
        previous = byte;
    }
    for (std::uint32_t c = 0; c < page_text.char_count; ++c) {
        const std::uint32_t byte = byte_at_char_index(page_text, c);
        CHECK(char_index_at_byte(page_text, byte) >= c);
    }
    CHECK(char_index_at_byte(page_text, page_text.text_bytes) == page_text.char_count);
}

struct FakeSource final : IPageTextSource {
    std::vector<std::vector<std::uint16_t>> pages;
    std::uint32_t char_count(int page) const override {
        if (page < 0 || page >= static_cast<int>(pages.size())) return 0;
        return static_cast<std::uint32_t>(pages[static_cast<size_t>(page)].size());
    }
    std::uint32_t read_units(int page, std::uint16_t* out, std::uint32_t capacity) const override {
        if (page < 0 || page >= static_cast<int>(pages.size()) || !out) return 0;
        const auto& units = pages[static_cast<size_t>(page)];
        const std::uint32_t n = capacity < units.size() ? capacity : static_cast<std::uint32_t>(units.size());
        for (std::uint32_t i = 0; i < n; ++i) out[i] = units[i];
        return n;
    }
};

} // namespace

int main()
{
    // ---- 1) ASCII 恒等映射 ----
    {
        const PageText pt = build(ascii("Hello"));
        CHECK(pt.text == "Hello");
        CHECK(pt.text_bytes == 5);
        CHECK(pt.char_count == 5);
        CHECK(pt.anchors.front().char_index == 0 && pt.anchors.front().byte_off == 0);
        CHECK(char_index_at_byte(pt, 0) == 0);
        CHECK(char_index_at_byte(pt, 3) == 3);
        CHECK(byte_at_char_index(pt, 4) == 4);
        CHECK(slice_bytes(pt, 1, 4) == "ell");
        check_roundtrip(pt);
    }

    // ---- 2) CRLF → 单个 '\n'，字符索引不塌缩 ----
    {
        // 'A' '\r' '\n' 'B'
        const std::vector<std::uint16_t> units = {0x0041, 0x000D, 0x000A, 0x0042};
        const PageText pt = build(units);
        CHECK(pt.text == "A\nB");
        CHECK(pt.text_bytes == 3);
        CHECK(pt.char_count == 4);                      // 源码元数不变
        CHECK(byte_at_char_index(pt, 0) == 0);          // 'A'
        CHECK(byte_at_char_index(pt, 1) == 1);          // '\r' → 输出换行
        CHECK(byte_at_char_index(pt, 2) == 2);          // 被跳过的 '\n'：零长度码元
        CHECK(byte_at_char_index(pt, 3) == 2);          // 'B' 与被跳过的 '\n' 同起点
        // 字节 2 处只能有一个「从这里开始」的字符：'B'（索引 3），零长度码元被跨过。
        CHECK(char_index_at_byte(pt, 2) == 3);
        CHECK(char_index_at_byte(pt, 1) == 1);
        check_roundtrip(pt);
    }

    // ---- 3) 孤立 '\r' 也归一成 '\n' ----
    {
        const std::vector<std::uint16_t> units = {0x0041, 0x000D, 0x0042};
        const PageText pt = build(units);
        CHECK(pt.text == "A\nB");
        CHECK(pt.text_bytes == 3);
        CHECK(char_index_at_byte(pt, 2) == 2);
        check_roundtrip(pt);
    }

    // ---- 4) 多字节：中文 3 字节/字符 ----
    {
        // "中" U+4E2D, 'A'
        const std::vector<std::uint16_t> units = {0x4E2D, 0x0041};
        const PageText pt = build(units);
        CHECK(pt.text == "中A");
        CHECK(pt.text_bytes == 4);
        CHECK(char_index_at_byte(pt, 0) == 0);
        CHECK(char_index_at_byte(pt, 3) == 1);          // 第二字符起点
        CHECK(byte_at_char_index(pt, 1) == 3);
        CHECK(slice_bytes(pt, 0, 3) == "中");
        check_roundtrip(pt);
    }

    // ---- 5) 代理对（非 BMP）：占 2 个码元、输出 4 字节 ----
    {
        // U+1F600 = D83D DE00
        const std::vector<std::uint16_t> units = {0xD83D, 0xDE00, 0x0041};
        const PageText pt = build(units);
        CHECK(pt.char_count == 3);
        CHECK(pt.text_bytes == 5);                       // 4 字节 emoji + 'A'
        CHECK(char_index_at_byte(pt, 0) == 0);
        CHECK(char_index_at_byte(pt, 4) == 2);           // 'A' 的字符索引跳过 2 个码元
        CHECK(byte_at_char_index(pt, 2) == 4);
        check_roundtrip(pt);
    }

    // ---- 6) 孤立代理 → U+FFFD，不崩 ----
    {
        const std::vector<std::uint16_t> units = {0xD83D, 0x0041};
        const PageText pt = build(units);
        CHECK(pt.char_count == 2);
        CHECK(pt.text_bytes == 4);                       // U+FFFD(3) + 'A'
        check_roundtrip(pt);
    }

    // ---- 7) U+0000 跳过 ----
    {
        const std::vector<std::uint16_t> units = {0x0041, 0x0000, 0x0042};
        const PageText pt = build(units);
        CHECK(pt.text == "AB");
        CHECK(pt.char_count == 3);
        check_roundtrip(pt);
    }

    // ---- 8) 长文本：锚点密度与跨锚点反查 ----
    {
        std::vector<std::uint16_t> units;
        std::string expected;
        for (int i = 0; i < 1000; ++i) {
            units.push_back(static_cast<std::uint16_t>('a' + (i % 26)));
            expected.push_back(static_cast<char>('a' + (i % 26)));
        }
        const PageText pt = build(units);
        CHECK(pt.text == expected);
        // 每 kAnchorStep 至少一个锚点（再加首尾），密度上限检查。
        const std::size_t max_anchors = units.size() / kAnchorStep + 4;
        CHECK(pt.anchors.size() <= max_anchors);
        CHECK(pt.anchors.size() >= units.size() / (kAnchorStep * 2));
        CHECK(char_index_at_byte(pt, 500) == 500);
        CHECK(byte_at_char_index(pt, 999) == 999);
        check_roundtrip(pt);
    }

    // ---- 9) 大量换行：每行都应有锚点，反查仍准 ----
    {
        std::vector<std::uint16_t> units;
        for (int line = 0; line < 20; ++line) {
            for (int i = 0; i < 7; ++i) units.push_back(static_cast<std::uint16_t>('a' + i));
            units.push_back(0x000D);
            units.push_back(0x000A);
        }
        const PageText pt = build(units);
        CHECK(pt.text_bytes == 20 * 8);                  // 7 字符 + 1 换行
        CHECK(pt.char_count == 20 * 9);
        CHECK(char_index_at_byte(pt, 8) == 9);           // 第二行首字节 → 索引 9
        CHECK(char_index_at_byte(pt, 7) == 7);           // 换行字节 → '\r' 的索引
        check_roundtrip(pt);
    }

    // ---- 10) 越界钳制 ----
    {
        const PageText pt = build(ascii("abc"));
        CHECK(char_index_at_byte(pt, 999) == 3);
        CHECK(byte_at_char_index(pt, 999) == 3);
        CHECK(slice_bytes(pt, 1, 999) == "bc");
        CHECK(slice_bytes(pt, 2, 1).empty());
        CHECK(slice_bytes(pt, 3, 3).empty());
    }

    // ---- 11) 空页 ----
    {
        const PageText pt = build_from_utf16(nullptr, 0);
        CHECK(pt.text.empty());
        CHECK(pt.char_count == 0);
        CHECK(pt.anchors.size() == 1 && pt.anchors[0].char_index == 0);
        CHECK(char_index_at_byte(pt, 0) == 0);
        CHECK(byte_at_char_index(pt, 0) == 0);
    }

    // ---- 12) IPageTextSource 假实现：多页、越界页 ----
    {
        FakeSource source;
        source.pages.push_back(ascii("first"));
        source.pages.push_back({0x4E2D, 0x6587});   // 中文
        const PageText page0 = build_page_text(source, 0);
        const PageText page1 = build_page_text(source, 1);
        const PageText page9 = build_page_text(source, 9);
        CHECK(page0.text == "first");
        CHECK(page1.text == "中文");
        CHECK(page1.char_count == 2);
        CHECK(page9.text.empty());
        CHECK(page9.char_count == 0);
        check_roundtrip(page0);
        check_roundtrip(page1);
    }

    if (g_fail == 0) { std::printf("test_page_text_map: ALL PASS\n"); return 0; }
    std::printf("test_page_text_map: %d FAILURE(S)\n", g_fail);
    return 1;
}
