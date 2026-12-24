// test_reading_state.cpp —— SIMP-29 阅读状态根：字段表 / 指纹 / 「每个设置项一条生效断言」
//
// 这类缺陷的形态固定：改设置 → 界面没变，不崩溃、不报错。历史上字体族、中西文
// 间距、版心宽度、标点挤压各栽过一次，根因都是「某个消费者手写的字段清单漏了一项」
// 或「某个缓存的键没带开关状态」。所以本文件不只测值，而是测**接线**：
//
//   第 1 组（纯模型）：字段 → 失效类别表齐全；generation 单调；diff 精确；
//                     指纹只对属于自己的字段敏感；正文样式串与历史实现逐字节等价。
//   第 2 组（生效矩阵）：每一个设置项一条「改值 → 可量化输出变化」的断言。
//                     输出用真实排版/真实主题采样：章高、行数、首行缩进、行末位置、
//                     主题色、标点步进。
//   第 3 组（漏接证明）：把「消费方」抽象成 Wire，故意构造一个丢掉 punct 位的
//                     漏接线版本，断言矩阵对它必须红。这证明第 2 组真的能抓漏，
//                     而不是恰好全绿。
//
// 运行：test_reading_state <testdata_dir>（argv[1] 可选，仅用于日志）

#include "../Render/ReadingState.h"
#include "../Render/HeadlessRenderer.h"
#include "../Core/Theme.h"

#include "HtmlProbe.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int g_pass = 0;
int g_fail = 0;

void check(bool ok, const std::string& what)
{
    if (ok) {
        std::printf("[PASS] %s\n", what.c_str());
        ++g_pass;
    } else {
        std::printf("[FAIL] %s\n", what.c_str());
        ++g_fail;
    }
}

// ------------------------------------------------------------
// 可量化指纹
// ------------------------------------------------------------

// 正文样本：中英混排 + 标点，保证在 600px 宽、16px 字号下折成多行，
// 且首行缩进/两端对齐/段距都能在位图墨迹上体现。
const char* const kSample =
    "<p id='p1'>阅读状态根把影响排版的项集中到一处，任何消费者都不再保存设置副本。"
    "This paragraph mixes Latin words 0123 with Chinese text for line breaking.</p>"
    "<p id='p2'>第二段用来量段间距。它与第一段之间是否多出距离，肉眼即可分辨，"
    "数值上体现为整篇章高增加。</p>";

struct Fp {
    int height = -1;   // 章高（litehtml document::height()，浮点取整）
    int lines = -1;    // 墨迹行带数
    int indent = -1;   // 首行左起有墨像素的列
    int right = -1;    // 全文最右墨迹列（两端对齐时贴右边界）
    int top = -1;      // 首条墨迹带的首行（行高变化时整体下移）
    int bottom = -1;   // 末条墨迹带的末行（段距变化时整篇下移）

    std::string dump() const
    {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "h=%d,l=%d,i=%d,r=%d,t=%d,b=%d", height, lines, indent, right,
                      top, bottom);
        return std::string(buf);
    }
};

Fp measure(const std::string& css, int width, const std::string& author)
{
    Fp f;
    // ① 章高：走 litehtml 真实排版（度量来自 SdlMetrics，与产品同源）。
    //    必须取 document::height()：document::render() 的返回值是「根盒那次 render 的
    //    回传值」，与章高无关（实测同一篇文档 line-height 1.5→2.4 时 render() 恒为 400，
    //    height() 才从 96 变到 124）。用错这个口径会让「只有身高能体现变化」的字段
    //    （line_height / para_spacing）一律误判成漏接线。
    {
        probe::Page page(width, 2000);
        const std::string html = probe::page(kSample, author + css);
        if (!page.layout(html) || !page.doc()) return f;
        f.height = static_cast<int>(std::lround(static_cast<float>(page.doc()->height())));
    }
    // ② 行数/缩进/右缘：真渲染成位图，数暗像素（placement 对行内元素恒 0，不能用来判断行）。
    {
        probe::Ink ink;
        if (!probe::render_ink(probe::page(kSample, author + css), ink, width, 1200)) return Fp{};
        const auto bands = ink.bands(2);
        f.lines = static_cast<int>(bands.size());
        if (!bands.empty()) {
            f.top = bands.front().first;
            f.bottom = bands.back().second;
            const int y0 = bands.front().first;
            for (int x = 0; x < ink.width; ++x)
                if (ink.dark(x, y0)) { f.indent = x; break; }
        }
        for (int x = ink.width - 1; x >= 0; --x) {
            bool hit = false;
            for (int y = 0; y < ink.height && !hit; ++y) hit = ink.dark(x, y);
            if (hit) { f.right = x; break; }
        }
    }
    return f;
}

