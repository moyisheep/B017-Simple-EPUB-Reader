// ReadingState.cpp —— 阅读状态根：字段表、指纹、唯一派生出口。
// 依赖仅标准库：Render/App/测试三个方向都能直接编译，不需要 litehtml/Skia。
#include "ReadingState.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace reading {
namespace {

// 指纹算法版本：样式生成或指纹口径变化时必须 +1，否则旧缓存（章高度表、
// 文档缓存）会以「键相同」为由复用上一口径的结果。
constexpr const char* kKeyVersion = "rs2";   // rs2：行高改按整数像素落地

std::uint64_t fnv1a64(const char* data, std::size_t n, std::uint64_t seed = 1469598103934665603ull)
{
    std::uint64_t h = seed;
    for (std::size_t i = 0; i < n; ++i) {
        h ^= static_cast<unsigned char>(data[i]);
        h *= 1099511628211ull;
    }
    return h;
}

// 浮点按显示精度量化：设置往返（TOML x100 编码 / 显示两位小数）不应产生
// 「值没变但键变了」的反复重排。
int quantize_x1000(float v)
{
    return static_cast<int>(v * 1000.0f + (v >= 0.0f ? 0.5f : -0.5f));
}

// CSS 字符串转义：只处理会破坏 "font-family:\"...\"" 的两个字符。
std::string css_quote(const std::string& s)
{
    std::string out;
    out.reserve(s.size() + 2);
    for (char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

} // namespace

// ------------------------------------------------------------
// 字段表
// ------------------------------------------------------------

unsigned effect_of(StateField f)
{
    switch (f) {
    // 版式 + 度量：改字号/行距/版心/字体族会同时改变断行与行高。
    case StateField::FontSize:
    case StateField::LineHeight:
    case StateField::DocumentWidth:
    case StateField::WidthMode:
    case StateField::FontFamily:
    case StateField::SizeOverride:
    case StateField::FamilyOverride:
    case StateField::ParaSpacing:
    case StateField::FirstLineIndent:
    case StateField::Justify:
        return kEffectRelayout | kEffectMeasure;
    // 度量 + 重绘：挤压不改 CSS，但改步进 → 断行与章高都要重算。
    case StateField::PunctCompress:
        return kEffectMeasure | kEffectRelayout;
    // 度量 + 重排：间隙进 advance_sum_css 后**会改变版式宽与断行**（Captain 2026-12-21 定：
    // 宁可重排，也不让盒宽与笔位不一致）。旧口径「只改笔位、不重排」的代价是开启后
    // 行末按 gap×边界数累积右移、命中/选区与字错开。
    case StateField::CjkLatinSpacing:
        return kEffectMeasure | kEffectRelayout;
    case StateField::Theme:
        return kEffectTheme;
    // 视图模式：文档需要按新模式重建，槽位/滚动口径也要重组。
    case StateField::LayoutMode:
    case StateField::Vertical:
    case StateField::Continuous:
        return kEffectRelayout | kEffectMeasure | kEffectView;
    // 界面缩放：1 CSS px 折多少设备像素 → 视口 DIP 变化 → 重排 + 视图重组。
    case StateField::WindowScale:
        return kEffectRelayout | kEffectView;
    case StateField::CssEnabled:
        return kEffectRelayout | kEffectMeasure;
    case StateField::Count:
        break;
    }
    return kEffectNone;
}

const char* field_name(StateField f)
{
    switch (f) {
    case StateField::FontSize: return "font_size";
    case StateField::LineHeight: return "line_height";
    case StateField::DocumentWidth: return "document_width";
    case StateField::WidthMode: return "width_mode";
    case StateField::FontFamily: return "font_family";
    case StateField::SizeOverride: return "size_override";
    case StateField::FamilyOverride: return "family_override";
    case StateField::ParaSpacing: return "para_spacing";
    case StateField::FirstLineIndent: return "first_line_indent";
    case StateField::Justify: return "justify";
    case StateField::CjkLatinSpacing: return "cjk_latin_spacing";
    case StateField::PunctCompress: return "punct_compress";
    case StateField::Theme: return "theme";
    case StateField::LayoutMode: return "layout_mode";
    case StateField::Vertical: return "vertical";
    case StateField::Continuous: return "continuous";
    case StateField::WindowScale: return "ui_scale";
    case StateField::CssEnabled: return "css_enabled";
    case StateField::Count: break;
    }
    return "?";
}

StateMask fields_of(unsigned effect)
{
    StateMask m = 0;
    for (int i = 0; i < kStateFieldCount; ++i)
        if (effect_of(static_cast<StateField>(i)) & effect) m |= field_bit(static_cast<StateField>(i));
    return m;
}

bool has_effect(StateMask changed, unsigned effect)
{
    return (changed & fields_of(effect)) != 0;
}

unsigned effects_of(StateMask changed)
{
    unsigned eff = kEffectNone;
    for (int i = 0; i < kStateFieldCount; ++i) {
        if (!(changed & field_bit(static_cast<StateField>(i)))) continue;
        eff |= effect_of(static_cast<StateField>(i));
    }
    return eff;
}

// ------------------------------------------------------------
// 值比较
// ------------------------------------------------------------

StateMask ReadingValues::diff(const ReadingValues& o) const
{
    StateMask m = 0;
    if (font_size != o.font_size) m |= field_bit(StateField::FontSize);
    if (quantize_x1000(line_height) != quantize_x1000(o.line_height))
        m |= field_bit(StateField::LineHeight);
    if (document_width != o.document_width) m |= field_bit(StateField::DocumentWidth);
    if (width_mode != o.width_mode) m |= field_bit(StateField::WidthMode);
    if (font_family != o.font_family || cjk_font != o.cjk_font)
        m |= field_bit(StateField::FontFamily);
    if (size_override != o.size_override) m |= field_bit(StateField::SizeOverride);
    if (family_override != o.family_override) m |= field_bit(StateField::FamilyOverride);
    if (para_spacing_px != o.para_spacing_px) m |= field_bit(StateField::ParaSpacing);
    if (quantize_x1000(first_line_indent_em) != quantize_x1000(o.first_line_indent_em))
        m |= field_bit(StateField::FirstLineIndent);
    if (justify != o.justify) m |= field_bit(StateField::Justify);
    if (quantize_x1000(cjk_latin_spacing_em) != quantize_x1000(o.cjk_latin_spacing_em))
        m |= field_bit(StateField::CjkLatinSpacing);
    if (punct_compress != o.punct_compress) m |= field_bit(StateField::PunctCompress);
    if (theme_id != o.theme_id) m |= field_bit(StateField::Theme);
    if (layout_mode != o.layout_mode) m |= field_bit(StateField::LayoutMode);
    if (vertical != o.vertical) m |= field_bit(StateField::Vertical);
    if (continuous != o.continuous) m |= field_bit(StateField::Continuous);
    if (ui_scale != o.ui_scale) m |= field_bit(StateField::WindowScale);
    if (css_enabled != o.css_enabled) m |= field_bit(StateField::CssEnabled);
    return m;
}

// ------------------------------------------------------------
// 指纹
// ------------------------------------------------------------

namespace {

// 版式字段的规范化串（只含 effect_of 含 Relayout/Measure 的字段）。
std::string layout_canonical(const ReadingValues& v)
{
    std::string s = kKeyVersion;
    s += "|l|fs=" + std::to_string(v.font_size);
    s += "|lh=" + std::to_string(quantize_x1000(v.line_height));
    s += "|dw=" + std::to_string(v.document_width);
    s += "|wm=" + std::to_string(v.width_mode);
    s += "|ff=" + v.font_family;
    s += "|cf=" + v.cjk_font;
    s += "|so=" + std::string(v.size_override ? "1" : "0");
    s += "|fo=" + std::string(v.family_override ? "1" : "0");
    s += "|ps=" + std::to_string(v.para_spacing_px);
    s += "|fi=" + std::to_string(quantize_x1000(v.first_line_indent_em));
    s += "|ju=" + std::string(v.justify ? "1" : "0");
    s += "|pc=" + std::string(v.punct_compress ? "1" : "0");
    // 中西文间隙会改变步进与断行，必须进版式键：否则改设置后 layout_key 不变、
    // 版式缓存命中而不重排，效果位却已宣告必须重排（SIMP-20 在集成树上抓到的漏项）。
    s += "|cg=" + std::to_string(quantize_x1000(v.cjk_latin_spacing_em));
    s += "|lm=" + std::to_string(v.layout_mode);
    s += "|vt=" + std::string(v.vertical ? "1" : "0");
    s += "|ct=" + std::string(v.continuous ? "1" : "0");
    s += "|us=" + std::to_string(v.ui_scale);
    s += "|cs=" + std::string(v.css_enabled ? "1" : "0");
    return s;
}

} // namespace

std::uint64_t layout_key(const ReadingValues& v)
{
    const std::string s = layout_canonical(v);
    return fnv1a64(s.data(), s.size());
}

std::uint64_t paint_key(const ReadingValues& v)
{
    std::string s = kKeyVersion;
    s += "|p|fs=" + std::to_string(v.font_size);
    s += "|ff=" + v.font_family;
    s += "|cg=" + std::to_string(quantize_x1000(v.cjk_latin_spacing_em));
    s += "|pc=" + std::string(v.punct_compress ? "1" : "0");
    s += "|th=" + std::to_string(v.theme_id);
    s += "|us=" + std::to_string(v.ui_scale);
    return fnv1a64(s.data(), s.size());
}

std::uint64_t theme_key(const ReadingValues& v)
{
    std::string s = kKeyVersion;
    s += "|t|th=" + std::to_string(v.theme_id);
    s += "|us=" + std::to_string(v.ui_scale);
    return fnv1a64(s.data(), s.size());
}

std::uint64_t book_key(const std::string& path, std::uint64_t file_size,
                       std::uint64_t file_mtime)
{
    std::string s = path;
    s += "|" + std::to_string(file_size);
    s += "|" + std::to_string(file_mtime);
    return fnv1a64(s.data(), s.size());
}

std::string book_key_hex(std::uint64_t key)
{
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(key));
    return std::string(buf);
}

// ------------------------------------------------------------
// 状态根
// ------------------------------------------------------------

void ReadingState::reset(const ReadingValues& values)
{
    m_current.values = values;
    m_current.generation = 1;
    m_current.changed = ~StateMask(0);   // 首帧：全字段视为变更，消费者据此全量构建
    m_current.layout = layout_key(values);
    m_current.paint = paint_key(values);
    m_current.theme = theme_key(values);
}

StateMask ReadingState::publish(const ReadingValues& values)
{
    if (m_current.generation == 0) {
        reset(values);
        return m_current.changed;
    }
    const StateMask changed = m_current.values.diff(values);
    if (changed == 0) return 0;   // 值没变：不动 generation，消费者无需重建
    m_current.values = values;
    ++m_current.generation;
    m_current.changed = changed;
    m_current.layout = layout_key(values);
    m_current.paint = paint_key(values);
    m_current.theme = theme_key(values);
    return changed;
}

// ------------------------------------------------------------
// 唯一派生出口：正文样式
// ------------------------------------------------------------

namespace {

// CSS 比值的最短写法：1.7 → "1.7"，17/15 → "1.133333"（去掉无意义的尾零）。
// 保留 6 位小数：正文行距的整数设备像素要靠这个比值折回去，3 位在 17 px 这类
// 字号上会把「整设备像素」打回小数（36/21.25 = 1.694118 → 1.694 差 0.0001 em）。
std::string css_ratio(double v)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.6f", v);
    std::string s(buf);
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s.empty() ? std::string("0") : s;
}

} // namespace

