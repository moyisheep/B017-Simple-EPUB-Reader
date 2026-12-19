#ifndef BOOK_WORD_COUNT_H
#define BOOK_WORD_COUNT_H

// 字数统计（多语言口径）：CJK 每字计 1，ASCII 字母/数字按空白与标点切词。
// 从 EPUBBook.cpp 的 HtmlWordCounter 抽出，供容器层各格式共用同一口径：
//   - count_text()：纯文本（TXT / DjVu 文本层）
//   - count_html()：Gumbo 解析后剔出正文（EPUB / MOBI / CHM / HTML / Markdown；
//     实现在 WordCount.cpp，避免 gumbo.h 的 `fileno` 宏泄漏到各格式 TU）
// 纯函数、无共享状态，可多线程并发调用。

#include <cctype>
#include <cstddef>
#include <string>

namespace bookword {

// 单章正文上限：畸形文档不把整本塞进一个字符串。
inline constexpr size_t MAX_TEXT_BYTES = 64ull * 1024 * 1024;

inline size_t get_utf8_char_len(unsigned char first_byte) {
    if ((first_byte & 0x80) == 0x00) return 1;       // 0xxxxxxx (ASCII)
    if ((first_byte & 0xE0) == 0xC0) return 2;       // 110xxxxx
    if ((first_byte & 0xF0) == 0xE0) return 3;       // 1110xxxx
    if ((first_byte & 0xF8) == 0xF0) return 4;       // 11110xxx
    return 1;   // 非法字符按单字节处理
}

// CJK（汉字/日文假名/韩文谚文）范围按 UTF-8 前两字节粗略判定：覆盖常用区。
inline bool is_cjk_char(const std::string& text, size_t pos, size_t char_len) {
    if (char_len < 3) return false;
    const unsigned char b1 = static_cast<unsigned char>(text[pos]);
    const unsigned char b2 = static_cast<unsigned char>(text[pos + 1]);
    if (b1 == 0xE4 && b2 >= 0xB8) return true;                    // 4E00-9FFF
    if (b1 >= 0xE5 && b1 <= 0xE9) return true;
    if (b1 == 0xE3 && b2 >= 0x81 && b2 <= 0x8F) return true;      // 3040-30FF
    if (b1 == 0xEA && b2 >= 0xB0) return true;                    // AC00-D7AF
    if (b1 >= 0xEB && b1 <= 0xED) return true;
    return false;
}

inline size_t count_multilingual_words(const std::string& text) {
    if (text.empty()) return 0;
    size_t word_count = 0;
    bool in_word = false;
    for (size_t i = 0; i < text.size();) {
        const unsigned char lead_byte = static_cast<unsigned char>(text[i]);
        const size_t char_len = get_utf8_char_len(lead_byte);
        if (i + char_len > text.size()) break;   // 截断的尾字节不计数
        if (is_cjk_char(text, i, char_len)) {
            if (in_word) { ++word_count; in_word = false; }
            ++word_count;
        } else if (char_len == 1 && std::isalnum(lead_byte)) {
            if (!in_word) in_word = true;
        } else {
            if (in_word) { ++word_count; in_word = false; }
        }
        i += char_len;
    }
    if (in_word) ++word_count;
    return word_count;
}

// 连续空白折叠为单空格并去首尾（与 HTML 文本语义一致）。
inline std::string collapse_whitespace(const std::string& raw_text) {
    std::string result;
    result.reserve(raw_text.size());
    bool in_whitespace = false;
    for (char c : raw_text) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!in_whitespace) { result += ' '; in_whitespace = true; }
        } else {
            result += c;
            in_whitespace = false;
        }
    }
    if (!result.empty() && result.back() == ' ') result.pop_back();
    if (!result.empty() && result.front() == ' ') result.erase(0, 1);
    return result;
}

inline size_t count_text(const std::string& plain_utf8) {
    return count_multilingual_words(collapse_whitespace(plain_utf8));
}

// Gumbo 解析 → 剔出 script/style 与标签 → count_text。实现在 WordCount.cpp。
size_t count_html(const std::string& html_content);

} // namespace bookword

#endif // BOOK_WORD_COUNT_H
