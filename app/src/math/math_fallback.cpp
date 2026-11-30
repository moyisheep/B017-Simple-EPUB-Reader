// MathFallback.cpp —— 离线公式兜底（A 路线）中性层实现。
// 见 MathFallback.h。本文件零平台依赖。
#include "math_fallback.h"

#include <cctype>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace srmath {
namespace {

// ---------- 基础编码/转义 ----------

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

// 粗略字宽（px）：ASCII 字母/数字 9，运算符 10，非 ASCII（希腊/符号/汉字）12。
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
            // 跳过 UTF-8 续字节，按一个宽字符计。
            int extra = (c >= 0xE0) ? 2 : 1;
            w += 12;
            i += static_cast<size_t>(1 + extra);
        }
    }
    return w;
}

// ---------- 极简 MathML 树 ----------

struct MNode {
    std::string tag;                 // 小写标签；"#text" 为文本节点
    std::string text;
    std::vector<MNode> ch;
};

std::string lower_tag(const std::string& s) {
    std::string o = s;
    for (char& c : o) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return o;
}

// 读取 <name attr="v"> 或 </name>；成功返回标签名并推进 i。
bool parse_open_tag(const std::string& s, size_t& i, std::string& tag, bool& closing) {
    if (i >= s.size() || s[i] != '<') return false;
    size_t j = i + 1;
    closing = false;
    if (j < s.size() && s[j] == '/') { closing = true; ++j; }
    size_t start = j;
    while (j < s.size() && s[j] != '>' && !std::isspace(static_cast<unsigned char>(s[j]))) ++j;
    tag = lower_tag(s.substr(start, j - start));
    while (j < s.size() && s[j] != '>') ++j;
    if (j < s.size()) ++j;
    i = j;
    return true;
}

MNode parse_tree(const std::string& s, size_t& i);

// 解析某开标签的子树，直到遇到对应闭合标签。
MNode parse_children(const std::string& s, size_t& i, const std::string& close_tag) {
    MNode root;
    root.tag = "#seq";
    while (i < s.size()) {
        if (s[i] != '<') {
            size_t j = i;
            while (j < s.size() && s[j] != '<') ++j;
            std::string t = s.substr(i, j - i);
            if (!t.empty()) { MNode tx; tx.tag = "#text"; tx.text = t; root.ch.push_back(std::move(tx)); }
            i = j;
            continue;
        }
        std::string tag; bool closing;
        parse_open_tag(s, i, tag, closing);
        if (closing && tag == close_tag) break;
        if (closing) continue;  // 容错：错位闭合忽略
        MNode n; n.tag = tag;
        n = parse_tree(s, i);
        root.ch.push_back(std::move(n));
    }
    return root;
}

MNode parse_tree(const std::string& s, size_t& i) {
    // 调用方已读到开标签（tag 由上层传入）；此处从开标签之后解析子节点。
    // 为简化，parse_tree 自身重读当前位置。
    MNode node;
    // 找当前开标签名
    size_t save = i;
    std::string tag; bool closing;
    if (parse_open_tag(s, i, tag, closing)) node.tag = tag;
    (void)save;
    MNode kids = parse_children(s, i, node.tag);
    node.ch = std::move(kids.ch);
    // 汇总文本
    std::function<void(const MNode&, std::string&)> collect = [&](const MNode& n, std::string& out) {
        if (n.tag == "#text") { out += n.text; return; }
        for (const auto& c : n.ch) collect(c, out);
    };
    collect(node, node.text);
    // 折叠空白
    std::string clean; bool last_space = true;
    for (char c : node.text) {
        if (std::isspace(static_cast<unsigned char>(c))) { if (!last_space) { clean += ' '; last_space = true; } }
        else { clean += c; last_space = false; }
    }
    if (!clean.empty() && clean.front() == ' ') clean.erase(clean.begin());
    if (!clean.empty() && clean.back() == ' ') clean.pop_back();
    node.text = clean;
    return node;
}

