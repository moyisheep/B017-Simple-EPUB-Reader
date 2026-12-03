#include "SelectionModel.h"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace sel {

Point client_to_doc(float cx, float cy, const ViewMapping& m)
{
    const float zoom = m.zoom > 0.05f ? m.zoom : 1.0f;
    Point p;
    p.x = (cx - m.offset_x) / zoom;
    p.y = (cy + m.scroll_y) / zoom;
    return p;
}

void Range::clear()
{
    valid = false;
    dragging = false;
    anchor = Point{};
    focus = Point{};
}

void Range::begin(Point p)
{
    valid = true;
    dragging = true;
    anchor = p;
    focus = p;
}

void Range::update(Point p) { focus = p; }

void Range::end() { dragging = false; }

Point Range::top_left() const
{
    Point tl;
    tl.x = std::min(anchor.x, focus.x);
    tl.y = std::min(anchor.y, focus.y);
    return tl;
}

Point Range::bottom_right() const
{
    Point br;
    br.x = std::max(anchor.x, focus.x);
    br.y = std::max(anchor.y, focus.y);
    return br;
}

bool Range::empty() const
{
    if (!valid) return true;
    return std::fabs(anchor.x - focus.x) < 0.5f &&
           std::fabs(anchor.y - focus.y) < 0.5f;
}

Rect intersect_box(const Rect& box, const Range& r)
{
    Rect out;
    if (!r.valid || !box.valid) return out;
    const Point tl = r.top_left();
    const Point br = r.bottom_right();
    if (br.x <= tl.x || br.y <= tl.y) return out;

    const float ix1 = std::max(box.x, tl.x);
    const float iy1 = std::max(box.y, tl.y);
    const float ix2 = std::min(box.x + box.w, br.x);
    const float iy2 = std::min(box.y + box.h, br.y);
    if (ix2 <= ix1 || iy2 <= iy1) return out;

    out.x = ix1;
    out.y = iy1;
    out.w = ix2 - ix1;
    out.h = iy2 - iy1;
    out.valid = true;
    return out;
}

bool is_external_scheme(const std::string& href)
{
    // 去掉前导空白与控制字符。
    size_t i = 0;
    while (i < href.size() && std::isspace(static_cast<unsigned char>(href[i]))) ++i;
    const std::string s = href.substr(i);
    if (s.empty()) return false;

    // 协议相对 URL：//host/path
    if (s.compare(0, 2, "//") == 0) return true;

    //  scheme: 形式（scheme 由字母开头，冒号前不含 / ? #）。
    const size_t colon = s.find(':');
    const size_t slash = s.find('/');
    const size_t hash  = s.find('#');
    if (colon != std::string::npos &&
        (slash == std::string::npos || colon < slash) &&
        (hash  == std::string::npos || colon < hash)) {
        std::string scheme = s.substr(0, colon);
        for (char& c : scheme) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (scheme == "http"  || scheme == "https" || scheme == "ftp" ||
            scheme == "ftps"  || scheme == "mailto" || scheme == "tel" ||
            scheme == "javascript" || scheme == "vnd" || scheme == "file") {
            // file: 视为外部（不在书内资源体系内）；javascript: 沙箱外不执行。
            return true;
        }
    }
    return false;
}

LinkTarget parse_link(const std::string& href_in)
{
    LinkTarget t;
    t.raw = href_in;
    size_t i = 0;
    while (i < href_in.size() && std::isspace(static_cast<unsigned char>(href_in[i]))) ++i;
    const std::string href = href_in.substr(i);
    if (href.empty()) { t.kind = LinkKind::None; return t; }

    if (is_external_scheme(href)) {
        t.kind = LinkKind::External;
        const size_t hash = href.find('#');
        if (hash == std::string::npos) t.path = href;
        else { t.path = href.substr(0, hash); t.fragment = href.substr(hash + 1); }
        return t;
    }

    const size_t hash = href.find('#');
    if (hash == std::string::npos) {
        t.path = href;
        t.kind = LinkKind::Internal;
    } else {
        t.path = href.substr(0, hash);
        t.fragment = href.substr(hash + 1);
        t.kind = t.path.empty() ? LinkKind::AnchorOnly : LinkKind::Internal;
    }
    return t;
}

namespace {

std::string normalize_ws(const std::string& in)
{
    std::string out;
    bool lastSpace = true;  // 丢弃首段空白
    for (char c : in) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!lastSpace) { out.push_back(' '); lastSpace = true; }
        } else {
            out.push_back(c);
            lastSpace = false;
        }
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

} // namespace

namespace {

// 西文紧贴标点：下一段以标点开头时不补空格（", . ; : ! ? ) ] }" 等）。
bool starts_with_punct(const std::string& s)
{
    if (s.empty()) return false;
    switch (s[0]) {
        case ',': case '.': case ';': case ':': case '!': case '?':
        case ')': case ']': case '}': case '%':
            return true;
        default: return false;
    }
}

} // namespace

