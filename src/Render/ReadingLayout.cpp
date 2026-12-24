// ============================================================
// reading_layout.cpp —— 阅读体验功能批 E1 中性布局/状态模块实现
// 详见 reading_layout.h。零 wx/litehtml 依赖；偏好持久化经 plat 配置目录。
// ============================================================
#include "ReadingLayout.h"

#include "../Core/SettingsFile.h"
#include "../Platform/Platform.h"
#include <toml.hpp>   // ReadingViewPrefs 持久化走 setting.toml（toml++，与 AppSettings 同源）

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

namespace reading {

// ============================================================
// F8 AutoScrollController
// ============================================================
void AutoScrollController::set_speed_px_per_sec(float v) {
    speed_ = std::clamp(v, 0.0f, 4000.0f);
}

void AutoScrollController::set_enabled(bool on) {
    enabled_ = on;
    if (!on) accumPx_ = 0.0f;
}

void AutoScrollController::pause() { manualPaused_ = true; }
void AutoScrollController::resume() {
    manualPaused_ = false;
    lastInteractMs_ = -1;
}

void AutoScrollController::note_interaction(int64_t now_ms) {
    lastInteractMs_ = now_ms;
}

void AutoScrollController::set_interaction_resume_ms(int ms) {
    resumeAfterMs_ = std::max(0, ms);
}

void AutoScrollController::reset() {
    accumPx_ = 0.0f;
    manualPaused_ = false;
    lastInteractMs_ = -1;
}

AutoScrollController::TickResult AutoScrollController::tick(
    double dt_sec, int64_t now_ms,
    float viewport_h, float content_h, float scroll_y) {
    TickResult r;
    if (!enabled_) { r.paused = true; return r; }
    if (manualPaused_) { r.paused = true; return r; }
    // 交互临时暂停：最后一次交互后 resumeAfterMs 内不滚动。
    if (lastInteractMs_ >= 0 && resumeAfterMs_ > 0 &&
        now_ms - lastInteractMs_ < static_cast<int64_t>(resumeAfterMs_)) {
        r.paused = true;
        return r;
    }

    const float maxScroll = std::max(0.0f, content_h - viewport_h);
    if (scroll_y >= maxScroll - 0.5f) {
        // 已在底部：不产生位移，直接通知宿主安全衔接下一章/页。
        r.hit_bottom = true;
        return r;
    }

    if (dt_sec < 0.0) dt_sec = 0.0;
    if (dt_sec > 0.1) dt_sec = 0.1;   // 后台切换/卡顿后避免大步跳变
    accumPx_ += speed_ * static_cast<float>(dt_sec);
    float dy = std::floor(accumPx_);
    accumPx_ -= dy;
    if (dy <= 0.0f) return r;

    const float remain = maxScroll - scroll_y;
    if (dy >= remain) {
        dy = std::max(0.0f, remain);
        r.hit_bottom = true;
    }
    r.dy = dy;
    return r;
}

// ============================================================
// F6 双页 spread 几何
// ============================================================
int spread_count(int page_count, bool cover_offset) {
    if (page_count <= 0) return 1;
    if (cover_offset) {
        const int rest = page_count - 1;
        return 1 + (rest > 0 ? (rest + 1) / 2 : 0);  // ceil(rest/2)
    }
    return (page_count + 1) / 2;
}

int first_page_of_spread(int spread_index, bool cover_offset) {
    if (spread_index < 0) return -1;
    if (cover_offset) {
        if (spread_index == 0) return 0;
        return 2 * spread_index - 1;   // s=1 -> 1, s=2 -> 3
    }
    return 2 * spread_index;
}

int spread_index_for_page(int page, bool cover_offset) {
    if (page < 0) return 0;
    if (cover_offset) {
        if (page == 0) return 0;
        return 1 + (page - 1) / 2;
    }
    return page / 2;
}

int spread_row_pages(int row_index, int page_count, bool cover_offset, int out_pages[2]) {
    out_pages[0] = out_pages[1] = -1;
    if (page_count <= 0 || row_index < 0) return 0;
    const int first = first_page_of_spread(row_index, cover_offset);
    if (first < 0 || first >= page_count) return 0;
    int n = 0;
    out_pages[n++] = first;
    // 封面行不与第 1 页配对（second 置为越界值即可）。
    const int second = (cover_offset && row_index == 0) ? page_count : first + 1;
    if (second < page_count) out_pages[n++] = second;
    return n;
}

SpreadRowLayout compute_spread_row(float view_w, const int pages[2], const float aspects[2],
                                   int slot_count, bool rtl, float gap) {
    SpreadRowLayout out;
    const float margin = std::max(4.0f, gap);
    const float availW = std::max(1.0f, view_w - 2.0f * margin);
    const float slotW = (availW - gap) * 0.5f;
    const int n = std::clamp(slot_count, 0, 2);
    out.slot_count = n;
    float drawH[2] = {0.0f, 0.0f};
    float maxH = 0.0f;
    for (int i = 0; i < n; ++i) {
        const float a = aspects[i];
        drawH[i] = a > 0.0f ? slotW / a : 0.0f;
        maxH = std::max(maxH, drawH[i]);
    }
    out.row_h = maxH + 2.0f * margin;
    for (int i = 0; i < n; ++i) {
        SpreadSlot s;
        s.page = pages[i];
        s.primary = (i == 0);
        const bool known = drawH[i] > 0.0f;
        s.w = known ? slotW : 0.0f;
        s.h = drawH[i];
        // 先读位：LTR 左槽 / RTL 右槽；单页行恒占先读位。
        const float slotX = rtl ? (i == 0 ? margin + slotW + gap : margin)
                                : (i == 0 ? margin : margin + slotW + gap);
        s.x = slotX;
        s.y = margin + (maxH - drawH[i]) * 0.5f;
        out.slots[i] = s;
    }
    return out;
}

SpreadLayout compute_spread(int page_count, float view_w, float view_h,
                            float page_aspect, bool cover_offset, bool rtl,
                            bool fit_width, int spread_index, float gap) {
    SpreadLayout out;
    out.spread_count = spread_count(page_count, cover_offset);
    out.spread_index = std::clamp(spread_index, 0, out.spread_count - 1);

    const float margin = std::max(4.0f, gap);
    const float availW = std::max(1.0f, view_w - 2.0f * margin);
    const float availH = std::max(1.0f, view_h - 2.0f * margin);
    const float slotW = (availW - gap) * 0.5f;
    const float slotH = availH;

    // 收集本 spread 的页（最多 2 页）；末页奇数时对侧为 -1 空白。
    // 封面偏移模式下 spread0 仅封面单页（其后才是 (1,2)(3,4)… 配对），不与第 1 页配对。
    int pages[2] = {-1, -1};
    const int n = spread_row_pages(out.spread_index, page_count, cover_offset, pages);
    const bool single = (n == 1);
    out.cover_single = single && cover_offset && out.spread_index == 0;

    // 槽位矩形（LTR：先读位=左；RTL：先读位=右）。
    auto slot_rect = [&](int slot_index /*0=先读位,1=次位*/) -> std::pair<float, float> {
        if (rtl) {
            // 先读位在右，次位在左。
            return slot_index == 0
                       ? std::make_pair(margin + slotW + gap, margin)
                       : std::make_pair(margin, margin);
        }
        return slot_index == 0
                   ? std::make_pair(margin, margin)
                   : std::make_pair(margin + slotW + gap, margin);
    };

    for (int i = 0; i < n; ++i) {
        const int page = pages[i];
        // 单页（封面/末页）始终放先读位；双页时 i=0 先读位、i=1 次位。
        const int slotIndex = single ? 0 : i;
        auto [sx, sy] = slot_rect(slotIndex);
        SpreadSlot s;
        s.page = page;
        s.cover = out.cover_single && i == 0;
        s.primary = (slotIndex == 0);

        float drawW = slotW, drawH = slotH;
        if (page_aspect > 0.0f) {
            // page_aspect = 页宽/页高。槽位本身已按视口留白算出，「适宽优先」在固定
            // 槽位里与 contain 同解（宽填满即高 = slotW/aspect，超高必然同时触到 slotH 界），
            // 因此两条分支合并为一条，避免看似可选实则无效的参数。
            (void)fit_width;
            const float scale = std::min(slotW / page_aspect, slotH);
            drawW = page_aspect * scale;
            drawH = 1.0f * scale;
        }
        s.w = drawW;
        s.h = drawH;
        s.x = sx + (slotW - drawW) * 0.5f;
        s.y = sy + (slotH - drawH) * 0.5f;
        out.slots.push_back(s);
    }
    return out;
}

// ============================================================
// F18 竖排
// ============================================================
std::u32string decode_utf8(const std::string& utf8) {
    std::u32string out;
    out.reserve(utf8.size());
    for (size_t i = 0; i < utf8.size();) {
        unsigned char b = static_cast<unsigned char>(utf8[i]);
        uint32_t cp = 0;
        int len = 1;
        if (b < 0x80) { cp = b; len = 1; }
        else if ((b & 0xE0) == 0xC0) { cp = b & 0x1F; len = 2; }
        else if ((b & 0xF0) == 0xE0) { cp = b & 0x0F; len = 3; }
        else if ((b & 0xF8) == 0xF0) { cp = b & 0x07; len = 4; }
        else { out.push_back(U'\uFFFD'); ++i; continue; }
        bool ok = true;
        for (int k = 1; k < len; ++k) {
            if (i + k >= utf8.size() ||
                (static_cast<unsigned char>(utf8[i + k]) & 0xC0) != 0x80) {
                ok = false; break;
            }
            cp = (cp << 6) | (static_cast<unsigned char>(utf8[i + k]) & 0x3F);
        }
        if (!ok) { out.push_back(U'\uFFFD'); ++i; continue; }
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
            out.push_back(U'\uFFFD');
        } else {
            out.push_back(static_cast<char32_t>(cp));
        }
        i += static_cast<size_t>(len);
    }
    return out;
}