// ---------- 布局 ----------

constexpr int FS_MAIN = 18;
constexpr int FS_SUB = 12;
constexpr int PAD = 6;
constexpr int GAP = 4;

struct Box {
    int w = 0, h = 0, base = 0;   // base = 基线距顶
    std::string svg;
};

std::string text_svg(const std::string& text, int fs, int x, int y) {
    return "<text x=\"" + std::to_string(x) + "\" y=\"" + std::to_string(y) +
           "\" font-size=\"" + std::to_string(fs) + "\" font-family=\"serif\">" +
           xml_escape(text) + "</text>";
}

Box layout(const MNode& n);

Box layout_text(const MNode& n, int fs) {
    Box b;
    if (n.text.empty()) { b.w = 1; b.h = fs + 6; b.base = fs + 2; return b; }
    b.w = glyph_width(n.text);
    b.h = fs + 6;
    b.base = fs + 2;
    b.svg = text_svg(n.text, fs, 0, b.base);
    return b;
}

Box layout_seq(const std::vector<MNode>& ch, int fs) {
    Box b;
    int x = 0;
    for (const auto& c : ch) {
        Box cb = layout(c);
        int dy = b.base - cb.base;  // 基线对齐
        b.svg += "<g transform=\"translate(" + std::to_string(x) + "," + std::to_string(dy) + ")\">" +
                 cb.svg + "</g>";
        x += cb.w + GAP;
        b.w += cb.w + GAP;
        b.base = std::max(b.base, cb.base);
        b.h = std::max(b.h, cb.base + (cb.h - cb.base));
    }
    if (b.w > GAP) b.w -= GAP;
    if (ch.empty()) { b.w = 1; b.h = fs + 6; b.base = fs + 2; }
    return b;
}

Box layout_frac(const MNode& n) {
    Box b;
    Box num = n.ch.size() > 0 ? layout(n.ch[0]) : Box{};
    Box den = n.ch.size() > 1 ? layout(n.ch[1]) : Box{};
    b.w = std::max(num.w, den.w) + PAD;
    int bar_y = num.h + GAP;
    b.h = num.h + GAP + den.h;
    b.base = num.h + GAP + den.base;
    b.svg += "<g transform=\"translate(" + std::to_string((b.w - num.w) / 2) + ",0)\">" + num.svg + "</g>";
    b.svg += "<line x1=\"" + std::to_string(PAD / 2) + "\" y1=\"" + std::to_string(bar_y) +
             "\" x2=\"" + std::to_string(b.w - PAD / 2) + "\" y2=\"" + std::to_string(bar_y) +
             "\" stroke=\"currentColor\" stroke-width=\"1.5\"/>";
    b.svg += "<g transform=\"translate(" + std::to_string((b.w - den.w) / 2) + "," +
             std::to_string(num.h + GAP) + ")\">" + den.svg + "</g>";
    return b;
}

Box layout_script(const MNode& n, bool sup) {
    Box b;
    Box base = n.ch.size() > 0 ? layout(n.ch[0]) : Box{};
    Box sub = n.ch.size() > 1 ? layout(n.ch[1]) : Box{};
    Box over = n.ch.size() > 2 ? layout(n.ch[2]) : Box{};
    Box& script = sup ? over : sub;
    b.w = base.w + script.w;
    if (sup) {
        b.h = std::max(base.h, script.h + 4);
        b.base = base.base;
        b.svg += base.svg;
        b.svg += "<g transform=\"translate(" + std::to_string(base.w) + ",0)\">" + script.svg + "</g>";
    } else {
        b.h = base.h + script.h - 4;
        b.base = base.base;
        b.svg += base.svg;
        b.svg += "<g transform=\"translate(" + std::to_string(base.w) + "," +
                 std::to_string(base.h - 4) + ")\">" + script.svg + "</g>";
    }
    return b;
}

