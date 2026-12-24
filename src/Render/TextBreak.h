// ============================================================
// TextBreak.h —— 中文行内断行（避头尾）词元切分
//
// litehtml 默认的 document_container::split_text 只做两件事：空白成词、CJK
// (U+4E00–U+9FCC) 逐字成词，其余全部攒成一个词。于是收尾标点（，。」…）不在 CJK
// 区段，会被切成一个独立词元 —— 断行器可以把它放到下一行的行首（违反避头尾）；
// 开首标点（「（『…）同样可以孤零零留在行尾。
//
// 本模块提供同一接口的替代实现：CJK 仍逐字可断（中文允许任意字间断行），但
//   1) 收尾标点贴在**前**一个词元尾部（因此永远不会出现在行首）；
//   2) 开首标点贴在**后**一个词元头部（因此永远不会留在行尾）；
//   3) 连续标点整串粘在同一侧（「……」不会被拆到两行）；
//   4) ASCII 单词与数字串整体不拆（1000 / Hello 不会被劈开）。
// 不做行宽判断（那是断行器的职责）：本模块只保证「切出来的词元之间」的可断点合法。
// ============================================================
#pragma once

#include <cstdint>
#include <functional>

namespace render {

// 收尾标点：不允许出现在行首。
bool is_closing_punct(std::uint32_t cp);
// 小假名 / 促音（JLREQ 3.8–3.9）：不得落在行首，贴前一个词元（「きゃ」不拆行）。
bool is_small_kana(std::uint32_t cp);
// 开首标点：不允许出现在行尾。
bool is_opening_punct(std::uint32_t cp);
// 中文/CJK 语段（含全角标点区）：逐字可断。
bool is_cjk_char(std::uint32_t cp);
// 汉字 ↔ 拉丁字母/数字 的相邻边界（中西文间距只在这种边界上加缝）。
bool is_cjk_latin_boundary(std::uint32_t prev, std::uint32_t next);

// 把一段 UTF-8 文本切成词元：on_word 收词元（不含空白），on_space 收空白字符本身。
void split_text_kinsoku(const char* text, const std::function<void(const char*)>& on_word,
                        const std::function<void(const char*)>& on_space);

// 逐个码点迭代 UTF-8（非法字节按单字节处理，不抛不跳）。供测试与上层复用。
std::size_t utf8_next_cp(const char* text, std::size_t n, std::size_t i, std::uint32_t* cp);

} // namespace render
