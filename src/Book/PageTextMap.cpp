#include "PageTextMap.h"

#include <algorithm>

namespace pagetext {
namespace {

constexpr std::uint32_t kReplacementChar = 0xFFFD;

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

int utf8_length(unsigned char lead) {
    if (lead < 0x80) return 1;
    if ((lead & 0xE0) == 0xC0) return 2;
    if ((lead & 0xF0) == 0xE0) return 3;
    if ((lead & 0xF8) == 0xF0) return 4;
    return 1;   // 非法首字节：按 1 字节前进，保证不越界
}

std::uint32_t utf8_codepoint(const std::string& text, std::uint32_t off, int len) {
    const auto* p = reinterpret_cast<const unsigned char*>(text.data() + off);
    switch (len) {
    case 2: return static_cast<std::uint32_t>(((p[0] & 0x1F) << 6) | (p[1] & 0x3F));
    case 3: return static_cast<std::uint32_t>(((p[0] & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F));
    case 4: return static_cast<std::uint32_t>(((p[0] & 0x07) << 18) | ((p[1] & 0x3F) << 12) |
                                              ((p[2] & 0x3F) << 6) | (p[3] & 0x3F));
    default: return p[0];
    }
}

bool is_high_surrogate(std::uint16_t unit) { return unit >= 0xD800 && unit <= 0xDBFF; }
bool is_low_surrogate(std::uint16_t unit) { return unit >= 0xDC00 && unit <= 0xDFFF; }

void add_anchor(PageText& page_text, std::uint32_t char_index) {
    if (!page_text.anchors.empty()) {
        const Anchor& last = page_text.anchors.back();
        if (last.char_index == char_index && last.byte_off == page_text.text_bytes) return;
    }
    Anchor anchor;
    anchor.char_index = char_index;
    anchor.byte_off = page_text.text_bytes;
    page_text.anchors.push_back(anchor);
}

// 取离 byte_off 最近的、不大于它的锚点下标。
std::size_t anchor_for_byte(const PageText& page_text, std::uint32_t byte_off) {
    std::size_t lo = 0;
    std::size_t hi = page_text.anchors.size();
    while (lo + 1 < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        if (page_text.anchors[mid].byte_off <= byte_off) lo = mid;
        else hi = mid;
    }
    return lo;
}

// 取离 char_index 最近的、不大于它的锚点下标。
std::size_t anchor_for_char(const PageText& page_text, std::uint32_t char_index) {
    std::size_t lo = 0;
    std::size_t hi = page_text.anchors.size();
    while (lo + 1 < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        if (page_text.anchors[mid].char_index <= char_index) lo = mid;
        else hi = mid;
    }
    return lo;
}

} // namespace

PageText build_from_utf16(const std::uint16_t* units, std::size_t unit_count) {
    PageText page_text;
    page_text.text.reserve(unit_count);
    page_text.anchors.reserve(unit_count / kAnchorStep + 8);

    // 锚点记的是「该码元产出字节的起点」，所以必须在 append 之前取偏移。
    auto anchor_at = [&page_text](std::uint32_t char_index, std::uint32_t byte_off) {
        if (!page_text.anchors.empty()) {
            const Anchor& last = page_text.anchors.back();
            if (last.char_index == char_index && last.byte_off == byte_off) return;
        }
        Anchor anchor;
        anchor.char_index = char_index;
        anchor.byte_off = byte_off;
        page_text.anchors.push_back(anchor);
    };

    if (!units || unit_count == 0) {
        anchor_at(0, 0);
        return page_text;
    }

    page_text.char_count = static_cast<std::uint32_t>(unit_count);
    anchor_at(0, 0);

    // 产出 0 字节的码元（"\r\n" 的第二码元、U+0000）会让「字节偏移→字符索引」出现
    // 多个候选，因此在它之后紧跟的那个码元上强制补一个锚点，反查时才能消歧。
    bool anchor_next = false;

    for (std::size_t i = 0; i < unit_count; ++i) {
        const std::uint16_t unit = units[i];
        const std::uint32_t char_index = static_cast<std::uint32_t>(i);
        const std::uint32_t start = page_text.text_bytes;

        if (anchor_next) {
            anchor_at(char_index, start);
            anchor_next = false;
        }
        if (i > 0 && (i % kAnchorStep) == 0) anchor_at(char_index, start);

        if (unit == 0x0000) {
            anchor_at(char_index, start);
            anchor_next = true;
            continue;
        }
        if (unit == 0x000A) {                     // '\n'
            if (i > 0 && units[i - 1] == 0x000D) {
                anchor_at(char_index, start);     // "\r\n" 第二码元：零长度，仍留锚点
                anchor_next = true;
                continue;
            }
            page_text.text.push_back('\n');
            page_text.text_bytes = static_cast<std::uint32_t>(page_text.text.size());
            anchor_at(char_index, start);
            continue;
        }
        if (unit == 0x000D) {                     // '\r'
            page_text.text.push_back('\n');
            page_text.text_bytes = static_cast<std::uint32_t>(page_text.text.size());
            anchor_at(char_index, start);
            continue;
        }
        if (is_high_surrogate(unit) && i + 1 < unit_count && is_low_surrogate(units[i + 1])) {
            const std::uint32_t cp = 0x10000u +
                ((static_cast<std::uint32_t>(unit) - 0xD800u) << 10) +
                (static_cast<std::uint32_t>(units[i + 1]) - 0xDC00u);
            append_utf8(page_text.text, cp);
            page_text.text_bytes = static_cast<std::uint32_t>(page_text.text.size());
            ++i;                                  // 低代理码元已消费
            continue;
        }
        if (is_high_surrogate(unit) || is_low_surrogate(unit)) {
            append_utf8(page_text.text, kReplacementChar);   // 孤立代理：替换字符
        } else {
            append_utf8(page_text.text, unit);
        }
        page_text.text_bytes = static_cast<std::uint32_t>(page_text.text.size());
    }

    page_text.text_bytes = static_cast<std::uint32_t>(page_text.text.size());
    return page_text;
}

std::uint32_t char_index_at_byte(const PageText& page_text, std::uint32_t byte_off) {
    if (page_text.anchors.empty()) return 0;
    if (byte_off >= page_text.text_bytes) return page_text.char_count;

    const std::size_t slot = anchor_for_byte(page_text, byte_off);
    std::uint32_t char_index = page_text.anchors[slot].char_index;
    std::uint32_t off = page_text.anchors[slot].byte_off;

    while (off < byte_off && off < page_text.text_bytes) {
        const int len = utf8_length(static_cast<unsigned char>(page_text.text[off]));
        const std::uint32_t cp = utf8_codepoint(page_text.text, off, len);
        if (off + static_cast<std::uint32_t>(len) > byte_off) return char_index;   // 落在字符内部
        char_index += (cp > 0xFFFF) ? 2u : 1u;
        off += static_cast<std::uint32_t>(len);
    }

    // 边界消歧：恰好停在该字节上的零长度码元（如 "\r\n" 的第二码元）应被跨过，
    // 让「字节→字符」给出真正从该字节开始的那个字符。
    for (const Anchor& anchor : page_text.anchors) {
        if (anchor.byte_off == off && anchor.byte_off == byte_off && anchor.char_index > char_index) {
            char_index = anchor.char_index;
        }
    }
    return char_index;
}

std::uint32_t byte_at_char_index(const PageText& page_text, std::uint32_t char_index) {
    if (page_text.anchors.empty()) return 0;
    if (char_index >= page_text.char_count) return page_text.text_bytes;

    const std::size_t slot = anchor_for_char(page_text, char_index);
    std::uint32_t current = page_text.anchors[slot].char_index;
    std::uint32_t off = page_text.anchors[slot].byte_off;

    while (current < char_index && off < page_text.text_bytes) {
        const int len = utf8_length(static_cast<unsigned char>(page_text.text[off]));
        const std::uint32_t cp = utf8_codepoint(page_text.text, off, len);
        current += (cp > 0xFFFF) ? 2u : 1u;
        off += static_cast<std::uint32_t>(len);
    }
    return off;
}

std::string slice_bytes(const PageText& page_text, std::uint32_t begin, std::uint32_t end) {
    if (begin >= end) return {};
    const std::uint32_t from = std::min(begin, page_text.text_bytes);
    const std::uint32_t to = std::min(end, page_text.text_bytes);
    if (from >= to) return {};
    return page_text.text.substr(from, to - from);
}

PageText build_page_text(const IPageTextSource& source, int page) {
    const std::uint32_t count = source.char_count(page);
    if (count == 0) {
        PageText empty;
        empty.anchors.push_back(Anchor{});
        return empty;
    }
    std::vector<std::uint16_t> units(count);
    const std::uint32_t got = source.read_units(page, units.data(), count);
    return build_from_utf16(units.data(), got);
}

} // namespace pagetext