std::string build_typography_css(const ReadingValues& v, const std::string& body_margin,
                                 bool force_body_leading, float device_scale)
{
    // 行盒高必须先落到**整数设备像素**：16 px 字号配 1.7 倍是 27.2 DIP，再乘界面
    // 缩放（125% → 1.25、150% → 1.5）就变成 33.75 / 40.8 设备像素——基线本身会被
    // lround 落到整行（字形不糊），但**行距会在 40/41 之间交替**，静止态就看得出
    // 行与行不一样宽、滚动时整块抖 1 px。
    // 但**不能把这个整数行高写成绝对 px**：绝对值会被 h1/h2/行内大字号 span 原样
    // 继承，2em 标题的行盒仍是正文字号的行高，字形压进上下行（SIMP-53 实测
    // 行框/字形 = 0.716–0.735，四档字号全部重叠）。
    // 口径：写成**无单位倍数** r = 整数行高设备像素 ÷（字号 × scale）——
    //   正文：r × 字号 = 取整后的行高，仍是整数设备像素（SIMP-41 的保证不变）；
    //   h1 2em / 1.5em span：r × 自身字号，行盒随字号一起长（litehtml 侧对无单位
    //   line-height 按元素自身 font-size 计算：css_properties.cpp 的 units_none 分支）。
    // 倍数仍按原样存（兼容旧配置、竖排列距也读它）。
    const float px_per_dip = device_scale > 0.01f ? device_scale : 1.0f;
    const int line_h_dev = std::max(1, static_cast<int>(std::lround(
        static_cast<double>(v.line_height) * static_cast<double>(v.font_size) *
        static_cast<double>(px_per_dip))));
    const std::string line_h_css = css_ratio(static_cast<double>(line_h_dev) /
                                            (static_cast<double>(v.font_size) *
                                             static_cast<double>(px_per_dip)));
    // 拼接顺序与历史实现逐字节一致（见 tests/unit/test_reading_state.cpp 的
    // 期望串断言）：改顺序会让 cacheUserCss 比较失效，也会让旧 golden 无故变红。
    std::string css = "body{font-size:" + std::to_string(v.font_size) +
                      "px;line-height:" + line_h_css +
                      ";margin:" + body_margin + ";";
    // 家族串 = 西文族 → 中文字族 → 通用族（SIMP-19 口径）。拉丁字符命中第一族，
    // CJK 缺字自然落到第二族：这样「英文保持用户的 Georgia、中文用雅黑」不需要在
    // 渲染层做区段判断。行高口径取 SIMP-41 的 line_h_css（整设备像素取整后折回）。
    if (!v.font_family.empty() || !v.cjk_font.empty()) {
        css += "font-family:";
        bool first = true;
        auto add = [&](const std::string& fam) {
            if (fam.empty()) return;
            if (!first) css += ",";
            css += "\"" + css_quote(fam) + "\"";
            first = false;
        };
        add(v.font_family);
        if (v.cjk_font != v.font_family) add(v.cjk_font);
        css += ",serif;";
    }
    css += "}";
    if (v.family_override && (!v.font_family.empty() || !v.cjk_font.empty())) {
        // 强制覆盖时也要带上中文字族，否则「忽略书内字体」会把中文打回系统衬线。
        css += "body,p,li,div,span{font-family:";
        bool first = true;
        for (const std::string& fam : { v.font_family, v.cjk_font }) {
            if (fam.empty() || (!first && fam == v.font_family)) continue;
            if (!first) css += ",";
            css += "'" + css_quote(fam) + "'";
            first = false;
        }
        css += " !important;}";
    }
    if (v.size_override)
        css += "body,p,li,div,span{font-size:" + std::to_string(v.font_size) + "px !important;}";
    // 段距与首行缩进互斥：中文排版两种分段手段只用一种。开了段距就不缩进
    // （否则同一段既是 2 字缩进又有 12 px 段距，行首参差且段落感重复）。
    if (v.para_spacing_px > 0)
        css += "p{margin-top:" + std::to_string(v.para_spacing_px) + "px;}";
    // :where() 的优先级为 0：作者 CSS 声明了同名属性就以作者为准，这里只填空缺。
    else if (v.first_line_indent_em > 0)
        css += ":where(p){text-indent:" + std::to_string(v.first_line_indent_em) + "em;}";
    if (v.justify)
        css += ":where(body,p,li,div){text-align:justify;}";
    // 正文行距强制覆盖书内声明：多数 EPUB 自带 line-height 1.2–1.4，用户调了行距却
    // 看不出变化等于控件坏掉。范围必须收窄——
    //   覆盖：p / li，以及**纯文字 div**（:not(:has(块级子元素))，litehtml 实测支持
    //         :has；带块级子元素的标题容器、诗歌块、表格包装 div 都不匹配）；
    //   不覆盖：h1–h6 / pre / code / table 及其单元格（各自有垂直节奏）。
    // 别写成 `*` 或裸 `div`：那会把标题、诗歌、脚注的节奏一起抹平。
    if (force_body_leading) {
        const std::string lh = "line-height:" + line_h_css + " !important;";
        css += "p,li{" + lh + "}";
        css += "div:not(:has(p,div,ul,ol,table,pre,blockquote,h1,h2,h3,h4,h5,h6)){" + lh + "}";
    }
    return css;
}