void decode_utf8_offsets(const std::string& utf8, std::u32string& out,
                         std::vector<std::size_t>& offsets) {
    out.clear();
    offsets.clear();
    out.reserve(utf8.size());
    offsets.reserve(utf8.size());
    std::size_t i = 0;
    while (i < utf8.size()) {
        const std::size_t start = i;
        const unsigned char b = static_cast<unsigned char>(utf8[i]);
        char32_t cp = 0;
        std::size_t len = 1;
        if (b < 0x80) { cp = b; }
        else if ((b & 0xE0) == 0xC0) { cp = b & 0x1F; len = 2; }
        else if ((b & 0xF0) == 0xE0) { cp = b & 0x0F; len = 3; }
        else if ((b & 0xF8) == 0xF0) { cp = b & 0x07; len = 4; }
        else { out.push_back(U'�'); offsets.push_back(start); ++i; continue; }
        bool ok = true;
        for (std::size_t k = 1; k < len; ++k) {
            if (i + k >= utf8.size() ||
                (static_cast<unsigned char>(utf8[i + k]) & 0xC0) != 0x80) {
                ok = false;
                break;
            }
            cp = (cp << 6) | (static_cast<unsigned char>(utf8[i + k]) & 0x3F);
        }
        if (!ok || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
            out.push_back(U'�');
            offsets.push_back(start);
            ++i;
            continue;
        }
        out.push_back(static_cast<char32_t>(cp));
        offsets.push_back(start);
        i += len;
    }
}

bool is_cjk_punctuation(uint32_t cp) {
    // CJK 标点/全角符号常见区间（含竖排标点）。
    if (cp >= 0x3000 && cp <= 0x303F) return true;  // CJK 符号和标点（。、「」等）
    if (cp >= 0xFF00 && cp <= 0xFFEF) return true;  // 全角形式（，：；！？等）
    switch (cp) {
        case 0x2014: case 0x2026: case 0x2018: case 0x2019:
        case 0x201C: case 0x201D: case 0x2022: return true;
        default: return false;
    }
}