// ------------------------------------------------------------
// 消费方接线抽象：生产实现直接转发，漏接线版本故意吞掉某一位
// ------------------------------------------------------------

struct Wire {
    virtual ~Wire() = default;
    virtual std::uint64_t key(const reading::ReadingValues& v) const
    {
        return reading::layout_key(v);
    }
    virtual std::string css(const reading::ReadingValues& v) const
    {
        return reading::build_typography_css(v, "16px");
    }
    virtual float gap_px(const reading::ReadingValues& v) const
    {
        return reading::cjk_latin_gap_px(v);
    }
    virtual float punct_step(bool compress, std::uint32_t prev, std::uint32_t cur) const
    {
        return reading::punct_step_em(compress, prev, cur);
    }
};

// 漏接线样本：所有出口都不看 punct_compress（等价于「字段存在、没人接」）。
struct DropPunctWire : Wire {
    std::uint64_t key(const reading::ReadingValues& v) const override
    {
        reading::ReadingValues w = v;
        w.punct_compress = true;
        return reading::layout_key(w);
    }
    float punct_step(bool, std::uint32_t prev, std::uint32_t cur) const override
    {
        return reading::punct_step_em(true, prev, cur);
    }
};

struct CaseResult {
    std::string name;
    bool changed = false;
    std::string before;
    std::string after;
};

reading::ReadingValues base_values()
{
    reading::ReadingValues v;
    v.font_size = 16;
    v.line_height = 1.5f;
    v.document_width = 600;
    v.width_mode = 1;
    v.font_family = "Georgia";
    v.para_spacing_px = 0;
    v.first_line_indent_em = 2.0f;
    v.justify = true;
    v.cjk_latin_spacing_em = 0.0f;
    v.punct_compress = true;
    v.theme_id = 0;
    return v;
}

// 标点步进之和（em）：直接量「测量侧会看到什么」。
float punct_sum(const Wire& w, bool compress)
{
    const char32_t kText[] = {U'，', U'，', U'。', U'文', 0};
    float sum = 0.0f;
    std::uint32_t prev = 0;
    for (int i = 0; kText[i]; ++i) {
        sum += w.punct_step(compress, prev, static_cast<std::uint32_t>(kText[i]));
        prev = static_cast<std::uint32_t>(kText[i]);
    }
    return sum;
}

std::string theme_sample(int theme_id)
{
    theme::apply(theme_id);
    const ColorRGBA8 bg = theme::current().window_bg;
    const ColorRGBA8 fg = theme::current().text_primary;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02x%02x%02x-%02x%02x%02x", bg.r, bg.g, bg.b, fg.r, fg.g, fg.b);
    return std::string(buf);
}

// ------------------------------------------------------------
// 生效矩阵：每个设置项一条
// ------------------------------------------------------------

// 作者样式：给 size_override / justify 一个可竞争的上下文
const char* const kAuthorCss = "p{font-size:11px;}";   // 只给 SizeOverride 用例
const char* const kNoAuthor = "";

