// MathLayout.cpp —— 见 MathLayout.h。零平台 / 零后端依赖。
#include "MathLayout.h"
#include "../Core/TextUtil.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <list>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace srmath {
namespace {

// ---------- 编码 / 转义 ----------

std::string b64_encode(const std::string& in) {
    static const char* T =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    const auto* p = reinterpret_cast<const unsigned char*>(in.data());
    size_t n = in.size();
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = p[i] << 16;
        if (i + 1 < n) v |= p[i + 1] << 8;
        if (i + 2 < n) v |= p[i + 2];
        out.push_back(T[(v >> 18) & 63]);
        out.push_back(T[(v >> 12) & 63]);
        out.push_back(i + 1 < n ? T[(v >> 6) & 63] : '=');
        out.push_back(i + 2 < n ? T[v & 63] : '=');
    }
    return out;
}

std::string xml_escape(const std::string& s) {
    return textutil::escape_html(s, textutil::HtmlEscape::Attribute);
}

// 粗略字宽（px）：ASCII 字母数字偏窄，运算符中等，非 ASCII 宽字。
int glyph_width(const std::string& s) {
    int w = 0;
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            if (std::isalnum(c)) w += 9;
            else if (c == ' ') w += 5;
            else w += 10;
            ++i;
        } else {
            int extra = (c >= 0xE0) ? 2 : 1;
            w += 12;
            i += static_cast<size_t>(1 + extra);
        }
    }
    return w;
}

// ---------- 极简 MathML 树（带属性） ----------

struct MNode {
    std::string tag;  // 小写；"#text" 文本节点
    std::string text;
    std::vector<MNode> ch;
    std::vector<std::pair<std::string, std::string>> attrs;   // 名字小写、值已解实体
    bool self_closing = false;
};

std::string lower_tag(const std::string& s) {
    std::string o = s;
    for (char& c : o) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return o;
}

// 命名空间前缀：<mml:math>/<mml:mi> 在 HTML 解析后标签名带前缀（EPUB 里
// xmlns:mml 的写法很常见），标签一律剥掉 "prefix:" 再比对；属性值不经过这里。
std::string strip_ns(const std::string& s) {
    const size_t colon = s.find(':');
    return colon == std::string::npos ? s : s.substr(colon + 1);
}

void append_utf8(std::string& out, unsigned cp) {
    if (cp < 0x80) { out.push_back(static_cast<char>(cp)); }
    else if (cp < 0x800) {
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

std::string decode_entities(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '&') { o.push_back(s[i]); continue; }
        const size_t semi = s.find(';', i + 1);
        if (semi == std::string::npos || semi - i > 12) { o.push_back('&'); continue; }
        const std::string name = s.substr(i + 1, semi - i - 1);
        if (name == "amp") o.push_back('&');
        else if (name == "lt") o.push_back('<');
        else if (name == "gt") o.push_back('>');
        else if (name == "quot") o.push_back('"');
        else if (name == "apos") o.push_back('\'');
        else if (name == "nbsp") append_utf8(o, 0xA0);
        else if (name == "thinsp") append_utf8(o, 0x2009);
        else if (name == "minus") append_utf8(o, 0x2212);
        else if (name == "times") append_utf8(o, 0xD7);
        else if (name == "divide") append_utf8(o, 0xF7);
        else if (name == "middot") append_utf8(o, 0xB7);
        else if (name == "plusmn" || name == "plusminus") append_utf8(o, 0xB1);
        else if (name == "le" || name == "leq") append_utf8(o, 0x2264);
        else if (name == "ge" || name == "geq") append_utf8(o, 0x2265);
        else if (name == "ne" || name == "neq") append_utf8(o, 0x2260);
        else if (name == "infin") append_utf8(o, 0x221E);
        else if (name == "sum") append_utf8(o, 0x2211);
        else if (name == "prod") append_utf8(o, 0x220F);
        else if (name == "int") append_utf8(o, 0x222B);
        else if (name == "radic") append_utf8(o, 0x221A);
        else if (name == "part") append_utf8(o, 0x2202);
        else if (name == "nabla") append_utf8(o, 0x2207);
        else if (name == "hellip") append_utf8(o, 0x2026);
        else if (name == "prime") append_utf8(o, 0x2032);
        else if (name == "larr") append_utf8(o, 0x2190);
        else if (name == "rarr") append_utf8(o, 0x2192);
        else if (!name.empty() && name[0] == '#') {
            bool hex = name.size() > 1 && (name[1] == 'x' || name[1] == 'X');
            unsigned long cp = 0;
            bool ok = !name.empty();
            for (size_t k = hex ? 2 : 1; k < name.size() && ok; ++k) {
                const char c = name[k];
                int v = -1;
                if (c >= '0' && c <= '9') v = c - '0';
                else if (hex && c >= 'a' && c <= 'f') v = c - 'a' + 10;
                else if (hex && c >= 'A' && c <= 'F') v = c - 'A' + 10;
                if (v < 0) ok = false;
                else cp = cp * (hex ? 16u : 10u) + static_cast<unsigned>(v);
            }
            if (ok && cp > 0 && cp <= 0x10FFFF) append_utf8(o, static_cast<unsigned>(cp));
        } else {
            o += s.substr(i, semi - i + 1);
        }
        i = semi;
    }
    return o;
}