uint32_t vertical_punct_form(uint32_t cp) {
    switch (cp) {
        case 0xFF0C: return 0xFE10;  // ，
        case 0x3001: return 0xFE11;  // 、
        case 0x3002: return 0xFE12;  // 。
        case 0xFF1A: return 0xFE13;  // ：
        case 0xFF1B: return 0xFE14;  // ；
        case 0xFF01: return 0xFE15;  // ！
        case 0xFF1F: return 0xFE16;  // ？
        case 0x2026: return 0xFE19;  // …
        case 0x2014: case 0x2015: return 0xFE31;  // ——
        case 0xFF08: return 0xFE35;  // （
        case 0xFF09: return 0xFE36;  // ）
        case 0xFF5B: return 0xFE37;  // ｛
        case 0xFF5D: return 0xFE38;  // ｝
        case 0x3014: return 0xFE39;  // 〔
        case 0x3015: return 0xFE3A;  // 〕
        case 0x3010: return 0xFE3B;  // 【
        case 0x3011: return 0xFE3C;  // 】
        case 0x300A: return 0xFE3D;  // 《
        case 0x300B: return 0xFE3E;  // 》
        case 0x3008: return 0xFE3F;  // 〈
        case 0x3009: return 0xFE40;  // 〉
        case 0x300C: return 0xFE41;  // 「
        case 0x300D: return 0xFE42;  // 」
        case 0x300E: return 0xFE43;  // 『
        case 0x300F: return 0xFE44;  // 』
        case 0xFF3B: return 0xFE47;  // ［
        case 0xFF3D: return 0xFE48;  // ］
        default: return 0;
    }
}

bool is_vertical_rotatable_punct(uint32_t cp) {
    switch (cp) {
        case 0xFF08: case 0xFF09: case 0xFF5B: case 0xFF5D:
        case 0x3014: case 0x3015: case 0x3010: case 0x3011:
        case 0x300A: case 0x300B: case 0x3008: case 0x3009:
        case 0x300C: case 0x300D: case 0x300E: case 0x300F:
        case 0xFF3B: case 0xFF3D:
        case 0x2018: case 0x2019: case 0x201C: case 0x201D:
        case 0x2014: case 0x2015: case 0x2026:
            return true;
        default:
            return false;
    }
}

uint32_t vertical_form_base(uint32_t cp) {
    switch (cp) {
        case 0xFE10: return 0xFF0C;
        case 0xFE11: return 0x3001;
        case 0xFE12: return 0x3002;
        case 0xFE13: return 0xFF1A;
        case 0xFE14: return 0xFF1B;
        case 0xFE15: return 0xFF01;
        case 0xFE16: return 0xFF1F;
        case 0xFE19: return 0x2026;
        case 0xFE31: return 0x2014;
        case 0xFE35: return 0xFF08;
        case 0xFE36: return 0xFF09;
        case 0xFE37: return 0xFF5B;
        case 0xFE38: return 0xFF5D;
        case 0xFE39: return 0x3014;
        case 0xFE3A: return 0x3015;
        case 0xFE3B: return 0x3010;
        case 0xFE3C: return 0x3011;
        case 0xFE3D: return 0x300A;
        case 0xFE3E: return 0x300B;
        case 0xFE3F: return 0x3008;
        case 0xFE40: return 0x3009;
        case 0xFE41: return 0x300C;
        case 0xFE42: return 0x300D;
        case 0xFE43: return 0x300E;
        case 0xFE44: return 0x300F;
        case 0xFE47: return 0xFF3B;
        case 0xFE48: return 0xFF3D;
        default: return 0;
    }
}

bool html_has_vertical_unsupported(const std::string& html) {
    static const char* kTags[] = {"img", "image", "svg", "table", "math",
                                  "picture", "object", "canvas", "video"};
    for (std::size_t i = 0; i + 1 < html.size(); ++i) {
        if (html[i] != '<') continue;
        const std::size_t j = i + 1;
        if (j >= html.size()) break;
        if (html[j] == '/' || html[j] == '!' || html[j] == '?') continue;
        for (const char* tag : kTags) {
            std::size_t k = 0;
            while (tag[k] && j + k < html.size()) {
                const unsigned char c = static_cast<unsigned char>(html[j + k]);
                const char lc = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
                if (lc != tag[k]) break;
                ++k;
            }
            if (!tag[k]) {
                const char nxt = (j + k < html.size()) ? html[j + k] : ' ';
                if (nxt == '>' || nxt == '/' || nxt == ' ' || nxt == '\t' || nxt == '\n' || nxt == '\r')
                    return true;
            }
        }
    }
    return false;
}

bool is_kinsoku_no_start(uint32_t cp) {
    // 行首禁则（不得出现在一列的最顶部）：闭合标点 + 日文小假名 + 长音符号。
    switch (cp) {
        // 中文/全角闭合标点
        case 0x3002:  // 。
        case 0xFF0C:  // ，
        case 0x3001:  // 、
        case 0xFF1B:  // ；
        case 0xFF1A:  // ：
        case 0xFF1F:  // ？
        case 0xFF01:  // ！
        case 0xFF09:  // ）
        case 0x3011:  // 】
        case 0x300B:  // 》
        case 0x3015:  // 〕
        case 0x3009:  // 〉
        case 0x300D:  // 」
        case 0x300F:  // 』
        case 0x201D:  // ”
        case 0x2019:  // ’
        case 0x2026:  // …
        case 0x2014:  // —
        case 0xFF5E:  // ～
        case 0x30FB:  // ・
        case 0x30FC:  // ー（长音符号，竖排不居列首）
        // 日文平假名小假名/拗音（全量：あいうえお っ やゆよ わ ゕゖ）
        case 0x3041: case 0x3043: case 0x3045: case 0x3047: case 0x3049:
        case 0x3063: case 0x3083: case 0x3085: case 0x3087: case 0x308E:
        case 0x3095: case 0x3096:
        // 日文片假名小假名/拗音（アイウエオ ッ ヤユヨ ヮ ヵヶ ヷヸヹヺ）
        case 0x30A1: case 0x30A3: case 0x30A5: case 0x30A7: case 0x30A9:
        case 0x30C3: case 0x30E3: case 0x30E5: case 0x30E7: case 0x30EE:
        case 0x30F5: case 0x30F6: case 0x30F7: case 0x30F8:
        case 0x30F9: case 0x30FA:
        // 半角片假名小假名（ｧｨｩｪｫｬｭｮｯ）
        case 0xFF67: case 0xFF68: case 0xFF69: case 0xFF6A: case 0xFF6B:
        case 0xFF6C: case 0xFF6D: case 0xFF6E: case 0xFF6F:
            return true;
        default:
            return false;
    }
}