Box layout_sqrt(const MNode& n) {
    Box b;
    Box rad = n.ch.empty() ? Box{} : layout(n.ch[0]);
    b.w = rad.w + 22;
    b.h = rad.h + 6;
    b.base = rad.base;
    b.svg += "<text x=\"0\" y=\"" + std::to_string(b.base) + "\" font-size=\"22\" font-family=\"serif\">√</text>";
    b.svg += "<line x1=\"16\" y1=\"6\" x2=\"" + std::to_string(b.w) + "\" y2=\"6\" stroke=\"currentColor\" stroke-width=\"1.2\"/>";
    b.svg += "<g transform=\"translate(18,6)\">" + rad.svg + "</g>";
    return b;
}

Box layout_underover(const MNode& n) {
    Box b;
    Box op = n.ch.size() > 0 ? layout(n.ch[0]) : Box{};
    Box under = n.ch.size() > 1 ? layout(n.ch[1]) : Box{};
    Box over = n.ch.size() > 2 ? layout(n.ch[2]) : Box{};
    b.w = std::max({op.w, under.w, over.w}) + PAD;
    b.h = over.h + op.h + under.h;
    b.base = over.h + op.base;
    b.svg += "<g transform=\"translate(" + std::to_string((b.w - over.w) / 2) + ",0)\">" + over.svg + "</g>";
    b.svg += "<g transform=\"translate(" + std::to_string((b.w - op.w) / 2) + "," + std::to_string(over.h) + ")\">" + op.svg + "</g>";
    b.svg += "<g transform=\"translate(" + std::to_string((b.w - under.w) / 2) + "," +
             std::to_string(over.h + op.h) + ")\">" + under.svg + "</g>";
    return b;
}

Box layout_table(const MNode& n) {
    Box b;
    std::vector<std::vector<Box>> rows;
    int cols = 0;
    for (const auto& tr : n.ch) {
        if (tr.tag != "mtr") continue;
        std::vector<Box> cells;
        for (const auto& td : tr.ch) {
            if (td.tag != "mtd") continue;
            cells.push_back(layout(td));
        }
        cols = std::max(cols, static_cast<int>(cells.size()));
        rows.push_back(std::move(cells));
    }
    std::vector<int> colw(cols, 0);
    for (const auto& r : rows)
        for (size_t c = 0; c < r.size(); ++c) colw[c] = std::max(colw[c], r[c].w);
    int rowh = 0;
    for (const auto& r : rows) {
        int rh = 0;
        for (const auto& c : r) rh = std::max(rh, c.h);
        rowh = std::max(rowh, rh);
    }
    b.w = PAD * 2;
    for (int w : colw) b.w += w + GAP;
    b.h = static_cast<int>(rows.size()) * (rowh + GAP) + PAD;
    b.base = b.h / 2;
    int y = PAD / 2;
    for (const auto& r : rows) {
        int x = PAD;
        for (size_t c = 0; c < r.size(); ++c) {
            b.svg += "<g transform=\"translate(" + std::to_string(x) + "," + std::to_string(y) + ")\">" +
                     r[c].svg + "</g>";
            x += colw[c] + GAP;
        }
        y += rowh + GAP;
    }
    return b;
}