void parse_attrs(const std::string& s, size_t begin, size_t end,
                 std::vector<std::pair<std::string, std::string>>& out) {
    size_t i = begin;
    while (i < end) {
        while (i < end && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        if (i >= end) break;
        const size_t ns = i;
        while (i < end && s[i] != '=' && !std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        std::string name = lower_tag(s.substr(ns, i - ns));
        while (i < end && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        std::string val;
        if (i < end && s[i] == '=') {
            ++i;
            while (i < end && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
            if (i < end && (s[i] == '"' || s[i] == '\'')) {
                const char q = s[i++];
                const size_t vs = i;
                while (i < end && s[i] != q) ++i;
                val = decode_entities(s.substr(vs, i - vs));
                if (i < end) ++i;
            } else {
                const size_t vs = i;
                while (i < end && !std::isspace(static_cast<unsigned char>(s[i]))) ++i;
                val = decode_entities(s.substr(vs, i - vs));
            }
        }
        if (!name.empty()) out.emplace_back(std::move(name), std::move(val));
    }
}

bool parse_open_tag(const std::string& s, size_t& i, std::string& tag, bool& closing,
                    std::vector<std::pair<std::string, std::string>>& attrs,
                    bool& self_closing) {
    if (i >= s.size() || s[i] != '<') return false;
    size_t j = i + 1;
    closing = false;
    self_closing = false;
    attrs.clear();
    if (j < s.size() && s[j] == '/') { closing = true; ++j; }
    const size_t start = j;
    while (j < s.size() && s[j] != '>' && s[j] != '/' &&
           !std::isspace(static_cast<unsigned char>(s[j]))) ++j;
    tag = strip_ns(lower_tag(s.substr(start, j - start)));
    // 扫描到闭 '>'（引号内不截断），顺带判定自闭合。
    size_t k = j;
    char quote = 0;
    for (; k < s.size(); ++k) {
        const char c = s[k];
        if (quote) { if (c == quote) quote = 0; }
        else if (c == '"' || c == '\'') quote = c;
        else if (c == '>') break;
    }
    size_t attr_end = (k < s.size()) ? k : s.size();
    size_t t = attr_end;
    while (t > j && std::isspace(static_cast<unsigned char>(s[t - 1]))) --t;
    if (t > j && s[t - 1] == '/') { self_closing = true; --t; }
    parse_attrs(s, j, t, attrs);
    if (k < s.size()) ++k;
    i = k;
    return true;
}

// MathML 空白规范化：折叠连续空白为单空格并去首尾；纯空白文本节点丢弃
//（缩进/换行若进入文本 run 会被光栅化为缺字方框）。
// 同时剔除 Unicode 不可见运算符（U+2061..U+2064：函数应用/不可见乘/加/分隔），
// 它们有语义无字形，保留会被画成 tofu 方框（W3C 测试页大量使用）。
std::string clean_ws(const std::string& s) {
    std::string out;
    bool last_space = true;
    for (size_t i = 0; i < s.size(); ) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        // U+2061..U+2064 = E2 81 A1..A4
        if (c == 0xE2 && i + 2 < s.size() &&
            static_cast<unsigned char>(s[i+1]) == 0x81 &&
            static_cast<unsigned char>(s[i+2]) >= 0xA1 &&
            static_cast<unsigned char>(s[i+2]) <= 0xA4) {
            i += 3;
            continue;
        }
        // U+00A0（&nbsp;）= C2 A0、U+2009（&thinsp;）= E2 80 89：按空白折叠。
        if (c == 0xC2 && i + 1 < s.size() && static_cast<unsigned char>(s[i+1]) == 0xA0) {
            if (!last_space) { out += ' '; last_space = true; }
            i += 2;
            continue;
        }
        if (c == 0xE2 && i + 2 < s.size() &&
            static_cast<unsigned char>(s[i+1]) == 0x80 &&
            static_cast<unsigned char>(s[i+2]) == 0x89) {
            if (!last_space) { out += ' '; last_space = true; }
            i += 3;
            continue;
        }
        if (std::isspace(c)) {
            if (!last_space) { out += ' '; last_space = true; }
        } else { out += s[i]; last_space = false; }
        ++i;
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

MNode parse_node(const std::string& s, size_t& i, const std::string& tag,
                 std::vector<std::pair<std::string, std::string>> attrs, bool self_closing);

MNode parse_children(const std::string& s, size_t& i, const std::string& close_tag) {
    MNode root;
    root.tag = "#seq";
    while (i < s.size()) {
        if (s[i] != '<') {
            size_t j = i;
            while (j < s.size() && s[j] != '<') ++j;
            // 文本节点同样需要解实体：&lt;/&gt;/&nbsp;/&#8722; 等在 MathML 正文常见，
            // 不解会把 "&lt;" 当字面量排版（原生路径序列化时文本已被转义回实体）。
            std::string t = clean_ws(decode_entities(s.substr(i, j - i)));
            if (!t.empty()) { MNode tx; tx.tag = "#text"; tx.text = t; root.ch.push_back(std::move(tx)); }
            i = j;
            continue;
        }
        std::string tag; bool closing = false, self = false;
        std::vector<std::pair<std::string, std::string>> attrs;
        // XML/HTML 注释：跳过到 -->（MathML 语料常见，注释内容不参与排版）。
        if (s.compare(i, 4, "<!--") == 0) {
            const size_t e = s.find("-->", i + 4);
            i = (e == std::string::npos) ? s.size() : e + 3;
            continue;
        }
        parse_open_tag(s, i, tag, closing, attrs, self);
        if (closing && tag == close_tag) break;
        if (closing) continue;
        root.ch.push_back(parse_node(s, i, tag, std::move(attrs), self));
    }
    return root;
}

// 定义在下方（Content MathML 呈现表）：顶层函数声明放这里，供 collect_text/layout 使用。
const char* content_op_glyph(const std::string& tag);
bool content_structural(const std::string& tag);

std::string collect_text(const MNode& n) {
    if (n.tag == "#text") return n.text;
    std::string out;
    // 语义运算符没有文本，只有元素名：映射表里有字形的补上，否则 alt 文本会是
    // 「x2」这种丢运算符的串，读者更看不出缺了什么。
    if (const char* glyph = content_op_glyph(n.tag)) out += glyph;
    for (const auto& c : n.ch) out += collect_text(c);
    return out;
}

MNode parse_node(const std::string& s, size_t& i, const std::string& tag,
                 std::vector<std::pair<std::string, std::string>> attrs, bool self_closing) {
    MNode node;
    node.tag = tag;
    node.attrs = std::move(attrs);
    node.self_closing = self_closing;
    if (!self_closing) node.ch = std::move(parse_children(s, i, tag).ch);
    node.text = clean_ws(collect_text(node));
    return node;
}

const std::string* find_attr(const MNode& n, const char* name) {
    for (const auto& kv : n.attrs) if (kv.first == name) return &kv.second;
    return nullptr;
}

std::string attr_val(const MNode& n, const char* name, const std::string& def = std::string()) {
    const std::string* v = find_attr(n, name);
    return v ? *v : def;
}

// ---------- 布局 ----------

constexpr int FS_MAIN = 18;
constexpr int PAD = 6;
constexpr int GAP = 3;

struct Box {
    int w = 0, h = 0, base = 0;
    bool content = false;   // 是否有可见/占位内容（区别于纯空盒）
    std::vector<MathOp> ops;
};

void translate(Box& b, int dx, int dy) {
    for (auto& op : b.ops) {
        switch (op.kind) {
            case OpKind::Text:
                op.x += dx; op.y += dy;
                break;
            case OpKind::HLine:
                op.x1 += dx; op.y1 += dy; op.x2 += dx; op.y2 += dy;
                break;
            case OpKind::Radical:
                op.x += dx; op.y += dy; op.x2 += dx; op.y2 += dy;
                break;
        }
    }
}

int scaled(int fs, double f) {
    return std::max(9, static_cast<int>(std::lround(static_cast<double>(fs) * f)));
}

// 数学横线厚度（DIP）：OpenType MATH 的 FractionRuleThickness = RadicalRuleThickness
// = 0.068em（STIX Two Math 2.13 MATH 表直读 68/1000）。分式条、根号顶线与竖干、
// menclose 四边、mstack/长除线共用这一个 token；**目录发丝线是另一套口径（恒 1 设备
// 像素），两套不许互相套用**（SIMP-61）。落到设备像素的取整在绘制端做。
int math_rule_px(int fs) {
    return std::max(1, static_cast<int>(std::lround(0.068 * static_cast<double>(fs))));
}


// 盒内墨迹包围盒（相对盒顶/盒左，y 向下为正）。没有墨迹度量的图元按盒边算。
// 用途：根号顶线到被开方数的间隙、顶线右端、上下限与算子的间隙、重音贴合 —— 一律墨迹口径。
// 为什么不能沿用盒边：STIX 的 x 墨迹顶只有 0.450em、A 是 0.674em、∫ 墨迹右缘比 advance
// 多 0.180em ⇒ 同一条规则在不同字形上会差 0.2~0.3em（SIMP-52 实测间隙 0–13 px 漂移）。
struct BoxInk {
    bool known = false;
    int l = 0, t = 0, r = 0, b = 0;
};

BoxInk ink_of(const Box& box) {
    BoxInk k;
    for (const auto& op : box.ops) {
        int l = 0, t = 0, r = 0, bb = 0;
        bool ok = false;
        switch (op.kind) {
            case OpKind::Text:
                if (!op.ink_known) break;
                l = op.x + op.ink_l;
                r = op.x + op.ink_r;
                t = op.y - op.ink_t;
                bb = op.y + op.ink_b;
                ok = true;
                break;
            case OpKind::HLine: {
                const int half = std::max(1, op.thick) / 2;
                l = std::min(op.x1, op.x2);
                r = std::max(op.x1, op.x2);
                t = std::min(op.y1, op.y2) - half;
                bb = std::max(op.y1, op.y2) + half;
                ok = true;
                break;
            }
            case OpKind::Radical:
                l = op.x; r = op.x2; t = op.y; bb = op.y2;
                ok = true;
                break;
        }
        if (!ok) continue;
        if (!k.known) { k.l = l; k.r = r; k.t = t; k.b = bb; k.known = true; }
        else {
            k.l = std::min(k.l, l); k.r = std::max(k.r, r);
            k.t = std::min(k.t, t); k.b = std::max(k.b, bb);
        }
    }
    if (!k.known) { k.l = 0; k.r = box.w; k.t = 0; k.b = box.h; }
    return k;
}

// 根号顶线到被开方数的**墨迹**间隙（STIX RadicalVerticalGap / DisplayStyleVerticalGap）。
// display 由调用方传入（t_displaystyle 在本函数之后才声明）。
int radical_gap_px(int fs, bool display) {
    const double em = display ? 0.170 : 0.085;
    return std::max(1, static_cast<int>(std::lround(em * static_cast<double>(fs))));
}

int utf8_cp_count(const std::string& s) {
    int n = 0;
    for (unsigned char c : s) if ((c & 0xC0) != 0x80) ++n;
    return n;
}

// 继承的 mathvariant（mstyle mathvariant="bold" 等）：MathML 中该属性沿子树继承。
thread_local std::string t_inherited_variant;
// 行间/行内公式：<math display="block"> 时 limits 上下排、大型运算符放大。
thread_local bool t_displaystyle = false;
// 继承的 mathcolor（0 = 未设置，用元素自身颜色）。
thread_local std::uint32_t t_color = 0;

// mathvariant → 粗/斜（近似映射；非实体字形以仿真粗/斜代替）。
void text_style(const MNode& n, bool default_italic, bool& bold, bool& italic) {
    bold = false;
    italic = default_italic;
    std::string mv = attr_val(n, "mathvariant");
    if (mv.empty()) mv = t_inherited_variant;
    if (mv.empty()) return;
    const std::string v = lower_tag(mv);
    if (v == "normal") { italic = false; }
    else if (v == "bold") { bold = true; italic = false; }
    else if (v == "italic") { italic = true; }
    else if (v == "bold-italic" || v == "bolditalic") { bold = true; italic = true; }
    else if (v == "script" || v == "sans-serif-italic") { italic = true; }
    else if (v == "bold-script" || v == "sans-serif-bold-italic") { bold = true; italic = true; }
    else if (v == "double-struck" || v == "bold-fraktur" || v == "bold-sans-serif" ||
             v == "fraktur") { bold = v != "fraktur"; italic = false; }
    else { italic = false; }   // sans-serif / monospace 等直立近似
}

// MathML 长度：px 数字 / em / ex / % / pt；percent_base 为百分比基准。
int parse_len_px(const std::string& raw, int fs, int percent_base, int def) {
    std::string v = raw;
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.front()))) v.erase(v.begin());
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.pop_back();
    if (v.empty()) return def;
    char* endp = nullptr;
    const double num = std::strtod(v.c_str(), &endp);
    if (!endp || endp == v.c_str()) return def;
    std::string unit = lower_tag(std::string(endp));
    if (unit == "%") return static_cast<int>(std::lround(num * percent_base / 100.0));
    if (unit == "em") return static_cast<int>(std::lround(num * fs));
    if (unit == "ex") return static_cast<int>(std::lround(num * fs * 0.5));
    if (unit == "pt") return static_cast<int>(std::lround(num * 96.0 / 72.0));
    return static_cast<int>(std::lround(num));   // 无单位 / px
}

Box layout(const MNode& n, int fs);
Box layout_seq(const std::vector<MNode>& ch, int fs);

// 默认可伸展的围栏字符（MathML 中 <mo> 的 stretchy 默认 true）。
bool is_stretch_delim_char(const std::string& t) {
    static const char* kDelims[] = {
        "(", ")", "[", "]", "{", "}", "|",
        "\xE2\x80\x96",                       // ‖ U+2016
        "\xE2\x9F\xA8", "\xE2\x9F\xA9",       // ⟨ ⟩ U+27E8/9
        "\xE2\x8C\x88", "\xE2\x8C\x89",       // ⌈ ⌉ U+2308/9
        "\xE2\x8C\x8A", "\xE2\x8C\x8B",       // ⌊ ⌋ U+230A/B
    };
    for (const char* d : kDelims) if (t == d) return true;
    return false;
}

// 原生测量上下文（layout_mathml 期间有效；thread_local 支持并发排版）。
thread_local const TextMetrics* t_metrics = nullptr;

char32_t first_cp(const std::string& s);

// 大型运算符（∑ ∏ ∫ …）：行间公式下按 1.35 倍放大（TeX \displaystyle 口径）。
bool is_large_op_cp(char32_t c) {
    switch (c) {
        case 0x2211: case 0x220F: case 0x2210: case 0x222B: case 0x222C:
        case 0x222D: case 0x222E: case 0x22C0: case 0x22C1: case 0x22C2:
        case 0x22C3: case 0x2A00: case 0x2A01: case 0x2A02: case 0x2A04:
        case 0x2A06:
            return true;
        default:
            return false;
    }
}

Box layout_text(const MNode& n, int fs, bool default_italic) {
    Box b;
    bool bold = false, italic = false;
    text_style(n, default_italic, bold, italic);
    // 行间公式：大型运算符放大；行内保持原字号（避免行高被撑开）。
    if (t_displaystyle && n.tag == "mo" && is_large_op_cp(first_cp(n.text))) {
        const std::string lo = lower_tag(attr_val(n, "largeop", "true"));
        if (lo != "false") fs = scaled(fs, 1.35);
    }
    int h = fs + std::max(4, fs / 3);
    int base = fs + std::max(2, fs / 6);
    if (t_metrics && t_metrics->ascent && t_metrics->descent) {
        const int asc = std::max(1, t_metrics->ascent(fs, bold, italic));
        const int desc = std::max(1, t_metrics->descent(fs, bold, italic));
        h = asc + desc;
        base = asc;
    }
    if (n.text.empty()) { b.w = std::max(1, fs / 6); b.h = h; b.base = base; return b; }
    if (t_metrics && t_metrics->width) {
        b.w = std::max(1, t_metrics->width(n.text, fs, bold, italic));
    } else {
        b.w = std::max(1, glyph_width(n.text) * fs / FS_MAIN);
    }
    b.h = h;
    b.base = base;
    b.content = true;
    MathOp op;
    op.kind = OpKind::Text;
    op.x = 0; op.y = b.base;
    op.size = fs;
    op.bold = bold;
    op.italic = italic;
    op.color = t_color;
    op.text = n.text;
    // 墨迹盒：有真实度量就取（这是「盒 ≠ 墨迹」的唯一出口，间隔/顶线右端/重音贴合都用它）
    if (t_metrics && t_metrics->ink_bbox) {
        int il = 0, it = 0, ir = 0, ib = 0;
        if (t_metrics->ink_bbox(n.text, fs, bold, italic, &il, &it, &ir, &ib)) {
            op.ink_l = il; op.ink_r = ir;
            op.ink_t = -it;      // ink_t：基线上方为正
            op.ink_b = ib;       // ink_b：基线下方为正
            op.ink_known = true;
        }
    }
    b.ops.push_back(std::move(op));
    return b;
}

// ---------- MathML 运算符间距类（TeXbook 间距表 / MathML operator dictionary 近似） ----------

enum class MClass { Ord, Op, Bin, Rel, Open, Close, Punct, Inner, Space, Empty };

char32_t first_cp(const std::string& s) {
    if (s.empty()) return 0;
    const unsigned char c = static_cast<unsigned char>(s[0]);
    if (c < 0x80) return c;
    if ((c >> 5) == 0x6 && s.size() >= 2)
        return ((c & 0x1F) << 6) | (static_cast<unsigned char>(s[1]) & 0x3F);
    if ((c >> 4) == 0xE && s.size() >= 3)
        return ((c & 0x0F) << 12) | ((static_cast<unsigned char>(s[1]) & 0x3F) << 6) |
               (static_cast<unsigned char>(s[2]) & 0x3F);
    if ((c >> 3) == 0x1E && s.size() >= 4)
        return ((c & 0x07) << 18) | ((static_cast<unsigned char>(s[1]) & 0x3F) << 12) |
               ((static_cast<unsigned char>(s[2]) & 0x3F) << 6) |
               (static_cast<unsigned char>(s[3]) & 0x3F);
    return c;
}

bool is_op_name(const std::string& low) {
    static const char* kNames[] = {
        "sin", "cos", "tan", "cot", "sec", "csc", "arcsin", "arccos", "arctan",
        "sinh", "cosh", "tanh", "coth", "log", "ln", "lg", "exp", "lim",
        "limsup", "liminf", "max", "min", "sup", "inf", "det", "dim", "gcd",
        "deg", "arg", "ker", "hom", "mod", "bmod", "sgn"
    };
    for (const char* n : kNames) if (low == n) return true;
    return false;
}

bool is_open_cp(char32_t c) {
    return c == '(' || c == '[' || c == '{' || c == 0x27E8 || c == 0x2308 ||
           c == 0x230A || c == 0x27E6 || c == 0x27EA;
}

bool is_close_cp(char32_t c) {
    return c == ')' || c == ']' || c == '}' || c == 0x27E9 || c == 0x2309 ||
           c == 0x230B || c == 0x27E7 || c == 0x27EB;
}

bool is_rel_cp(char32_t c) {
    switch (c) {
        case '=': case '<': case '>':
        case 0x2264: case 0x2265: case 0x2260: case 0x2248: case 0x2261:
        case 0x223C: case 0x2245: case 0x221D: case 0x2208: case 0x2209:
        case 0x220B: case 0x2282: case 0x2283: case 0x2286: case 0x2287:
        case 0x2284: case 0x2285: case 0x228A: case 0x228B: case 0x2192:
        case 0x2190: case 0x2194: case 0x21D2: case 0x21D0: case 0x21D4:
        case 0x21A6: case 0x2223: case 0x2225: case 0x22A5: case 0x226A:
        case 0x226B: case 0x2243: case 0x224D: case 0x2254: case 0x225C:
        case 0x225D: case 0x22A2: case 0x22A8: case 0x227A: case 0x227B:
            return true;
        default:
            return false;
    }
}

bool is_bin_cp(char32_t c) {
    switch (c) {
        case '+': case '-': case '*': case '/':
        case 0xB1: case 0x2213: case 0xD7: case 0xF7: case 0xB7: case 0x2212:
        case 0x22C5: case 0x2217: case 0x2218: case 0x222A: case 0x2229:
        case 0x2227: case 0x2228: case 0x2295: case 0x2296: case 0x2297:
        case 0x2298: case 0x2299: case 0x2216: case 0x228E: case 0x2219:
        case 0x2215: case 0x2240:
            return true;
        default:
            return false;
    }
}

bool is_punct_cp(char32_t c) {
    return c == ',' || c == ';' || c == ':' || c == 0x2026;
}

MClass classify_node(const MNode& n) {
    const std::string& t = n.tag;
    if (t == "mspace") return MClass::Space;
    if (t == "none" || t == "annotation" || t == "annotation-xml" ||
        t == "maligngroup" || t == "malignmark" || t == "mprescripts")
        return MClass::Empty;
    if (t == "mi") {
        return is_op_name(lower_tag(n.text)) ? MClass::Op : MClass::Ord;
    }
    if (t == "mo" || t == "ms") {
        const std::string low = lower_tag(n.text);
        if (low.empty()) return MClass::Ord;
        if (is_op_name(low)) return MClass::Op;
        if (low == "!=" || low == "<=" || low == ">=") return MClass::Rel;
        if (low == "->" || low == "=>") return MClass::Rel;
        if (low == ":=") return MClass::Rel;
        const char32_t c = first_cp(n.text);
        if (is_open_cp(c)) return MClass::Open;
        if (is_close_cp(c)) return MClass::Close;
        if (is_rel_cp(c)) return MClass::Rel;
        if (is_bin_cp(c)) return MClass::Bin;
        if (is_punct_cp(c)) return MClass::Punct;
        return MClass::Ord;
    }
    if (t == "munderover" || t == "munder" || t == "mover") {
        // 大型运算符（∑/∏/∫）带上下限：按 Op 与相邻项留细间距。
        if (!n.ch.empty() && n.ch[0].tag == "mo") {
            const char32_t c = first_cp(n.ch[0].text);
            if (c == 0x2211 || c == 0x220F || c == 0x222B || c == 0x222C ||
                c == 0x222D || c == 0x222E || c == 0x22C0 || c == 0x22C1 ||
                c == 0x22C2 || c == 0x22C3 || c == 0x2A00 || c == 0x2A01 ||
                c == 0x2A02 || c == 0x2A04 || c == 0x220F)
                return MClass::Op;
        }
        return MClass::Ord;
    }
    if (t == "mrow" || t == "math" || t == "merror" || t == "#seq" ||
        t == "mstyle" || t == "mpadded" || t == "mphantom" || t == "semantics" ||
        t == "maction" || t == "menclose")
        return MClass::Ord;
    if (t == "mfenced") return MClass::Inner;
    if (t == "mtable" || t == "mstack" || t == "mlongdiv") return MClass::Inner;
    return MClass::Ord;
}

// TeXbook 间距表（单位 mu，1mu = 1/18 em）：Ord/Op/Bin/Rel/Open/Close/Punct/Inner。
int pair_gap_px(MClass l, MClass r, int fs) {
    if (l == MClass::Space || r == MClass::Space ||
        l == MClass::Empty || r == MClass::Empty)
        return 0;
    static const int kTable[8][8] = {
        //  Ord Op Bin Rel Open Close Punct Inner
        {    0, 3,  4,  5,   0,    0,    3,    3 },  // Ord
        {    3, 3,  4,  5,   0,    0,    3,    3 },  // Op
        {    4, 4,  0,  4,   4,    0,    0,    4 },  // Bin
        {    5, 5,  0,  0,   5,    0,    3,    5 },  // Rel
        {    0, 0,  0,  0,   0,    0,    0,    0 },  // Open
        {    0, 3,  0,  5,   0,    0,    0,    0 },  // Close
        {    3, 3,  0,  3,   3,    3,    0,    3 },  // Punct
        {    3, 3,  4,  5,   3,    0,    3,    3 },  // Inner
    };
    const int mu = kTable[static_cast<int>(l)][static_cast<int>(r)];
    if (mu <= 0) return 0;
    return std::max(1, (fs * mu + 9) / 18);
}

// ---------- 运算符字典（MathML Core 附录 B.2，脚本生成） ----------
// 分工：**表内字符用它自己的 lspace/rspace**（与浏览器一致），表外字符仍走上面的
// TeXbook 近似表。数据文件 MathOpDict.inc 由 .build/mathml/gen_opdict.py 生成，文件头
// 带标准来源、生成脚本与时间、条目数，以及「STIX 缺字形」清单（缺字形的条目保留并打
// kOpNoGlyph 位，不静默丢弃）。
struct OpDictEntry {
    std::uint32_t cp;
    std::uint8_t form;      // 0=prefix 1=infix 2=postfix
    std::int16_t lspace;    // 千分之一 em
    std::int16_t rspace;
    std::uint8_t flags;     // 1=stretchy 2=fence 4=symmetric 8=separator 16=largeop
                            // 32=movablelimits 64=no-glyph（STIX 无字形）
};
struct OpDictSeqEntry {
    const char* text;
    std::uint8_t form;
    std::int16_t lspace;
    std::int16_t rspace;
    std::uint8_t flags;
};

#include "MathOpDict.inc"

// 只有单字符 mo 做码位查表；多字符运算符（!= == := …）按整串精确匹配。
bool utf8_single_cp(const std::string& s, std::uint32_t& cp) {
    const auto* p = reinterpret_cast<const unsigned char*>(s.data());
    const size_t n = s.size();
    if (n == 1) { cp = p[0]; return true; }
    if (n == 2 && (p[0] & 0xE0) == 0xC0) {
        cp = ((p[0] & 0x1Fu) << 6) | (p[1] & 0x3Fu);
        return true;
    }
    if (n == 3 && (p[0] & 0xF0) == 0xE0) {
        cp = ((p[0] & 0x0Fu) << 12) | ((p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu);
        return true;
    }
    if (n == 4 && (p[0] & 0xF8) == 0xF0) {
        cp = ((p[0] & 0x07u) << 18) | ((p[1] & 0x3Fu) << 12) |
             ((p[2] & 0x3Fu) << 6) | (p[3] & 0x3Fu);
        return true;
    }
    return false;
}

// MathML Core §3.2.4.2 的 form 判定：form 属性优先；否则作为分组元素的首/末 in-flow
// 子节点时取 prefix/postfix（space-like 子节点不参与计数），其余情况 infix。
int mo_form_of(const std::vector<MNode>& ch, size_t idx) {
    if (const std::string* f = find_attr(ch[idx], "form")) {
        const std::string v = lower_tag(*f);
        if (v == "prefix") return 0;
        if (v == "postfix") return 2;
        if (v == "infix") return 1;
    }
    size_t first = ch.size(), last = ch.size();
    for (size_t i = 0; i < ch.size(); ++i) {
        if (ch[i].tag == "mspace" || ch[i].tag == "none") continue;
        if (first == ch.size()) first = i;
        last = i;
    }
    if (first != last) {
        if (idx == first) return 0;
        if (idx == last) return 2;
    }
    return 1;
}

const OpDictEntry* op_dict_lookup(std::uint32_t cp, int form) {
    size_t lo = 0, hi = kOpDictCount;
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (kOpDict[mid].cp < cp || (kOpDict[mid].cp == cp && kOpDict[mid].form < form))
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo < kOpDictCount && kOpDict[lo].cp == cp && kOpDict[lo].form == form)
        return &kOpDict[lo];
    // 该 form 没有条目时回退到 infix（MathML3 §3.2.5.7 的字典回退，浏览器同样这么做）。
    return form == 1 ? nullptr : op_dict_lookup(cp, 1);
}

// 取子节点自己的字典间距（‰em）；false = 表外，交回 TeXbook 近似表。
bool mo_spacing_mil(const std::vector<MNode>& ch, size_t idx, int& lspace, int& rspace) {
    if (idx >= ch.size() || ch[idx].tag != "mo") return false;
    const std::string& text = ch[idx].text;
    const int form = mo_form_of(ch, idx);
    std::uint32_t cp = 0;
    if (utf8_single_cp(text, cp)) {
        const OpDictEntry* e = op_dict_lookup(cp, form);
        if (!e) return false;
        lspace = e->lspace;
        rspace = e->rspace;
        return true;
    }
    for (unsigned i = 0; i < kOpDictSeqCount; ++i) {
        if (text == kOpDictSeq[i].text && static_cast<int>(kOpDictSeq[i].form) == form) {
            lspace = kOpDictSeq[i].lspace;
            rspace = kOpDictSeq[i].rspace;
            return true;
        }
    }
    return false;
}

int mil_to_px(int mil, int fs) {
    return static_cast<int>(std::lround(static_cast<double>(mil) * fs / 1000.0));
}

// 相邻两盒的间距：任一侧是表内 mo 时用字典的 rspace(左盒) + lspace(右盒)；
// 两侧都不在表内时保持 TeXbook 近似（表外字符的既有行为不变）。
int seq_gap_px(const std::vector<MNode>& ch, size_t k, MClass l, MClass r, int fs) {
    int l_ls = 0, l_rs = 0, r_ls = 0, r_rs = 0;
    const bool haveL = mo_spacing_mil(ch, k, l_ls, l_rs);
    const bool haveR = mo_spacing_mil(ch, k + 1, r_ls, r_rs);
    if (!haveL && !haveR) return pair_gap_px(l, r, fs);
    int gap = 0;
    if (haveL) gap += mil_to_px(l_rs, fs);
    if (haveR) gap += mil_to_px(r_ls, fs);
    return std::max(0, gap);
}

Box layout_seq(const std::vector<MNode>& ch, int fs) {
    Box b;
    if (ch.empty()) { b.w = 1; b.h = FS_MAIN + 6; b.base = FS_MAIN + 2; return b; }
    // 两遍：先排版求最大基线，再统一对齐——避免首个子盒基线落到 0 导致内容上移裁切。
    std::vector<Box> boxes;
    boxes.reserve(ch.size());
    int maxBase = 0;
    for (const auto& c : ch) {
        boxes.push_back(layout(c, fs));
        maxBase = std::max(maxBase, boxes.back().base);
    }
    // 运算符间距类：二元运算符处在行首/开括号/关系符/先前二元符之后时按一元符号
    // 处理（退化为 Ord），行尾或后接关系符/闭括号/标点时同理（TeX 规则）。
    std::vector<MClass> cls(ch.size());
    for (size_t i = 0; i < ch.size(); ++i) cls[i] = classify_node(ch[i]);
    for (size_t i = 0; i < ch.size(); ++i) {
        if (cls[i] != MClass::Bin) continue;
        MClass prev = MClass::Empty, next = MClass::Empty;
        for (size_t j = i; j > 0; --j) {
            const MClass c = cls[j - 1];
            if (c != MClass::Space && c != MClass::Empty) { prev = c; break; }
        }
        for (size_t j = i + 1; j < ch.size(); ++j) {
            const MClass c = cls[j];
            if (c != MClass::Space && c != MClass::Empty) { next = c; break; }
        }
        if (prev == MClass::Empty || prev == MClass::Open || prev == MClass::Bin ||
            prev == MClass::Rel || prev == MClass::Op || prev == MClass::Punct ||
            next == MClass::Empty || next == MClass::Rel || next == MClass::Close ||
            next == MClass::Punct)
            cls[i] = MClass::Ord;
    }
    b.base = maxBase;
    // 可伸展围栏（MathML 缺省 stretchy=true）——SIMP-59 §7：
    //   ① 内容墨迹高 ≤ 1.325em（DelimitedSubFormulaMinHeight）不伸；
    //   ② 目标高 = 内容墨迹高 + 0.10em，封顶 3.0em；
    //   ③ 目标高 > 1.5em 改画矢量围栏（笔画 = math_rule_px(fs)、横向宽锁 0.333em），
    //      不再把字形等比放大成粗黑条（∫_0^1 f(x)dx 的括号曾到 2.5× 粗）。
    int rowH = 0;
    for (const auto& cb : boxes) rowH = std::max(rowH, (maxBase - cb.base) + cb.h);
    for (size_t k = 0; k < boxes.size(); ++k) {
        const MNode& node = ch[k];
        if (node.tag != "mo" || utf8_cp_count(node.text) != 1) continue;
        const std::string* st = find_attr(node, "stretchy");
        if (st && lower_tag(*st) == "false") continue;
        if (!is_stretch_delim_char(node.text)) continue;
        // 其余盒的墨迹在行坐标（基线上为正）里的上下沿。
        int contentTop = -1, contentBottom = 0;
        bool haveInk = false;
        int contentBoxH = 0;
        for (size_t j = 0; j < boxes.size(); ++j) {
            if (j == k) continue;
            const int dy = maxBase - boxes[j].base;
            contentBoxH = std::max(contentBoxH, dy + boxes[j].h);
            const BoxInk bi = ink_of(boxes[j]);
            if (!bi.known) continue;
            const int t = dy + bi.t, bb = dy + bi.b;
            if (!haveInk) { contentTop = t; contentBottom = bb; haveInk = true; }
            else { contentTop = std::min(contentTop, t); contentBottom = std::max(contentBottom, bb); }
        }
        if (!haveInk) { contentTop = 0; contentBottom = contentBoxH; }
        const int contentH = contentBottom - contentTop;
        if (contentH <= static_cast<int>(std::lround(fs * 1.325))) continue;
        const int target = std::min(static_cast<int>(std::lround(contentH + 0.10 * fs)),
                                    static_cast<int>(std::lround(fs * 3.0)));
        Box d;
        d.base = maxBase - contentTop;
        d.h = target;
        d.content = true;
        // 竖线（|、‖）：一直走矢量（细线）。
        auto add_seg = [&](double x1, double y1, double x2, double y2, int thick) {
            MathOp ln;
            ln.kind = OpKind::HLine;
            ln.x1 = static_cast<int>(std::lround(x1));
            ln.y1 = static_cast<int>(std::lround(y1));
            ln.x2 = static_cast<int>(std::lround(x2));
            ln.y2 = static_cast<int>(std::lround(y2));
            ln.thick = thick;
            d.ops.push_back(std::move(ln));
        };
        if (node.text == "|" || node.text == "â") {
            const bool dbl = node.text.size() > 1;
            d.w = dbl ? 6 : 4;
            const int th = math_rule_px(fs);
            add_seg(1, 0, 1, target - 1, th);
            if (dbl) add_seg(4, 0, 4, target - 1, th);
            boxes[k] = std::move(d);
            continue;
        }
        const std::string& chs = node.text;
        const bool vec = chs == "(" || chs == ")" || chs == "[" || chs == "]" ||
                         chs == "{" || chs == "}" ||
                         chs == "â¨" || chs == "â©";   // ⟨ ⟩
        if (vec && target > static_cast<int>(std::lround(fs * 1.5))) {
            // 矢量围栏：横向宽 0.333em 锁死，笔画 = R(fs)。曲线用折线近似（32 段）。
            const int W = std::max(5, static_cast<int>(std::lround(fs * 0.333)));
            const int th = math_rule_px(fs);
            d.w = W;
            const double H = static_cast<double>(target);
            if (chs == "[" || chs == "]") {
                const double xa = (chs == "[") ? 1.0 : static_cast<double>(W - 1);
                const double xb = (chs == "[") ? static_cast<double>(W - 1) : 1.0;
                add_seg(xa, 1, xa, H - 1, th);
                add_seg(xa, 1, xb, 1, th);
                add_seg(xa, H - 1, xb, H - 1, th);
            } else if (chs == "(" || chs == ")") {
                const int N = 32;
                double px = 0, py = 0;
                for (int i = 0; i <= N; ++i) {
                    const double t = static_cast<double>(i) / N;
                    const double u = 2.0 * t - 1.0;
                    double x = (W / 2.0) * (1.0 - u * u);
                    if (chs == ")") x = W - x;
                    const double y = t * (H - 1.0) + 0.5;
                    if (i > 0) add_seg(px, py, x, y, th);
                    px = x; py = y;
                }
            } else {   // { } 与 ⟨ ⟩：半波余弦近似（中点最外，上下端收回）
                const int N = 32;
                double px = 0, py = 0;
                for (int i = 0; i <= N; ++i) {
                    const double t = static_cast<double>(i) / N;
                    double x = (W / 2.0) * (1.0 + std::cos(t * 3.14159265358979323846));
                    if (chs == "}" || chs == "â©") x = W - x;
                    const double y = t * (H - 1.0) + 0.5;
                    if (i > 0) add_seg(px, py, x, y, th);
                    px = x; py = y;
                }
            }
            boxes[k] = std::move(d);
            continue;
        }
        const int S = std::max(fs, target);
        d.w = std::max(5, S / 5 + 2);
        MathOp op;
        op.kind = OpKind::Text;
        op.x = 0;
        op.y = static_cast<int>(std::lround(static_cast<double>(S) * 0.78));
        op.size = S;
        op.text = node.text;
        d.ops.push_back(std::move(op));
        boxes[k] = std::move(d);
    }
    int x = 0;
    for (size_t k = 0; k < boxes.size(); ++k) {
        Box& cb = boxes[k];
        const int dy = maxBase - cb.base;
        translate(cb, x, dy);
        b.h = std::max(b.h, dy + cb.h);
        b.content = b.content || cb.content;
        for (auto& op : cb.ops) b.ops.push_back(std::move(op));
        x += cb.w;
        if (k + 1 < boxes.size())
            x += seq_gap_px(ch, k, cls[k], cls[k + 1], fs);
    }
    b.w = std::max(0, x);
    return b;
}

// 分隔符/括号：按内容高度放大字号（视觉伸展）；高度正常时基线对齐内容基线。
Box make_delim(const std::string& s, int inner_h, int baseline, int fs) {
    Box b;
    if (s.empty()) return b;
    const int dsize = std::max(fs, inner_h);
    b.w = std::max(4, dsize / 3);
    b.base = baseline;
    b.h = std::max(inner_h, dsize);
    b.content = true;
    MathOp op;
    op.kind = OpKind::Text;
    op.x = 0;
    // 高内容（分式/矩阵）时按行内容垂直居中字形墨迹（≈[0.03S, 1.03S]）。
    op.y = inner_h > fs * 3 / 2 ? static_cast<int>(std::lround(static_cast<double>(dsize) * 0.78))
                                : baseline;
    op.size = dsize;
    op.text = s;
    b.ops.push_back(std::move(op));
    return b;
}


// linethickness：MathML Core §3.5.1 只认 length-percentage，缺省/非法一律回落
// FractionRuleThickness；百分比相对该默认值。thin/medium/thick 是**本引擎扩展**
// （Core 没有这三个关键字），映射 1/3/5 DIP。
int bar_thickness(const MNode& n, int fs) {
    const std::string v = lower_tag(attr_val(n, "linethickness", ""));
    if (v.empty()) return math_rule_px(fs);
    if (v == "thin") return 1;
    if (v == "medium") return 3;
    if (v == "thick") return 5;
    if (v == "0" || v == "0px" || v == "0em") return 0;
    const int base = math_rule_px(fs);
    return std::clamp(parse_len_px(v, fs, base, base), 0, 8);
}

Box layout_frac(const MNode& n, int fs) {
    if (lower_tag(attr_val(n, "bevelled", "false")) == "true") {
        // 斜式分式（二项式系数）：a/b 顺排，分子抬、分母降。
        Box b;
        Box num = n.ch.size() > 0 ? layout(n.ch[0], scaled(fs, 0.9)) : Box{};
        Box den = n.ch.size() > 1 ? layout(n.ch[1], scaled(fs, 0.9)) : Box{};
        MNode slashNode;
        slashNode.tag = "mo";
        slashNode.text = "/";
        Box slash = layout_text(slashNode, fs, false);
        b.w = num.w + slash.w + den.w + PAD;
        b.h = std::max(num.h, std::max(den.h, slash.h)) + std::max(2, fs / 6);
        b.base = std::max(num.base, std::max(den.base, slash.base));
        translate(num, PAD / 2, std::max(1, fs / 8));
        translate(slash, PAD / 2 + num.w, b.base - slash.base);
        translate(den, PAD / 2 + num.w + slash.w, b.h - den.h);
        b.content = num.content || den.content;
        for (auto& op : num.ops) b.ops.push_back(std::move(op));
        for (auto& op : slash.ops) b.ops.push_back(std::move(op));
        for (auto& op : den.ops) b.ops.push_back(std::move(op));
        return b;
    }
    Box b;
    Box num = n.ch.size() > 0 ? layout(n.ch[0], fs) : Box{};
    Box den = n.ch.size() > 1 ? layout(n.ch[1], fs) : Box{};
    const int thick = bar_thickness(n, fs);
    const int axis = std::max(2, fs / 4);
    const int clear = std::max(2, fs / 6);
    b.w = std::max(num.w, den.w) + PAD;
    const int bar_y = num.h + clear;
    const int den_y = bar_y + (std::max(1, thick) + 1) / 2 + clear;
    b.h = den_y + den.h;
    // 分式基线压在数学轴（分数线在轴上方，数学轴约 0.25em 高于基线），
    // 而不是把分数线压在基线上；分子/分母分别在轴上下留出净距。
    b.base = std::min(b.h, bar_y + axis);
    translate(num, (b.w - num.w) / 2, 0);
    translate(den, (b.w - den.w) / 2, den_y);
    b.content = num.content || den.content;
    for (auto& op : num.ops) b.ops.push_back(std::move(op));
    for (auto& op : den.ops) b.ops.push_back(std::move(op));
    if (thick > 0) {
        MathOp bar;
        bar.kind = OpKind::HLine;
        bar.x1 = PAD / 2; bar.y1 = bar_y;
        bar.x2 = b.w - PAD / 2; bar.y2 = bar_y;
        bar.thick = thick;
        b.ops.push_back(std::move(bar));
    }
    return b;
}

Box layout_script(const MNode& n, bool sup, int fs) {
    Box b;
    Box base = n.ch.size() > 0 ? layout(n.ch[0], fs) : Box{};
    Box script = n.ch.size() > 1 ? layout(n.ch[1], scaled(fs, 0.7)) : Box{};
    // superscriptshift/subscriptshift：作者显式给的上下移量叠加在默认口径上。
    const int rise = std::max(4, fs * 2 / 5) +
                     parse_len_px(attr_val(n, "superscriptshift"), fs, fs, 0);
    const int drop = std::max(3, fs / 3) +
                     parse_len_px(attr_val(n, "subscriptshift"), fs, fs, 0);
    b.w = base.w + script.w;
    b.base = base.base;
    if (sup) {
        const int scriptBottom = base.base - rise + (script.h - script.base);
        b.h = std::max(base.h, scriptBottom);
        translate(script, base.w, base.base - rise - script.base);
    } else {
        const int scriptBottom = base.base + drop + (script.h - script.base);
        b.h = std::max(base.h, scriptBottom);
        translate(script, base.w, base.base + drop - script.base);
    }
    b.content = base.content || script.content;
    for (auto& op : base.ops) b.ops.push_back(std::move(op));
    for (auto& op : script.ops) b.ops.push_back(std::move(op));
    return b;
}

Box layout_msubsup(const MNode& n, int fs) {
    Box b;
    Box base = n.ch.size() > 0 ? layout(n.ch[0], fs) : Box{};
    Box sub = n.ch.size() > 1 ? layout(n.ch[1], scaled(fs, 0.7)) : Box{};
    Box sup = n.ch.size() > 2 ? layout(n.ch[2], scaled(fs, 0.7)) : Box{};
    const int rise = std::max(4, fs * 2 / 5) +
                     parse_len_px(attr_val(n, "superscriptshift"), fs, fs, 0);
    const int drop = std::max(3, fs / 3) +
                     parse_len_px(attr_val(n, "subscriptshift"), fs, fs, 0);
    // 脚本起点 = advance + max(0, 墨迹右缘 − advance) + SpaceAfterScript(0.04em)
    // （∫ 的墨迹比 advance 多 0.180em，按 advance 排会贴着笔画；SIMP-52 实测 0–1 px）
    const BoxInk baseInk = ink_of(base);
    const int scriptX = base.w + std::max(0, baseInk.r - base.w)
        + std::max(1, static_cast<int>(std::lround(0.04 * static_cast<double>(fs))));
    b.w = scriptX + std::max(sub.w, sup.w);
    const int subBottom = base.base + drop + (sub.h - sub.base);
    const int supBottom = base.base - rise + (sup.h - sup.base);
    b.h = std::max({base.h, subBottom, supBottom});
    b.base = base.base;
    translate(sup, scriptX, base.base - rise - sup.base);
    translate(sub, scriptX, base.base + drop - sub.base);
    b.content = base.content || sub.content || sup.content;
    for (auto& op : base.ops) b.ops.push_back(std::move(op));
    for (auto& op : sup.ops) b.ops.push_back(std::move(op));
    for (auto& op : sub.ops) b.ops.push_back(std::move(op));
    return b;
}

Box layout_sqrt(const MNode& n, int fs) {
    Box b;
    // MathML 规范：msqrt 的多个子元素按隐式 mrow 处理（测试页大量使用
    // <msqrt>1+<msqrt>1+x</msqrt></msqrt>），只取首子会丢掉其余内容。
    Box rad = n.ch.empty() ? Box{} : layout_seq(n.ch, fs);
    // √ 的 advance = 0.928em（STIX）；旧值 max(18, fs+6) 在 fs24 下多留 8 px 空白。
    const int rw = std::max(10, static_cast<int>(std::lround(0.928 * static_cast<double>(fs))));
    const int t = math_rule_px(fs);
    const int gapInk = radical_gap_px(fs, t_displaystyle);
    const int headInset = std::max(1, static_cast<int>(std::lround(0.06 * static_cast<double>(fs))));
    const int dx = std::max(1, rw - headInset);
    // 内容下移量：让**被开方体墨迹顶**落在「顶线底边 + gapInk」，而不是按 ascent 顶。
    // 这个量必须**允许为负**：被开方体盒自带头部留空（STIX 的 x 墨迹顶只到 0.450em、
    // A 到 0.674em），留空比 gap 大时就得把内容往上提，否则间隙等于留空本身
    // （实测 max(1,·) 把 dy 夹住 ⇒ 同一条规则在 √A/√(x²+y²)/嵌套上给出 9/4/2 px）。
    const BoxInk radInk = ink_of(rad);
    const int dy = t + gapInk - radInk.t;
    b.w = rad.w + dx;
    b.h = std::max(rad.h + dy, t + 1 + (radInk.b - radInk.t));
    b.base = rad.base + dy;
    b.content = rad.content;
    MathOp radical;
    radical.kind = OpKind::Radical;
    radical.x = 0; radical.y = 0;
    // 顶线右端停在被开方体墨迹右缘 +1（旧值画到盒右缘，实测悬垂 4–5 px）
    radical.x2 = dx + radInk.r + 1;
    radical.y2 = b.h;
    radical.size = rw;   // 根号字形预留宽（顶线自此右缘起画）
    radical.thick = t;   // 顶线与竖干同厚（RadicalRuleThickness）
    b.ops.push_back(std::move(radical));
    translate(rad, dx, dy);
    for (auto& op : rad.ops) b.ops.push_back(std::move(op));
    return b;
}

// mroot：根指数排在被开方体右上、根号顶线之上。
Box layout_root(const MNode& n, int fs) {
    Box b;
    Box rad = n.ch.size() > 0 ? layout(n.ch[0], fs) : Box{};
    Box idx = n.ch.size() > 1 ? layout(n.ch[1], scaled(fs, 0.7)) : Box{};
    const int rw = std::max(10, static_cast<int>(std::lround(0.928 * static_cast<double>(fs))));
    const int t = math_rule_px(fs);
    const int gapInk = radical_gap_px(fs, t_displaystyle);
    const int headInset = std::max(1, static_cast<int>(std::lround(0.06 * static_cast<double>(fs))));
    const int dx = std::max(1, rw - headInset);
    const BoxInk radInk = ink_of(rad);
    const BoxInk idxInk = ink_of(idx);
    const int dy = t + gapInk - radInk.t;   // 同上：可负，抵消被开方体盒自带的头部留空
    // 根指数放到钩子**左上**（MathML3 §3.5.4 / 所有浏览器口径；旧实现放在右上、被顶线横穿）。
    // 指数底边 = 根号墨迹底 − 0.55 × 根号墨迹高（STIX RadicalDegreeBottomRaisePercent）；
    // 整根式向右让位 max(0, degW + 0.065em − 0.335em)（KernBeforeDegree/KernAfterDegree）。
    const int radInkH = std::max(1, radInk.b - radInk.t);
    const int idxBottomFromRadTop = radInk.t + static_cast<int>(
        std::lround(static_cast<double>(radInkH) * 0.55));
    const int idxTopY = std::max(0, idxBottomFromRadTop - idxInk.b);
    // 指数整体在根号左侧：让位量 = 指数宽 + KernBeforeDegree（0.065em）
    const int idxW = idx.w > 0
        ? idx.w + static_cast<int>(std::lround(0.065 * static_cast<double>(fs))) : 0;
    b.w = idxW + dx + rad.w;
    // 盒高必须同时罩住顶线（0..t）、被开方体墨迹底部与根指数
    b.h = std::max({dy + rad.h, idxTopY + idx.h, t + 1 + (radInk.b - radInk.t)});
    b.base = dy + rad.base;
    b.content = rad.content || idx.content;
    MathOp radical;
    radical.kind = OpKind::Radical;
    radical.x = idxW; radical.y = 0;
    // 顶线自钩子竖干起、停在被开方体墨迹右缘 +1（指数在左侧，天然不进指数区）
    radical.x2 = idxW + dx + radInk.r + 1;
    radical.y2 = b.h;
    radical.size = rw;   // 与 msqrt 一致：画家按预留头部宽限幅钩子字形
    radical.thick = t;   // 顶线与竖干同厚（RadicalRuleThickness）
    b.ops.push_back(std::move(radical));
    translate(rad, idxW + dx, dy);
    translate(idx, 0, idxTopY);
    for (auto& op : rad.ops) b.ops.push_back(std::move(op));
    for (auto& op : idx.ops) b.ops.push_back(std::move(op));
    return b;
}

// 大型运算符的 limits 是否可动（movablelimits 默认 true）：行内公式下
// ∑ 的上下限按右肩脚标排，只有 display="block" 才真正压到运算符上下方。
bool movable_limits(const MNode& n) {
    if (n.ch.empty()) return false;
    const MNode& base = n.ch[0];
    if (base.tag != "mo") return false;
    if (lower_tag(attr_val(base, "movablelimits", "true")) == "false") return false;
    return is_large_op_cp(first_cp(base.text));
}

// 行内 limits：base 后接肩标（sup 在上、sub 在下），与 msubsup 同口径。
Box layout_inline_limits(const MNode& n, int fs, bool has_under, bool has_over) {
    Box b;
    Box base = n.ch.size() > 0 ? layout(n.ch[0], fs) : Box{};
    Box under = has_under && n.ch.size() > 1 ? layout(n.ch[1], scaled(fs, 0.7)) : Box{};
    Box over = has_over && n.ch.size() > (has_under ? 2u : 1u)
        ? layout(n.ch[has_under ? 2 : 1], scaled(fs, 0.7)) : Box{};
    const int rise = std::max(4, fs * 2 / 5);
    const int drop = std::max(3, fs / 3);
    const BoxInk baseInk = ink_of(base);
    const int scriptX = base.w + std::max(0, baseInk.r - base.w)
        + std::max(1, static_cast<int>(std::lround(0.04 * static_cast<double>(fs))));
    b.w = scriptX + std::max(under.w, over.w);
    const int subBottom = base.base + drop + (under.h - under.base);
    const int supBottom = base.base - rise + (over.h - over.base);
    b.h = std::max({base.h, subBottom, supBottom});
    b.base = base.base;
    if (over.h > 0) translate(over, scriptX, base.base - rise - over.base);
    if (under.h > 0) translate(under, scriptX, base.base + drop - under.base);
    b.content = base.content || under.content || over.content;
    for (auto& op : base.ops) b.ops.push_back(std::move(op));
    for (auto& op : over.ops) b.ops.push_back(std::move(op));
    for (auto& op : under.ops) b.ops.push_back(std::move(op));
    return b;
}

Box layout_underover(const MNode& n, int fs) {
    if (!t_displaystyle && movable_limits(n))
        return layout_inline_limits(n, fs, true, true);
    Box b;
    Box op = n.ch.size() > 0 ? layout(n.ch[0], fs) : Box{};
    // 上下限类（∑/∏ 的 limits）按 TeX 口径用小一号字排版。
    Box under = n.ch.size() > 1 ? layout(n.ch[1], scaled(fs, 0.7)) : Box{};
    Box over = n.ch.size() > 2 ? layout(n.ch[2], scaled(fs, 0.7)) : Box{};
    // 上下限间隙 = UpperLimitGapMin/LowerLimitGapMin = 0.135em，且**墨迹到墨迹**
    // （旧实现 fs/9 且按盒边量，实测 limit 贴死算子的上下尖 = 0 px）。
    const int gap = std::max(1, static_cast<int>(std::lround(0.135 * static_cast<double>(fs))));
    const BoxInk opInk = ink_of(op);
    const BoxInk overInk = ink_of(over);
    const BoxInk underInk = ink_of(under);
    b.w = std::max({op.w, under.w, over.w}) + PAD;
    // over/under 为空时 ink_of 回退盒边（0）；max(0,·) 保证盒顶不被拉负
    const int opY = std::max(0, overInk.b + gap - opInk.t);          // 上：overInk.b + gap = opInk.t
    const int underY = std::max(opY, opY + opInk.b + gap - underInk.t);  // 下：opInk.b + gap = underInk.t
    b.h = std::max(underY + under.h, opY + op.h);
    b.base = opY + op.base;
    b.content = op.content || under.content || over.content;
    translate(over, (b.w - over.w) / 2, 0);
    translate(op, (b.w - op.w) / 2, opY);
    translate(under, (b.w - under.w) / 2, underY);
    for (auto& x : {&over, &op, &under})
        for (auto& op2 : x->ops) b.ops.push_back(std::move(op2));
    return b;
}

// MathML Core §3.4.2：`accent` / `accentunder` 决定上面的附加符号是「重音符」还是「上下限」。
// 判据差异：**重音符贴得更近、且不缩小**；上下限间隙更松、按脚本体缩小（现有 0.7 缩放）。
// 属性缺省时按惯例判断：单字符 <mo> 且该字符是常见重音符 ⇒ 当重音符（¯ ^ ~ ˙ ¨ → 等）。
bool accented_script(const MNode& n, const char* attr_name) {
    if (const std::string* v = find_attr(n, attr_name)) {
        const std::string s = lower_tag(*v);
        if (s == "true") return true;
        if (s == "false") return false;
    }
    if (n.ch.size() < 2) return false;
    const MNode& scr = n.ch[1];
    if (scr.tag != "mo" || utf8_cp_count(scr.text) != 1) return false;
    std::uint32_t cp = 0;
    if (!utf8_single_cp(scr.text, cp)) return false;
    switch (cp) {
        case 0x005E:   // ^
        case 0x007E:   // ~
        case 0x00AF:   // ¯
        case 0x02C6:   // ˆ
        case 0x02DC:   // ˜
        case 0x02D9:   // ˙
        case 0x00A8:   // ¨
        case 0x0302: case 0x0303: case 0x0304: case 0x0307:
        case 0x20D7:   // ⃗ 向量箭头
        case 0x2192:   // →
        case 0x203E:   // ‾
        case 0x02C7:   // ˇ
        case 0x02C9:   // ˉ
            return true;
        default:
            return false;
    }
}

Box layout_over(const MNode& n, int fs) {
    if (!t_displaystyle && movable_limits(n))
        return layout_inline_limits(n, fs, false, true);
    Box b;
    Box op = n.ch.size() > 0 ? layout(n.ch[0], fs) : Box{};
    Box over = n.ch.size() > 1 ? layout(n.ch[1], fs) : Box{};
    // 重音（accent）：按墨迹定位，不用盒边（SIMP-59 §9bis）。
    // attach = max(基字墨迹顶, AccentBaseHeight 0.48em)；重音墨迹底 = attach + 间隙
    // （普通重音 0.05em，横杠类 OverbarVerticalGap 0.175em）。旧实现按盒边裁 0.30em，
    // 结果小写 x 上浮 ~7 px、大写 A 的 ¯ 压进字母 ~4 px。
    {
        const bool is_acc = accented_script(n, "accent");
        if (is_acc && n.ch.size() > 1) {
            const BoxInk bi = ink_of(op);
            const BoxInk oi = ink_of(over);
            if (bi.known && oi.known) {
                bool overbar = false;
                std::uint32_t cp = 0;
                if (utf8_single_cp(n.ch[1].text, cp))
                    overbar = (cp == 0x00AF || cp == 0x203E || cp == 0x02C9 || cp == 0x005F);
                const int baseInkTop = op.base - bi.t;
                const int attach = std::max(
                    baseInkTop, static_cast<int>(std::lround(fs * 0.48)));
                const int gapA = std::max(1, static_cast<int>(
                    std::lround(fs * (overbar ? 0.175 : 0.05))));
                const int baselineY = op.base;
                const int overTop = baselineY - (attach + gapA) - oi.b;
                const int topShift = std::min(0, overTop);
                const int shift = -topShift;
                b.w = std::max(op.w, over.w) + PAD;
                b.h = std::max(baselineY, overTop + over.h) + shift;
                b.base = baselineY + shift;
                b.content = op.content || over.content;
                translate(over, (b.w - over.w) / 2, overTop + shift);
                translate(op, (b.w - op.w) / 2, shift);
                for (auto& op2 : over.ops) b.ops.push_back(std::move(op2));
                for (auto& op2 : op.ops) b.ops.push_back(std::move(op2));
                return b;
            }
        }
    }
    // 重音符贴得更近（Core §3.4.2 与 TeXbook 的 accent 间距），上下限保留原间隙。
    const bool is_accent = accented_script(n, "accent");
    const int gap = is_accent ? std::max(1, fs / 18) : std::max(1, fs / 9);
    // accent（mover 单字符上划线/帽号）：over 盒含整行 ascent+descent，但 ¯/^ 等
    // 字形墨迹只占基线上方几 px，descent 空白会把上划线推离主体。压缩 over 的
    // 下行空白，使墨迹底贴近 op 顶。
    int overTrim = 0;
    if (n.ch.size() > 1 && n.ch[1].ch.empty() &&
        utf8_cp_count(n.ch[1].text) <= 1)
        overTrim = std::max(0, (over.h - over.base) - 2);
    // 重音符还要吃掉字形盒里的上留白：¯ ^ ~ 这类字形的墨迹挤在 em 盒顶部，只裁 descent
    // 仍留一大段空白（真机 56px 实测墨迹间隙 92px，其中 ~72px 是 accent 盒内的空）。按
    // 「只保留 0.3em 盒高」压缩，再由真机截图复核是否压到墨迹（压到就退回 0.45em）。
    if (is_accent)
        overTrim = std::max(overTrim,
                            std::min(over.h - 2, over.h - static_cast<int>(std::lround(fs * 0.30))));
    b.w = std::max(op.w, over.w) + PAD;
    b.h = over.h - overTrim + gap + op.h;
    b.base = over.h - overTrim + gap + op.base;
    b.content = op.content || over.content;
    translate(over, (b.w - over.w) / 2, -overTrim);
    translate(op, (b.w - op.w) / 2, over.h - overTrim + gap);
    for (auto& op2 : over.ops) b.ops.push_back(std::move(op2));
    for (auto& op2 : op.ops) b.ops.push_back(std::move(op2));
    return b;
}

Box layout_under(const MNode& n, int fs) {
    if (!t_displaystyle && movable_limits(n))
        return layout_inline_limits(n, fs, true, false);
    Box b;
    Box op = n.ch.size() > 0 ? layout(n.ch[0], fs) : Box{};
    Box under = n.ch.size() > 1 ? layout(n.ch[1], scaled(fs, 0.7)) : Box{};
    const bool is_accent = accented_script(n, "accentunder");
    const int gap = is_accent ? std::max(1, fs / 18) : std::max(1, fs / 9);
    b.w = std::max(op.w, under.w) + PAD;
    b.h = op.h + gap + under.h;
    b.base = op.base;
    b.content = op.content || under.content;
    translate(op, (b.w - op.w) / 2, 0);
    translate(under, (b.w - under.w) / 2, op.h + gap);
    for (auto& op2 : op.ops) b.ops.push_back(std::move(op2));
    for (auto& op2 : under.ops) b.ops.push_back(std::move(op2));
    return b;
}

Box layout_fenced(const MNode& n, int fs) {
    const std::string open = attr_val(n, "open", "(");
    const std::string close = attr_val(n, "close", ")");
    std::vector<std::string> seps;
    {
        const std::string s = attr_val(n, "separators", ",");
        std::string cur;
        for (char c : s) {
            if (std::isspace(static_cast<unsigned char>(c))) {
                if (!cur.empty()) { seps.push_back(cur); cur.clear(); }
            } else { cur.push_back(c); }
        }
        if (!cur.empty()) seps.push_back(cur);
    }
    std::vector<MNode> seq;
    for (size_t i = 0; i < n.ch.size(); ++i) {
        if (!n.ch[i].tag.empty() && n.ch[i].tag != "#text") seq.push_back(n.ch[i]);
        else if (!n.ch[i].text.empty()) seq.push_back(n.ch[i]);
        if (i + 1 < n.ch.size() && !seps.empty()) {
            const std::string& sep = seps[i % seps.size()];
            if (!sep.empty() && sep != "none") {
                MNode sn;
                sn.tag = "mo";
                sn.text = sep;
                seq.push_back(std::move(sn));
            }
        }
    }
    Box inner = layout_seq(seq, fs);
    Box left = make_delim(open, inner.h, inner.base, fs);
    Box right = make_delim(close, inner.h, inner.base, fs);
    Box b;
    b.w = left.w + inner.w + right.w;
    b.h = std::max({left.h, inner.h, right.h});
    b.base = inner.base;
    b.content = inner.content || left.content || right.content;
    translate(inner, left.w, 0);
    translate(right, left.w + inner.w, 0);
    for (auto& op : left.ops) b.ops.push_back(std::move(op));
    for (auto& op : inner.ops) b.ops.push_back(std::move(op));
    for (auto& op : right.ops) b.ops.push_back(std::move(op));
    return b;
}

Box layout_space(const MNode& n, int fs) {
    Box b;
    b.w = std::max(0, parse_len_px(attr_val(n, "width"), fs, fs, 0));
    const int ht = std::max(0, parse_len_px(attr_val(n, "height"), fs, fs, 0));
    const int dp = std::max(0, parse_len_px(attr_val(n, "depth"), fs, fs, 0));
    b.base = ht;
    b.h = std::max(1, ht + dp);
    b.content = true;
    return b;
}

// mathcolor：支持 #rgb / #rrggbb / #rrggbbaa 与少量基本色名；无法解析返回 0（继承）。
std::uint32_t parse_math_color(const std::string& raw) {
    const std::string v = lower_tag(raw);
    if (v.empty()) return 0;
    if (v[0] == '#') {
        auto hex = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            return -1;
        };
        const std::string h = v.substr(1);
        if (h.size() == 3) {
            const int r = hex(h[0]), g = hex(h[1]), b = hex(h[2]);
            if (r < 0 || g < 0 || b < 0) return 0;
            return 0xFF000000u | (std::uint32_t(r * 17) << 16) |
                   (std::uint32_t(g * 17) << 8) | std::uint32_t(b * 17);
        }
        if (h.size() == 6 || h.size() == 8) {
            std::uint32_t p[4] = {0xFFu, 0xFFu, 0xFFu, 0xFFu};
            const size_t n = h.size() / 2;
            for (size_t i = 0; i < n; ++i) {
                const int hi = hex(h[i * 2]), lo = hex(h[i * 2 + 1]);
                if (hi < 0 || lo < 0) return 0;
                p[i] = static_cast<std::uint32_t>(hi * 16 + lo);
            }
            // #rrggbb → a=FF；#rrggbbaa → 末位是 alpha
            const std::uint32_t a = h.size() == 8 ? p[3] : 0xFFu;
            return (a << 24) | (p[0] << 16) | (p[1] << 8) | p[2];
        }
        return 0;
    }
    struct Named { const char* name; std::uint32_t argb; };
    static const Named kNames[] = {
        { "black", 0xFF000000u }, { "white", 0xFFFFFFFFu }, { "red", 0xFFFF0000u },
        { "green", 0xFF008000u }, { "blue", 0xFF0000FFu }, { "gray", 0xFF808080u },
        { "grey", 0xFF808080u }, { "silver", 0xFFC0C0C0u }, { "maroon", 0xFF800000u },
        { "navy", 0xFF000080u }, { "teal", 0xFF008080u }, { "olive", 0xFF808000u },
        { "purple", 0xFF800080u }, { "orange", 0xFFFFA500u },
    };
    for (const Named& n : kNames) if (v == n.name) return n.argb;
    return 0;
}

Box layout_style(const MNode& n, int fs) {
    int nfs = fs;
    const std::string ms = lower_tag(attr_val(n, "mathsize"));
    if (!ms.empty() && ms != "normal") {
        if (ms == "small") nfs = scaled(fs, 0.8);
        else if (ms == "big") nfs = scaled(fs, 1.2);
        else {
            const int px = parse_len_px(ms, fs, fs, 0);
            if (px > 0) nfs = px;
        }
    }
    const std::string sl = attr_val(n, "scriptlevel");
    if (!sl.empty()) {
        if (sl[0] == '+' || sl[0] == '-') {
            const int delta = std::atoi(sl.c_str());
            const double f = std::pow(0.7, std::abs(delta));
            nfs = delta >= 0 ? scaled(nfs, f)
                             : std::min(FS_MAIN * 2, scaled(nfs, 1.0 / f));
        } else {
            const int lvl = std::max(0, std::atoi(sl.c_str()));
            nfs = scaled(nfs, std::pow(0.7, lvl));
        }
    }
    const std::string prevVariant = t_inherited_variant;
    const std::string mv = lower_tag(attr_val(n, "mathvariant"));
    if (!mv.empty()) t_inherited_variant = mv;
    // mstyle displaystyle 切换整棵子树的 limits/大型运算符口径；mathcolor 沿子树继承。
    const bool prevDisplay = t_displaystyle;
    const std::string ds = lower_tag(attr_val(n, "displaystyle"));
    if (ds == "true") t_displaystyle = true;
    else if (ds == "false") t_displaystyle = false;
    const std::uint32_t prevColor = t_color;
    const std::uint32_t color = parse_math_color(attr_val(n, "mathcolor"));
    if (color) t_color = color;
    Box r = layout_seq(n.ch, nfs);
    t_color = prevColor;
    t_displaystyle = prevDisplay;
    t_inherited_variant = prevVariant;
    return r;
}

Box layout_phantom(const MNode& n, int fs) {
    Box inner = layout_seq(n.ch, fs);
    inner.ops.clear();
    inner.content = true;   // 占位不画（整段全 phantom 时输出空白图）
    return inner;
}

Box layout_padded(const MNode& n, int fs) {
    Box b = layout_seq(n.ch, fs);
    const int oldBase = b.base;
    const int oldW = b.w;
    const int oldDepth = std::max(0, b.h - b.base);
    const std::string wv = attr_val(n, "width");
    if (!wv.empty() && lower_tag(wv) != "auto")
        b.w = std::max(0, parse_len_px(wv, fs, b.w, b.w));
    const std::string hv = attr_val(n, "height");
    if (!hv.empty() && lower_tag(hv) != "auto") {
        const int H = std::max(0, parse_len_px(hv, fs, b.h, oldBase));
        b.h = H + (b.h - oldBase);
        b.base = H;
    }
    const std::string dv = attr_val(n, "depth");
    if (!dv.empty() && lower_tag(dv) != "auto") {
        const int D = std::max(0, parse_len_px(dv, fs, b.h - oldBase, b.h - oldBase));
        b.h = b.base + D;
    }
    // lspace：在内容左侧加空、内容整体右移，盒子随之变宽（MathML Core §3.3.6）。
    // 百分比按「加宽前的内容宽」解释。
    const std::string lv = attr_val(n, "lspace");
    if (!lv.empty() && lower_tag(lv) != "auto") {
        const int L = parse_len_px(lv, fs, oldW, 0);
        if (L != 0) {
            translate(b, L, 0);
            b.w = std::max(0, b.w + L);
        }
    }
    // voffset：**内容相对基线上下移动**，正值向上（Core §3.3.6），百分比按内容深度解释。
    // 实现方式是移动**基线**而不是移动内容：盒内墨迹坐标不变、base 加 V（向上=基线相对下移），
    // 于是「内容相对基线」上移了 V，且父行按基线对齐时能真的看出位移。
    // 第一版写成 translate(0,-V) + base -= V 是错的：layout_mathml 末尾按**墨迹最小 y**
    // 归一化，平移被归一化整段抵消，真机上 `voffset` 等于没做（集成线 5h 红的就是这条）。
    const std::string vv = attr_val(n, "voffset");
    if (!vv.empty() && lower_tag(vv) != "auto") {
        const int V = parse_len_px(vv, fs, oldDepth, 0);
        if (V != 0) {
            // base 只受「不小于 0」约束：**不许 clamp 到 h**，否则向上位移会被盒高截断
            // （实测 voffset=0.5em @ fs=100 被截成 17px 而不是 50px）；盒高随基线一起长。
            b.base += V;
            if (b.base < 0) b.base = 0;
            if (b.base > b.h) b.h = b.base;
        }
    }
    return b;
}

Box layout_enclosed(const MNode& n, int fs) {
    Box b = layout_seq(n.ch, fs);
    if (b.w <= 0 || b.h <= 0) return b;
    std::vector<std::string> toks;
    {
        const std::string s = lower_tag(attr_val(n, "notation", "longdiv"));
        std::string cur;
        for (char c : s) {
            if (std::isspace(static_cast<unsigned char>(c))) {
                if (!cur.empty()) { toks.push_back(cur); cur.clear(); }
            } else { cur.push_back(c); }
        }
        if (!cur.empty()) toks.push_back(cur);
        if (toks.empty()) toks.push_back("longdiv");
    }
    auto add_line = [&](int x1, int y1, int x2, int y2) {
        MathOp op;
        op.kind = OpKind::HLine;
        op.x1 = x1; op.y1 = y1; op.x2 = x2; op.y2 = y2;
        op.thick = math_rule_px(fs);   // 与分式条同一个 token
        b.ops.push_back(std::move(op));
    };
    for (const auto& t : toks) {
        // roundedbox/circle 用方框近似（线条图元只有横竖斜，没有圆弧）；
        // longdiv/radical 画「上横线 + 左侧短斜」的除号/根号轮廓，比整框更接近原意。
        if (t == "box" || t == "roundedbox" || t == "circle") {
            add_line(0, 0, b.w, 0);
            add_line(b.w, 0, b.w, b.h);
            add_line(b.w, b.h, 0, b.h);
            add_line(0, b.h, 0, 0);
        } else if (t == "left") {
            add_line(0, 0, 0, b.h);
        } else if (t == "right") {
            add_line(b.w, 0, b.w, b.h);
        } else if (t == "top") {
            add_line(0, 0, b.w, 0);
        } else if (t == "bottom") {
            add_line(0, b.h, b.w, b.h);
        } else if (t == "longdiv" || t == "radical") {
            add_line(0, 0, b.w, 0);
            add_line(0, 0, std::max(2, b.w / 6), b.h);
        } else if (t == "phasor") {
            add_line(0, 0, b.w, 0);
        } else if (t == "updiagonalarrow") {
            add_line(0, b.h, b.w, 0);
        } else if (t == "updiagonalstrike") {
            add_line(0, b.h, b.w, 0);
        } else if (t == "downdiagonalstrike") {
            add_line(0, 0, b.w, b.h);
        } else if (t == "horizontalstrike") {
            add_line(0, b.h / 2, b.w, b.h / 2);
        } else if (t == "verticalstrike") {
            add_line(b.w / 2, 0, b.w / 2, b.h);
        }
    }
    b.content = true;
    return b;
}

Box layout_msrow(const MNode& n, int fs);
Box layout_mstack(const MNode& n, int fs);
Box layout_mlongdiv(const MNode& n, int fs);
int parse_int_attr(const MNode& n, const char* name, int def);

// ---- MathML3 初等数学元素（§3.6）：mstack / mlongdiv / msline / msgroup /
// msrow / mscarries / mscarry。竖式算术按右对齐列堆叠；msline 画横线；
// mscarries 进位行以小字号上标位绘制；msgroup 按 position/shift 缩进。
Box layout_msrow(const MNode& n, int fs) {
    // msrow：行内子元素水平排列；msline 子元素在本行顶部画线（由 mstack 处理）。
    std::vector<MNode> kids;
    for (const auto& c : n.ch) if (c.tag != "msline") kids.push_back(c);
    MNode seq; seq.tag = "#seq"; seq.ch = std::move(kids);
    return layout_seq(seq.ch, fs);
}

Box layout_mstack(const MNode& n, int fs) {
    // 收集行：msrow / msgroup（展开）/ mscarries（进位行）/ 裸 token（单字符行）。
    struct Row { Box box; int shift = 0; bool carries = false; };
    std::vector<Row> rows;
    std::vector<int> lineAfter;   // 行下标 → 该行下方画 msline
    std::function<void(const MNode&, int)> collect = [&](const MNode& node, int shift) {
        for (const auto& c : node.ch) {
            if (c.tag == "msgroup") {
                const int pos = parse_int_attr(c, "position", 0);
                const int sh = parse_int_attr(c, "shift", 0);
                collect(c, shift + pos + sh);
            } else if (c.tag == "mscarries") {
                Row r;
                MNode seq; seq.tag = "#seq";
                for (const auto& cc : c.ch) {
                    if (cc.tag == "mscarry") {
                        MNode inner; inner.tag = "#seq"; inner.ch = cc.ch;
                        seq.ch.push_back(inner);
                    } else if (cc.tag != "none") seq.ch.push_back(cc);
                }
                r.box = layout_seq(seq.ch, std::max(8, fs * 2 / 3));
                r.shift = shift; r.carries = true;
                rows.push_back(std::move(r));
            } else if (c.tag == "msrow") {
                Row r; r.box = layout_msrow(c, fs); r.shift = shift;
                for (const auto& cc : c.ch)
                    if (cc.tag == "msline") lineAfter.push_back(static_cast<int>(rows.size()));
                rows.push_back(std::move(r));
            } else if (c.tag == "msline") {
                lineAfter.push_back(static_cast<int>(rows.size()) - 1);
            } else if (c.tag == "none") {
                rows.push_back(Row{});
            } else {
                Row r; r.box = layout(c, fs); r.shift = shift;
                rows.push_back(std::move(r));
            }
        }
    };
    collect(n, 0);
    if (rows.empty()) return Box{};
    // 右对齐：shift 以字符列计（约 fs*0.55/列），正值左移。
    const int colw = std::max(4, fs * 55 / 100);
    int maxw = 0;
    for (const auto& r : rows) maxw = std::max(maxw, r.box.w - r.shift * colw);
    maxw = std::max(maxw, 1);
    Box out; out.content = true;
    int y = 0;
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto& r = rows[i];
        const int x = maxw - r.box.w + r.shift * colw;   // 右对齐 + shift
        Box b = r.box;
        translate(b, std::max(0, x), y);
        for (auto& op : b.ops) out.ops.push_back(std::move(op));
        y += std::max(r.box.h, fs / 2) + (r.carries ? 0 : GAP / 2);
        if (std::find(lineAfter.begin(), lineAfter.end(), static_cast<int>(i)) != lineAfter.end()) {
            MathOp ln; ln.kind = OpKind::HLine;
            ln.x1 = 0; ln.y1 = y; ln.x2 = maxw; ln.y2 = y;
            ln.thick = math_rule_px(fs);
            out.ops.push_back(ln);
            y += GAP;
        }
    }
    out.w = maxw; out.h = y; out.base = y - std::max(2, fs / 4);
    return out;
}

