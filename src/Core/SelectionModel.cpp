#include "SelectionModel.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>

namespace sel {

Point client_to_doc(float cx, float cy, const ViewMapping& m)
{
    const float zoom = m.zoom > 0.05f ? m.zoom : 1.0f;
    Point p;
    // C1：offset/scroll 均为文档单位（已除 zoom），先除 zoom 再加减。
    // 旧式 (cx - offset_x)/zoom 把文档单位的 offset 当屏幕像素减，zoom≠1 时选区整体漂移。
    // 竖排把滚动量换到 x 轴（列轴），y 轴只保留 offset_y——这是竖排与横排唯一的差别。
    // 列轴符号与行轴相反：vertical-rl 的文字沿 -x 方向流动（下一列在左边），
    // 所以「向前阅读」= 内容整体右移 = 屏幕 x 变大，等价于屏幕 = doc + scroll + offset。
    // 若这里也写成 +scroll_x，scroll_x 从 0 起步时只能往回走（文字往左跑出视口），
    // 竖排就变成「只能退不能进」（真机 2026-12-21 实测口径）。
    if (m.axis == Axis::Vertical) {
        p.x = cx / zoom - m.scroll_x - m.offset_x;
        p.y = cy / zoom - m.offset_y;
    } else {
        p.x = cx / zoom - m.offset_x;
        p.y = cy / zoom + m.scroll_y - m.offset_y;
    }
    return p;
}

Point doc_to_client(float dx, float dy, const ViewMapping& m)
{
    const float zoom = m.zoom > 0.05f ? m.zoom : 1.0f;
    Point p;
    if (m.axis == Axis::Vertical) {
        p.x = (dx + m.scroll_x + m.offset_x) * zoom;
        p.y = (dy + m.offset_y) * zoom;
    } else {
        p.x = (dx + m.offset_x) * zoom;
        p.y = (dy - m.scroll_y + m.offset_y) * zoom;
    }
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

std::vector<Rect> merge_run_rects(const std::vector<RunPiece>& pieces,
                                  const std::string& flat, bool legacy_tolerance)
{
    std::vector<Rect> out;
    std::uint32_t prev_end = 0;
    bool have_prev = false;
    const auto only_space_between = [&flat](std::uint32_t from, std::uint32_t to) {
        if (from > to || to > flat.size()) return false;
        for (std::uint32_t k = from; k < to; ++k) {
            const unsigned char c = static_cast<unsigned char>(flat[k]);
            if (c != ' ' && c != '\t') return false;
        }
        return true;
    };
    for (const RunPiece& piece : pieces) {
        const Rect r = piece.box;
        if (piece.hidden || !r.valid || r.w <= 0.0f || r.h <= 0.0f) {
            prev_end = piece.end;
            have_prev = true;
            continue;
        }
        if (!out.empty()) {
            Rect& p = out.back();
            const float overlap = std::min(p.y + p.h, r.y + r.h) - std::max(p.y, r.y);
            const bool same_row = legacy_tolerance
                ? (std::fabs(p.y - r.y) < 1.0f && std::fabs(p.h - r.h) < 1.0f)
                : (overlap > 0.5f * std::min(p.h, r.h));
            const bool text_run = !legacy_tolerance && have_prev &&
                                  only_space_between(prev_end, piece.begin);
            if (same_row && (text_run || r.x <= p.x + p.w + 1.0f)) {
                const float nx = std::min(p.x, r.x);
                const float right = std::max(p.x + p.w, r.x + r.w);
                const float ny = std::min(p.y, r.y);
                const float bottom = std::max(p.y + p.h, r.y + r.h);
                p.x = nx;
                p.y = ny;
                p.w = right - nx;
                p.h = bottom - ny;
                prev_end = piece.end;
                have_prev = true;
                continue;
            }
        }
        out.push_back(r);
        prev_end = piece.end;
        have_prev = true;
    }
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

// UTF-8 单字符解码：返回码点，next 为下一字符起始字节。非法序列按单字节处理。
std::uint32_t utf8_decode_at(const std::string& s, size_t i, size_t& next)
{
    const unsigned char c = static_cast<unsigned char>(s[i]);
    size_t len = 1;
    std::uint32_t cp = c;
    if ((c & 0xE0) == 0xC0) { len = 2; cp = c & 0x1F; }
    else if ((c & 0xF0) == 0xE0) { len = 3; cp = c & 0x0F; }
    else if ((c & 0xF8) == 0xF0) { len = 4; cp = c & 0x07; }
    for (size_t k = 1; k < len && i + k < s.size(); ++k)
        cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
    next = std::min(s.size(), i + len);
    return cp;
}

// C7：字宽启发式（无字体度量时）。ASCII 字母/数字窄（0.5em），空格更窄，
// 其余（CJK/全角/标点）按全宽。比例不是精确排版，但避免"等宽假设"切断拉丁词。
float approx_char_width(std::uint32_t cp)
{
    if (cp < 0x80) {
        if ((cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') ||
            (cp >= 'a' && cp <= 'z')) return 0.5f;
        if (cp == ' ') return 0.3f;
        return 0.35f;
    }
    return 1.0f;
}

bool ascii_alnum(std::uint32_t cp)
{
    return (cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') ||
           (cp >= 'a' && cp <= 'z');
}

struct CharSpan {
    size_t b = 0, e = 0;   // UTF-8 字节区间 [b, e)
    float  w = 0.0f;       // 启发式字宽
};

std::vector<CharSpan> measure_chars(const std::string& text)
{
    std::vector<CharSpan> out;
    out.reserve(text.size());
    size_t i = 0;
    while (i < text.size()) {
        size_t next = i;
        const std::uint32_t cp = utf8_decode_at(text, i, next);
        out.push_back(CharSpan{ i, next, approx_char_width(cp) });
        i = next;
    }
    return out;
}

// C7：按累积字宽把 [f1,f2] 的行宽比例映射为字节区间，UTF-8 边界安全。
// 含空格的行做拉丁词边界对齐：起点回退到词首、终点推进到词尾，避免切断单词。
std::pair<size_t, size_t> crop_by_width(const std::string& text, float f1, float f2)
{
    const std::vector<CharSpan> chars = measure_chars(text);
    const size_t n = chars.size();
    if (n == 0 || f2 <= f1) return { 0, 0 };
    float total = 0.0f;
    for (const CharSpan& c : chars) total += c.w;
    if (total <= 0.0f) return { 0, 0 };
    const float t1 = std::max(0.0f, std::min(1.0f, f1)) * total;
    const float t2 = std::max(0.0f, std::min(1.0f, f2)) * total;

    size_t c1 = n, c2 = n;
    float acc = 0.0f;
    for (size_t i = 0; i < n; ++i) {
        if (c1 == n && acc + chars[i].w > t1 + 1e-4f) c1 = i;
        if (acc >= t2 - 1e-4f) { c2 = i; break; }
        acc += chars[i].w;
    }
    if (c1 == n) c1 = (t1 >= total - 1e-4f) ? n : 0;
    if (c2 == n && t2 >= total - 1e-4f) c2 = n;
    if (c1 >= c2) return { 0, 0 };

    // 仅当行内含空格（多词行）时对齐拉丁词边界；CJK 行/纯数字串不做对齐，
    // 保持既有"按宽度比例截取"的连续语义。
    if (text.find(' ') != std::string::npos) {
        const auto alnum_at = [&](size_t idx) -> bool {
            if (idx >= n) return false;
            size_t next = chars[idx].b;
            return ascii_alnum(utf8_decode_at(text, chars[idx].b, next));
        };
        if (c1 > 0 && c1 < n && alnum_at(c1 - 1) && alnum_at(c1)) {
            size_t j = c1;
            while (j > 0 && alnum_at(j - 1)) --j;
            c1 = j;
        }
        if (c2 > 0 && c2 < n && alnum_at(c2 - 1) && alnum_at(c2)) {
            size_t j = c2;
            while (j < n && alnum_at(j)) ++j;
            c2 = j;
        }
    }
    return { chars[c1].b, chars[c2 - 1].e };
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
    // 阅读序：行矩形 y 升序（zone 行本身前序序通常已序，排序只兜底乱序 zone）。
    // P4：已序时跳过 sort，避免复制路径每次建 hits 后再付 O(n log n) 比较。
    const auto y_less = [](const Hit& a, const Hit& b) { return a.y < b.y; };
    if (!std::is_sorted(hits.begin(), hits.end(), y_less))
        std::sort(hits.begin(), hits.end(), y_less);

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
            // C7：无词级数据——按字宽累积（而非等宽字符数）把 x 区间映射为字符，
            // 拉丁词边界对齐，UTF-8 字节边界安全。纯函数，不依赖字体/平台。
            const float f1 = std::max(0.0f, std::min(1.0f, (h.ix1 - ln.x) / ln.w));
            const float f2 = std::max(0.0f, std::min(1.0f, (h.ix2 - ln.x) / ln.w));
            const auto span = crop_by_width(ln.text, f1, f2);
            if (span.second > span.first)
                piece = ln.text.substr(span.first, span.second - span.first);
        }
        if (piece.empty()) continue;
        if (!out.empty()) out.push_back('\n');
        out += piece;
    }
    return out;
}

} // namespace sel
