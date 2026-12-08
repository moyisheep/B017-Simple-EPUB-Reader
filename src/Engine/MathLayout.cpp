// MathLayout.cpp —— 见 MathLayout.h。零平台 / 零后端依赖。
#include "MathLayout.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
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
    std::string o;
    o.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&': o += "&amp;"; break;
            case '<': o += "&lt;"; break;
            case '>': o += "&gt;"; break;
            case '"': o += "&quot;"; break;
            default: o.push_back(c);
        }
    }
    return o;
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
    tag = lower_tag(s.substr(start, j - start));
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

std::string collect_text(const MNode& n) {
    if (n.tag == "#text") return n.text;
    std::string out;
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

int utf8_cp_count(const std::string& s) {
    int n = 0;
    for (unsigned char c : s) if ((c & 0xC0) != 0x80) ++n;
    return n;
}

// mathvariant → 粗/斜（近似映射；非实体字形以仿真粗/斜代替）。
void text_style(const MNode& n, bool default_italic, bool& bold, bool& italic) {
    bold = false;
    italic = default_italic;
    const std::string mv = attr_val(n, "mathvariant");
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

Box layout_text(const MNode& n, int fs, bool default_italic) {
    Box b;
    bool bold = false, italic = false;
    text_style(n, default_italic, bold, italic);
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
    op.text = n.text;
    b.ops.push_back(std::move(op));
    return b;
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
    b.base = maxBase;
    // 可伸展围栏（MathML 中 <mo> 括号/竖线默认 stretchy）：行内有高盒（分式、根号、
    // 矩阵）时按内容高度放大字号，使其覆盖整行；stretchy="false" 保持原样。
    int rowH = 0;
    for (const auto& cb : boxes) rowH = std::max(rowH, (maxBase - cb.base) + cb.h);
    for (size_t k = 0; k < boxes.size(); ++k) {
        const MNode& node = ch[k];
        if (node.tag != "mo" || utf8_cp_count(node.text) != 1) continue;
        const std::string* st = find_attr(node, "stretchy");
        if (st && lower_tag(*st) == "false") continue;
        if (!is_stretch_delim_char(node.text)) continue;
        int contentH = 0;
        for (size_t j = 0; j < boxes.size(); ++j)
            if (j != k) contentH = std::max(contentH, (maxBase - boxes[j].base) + boxes[j].h);
        if (contentH <= fs * 3 / 2) continue;
        Box d;
        d.base = maxBase;
        d.h = std::max(rowH, contentH);
        d.content = true;
        // 竖线（|、‖）等比放大字形会变成粗黑条：直接画细线（与 TeX 大竖线一致）。
        if (node.text == "|" || node.text == "\xE2\x80\x96") {
            const bool dbl = node.text.size() > 1;
            d.w = dbl ? 6 : 4;
            auto add_bar = [&](int x) {
                MathOp ln;
                ln.kind = OpKind::HLine;
                ln.x1 = x; ln.y1 = 0; ln.x2 = x; ln.y2 = d.h - 1;
                d.ops.push_back(std::move(ln));
            };
            add_bar(1);
            if (dbl) add_bar(4);
            boxes[k] = std::move(d);
            continue;
        }
        const int S = std::max(fs, contentH);
        // 伸展字形的宽度远小于等比字号（大括号在 TeX 中是窄长条）：0.2S+2 近似。
        d.w = std::max(5, S / 5 + 2);
        MathOp op;
        op.kind = OpKind::Text;
        op.x = 0;
        // 字形墨迹约在 [0.03S, 1.03S]（ascent≈0.75S / descent≈0.25S），基线取 0.78S
        // 使视觉上下居中于行内容。
        op.y = static_cast<int>(std::lround(static_cast<double>(S) * 0.78));
        op.size = S;
        op.text = node.text;
        d.ops.push_back(std::move(op));
        boxes[k] = std::move(d);
    }
    int x = 0;
    for (auto& cb : boxes) {
        const int dy = maxBase - cb.base;
        translate(cb, x, dy);
        b.h = std::max(b.h, dy + cb.h);
        b.content = b.content || cb.content;
        for (auto& op : cb.ops) b.ops.push_back(std::move(op));
        x += cb.w + GAP;
    }
    b.w = x - GAP;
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

int bar_thickness(const MNode& n) {
    const std::string v = lower_tag(attr_val(n, "linethickness", "1"));
    if (v == "thin") return 1;
    if (v == "medium") return 2;
    if (v == "thick") return 4;
    if (v == "0" || v == "0px" || v == "0em") return 0;
    return std::clamp(parse_len_px(v, FS_MAIN, 1, 1), 0, 8);
}

Box layout_frac(const MNode& n, int fs) {
    Box b;
    Box num = n.ch.size() > 0 ? layout(n.ch[0], fs) : Box{};
    Box den = n.ch.size() > 1 ? layout(n.ch[1], fs) : Box{};
    const int thick = bar_thickness(n);
    const int extra = std::max(0, thick - 1);
    b.w = std::max(num.w, den.w) + PAD;
    const int bar_y = num.h + GAP;
    b.h = num.h + GAP + den.h + extra;
    // MathML：分式基线在分数线（轴）上，而不是分母基线。若取分母基线，嵌套连分式
    // 每层基线累加（1/(a1+1/(a2+…))），行内 a_i+ 会被全部压到整塔底部而错位。
    b.base = bar_y;
    translate(num, (b.w - num.w) / 2, 0);
    translate(den, (b.w - den.w) / 2, num.h + GAP + extra);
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
    const int rise = std::max(4, fs * 2 / 5);
    const int drop = std::max(3, fs / 3);
    b.w = base.w + script.w;
    b.base = base.base;
    if (sup) {
        b.h = std::max(base.h, rise + script.h);
        translate(script, base.w, base.base - rise - script.base);
    } else {
        b.h = std::max(base.h, base.base + drop + (script.h - script.base));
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
    const int rise = std::max(4, fs * 2 / 5);
    const int drop = std::max(3, fs / 3);
    b.w = base.w + std::max(sub.w, sup.w);
    b.h = std::max(base.h, base.base + drop + (sub.h - sub.base));
    b.base = base.base;
    translate(sup, base.w, base.base - rise - sup.base);
    translate(sub, base.w, base.base + drop - sub.base);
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
    const int rw = std::max(18, fs + 6);
    b.w = rad.w + rw;
    b.h = rad.h + 8;
    b.base = rad.base + 6;
    b.content = rad.content;
    MathOp radical;
    radical.kind = OpKind::Radical;
    radical.x = 0; radical.y = 4;
    radical.x2 = b.w; radical.y2 = b.h;
    radical.size = rw;   // 根号字形预留宽（顶线自此右缘起画）
    b.ops.push_back(std::move(radical));
    translate(rad, rw - 4, 6);
    for (auto& op : rad.ops) b.ops.push_back(std::move(op));
    return b;
}

// mroot：根指数排在被开方体右上、根号顶线之上。
Box layout_root(const MNode& n, int fs) {
    Box b;
    Box rad = n.ch.size() > 0 ? layout(n.ch[0], fs) : Box{};
    Box idx = n.ch.size() > 1 ? layout(n.ch[1], scaled(fs, 0.7)) : Box{};
    const int rw = std::max(18, fs + 6);
    b.w = std::max(rad.w + rw, rw + idx.w);
    b.h = std::max(rad.h + 8, idx.h + 6);
    b.base = rad.base + 6;
    b.content = rad.content || idx.content;
    MathOp radical;
    radical.kind = OpKind::Radical;
    radical.x = 0; radical.y = 4;
    radical.x2 = rw + rad.w; radical.y2 = b.h;
    radical.size = rw;   // 与 msqrt 一致：画家按预留头部宽限幅钩子字形
    b.ops.push_back(std::move(radical));
    translate(rad, rw - 4, 6);
    translate(idx, b.w - idx.w, 0);
    for (auto& op : rad.ops) b.ops.push_back(std::move(op));
    for (auto& op : idx.ops) b.ops.push_back(std::move(op));
    return b;
}

Box layout_underover(const MNode& n, int fs) {
    Box b;
    Box op = n.ch.size() > 0 ? layout(n.ch[0], fs) : Box{};
    // 上下限类（∑/∏ 的 limits）按 TeX 口径用小一号字排版。
    Box under = n.ch.size() > 1 ? layout(n.ch[1], scaled(fs, 0.7)) : Box{};
    Box over = n.ch.size() > 2 ? layout(n.ch[2], scaled(fs, 0.7)) : Box{};
    const int gap = std::max(1, fs / 9);
    b.w = std::max({op.w, under.w, over.w}) + PAD;
    b.h = over.h + gap + op.h + gap + under.h;
    b.base = over.h + gap + op.base;
    b.content = op.content || under.content || over.content;
    translate(over, (b.w - over.w) / 2, 0);
    translate(op, (b.w - op.w) / 2, over.h + gap);
    translate(under, (b.w - under.w) / 2, over.h + gap + op.h + gap);
    for (auto& x : {&over, &op, &under})
        for (auto& op2 : x->ops) b.ops.push_back(std::move(op2));
    return b;
}

Box layout_over(const MNode& n, int fs) {
    Box b;
    Box op = n.ch.size() > 0 ? layout(n.ch[0], fs) : Box{};
    Box over = n.ch.size() > 1 ? layout(n.ch[1], fs) : Box{};
    const int gap = std::max(1, fs / 9);
    // accent（mover 单字符上划线/帽号）：over 盒含整行 ascent+descent，但 ¯/^ 等
    // 字形墨迹只占基线上方几 px，descent 空白会把上划线推离主体。压缩 over 的
    // 下行空白，使墨迹底贴近 op 顶。
    int overTrim = 0;
    if (n.ch.size() > 1 && n.ch[1].ch.empty() &&
        utf8_cp_count(n.ch[1].text) <= 1)
        overTrim = std::max(0, (over.h - over.base) - 2);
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
    Box b;
    Box op = n.ch.size() > 0 ? layout(n.ch[0], fs) : Box{};
    Box under = n.ch.size() > 1 ? layout(n.ch[1], scaled(fs, 0.7)) : Box{};
    const int gap = std::max(1, fs / 9);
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

Box layout_style(const MNode& n, int fs) {
    int nfs = fs;
    const std::string sl = attr_val(n, "scriptlevel");
    if (!sl.empty()) {
        if (sl[0] == '+' || sl[0] == '-') {
            const int delta = std::atoi(sl.c_str());
            const double f = std::pow(0.7, std::abs(delta));
            nfs = delta >= 0 ? scaled(fs, f)
                             : std::min(FS_MAIN * 2, scaled(fs, 1.0 / f));
        } else {
            const int lvl = std::max(0, std::atoi(sl.c_str()));
            nfs = scaled(fs, std::pow(0.7, lvl));
        }
    }
    return layout_seq(n.ch, nfs);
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
        b.ops.push_back(std::move(op));
    };
    for (const auto& t : toks) {
        if (t == "box" || t == "roundedbox" || t == "circle" || t == "longdiv") {
            add_line(0, 0, b.w, 0);
            add_line(b.w, 0, b.w, b.h);
            add_line(b.w, b.h, 0, b.h);
            add_line(0, b.h, 0, 0);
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
    for (const auto& p : pre) preW += p.w + GAP;
    for (const auto& p : post) postW += p.w + GAP;
    if (!pre.empty()) preW -= GAP;
    if (!post.empty()) postW -= GAP;
    for (const auto& p : pre) maxBottom = std::max(maxBottom, p.bottom);
    for (const auto& p : post) maxBottom = std::max(maxBottom, p.bottom);

    Box b;
    b.w = preW + base.w + postW;
    b.h = std::max(base.h, base.base + drop + maxBottom);
    b.base = base.base;
    b.content = base.content || !pre.empty() || !post.empty();
    translate(base, preW, 0);
    for (auto& op : base.ops) b.ops.push_back(std::move(op));

    int x = preW + base.w;
    for (const auto& p : post) {
        Box sup = p.sup, sub = p.sub;
        translate(sup, x, -rise - sup.base);
        translate(sub, x, base.base + drop - sub.base);
        for (auto& op : sup.ops) b.ops.push_back(std::move(op));
        for (auto& op : sub.ops) b.ops.push_back(std::move(op));
        x += p.w + GAP;
    }
    int px = 0;
    for (const auto& p : pre) {
        Box sup = p.sup, sub = p.sub;
        translate(sup, px, -rise - sup.base);
        translate(sub, px, base.base + drop - sub.base);
        for (auto& op : sup.ops) b.ops.push_back(std::move(op));
        for (auto& op : sub.ops) b.ops.push_back(std::move(op));
        px += p.w + GAP;
    }
    return b;
}

Box layout_semantics(const MNode& n, int fs) {
    for (const auto& c : n.ch) {
        if (c.tag == "annotation" || c.tag == "annotation-xml") continue;
        return layout(c, fs);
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
    if (t == "mi") return layout_text(n, fs, utf8_cp_count(n.text) <= 1);
    if (t == "mn" || t == "mo" || t == "mtext" || t == "ms")
        return layout_text(n, fs, false);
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
    // 未识别标签：退化为子序列文本（计数由上层 layout_mathml 累加）。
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

// 统计子树内不被识别的标签数（超子集整段降级为 alt 文本）。
int count_unsupported(const MNode& n) {
    static const char* known[] = {
        "#text", "mrow", "math", "mfrac", "msqrt", "mroot", "msup", "msub", "msubsup",
        "munder", "mover", "munderover", "mtable", "mtr", "mtd", "mi", "mn", "mo",
        "mtext", "mfenced", "mspace", "mstyle", "mphantom", "mpadded", "menclose",
        "mmultiscripts", "mprescripts", "none", "semantics", "annotation",
        "annotation-xml", "maction", "merror", "ms", "maligngroup", "malignmark",
        // MathML3 §3.5/§3.6：带标签行 + 初等数学（竖式/长除/进位）
        "mlabeledtr", "mstack", "mlongdiv", "msline", "msrow", "msgroup",
        "mscarries", "mscarry",
        // Content MathML（W3C 测试页 286 块）：按文本/子序列降级为可读内容，
        // 不伪图；presentation 子集已全支持。svg 为 annotation-xml 内嵌图。
        "abs", "and", "apply", "approx", "arcsin", "arcsinh", "arg", "bind", "bvar",
        "card", "cartesianproduct", "ceiling", "cerror", "ci", "cn", "codomain",
        "complexes", "compose", "condition", "conjugate", "cos", "cs", "csymbol",
        "curl", "degree", "determinant", "diff", "divergence", "divide", "domain",
        "domainofapplication", "emptyset", "eq", "equivalent", "eulergamma", "exists",
        "exp", "exponentiale", "factorial", "factorof", "false", "floor", "forall",
        "gcd", "geq", "grad", "gt", "ident", "image", "imaginary", "imaginaryi",
        "implies", "in", "infinity", "input", "int", "integers", "intersect",
        "interval", "inverse", "lambda", "laplacian", "lcm", "leq", "limit", "list",
        "ln", "log", "logbase", "lowlimit", "lt", "matrix", "matrixrow", "max",
        "mean", "median", "min", "minus", "mode", "moment", "momentabout",
        "naturalnumbers", "neq", "not", "notanumber", "notin", "notprsubset",
        "notsubset", "or", "otherwise", "outerproduct", "partialdiff", "path", "pi",
        "piece", "piecewise", "plus", "power", "primes", "product", "prsubset",
        "quotient", "rationals", "real", "reals", "rect", "rem", "root",
        "scalarproduct", "sdev", "selector", "sep", "set", "setdiff", "share",
        "sin", "sinh", "subset", "sum", "svg", "tendsto", "times", "transpose",
        "true", "union", "uplimit", "variance", "vector", "vectorproduct", "xor"
    };
    bool is_known = false;
    for (const char* k : known) if (n.tag == k) { is_known = true; break; }
    int u = is_known ? 0 : 1;
    for (const auto& c : n.ch) u += count_unsupported(c);
    return u;
}

} // namespace

MathLayout layout_mathml(const std::string& mathml, const TextMetrics* metrics, int root_fs) {
    MathLayout out;
    if (mathml.empty()) return out;
    size_t i = 0;
    MNode root;
    root.tag = "math";
    MNode kids = parse_children(mathml, i, "math");
    root.ch = std::move(kids.ch);

    const TextMetrics* prevMetrics = t_metrics;
    t_metrics = metrics;
    const int fs = root_fs > 0 ? root_fs : FS_MAIN;
    Box b = layout_seq(root.ch, fs);
    t_metrics = prevMetrics;
    out.unsupported = count_unsupported(root);
    out.alt = collect_text(root);
    if (b.w <= 0 || b.h <= 0 || !b.content) {
        out.ok = false;
        return out;
    }
    out.width = b.w;
    out.height = b.h;
    out.baseline = b.base;
    out.ops = std::move(b.ops);
    out.ok = true;
    // 坐标归一化（单一来源）：嵌套 sup/underover/根号顶线会产生负坐标（相对盒原点），
    // 光栅与原生两条绘制路径都消费非负坐标。此处统一平移到非负并同步盒尺寸/基线，
    // 避免原生路径把上标/顶线画到元素盒外（悬空脱开）。
    int minX = 0, minY = 0, maxX = b.w, maxY = b.h;
    for (const auto& op : out.ops) {
        switch (op.kind) {
            case OpKind::Text:
                minX = std::min(minX, op.x); minY = std::min(minY, op.y);
                maxX = std::max(maxX, op.x); maxY = std::max(maxY, op.y);
                break;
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
        out.width = std::max(b.w, maxX - minX);
        out.height = std::max(b.h, maxY - minY);
        out.baseline = b.base - minY;
    }
    return out;
}

MathRewriteResult rewrite_math(const std::string& html, const RasterFn& raster) {
    MathRewriteResult r;
    r.html = html;

    std::string out;
    size_t from = 0;
    size_t o = 0, open_end = 0, close_end = 0;
    while (find_math_block(r.html, from, o, open_end, close_end)) {
        out.append(r.html, from, o - from);   // 保留 <math> 之前的全部前文
        std::string block = r.html.substr(open_end, close_end - open_end - std::strlen("</math>"));
        ++r.stats.mathml_blocks;

        // 外层 <math ...> 属性：display="block" → 块级居中包装（行内保持 <img>）。
        bool is_block = false;
        {
            const std::string open_tag = r.html.substr(o, open_end - o);
            const size_t sp = open_tag.find_first_of(" \t\r\n");
            if (sp != std::string::npos) {
                std::vector<std::pair<std::string, std::string>> attrs;
                parse_attrs(open_tag, sp, open_tag.size() - 1, attrs);   // 末字符 '>'
                for (const auto& kv : attrs)
                    if (kv.first == "display" && lower_tag(kv.second) == "block") is_block = true;
            }
        }
        MathLayout layout = layout_mathml(block);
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
size_t find_svg_open(const std::string& html, size_t from) {
    for (size_t i = from; i + 4 <= html.size(); ++i) {
        if (html[i] == '<' &&
            std::tolower(static_cast<unsigned char>(html[i+1])) == 's' &&
            std::tolower(static_cast<unsigned char>(html[i+2])) == 'v' &&
            std::tolower(static_cast<unsigned char>(html[i+3])) == 'g') {
            const char nxt = i + 4 < html.size() ? html[i+4] : '>';
            if (nxt == ' ' || nxt == '>' || nxt == '/' || nxt == '\t' || nxt == '\n')
                return i;
        }
    }
    return std::string::npos;
}
size_t find_svg_close(const std::string& html, size_t from) {
    for (size_t i = from; i + 6 <= html.size(); ++i) {
        if (html[i] == '<' && html[i+1] == '/' &&
            std::tolower(static_cast<unsigned char>(html[i+2])) == 's' &&
            std::tolower(static_cast<unsigned char>(html[i+3])) == 'v' &&
            std::tolower(static_cast<unsigned char>(html[i+4])) == 'g' &&
            html[i+5] == '>')
            return i;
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
        const size_t close_end = c + 6;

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
    if (lower_tag(s.substr(p + 1, 5)) != "image") return false;
    const char nxt = (p + 6 < s.size()) ? s[p + 6] : '>';
    return nxt == ' ' || nxt == '\t' || nxt == '\r' || nxt == '\n' ||
           nxt == '/' || nxt == '>';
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
        size_t i = 6;   // 跳过 "<image"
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
        const size_t close_end = c + 6;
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
    const std::string marker = ";base64,";
    size_t m = url.find(marker, prefix.size());
    if (m == std::string::npos) return false;
    std::string payload = url.substr(m + marker.size());
    out = b64_decode(payload);
    return !out.empty();
}

} // namespace srmath