Box layout_mlongdiv(const MNode& n, int fs) {
    // mlongdiv：除数 ⟌ 被除数 商（顶部）。子元素序：divisor, dividend, quotient。
    if (n.ch.size() < 2) return layout_seq(n.ch, fs);
    Box divisor = layout(n.ch[0], fs);
    Box dividend = layout(n.ch[1], fs);
    Box quotient = n.ch.size() > 2 ? layout(n.ch[2], fs) : Box{};
    Box out; out.content = true;
    const int gap = GAP;
    const int bodyW = std::max(dividend.w, quotient.w);
    const int w = divisor.w + gap + bodyW + gap;
    int y = 0;
    if (quotient.h > 0) {
        Box q = quotient; translate(q, divisor.w + gap, y);
        for (auto& op : q.ops) out.ops.push_back(std::move(op));
        y += quotient.h + GAP / 2;
        MathOp ln; ln.kind = OpKind::HLine;
        ln.x1 = divisor.w + gap; ln.y1 = y; ln.x2 = divisor.w + gap + bodyW; ln.y2 = y;
        ln.thick = math_rule_px(fs);
        out.ops.push_back(ln);
        y += GAP / 2;
    }
    const int bodyTop = y;
    Box d = dividend; translate(d, divisor.w + gap, y);
    for (auto& op : d.ops) out.ops.push_back(std::move(op));
    y += dividend.h;
    Box dv = divisor; translate(dv, 0, bodyTop + (dividend.base - divisor.base));
    for (auto& op : dv.ops) out.ops.push_back(std::move(op));
    // 长除号：除数右侧竖线 + 被除数顶线（quotient 已画顶线时补竖线）。
    MathOp vl; vl.kind = OpKind::HLine;
    vl.x1 = divisor.w + gap / 2; vl.y1 = bodyTop;
    vl.x2 = divisor.w + gap / 2; vl.y2 = y;
    vl.thick = math_rule_px(fs);
    out.ops.push_back(vl);
    out.w = w; out.h = y; out.base = bodyTop + dividend.base;
    return out;
}