bool is_kinsoku_no_end(uint32_t cp) {
    // 行尾禁则（不得出现在一列的最底部）：开括号/开引号。
    switch (cp) {
        case 0xFF08:  // （
        case 0x3010:  // 【
        case 0x300A:  // 《
        case 0x3014:  // 〔
        case 0x3008:  // 〈
        case 0x300C:  // 「
        case 0x300E:  // 『
        case 0x201C:  // “
        case 0x2018:  // ‘
        case 0xFF5B:  // ｛
            return true;
        default:
            return false;
    }
}

namespace {
// G9：连续全角标点纵向步进压缩比例（首字满 em，后续标点半 em）。
constexpr float kPunctRepeatAdvanceEm = 0.5f;
// G8：悬挂突出量（em）。沿列内方向（纵向）突出列边界；优先落在页边留白/列间距内。
constexpr float kHangEm = 0.35f;
} // namespace

VerticalLayout layout_vertical(const std::u32string& text,
                               float col_height, float font_size,
                               float line_height, float col_gap,
                               float origin_right_x, bool upright_latin,
                               const IVerticalMetrics* metrics,
                               const std::vector<std::size_t>* source_offsets) {
    VerticalLayout out;
    if (font_size <= 0.0f || col_height <= 0.0f) return out;
    // 列内字进 = 1 em：与浏览器 Range 度量、JLReq 的「字送り」一致。旧实现用
    // `font_size * line_height` 当步进，把行距重复算进了字进——16 px 字号 + 1.5 行距
    // 排出来字进 24 px（1.5 em），整篇字距偏松、列数偏少。line-height 现在只决定
    // 列距（列与列的推进）：col_gap 由调用方按 `font_size * (line_height - 1)` 给出，
    // 传负值则在此按同一口径回退。
    const float stepY = font_size;
    const float colGap = col_gap >= 0.0f ? col_gap
                                         : font_size * (std::max(1.0f, line_height) - 1.0f);
    const float colW = font_size;                 // 全角 em 列宽
    const float topPad = font_size * 0.15f;
    const float hangPx = font_size * kHangEm;

    // 启发式步进比例：空格半 em；连续后续标点半 em；其余满 em。
    auto heuristic_advance_em = [&](char32_t cp, bool prev_punct) -> float {
        if (cp == U' ') return 0.5f;
        if (is_cjk_punctuation(cp) && prev_punct) return kPunctRepeatAdvanceEm;
        return 1.0f;
    };

    // 1) 先按列分段（阅读顺序：第一列 = 最右列）。
    struct ColBuf { std::vector<VerticalGlyph> glyphs; float y = 0.0f; };
    std::vector<ColBuf> cols;
    ColBuf cur;
    cur.y = topPad;
    bool prevPunct = false;
    bool indent_next = false;   // 段首字下げ（1em）待生效
    auto new_col = [&]() {
        if (!cur.glyphs.empty()) cols.push_back(std::move(cur));
        cur = ColBuf{};
        cur.y = topPad;
        prevPunct = false;
    };

    for (size_t i = 0; i < text.size(); ++i) {
        char32_t ch = text[i];
        if (ch == U'\n') {
            // 段落分隔：竖排里段落不是「换列」，而是段首字下げ后继续同一条列
            //（纸书竖排惯例）。旧实现每段换列，短段落会各占一列、列底大片空白。
            indent_next = !cur.glyphs.empty();
            continue;
        }
        if (ch == U'\r' || ch == U'\t') continue;
        if (ch == U' ') {
            // 半角空格：竖排中占半个 em 的纵向步进，不绘制。
            cur.y += stepY * 0.5f;
            prevPunct = false;
            if (cur.y > col_height) new_col();
            continue;
        }

        const bool punct = is_cjk_punctuation(ch);
        const float advHeuristic = stepY * heuristic_advance_em(ch, prevPunct);
        // 段首字下げ：只在一列已有内容时生效（列顶不缩进）；缩进后放不下则换列。
        if (indent_next) {
            indent_next = false;
            if (!cur.glyphs.empty()) {
                cur.y += stepY;
                if (cur.y + advHeuristic > col_height) new_col();
            }
        }

        // 常规字形：先判断当前列是否已放不下（换列判定只用启发式步进）。
        bool overflow = (cur.y + advHeuristic > col_height) && !cur.glyphs.empty();
        if (overflow) {
            if (is_kinsoku_no_start(ch)) {
                // 行首禁则：闭合标点/小假名不得居列首——追入当前列底部
                // （允许轻微越过 col_height，由宿主绘制不裁切），不换列。
            } else {
                new_col();
            }
        } else if (is_kinsoku_no_end(ch) && !cur.glyphs.empty()) {
            // 行尾禁则：开括号/开引号不得居列尾。若其后首个字形（或换行/文末）
            // 会使本列溢出，则在该 opening 之前换列，使其位于新列首（列首允许）。
            bool next_overflow = false;
            if (i + 1 >= text.size()) {
                // 文末开括号不另起孤列：留在列尾，由 G8 向下悬挂突出列底。
                next_overflow = false;
            } else {
                char32_t nx = text[i + 1];
                if (nx == U'\n' || nx == U'\r') {
                    next_overflow = true;
                } else {
                    float nextAdv = stepY * heuristic_advance_em(nx, punct);
                    next_overflow = (cur.y + advHeuristic + nextAdv > col_height);
                }
            }
            if (next_overflow) new_col();
        }

        // 度量解析：有回调走字体 metrics（G10①）；无回调走 Unicode 类别启发式。
        // 三回退先解析字形形式：替换后的竖排字形（vert 字形 / FE 表现形 / 旋转）
        // 本身已按竖排设计，不再套用句读的「墨迹靠右上」位移。
        VerticalFormResult vf;
        if (metrics && punct) vf = metrics->vertical_glyph_form(static_cast<uint32_t>(ch), font_size);
        VerticalPunctMetrics pm;
        if (vf.form != 0) {
            pm.advance_em = heuristic_advance_em(ch, prevPunct);
            pm.center_y_em = 0.0f;
            pm.side_em = 0.0f;
        } else if (metrics) {
            pm = metrics->vertical_metrics(static_cast<uint32_t>(ch), font_size);
        } else {
            pm.advance_em = heuristic_advance_em(ch, prevPunct);
            pm.center_y_em = punct ? 0.10f : 0.0f;  // 旧固定偏移作回退默认
            pm.side_em = 0.0f;
        }
        // G9：连续后续标点步进封顶半 em（provider 度量不得放宽压缩）。
        if (punct && prevPunct) pm.advance_em = std::min(pm.advance_em, kPunctRepeatAdvanceEm);
        const float adv = stepY * std::max(0.25f, pm.advance_em);

        VerticalGlyph g;
        g.cp = vf.form != 0 && vf.cp != 0 ? vf.cp : static_cast<uint32_t>(ch);
        g.gid = vf.glyph;
        g.form = vf.form;
        g.latin = !upright_latin && ch < 0x80;
        g.y = cur.y;
        g.dy = font_size * pm.center_y_em;          // G10① 列内居中（metrics 精调）
        g.dx = font_size * pm.side_em;              // 列宽方向靠侧对齐
        g.advance_em = pm.advance_em;
        g.source_offset = (source_offsets && i < source_offsets->size())
                              ? (*source_offsets)[i]
                              : i;   // 无索引时退化为码点序号（测试/旧调用方）
        cur.glyphs.push_back(g);
        cur.y += adv;
        prevPunct = punct;
    }
    if (!cur.glyphs.empty()) cols.push_back(std::move(cur));
    if (cols.empty()) return out;

    // G8 悬挂：列首闭合标点向上突出列顶外；列尾开括号向下突出列底外。
    // 突出量记录在 hang/dy；宿主绘制不得裁切（悬挂量落在页边留白/列间距内）。
    for (auto& c : cols) {
        if (!c.glyphs.empty()) {
            auto& first = c.glyphs.front();
            if (is_kinsoku_no_start(first.cp) || is_kinsoku_no_start(vertical_form_base(first.cp))) {
                first.hang = 1;
                first.dy -= hangPx;
            }
            auto& last = c.glyphs.back();
            if (is_kinsoku_no_end(last.cp) || is_kinsoku_no_end(vertical_form_base(last.cp))) {
                last.hang = 2;
                last.dy += hangPx;
            }
        }
    }

    // 2) 从右向左分配列 x（index 0 = 最右）。
    out.columns.resize(cols.size());
    float maxBottom = 0.0f;
    for (size_t i = 0; i < cols.size(); ++i) {
        VerticalColumn& vc = out.columns[i];
        vc.x = origin_right_x - colW - static_cast<float>(i) * (colW + colGap);
        vc.top = topPad;
        vc.bottom = cols[i].y;
        maxBottom = std::max(maxBottom, vc.bottom);
        vc.glyphs.reserve(cols[i].glyphs.size());
        for (auto& g : cols[i].glyphs) {
            g.x = vc.x;  // 字形左上角 x；宿主 draw_text 基线 = y + ascent
            vc.glyphs.push_back(std::move(g));
        }
    }
    out.column_width = colW;
    out.width = static_cast<float>(cols.size()) * colW +
                static_cast<float>(cols.size() - 1) * colGap;
    out.height = maxBottom;
    return out;
}