float cjk_latin_gap_px(const ReadingValues& v)
{
    return v.cjk_latin_spacing_em * static_cast<float>(v.font_size);
}

// ------------------------------------------------------------
// 相邻全角标点挤压
// ------------------------------------------------------------

bool is_cjk_punct(std::uint32_t cp)
{
    // 只收「占一个全角格的标点」。刻意排除四类，否则会把正文压歪：
    //   * U+3000 表意空格 —— 是空白不是标点；
    //   * U+FF10–FF19 / U+FF21–FF3A / U+FF41–FF5A 全角数字与字母 —— 「ＡＢ」「１２」
    //     不是标点，压 0.5em 会读成半个字；
    //   * U+FF61–FF65 半角 CJK 标点 —— 本身就是半角，再压只剩 0.25em；
    //   * U+FFE0–FFE6 全角货币/符号 —— ￥￡ 不是标点。
    if (cp == 0x3000) return false;
    if (cp >= 0x3001 && cp <= 0x303F) return true;   // 、。〈〉《》「」『』【】etc.
    if (cp >= 0xFF01 && cp <= 0xFF0F) return true;   // ！＂＃…／
    if (cp >= 0xFF1A && cp <= 0xFF20) return true;   // ：；＜＝＞？＠
    if (cp >= 0xFF3B && cp <= 0xFF40) return true;   // ［＼］＾＿｀
    if (cp >= 0xFF5B && cp <= 0xFF60) return true;   // ｛｜｝～｡｢｣､･
    return false;
}

float punct_step_em(bool compress, std::uint32_t prev_cp, std::uint32_t cur_cp)
{
    if (!compress) return kPunctStepNormalEm;
    // 只有「上一个字也是全角标点」才压；行首/单个标点保持全角（避头尾与
    // 「。」单独占格的字形居中依赖 1em 步进）。
    if (prev_cp != 0 && is_cjk_punct(prev_cp) && is_cjk_punct(cur_cp))
        return kPunctStepCompressedEm;
    return kPunctStepNormalEm;
}

// ------------------------------------------------------------
// 书内覆盖层
// ------------------------------------------------------------

ReadingValues resolve(const ReadingValues& global, const BookOverride* ov)
{
    if (ov && ov->use_custom) return ov->values;
    return global;
}

} // namespace reading