Box layout_multiscripts(const MNode& n, int fs) {
    Box base = n.ch.empty() ? Box{} : layout(n.ch[0], fs);
    size_t preMark = n.ch.size();
    for (size_t i = 1; i < n.ch.size(); ++i) {
        if (n.ch[i].tag == "mprescripts") { preMark = i; break; }
    }
    struct Pair { Box sub, sup; int w = 0; int bottom = 0; };
    auto build_pairs = [&](size_t from, size_t to) {
        std::vector<Pair> out;
        for (size_t i = from; i < to; i += 2) {
            Pair p;
            if (i < to) p.sub = layout(n.ch[i], scaled(fs, 0.7));
            if (i + 1 < to && n.ch[i + 1].tag != "none") p.sup = layout(n.ch[i + 1], scaled(fs, 0.7));
            p.w = std::max(p.sub.w, p.sup.w);
            p.bottom = p.sub.h - p.sub.base;
            out.push_back(std::move(p));
        }
        return out;
    };
    const std::vector<Pair> post = build_pairs(1, preMark);
    const std::vector<Pair> pre =
        preMark < n.ch.size() ? build_pairs(preMark + 1, n.ch.size()) : std::vector<Pair>{};
    const int rise = std::max(4, fs * 2 / 5);
    const int drop = std::max(3, fs / 3);
    int preW = 0, postW = 0, maxBottom = 0;
    int maxTop = 0;
    for (const auto& p : pre) preW += p.w + GAP;
    for (const auto& p : post) postW += p.w + GAP;
    if (!pre.empty()) preW -= GAP;
    if (!post.empty()) postW -= GAP;
    for (const auto& p : pre) {
        maxBottom = std::max(maxBottom, base.base + drop + (p.sub.h - p.sub.base));
        if (p.sup.h > 0) maxTop = std::max(maxTop, base.base - rise + (p.sup.h - p.sup.base));
    }
    for (const auto& p : post) {
        maxBottom = std::max(maxBottom, base.base + drop + (p.sub.h - p.sub.base));
        if (p.sup.h > 0) maxTop = std::max(maxTop, base.base - rise + (p.sup.h - p.sup.base));
    }

    Box b;
    b.w = preW + base.w + postW;
    b.h = std::max({base.h, maxBottom, maxTop});
    b.base = base.base;
    b.content = base.content || !pre.empty() || !post.empty();
    translate(base, preW, 0);
    for (auto& op : base.ops) b.ops.push_back(std::move(op));

    int x = preW + base.w;
    for (const auto& p : post) {
        Box sup = p.sup, sub = p.sub;
        // 上下标基线相对主体基线偏移（此前误置于盒顶 0 基线之上，整段上标被抬高一行）。
        translate(sup, x, base.base - rise - sup.base);
        translate(sub, x, base.base + drop - sub.base);
        for (auto& op : sup.ops) b.ops.push_back(std::move(op));
        for (auto& op : sub.ops) b.ops.push_back(std::move(op));
        x += p.w + GAP;
    }
    int px = 0;
    for (const auto& p : pre) {
        Box sup = p.sup, sub = p.sub;
        translate(sup, px, base.base - rise - sup.base);
        translate(sub, px, base.base + drop - sub.base);
        for (auto& op : sup.ops) b.ops.push_back(std::move(op));
        for (auto& op : sub.ops) b.ops.push_back(std::move(op));
        px += p.w + GAP;
    }
    return b;
}

