#include "selection_model.h"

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

} // namespace sel