Box layout(const MNode& n) {
    if (n.tag == "#text") return layout_text(n, FS_MAIN);
    if (n.tag == "mi" || n.tag == "mn" || n.tag == "mo" || n.tag == "mtext")
        return layout_text(n, n.tag == "mo" ? FS_MAIN : FS_MAIN);
    if (n.tag == "mrow" || n.tag == "math") return layout_seq(n.ch, FS_MAIN);
    if (n.tag == "mfrac") return layout_frac(n);
    if (n.tag == "msup") { MNode one = n; return layout_script(one, true); }
    if (n.tag == "msub") { MNode one = n; return layout_script(one, false); }
    if (n.tag == "msubsup") {
        Box b; Box base = n.ch.size() > 0 ? layout(n.ch[0]) : Box{};
        Box sub = n.ch.size() > 1 ? layout(n.ch[1]) : Box{};
        Box sup = n.ch.size() > 2 ? layout(n.ch[2]) : Box{};
        b.w = base.w + std::max(sub.w, sup.w);
        b.h = base.h + std::max(sub.h, sup.h);
        b.base = base.base;
        b.svg += base.svg;
        b.svg += "<g transform=\"translate(" + std::to_string(base.w) + ",0)\">" + sup.svg + "</g>";
        b.svg += "<g transform=\"translate(" + std::to_string(base.w) + "," +
                 std::to_string(base.h - 4) + ")\">" + sub.svg + "</g>";
        return b;
    }
    if (n.tag == "msqrt") return layout_sqrt(n);
    if (n.tag == "munderover") return layout_underover(n);
    if (n.tag == "mtable") return layout_table(n);
    // 未识别标签：退化为其子序列文本。
    return layout_seq(n.ch, FS_MAIN);
}

// 提取一段 <math …>…</math> 的起止；返回 false 表示无更多块。
bool find_math_block(const std::string& html, size_t& from, size_t& open_end, size_t& close_end) {
    size_t o = html.find("<math", from);
    if (o == std::string::npos) return false;
    open_end = html.find('>', o);
    if (open_end == std::string::npos) return false;
    ++open_end;
    size_t c = html.find("</math>", open_end);
    if (c == std::string::npos) return false;
    close_end = c + std::strlen("</math>");
    from = o;
    return true;
}

} // namespace

std::string mathml_to_svg(const std::string& mathml, std::string* alt_out) {
    size_t i = 0;
    MNode root;
    root.tag = "math";
    MNode kids = parse_children(mathml, i, "math");
    root.ch = std::move(kids.ch);

    Box b = layout(root);
    if (b.w <= 0 || b.h <= 0) return "";
    if (alt_out) *alt_out = root.text;

    const int pad = 4;
    int W = b.w + pad * 2;
    int H = b.h + pad * 2;
    std::string svg =
        "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 " +
        std::to_string(W) + " " + std::to_string(H) + "\" width=\"" + std::to_string(W) +
        "\" height=\"" + std::to_string(H) + "\" role=\"img\">" +
        "<g transform=\"translate(" + std::to_string(pad) + "," + std::to_string(pad) + ")\">" +
        b.svg + "</g></svg>";
    return svg;
}

MathReplaceResult replace_mathml(const std::string& html) {
    MathReplaceResult r;
    r.html = html;

    // 统计 TeX 脚本块（本批不转换）。
    for (const char* type : {"math/tex", "math/tex; mode=display", "application/x-latex"}) {
        std::string needle = std::string("type=\"") + type + "\"";
        size_t pos = 0;
        while ((pos = r.html.find(needle, pos)) != std::string::npos) {
            ++r.stats.tex_blocks;
            pos += needle.size();
        }
    }

    std::string out;
    size_t from = 0;
    size_t open_end = 0, close_end = 0;
    while (find_math_block(r.html, from, open_end, close_end)) {
        out.append(r.html, from, open_end - from);
        std::string block = r.html.substr(open_end, close_end - open_end - std::strlen("</math>"));
        ++r.stats.mathml_blocks;

        std::string alt;
        std::string svg = mathml_to_svg(block, &alt);
        if (!svg.empty()) {
            std::string b64 = b64_encode(svg);
            out += "<img class=\"sr-math\" alt=\"" + xml_escape(alt) +
                   "\" src=\"data:image/svg+xml;base64," + b64 + "\"/>";
            ++r.stats.rendered;
        } else {
            out += "<span class=\"sr-math-fallback\">" + xml_escape(alt) + "</span>";
            ++r.stats.fallback_text;
        }
        from = close_end;
    }
    out.append(r.html, from, r.html.size() - from);
    r.html = std::move(out);
    return r;
}

} // namespace srmath