Box layout_semantics(const MNode& n, int fs) {
    Box shown;
    for (const auto& c : n.ch) {
        if (c.tag == "annotation" || c.tag == "annotation-xml") continue;
        shown = layout(c, fs);
        if (shown.content) return shown;   // 第一个能画出东西的孩子（presentation 主路径）
    }
    if (shown.content) return shown;
    // 只剩注解（TeX 源码 / 内嵌图）：把注解内容当可见文本排版，避免整块空白。
    for (const auto& c : n.ch) {
        if (c.tag != "annotation" && c.tag != "annotation-xml") continue;
        Box b = layout_seq(c.ch, fs);
        if (b.content) return b;
    }
    return Box{};
}

std::vector<std::string> split_ws(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!cur.empty()) { out.push_back(cur); cur.clear(); }
        } else { cur.push_back(c); }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

int parse_int_attr(const MNode& n, const char* name, int def) {
    const std::string* v = find_attr(n, name);
    if (!v || v->empty()) return def;
    return std::atoi(v->c_str());
}

Box layout_table(const MNode& n, int fs) {
    struct Cell {
        Box box;
        int row = 0, col = 0, rs = 1, cs = 1;
        std::string align;
    };
    std::vector<std::vector<const MNode*>> rowNodes;
    for (const auto& tr : n.ch) {
        // mlabeledtr：首子元素是行标签（MathML3 §3.5.2），其余为单元格。
        if (tr.tag == "mlabeledtr") {
            std::vector<const MNode*> cells;
            bool first = true;
            for (const auto& td : tr.ch) {
                if (first) { first = false; continue; }   // 标签列暂不绘制（降级）
                if (td.tag == "mtd") cells.push_back(&td);
            }
            rowNodes.push_back(std::move(cells));
            continue;
        }
        if (tr.tag != "mtr") continue;
        std::vector<const MNode*> cells;
        for (const auto& td : tr.ch) if (td.tag == "mtd") cells.push_back(&td);
        rowNodes.push_back(std::move(cells));
    }
    const int rows = static_cast<int>(rowNodes.size());
    if (rows <= 0) return Box{};
    constexpr int kMaxCols = 64;
    std::vector<std::vector<bool>> used(rows, std::vector<bool>(kMaxCols, false));
    std::vector<Cell> cells;
    std::vector<std::string> colAlign = split_ws(lower_tag(attr_val(n, "columnalign", "center")));
    if (colAlign.empty()) colAlign.push_back("center");

    int cols = 0;
    for (int r = 0; r < rows; ++r) {
        int c = 0;
        for (const MNode* td : rowNodes[r]) {
            while (c < kMaxCols && used[r][c]) ++c;
            if (c >= kMaxCols) break;
            const int rs = std::clamp(parse_int_attr(*td, "rowspan", 1), 1, rows - r);
            const int cs = std::clamp(parse_int_attr(*td, "columnspan", 1), 1, kMaxCols - c);
            for (int rr = r; rr < r + rs; ++rr)
                for (int cc = c; cc < c + cs; ++cc) used[rr][cc] = true;
            Cell cell;
            cell.box = layout(*td, fs);
            cell.row = r;
            cell.col = c;
            cell.rs = rs;
            cell.cs = cs;
            const std::string a = lower_tag(attr_val(*td, "columnalign"));
            cell.align = a.empty() ? colAlign[static_cast<size_t>(c) % colAlign.size()] : a;
            cells.push_back(std::move(cell));
            cols = std::max(cols, c + cs);
            c += cs;
        }
    }
    if (cols <= 0) return Box{};

    std::vector<int> colw(cols, 0), rowh(rows, 0);
    for (const auto& c : cells) {
        if (c.cs == 1) colw[c.col] = std::max(colw[c.col], c.box.w);
        if (c.rs == 1) rowh[c.row] = std::max(rowh[c.row], c.box.h);
    }
    auto span_w = [&](int col, int cs) {
        int w = 0;
        for (int k = 0; k < cs && col + k < cols; ++k) w += colw[col + k];
        return w + GAP * (cs - 1);
    };
    auto span_h = [&](int row, int rs) {
        int h = 0;
        for (int k = 0; k < rs && row + k < rows; ++k) h += rowh[row + k];
        return h + GAP * (rs - 1);
    };
    for (const auto& c : cells) {
        if (c.cs > 1) {
            const int have = span_w(c.col, c.cs);
            if (have < c.box.w) {
                const int add = (c.box.w - have + c.cs - 1) / c.cs;
                for (int k = 0; k < c.cs && c.col + k < cols; ++k) colw[c.col + k] += add;
            }
        }
        if (c.rs > 1) {
            const int have = span_h(c.row, c.rs);
            if (have < c.box.h) {
                const int add = (c.box.h - have + c.rs - 1) / c.rs;
                for (int k = 0; k < c.rs && c.row + k < rows; ++k) rowh[c.row + k] += add;
            }
        }
    }
    for (int& w : colw) w = std::max(w, 1);
    for (int& h : rowh) h = std::max(h, 1);

    Box b;
    b.w = PAD * 2;
    for (int w : colw) b.w += w;
    b.w += GAP * (cols - 1);
    b.h = PAD + GAP * (rows - 1);
    for (int h : rowh) b.h += h;
    b.base = b.h / 2;

    std::vector<int> colx(cols), rowy(rows);
    int x = PAD;
    for (int c = 0; c < cols; ++c) { colx[c] = x; x += colw[c] + GAP; }
    int y = PAD / 2;
    for (int r = 0; r < rows; ++r) { rowy[r] = y; y += rowh[r] + GAP; }

    for (auto& c : cells) {
        const int sw = span_w(c.col, c.cs);
        const int sh = span_h(c.row, c.rs);
        int dx = 0;
        if (c.align == "left" || c.align == "start") dx = 0;
        else if (c.align == "right" || c.align == "end") dx = std::max(0, sw - c.box.w);
        else dx = std::max(0, (sw - c.box.w) / 2);
        const int dy = std::max(0, (sh - c.box.h) / 2);
        translate(c.box, colx[c.col] + dx, rowy[c.row] + dy);
        b.content = b.content || c.box.content;
        for (auto& op : c.box.ops) b.ops.push_back(std::move(op));
    }
    return b;
}

