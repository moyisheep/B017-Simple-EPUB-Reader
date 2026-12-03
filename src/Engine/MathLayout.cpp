// MathLayout.cpp —— 见 MathLayout.h。零平台 / 零后端依赖。
#include "MathLayout.h"

#include <algorithm>
#include <cctype>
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

// ---------- 极简 MathML 树 ----------

struct MNode {
    std::string tag;  // 小写；"#text" 文本节点
    std::string text;
    std::vector<MNode> ch;
};

std::string lower_tag(const std::string& s) {
    std::string o = s;
    for (char& c : o) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return o;
}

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

MNode parse_node(const std::string& s, size_t& i, const std::string& tag);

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
        if (closing) continue;
        root.ch.push_back(parse_node(s, i, tag));
    }
    return root;
}

std::string collect_text(const MNode& n) {
    if (n.tag == "#text") return n.text;
    std::string out;
    for (const auto& c : n.ch) out += collect_text(c);
    return out;
}

MNode parse_node(const std::string& s, size_t& i, const std::string& tag) {
    MNode node;
    node.tag = tag;
    node.ch = std::move(parse_children(s, i, tag).ch);
    std::string collected = collect_text(node);
    std::string clean; bool last_space = true;
    for (char c : collected) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!last_space) { clean += ' '; last_space = true; }
        } else { clean += c; last_space = false; }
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
    int w = 0, h = 0, base = 0;
    std::vector<MathOp> ops;
};

void translate(Box& b, int dx, int dy) {
    for (auto& op : b.ops) {
        op.x += dx; op.y += dy;
        op.x2 += dx; op.y2 += dy;
    }
}

Box layout_text(const MNode& n, int fs) {
    Box b;
    if (n.text.empty()) { b.w = 1; b.h = fs + 6; b.base = fs + 2; return b; }
    b.w = glyph_width(n.text);
    b.h = fs + 6;
    b.base = fs + 2;
    MathOp op;
    op.kind = OpKind::Text;
    op.x = 0; op.y = b.base;
    op.size = fs;
    op.text = n.text;
    b.ops.push_back(std::move(op));
    return b;
}

Box layout(const MNode& n);

Box layout_seq(const std::vector<MNode>& ch) {
    Box b;
    int x = 0;
    for (const auto& c : ch) {
        Box cb = layout(c);
        int dy = b.base - cb.base;
        translate(cb, x, dy);
        for (auto& op : cb.ops) b.ops.push_back(std::move(op));
        x += cb.w + GAP;
        b.w += cb.w + GAP;
        b.base = std::max(b.base, cb.base);
        b.h = std::max(b.h, cb.base + (cb.h - cb.base));
    }
    if (b.w > GAP) b.w -= GAP;
    if (ch.empty()) { b.w = 1; b.h = FS_MAIN + 6; b.base = FS_MAIN + 2; }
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
    translate(num, (b.w - num.w) / 2, 0);
    translate(den, (b.w - den.w) / 2, num.h + GAP);
    for (auto& op : num.ops) b.ops.push_back(std::move(op));
    for (auto& op : den.ops) b.ops.push_back(std::move(op));
    MathOp bar;
    bar.kind = OpKind::HLine;
    bar.x1 = PAD / 2; bar.y1 = bar_y;
    bar.x2 = b.w - PAD / 2; bar.y2 = bar_y;
    b.ops.push_back(std::move(bar));
    return b;
}

Box layout_script(const MNode& n, bool sup) {
    Box b;
    Box base = n.ch.size() > 0 ? layout(n.ch[0]) : Box{};
    Box script = n.ch.size() > 1 ? layout(n.ch[1]) : Box{};
    b.w = base.w + script.w;
    b.base = base.base;
    if (sup) {
        b.h = std::max(base.h, script.h + 4);
        translate(script, base.w, -4);
    } else {
        b.h = base.h + script.h - 4;
        translate(script, base.w, base.h - 4);
    }
    for (auto& op : base.ops) b.ops.push_back(std::move(op));
    for (auto& op : script.ops) b.ops.push_back(std::move(op));
    return b;
}