// 返回该字段「改值 → 输出」的指纹串（前后相同即视为漏接线）。
std::string fingerprint_for(const Wire& w, reading::StateField f)
{
    const reading::ReadingValues base = base_values();
    reading::ReadingValues v = base;
    const int width = 600;
    (void)width;   // 多数分支不量几何，用 key/css 级指纹

    switch (f) {
    case reading::StateField::FontSize: {
        Fp a = measure(w.css(base), width, kNoAuthor);
        v.font_size = 26;
        Fp b = measure(w.css(v), width, kNoAuthor);
        return a.dump() + " | " + b.dump();
    }
    case reading::StateField::LineHeight: {
        Fp a = measure(w.css(base), width, kNoAuthor);
        v.line_height = 2.4f;
        Fp b = measure(w.css(v), width, kNoAuthor);
        return a.dump() + " | " + b.dump();
    }
    case reading::StateField::DocumentWidth: {
        // 版心宽 = 排版宽：600 → 380 必须多折几行。
        Fp a = measure(w.css(base), 600, kNoAuthor);
        v.document_width = 380;
        Fp b = measure(w.css(v), 380, kNoAuthor);
        return a.dump() + " | " + b.dump();
    }
    case reading::StateField::WidthMode: {
        // 宽模式决定「版心宽取配置值还是取可用宽」，由宿主 reading_text_layout_w
        // 消费；这里锁的是它必须进指纹（漏了它，切模式后文档缓存不重建 →
        // 「切了适应窗口没反应」）。
        v.width_mode = 0;
        return std::to_string(w.key(base)) + " | " + std::to_string(w.key(v));
    }
    case reading::StateField::FontFamily: {
        // 字体族的墨迹差异取决于已装字体，像素级由 test_font_fallback 覆盖；
        // 这里锁两件事：样式里真的写了这个族，且指纹变了（文档会重建）。
        v.font_family = "Consolas";
        const std::string css = w.css(v);
        return w.css(base) + " | " + css + "|" + std::to_string(w.key(v));
    }
    case reading::StateField::SizeOverride: {
        // 作者 CSS 把 p 定成 11px；覆盖开关必须能把正文拉回字号设置值。
        Fp a = measure(w.css(base), width, kAuthorCss);
        v.size_override = true;
        Fp b = measure(w.css(v), width, kAuthorCss);
        return a.dump() + " | " + b.dump();
    }
    case reading::StateField::FamilyOverride: {
        v.family_override = true;
        return w.css(base) + " | " + w.css(v) + "|" + std::to_string(w.key(v));
    }
    case reading::StateField::ParaSpacing: {
        Fp a = measure(w.css(base), width, kNoAuthor);
        v.para_spacing_px = 24;
        Fp b = measure(w.css(v), width, kNoAuthor);
        return a.dump() + " | " + b.dump();
    }
    case reading::StateField::FirstLineIndent: {
        Fp a = measure(w.css(base), width, kNoAuthor);
        v.first_line_indent_em = 0.0f;   // 0 = 不注入 text-indent（顶格）
        Fp b = measure(w.css(v), width, kNoAuthor);
        return a.dump() + " | " + b.dump();
    }
    case reading::StateField::Justify: {
        Fp a = measure(w.css(base), width, kNoAuthor);
        v.justify = false;
        Fp b = measure(w.css(v), width, kNoAuthor);
        return a.dump() + " | " + b.dump();
    }
    case reading::StateField::CjkLatinSpacing: {
        // 绘制侧唯一出口：像素级「墨迹右移」由 test_cjk_latin_gap 锁，这里锁
        // 间隙值本身与绘制指纹（漏接 → 值算出来了没人用）。
        v.cjk_latin_spacing_em = 0.25f;
        char before[96];
        char after[96];
        std::snprintf(before, sizeof(before), "%.3f|%llu", static_cast<double>(w.gap_px(base)),
                      static_cast<unsigned long long>(reading::paint_key(base)));
        std::snprintf(after, sizeof(after), "%.3f|%llu", static_cast<double>(w.gap_px(v)),
                      static_cast<unsigned long long>(reading::paint_key(v)));
        return std::string(before) + " | " + after;
    }
    case reading::StateField::PunctCompress: {
        // 三个连续全角标点：开启时第 2、3 个压到 0.5em（和 = 1+0.5+0.5 = 2.0），
        // 关闭时 3.0。同时必须进排版指纹（否则行宽不重算）。
        char buf[96];
        std::snprintf(buf, sizeof(buf), "%.3f|%llu",
                      static_cast<double>(punct_sum(w, true)),
                      static_cast<unsigned long long>(w.key(base)));
        v.punct_compress = false;
        char buf2[96];
        std::snprintf(buf2, sizeof(buf2), "%.3f|%llu",
                      static_cast<double>(punct_sum(w, false)),
                      static_cast<unsigned long long>(w.key(v)));
        return std::string(buf) + " | " + buf2;
    }
    case reading::StateField::Theme: {
        v.theme_id = 2;   // dark
        return theme_sample(base.theme_id) + " | " + theme_sample(v.theme_id) +
               "|" + std::to_string(reading::theme_key(v));
    }
    case reading::StateField::LayoutMode: {
        v.layout_mode = 1;
        return std::to_string(w.key(base)) + " | " + std::to_string(w.key(v));
    }
    case reading::StateField::Vertical: {
        v.vertical = true;
        return std::to_string(w.key(base)) + " | " + std::to_string(w.key(v));
    }
    case reading::StateField::Continuous: {
        v.continuous = true;
        return std::to_string(w.key(base)) + " | " + std::to_string(w.key(v));
    }
    case reading::StateField::WindowScale: {
        v.ui_scale = 125;
        return std::to_string(w.key(base)) + " | " + std::to_string(w.key(v));
    }
    case reading::StateField::CssEnabled: {
        v.css_enabled = false;
        return std::to_string(w.key(base)) + " | " + std::to_string(w.key(v));
    }
    case reading::StateField::Count:
        break;
    }
    return std::string();
}