// ============================================================
// ① EPUB 流式双栏（水平 LTR 分栏，确定性几何，供离屏断言）
// ============================================================
FlowLayout layout_flow_columns(const std::u32string& text,
                               float col_width, float col_height,
                               float font_size, float line_height,
                               float col_gap, float origin_left_x,
                               bool upright_latin) {
    FlowLayout out;
    if (font_size <= 0.0f || col_width <= 0.0f || col_height <= 0.0f) return out;
    const float lineH = font_size * std::max(1.0f, line_height);
    const float padX = font_size * 0.10f;
    const float padY = font_size * 0.10f;

    struct ColBuf { std::vector<FlowGlyph> glyphs; float x = 0.0f; float y = 0.0f; };
    std::vector<ColBuf> cols;
    ColBuf cur;
    cur.x = padX;
    cur.y = padY;
    auto new_col = [&]() {
        if (!cur.glyphs.empty()) cols.push_back(std::move(cur));
        cur = ColBuf{};
        cur.x = padX;
        cur.y = padY;
    };
    auto new_line = [&]() {
        cur.x = padX;
        cur.y += lineH;
        if (cur.y + lineH > col_height) new_col();
    };

    for (char32_t ch : text) {
        if (ch == U'\n') { new_line(); continue; }
        if (ch == U'\r' || ch == U'\t') continue;
        if (ch == U' ') {
            cur.x += font_size * 0.5f;
            if (cur.x + font_size * 0.5f > col_width) new_line();
            continue;
        }
        // 字宽：CJK/全角 1em，ASCII 0.5em（与宿主 litehtml 近似口径一致）。
        const float adv = (ch < 0x80) ? font_size * 0.5f : font_size;
        if (cur.x + adv > col_width && cur.x > padX) new_line();
        if (cur.y + lineH > col_height && !cur.glyphs.empty()) new_col();

        FlowGlyph g;
        g.cp = static_cast<uint32_t>(ch);
        g.latin = !upright_latin && ch < 0x80;
        g.x = cur.x;
        g.y = cur.y;
        cur.glyphs.push_back(g);
        cur.x += adv;
    }
    if (!cur.glyphs.empty()) cols.push_back(std::move(cur));
    if (cols.empty()) return out;

    out.columns.resize(cols.size());
    float maxBottom = 0.0f;
    for (size_t i = 0; i < cols.size(); ++i) {
        FlowColumn& fc = out.columns[i];
        fc.x = origin_left_x + static_cast<float>(i) * (col_width + col_gap);
        fc.top = padY;
        fc.bottom = cols[i].y + lineH;
        maxBottom = std::max(maxBottom, fc.bottom);
        fc.glyphs.reserve(cols[i].glyphs.size());
        for (auto& g : cols[i].glyphs) {
            g.x += fc.x - padX;  // 列内相对 x → 视口绝对 x
            fc.glyphs.push_back(std::move(g));
        }
    }
    out.width = static_cast<float>(cols.size()) * col_width +
                static_cast<float>(cols.size() - 1) * col_gap;
    out.height = maxBottom;
    return out;
}

