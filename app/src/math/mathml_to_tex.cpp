// MathMlToTex.cpp —— 见 MathMlToTex.h。纯标准库，零平台依赖。
#include "mathml_to_tex.h"

#include <cctype>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace srmath {
namespace {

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

void collect_text(const MNode& n, std::string& out) {
    if (n.tag == "#text") { out += n.text; return; }
    for (const auto& c : n.ch) collect_text(c, out);
}

void finalize_node(MNode& node) {
    collect_text(node, node.text);
    std::string clean; bool last_space = true;
    for (char c : node.text) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!last_space) { clean += ' '; last_space = true; }
        } else { clean += c; last_space = false; }
    }
    if (!clean.empty() && clean.front() == ' ') clean.erase(clean.begin());
    if (!clean.empty() && clean.back() == ' ') clean.pop_back();
    node.text = clean;
}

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
        MNode kids = parse_children(s, i, tag);
        n.ch = std::move(kids.ch);
        finalize_node(n);
        root.ch.push_back(std::move(n));
    }
    return root;
}

// 运算符 / 希腊字母 Unicode → TeX 命令表（常见子集）。
const std::unordered_map<std::string, std::string>& op_map() {
    static const std::unordered_map<std::string, std::string> m = {
        {"∑", "\\sum"}, {"∫", "\\int"}, {"∏", "\\prod"}, {"∂", "\\partial"},
        {"±", "\\pm"}, {"×", "\\times"}, {"÷", "\\div"}, {"≤", "\\le"},
        {"≥", "\\ge"}, {"≠", "\\ne"}, {"≈", "\\approx"}, {"∞", "\\infty"},
        {"→", "\\to"}, {"∈", "\\in"}, {"∪", "\\cup"}, {"∩", "\\cap"},
        {"π", "\\pi"}, {"α", "\\alpha"}, {"β", "\\beta"}, {"γ", "\\gamma"},
        {"δ", "\\delta"}, {"ε", "\\epsilon"}, {"θ", "\\theta"}, {"λ", "\\lambda"},
        {"μ", "\\mu"}, {"σ", "\\sigma"}, {"φ", "\\phi"}, {"ω", "\\omega"},
        {"Γ", "\\Gamma"}, {"Δ", "\\Delta"}, {"Θ", "\\Theta"}, {"Λ", "\\Lambda"},
        {"Σ", "\\Sigma"}, {"Φ", "\\Phi"}, {"Ω", "\\Omega"},
    };
    return m;
}

std::string map_operator(const std::string& text) {
    const auto& m = op_map();
    auto it = m.find(text);
    if (it != m.end()) return it->second;
    return text;  // 字面运算符（+ - = ( ) , 等）原样透传
}

void collect_plain(const MNode& n, std::string& out) {
    if (n.tag == "#text") { out += n.text; return; }
    for (const auto& c : n.ch) collect_plain(c, out);
}

// 子节点序列拼 TeX；复杂结构用花括号分组。
void convert_seq(const std::vector<MNode>& ch, std::string& out, int& unsupported);