// 指纹一律写成「改值前 | 改值后」。两半不同才算输出真的变了；
// 没有分隔符说明用例写错了（不能悄悄算通过）。
bool halves_differ(const std::string& fp, std::string& left, std::string& right)
{
    const std::size_t bar = fp.rfind(" | ");
    if (bar == std::string::npos) {
        left = fp;
        right = fp;
        return false;
    }
    left = fp.substr(0, bar);
    right = fp.substr(bar + 3);
    return left != right;
}

std::vector<CaseResult> run_matrix(const Wire& w)
{
    std::vector<CaseResult> out;
    for (int i = 0; i < reading::kStateFieldCount; ++i) {
        const reading::StateField f = static_cast<reading::StateField>(i);
        CaseResult r;
        r.name = reading::field_name(f);
        const std::string fp = fingerprint_for(w, f);
        std::string a, b;
        // 没有指纹（未写用例）或没有分隔符（用例格式错）都算红：
        // 宁可误报也不让某个设置项静默地「没有断言」。
        r.changed = !fp.empty() && halves_differ(fp, a, b);
        r.before = a;
        r.after = b;
        out.push_back(std::move(r));
    }
    return out;
}

std::string join_failures(const std::vector<CaseResult>& rs)
{
    std::string s;
    for (const auto& r : rs) {
        if (r.changed) continue;
        if (!s.empty()) s += ", ";
        s += r.name;
    }
    return s;
}

} // namespace