// ============================================================
// F5 FXL 适配
// ============================================================
FxlFit compute_fxl_fit(float page_w, float page_h,
                       float view_w, float view_h,
                       bool dual, float gap) {
    FxlFit f;
    f.dual = dual;
    if (page_w <= 0.0f || page_h <= 0.0f || view_w <= 0.0f || view_h <= 0.0f) {
        f.scale = 1.0f;
        f.page_w = page_w; f.page_h = page_h;
        f.draw_x = 0.0f; f.draw_y = 0.0f;
        f.slot_w = view_w; f.slot_h = view_h;
        return f;
    }
    const float margin = std::max(4.0f, gap);
    if (dual) {
        const float slotW = (view_w - 2.0f * margin - gap) * 0.5f;
        const float slotH = view_h - 2.0f * margin;
        f.slot_w = slotW; f.slot_h = slotH;
        f.scale = std::min(slotW / page_w, slotH / page_h);
        f.page_w = page_w * f.scale;
        f.page_h = page_h * f.scale;
        // 主槽 = 左槽（LTR；RTL 由宿主镜像），居中绘制。
        f.draw_x = margin + (slotW - f.page_w) * 0.5f;
        f.draw_y = margin + (slotH - f.page_h) * 0.5f;
    } else {
        f.slot_w = view_w - 2.0f * margin;
        f.slot_h = view_h - 2.0f * margin;
        f.scale = std::min(f.slot_w / page_w, f.slot_h / page_h);
        f.page_w = page_w * f.scale;
        f.page_h = page_h * f.scale;
        f.draw_x = margin + (f.slot_w - f.page_w) * 0.5f;
        f.draw_y = margin + (f.slot_h - f.page_h) * 0.5f;
    }
    return f;
}

SpreadLayout compute_fxl_spread(int spine_count, float view_w, float view_h,
                                float page_aspect, bool cover_offset, bool rtl,
                                int spread_index, float gap) {
    // 与 F6 漫画/PDF 双页完全同一套槽位几何：封面单页偏移、(1,2)(3,4) 配对、
    // RTL 先读位在右、末页奇数空白槽。FXL 每页原始尺寸统一由 page_aspect 表达。
    return compute_spread(spine_count, view_w, view_h, page_aspect,
                         cover_offset, rtl, /*fit_width=*/false,
                         spread_index, gap);
}

// ============================================================
// ReadingViewPrefs（setting.toml [reading_view] 节，plat::config_dir）
// ============================================================
namespace {

std::string settings_path() {
    return plat::config_dir() + srpaths::kSettingsFileName;
}

// 旧名配置文件：只在 setting.toml 缺失时作为读取源（迁移由 AppSettings 负责）。
std::string legacy_settings_path() {
    return plat::config_dir() + srpaths::kLegacySettingsFileName;
}

// 遗留独立 ini（迁移源；迁移成功后删除）
std::string legacy_prefs_path() {
    return plat::config_dir() + "reading_view.ini";
}

bool read_text_utf8(const std::string& path, std::string& out) {
    FILE* f = plat::fopen_utf8(path.c_str(), "rb");
    if (!f) return false;
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    std::fclose(f);
    return true;
}

bool write_text_utf8(const std::string& path, const std::string& data) {
    // 原子写：先落 .tmp 再 rename 覆盖，写一半崩溃不会损坏 setting.toml
    //（MSVC/Linux 的 fs::rename 均覆盖已有目标）。
    const std::string tmp = path + ".tmp";
    FILE* f = plat::fopen_utf8(tmp.c_str(), "wb");
    if (!f) return false;
    const bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    std::fclose(f);
    std::error_code ec;
    if (ok) std::filesystem::rename(plat::fs_path_from_utf8(tmp), plat::fs_path_from_utf8(path), ec);
    if (ec) {
        std::error_code rm_ec;
        std::filesystem::remove(plat::fs_path_from_utf8(tmp), rm_ec);
        return false;
    }
    return ok;
}

// 读 + 解析 setting.toml。返回：0=文件缺失（可新建）；1=解析成功；2=损坏
//（损坏时不得覆写整文件，防止 save() 截断用户其余配置）。
int load_settings_doc(toml::table& doc) {
    std::string text;
    // 旧名 setting.toml → setting.toml 的迁移由 AppSettings 负责；这里只在
    // 正式名缺失时回退读旧名，避免宿主迁移顺序未到时误判为「无配置」。
    std::error_code legacy_ec;
    const bool has_legacy = std::filesystem::exists(
        plat::fs_path_from_utf8(legacy_settings_path()), legacy_ec) && !legacy_ec;
    const bool read_ok = read_text_utf8(settings_path(), text) ||
                         (has_legacy && read_text_utf8(legacy_settings_path(), text));
    if (!read_ok) {
        // 读失败：仅当文件确实不存在才允许新建（返回 0）；文件存在但读不到
        // 按损坏处理（返回 2），防止瞬时异常时空 doc 覆盖其余配置节并误删旧 ini。
        std::error_code ec;
        const bool exists =
            std::filesystem::exists(plat::fs_path_from_utf8(settings_path()), ec) && !ec;
        return exists ? 2 : 0;
    }
    if (text.empty()) return 2;   // 存在但为空：坏写残留，不得覆写（配合 .tmp 原子写极罕见）
    try {
        doc = toml::parse(text);
        return 1;
    }
    catch (const std::exception&) {
        return 2;
    }
}

std::string prefs_section_for(const std::string& book_key) {
    if (book_key.empty()) return "reading_view";
    // FNV-1a 64-bit → 小写 hex：跨运行稳定、TOML bare key 安全（无路径分隔符）。
    unsigned long long h = 1469598103934665603ULL;
    for (unsigned char c : book_key) { h ^= c; h *= 1099511628211ULL; }
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx", h);
    return std::string("reading_view_") + buf;
}

// 从 [reading_view*] 表解析进 p（layout_mode 优先，缺键由 two_page/comic 归并；
// continuous 缺键从 [view] page_mode 派生）。返回是否命中表。
bool apply_rv_table(const toml::table& doc, const toml::table* rv,
                    ReadingViewPrefs& p) {
    if (!rv) return false;
    const int raw = (*rv)["layout_mode"].value_or<int>(-1);
    if (raw >= 0) {
        p.layout_mode = std::clamp(raw, 0, 3);
    } else if (auto tv = (*rv)["two_page"].value<int>()) {
        const auto* comic = doc["comic"].as_table();
        const bool comicRtl = comic ? (*comic)["rtl"].value_or<int>(0) != 0 : false;
        p.layout_mode = (*tv != 0) ? (comicRtl ? 3 : 2) : 0;
    }
    p.vertical = (*rv)["vertical"].value_or<int>(0) != 0;
    p.fxl_dual = (*rv)["fxl_dual"].value_or<int>(1) != 0;
    if (const auto cv = (*rv)["continuous"].value<int>()) {
        p.continuous = (*cv != 0);
    } else if (const auto* view = doc["view"].as_table();
               view && view->contains("page_mode")) {
        p.continuous = (*view)["page_mode"].value_or<int>(0) == 0;
    }
    p.sync_derived();
    return true;
}

void put_prefs_section(toml::table& doc, const ReadingViewPrefs& p,
                       const std::string& section) {
    toml::table rv;
    rv.insert_or_assign("layout_mode", p.layout_mode);   // A1：页布局四模式 0..3
    rv.insert_or_assign("two_page", p.two_page ? 1 : 0); // A2：过渡期双写（镜像 layout_mode!=0）
    rv.insert_or_assign("vertical", p.vertical ? 1 : 0);
    rv.insert_or_assign("fxl_dual", p.fxl_dual ? 1 : 0);
    // 分页设计 B：连续/分页正交布尔轴（缺键迁移见 load()）。
    rv.insert_or_assign("continuous", p.continuous ? 1 : 0);
    doc.insert_or_assign(section, std::move(rv));
}

}  // namespace