Box layout(const MNode& n, int fs) {
    const std::string& t = n.tag;
    if (t == "#text") return layout_text(n, fs, false);
    // Content MathML 运算符：语义标签按表中字形呈现（表外标签由 count_unsupported
    // 判定为不可呈现，整块走降级，绝不会落到默认的 layout_seq 伪公式路径）。
    if (const char* glyph = content_op_glyph(t)) {
        MNode op;
        op.tag = "#text";
        op.text = glyph;
        return layout_text(op, fs, false);
    }
    if (t == "mi") return layout_text(n, fs, utf8_cp_count(n.text) <= 1);
    if (t == "mglyph") {
        MNode tx;
        tx.tag = "#text";
        tx.text = attr_val(n, "alt");
        return layout_text(tx, fs, false);
    }
    if (t == "mn" || t == "mo" || t == "mtext")
        return layout_text(n, fs, false);
    if (t == "ms") {
        // <ms> 默认带引号（lquote/rquote，MathML §3.2.4）：不补引号会与 mtext 无法区分。
        MNode quoted;
        quoted.tag = "#text";
        quoted.text = attr_val(n, "lquote", "\"") + n.text + attr_val(n, "rquote", "\"");
        return layout_text(quoted, fs, false);
    }
    if (t == "mrow" || t == "math" || t == "merror" || t == "#seq")
        return layout_seq(n.ch, fs);
    if (t == "mfrac") return layout_frac(n, fs);
    if (t == "msup") return layout_script(n, true, fs);
    if (t == "msub") return layout_script(n, false, fs);
    if (t == "msubsup") return layout_msubsup(n, fs);
    if (t == "msqrt") return layout_sqrt(n, fs);
    if (t == "mroot") return layout_root(n, fs);
    if (t == "munderover") return layout_underover(n, fs);
    if (t == "mover") return layout_over(n, fs);
    if (t == "munder") return layout_under(n, fs);
    if (t == "mtable") return layout_table(n, fs);
    if (t == "mstack") return layout_mstack(n, fs);
    if (t == "mlongdiv") return layout_mlongdiv(n, fs);
    if (t == "msrow") return layout_msrow(n, fs);
    if (t == "msline" || t == "mscarries" || t == "mscarry" || t == "msgroup")
        return layout_seq(n.ch, fs);   // 独立出现时退化为子序列（mstack 内已处理）
    if (t == "mfenced") return layout_fenced(n, fs);
    if (t == "mspace") return layout_space(n, fs);
    if (t == "mstyle") return layout_style(n, fs);
    if (t == "mphantom") return layout_phantom(n, fs);
    if (t == "mpadded") return layout_padded(n, fs);
    if (t == "menclose") return layout_enclosed(n, fs);
    if (t == "mmultiscripts") return layout_multiscripts(n, fs);
    if (t == "semantics") return layout_semantics(n, fs);
    if (t == "maction") return n.ch.empty() ? Box{} : layout(n.ch[0], fs);
    if (t == "maligngroup" || t == "malignmark" || t == "none" || t == "mprescripts" ||
        t == "annotation" || t == "annotation-xml")
        return Box{};
    // 未识别标签：退化为子序列文本（计数由上层 layout_mathml 累加；空壳不占位）。
    if (n.ch.empty()) return Box{};
    return layout_seq(n.ch, fs);
}

bool find_math_block(const std::string& html, size_t& from, size_t& o,
                      size_t& open_end, size_t& close_end) {
    o = html.find("<math", from);
    if (o == std::string::npos) return false;
    open_end = html.find('>', o);
    if (open_end == std::string::npos) return false;
    ++open_end;
    size_t c = html.find("</math>", open_end);
    if (c == std::string::npos) return false;
    close_end = c + std::strlen("</math>");
    return true;
}

// Content MathML（语义层）→ 呈现字形：只认这里显式列出的运算符。
// 为什么必须显式：语义标签本身不带文本（<eq/> 既无文本也无子节点），
// 「扁平化子序列」得到的是 `xbb24ac2a` 这种 token 串联的伪公式——比空白更误导，
// 而且它 ok=true 会被真的栅格化、不进降级统计（假成功）。表外标签一律计入
// unsupported → 整块降级为 alt 文本，宁可显示文本也不输出骗人的公式图。
struct ContentOpTag {
    const char* tag;
    const char* glyph;
};
const ContentOpTag kContentOps[] = {
    // 关系
    {"eq", "="},        {"neq", "\u2260"},   {"lt", "<"},        {"gt", ">"},
    {"leq", "\u2264"},  {"geq", "\u2265"},  {"approx", "\u2248"},
    {"notprsubset", "\u2284"},                 // A ⊄ B
    {"factorof", "\u2223"},                    // a | b（整除关系）
    // 算术
    {"plus", "+"},      {"minus", "\u2212"}, {"times", "\u00d7"}, {"divide", "/"},
    {"power", "^"},     {"root", "\u221a"},  {"factorial", "!"},
    // quotient 是整除（floor(a/b)），用 ÷ 呈现是近似，不是精确除法：别把它当精确映射引用。
    {"quotient", "\u00f7"},
    // rem 是取余，惯例写作 mod。
    {"rem", "mod"},
    // 微积分与大型运算符
    {"int", "\u222b"},   {"sum", "\u2211"},   {"product", "\u220f"},
    {"partialdiff", "\u2202"}, {"diff", "d"}, {"limit", "lim"},
    {"tendsto", "\u2192"}, {"grad", "\u2207"}, {"divergence", "\u2207\u00b7"},
    {"curl", "\u2207\u00d7"}, {"laplacian", "\u2207\u00b2"}, {"compose", "\u2218"},
    {"inverse", "\u207b\u00b9"},
    // 集合与逻辑
    {"in", "\u2208"},    {"notin", "\u2209"},   {"intersect", "\u2229"},
    {"union", "\u222a"}, {"subset", "\u2282"},  {"prsubset", "\u2282"},
    {"notsubset", "\u2284"}, {"setdiff", "\\"}, {"card", "|\u00b7|"},
    {"and", "\u2227"},   {"or", "\u2228"},      {"not", "\u00ac"},
    {"xor", "\u2295"},   {"implies", "\u21d2"}, {"equivalent", "\u21d4"},
    {"forall", "\u2200"}, {"exists", "\u2203"},
    // 积与布尔常量
    {"cartesianproduct", "\u00d7"}, {"scalarproduct", "\u00b7"},
    {"vectorproduct", "\u00d7"},    {"outerproduct", "\u2297"},
    {"true", "\u22a4"},             {"false", "\u22a5"},
    // 常量与数集
    {"infinity", "\u221e"}, {"emptyset", "\u2205"}, {"pi", "\u03c0"},
    {"notanumber", "NaN"},
    {"exponentiale", "e"}, {"imaginaryi", "i"}, {"eulergamma", "\u03b3"},
    {"integers", "\u2124"}, {"reals", "\u211d"}, {"rationals", "\u211a"},
    {"naturalnumbers", "\u2115"}, {"complexes", "\u2102"}, {"primes", "\u2119"},
    {"lambda", "\u03bb"},
    // 函数名（按名字呈现，与 <mi> 同样走文本）
    {"sin", "sin"}, {"cos", "cos"}, {"tan", "tan"}, {"sinh", "sinh"},
    {"cosh", "cosh"}, {"tanh", "tanh"}, {"arcsin", "arcsin"}, {"arccos", "arccos"},
    {"arctan", "arctan"}, {"ln", "ln"}, {"log", "log"}, {"logbase", "log"},
    {"arcsinh", "arcsinh"}, {"arg", "arg"},
    {"real", "\u211c"}, {"imaginary", "\u2111"},
    {"exp", "exp"}, {"abs", "|"}, {"max", "max"}, {"min", "min"}, {"gcd", "gcd"},
    {"lcm", "lcm"}, {"floor", "\u230a\u230b"}, {"ceiling", "\u2308\u2309"},
    {"determinant", "det"}, {"transpose", "^T"},
    // 统计量（Content MathML §4.4.7 的 mean/sdev/variance/median/mode 示例）：
    // sdev 用 σ 呈现是近似，丢了 sdev(X) 的参数下标语义。
    {"mean", "mean"}, {"sdev", "\u03c3"}, {"variance", "\u03c3\u00b2"},
    {"median", "median"}, {"mode", "mode"},
};

// 只做分组/承载 token、本身不产出字形也不改语义的语义标签：允许按子序列呈现。
// 判据是「丢掉它不丢字形也不改运算符流」；其余语义标签（selector/moment/
// momentabout/ident/domain/codomain/image/conjugate）不在表内，会被计为 unsupported
// → 整块降级为 alt 文本。
const char* const kContentStructural[] = {
    "apply", "bind", "bvar", "condition", "degree", "domainofapplication",
    "lowlimit", "uplimit", "ci", "cn", "csymbol", "semantics", "annotation",
    "sep", "share", "cs", "cerror", "input", "interval", "list", "set", "matrix",
    "matrixrow", "vector", "piecewise", "piece", "otherwise",
};

