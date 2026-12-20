// RubyMarkup.cpp —— <ruby> 注音改写成「基字 + 上方小字」的纯行内标记（见 RubyMarkup.h）
#include "RubyMarkup.h"

#include <cctype>
#include <cstddef>

namespace bookcss {
namespace {

// 记号形状（三条约束，都是实测结论）：
//   1. 注音要「抬到基字上方」并「横向压回基字范围内」——用 position:relative 的
//      top/left 负偏移。注意 vertical-align 的**长度**值本引擎不认（只认 super/text-top/top
//      等关键字，实测 0.75em~2.6em 抬高量恒为 0），位置只能用 top；
//   2. 行盒要能容纳注音 —— 末尾补一个零宽空格 + line-height 撑高本行行盒，
//      否则 line-height 偏小时注音会压到上一行；
//   3. 只用行内变换，不引入原子行内块（display:inline-block）。这不是因为内联块排错：
//      实测内联块在两端对齐的行里位置正确（x 在内容框内，justify 与 left 一致），
//      但它会把注音的排版宽度单独占掉、且需要内层 block 才能叠两行，比行内变换复杂；
//      行内变换的量测宽度与绘制位置都更可控。
// 注音横向居中量按「每字约 0.25 基字 em」估算（55% 字号下拉丁字母的常见宽度），
// 只求居中近似；基字宽度不受影响（基字本身就是普通行内文本）。
constexpr const char* kAnnoOpen =
    "<span class=\"ruby-anno\" style=\"font-size:55%;line-height:1;position:relative;"
    "top:-1.40em;left:";
constexpr const char* kAnnoMid = "em;white-space:nowrap\">";
// 零宽空格撑行盒：不产生墨迹、不占宽度，只把本行行高抬到 1.55em。
constexpr const char* kStrut = "<span style=\"line-height:1.55\">&#8203;</span>";
constexpr const char* kSpanClose = "</span>";

struct Tag {
    std::string name;                  // 小写标签名
    bool is_end = false;
    std::size_t begin = 0;             // '<'
    std::size_t end = 0;               // '>'
    bool ok = false;
};

Tag read_tag(const std::string& s, std::size_t pos)
{
    Tag t;
    t.begin = pos;
    if (pos >= s.size() || s[pos] != '<') return t;
    const std::size_t close = s.find('>', pos + 1);
    if (close == std::string::npos) return t;
    std::size_t i = pos + 1;
    if (i < close && s[i] == '/') {
        t.is_end = true;
        ++i;
    }
    const std::size_t name_begin = i;
    while (i < close && !std::isspace(static_cast<unsigned char>(s[i])) && s[i] != '/') ++i;
    if (i == name_begin) return t;
    t.name.assign(s, name_begin, i - name_begin);
    for (char& c : t.name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    t.end = close;
    t.ok = true;
    return t;
}

void trim(std::string& s)
{
    const std::size_t b = s.find_first_not_of(" \t\r\n");
    const std::size_t e = s.find_last_not_of(" \t\r\n");
    if (b == std::string::npos) {
        s.clear();
        return;
    }
    s = s.substr(b, e - b + 1);
}

// 基字首个可见字符的宽度估计（em）：CJK 全角 1，拉丁半角 0.5。只用于注音居中量。
double base_width_em(const std::string& base)
{
    for (std::size_t i = 0; i < base.size();) {
        const unsigned char c = static_cast<unsigned char>(base[i]);
        std::uint32_t cp = c;
        std::size_t adv = 1;
        if ((c & 0xE0) == 0xC0 && i + 1 < base.size()) {
            cp = ((c & 0x1Fu) << 6) | (static_cast<unsigned char>(base[i + 1]) & 0x3Fu);
            adv = 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < base.size()) {
            cp = ((c & 0x0Fu) << 12) | ((static_cast<unsigned char>(base[i + 1]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(base[i + 2]) & 0x3Fu);
            adv = 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < base.size()) {
            cp = ((c & 0x07u) << 18) | ((static_cast<unsigned char>(base[i + 1]) & 0x3Fu) << 12) |
                 ((static_cast<unsigned char>(base[i + 2]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(base[i + 3]) & 0x3Fu);
            adv = 4;
        }
        if (cp == '<') {   // 跳过标签
            const std::size_t close = base.find('>', i);
            if (close == std::string::npos) return 1.0;
            i = close + 1;
            continue;
        }
        if (cp <= 0x20) {
            i += adv;
            continue;
        }
        return (cp >= 0x2E80) ? 1.0 : 0.5;
    }
    return 1.0;
}

// 注音字符数（不含标签，按码点计）。
int anno_length(const std::string& anno)
{
    int n = 0;
    for (std::size_t i = 0; i < anno.size();) {
        if (anno[i] == '<') {
            const std::size_t close = anno.find('>', i);
            if (close == std::string::npos) break;
            i = close + 1;
            continue;
        }
        const unsigned char c = static_cast<unsigned char>(anno[i]);
        if ((c & 0xF8) == 0xF0) i += 4;
        else if ((c & 0xF0) == 0xE0) i += 3;
        else if ((c & 0xE0) == 0xC0) i += 2;
        else ++i;
        ++n;
    }
    return n;
}

// 从 open（指向 <ruby 的 '<'）找配对的 </ruby>，返回其起始位置；不配对返回 npos。
std::size_t match_ruby(const std::string& s, std::size_t open, std::size_t limit)
{
    int depth = 0;
    std::size_t i = open;
    while (i < limit) {
        const std::size_t lt = s.find('<', i);
        if (lt == std::string::npos || lt >= limit) return std::string::npos;
        const Tag t = read_tag(s, lt);
        if (!t.ok || t.end >= limit) {
            i = lt + 1;
            continue;
        }
        if (t.name == "ruby") {
            if (t.is_end) {
                if (--depth == 0) return lt;
            } else {
                ++depth;
            }
        }
        i = t.end + 1;
    }
    return std::string::npos;
}

// 把 <ruby> 体（嵌套 ruby 已展开）拆成基字与注音，给出改写后的标记。
std::string wrap_ruby(const std::string& body)
{
    std::string base;
    std::string anno;
    std::string* dst = &base;
    std::size_t i = 0;
    while (i < body.size()) {
        if (body[i] != '<') {
            dst->push_back(body[i]);
            ++i;
            continue;
        }
        const Tag t = read_tag(body, i);
        if (!t.ok) {
            dst->push_back(body[i]);
            ++i;
            continue;
        }
        if (t.name == "rt" || t.name == "rtc") {
            dst = t.is_end ? &base : &anno;
            i = t.end + 1;
            continue;
        }
        if (t.name == "rp") {
            // 丢弃 <rp>…</rp>（含内容）；孤立 <rp> 同样丢弃它本身。
            if (!t.is_end) {
                std::size_t j = t.end + 1;
                std::size_t depth = 1;
                while (j < body.size() && depth > 0) {
                    const std::size_t lt = body.find('<', j);
                    if (lt == std::string::npos) {
                        j = body.size();
                        break;
                    }
                    const Tag rp = read_tag(body, lt);
                    if (!rp.ok) {
                        j = lt + 1;
                        continue;
                    }
                    if (rp.name == "rp") depth += rp.is_end ? -1 : 1;
                    j = rp.end + 1;
                }
                i = j;
            } else {
                i = t.end + 1;
            }
            continue;
        }
        dst->append(body, i, t.end - i + 1);
        i = t.end + 1;
    }
    trim(base);
    trim(anno);
    if (anno.empty() || base.empty()) return base;

    // 注音居中量：把注音左移 (基字宽 + 注音宽)/2，换算成注音自己的 em（字号 55%）。
    const double base_em = base_width_em(base);
    const double anno_em = 0.25 * static_cast<double>(anno_length(anno));
    const double shift = -(base_em + anno_em) / 2.0 / 0.55;

    char shift_text[32];
    std::snprintf(shift_text, sizeof(shift_text), "%.2f", shift);

    return base + kAnnoOpen + shift_text + kAnnoMid + anno + kSpanClose + kStrut;
}

std::string expand(const std::string& s, std::size_t begin, std::size_t end)
{
    std::string out;
    std::size_t i = begin;
    while (i < end) {
        const std::size_t lt = s.find('<', i);
        if (lt == std::string::npos || lt >= end) {
            out.append(s, i, end - i);
            break;
        }
        out.append(s, i, lt - i);
        const Tag t = read_tag(s, lt);
        if (!t.ok || t.end >= end) {
            out.append(s, lt, end - lt);
            break;
        }
        if (!t.is_end && t.name == "ruby") {
            const std::size_t close = match_ruby(s, lt, end);
            if (close == std::string::npos) {
                out.append(s, lt, end - lt);   // 未闭合：整段原样，不做半截改写
                break;
            }
            out += wrap_ruby(expand(s, t.end + 1, close));
            const Tag close_tag = read_tag(s, close);
            i = (close_tag.ok && close_tag.end < end) ? close_tag.end + 1 : close + 4;
            continue;
        }
        out.append(s, lt, t.end - lt + 1);
        i = t.end + 1;
    }
    return out;
}

} // namespace

void rewrite_ruby(std::string& html)
{
    if (html.find("<ruby") == std::string::npos && html.find("<RUBY") == std::string::npos &&
        html.find("<Ruby") == std::string::npos)
        return;
    html = expand(html, 0, html.size());
}

} // namespace bookcss