ReadingViewPrefs ReadingViewPrefs::load(const std::string& book_key,
                                        const std::string& legacy_key) {
    ReadingViewPrefs p;
    toml::table doc;
    const int st = load_settings_doc(doc);
    // P1：默认阅读模式仅作初始值来源——新装用户或 [reading_view] 缺相应键时，
    // 用 [general] default_* 初始化；下方显式 [reading_view] 键会覆盖，
    // 已有用户的现存选择不被改写。
    if (const auto* general = doc["general"].as_table()) {
        p.layout_mode = std::clamp(
            (*general)["default_layout_mode"].value_or<int>(0), 0, 3);
        p.continuous = (*general)["default_continuous"].value_or<int>(0) != 0;
        p.sync_derived();
    }
    // P1a：per-book 分节。空键 → 全局 [reading_view]（旧口径不变）；
    // 非空键 → [reading_view_<hash>]，缺节时回落读全局节作初值（未改过的书
    // 继承全局默认，且 dirty 保持 false 不会反向覆写）。
    const std::string section = prefs_section_for(book_key);
    if (st == 1) {
        if (apply_rv_table(doc, doc[section].as_table(), p)) return p;
        // B-1：身份键缺节时回落读旧版本按原始路径生成的节（升级兼容只读，
        // 不迁移不删除；下次用户改设置时 save() 自然写身份键新节）。
        if (!legacy_key.empty() && legacy_key != book_key) {
            const std::string legacy_section = prefs_section_for(legacy_key);
            if (legacy_section != section &&
                apply_rv_table(doc, doc[legacy_section].as_table(), p)) return p;
        }
        if (!book_key.empty() &&
            apply_rv_table(doc, doc["reading_view"].as_table(), p)) return p;
    }
    if (st == 2) return p;   // 配置损坏：按默认值，不做迁移（防覆写）
    // 旧 ini → toml 一次性迁移仅对全局（空键）执行；per-book 不做全局迁移。
    if (!book_key.empty()) return p;

    // 一次性迁移：setting.toml 无 [reading_view] 节时读旧 reading_view.ini，
    // 值并入 toml 后删除 ini（设置数据文件，位于用户配置目录）。
    ReadingViewPrefs legacy;
    bool have_legacy = false;
    if (FILE* f = plat::fopen_utf8(legacy_prefs_path().c_str(), "rb")) {
        char line[256];
        while (std::fgets(line, sizeof(line), f)) {
            std::string s(line);
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r' ||
                                 s.back() == ' ' || s.back() == '\t')) s.pop_back();
            size_t eq = s.find('=');
            if (eq == std::string::npos) continue;
            std::string k = s.substr(0, eq);
            auto trim = [](std::string t) {
                size_t a = t.find_first_not_of(" \t");
                size_t b = t.find_last_not_of(" \t");
                if (a == std::string::npos) return std::string();
                return t.substr(a, b - a + 1);
            };
            k = trim(k);
            const bool on = (trim(s.substr(eq + 1)) == "1" ||
                             trim(s.substr(eq + 1)) == "true" ||
                             trim(s.substr(eq + 1)) == "yes");
            if (k == "two_page") { legacy.two_page = on; have_legacy = true; }
            else if (k == "vertical") { legacy.vertical = on; have_legacy = true; }
            else if (k == "fxl_dual") { legacy.fxl_dual = on; have_legacy = true; }
        }
        std::fclose(f);
    }
    if (!have_legacy) return p;

    // A2：旧 ini 值就近归并为新模式（§3.1；st==1 时可读同文件 [comic] rtl）。
    {
        const auto* comic = doc["comic"].as_table();
        const bool comicRtl = comic ? (*comic)["rtl"].value_or<int>(0) != 0 : false;
        legacy.layout_mode = legacy.two_page ? (comicRtl ? 3 : 2) : 0;
    }

    if (st == 0) doc = toml::table{};
    put_prefs_section(doc, legacy, "reading_view");
    std::ostringstream oss;
    oss << toml::default_formatter(doc);
    if (write_text_utf8(settings_path(), oss.str())) {
        std::error_code ec;
        std::filesystem::remove(plat::fs_path_from_utf8(legacy_prefs_path()), ec);
    }
    return legacy;
}

