#include "TextBreak.h"

#include <cstring>
#include <string>
#include <vector>

namespace render {
namespace {

void append_utf8(std::string& out, std::uint32_t cp)
{
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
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

bool is_space_cp(std::uint32_t cp)
{
    return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == '\f';
}

} // namespace

std::size_t utf8_next_cp(const char* text, std::size_t n, std::size_t i, std::uint32_t* cp)
{
    const unsigned char c = static_cast<unsigned char>(text[i]);
    if (c < 0x80) {
        *cp = c;
        return 1;
    }
    if ((c & 0xE0) == 0xC0 && i + 1 < n) {
        *cp = ((c & 0x1Fu) << 6) | (static_cast<unsigned char>(text[i + 1]) & 0x3Fu);
        return 2;
    }
    if ((c & 0xF0) == 0xE0 && i + 2 < n) {
        *cp = ((c & 0x0Fu) << 12) | ((static_cast<unsigned char>(text[i + 1]) & 0x3Fu) << 6) |
              (static_cast<unsigned char>(text[i + 2]) & 0x3Fu);
        return 3;
    }
    if ((c & 0xF8) == 0xF0 && i + 3 < n) {
        *cp = ((c & 0x07u) << 18) | ((static_cast<unsigned char>(text[i + 1]) & 0x3Fu) << 12) |
              ((static_cast<unsigned char>(text[i + 2]) & 0x3Fu) << 6) |
              (static_cast<unsigned char>(text[i + 3]) & 0x3Fu);
        return 4;
    }
    *cp = c;   // 非法起始字节：当单字节处理
    return 1;
}

bool is_closing_punct(std::uint32_t cp)
{
    switch (cp) {
        // 中文常用收尾标点（含全角与半角）
        case 0x3001:   // 、
        case 0x3002:   // 。
        case 0xFF0C:   // ，
        case 0xFF1B:   // ；
        case 0xFF1A:   // ：
        case 0xFF1F:   // ？
        case 0xFF01:   // ！
        case 0xFF0E:   // ．
        case 0xFF61:   // ｡
        case 0xFF64:   // ､
        case 0x3005:   // 々（叠字，跟随前字）
        case 0x30FB:   // ・
        // 收尾括号/引号
        case 0xFF09:   // ）
        case 0x3011:   // 】
        case 0x300D:   // 」
        case 0x300F:   // 』
        case 0x300B:   // 》
        case 0x3009:   // 〉
        case 0x3015:   // 〕
        case 0xFF3D:   // ］
        case 0xFF5D:   // ｝
        case 0x3017:   // 〕(变体)
        case 0x3019:   // 〗
        case 0x301B:   // 〛
        // 省略号 / 破折号 / 波纹（收尾语义）
        case 0x2026:   // …
        case 0xFF5E:   // ～
        case 0x30FC:   // ー（长音，粘前字）
        // 半角/西文收尾标点（同样不该出现在行首）
        case ',':
        case '.':
        case ';':
        case ':':
        case '!':
        case '?':
        case ')':
        case ']':
        case '}':
        case '%':
            return true;
        default:
            return false;
    }
}

bool is_small_kana(std::uint32_t cp)
{
    switch (cp) {
        // 平假名小写 / 促音
        case 0x3041:   // ぁ
        case 0x3043:   // ぃ
        case 0x3045:   // ぅ
        case 0x3047:   // ぇ
        case 0x3049:   // ぉ
        case 0x3063:   // っ
        case 0x3083:   // ゃ
        case 0x3085:   // ゅ
        case 0x3087:   // ょ
        case 0x308E:   // ゎ
        case 0x3095:   // ゕ
        case 0x3096:   // ゖ
        // 片假名小写 / 促音
        case 0x30A1:   // ァ
        case 0x30A3:   // ィ
        case 0x30A5:   // ゥ
        case 0x30A7:   // ェ
        case 0x30A9:   // ォ
        case 0x30C3:   // ッ
        case 0x30E3:   // ャ
        case 0x30E5:   // ュ
        case 0x30E7:   // ョ
        case 0x30EE:   // ヮ
        case 0x30F5:   // ヵ
        case 0x30F6:   // ヶ
        // 半角片假名小写 / 促音
        case 0xFF67:   // ｧ
        case 0xFF68:   // ｨ
        case 0xFF69:   // ｩ
        case 0xFF6A:   // ｪ
        case 0xFF6B:   // ｫ
        case 0xFF6C:   // ｬ
        case 0xFF6D:   // ｭ
        case 0xFF6E:   // ｮ
        case 0xFF6F:   // ｯ
            return true;
        default:
            return false;
    }
}

bool is_opening_punct(std::uint32_t cp)
{
    switch (cp) {
        case 0xFF08:   // （
        case 0x3010:   // 【
        case 0x300C:   // 「
        case 0x300E:   // 『
        case 0x300A:   // 《
        case 0x3008:   // 〈
        case 0x3014:   // 〔
        case 0xFF3B:   // ［
        case 0xFF5B:   // ｛
        case 0x3016:   // 〖
        case 0x3018:   // 〘
        case 0x301A:   // 〚
        case 0x2018:   // ‘
        case 0x201C:   // “
        case '(':
        case '[':
        case '{':
            return true;
        default:
            return false;
    }
}

bool is_cjk_char(std::uint32_t cp)
{
    // 统一汉字（基本区 + 扩展 A + 兼容区）、CJK 标点、全角区、假名。
    // 与 litehtml 默认实现只认 U+4E00–U+9FCC 相比，这里把扩展区与全角标点也算进「逐字可断」，
    // 收尾/开首标点由上面两张表单独扣住，不受此函数影响。
    if (cp >= 0x4E00 && cp <= 0x9FFF) return true;
    if (cp >= 0x3400 && cp <= 0x4DBF) return true;
    if (cp >= 0xF900 && cp <= 0xFAFF) return true;
    if (cp >= 0x20000 && cp <= 0x2FA1F) return true;
    if (cp >= 0x3000 && cp <= 0x303F) return true;   // CJK 标点
    if (cp >= 0xFF00 && cp <= 0xFF65) return true;   // 全角字符
    if (cp >= 0x3040 && cp <= 0x30FF) return true;   // 平假名 / 片假名
    return false;
}

bool is_cjk_latin_boundary(std::uint32_t prev, std::uint32_t next)
{
    if (prev == 0 || next == 0) return false;
    const bool aCjk = is_cjk_char(prev);
    if (aCjk == is_cjk_char(next)) return false;
    const auto isLatin = [](std::uint32_t cp) {
        return cp < 0x80 && ((cp >= '0' && cp <= '9') ||
                             (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z'));
    };
    return aCjk ? isLatin(next) : isLatin(prev);
}

void split_text_kinsoku(const char* text, const std::function<void(const char*)>& on_word,
                        const std::function<void(const char*)>& on_space)
{
    if (!text || !*text) return;
    const std::size_t n = std::strlen(text);

    // 词元必须按**原文顺序**连同空白一起交出：litehtml 按回调顺序 append 子节点。
    // 若先把词元攒齐再统一交出，所有 el_space 都会排到所有 el_text 之前 —— 行首空白
    // 被 CSS 折叠掉后，整段文字变成词与词粘连（golden 01_basic 的「Secondparagraph」
    // 就是这个症状）。因此只留一个词元的暂存窗口：收尾标点要贴上一个词元，它必须
    // 还没被交出。
    std::string pending;   // 已收尾、尚未交出的上一个词元
    std::string cur;       // 正在攒的词元
    std::string prefix;    // 待贴到下一个词元头部的开首标点

    auto emit_pending = [&] {
        if (pending.empty()) return;
        if (on_word) on_word(pending.c_str());
        pending.clear();
    };
    auto flush = [&] {
        if (cur.empty()) return;
        emit_pending();
        pending = prefix + cur;
        cur.clear();
        prefix.clear();
    };

    std::size_t i = 0;
    while (i < n) {
        std::uint32_t cp = 0;
        const std::size_t adv = utf8_next_cp(text, n, i, &cp);
        i += adv;

        if (is_space_cp(cp)) {
            flush();
            emit_pending();          // 空白之前的词元必须先落地，否则顺序会倒
            std::string sp;
            append_utf8(sp, cp);
            if (on_space) on_space(sp.c_str());
            continue;
        }
        if (is_opening_punct(cp)) {
            // 开首标点自成前缀：先收掉已攒的词，再把它攒进前缀，等下一个词元来贴。
            flush();
            append_utf8(prefix, cp);
            continue;
        }
        if (is_closing_punct(cp)) {
            // 收尾标点贴**前**：CJK 每字都已出词元，正常路径贴到暂存的上一词元上。
            if (cur.empty() && !pending.empty()) {
                append_utf8(pending, cp);
                continue;
            }
            append_utf8(cur, cp);
            continue;
        }
        if (is_small_kana(cp)) {
            // 小假名不得落行首（JLREQ 3.8/3.9）：与收尾标点同侧，贴到前一个词元上，
            // 「き」+「ゃ」合成一个词元，断行器不会在两者之间断。
            if (cur.empty() && !pending.empty()) {
                append_utf8(pending, cp);
                continue;
            }
            append_utf8(cur, cp);
            continue;
        }
        if (cp == 0x00AD) {
            // 软连字符（U+00AD）：只提供断行机会，本身不落字（UAX #14 BA）。
            // 收掉当前词元即形成一个可断点；软连字符不进任何词元。
            flush();
            continue;
        }
        if (is_cjk_char(cp)) {
            // CJK 逐字可断：先把已有词元收掉，本字与待贴前缀组成一个词元。
            flush();
            append_utf8(cur, cp);
            flush();
            continue;
        }
        append_utf8(cur, cp);   // ASCII 单词 / 数字串：整体不拆
    }
    flush();
    emit_pending();
}

} // namespace render