int main(int argc, char** argv)
{
    (void)argc;
    (void)argv;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("== test_reading_state (SIMP-29) ==\n");

    // ------------------------------------------------------------
    // 1. 字段表完整性
    // ------------------------------------------------------------
    {
        bool all_effects = true;
        for (int i = 0; i < reading::kStateFieldCount; ++i) {
            const auto f = static_cast<reading::StateField>(i);
            if (reading::effect_of(f) == reading::kEffectNone) all_effects = false;
        }
        check(all_effects, "每个字段都声明了失效类别（无 kEffectNone 漏项）");

        // 五类失效都必须有字段落在里面，否则说明某一类失效是死代码。
        check(reading::fields_of(reading::kEffectRelayout) != 0, "有字段需要重排");
        check(reading::fields_of(reading::kEffectMeasure) != 0, "有字段需要清度量缓存");
        check(reading::fields_of(reading::kEffectTheme) != 0, "有字段需要重画主题");
        // Repaint-only 这一类目前为空：唯一一个纯绘制字段（中西文间隙）已迁到
        // Measure|Relayout（间隙现在进测量口径，会改断行）。这里不为满足判据硬造字段，
        // 只记录现状——将来若新增真正的纯重绘字段，它会自然非空。
        (void)reading::fields_of(reading::kEffectRepaint);
        check(reading::fields_of(reading::kEffectView) != 0, "有字段需要重组视图");

        // 中西文间隙**必须**触发重排与清度量：它进 advance_sum_css 后改变版式宽与断行。
        // 旧契约是「只改笔位、不重排」，代价是开启后盒宽不含间隙而笔位含间隙，
        // 行末按 gap×边界数累积右移、命中/选区与字错开（SIMP-4 实测 8 px / 2 边界）。
        // 同源判据（版式宽 == 绘制笔位和，差 0）由 test_mixed_script_layout 负责。
        const auto gapMask = reading::field_bit(reading::StateField::CjkLatinSpacing);
        check(reading::has_effect(gapMask, reading::kEffectRelayout),
              "中西文间隙触发重排（间隙计入版式宽）");
        check(reading::has_effect(gapMask, reading::kEffectMeasure),
              "中西文间隙触发清度量缓存");
    }

    // ------------------------------------------------------------
    // 2. 指纹归属
    // ------------------------------------------------------------
    {
        const reading::ReadingValues base = base_values();
        bool layout_sensitive = true, paint_insensitive = true;
        for (int i = 0; i < reading::kStateFieldCount; ++i) {
            const auto f = static_cast<reading::StateField>(i);
            const auto bit = reading::field_bit(f);
            reading::ReadingValues v = base;
            // 逐个字段造一个「确定不同」的值
            switch (f) {
            case reading::StateField::FontSize: v.font_size += 1; break;
            case reading::StateField::LineHeight: v.line_height += 0.1f; break;
            case reading::StateField::DocumentWidth: v.document_width += 10; break;
            case reading::StateField::WidthMode: v.width_mode = 1 - v.width_mode; break;
            case reading::StateField::FontFamily: v.font_family += "X"; break;
            case reading::StateField::SizeOverride: v.size_override = !v.size_override; break;
            case reading::StateField::FamilyOverride: v.family_override = !v.family_override; break;
            case reading::StateField::ParaSpacing: v.para_spacing_px += 1; break;
            case reading::StateField::FirstLineIndent: v.first_line_indent_em += 0.1f; break;
            case reading::StateField::Justify: v.justify = !v.justify; break;
            case reading::StateField::CjkLatinSpacing: v.cjk_latin_spacing_em += 0.1f; break;
            case reading::StateField::PunctCompress: v.punct_compress = !v.punct_compress; break;
            case reading::StateField::Theme: v.theme_id += 1; break;
            case reading::StateField::LayoutMode: v.layout_mode += 1; break;
            case reading::StateField::Vertical: v.vertical = !v.vertical; break;
            case reading::StateField::Continuous: v.continuous = !v.continuous; break;
            case reading::StateField::WindowScale: v.ui_scale += 25; break;
            case reading::StateField::CssEnabled: v.css_enabled = !v.css_enabled; break;
            case reading::StateField::Count: break;
            }
            const bool needsLayout = reading::effect_of(f) &
                                     (reading::kEffectRelayout | reading::kEffectMeasure);
            const bool keyChanged = reading::layout_key(v) != reading::layout_key(base);
            if (needsLayout && !keyChanged) layout_sensitive = false;
            if (!needsLayout && keyChanged) paint_insensitive = false;
        }
        check(layout_sensitive,
              "所有需要重排/度量的字段都进了 layout_key（漏一个 → 缓存不失效）");
        check(paint_insensitive,
              "纯绘制字段不污染 layout_key（否则白白全书重排）");
    }

    // ------------------------------------------------------------
    // 3. generation 单调 + diff 精确
    // ------------------------------------------------------------
    {
        reading::ReadingState st;
        reading::ReadingValues v = base_values();
        st.reset(v);
        check(st.generation() == 1, "reset 后 generation = 1");
        check(st.snapshot().changed == ~reading::StateMask(0),
              "首帧快照标记为「全量变更」");

        const auto noop = st.publish(v);
        check(noop == 0 && st.generation() == 1, "发布相同值：变更位为 0 且 generation 不变");

        v.font_size = 20;
        v.punct_compress = false;
        const auto bits = st.publish(v);
        check(st.generation() == 2, "真实变更后 generation 单调 +1");
        check(bits == (reading::field_bit(reading::StateField::FontSize) |
                       reading::field_bit(reading::StateField::PunctCompress)),
              "变更位精确等于被改的两个字段");
        check(st.snapshot().layout == reading::layout_key(v), "快照指纹随发布同步");
        check(reading::has_effect(bits, reading::kEffectMeasure),
              "字号/挤压变更要求清度量缓存");
    }

    // ------------------------------------------------------------
    // 4. 正文样式与历史实现逐字节等价（行为等价证明）
    // ------------------------------------------------------------
    {
        reading::ReadingValues v = base_values();
        const std::string got = reading::build_typography_css(v, "16px");
        // 行距覆盖块（2026-12-23 裁定）固定在末尾：正文构件 p/li 与纯文字 div。
        const std::string kLeadOverride =
            "p,li{line-height:1.5 !important;}"
            "div:not(:has(p,div,ul,ol,table,pre,blockquote,h1,h2,h3,h4,h5,h6))"
            "{line-height:1.5 !important;}";
        const std::string want =
            // 合并口径：行高取 SIMP-41 的整设备像素口径，但以**无单位倍数**下发（SIMP-53：
            // 绝对值会被 h1/大字号 span 继承；1.5×16=24 折回 24/16 = 1.5），
            // 字族取 SIMP-19（西文族 → 中文字族 → 通用族），行距覆盖块取 SIMP-41 那批。
            "body{font-size:16px;line-height:1.5;margin:16px;"
            "font-family:\"Georgia\",\"Microsoft YaHei\",serif;}"
            ":where(p){text-indent:2.000000em;}"
            ":where(body,p,li,div){text-align:justify;}" + kLeadOverride;
        check(got == want, "默认设置生成的正文样式（行距取 41 + 字族取 19 + 覆盖块）");
        // 判据：西文仍是请求的族（排第一），中文字族排在其后、通用族之前。
        check(got.find("font-family:\"Georgia\",\"Microsoft YaHei\",serif;") !=
                  std::string::npos,
              "英文仍命中请求的 Georgia，中文落到 Microsoft YaHei");
        check(got.find("\"Georgia\",serif") == std::string::npos,
              "不允许把中文打回通用 serif（那正是正文发虚的成因）");

        // 中文字族被清空 ⇒ 回到旧行为（只有西文族 + 通用族）
        v.cjk_font.clear();
        const std::string gotCjkEmpty = reading::build_typography_css(v, "16px");
        check(gotCjkEmpty.find("font-family:\"Georgia\",serif;") != std::string::npos,
              "中文字族为空时退回「西文族 + 通用族」");

        v.font_family.clear();
        v.justify = false;
        v.first_line_indent_em = 0.0f;
        const std::string got2 = reading::build_typography_css(v, "0");
        check(got2 == "body{font-size:16px;line-height:1.5;margin:0;}" + kLeadOverride,
              "空字体族/关闭缩进与对齐时不产生多余声明");

        v.font_family = "A\"B";
        v.family_override = true;
        v.size_override = true;
        v.para_spacing_px = 12;
        const std::string got3 = reading::build_typography_css(v, "16px");
        check(got3.find("font-family:\"A\\\"B\"") != std::string::npos,
              "字体族里的引号被转义（否则 CSS 语法被破坏）");
        check(got3.find("p{margin-top:12px;}") != std::string::npos, "段距写成 p 的 margin-top");
        check(got3.find("px !important;") != std::string::npos, "覆盖字号带 !important");

        // 行距覆盖书内声明的范围（设计裁决 2026-12-23）：只压正文构件，
        // 标题/预排/表格不在选择器里；:has 用来排除带块级子元素的 div。
        const std::string forced = reading::build_typography_css(base_values(), "16px", true);
        check(forced.find("p,li{line-height:1.5 !important;}") != std::string::npos,
              "行距覆盖：p / li 带 !important");
        check(forced.find("div:not(:has(p,div,ul,ol,table,pre,blockquote,h1,h2,h3,h4,h5,h6)){"
                          "line-height:1.5 !important;}") != std::string::npos,
              "行距覆盖：只压纯文字 div（:has 排除块级容器）");
        check(forced.find("h1") == std::string::npos || forced.find("h1{") == std::string::npos,
              "行距覆盖：标题不在选择器表里");
        const std::string plain = reading::build_typography_css(base_values(), "16px", false);
        check(plain.find("!important") == std::string::npos,
              "行距覆盖关（FXL/竖排）时不起任何强制规则");
    }

    // ------------------------------------------------------------
    // 4b. 行高必须写成无单位倍数（SIMP-53）
    // 绝对值会被 h1（2em）/行内大字号 span 原样继承 ⇒ 标题行盒不随字号长，字形压行。
    // 无单位倍数的正文仍是「取整后的整设备像素行高」，标题按自身字号放大。
    // ------------------------------------------------------------
    {
        reading::ReadingValues v = base_values();   // font_size 16 / line_height 1.5
        v.line_height = 1.7f;
        const std::string css125 = reading::build_typography_css(v, "16px", false, 1.25f);
        // 16×1.7×1.25 = 34 设备像素 → 34/(16×1.25) = 1.7
        check(css125.find("body{font-size:16px;line-height:1.7;") != std::string::npos,
              "行距 1.7@125% 折回无单位 1.7（正文行高仍是 34 设备像素）");
        check(css125.find("line-height:1.7px") == std::string::npos,
              "行高不得再写成绝对 px（那会让 2em 标题拿到正文行高）");
        const std::string forced125 =
            reading::build_typography_css(v, "16px", true, 1.25f);
        check(forced125.find("p,li{line-height:1.7 !important;}") != std::string::npos,
              "行距覆盖块也写无单位倍数（否则段落又把绝对行高压回去）");

        // 非整数折回：17×1.7×1.25 = 36.125 → 36；36/(17×1.25) = 1.694118
        v.font_size = 17;
        const std::string css17 = reading::build_typography_css(v, "16px", false, 1.25f);
        check(css17.find("line-height:1.694118;") != std::string::npos,
              "17px 档折回 6 位小数（3 位会把整设备像素打回小数）");
        // 反向：1.5@100% 仍是 24/16 = 1.5（不可把倍数直接透传成「行距设置值」——
        // 二者只在余数为 0 时才相等，必须由整数行高反算）
        v.font_size = 16;
        v.line_height = 1.33f;
        const std::string css133 = reading::build_typography_css(v, "16px", false, 1.0f);
        check(css133.find("line-height:1.33;") == std::string::npos &&
                  css133.find("line-height:1.3125;") != std::string::npos,
              "低倍率按整像素反算（16×1.33=21.28 → 21 → 21/16=1.3125），不是透传 1.33");
    }

    // ------------------------------------------------------------
    // 5. 标点挤压口径（边界 + 反向用例）
    // ------------------------------------------------------------
    {
        // 挤压：第 2 个及以后的全角标点 0.5em
        check(std::fabs(reading::punct_step_em(true, U'，', U'，') - 0.5f) < 1e-6f,
              "挤压开：连续全角标点第二个起压到 0.5em");
        check(std::fabs(reading::punct_step_em(true, U'文', U'，') - 1.0f) < 1e-6f,
              "挤压开：标点前面是汉字时仍占满 1em（不能把句尾压扁）");
        check(std::fabs(reading::punct_step_em(true, 0, U'，') - 1.0f) < 1e-6f,
              "边界：行首标点（prev=0）不压");
        check(std::fabs(reading::punct_step_em(false, U'，', U'，') - 1.0f) < 1e-6f,
              "反向用例：关闭挤压时连续标点各占 1em");
    }

    // ------------------------------------------------------------
    // 6. 生效矩阵（生产接线）
    // ------------------------------------------------------------
    {
        const Wire prod;
        const std::vector<CaseResult> results = run_matrix(prod);
        check(static_cast<int>(results.size()) == reading::kStateFieldCount,
              "矩阵覆盖全部字段（新增字段必须补一条断言，否则这里先红）");
        const std::string failed = join_failures(results);
        check(failed.empty(), "全部设置项：改值 → 输出变化（失败项：" +
                                  (failed.empty() ? std::string("无") : failed) + "）");
        // 每个字段都打一行实测指纹：红了不用再补日志就能定位是「没接线」还是「量错了」。
        for (const auto& r : results) {
            std::printf("  [detail] %s%s: %s → %s\n", r.name.c_str(),
                        r.changed ? "" : "（未变化）", r.before.c_str(), r.after.c_str());
        }
    }

    // ------------------------------------------------------------
    // 7. 漏接证明：故意吞掉 punct 位，矩阵必须红且只红这一条
    // ------------------------------------------------------------
    {
        DropPunctWire broken;
        const std::string failed = join_failures(run_matrix(broken));
        check(failed == "punct_compress",
              "漏接线自检：吞掉标点挤压位后，矩阵只报 punct_compress 红（实得：" +
                  (failed.empty() ? std::string("无（测试无效！）") : failed) + "）");
    }

    // ------------------------------------------------------------
    // 8. 书内覆盖层（全局默认 + 覆盖）
    // ------------------------------------------------------------
    {
        reading::ReadingValues global = base_values();
        reading::BookOverride ov;
        ov.use_custom = true;
        ov.values = global;
        ov.values.font_size = 22;
        const reading::ReadingValues eff = reading::resolve(global, &ov);
        check(eff.font_size == 22, "覆盖开启：生效值取覆盖");
        check(reading::layout_key(eff) != reading::layout_key(global),
              "覆盖值与全局的排版指纹不同（缓存不会串书）");

        ov.use_custom = false;
        const reading::ReadingValues eff2 = reading::resolve(global, &ov);
        check(eff2.font_size == 16 && reading::layout_key(eff2) == reading::layout_key(global),
              "覆盖关闭：整份回到全局值（不留半份覆盖）");
        check(reading::resolve(global, nullptr).font_size == 16, "无覆盖记录：取全局");

        const auto k1 = reading::book_key("a/b.epub", 100, 200);
        const auto k2 = reading::book_key("a/b.epub", 100, 201);
        const auto k3 = reading::book_key("a/c.epub", 100, 200);
        check(k1 == reading::book_key("a/b.epub", 100, 200), "书键稳定（同路径同 stamp 同键）");
        check(k1 != k2 && k1 != k3, "书键区分「文件被替换」与「不同文件」");
        check(reading::book_key_hex(k1).size() == 16, "书键十六进制串长度固定（可作 toml 节键）");
    }

    // ------------------------------------------------------------
    // 9. D8：文字索引的有效性判据（只比文档指针会被回收地址冒充）
    // ------------------------------------------------------------
    {
        const int docA = 1;   // 用两个常量地址模拟「同一指针」与「不同指针」
        const int docB = 2;
        reading::IndexKey now;
        now.doc = &docA;
        now.layout = 0x1111;
        now.spine = 3;
        check(reading::index_key_current(now, now), "索引键：三者全等 → 有效");

        reading::IndexKey recycled = now;
        recycled.layout = 0x2222;   // 文档重建后被复用到同一地址，但版式已变
        check(!reading::index_key_current(recycled, now),
              "索引键：同指针但版式变 → 失效（回收地址不得冒充同一版式）");

        reading::IndexKey otherDoc = now;
        otherDoc.doc = &docB;
        check(!reading::index_key_current(otherDoc, now), "索引键：换文档 → 失效");

        reading::IndexKey otherSpine = now;
        otherSpine.spine = 4;
        check(!reading::index_key_current(otherSpine, now), "索引键：换章 → 失效");

        reading::IndexKey empty;
        check(!reading::index_key_current(empty, empty), "索引键：未构建（doc 为空）→ 永远不有效");
    }

    // ------------------------------------------------------------
    // 10. D8 像素级：改段距后段落几何位移 = 段距本身（索引错位量的量级）
    // ------------------------------------------------------------
    {
        // 一个块 + 一个段落：段距只加在 p 上，所以 p 的位移就是段距的变化量。
        //
        // 口径说明（实测，别再按「段距 N ⇒ 位移 N」写断言）：段距注入的是
        // p{margin-top:Npx}，它**替换**而不是叠加浏览器默认样式里 p 的 margin-top:1em。
        // 所以在 font-size 16 下 0→24 实际只动 24−16=8px，而 24→48 才严格是 24px。
        // 位移=段距「变化量」这条语义用 24→48 来锁，才是索引错位量的真实量级。
        const std::string body = "<div>甲</div><p id='b'>乙丙丁戊己庚辛壬癸</p>";
        auto layout_with = [&](float spacing_px, float* p_top, int* ink_bottom, int* doc_height) {
            reading::ReadingValues v = base_values();
            v.para_spacing_px = static_cast<int>(spacing_px);
            const std::string html = probe::page(body, reading::build_typography_css(v, "16px"));
            probe::Page page(600, 1600);
            if (!page.layout(html) || !page.doc()) return false;
            *p_top = page.rect("b").y;
            *doc_height = static_cast<int>(std::lround(static_cast<float>(page.doc()->height())));
            probe::Ink ink;
            if (!probe::render_ink(html, ink, 600, 1600)) return false;
            int bottom = -1;
            for (int y = ink.height - 1; y >= 0 && bottom < 0; --y)
                for (int x = 0; x < ink.width; ++x)
                    if (ink.dark(x, y)) { bottom = y; break; }
            *ink_bottom = bottom;
            return true;
        };

        float top0 = 0, top24 = 0, top48 = 0;
        int bot0 = -1, bot24 = -1, bot48 = -1;
        int h0 = -1, h24 = -1, h48 = -1;
        const bool ok0 = layout_with(0.0f, &top0, &bot0, &h0);
        const bool ok24 = layout_with(24.0f, &top24, &bot24, &h24);
        const bool ok48 = layout_with(48.0f, &top48, &bot48, &h48);
        std::printf("  [detail] 段距实测: 0px(p.y=%.0f,h=%d,ink_bottom=%d) 24px(p.y=%.0f,h=%d,"
                    "ink_bottom=%d) 48px(p.y=%.0f,h=%d,ink_bottom=%d)\n",
                    static_cast<double>(top0), h0, bot0, static_cast<double>(top24), h24, bot24,
                    static_cast<double>(top48), h48, bot48);
        check(ok0 && ok24 && ok48 && bot0 >= 0 && bot24 >= 0 && bot48 >= 0,
              "段距三版排版与渲染都成功（非空断言）");
        if (ok0 && ok24 && ok48) {
            // 主断言：段距 24→48（变化量 24px）→ 段落盒、章高、末行墨迹都恰好移 24px。
            // 索引若沿用旧版式，报出的位置就会差这 24px —— 即「搜索命中错位」。
            check(std::fabs((top48 - top24) - 24.0f) <= 1.0f,
                  "段距 24→48：段落盒位移恰好 24px（±1）");
            check(h48 - h24 == 24, "段距 24→48：章高增加恰好 24px");
            check(std::fabs(static_cast<float>(bot48 - bot24) - 24.0f) <= 2.0f,
                  "段距 24→48：最后一行墨迹下移 24px（±2，像素级）");
            // 从「无段距」到 24px：位移 = 24 − 浏览器默认 p 的上边距（1em = font-size）。
            // 这条锁住「段距是替换默认边距」这一产品语义，防止有人改成叠加写法。
            const float ua_margin = static_cast<float>(base_values().font_size);
            check(std::fabs((top24 - top0) - (24.0f - ua_margin)) <= 1.0f,
                  "段距 0→24：位移 = 24px − 默认 p 上边距（实测 " +
                      std::to_string(static_cast<int>(std::lround(top24 - top0))) + "px）");
        }
        reading::ReadingValues a = base_values();
        reading::ReadingValues b = a;
        b.para_spacing_px = 24;
        check(reading::layout_key(a) != reading::layout_key(b),
              "段距变化使版式指纹变化 → 文字索引必须重建");
    }

    std::printf("== %d passed, %d failed ==\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