// ============================================================
// 分页设计 B：单页严格分离 / 连续页带几何
// ============================================================
PageViewFit compute_single_page_view(float page_w, float page_h,
                                     float view_w, float view_h,
                                     float margin) {
    PageViewFit r;
    const float m = std::max(0.0f, margin);
    const float avail_w = std::max(1.0f, view_w - 2.0f * m);
    const float avail_h = std::max(1.0f, view_h - 2.0f * m);
    const float pw = std::max(1.0f, page_w);
    const float ph = std::max(1.0f, page_h);
    r.scale = std::min(avail_w / pw, avail_h / ph);   // contain：整页可见不裁剪
    r.w = pw * r.scale;
    r.h = ph * r.scale;
    // 在完整视口内居中（页小于视口时四周留白由背景填充，SumatraPDF 单页口径）。
    r.x = (view_w - r.w) * 0.5f;
    r.y = (view_h - r.h) * 0.5f;
    return r;
}

ContinuousStrip compute_continuous_strip(const std::vector<float>& page_heights) {
    ContinuousStrip s;
    s.pages.reserve(page_heights.size());
    float y = 0.0f;
    for (float h : page_heights) {
        const float hh = std::max(0.0f, h);   // 0 高页不产生空隙，边界仍严格相接
        s.pages.push_back(ContinuousPage{ y, hh });
        y += hh;
    }
    s.total_height = y;
    return s;
}

int continuous_page_at(const ContinuousStrip& strip, float y) {
    if (strip.pages.empty()) return 0;
    if (y <= 0.0f) return 0;
    // 页末坐标单调不减（页高可为 0），二分找第一个「y 落在该页内」的页：漫画/PDF
    // 大页数连续滚动时每帧调用，线性扫描会退化成 O(N)。
    const auto it = std::lower_bound(strip.pages.begin(), strip.pages.end(), y,
        [](const ContinuousPage& p, float v) { return p.top + p.height <= v; });
    if (it == strip.pages.end()) return static_cast<int>(strip.pages.size()) - 1;
    return static_cast<int>(it - strip.pages.begin());
}

float continuous_page_top(const ContinuousStrip& strip, int index) {
    if (strip.pages.empty()) return 0.0f;
    const int i = std::clamp(index, 0, static_cast<int>(strip.pages.size()) - 1);
    return strip.pages[i].top;
}

void ReadingViewPrefs::save(const std::string& book_key) const {
    // A1：落盘前派生镜像同步（two_page = layout_mode!=0），防止调用方只改
    // layout_mode 或只改 two_page 时双写键出现互相矛盾。
    ReadingViewPrefs p = *this;
    p.sync_derived();
    toml::table doc;
    const int st = load_settings_doc(doc);
    if (st == 2) return;   // 损坏：跳过保存（等 setting.toml 修复后由 AppSettings 落盘）
    if (st == 0) doc = toml::table{};
    put_prefs_section(doc, p, prefs_section_for(book_key));
    std::ostringstream oss;
    oss << toml::default_formatter(doc);
    // P1a：成功落盘后清脏；生产调用方 snapshot_save_active 仅在 dirty 时调 save，
    // 失败则保留 dirty 等下轮重试。save() 本身不检查 dirty（测试可直接调）。
    if (write_text_utf8(settings_path(), oss.str())) dirty = false;
}

// ------------------------------------------------------------
// C5/C6：spread / RTL 槽位矩形反算（纯几何）
// ------------------------------------------------------------
std::vector<SlotSel> map_rect_to_slots(const RectF& rect,
                                       const std::vector<RectF>& slots)
{
    std::vector<SlotSel> out;
    out.reserve(slots.size());
    for (size_t i = 0; i < slots.size(); ++i) {
        const RectF& s = slots[i];
        if (s.w <= 0.0f || s.h <= 0.0f || rect.w <= 0.0f || rect.h <= 0.0f) continue;
        const float ix1 = std::max(rect.x, s.x);
        const float iy1 = std::max(rect.y, s.y);
        const float ix2 = std::min(rect.x + rect.w, s.x + s.w);
        const float iy2 = std::min(rect.y + rect.h, s.y + s.h);
        if (ix2 <= ix1 || iy2 <= iy1) continue;
        out.push_back(SlotSel{ static_cast<int>(i), ix1 - s.x, iy1 - s.y,
                               ix2 - ix1, iy2 - iy1 });
    }
    return out;
}

// ------------------------------------------------------------
// cont：页族连续 clamp / 进度纯模型（无 wx / litehtml 依赖）
// ------------------------------------------------------------
namespace cont {

float band_max_scroll(float cur_h, float next_h, float vh, bool continuous_stack)
{
    // S-3：统一走单一上限出口（continuous_stack 旧参数等价于连续模式）。
    return scroll_limit(cur_h, next_h, vh,
                         continuous_stack ? ScrollMode::ChapterStream : ScrollMode::None);
}

float band_progress(int spine, float scroll, float cur_h, float vh,
                    bool has_next, int spine_count)
{
    if (spine_count <= 0) return 0.0f;
    const float h = std::max(1.0f, cur_h);
    // 末章没有下一页可续，可滚跨度只到章底；中间页按整页高线性插值。
    const float span = has_next ? h : std::max(1.0f, h - std::max(1.0f, vh));
    const float local = std::clamp(scroll / span, 0.0f, 1.0f);
    return std::clamp((static_cast<float>(spine) + local) /
                      static_cast<float>(spine_count), 0.0f, 1.0f);
}

} // namespace cont

} // namespace reading
