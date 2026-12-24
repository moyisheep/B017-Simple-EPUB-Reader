// CustomTheme.cpp — F7 自定义主题派生实现（见 CustomTheme.h）。
#include "CustomTheme.h"


#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

namespace custom_theme {

namespace {

std::uint8_t hex_byte(const std::string& h, std::size_t i)
{
    auto hv = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    const int hi = hv(h[i]);
    const int lo = hv(h[i + 1]);
    if (hi < 0 || lo < 0) return 0;
    return static_cast<std::uint8_t>((hi << 4) | lo);
}

// 线性通道混合：t=0 → a，t=1 → b。
ColorRGBA8 mix(const ColorRGBA8& a, const ColorRGBA8& b, float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    auto ch = [t](int x, int y) -> std::uint8_t {
        return static_cast<std::uint8_t>(std::lround(x + (y - x) * t));
    };
    return ColorRGBA8{255, ch(a.r, b.r), ch(a.g, b.g), ch(a.b, b.b)};
}

} // namespace

bool parse_hex(const std::string& s, ColorRGBA8& out)
{
    std::string h = s;
    // 去掉首尾空白与可选 '#'。
    while (!h.empty() && (h.front() == ' ' || h.front() == '\t')) h.erase(h.begin());
    while (!h.empty() && (h.back() == ' ' || h.back() == '\t' || h.back() == '\r' || h.back() == '\n'))
        h.pop_back();
    if (!h.empty() && h[0] == '#') h.erase(h.begin());

    if (h.size() == 6) {
        // 逐字节校验，避免 hex_byte 静默返回 0。
        for (char c : h)
            if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
        out = ColorRGBA8{255, hex_byte(h, 0), hex_byte(h, 2), hex_byte(h, 4)};
        return true;
    }
    if (h.size() == 3) {
        for (char c : h)
            if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
        // 3 位简写 #rgb → 每位重复翻倍（如 #abc → #aabbcc）。
        auto one = [](char c) -> std::uint8_t {
            if (c >= '0' && c <= '9') return static_cast<std::uint8_t>(c - '0');
            if (c >= 'a' && c <= 'f') return static_cast<std::uint8_t>(c - 'a' + 10);
            return static_cast<std::uint8_t>(c - 'A' + 10);
        };
        const std::uint8_t rr = static_cast<std::uint8_t>(one(h[0]) * 17);
        const std::uint8_t gg = static_cast<std::uint8_t>(one(h[1]) * 17);
        const std::uint8_t bb = static_cast<std::uint8_t>(one(h[2]) * 17);
        out = ColorRGBA8{255, rr, gg, bb};
        return true;
    }
    return false;
}

bool has_colors(const std::string& bg, const std::string& fg,
                const std::string& accent)
{
    ColorRGBA8 tmp;
    return parse_hex(bg, tmp) && parse_hex(fg, tmp) && parse_hex(accent, tmp);
}

ThemeTokens build(const ColorRGBA8& bg, const ColorRGBA8& fg, const ColorRGBA8& accent)
{
    // 语义色与三级灰取明暗最近的一档预设作基准：这三色不能由三主色混合得出，
    // 留空会让 text_muted 变成全透明（三级灰整片不可见）——v3 token 加入后
    // 曾因此让主页/统计页的辅助文字消失。
    const double lum = (0.2126 * bg.r + 0.7152 * bg.g + 0.0722 * bg.b) / 255.0;
    ThemeTokens t = theme::preset_tokens(lum < 0.5 ? theme::DARK : theme::LIGHT);
    t.text_muted = mix(fg, bg, 0.62f);
    t.window_bg = bg;
    t.text_primary = fg;
    t.text_secondary = mix(fg, bg, 0.45f);
    t.accent = accent;
    t.border = mix(bg, fg, 0.18f);
    t.hover_bg = mix(bg, accent, 0.12f);
    t.selection_bg = mix(bg, accent, 0.32f);
    t.find_popup_bg = bg;
    t.find_popup_border = mix(bg, fg, 0.22f);
    t.find_popup_focus = accent;
    t.status_bg = mix(bg, fg, 0.06f);
    t.content_bg = Color4F{bg.r / 255.0f, bg.g / 255.0f, bg.b / 255.0f, 1.0f};
    // v4 系统级语义：抬升面从自定义底色向正文色抬一小步（不套预设的绝对色），
    // 叠色按明暗取反，焦点环取自定义 accent。
    t.bg_elevated = mix(bg, fg, 0.06f);
    t.bg_row_active = mix(bg, fg, t.is_dark ? 0.16f : 0.07f);
    t.focus_ring = accent;
    t.shadow_rgb = ColorRGBA8{ 255, 0, 0, 0 };
    t.is_dark = lum < 0.5;
    // v4：hover 底改中性叠色（不向 accent 混），强调色只留给选中与焦点环。
    t.hover_bg = mix(bg, fg, lum < 0.5 ? 0.08f : 0.05f);
    // 目录三级文字栈 + 发丝线：按**本主题自己的 window_bg / bg_row_active** 单源派生，
    // 不读全局预设（否则自定义浅色主题会拿 Paper 档色配自己的底，实测 CR 3.86）。
    theme::derive_toc_tiers(t);
    // 控件边界：对窗底 ≥3.0（WCAG 1.4.11），最小混合比例反解。
    t.border_control = fg;
    for (int i = 1; i <= 24; ++i) {
        ColorRGBA8 c = mix(bg, fg, static_cast<float>(i) / 24.0f);
        if (theme::contrast_ratio(c, bg) >= 3.0f) { t.border_control = c; break; }
    }
    return t;
}

bool build_from_settings(const std::string& bg_hex, const std::string& fg_hex,
                         const std::string& accent_hex, ThemeTokens& out)
{
    ColorRGBA8 bg, fg, accent;
    if (!parse_hex(bg_hex, bg) || !parse_hex(fg_hex, fg) ||
        !parse_hex(accent_hex, accent))
        return false;
    out = build(bg, fg, accent);
    return true;
}

} // namespace custom_theme