void convert_node(const MNode& n, std::string& out, int& unsupported) {
    if (n.tag == "#text") { out += n.text; return; }

    if (n.tag == "mi" || n.tag == "mn") { out += n.text; return; }
    if (n.tag == "mo") { out += map_operator(n.text); return; }

    if (n.tag == "mrow" || n.tag == "math" || n.tag == "#seq") {
        convert_seq(n.ch, out, unsupported);
        return;
    }

    if (n.tag == "mfrac") {
        std::string num, den;
        if (n.ch.size() > 0) { std::string o; convert_node(n.ch[0], o, unsupported); num = o; }
        if (n.ch.size() > 1) { std::string o; convert_node(n.ch[1], o, unsupported); den = o; }
        out += "\\frac{" + num + "}{" + den + "}";
        return;
    }

    if (n.tag == "msqrt") {
        std::string body;
        if (!n.ch.empty()) convert_node(n.ch[0], body, unsupported);
        out += "\\sqrt{" + body + "}";
        return;
    }

    if (n.tag == "msup") {
        std::string base, sup;
        if (n.ch.size() > 0) convert_node(n.ch[0], base, unsupported);
        if (n.ch.size() > 1) convert_node(n.ch[1], sup, unsupported);
        out += "{" + base + "}^{" + sup + "}";
        return;
    }

    if (n.tag == "msub") {
        std::string base, sub;
        if (n.ch.size() > 0) convert_node(n.ch[0], base, unsupported);
        if (n.ch.size() > 1) convert_node(n.ch[1], sub, unsupported);
        out += "{" + base + "}_{" + sub + "}";
        return;
    }

    if (n.tag == "msubsup") {
        std::string base, sub, sup;
        if (n.ch.size() > 0) convert_node(n.ch[0], base, unsupported);
        if (n.ch.size() > 1) convert_node(n.ch[1], sub, unsupported);
        if (n.ch.size() > 2) convert_node(n.ch[2], sup, unsupported);
        out += "{" + base + "}_{" + sub + "}^{" + sup + "}";
        return;
    }

    if (n.tag == "munderover") {
        std::string op, under, over;
        if (n.ch.size() > 0) convert_node(n.ch[0], op, unsupported);
        if (n.ch.size() > 1) convert_node(n.ch[1], under, unsupported);
        if (n.ch.size() > 2) convert_node(n.ch[2], over, unsupported);
        out += "{" + op + "}";
        if (!under.empty()) out += "_{" + under + "}";
        if (!over.empty()) out += "^{" + over + "}";
        return;
    }

    if (n.tag == "mtable") {
        std::string rows;
        for (const auto& tr : n.ch) {
            if (tr.tag != "mtr") continue;
            std::string cells;
            bool first = true;
            for (const auto& td : tr.ch) {
                if (td.tag != "mtd") continue;
                std::string cell; convert_node(td, cell, unsupported);
                if (!first) cells += " & ";
                cells += cell;
                first = false;
            }
            if (!rows.empty()) rows += " \\\\ ";
            rows += cells;
        }
        out += "\\begin{matrix} " + rows + " \\end{matrix}";
        return;
    }

    if (n.tag == "mtr" || n.tag == "mtd") {
        convert_seq(n.ch, out, unsupported);
        return;
    }

    if (n.tag == "annotation" || n.tag == "semantics") {
        convert_seq(n.ch, out, unsupported);
        return;
    }

    // 超子集标签：计数降级，保留子树可读文本，不强行包装。
    ++unsupported;
    std::string plain;
    collect_plain(n, plain);
    out += plain;
}

void convert_seq(const std::vector<MNode>& ch, std::string& out, int& unsupported) {
    for (const auto& c : ch) convert_node(c, out, unsupported);
}

// 去掉标签，留下纯文本（失败兜底用）。
std::string strip_tags(const std::string& s) {
    std::string out;
    size_t i = 0;
    while (i < s.size()) {
        if (s[i] == '<') {
            size_t j = s.find('>', i);
            if (j == std::string::npos) break;
            i = j + 1;
            continue;
        }
        out += s[i++];
    }
    std::string clean; bool ls = true;
    for (char c : out) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!ls) { clean += ' '; ls = true; }
        } else { clean += c; ls = false; }
    }
    if (!clean.empty() && clean.front() == ' ') clean.erase(clean.begin());
    if (!clean.empty() && clean.back() == ' ') clean.pop_back();
    return clean;
}

} // namespace

MmlTexResult mathml_to_tex(const std::string& mathml) {
    MmlTexResult r;
    if (mathml.empty()) { r.plain.clear(); return r; }

    size_t i = 0;
    MNode root;
    root.tag = "math";
    MNode kids = parse_children(mathml, i, "math");
    root.ch = std::move(kids.ch);

    collect_plain(root, r.plain);

    int unsupported = 0;
    std::string tex;
    convert_node(root, tex, unsupported);

    r.unsupported = unsupported;
    r.tex = tex;
    // ok：子集内成功产出非空 TeX；plain 用于降级展示。
    r.ok = unsupported == 0 && !tex.empty();
    if (!r.ok) r.tex.clear();
    if (r.plain.empty()) r.plain = strip_tags(mathml);
    return r;
}

} // namespace srmath