std::string join_selected_text(const std::vector<std::pair<std::string, bool>>& segments)
{
    std::string out;
    for (const auto& seg : segments) {
        const std::string text = normalize_ws(seg.first);
        if (text.empty()) continue;
        if (!out.empty() && out.back() != ' ' && !starts_with_punct(text))
            out.push_back(' ');
        out += text;
    }
    return out;
}

// ---- C 批：页族书（DjVu）划选 zone 求交提取 ----

namespace {

// 两侧均为 ASCII 字母/数字（或行尾词与下一行首词相邻）时词间补空格；
// CJK 词区间直接拼接（中文 TXT zone 词/字块间不留空格）。
bool latin_tail(const std::string& s)
{
    if (s.empty()) return false;
    const unsigned char c = static_cast<unsigned char>(s.back());
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9');
}
bool latin_head(const std::string& s)
{
    if (s.empty()) return false;
    const unsigned char c = static_cast<unsigned char>(s[0]);
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9');
}

// UTF-8 字符边界步进（用于按 x 比例截取行内字符）。
void utf8_advance(const std::string& s, size_t& i)
{
    if (i >= s.size()) return;
    const unsigned char c = static_cast<unsigned char>(s[i]);
    size_t len = 1;
    if ((c & 0xE0) == 0xC0) len = 2;
    else if ((c & 0xF0) == 0xE0) len = 3;
    else if ((c & 0xF8) == 0xF0) len = 4;
    i += len;
    if (i > s.size()) i = s.size();
}
size_t utf8_char_count(const std::string& s)
{
    size_t n = 0;
    for (size_t i = 0; i < s.size(); ++n) utf8_advance(s, i);
    return n;
}

} // namespace

std::string extract_zone_text(const std::vector<PageTextLine>& lines,
                              float nx, float ny, float nw, float nh)
{
    if (nw <= 0.0f || nh <= 0.0f || lines.empty()) return {};
    const float sx1 = nx, sy1 = ny, sx2 = nx + nw, sy2 = ny + nh;

    struct Hit {
        float y;
        const PageTextLine* line;
        float ix1, ix2;
    };
    std::vector<Hit> hits;
    hits.reserve(lines.size());
    for (const auto& ln : lines) {
        if (ln.text.empty() || ln.w <= 0.0f || ln.h <= 0.0f) continue;
        const float iy1 = std::max(sy1, ln.y);
        const float iy2 = std::min(sy2, ln.y + ln.h);
        if (iy2 <= iy1) continue;
        const float ix1 = std::max(sx1, ln.x);
        const float ix2 = std::min(sx2, ln.x + ln.w);
        if (ix2 <= ix1) continue;
        hits.push_back(Hit{ ln.y, &ln, ix1, ix2 });
    }
    if (hits.empty()) return {};
    // 阅读序：行矩形 y 升序（zone 行本身前序序通常已序，排序兜底乱序 zone）。
    std::sort(hits.begin(), hits.end(),
              [](const Hit& a, const Hit& b) { return a.y < b.y; });

    std::string out;
    for (const Hit& h : hits) {
        const PageTextLine& ln = *h.line;
        std::string piece;
        if (!ln.words.empty()) {
            // 行内按词矩形 x 区间取词。
            for (const auto& wd : ln.words) {
                if (wd.text.empty()) continue;
                const float wx1 = wd.x, wx2 = wd.x + wd.w;
                if (wx2 <= h.ix1 || wx1 >= h.ix2) continue;
                if (!piece.empty() && latin_tail(piece) && latin_head(wd.text))
                    piece.push_back(' ');
                piece += wd.text;
            }
        } else {
            // 无词级数据：按 x 区间占行宽比例截取字符。
            const size_t total = utf8_char_count(ln.text);
            if (total > 0) {
                float f1 = (h.ix1 - ln.x) / ln.w;
                float f2 = (h.ix2 - ln.x) / ln.w;
                f1 = std::max(0.0f, std::min(1.0f, f1));
                f2 = std::max(0.0f, std::min(1.0f, f2));
                const size_t c1 = static_cast<size_t>(f1 * static_cast<float>(total) + 0.5f);
                const size_t c2 = static_cast<size_t>(f2 * static_cast<float>(total) + 0.5f);
                size_t i = 0, ch = 0, b1 = ln.text.size(), b2 = ln.text.size();
                while (i < ln.text.size()) {
                    if (ch == c1) b1 = i;
                    if (ch == c2) { b2 = i; break; }
                    utf8_advance(ln.text, i);
                    ++ch;
                }
                if (c2 >= total) b2 = ln.text.size();
                if (b2 > b1) piece = ln.text.substr(b1, b2 - b1);
            }
        }
        if (piece.empty()) continue;
        if (!out.empty()) out.push_back('\n');
        out += piece;
    }
    return out;
}

} // namespace sel