Box layout_msubsup(const MNode& n) {
    Box b;
    Box base = n.ch.size() > 0 ? layout(n.ch[0]) : Box{};
    Box sub = n.ch.size() > 1 ? layout(n.ch[1]) : Box{};
    Box sup = n.ch.size() > 2 ? layout(n.ch[2]) : Box{};
    b.w = base.w + std::max(sub.w, sup.w);
    b.h = base.h + std::max(sub.h, sup.h);
    b.base = base.base;
    translate(base, 0, 0);
    translate(sup, base.w, 0);
    translate(sub, base.w, base.h - 4);
    for (auto& op : base.ops) b.ops.push_back(std::move(op));
    for (auto& op : sup.ops) b.ops.push_back(std::move(op));
    for (auto& op : sub.ops) b.ops.push_back(std::move(op));
    return b;
}

Box layout_sqrt(const MNode& n) {
    Box b;
    Box rad = n.ch.empty() ? Box{} : layout(n.ch[0]);
    b.w = rad.w + 24;
    b.h = rad.h + 8;
    b.base = rad.base;
    MathOp radical;
    radical.kind = OpKind::Radical;
    radical.x = 0; radical.y = 4;
    radical.x2 = b.w; radical.y2 = b.h;
    b.ops.push_back(std::move(radical));
    translate(rad, 20, 6);
    for (auto& op : rad.ops) b.ops.push_back(std::move(op));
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
    translate(over, (b.w - over.w) / 2, 0);
    translate(op, (b.w - op.w) / 2, over.h);
    translate(under, (b.w - under.w) / 2, over.h + op.h);
    for (auto& x : {&over, &op, &under})
        for (auto& op2 : x->ops) b.ops.push_back(std::move(op2));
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
            Box cell = r[c];
            int dy = rowh / 2 - cell.base / 2;
            translate(cell, x, y + dy);
            for (auto& op : cell.ops) b.ops.push_back(std::move(op));
            x += colw[c] + GAP;
        }
        y += rowh + GAP;
    }
    return b;
}

Box layout(const MNode& n) {
    if (n.tag == "#text") return layout_text(n, FS_MAIN);
    if (n.tag == "mi" || n.tag == "mn" || n.tag == "mo" || n.tag == "mtext")
        return layout_text(n, FS_MAIN);
    if (n.tag == "mrow" || n.tag == "math") return layout_seq(n.ch);
    if (n.tag == "mfrac") return layout_frac(n);
    if (n.tag == "msup") return layout_script(n, true);
    if (n.tag == "msub") return layout_script(n, false);
    if (n.tag == "msubsup") return layout_msubsup(n);
    if (n.tag == "msqrt") return layout_sqrt(n);
    if (n.tag == "munderover") return layout_underover(n);
    if (n.tag == "mtable") return layout_table(n);
    // 未识别标签：退化为子序列文本（计数由上层 layout_mathml 累加）。
    return layout_seq(n.ch);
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

// 统计子树内不被识别的标签数。
int count_unsupported(const MNode& n) {
    static const char* known[] = {
        "#text", "mrow", "math", "mfrac", "msqrt", "msup", "msub", "msubsup",
        "munderover", "mtable", "mtr", "mtd", "mi", "mn", "mo", "mtext"
    };
    bool is_known = false;
    for (const char* k : known) if (n.tag == k) { is_known = true; break; }
    int u = is_known ? 0 : 1;
    for (const auto& c : n.ch) u += count_unsupported(c);
    return u;
}

} // namespace

MathLayout layout_mathml(const std::string& mathml) {
    MathLayout out;
    if (mathml.empty()) return out;
    size_t i = 0;
    MNode root;
    root.tag = "math";
    MNode kids = parse_children(mathml, i, "math");
    root.ch = std::move(kids.ch);

    Box b = layout(root);
    out.unsupported = count_unsupported(root);
    out.alt = collect_text(root);
    if (b.w <= 0 || b.h <= 0 || b.ops.empty()) {
        out.ok = false;
        return out;
    }
    out.width = b.w;
    out.height = b.h;
    out.baseline = b.base;
    out.ops = std::move(b.ops);
    out.ok = true;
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

        MathLayout layout = layout_mathml(block);
        std::string uri;
        bool rendered = layout.ok && raster && raster(layout, uri);
        if (rendered) {
            out += "<img class=\"sr-math\" alt=\"" + xml_escape(layout.alt) +
                   "\" src=\"" + uri + "\"/>";
            ++r.stats.rendered;
        } else {
            out += "<span class=\"sr-math-fallback\">" + xml_escape(layout.alt) + "</span>";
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