// 外语内容容器：annotation-xml 里可以是任意 XML（SVG、XHTML 表单…），
// 其内部标签不参与 MathML 呈现判定，也不该把整块判成降级。
bool content_foreign_container(const std::string& tag) {
    return tag == "annotation-xml" || tag == "svg";
}

const char* content_op_glyph(const std::string& tag) {
    for (const auto& e : kContentOps)
        if (tag == e.tag) return e.glyph;
    return nullptr;
}

bool content_structural(const std::string& tag) {
    for (const char* e : kContentStructural)
        if (tag == e) return true;
    return false;
}

// 统计子树内「不可呈现」的标签数（超子集整段降级为 alt 文本）。
// 判定口径：presentation 白名单 ∪ kContentOps ∪ kContentStructural 以外的标签都算 1。
// presentation 子集白名单：MathML3 表现层里本引擎实现的标签。与 kContentOps /
// kContentStructural 一起构成「可呈现」判定，单一来源（presentable() 之外不许再判）。
const char* const kPresentationTags[] = {
        "#text", "mrow", "math", "mfrac", "msqrt", "mroot", "msup", "msub", "msubsup",
        "munder", "mover", "munderover", "mtable", "mtr", "mtd", "mi", "mn", "mo",
        "mtext", "mfenced", "mspace", "mstyle", "mphantom", "mpadded", "menclose",
        "mmultiscripts", "mprescripts", "none", "semantics", "annotation",
        "annotation-xml", "maction", "merror", "ms", "mglyph", "maligngroup", "malignmark",
        // MathML3 §3.5/§3.6：带标签行 + 初等数学（竖式/长除/进位）
        "mlabeledtr", "mstack", "mlongdiv", "msline", "msrow", "msgroup",
        "mscarries", "mscarry",
        // Content MathML：呈现表与结构表在 kContentOps / kContentStructural 里显式列，
        // 这里不再放行（表外标签走 unsupported → 整块降级）。
        "svg",   // annotation-xml 内嵌图
};

// 「这个标签能不能呈现」的唯一判定：presentation 白名单 ∪ 语义运算符表 ∪ 语义结构表。
// 表外标签 = 不可呈现 → 计入 unsupported → 调用侧整块降级为 alt 文本。
bool content_tag_presentable_impl(const std::string& tag) {
    for (const char* k : kPresentationTags)
        if (tag == k) return true;
    if (content_op_glyph(tag)) return true;
    return content_structural(tag);
}

int count_unsupported(const MNode& n) {
    if (content_foreign_container(n.tag)) return 0;   // 外语内容：不判呈现
    const int u = content_tag_presentable_impl(n.tag) ? 0 : 1;
    int sum = u;
    for (const auto& c : n.ch) sum += count_unsupported(c);
    return sum;
}

}

// 对外暴露「这个标签能否呈现」的唯一判定（测试用它做反向自证：
// 语料里 unsupported 必须只由表外标签产生，把表外标签替换成表内后必须归零）。
bool content_tag_presentable(const std::string& tag) {
    return content_tag_presentable_impl(tag);
}

namespace {

// ---------- 排版结果缓存（进程级 LRU） ----------
// 键：内容哈希 + 根字号 + 行间/行内 + 度量标记。度量标记为 0（内置估算/身份未知）
// 时不缓存，避免把一本书的字体度量用到另一本上。
struct LayoutKey {
    std::uint64_t hash = 0;
    int root_fs = 0;
    bool display = false;
    std::uint64_t tag = 0;
    bool operator==(const LayoutKey& o) const {
        return hash == o.hash && root_fs == o.root_fs && display == o.display && tag == o.tag;
    }
};
struct LayoutKeyHash {
    std::size_t operator()(const LayoutKey& k) const {
        std::size_t h = std::hash<std::uint64_t>()(k.hash);
        h ^= std::hash<int>()(k.root_fs) << 1;
        h ^= std::hash<int>()(static_cast<int>(k.display)) << 2;
        h ^= std::hash<std::uint64_t>()(k.tag) << 3;
        return h;
    }
};

// 容量：一条 MathLayout 约 0.5~2 KB（图元 vector 占大头），1024 条约 1~2 MB，
// 足够覆盖 10~20 页公式密集页；超出按 LRU 淘汰最久未用的条目。
constexpr std::size_t kLayoutCacheCap = 1024;

struct LayoutCache {
    std::mutex mtx;
    std::unordered_map<LayoutKey, MathLayout, LayoutKeyHash> values;
    std::unordered_map<LayoutKey, std::list<LayoutKey>::iterator, LayoutKeyHash> order;
    std::list<LayoutKey> lru;          // front = 最近使用
    long hits = 0;
    long misses = 0;

    bool find(const LayoutKey& key, MathLayout& out) {
        std::lock_guard<std::mutex> lk(mtx);
        auto it = values.find(key);
        if (it == values.end()) { ++misses; return false; }
        auto oit = order.find(key);
        if (oit != order.end()) lru.splice(lru.begin(), lru, oit->second);
        out = it->second;              // 拷贝出锁：调用方拿到的指针不会因淘汰悬垂
        ++hits;
        return true;
    }

    void store(const LayoutKey& key, const MathLayout& value) {
        std::lock_guard<std::mutex> lk(mtx);
        if (values.find(key) == values.end() && values.size() >= kLayoutCacheCap) {
            while (!lru.empty()) {
                const LayoutKey victim = lru.back();
                lru.pop_back();
                order.erase(victim);
                values.erase(victim);
                break;                 // 一次淘汰一条即可
            }
        }
        auto it = order.find(key);
        if (it == order.end()) {
            lru.push_front(key);
            order.emplace(key, lru.begin());
        } else {
            lru.splice(lru.begin(), lru, it->second);
        }
        values[key] = value;
    }

    void clear() {
        std::lock_guard<std::mutex> lk(mtx);
        values.clear();
        order.clear();
        lru.clear();
        hits = 0;
        misses = 0;
    }
};

LayoutCache& layout_cache() {
    static LayoutCache c;
    return c;
}

std::uint64_t fnv1a(const std::string& s) {
    std::uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

} // namespace

LayoutCacheStats layout_cache_stats() {
    LayoutCache& c = layout_cache();
    std::lock_guard<std::mutex> lk(c.mtx);
    return LayoutCacheStats{c.hits, c.misses, static_cast<int>(c.values.size())};
}

void reset_layout_cache_stats() {
    LayoutCache& c = layout_cache();
    std::lock_guard<std::mutex> lk(c.mtx);
    c.hits = 0;
    c.misses = 0;
}

void clear_layout_cache() { layout_cache().clear(); }

MathLayout layout_mathml(const std::string& mathml, const TextMetrics* metrics, int root_fs,
                         bool display) {
    MathLayout out;
    if (mathml.empty()) return out;
    const int fs = root_fs > 0 ? root_fs : FS_MAIN;
    const std::uint64_t tag = metrics ? metrics->tag : 0;
    const LayoutKey cacheKey{fnv1a(mathml), fs, display, tag};
    if (tag != 0 && layout_cache().find(cacheKey, out)) return out;
    size_t i = 0;
    MNode root;
    root.tag = "math";
    MNode kids = parse_children(mathml, i, "math");
    root.ch = std::move(kids.ch);

    const TextMetrics* prevMetrics = t_metrics;
    t_metrics = metrics;
    const std::string prevVariant = t_inherited_variant;
    const bool prevDisplay = t_displaystyle;
    const std::uint32_t prevColor = t_color;
    t_inherited_variant.clear();
    t_displaystyle = display;
    t_color = 0;
    Box b = layout_seq(root.ch, fs);
    t_color = prevColor;
    t_displaystyle = prevDisplay;
    t_inherited_variant = prevVariant;
    t_metrics = prevMetrics;
    out.unsupported = count_unsupported(root);
    out.alt = collect_text(root);
    if (b.w <= 0 || b.h <= 0 || !b.content) {
        out.ok = false;
        if (tag != 0) layout_cache().store(cacheKey, out);
        return out;
    }
    out.width = b.w;
    out.height = b.h;
    out.baseline = b.base;
    out.ops = std::move(b.ops);
    out.ok = true;
    const bool cacheable = tag != 0;
    // 坐标归一化（单一来源）：嵌套 sup/underover/根号顶线会产生负坐标（相对盒原点），
    // 光栅与原生两条绘制路径都消费非负坐标。此处统一平移到非负并同步盒尺寸/基线，
    // 避免原生路径把上标/顶线画到元素盒外（悬空脱开）。
    // 文本图元按字形 ascent/descent 计入墨迹边界：仅用基线会让上标顶部越过盒顶、
    // 元素行高不足，从而与上一行重叠。
    auto op_text_w = [&](const MathOp& op) {
        if (metrics && metrics->width)
            return std::max(1, metrics->width(op.text, op.size, op.bold, op.italic));
        return std::max(1, glyph_width(op.text) * op.size / FS_MAIN);
    };
    auto op_asc_desc = [&](const MathOp& op, int& asc, int& desc) {
        if (metrics && metrics->ascent && metrics->descent) {
            asc = std::max(1, metrics->ascent(op.size, op.bold, op.italic));
            desc = std::max(1, metrics->descent(op.size, op.bold, op.italic));
        } else {
            asc = op.size + std::max(2, op.size / 6);
            desc = std::max(1, std::max(4, op.size / 3) - std::max(2, op.size / 6));
        }
    };
    int minX = 0, minY = 0, maxX = b.w, maxY = b.h;
    for (const auto& op : out.ops) {
        switch (op.kind) {
            case OpKind::Text: {
                int asc = 0, desc = 0;
                op_asc_desc(op, asc, desc);
                minX = std::min(minX, op.x);
                maxX = std::max(maxX, op.x + op_text_w(op));
                minY = std::min(minY, op.y - asc);
                maxY = std::max(maxY, op.y + desc);
                break;
            }
            case OpKind::HLine:
                minX = std::min(minX, std::min(op.x1, op.x2));
                minY = std::min(minY, std::min(op.y1, op.y2));
                maxX = std::max(maxX, std::max(op.x1, op.x2));
                maxY = std::max(maxY, std::max(op.y1, op.y2));
                break;
            case OpKind::Radical:
                minX = std::min(minX, op.x); minY = std::min(minY, op.y);
                maxX = std::max(maxX, op.x2); maxY = std::max(maxY, op.y2);
                break;
        }
    }
    if (minX != 0 || minY != 0) {
        for (auto& op : out.ops) {
            switch (op.kind) {
                case OpKind::Text: op.x -= minX; op.y -= minY; break;
                case OpKind::HLine:
                    op.x1 -= minX; op.y1 -= minY; op.x2 -= minX; op.y2 -= minY; break;
                case OpKind::Radical:
                    op.x -= minX; op.y -= minY; op.x2 -= minX; op.y2 -= minY; break;
            }
        }
    }
    out.width = std::max(b.w, maxX - minX);
    out.height = std::max(b.h, maxY - minY);
    out.baseline = b.base - minY;
    if (out.baseline > out.height) out.baseline = out.height;
    if (cacheable) layout_cache().store(cacheKey, out);
    return out;
}

// 剥掉「装饰层」子树：KaTeX 的 katex-html 是 aria-hidden 的纯排版 span 树，
// 语义与像素都在同容器的 katex-mathml（真 MathML）里 —— 后者由 rewrite_math 的
// 既有 MathML 管线栅格化。留着装饰层只会被当正文排出重复的乱码文字
// （真机 2026-12-22：公式渲染正确、右侧多出一份 `a+bc` 压着分数线，墨迹 3308 vs 对照 1826）。
std::string strip_katex_html(const std::string& html) {
    if (html.find("katex-html") == std::string::npos) return html;
    std::string out;
    out.reserve(html.size());
    size_t i = 0;
    while (i < html.size()) {
        const size_t open = html.find("<span", i);
        if (open == std::string::npos) { out.append(html, i, std::string::npos); break; }
        const size_t gt = html.find('>', open);
        if (gt == std::string::npos) { out.append(html, i, std::string::npos); break; }
        const std::string openTag = html.substr(open, gt - open + 1);
        const bool is_decor = openTag.find("class=\"") != std::string::npos &&
                              openTag.find("katex-html") != std::string::npos;
        if (!is_decor) {
            out.append(html, i, gt + 1 - i);
            i = gt + 1;
            continue;
        }
        out.append(html, i, open - i);   // 装饰层之前的正文
        // 按同层 span 深度找配对的 </span>：装饰层内部嵌套很深，正则做不到。
        int depth = 0;
        size_t j = open;
        size_t closeEnd = std::string::npos;
        while (j < html.size()) {
            const size_t nxtOpen = html.find("<span", j);
            const size_t nxtClose = html.find("</span", j);
            if (nxtClose == std::string::npos) break;
            const bool openFirst = (nxtOpen != std::string::npos && nxtOpen < nxtClose);
            if (openFirst) {
                ++depth;
                j = nxtOpen + 5;
                continue;
            }
            if (depth == 0) {
                const size_t cgt = html.find('>', nxtClose);
                closeEnd = (cgt == std::string::npos) ? html.size() : cgt + 1;
                break;
            }
            --depth;
            j = nxtClose + 6;
        }
        if (closeEnd == std::string::npos) {   // 结构异常：整段保留，宁可多一层也不吞正文
            out.append(html, open, std::string::npos);
            break;
        }
        i = closeEnd;
    }
    return out;
}

std::string rewrite_mathjax_scripts(const std::string& html, const char* source_label) {
    // JS 引擎退役后，MathJax 的 <script type="math/tex">（含 ; mode=display 变体）
    // 没有任何渲染路径：留在文档里等于白屏。改写成可见的 TeX 源码 span，保证
    // 「不空白、不崩」，读者至少能看到原始公式源码。
    std::string out;
    out.reserve(html.size());
    size_t i = 0;
    while (i < html.size()) {
        const size_t open = html.find("<script", i);
        if (open == std::string::npos) { out.append(html, i, std::string::npos); break; }
        out.append(html, i, open - i);
        const size_t gt = html.find('>', open);
        const size_t close = (gt == std::string::npos) ? std::string::npos
                                                       : html.find("</script>", gt);
        if (gt == std::string::npos || close == std::string::npos) {
            out.append(html, open, std::string::npos);
            break;
        }
        constexpr size_t kCloseLen = 9;   // "</script>"
        const std::string openTag = lower_tag(html.substr(open, gt - open + 1));
        const bool isTex = openTag.find("type=\"math/tex") != std::string::npos ||
                           openTag.find("type='math/tex") != std::string::npos ||
                           openTag.find("type=\"math/mml") != std::string::npos;
        if (!isTex) {
            out.append(html, open, close + kCloseLen - open);
            i = close + kCloseLen;
            continue;
        }
        std::string body = html.substr(gt + 1, close - gt - 1);
        const size_t first = body.find_first_not_of(" \t\r\n");
        const size_t last = body.find_last_not_of(" \t\r\n");
        body = (first == std::string::npos) ? std::string()
                                            : body.substr(first, last - first + 1);
        if (body.empty()) body = "[math]";
        // 给读者一个「这是公式源码、不是排版坏了」的视觉标识：等宽 + 浅底 + 左侧色条。
        // 样式写成行内，避免依赖书自带的 CSS（老书往往没有这些 class）。
        out += "<span class=\"math-tex-source\" style=\"font-family:monospace;";
        out += "font-size:0.92em;background:#f4f4f4;border-left:3px solid #bbb;";
        out += "padding:0 2px;margin:0 1px;\">";
        if (source_label && *source_label) {
            out += "<span class=\"math-tex-label\" style=\"font-style:italic;";
            out += "font-size:0.85em;color:#777;margin-right:0.4em;\">";
            out += source_label;
            out += "</span>";
        }
        for (char c : body) {
            switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '\n': out += "<br/>"; break;
            default: out.push_back(c);
            }
        }
        out += "</span>";
        i = close + kCloseLen;
    }
    return out;
}

namespace {

// 替代文本的「按可用宽度截断」：1 个全角/CJK 字 ≈ 1em，1 个半角 ≈ 0.5em，
// 预算 kAltEmBudget em（18px 正文下约两行多）。超预算的截断并以省略号收尾——
// 替代文本可能很长，不许把行/卡片撑破（Captain 2026-12-22 约束①）。
constexpr double kAltEmBudget = 40.0;

std::string truncate_alt_em(const std::string& s, double budget) {
    std::string out;
    double used = 0.0;
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        size_t len = 1;
        if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        if (i + len > s.size()) break;
        std::uint32_t cp = 0;
        if (!utf8_single_cp(s.substr(i, len), cp)) break;
        const double w = (cp >= 0x2E80u) ? 1.0 : 0.5;   // CJK/全角 ≈ 1em，拉丁 ≈ 0.5em
        if (used + w > budget) {
            out += "\xE2\x80\xA6";                   // … U+2026
            return out;
        }
        out.append(s, i, len);
        used += w;
        i += len;
    }
    return out;
}

// <annotation>（不含 annotation-xml：那里可能是整棵 HTML/SVG）的文本：语义层里作者给的
// 另一种写法，通常是 TeX 或纯文本，作为降级替代文本比 token 拼接更忠于原文。
std::string annotation_text(const std::string& block) {
    size_t i = 0;
    while ((i = block.find("<annotation", i)) != std::string::npos) {
        const size_t after = i + std::strlen("<annotation");
        const bool is_xml = block.compare(after, 4, "-xml") == 0;
        const size_t gt = block.find('>', after);
        if (gt == std::string::npos) return std::string();
        if (is_xml) { i = gt + 1; continue; }
        const size_t close = block.find("</annotation", gt);
        if (close == std::string::npos) return std::string();
        std::string raw = block.substr(gt + 1, close - gt - 1);
        std::string txt;                       // 去标签 + 折叠空白
        bool in_tag = false;
        bool space = false;
        for (char ch : raw) {
            if (ch == '<') { in_tag = true; continue; }
            if (ch == '>') { in_tag = false; continue; }
            if (in_tag) continue;
            const bool ws = (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n');
            if (ws) { space = true; continue; }
            if (space && !txt.empty()) txt += ' ';
            space = false;
            txt += ch;
        }
        if (!txt.empty()) return decode_entities(txt);
        i = gt + 1;
    }
    return std::string();
}

} // namespace

MathRewriteResult rewrite_math(const std::string& html, const RasterFn& raster) {
    MathRewriteResult r;
    r.html = strip_katex_html(html);

    std::string out;
    size_t from = 0;
    size_t o = 0, open_end = 0, close_end = 0;
    while (find_math_block(r.html, from, o, open_end, close_end)) {
        out.append(r.html, from, o - from);   // 保留 <math> 之前的全部前文
        std::string block = r.html.substr(open_end, close_end - open_end - std::strlen("</math>"));
        ++r.stats.mathml_blocks;

        // 外层 <math ...> 属性：display="block" → 块级居中包装（行内保持 <img>）。
        bool is_block = false;
        std::string alttext;
        {
            const std::string open_tag = r.html.substr(o, open_end - o);
            const size_t sp = open_tag.find_first_of(" \t\r\n");
            if (sp != std::string::npos) {
                std::vector<std::pair<std::string, std::string>> attrs;
                parse_attrs(open_tag, sp, open_tag.size() - 1, attrs);   // 末字符 '>'
                for (const auto& kv : attrs) {
                    if (kv.first == "display" && lower_tag(kv.second) == "block") is_block = true;
                    // Core §2.1.1：alttext 是作者写的替代文本（规范说它「无可观察行为」，
                    // 但阅读器正好该在降级时用它——比 token 拼接更忠于原文）。
                    if (kv.first == "alttext") alttext = kv.second;
                }
            }
        }
        MathLayout layout = layout_mathml(block);
        // 替代文本优先级（Captain 2026-12-22 约束②）：annotation 文本 > alttext > 引擎拼的
        // token 串，**同一条路径**，不是两套分支；随后统一按 em 预算截断加省略号。
        const std::string ann = annotation_text(block);
        if (!ann.empty())
            layout.alt = ann;
        else if (!alttext.empty())
            layout.alt = alttext;
        layout.alt = truncate_alt_em(layout.alt, kAltEmBudget);
        std::string uri;
        // 超子集结构即使能排版也可能语义错误：按 alt 文本降级，不伪图。
        const bool rendered =
            layout.ok && layout.unsupported == 0 && raster && raster(layout, uri);
        const std::string open_wrap = is_block
            ? "<div class=\"sr-math-block\" style=\"display:block;text-align:center;margin:0.8em 0\">"
            : std::string();
        const std::string close_wrap = is_block ? "</div>" : std::string();
        if (rendered) {
            const int iw = layout.width + 2 * kRasterPad;
            const int ih = layout.height + 2 * kRasterPad;
            out += open_wrap + "<img class=\"sr-math\" width=\"" + std::to_string(iw) +
                   "\" height=\"" + std::to_string(ih) + "\" alt=\"" + xml_escape(layout.alt) +
                   "\" src=\"" + uri + "\"/>" + close_wrap;
            ++r.stats.rendered;
        } else {
            out += open_wrap + "<span class=\"sr-math-fallback\">" + xml_escape(layout.alt) +
                   "</span>" + close_wrap;
            ++r.stats.fallback_text;
        }
        from = close_end;
    }
    out.append(r.html, from, r.html.size() - from);
    r.html = std::move(out);
    return r;
}

namespace {
// 大小写不敏感定位 `<svg` 开标签（后随空白/`>`/`/`）与 `</svg>` 闭标签。
// `<name` 或 `<prefix:name`（大小写不敏感，标签后必须是分隔符）——
// Kobo/Adept 封面写 `<svg:image xlink:href=相对路径>`，只认无前缀写法会整块漏掉。
bool tag_head_at(const std::string& s, size_t p, const char* prefix, const char* name) {
    auto word = [&](size_t at, const char* w) {
        const size_t n = std::strlen(w);
        if (at + n > s.size()) return false;
        for (size_t k = 0; k < n; ++k) {
            if (std::tolower(static_cast<unsigned char>(s[at + k])) != w[k]) return false;
        }
        return true;
    };
    // 先试带前缀写法（"svg:" + name）：前缀与标签名可能同词（svg:svg），
    // 若先匹配无前缀形式会停在 ':' 上被判否，永远走不到分支。
    const size_t prefix_len = std::strlen(prefix);
    const size_t name_len = std::strlen(name);
    size_t after = 0;
    if (word(p, prefix) && p + prefix_len < s.size() && s[p + prefix_len] == ':' &&
        word(p + prefix_len + 1, name)) {
        after = p + prefix_len + 1 + name_len;
    } else if (word(p, name)) {
        after = p + name_len;
    } else {
        return false;
    }
    if (after >= s.size()) return true;
    const char nxt = s[after];
    return nxt == ' ' || nxt == '\t' || nxt == '\r' || nxt == '\n' || nxt == '/' || nxt == '>';
}

// `<svg` / `<svg:svg`、`</svg>` / `</svg:svg>` 都要认：Kobo/Adept 的封面章用
// 带命名空间前缀的写法，只认无前缀写法会让整块内联 SVG 既不内联图片、也不被光栅。
size_t find_svg_open(const std::string& html, size_t from) {
    for (size_t i = from; i + 4 <= html.size(); ++i) {
        if (html[i] == '<' && tag_head_at(html, i + 1, "svg", "svg")) return i;
    }
    return std::string::npos;
}
size_t find_svg_close(const std::string& html, size_t from) {
    for (size_t i = from; i + 6 <= html.size(); ++i) {
        if (html[i] == '<' && html[i + 1] == '/' && tag_head_at(html, i + 2, "svg", "svg")) {
            const size_t gt = html.find('>', i);
            if (gt != std::string::npos) return i;
        }
    }
    return std::string::npos;
}
} // namespace

SvgRewriteResult rewrite_svg(const std::string& html, const SvgRasterFn& raster) {
    SvgRewriteResult r;
    r.html = html;

    std::string out;
    size_t from = 0;
    while (true) {
        const size_t o = find_svg_open(r.html, from);
        if (o == std::string::npos) break;
        const size_t open_end = r.html.find('>', o);
        if (open_end == std::string::npos) break;
        const size_t c = find_svg_close(r.html, open_end + 1);
        if (c == std::string::npos) break;
        // 闭标签长度不固定（</svg> 6 字节 / </svg:svg> 10 字节），按 '>' 定位结尾
        const size_t close_gt = r.html.find('>', c);
        if (close_gt == std::string::npos) break;
        const size_t close_end = close_gt + 1;

        out.append(r.html, from, o - from);
        const std::string block = r.html.substr(o, close_end - o);
        ++r.stats.svg_blocks;

        std::string uri;
        const bool rendered = raster && raster(block, uri);
        if (rendered) {
            out += "<img class=\"sr-svg\" src=\"" + uri + "\"/>";
            ++r.stats.rendered;
        } else {
            out += block;   // 后端不可用：保留原始内联标记降级，不伪造图形
            ++r.stats.fallback;
        }
        from = close_end;
    }
    out.append(r.html, from, r.html.size() - from);
    r.html = std::move(out);
    return r;
}

namespace {

// 只有相对包内路径需要内联：data:/http(s)/file/协议相对/绝对路径/盘符路径跳过。
bool href_needs_inline(const std::string& href) {
    if (href.empty()) return false;
    const std::string low = lower_tag(href);
    if (low.compare(0, 5, "data:") == 0) return false;
    if (low.compare(0, 7, "http://") == 0 || low.compare(0, 8, "https://") == 0 ||
        low.compare(0, 5, "file:") == 0 || low.compare(0, 7, "mailto:") == 0 ||
        low.compare(0, 11, "javascript:") == 0 || low.compare(0, 5, "blob:") == 0) return false;
    if (href.compare(0, 2, "//") == 0) return false;
    if (href.front() == '/' || href.front() == '\\') return false;
    if (href.size() >= 2 && std::isalpha(static_cast<unsigned char>(href[0])) && href[1] == ':')
        return false;
    return true;
}

std::string svg_image_mime(const std::string& href) {
    std::string low = lower_tag(href);
    const size_t q = low.find_first_of("?#");
    if (q != std::string::npos) low.resize(q);
    auto ends = [&](const char* suf) {
        const size_t n = std::strlen(suf);
        return low.size() >= n && low.compare(low.size() - n, n, suf) == 0;
    };
    if (ends(".jpg") || ends(".jpeg")) return "image/jpeg";
    if (ends(".gif"))  return "image/gif";
    if (ends(".svg"))  return "image/svg+xml";
    if (ends(".webp")) return "image/webp";
    if (ends(".bmp"))  return "image/bmp";
    if (ends(".ico"))  return "image/x-icon";
    if (ends(".tif") || ends(".tiff")) return "image/tiff";
    return "image/png";
}

// 扩展名缺失/写错时按魔数嗅探，保证 lunasvg 能识别图像格式。
std::string sniff_image_mime(const std::vector<uint8_t>& b) {
    if (b.size() >= 8 && b[0] == 0x89 && b[1] == 'P' && b[2] == 'N' && b[3] == 'G')
        return "image/png";
    if (b.size() >= 3 && b[0] == 0xFF && b[1] == 0xD8 && b[2] == 0xFF)
        return "image/jpeg";
    if (b.size() >= 4 && b[0] == 'G' && b[1] == 'I' && b[2] == 'F' && b[3] == '8')
        return "image/gif";
    if (b.size() >= 12 && b[0] == 'R' && b[1] == 'I' && b[2] == 'F' && b[3] == 'F' &&
        b[8] == 'W' && b[9] == 'E' && b[10] == 'B' && b[11] == 'P')
        return "image/webp";
    if (b.size() >= 2 && b[0] == 'B' && b[1] == 'M') return "image/bmp";
    return {};
}

bool is_image_open_tag(const std::string& s, size_t p) {
    if (p + 6 > s.size() || s[p] != '<' || s[p + 1] == '/' ||
        s[p + 1] == '!' || s[p + 1] == '?') return false;
    return tag_head_at(s, p + 1, "svg", "image");
}

// 单个 SVG 块：仅改 <image> 开标签的 href / xlink:href，其他标签与文本零改动。
std::string inline_images_in_block(const std::string& block, const SvgImageBytesFn& resolver) {
    struct Replacement { size_t begin, end; std::string text; };
    std::string out;
    size_t from = 0;
    for (size_t p = 0; p + 1 < block.size(); ++p) {
        if (block[p] != '<' || !is_image_open_tag(block, p)) continue;
        const size_t gt = block.find('>', p);
        if (gt == std::string::npos) break;
        std::string tag = block.substr(p, gt - p + 1);

        std::vector<Replacement> reps;
        size_t i = 1;   // 跳过标签名本身（<image / <svg:image 长度不同，按字符类别扫）
        while (i < tag.size() && (std::isalnum(static_cast<unsigned char>(tag[i])) ||
                                  tag[i] == ':' || tag[i] == '_' || tag[i] == '-')) ++i;
        while (i < tag.size()) {
            while (i < tag.size() &&
                   (std::isspace(static_cast<unsigned char>(tag[i])) || tag[i] == '/')) ++i;
            if (i >= tag.size() || tag[i] == '>') break;
            const size_t ns = i;
            while (i < tag.size() &&
                   (std::isalnum(static_cast<unsigned char>(tag[i])) ||
                    tag[i] == '_' || tag[i] == '-' || tag[i] == ':')) ++i;
            if (i == ns) { ++i; continue; }
            const std::string name = lower_tag(tag.substr(ns, i - ns));
            size_t j = i;
            while (j < tag.size() && std::isspace(static_cast<unsigned char>(tag[j]))) ++j;
            if (j >= tag.size() || tag[j] != '=') continue;   // 无值属性，跳过
            ++j;
            while (j < tag.size() && std::isspace(static_cast<unsigned char>(tag[j]))) ++j;
            if (j >= tag.size() || (tag[j] != '"' && tag[j] != '\'')) continue;
            const char quote = tag[j++];
            const size_t vs = j;
            while (j < tag.size() && tag[j] != quote) ++j;
            if (j >= tag.size()) break;
            if (name == "href" || name == "xlink:href") {
                const std::string href = tag.substr(vs, j - vs);
                if (href_needs_inline(href)) {
                    std::vector<uint8_t> bytes;
                    if (resolver(href, bytes) && !bytes.empty()) {
                        std::string mime = sniff_image_mime(bytes);
                        if (mime.empty()) mime = svg_image_mime(href);
                        const std::string payload(bytes.begin(), bytes.end());
                        reps.push_back({ vs, j, "data:" + mime + ";base64," + b64_encode(payload) });
                    }
                }
            }
            i = j + 1;
        }
        for (auto it = reps.rbegin(); it != reps.rend(); ++it)
            tag.replace(it->begin, it->end - it->begin, it->text);
        out.append(block, from, p - from);
        out += tag;
        from = gt + 1;
        p = gt;
    }
    out.append(block, from, block.size() - from);
    return out;
}

} // namespace

std::string inline_svg_external_images(const std::string& html, const SvgImageBytesFn& resolver) {
    if (!resolver || html.empty()) return html;
    std::string out;
    size_t from = 0;
    while (true) {
        const size_t o = find_svg_open(html, from);
        if (o == std::string::npos) break;
        const size_t open_end = html.find('>', o);
        if (open_end == std::string::npos) break;
        const size_t c = find_svg_close(html, open_end + 1);
        if (c == std::string::npos) break;
        // 闭标签长度不固定（</svg> / </svg:svg>），按 '>' 定位块尾
        const size_t close_gt = html.find('>', c);
        if (close_gt == std::string::npos) break;
        const size_t close_end = close_gt + 1;
        out.append(html, from, o - from);
        out += inline_images_in_block(html.substr(o, close_end - o), resolver);
        from = close_end;
    }
    out.append(html, from, html.size() - from);
    return out;
}

std::vector<std::uint8_t> b64_decode(const std::string& in) {
    static int T[256];
    static bool T_init = false;
    if (!T_init) {
        std::fill(std::begin(T), std::end(T), -1);
        const char* S =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; ++i) T[static_cast<unsigned char>(S[i])] = i;
        T_init = true;
    }
    std::vector<std::uint8_t> out;
    uint32_t v = 0;
    int bits = 0;
    for (char c : in) {
        if (c == '=' || std::isspace(static_cast<unsigned char>(c))) continue;
        int d = T[static_cast<unsigned char>(c)];
        if (d < 0) continue;
        v = (v << 6) | static_cast<uint32_t>(d);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<std::uint8_t>((v >> bits) & 0xFF));
        }
    }
    return out;
}

bool decode_data_uri(const std::string& url, std::vector<std::uint8_t>& out) {
    const std::string prefix = "data:";
    if (url.compare(0, prefix.size(), prefix) != 0) return false;
    // RFC 2397：data:[<mediatype>][;base64],<data>。逗号前是元数据、逗号后是载荷，
    // 元数据里可能没有任何参数（`data:,abc`），也可能带 `;utf8,` / `;charset=utf-8,`。
    const size_t comma = url.find(',', prefix.size());
    if (comma == std::string::npos) return false;
    const std::string meta    = url.substr(prefix.size(), comma - prefix.size());
    const std::string payload = url.substr(comma + 1);
    if (meta.find(";base64") != std::string::npos) {
        out = b64_decode(payload);
        return !out.empty();
    }
    // 非 base64：按百分号转义解码。SVG 的 `data:image/svg+xml;utf8,<svg .../>` 走这条，
    // 内容就是 UTF-8 明文（`%23`/`%3C` 等转义按字节还原，其余字节原样保留）。
    out.clear();
    out.reserve(payload.size());
    const auto hexval = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < payload.size(); ++i) {
        const char c = payload[i];
        if (c == '%' && i + 2 < payload.size()) {
            const int hi = hexval(payload[i + 1]);
            const int lo = hexval(payload[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<std::uint8_t>(hi * 16 + lo));
                i += 2;
                continue;
            }
        }
        out.push_back(static_cast<std::uint8_t>(c));
    }
    return !out.empty();
}

} // namespace srmath
