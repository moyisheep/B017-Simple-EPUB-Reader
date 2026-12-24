// HomePanel.cpp —— 主页自绘实现（设计系统 v2，Gemini Helium 定稿）。
//
// 数值唯一来源：`~/.capy/drive/captain-captain/docs/design-spec-v1.md` §3 §4
// （版心 / 间距 / 字号）与 §1（主题色板）。偏离规范必须先回传设计模型拿新数值。
//
// 版式（宽窗 ≥680 / 窄窗 <680）：
//   报头 60 高、下 1 DIP border；版心 880（含左右 48）/ 480（含左右 20）。
//   单焦点卡（左文右脊）：卡内边距 44/48/60（窄窗 24/24/52），圆角 12、描边 1。
//   书脊：条宽写死 41（用户硬约束），条高 132/168/146（窄窗 96/120/106），
//         间距 14（窄窗 12）；亮主题条底 bg、强调条底 accent，条边一律 1 DIP borderHi。
//   书架基线：书脊组右对齐的 171 宽盒子的底边（宽窗）/ 整行（窄窗）。
//   进度条：左右内缩 12、距卡底 15、高 3、圆角 1.5，轨道 border、填充 ink2。
//   页脚：上 hairline，宽窗 24/14、窄窗 20/12。
// 所有尺寸以 96dpi 设计像素书写，绘制时按 DPI 缩放（与 StatsWindow 等自绘页同口径）。
#include "HomePanel.h"

#include "HostInternal.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include "DesignMetrics.h"

namespace home {

namespace {

// ---- 设计常量（设计 DIP，spec §3 §4）----
constexpr int kPageMaxW       = 880;   // 版心（含左右内边距）
constexpr int kPadSideWide    = 48;
constexpr int kPadSideNarrow  = 20;
constexpr int kNarrowBreak    = 680;   // <680 用窄窗版式
constexpr int kHeaderH        = 60;
constexpr int kCardGapWide    = 32;
constexpr int kCardGapNarrow  = 24;
constexpr int kCardPadXWide   = 48;
constexpr int kCardPadXNarrow = 24;
constexpr int kCardPadTopWide = 44;
constexpr int kCardPadTopNarrow = 24;
constexpr int kCardPadBotWide = 60;
constexpr int kCardPadBotNarrow = 52;
constexpr int kCardRadius     = design_metrics::kRadius12;
constexpr int kBtnHWide       = 40;
constexpr int kBtnHNarrow     = 36;
constexpr int kBtnPadXWide    = 24;
constexpr int kBtnPadXNarrow  = 20;
constexpr int kSpineW         = 41;    // 用户硬约束：写死 41
constexpr int kSpineGapWide   = 14;
constexpr int kSpineGapNarrow = 12;
constexpr int kSpineHWide[3]   = { 132, 168, 146 };
constexpr int kSpineHNarrow[3] = { 96, 120, 106 };
constexpr int kSpinePadY      = 10;    // 书名上内边距 / 作者下内边距
constexpr int kSpineTextGap   = 10;    // 书名与作者之间 ≥10
constexpr int kSpineRadius    = design_metrics::kRadius3;     // 顶圆角 3、底 0
constexpr int kShelfSlack     = 12;    // 基线两端各出 12（基线宽 = 组 151 + 24 = 175）
constexpr int kShelfBoxW      = 171;   // 旧口径（原型凑数），仅窄窗不再引用
constexpr int kShelfHideW     = 360;   // <360 宽隐藏书脊
constexpr int kShelfHideH     = 640;   // <640 高隐藏书脊
constexpr int kProgInsetX     = 12;
constexpr int kProgInsetB     = 15;
constexpr int kProgH          = 3;
constexpr int kFootGapWide    = 24;
constexpr int kFootGapNarrow  = 20;
constexpr int kFootPadWide    = 14;
constexpr int kFootPadNarrow  = 12;
constexpr int kFeatureSpine   = 1;     // 强调书脊（最高那根，原型 .spine.dark）
constexpr int kMaxRows        = 4;     // 数据侧最多取几本（书脊最多画 3 根）

// 设计字号是 DIP(px)，字体直接走像素字号（DesignMetrics.height）。
// 字重：本后端只有「<600 = 常规 / ≥600 = 粗体」两档（SdlCompatDraw.cpp:60），
// 规范里的 400/500 落在同一档、600/700 落在同一档；这里按规范写数值，不另造档位。
widgets::Font weight_font(int design_px, int weight)
{
    widgets::Font f = draw::FontPx(design_px);
    f.weight = weight;
    return f;
}

struct Fonts {
    widgets::Font brandWide, tagWide, brandNarrow, tagNarrow;
    widgets::Font nav, navCta;
    widgets::Font titleWide, titleNarrow;
    widgets::Font meta, body, stat;
    widgets::Font btnWide, btnNarrow;
    widgets::Font spineTitle, spineAuthor;
    widgets::Font footWide, footNarrow;
};

Fonts make_fonts()
{
    Fonts f;
    f.brandWide    = weight_font(design_metrics::kFontSection, 600);   // h2 15/20
    f.tagWide      = weight_font(design_metrics::kFontMeta, 400);   // 11/16
    f.brandNarrow  = weight_font(14, 600);
    f.tagNarrow    = weight_font(10, 400);   // 10/14
    f.nav          = weight_font(13, 400);   // 13/18
    f.navCta       = weight_font(13, 500);
    f.titleWide    = weight_font(design_metrics::kFontHero, 700);   // display-wide 30/38
    f.titleNarrow  = weight_font(design_metrics::kFontDisplay, 700);   // display-narrow 22/30
    f.meta         = weight_font(12, 400);   // 12/16
    f.body         = weight_font(13, 400);   // 13/20
    f.stat         = weight_font(12, 400);
    f.btnWide      = weight_font(13, 500);
    f.btnNarrow    = weight_font(13, 500);
    f.spineTitle   = weight_font(12, 500);   // 12/15
    f.spineAuthor  = weight_font(10, 400);   // 10/13
    f.footWide     = weight_font(design_metrics::kFontMeta, 400);   // 11/16
    f.footNarrow   = weight_font(10, 400);   // 10/14
    return f;
}

// 书脊上「强调那根」的作者名：原型 `.spine.dark .a{color:#A3A3A3}`。
constexpr int kFeaturedAuthorInk = 0xA3;

// 截断后括号可能只剩开的一半（`三体全集（十周年`）——把**未闭合的开括号连同其后内容**一起砍掉，
// 比在行末补一个右括号更诚实：读者看到 `三体全集…`，而不是凭空长出来的 `）`。
// 全部用码位判断（ASCII 源码，避开源文件编码陷阱）。
std::wstring balance_brackets(const std::wstring& in)
{
    static const wchar_t kOpens[] = { 0xFF08, 0x300C, 0x300E, 0x300A, 0x3008, 0x3010 };
    static const wchar_t kCloses[] = { 0xFF09, 0x300D, 0x300F, 0x300B, 0x3009, 0x3011 };
    std::wstring out = in;
    for (;;) {
        int depth = 0;
        int cutAt = -1;
        for (int i = static_cast<int>(out.size()) - 1; i >= 0; --i) {
            const wchar_t ch = out[i];
            bool isClose = false;
            for (wchar_t c : kCloses) {
                if (ch == c) { isClose = true; break; }
            }
            if (isClose) { ++depth; continue; }
            bool isOpen = false;
            for (wchar_t o : kOpens) {
                if (ch == o) { isOpen = true; break; }
            }
            if (isOpen) {
                if (depth == 0) { cutAt = i; break; }
                --depth;
            }
        }
        if (cutAt < 0) break;
        out = out.substr(0, static_cast<size_t>(cutAt));
    }
    return out;
}

std::wstring trim_open_tail_impl(const std::wstring& in)
{
    // 尾部落单的开括号/顿号/空格：先剥掉，再补省略号。
    static const wchar_t kTail[] = { 0xFF08, 0x300C, 0x300E, 0x300A, 0x3008, 0x3010,
                                       0x0028, 0x005B, 0x007B, 0x3001, 0x0020 };
    std::wstring out = in;
    for (;;) {
        if (out.empty()) break;
        bool trimmed = false;
        for (wchar_t c : kTail) {
            if (out.back() == c) { out.pop_back(); trimmed = true; break; }
        }
        if (!trimmed) break;
    }
    return out;
}

struct Skin {
    widgets::Color page;     // bg = content_bg
    widgets::Color card;     // surface = status_bg
    widgets::Color line;     // border
    widgets::Color hi;       // borderHi = rule_strong
    widgets::Color ink1;
    widgets::Color ink2;
    widgets::Color ink3;
    widgets::Color accent;
    widgets::Color hover;
    widgets::Color onAccent; // 规范：反色文字取 bg
};

unsigned char to8(float v)
{
    return static_cast<unsigned char>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
}

Skin make_skin()
{
    const theme::ThemeTokens& t = theme::current();
    Skin s;
    s.page   = widgets::rgb(to8(t.content_bg.r), to8(t.content_bg.g), to8(t.content_bg.b));
    s.card   = draw::Col(t.status_bg);      // surface
    s.line   = draw::Col(t.border);
    s.hi     = draw::Col(t.rule_strong);    // borderHi
    s.ink1   = draw::Col(t.text_primary);
    s.ink2   = draw::Col(t.text_secondary);
    s.ink3   = draw::Col(t.text_muted);
    s.accent = draw::Col(t.accent);
    s.hover  = draw::Col(t.hover_bg);
    // 规范 §1：「反色文字取 bg」。accent 在亮主题里是深色、在 Ink 里是浅色，
    // 两种方向都由这一条兜住（不做亮度判断，避免两套口径）。
    s.onAccent = s.page;
    if (std::getenv("SR_HOME_TRACE")) {
        char dbg[400];
        std::snprintf(dbg, sizeof(dbg),
                      "[home-skin] id=%d dark=%d bg=%u,%u,%u surface=%u,%u,%u border=%u,%u,%u "
                      "borderHi=%u,%u,%u ink=%u,%u,%u ink2=%u,%u,%u ink3=%u,%u,%u accent=%u,%u,%u\n",
                      theme::id(), theme::is_dark() ? 1 : 0,
                      to8(t.content_bg.r), to8(t.content_bg.g), to8(t.content_bg.b),
                      t.status_bg.r, t.status_bg.g, t.status_bg.b,
                      t.border.r, t.border.g, t.border.b,
                      t.rule_strong.r, t.rule_strong.g, t.rule_strong.b,
                      t.text_primary.r, t.text_primary.g, t.text_primary.b,
                      t.text_secondary.r, t.text_secondary.g, t.text_secondary.b,
                      t.text_muted.r, t.text_muted.g, t.text_muted.b,
                      t.accent.r, t.accent.g, t.accent.b);
        plat::debug_log(dbg);
        std::fputs(dbg, stderr);
    }
    return s;
}

// 版式单位一律设计像素：度量出的物理高度按 DPI 缩放折回设计像素，
// 避免 125% 下「设计像素 + 物理像素」混算出双倍间距。
int line_h(draw::Canvas& cv, const widgets::Font& f, double scale)
{
    const int phys = cv.Measure(L"Ag", f).y;
    return static_cast<int>(std::lround(phys / std::max(0.05, scale)));
}

bool inside(const widgets::Rect& r, double x, double y)
{
    return r.width > 0 && r.height > 0 &&
           x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
}

} // namespace

// 对外包装：截断去悬空开括号的规则既是绘制路径的一部份，也是可被用例直接验的函数。
// 对外规则 = 先砍掉未闭合的括号段，再剥掉尾部的悬空开括号/顿号/空格。

std::wstring trim_open_tail(const std::wstring& in)

{

    return trim_open_tail_impl(balance_brackets(in));

}

// ---------------------------------------------------------------------------
// 数据聚合
// ---------------------------------------------------------------------------

Data load_data()
{
    using namespace ui_portable;
    Data d;
    const bool en = (g_cfg.ui_lang == 2);
    d.title       = std::string(lang::tr_or("home.title", "Simple Reader"));
    d.subtitle    = std::string(lang::tr_or("home.subtitle", "轻量本地图书阅读器"));
    d.hint        = std::string(lang::tr_or("home.hint", "双击主页空白处即可打开文件"));
    d.actOpen     = std::string(lang::tr_or("home.action.open", "打开文件"));
    d.actStats    = std::string(lang::tr_or("home.action.stats", "阅读统计"));
    d.actPrefs    = std::string(lang::tr_or("home.action.prefs", "设置"));
    d.actFont     = std::string(lang::tr_or("home.action.font", "字体"));
    d.secContinue = std::string(lang::tr_or("home.section.continue", "继续阅读"));
    d.secTime     = std::string(lang::tr_or("home.section.time", "总阅读时长"));
    d.secRecent   = std::string(lang::tr_or("home.section.recent", "最近阅读"));
    d.resume      = std::string(lang::tr_or("home.continue.resume", "继续阅读"));
    d.labToday    = std::string(lang::tr_or("home.stat.today", "今日"));
    d.labWeek     = std::string(lang::tr_or("home.stat.week", "本周"));
    d.labMonth    = std::string(lang::tr_or("home.stat.month", "本月"));
    d.labStreak   = std::string(lang::tr_or("home.stat.streak", "连续天数"));
    d.labBooks    = std::string(lang::tr_or("home.stat.books", "书目"));
    d.emptyTitle  = std::string(lang::tr_or("home.empty.title", "翻开第一本书"));
    d.emptyText   = std::string(lang::tr_or("home.empty.text", "从本地选择一本图书，读过的书会留在这一页。"));
    d.emptyCta    = std::string(lang::tr_or("home.empty.cta", "选择文件"));

    StatsData sd;
    stats_load(sd);

    auto fmt_min = [](int64_t sec) -> std::string {
        if (sec < 1) return std::string(lang::tr_or("stats.short.zero_min", "0 分"));
        return stats_fmt_short(static_cast<double>(sec));
    };
    d.bookUnit = std::string(lang::tr_or("home.unit.books", en ? "books" : "本"));
    d.week      = fmt_min(sd.weekTotalSec);
    d.month     = fmt_min(sd.monthSec);
    d.today     = fmt_min(sd.todaySec);
    d.streak    = std::to_string(sd.streak);

    const int64_t seconds = g_recorder ? g_recorder->getTotalTime() : 0;
    d.totalTime = seconds < 1 ? std::string(lang::tr_or("stats.short.zero_min", "0 分"))
                              : stats_fmt_short(static_cast<double>(seconds));

    std::vector<BookStat> recent = sd.books;
    std::sort(recent.begin(), recent.end(), [](const BookStat& a, const BookStat& b) {
        return a.lastOpenUs > b.lastOpenUs;
    });

    if (!recent.empty()) {
        const BookStat& b = recent.front();
        d.hasContinue = true;
        d.bookTitle   = b.title;
        d.bookMeta    = home_meta_line(b, sd, true);
        d.bookAuthor  = escape_html(b.author);
        d.bookRel     = escape_html(stats_fmt_relative(b.lastOpenUs, sd.todayNum));
        {
            const std::string dur = stats_fmt_duration(b.totalSec);
            if (!dur.empty() && dur != lang::tr("stats.dur.zero")) d.bookDur = escape_html(dur);
        }
        d.bookPath    = b.path;
        d.lastSeen    = stats_fmt_relative(b.lastOpenUs, sd.todayNum);
        // 进度 = 章节序号/总章数；分母缺失或为 0 按无数据处理（不画占位 0%）。
        if (b.spineCount > 0) {
            const int chapter = std::clamp(b.lastSpine + 1, 0, b.spineCount);
            const int pct = static_cast<int>(std::lround(
                100.0 * static_cast<double>(chapter) / static_cast<double>(b.spineCount)));
            d.progressPct = std::clamp(pct, 0, 100);
            d.spineNo = chapter;
            d.spineTotal = b.spineCount;
        }
    }

    const int n = std::min<int>(static_cast<int>(recent.size()), kMaxRows + 1);
    for (int i = 1; i < n; ++i) {
        const BookStat& b = recent[static_cast<size_t>(i)];
        Row r;
        r.title = b.title;
        r.meta  = home_meta_line(b, sd, true);
        r.path  = b.path;
        // 书脊第二排只放作者：竖排一列能放的字符有限，把「作者 · 时长」拼一起
        // 在 41 宽的脊上会被截成半截词。放不下整体省略。
        r.coverMeta = b.author.empty() ? std::string() : escape_html(b.author);
        d.rows.push_back(std::move(r));
    }
    d.loaded = true;
    return d;
}

void activate(int id)
{
    using namespace ui_portable;
    const Data& d = panel().data();
    switch (id) {
    case kActOpen:
        open_file_dialog();
        return;
    case kActStats:
        navigate_link("sr://stats");
        return;
    case kActPrefs:
        navigate_link("sr://prefs");
        return;
    case kActFont:
        navigate_link("sr://font");
        return;
    case kActContinue:
        if (d.bookPath.empty()) open_file_dialog();
        else navigate_link("sr://open/" + url_encode(d.bookPath));
        return;
    default:
        break;
    }
    if (id >= kActRow) {
        const size_t i = static_cast<size_t>(id - kActRow);
        if (i >= d.rows.size()) return;
        if (d.rows[i].path.empty()) open_file_dialog();
        else navigate_link("sr://open/" + url_encode(d.rows[i].path));
    }
}

// ---------------------------------------------------------------------------
// Panel
// ---------------------------------------------------------------------------

Panel& panel()
{
    static Panel p;
    return p;
}

void Panel::SetData(Data data)
{
    m_data = std::move(data);
    m_built = false;
    m_hover = kActNone;
    m_sel = kActNone;
}

int Panel::Measure(int width, int height, double scale)
{
    // 量版式只需要一个能度量字体的 DC：1x1 内存位图（与屏幕同 DPI）。
    // 口径：width/height 一律是**设计 DIP**；scale 只用来把内存 DC 量到的物理字高
    // 折回 DIP（本后端画布 DC 已按 DPI 缩放，见 Paint 里的 wxWindowDC 分支）。
    SDL_Surface* scratch = SDL_CreateSurface(1, 1, SDL_PIXELFORMAT_RGBA32);
    widgets::Canvas wc(scratch, 1.0);
    draw::Canvas cv(wc);
    Layout(cv, width, height, 1.0, scale > 0.0 ? scale : 1.0);
    if (scratch) SDL_DestroySurface(scratch);
    return m_contentH;
}

void Panel::Paint(widgets::Canvas& dc, const widgets::Rect& area, float scroll, double scale)
{
    draw::Canvas cv(dc);
    // 坐标口径（2026-12-23 实测，SIMP-40）：画布上的 wxPaintDC **已按 DPI 缩放**
    // ——不乘倍率的 100 单位条在 125% 下画成 125 px（红/蓝对照条，探针 SR_HOME_PXPROBE）。
    // 所以窗口 DC 一律用 DIP 坐标、倍率 1.0；只有「物理位图 + 显式倍率」的离屏路径
    // （sr_test_home_png 的 sr_test_home_png）才按 scale 折。
    const bool dip_dc = true;   // widgets::Canvas 一律 DIP 坐标（物理倍率内部处理）
    const double s_draw = dip_dc ? 1.0 : (scale > 0.0 ? scale : 1.0);
    const int w_dip = dip_dc ? area.width
                             : static_cast<int>(std::lround(area.width / s_draw));
    const int h_dip = dip_dc ? area.height
                             : static_cast<int>(std::lround(area.height / s_draw));
    if (!m_built || m_viewW != w_dip || m_viewH != h_dip || m_scale != s_draw)
        Layout(cv, w_dip, h_dip, s_draw, s_draw);
    m_scroll = std::max(0.0f, scroll);
    const Skin s = make_skin();
    cv.Rect(area, s.page);
    Draw(cv, area.x, area.y - static_cast<int>(std::lround(m_scroll * m_scale)));
}

void Panel::Layout(draw::Canvas& cv, int width, int height, double draw_scale,
                   double metrics_scale)
{
    m_scale = draw_scale > 0.0 ? draw_scale : 1.0;
    m_viewW = width;
    m_viewH = height;
    m_built = true;
    const Fonts f = make_fonts();
    const double sc = m_scale;              // 绘制倍率（窗口 DC 上恒 1.0）
    const double ms = metrics_scale > 0.0 ? metrics_scale : 1.0;   // 字体度量折回 DIP 的倍率

    const double dipW = static_cast<double>(width);
    const double dipH = static_cast<double>(height);
    const bool narrow = dipW < static_cast<double>(kNarrowBreak);
    const double pageW = std::min<double>(static_cast<double>(kPageMaxW), dipW);
    const int sidePad = narrow ? kPadSideNarrow : kPadSideWide;
    const int contentW = static_cast<int>(std::lround(pageW)) - 2 * sidePad;
    const int pageX = static_cast<int>(std::lround((dipW - pageW) / 2.0)) + sidePad;

    // ---- 行高（设计 DIP）----
    auto L = [&](const widgets::Font& fo) { return line_h(cv, fo, ms); };
    const widgets::Font& brandF = narrow ? f.brandNarrow : f.brandWide;
    const widgets::Font& tagF   = narrow ? f.tagNarrow : f.tagWide;
    const widgets::Font& titleF = narrow ? f.titleNarrow : f.titleWide;
    const widgets::Font& btnF   = narrow ? f.btnNarrow : f.btnWide;
    const widgets::Font& footF  = narrow ? f.footNarrow : f.footWide;
    const int lhBrand = L(brandF);
    const int lhTag = L(tagF);
    const int lhNav = L(f.nav);
    const int lhTitle = L(titleF);
    const int lhMeta = L(f.meta);
    const int lhBody = L(f.body);
    const int lhStat = L(f.stat);
    const int lhBtn = L(btnF);
    const int lhFoot = L(footF);

    const int cardPadX = narrow ? kCardPadXNarrow : kCardPadXWide;
    const int cardPadTop = narrow ? kCardPadTopNarrow : kCardPadTopWide;
    const int cardPadBot = narrow ? kCardPadBotNarrow : kCardPadBotWide;
    const int cardGap = narrow ? kCardGapNarrow : kCardGapWide;
    const int innerW = contentW - 2 * cardPadX;
    const int btnH = narrow ? kBtnHNarrow : kBtnHWide;

    const bool rec = m_data.hasContinue;
    const bool showShelf = !(dipW < static_cast<double>(kShelfHideW) ||
                             dipH < static_cast<double>(kShelfHideH));
    const int maxSpineH = narrow ? kSpineHNarrow[1] : kSpineHWide[1];

    // ---- 左栏内容高度（两态同一套间距）----
    const int gapTitleMeta = narrow ? 8 : 10;    // 规范：meta 上距 10（窄窗原型 8）
    const int gapMetaBtn = narrow ? 20 : 24;
    const int metaH = rec ? lhMeta : lhBody;
    // 书名与书脊组的最小间隔 32（SIMP-45 裁决：24 偏紧，长/短书名统一 32）：
    // 不够时先把书名换成两行，两行仍放不下才省略。间隔由 kSpineW(41) 等常量算出，不写魔数。
    const bool wideShelf = showShelf && !narrow;
    const int titleShelfGap = 32;
    const int shelfGroupW = 3 * kSpineW + 2 * kSpineGapWide;
    const int titleW = wideShelf ? innerW - kShelfSlack - shelfGroupW - titleShelfGap : innerW;
    int titleLines = 1;
    {
        const std::string full = rec ? m_data.bookTitle : m_data.emptyTitle;
        if (wideShelf && !full.empty()) {
            const int fullW =
                static_cast<int>(std::lround(cv.Measure(draw::U8(full), titleF).x / sc));
            if (fullW > titleW) titleLines = 2;
        }
    }
    m_titleTwoLines = titleLines > 1;
    const int titleH = titleLines * lhTitle;
    int leftH = titleH + gapTitleMeta + metaH + gapMetaBtn + btnH;
    if (rec && !narrow) leftH += 12 + lhStat;     // 页脚小字（窄窗按收缩优先级省略）

    // 窄窗：书脊整行落到按钮下方（上距 24），所以卡片体高 = 左栏 + 24 + 最高书脊；
    // 宽窗：左右并排，体高取两者较大者；书脊被隐藏时只剩左栏。
    const int bodyH = !showShelf ? leftH
                                 : (narrow ? leftH + 24 + maxSpineH
                                           : std::max(leftH, maxSpineH));
    const int cardH = cardPadTop + bodyH + cardPadBot;

    const int footGap = narrow ? kFootGapNarrow : kFootGapWide;
    const int footPad = narrow ? kFootPadNarrow : kFootPadWide;
    const int footLines = narrow ? 2 : 1;
    const int blockH = kHeaderH + cardGap + cardH + footGap + 1 + footPad + footLines * lhFoot;

    // 宽窗：内容块垂直居中（原型 shell 760 高、底部留 64 ⇒ 上留 = (H-块高-104)/2）；
    // 窄窗：顶对齐（480 原型报头在 y=0）。
    int top = 0;
    if (!narrow) {
        const int slack = static_cast<int>(std::lround(dipH)) - blockH - 104;
        top = std::max(24, slack / 2);
    }

    // ---- 报头 ----
    const int markH = narrow ? 22 : 24;
    const int brandH = lhBrand + 2 + lhTag;
    m_mark = widgets::Rect(pageX, top + (kHeaderH - markH) / 2, 3, markH);
    m_wordmark = widgets::Rect(pageX + 3 + 10, top + (kHeaderH - brandH) / 2, 200, lhBrand);
    m_tagline = widgets::Rect(m_wordmark.x, m_wordmark.y + lhBrand + 2, 240, lhTag);

    const std::string navLabel[4] = { m_data.actOpen, m_data.actStats, m_data.actPrefs,
                                      m_data.actFont };
    const int navGap = narrow ? 16 : 24;
    auto phys_w = [&](const std::wstring& t, const widgets::Font& fo) {
        return static_cast<int>(std::lround(cv.Measure(t, fo).x / sc));
    };
    int navW = 0;
    int navTextW[4] = { 0, 0, 0, 0 };
    for (int i = 0; i < 4; ++i) {
        navTextW[i] = phys_w(draw::U8(navLabel[i]), i == 0 ? f.navCta : f.nav);
        navW += navTextW[i] + (i == 0 ? 0 : navGap);
    }
    int nx = pageX + contentW - navW;
    for (int i = 0; i < 4; ++i) {
        m_nav[i] = widgets::Rect(nx, top + (kHeaderH - lhNav) / 2, navTextW[i], lhNav);
        nx += navTextW[i] + navGap;
    }
    m_mastRuleY = top + kHeaderH;

    // ---- 卡片 ----
    const int cardTop = m_mastRuleY + cardGap;
    m_card = widgets::Rect(pageX, cardTop, contentW, cardH);
    const int innerX = pageX + cardPadX;
    const int leftW = titleW;

    int ly = cardTop + cardPadTop;
    m_title = widgets::Rect(innerX, ly, leftW, titleH);
    ly += titleH + gapTitleMeta;
    m_meta = widgets::Rect(innerX, ly, leftW, metaH);
    ly += metaH + gapMetaBtn;
    // 主按钮宽度在这里按文本算好（Draw 只按矩形画）：空态整卡只有一个命中区，
    // 宽度必须落在版式盒里，不能等 Draw 再算（那样 Hit 拿到的矩形是 0 宽）。
    {
        const std::wstring label = draw::U8(rec ? m_data.resume : m_data.emptyCta);
        const std::wstring arrow = widgets::to_wide("\xE2\x86\x92");
        const int padX = narrow ? kBtnPadXNarrow : kBtnPadXWide;
        const int w = phys_w(label, btnF) + 7 + phys_w(arrow, btnF) + 2 * padX;
        m_go = widgets::Rect(innerX, ly, w, btnH);
    }
    ly += btnH;
    if (rec && !narrow) {
        ly += 12;
        m_summary = widgets::Rect(innerX, ly, leftW, lhStat);
    } else {
        m_summary = widgets::Rect();
    }
    m_continueHit = widgets::Rect(innerX, cardTop + cardPadTop, leftW, bodyH);
    m_emptyCta = m_go;
    m_openLink = widgets::Rect();   // 卡内不再有「打开文件」（入口只留顶栏一处）

    for (int i = 0; i < 8; ++i) m_rows[i] = widgets::Rect();
    for (int i = 0; i < 3; ++i) {
        m_coverName[i] = m_coverMeta[i] = m_coverFill[i] = widgets::Rect();
        m_data.coverFit[i] = Data::CoverFit{};
        m_data.coverNameLen[i] = m_data.coverMetaLen[i] = 0;
    }

    if (showShelf) {
        const int gap = narrow ? kSpineGapNarrow : kSpineGapWide;
        const int heights[3] = { narrow ? kSpineHNarrow[0] : kSpineHWide[0],
                                 narrow ? kSpineHNarrow[1] : kSpineHWide[1],
                                 narrow ? kSpineHNarrow[2] : kSpineHWide[2] };
        const int baseY = narrow ? (cardTop + cardPadTop + leftH + 24 + maxSpineH)
                                 : (cardTop + cardH - cardPadBot);
        if (narrow) {
            for (int i = 0; i < 3; ++i) {
                m_rows[i] = widgets::Rect(innerX + i * (kSpineW + gap), baseY - heights[i],
                                   kSpineW, heights[i]);
            }
            m_sideFootRule = widgets::Rect(innerX, baseY, innerW, 1);
        } else {
            // 基线规则优先于原型的凑数结果（Captain 2026-12-23 裁决）：盒子跟着组走，
            // 基线宽 = 3×41 + 2×14 + 左右各 12 = 175，组与基线左对齐、两端各余 12。
            const int groupW = 3 * kSpineW + 2 * gap;
            const int groupRight = innerX + innerW - kShelfSlack;
            const int x0 = groupRight - groupW;
            for (int i = 0; i < 3; ++i) {
                m_rows[i] = widgets::Rect(x0 + i * (kSpineW + gap), baseY - heights[i], kSpineW,
                                   heights[i]);
            }
            m_sideFootRule = widgets::Rect(x0 - kShelfSlack, baseY, groupW + 2 * kShelfSlack, 1);
        }
    } else {
        m_sideFootRule = widgets::Rect();
    }

    m_progress = widgets::Rect(pageX + kProgInsetX, cardTop + cardH - kProgInsetB - kProgH,
                        contentW - 2 * kProgInsetX, kProgH);

    // ---- 页脚 ----
    const int footRuleY = cardTop + cardH + footGap;
    m_pageFootRule = widgets::Rect(pageX, footRuleY, contentW, 1);
    // 窄窗页脚两段（格式列表 / 提示）之间留 4 竖向间隔（评审 6）。
    const int footRowGap = narrow ? 4 : 0;
    m_pageFoot = widgets::Rect(pageX, footRuleY + 1 + footPad, contentW,
                        footLines * lhFoot + (narrow ? footRowGap : 0));

    // 内容装得下时 doc_h 就取视口高：宽窗是垂直居中的，若按「最后一个元素底 + 24」
    // 报高会凭空多出滚动条（居中留白被算成可滚动内容）。
    const int naturalH = m_pageFoot.y + m_pageFoot.height + (narrow ? 20 : 24);
    const int viewHDesign = static_cast<int>(std::lround(dipH));
    m_contentH = naturalH <= viewHDesign ? viewHDesign : naturalH;
    (void)lhBtn;
    (void)lhBody;
}

void Panel::Draw(draw::Canvas& cv, int dx, int dy) const
{
    const Data& d = m_data;
    const Skin s = make_skin();
    const Fonts f = make_fonts();
    const double sc = m_scale;
    const bool narrow = (static_cast<double>(m_viewW) / sc) < static_cast<double>(kNarrowBreak);
    const widgets::Font& brandF = narrow ? f.brandNarrow : f.brandWide;
    const widgets::Font& tagF   = narrow ? f.tagNarrow : f.tagWide;
    const widgets::Font& titleF = narrow ? f.titleNarrow : f.titleWide;
    const widgets::Font& btnF   = narrow ? f.btnNarrow : f.btnWide;
    const widgets::Font& footF  = narrow ? f.footNarrow : f.footWide;
    const bool rec = d.hasContinue;

    auto X = [&](double v) { return static_cast<int>(std::lround(v * sc)) + dx; };
    auto Y = [&](double v) { return static_cast<int>(std::lround(v * sc)) + dy; };
    auto W = [&](double v) { return static_cast<int>(std::lround(v * sc)); };
    auto R = [&](const widgets::Rect& r) { return widgets::Rect(X(r.x), Y(r.y), W(r.width), W(r.height)); };

    // align: 0 左 / 1 居中 / 2 右；纵向在盒内居中。
    auto put = [&](const std::wstring& t, const widgets::Font& fo, const widgets::Color& c,
                   const widgets::Rect& r, int align) {
        const widgets::Size m = cv.Measure(t, fo);
        int x = X(r.x);
        if (align == 1) x = X(r.x) + (W(r.width) - m.x) / 2;
        else if (align == 2) x = X(r.x + r.width) - m.x;
        cv.Text(t, x, Y(r.y) + (W(r.height) - m.y) / 2, fo, c);
    };
    auto put_ell = [&](const std::string& t, const widgets::Font& fo, const widgets::Color& c,
                       const widgets::Rect& r, int align) {
        const std::wstring view = draw::Ellipsize(cv, draw::U8(t), fo, W(r.width));
        put(view, fo, c, r, align);
    };
    // 两行书名：按宽度贪心断行（CJK 无空格按字断），第二行放不下才省略。
    auto put_wrap2 = [&](const std::string& t, const widgets::Font& fo, const widgets::Color& c,
                         const widgets::Rect& r) {
        const std::wstring full = draw::U8(t);
        const int maxW = W(r.width);
        size_t cut = full.size();
        for (size_t i = 1; i <= full.size(); ++i) {
            if (cv.Measure(full.substr(0, static_cast<int>(i)), fo).x > maxW) { cut = i - 1; break; }
        }
        if (cut == 0) cut = 1;
        const std::wstring line1 = full.substr(0, static_cast<int>(cut));
        const std::wstring line2 = draw::Ellipsize(cv, full.substr(static_cast<int>(cut)), fo, maxW);
        const int h = r.height / 2;
        put(line1, fo, c, widgets::Rect(r.x, r.y, r.width, h), 0);
        put(line2, fo, c, widgets::Rect(r.x, r.y + h, r.width, h), 0);
    };

    // ---- 报头 ----
    cv.Round(R(m_mark), R(m_mark).width / 2.0, s.accent);
    cv.Text(draw::U8(d.title), X(m_wordmark.x), Y(m_wordmark.y), brandF, s.ink1);
    cv.Text(draw::U8(d.subtitle), X(m_tagline.x), Y(m_tagline.y), tagF, s.ink3);
    {
        const std::string navLabel[4] = { d.actOpen, d.actStats, d.actPrefs, d.actFont };
        for (int i = 0; i < 4; ++i) {
            const int id = kActOpen + i;
            if (m_hover == id) {
                widgets::Rect r = R(m_nav[i]);
                r = widgets::Rect(r.x - W(8), r.y - W(5), r.width + 2 * W(8), r.height + 2 * W(5));
                cv.Round(r, W(design_metrics::kRadius6), s.hover);
            }
            put(draw::U8(navLabel[i]), i == 0 ? f.navCta : f.nav,
                i == 0 ? s.ink1 : s.ink2, m_nav[i], 0);
        }
    }
    cv.Line(X(m_mark.x), Y(m_mastRuleY), X(m_card.x + m_card.width), Y(m_mastRuleY), s.line,
            W(1));

    // ---- 卡片 ----
    {
        const widgets::Rect card = R(m_card);
        cv.Round(card, W(kCardRadius), s.card);
        cv.RoundStroke(card, W(kCardRadius), s.line, W(1));
    }

    std::string metaLine;
    if (rec) {
        // 两处时长不是同一个量（本书累计 vs 今日合计），各自带主语。
        auto add = [&](const std::string& part) {
            if (part.empty()) return;
            if (!metaLine.empty()) metaLine += " · ";
            metaLine += part;
        };
        add(d.bookAuthor);
        add(d.bookRel);
        if (!d.bookDur.empty()) {
            const std::string fmt = lang::tr_or("home.meta.this_book", "本书 %s");
            const size_t at = fmt.find("%s");
            add(at == std::string::npos ? fmt + " " + d.bookDur
                                        : fmt.substr(0, at) + d.bookDur + fmt.substr(at + 2));
        }
        if (metaLine.empty()) metaLine = d.bookMeta;
        if (d.progressPct >= 0) metaLine += "  ·  " + std::to_string(d.progressPct) + "%";
        // 只有一章的书（小说集篇类）不报位置：「第 1/1 章」不告诉读者任何东西。
        if (d.spineTotal > 1 && d.spineNo > 0) {
            metaLine += "  ·  第 " + std::to_string(d.spineNo) + "/" +
                        std::to_string(d.spineTotal) + " 章";
        }
        if (m_titleTwoLines) put_wrap2(d.bookTitle, titleF, s.ink1, m_title);
        else put_ell(d.bookTitle, titleF, s.ink1, m_title, 0);
        put_ell(metaLine, f.meta, s.ink2, m_meta, 0);
    } else {
        if (m_titleTwoLines) put_wrap2(d.emptyTitle, titleF, s.ink1, m_title);
        else put_ell(d.emptyTitle, titleF, s.ink1, m_title, 0);
        put_ell(d.emptyText, f.body, s.ink2, m_meta, 0);
    }

    // ---- 主按钮（唯一主操作）----
    {
        const std::wstring label = draw::U8(rec ? d.resume : d.emptyCta);
        const std::wstring arrow = widgets::to_wide("\xE2\x86\x92");
        const int btnPadX = narrow ? kBtnPadXNarrow : kBtnPadXWide;
        const widgets::Rect box = m_go;
        const widgets::Rect r = R(box);
        cv.Round(r, r.height / 2.0, s.accent);
        const int ty = box.y + (box.height - static_cast<int>(std::lround(
                                                 cv.Measure(label, btnF).y / sc))) / 2;
        cv.Text(label, X(box.x + btnPadX), Y(ty), btnF, s.onAccent);
        cv.Text(arrow, X(box.x + btnPadX) + cv.Measure(label, btnF).x + W(7), Y(ty), btnF,
                s.onAccent);
    }

    // ---- 页脚小字：今日 X 分 · 上次 今天（缺项不画，不编数）----
    if (rec && m_summary.height > 0) {
        std::string sum;
        auto add = [&](const std::string& part) {
            if (part.empty()) return;
            if (!sum.empty()) sum += "  \xC2\xB7  ";
            sum += part;
        };
        if (!d.today.empty()) add(d.labToday + " " + d.today);
        if (!d.lastSeen.empty())
            add(std::string(lang::tr_or("home.summary.last", "上次 ")) + d.lastSeen);
        if (!sum.empty()) put_ell(sum, f.stat, s.ink3, m_summary, 0);
    }

    // ---- 进度条：轨道 border、填充 ink2（spec §4）----
    if (rec && d.progressPct >= 0 && m_progress.width > 0) {
        const widgets::Rect tr = R(m_progress);
        const double radius = tr.height / 2.0;
        cv.Round(tr, radius, s.line);
        const double ratio = static_cast<double>(d.progressPct) / 100.0;
        const int fw = std::clamp(static_cast<int>(std::lround(tr.width * ratio)), W(kProgH),
                                  tr.width);
        cv.Round(widgets::Rect(tr.x, tr.y, fw, tr.height), radius, s.ink2);
    }

    // ---- 书脊组 + 书架基线 ----
    if (m_sideFootRule.width > 0) {
        const int rowN = std::min<int>(static_cast<int>(d.rows.size()), 3);
        for (int i = 0; i < 3; ++i) {
            const widgets::Rect& br = m_rows[i];
            if (br.width <= 0) continue;
            const bool featured = (i == kFeatureSpine);
            const widgets::Color fill = featured ? s.accent : s.page;
            const widgets::Color borderC = s.hi;
            const widgets::Color nameInk = featured ? s.onAccent : s.ink1;
            const widgets::Color metaInk = featured ? widgets::rgb(kFeaturedAuthorInk, kFeaturedAuthorInk,
                                                         kFeaturedAuthorInk)
                                              : s.ink3;
            const widgets::Rect r = R(br);
            const int rad = W(kSpineRadius);
            const int bw = W(1);   // 1 DIP 描边 → 1.25× 取整后的设备像素
            // 描边用「填充差分」而不是 RoundStroke：RoundStroke 把路径内缩半线宽
            // （0.5 设备像素），1.25× 下路径顶边落在 r.y+0.5，GDI+ 整数取整推到 r.y+1，
            // 于是顶边描边落进填充区中间（SIMP-46 像素复核：顶行 fill、次行描边色、再下行 fill）。
            // 外圈描边色圆角矩形 + 内圈 fill 色内缩 1 DIP ⇒ 描边严格贴最外一行/列。
            cv.Round(r, rad, borderC);
            const widgets::Rect inner(r.x + bw, r.y + bw, r.width - 2 * bw, r.height - bw);
            if (inner.width > 0 && inner.height > 0) {
                cv.Round(inner, std::max(0, rad - bw), fill);
            }
            // 顶圆角 3、底 0：整圈会把底角也抹圆。底部 rad 行整宽填 fill 方化底角，
            // 再把左右两侧描边拉直到基线上（底边由书架基线给）。
            if (r.height > 2 * rad) {
                cv.Rect(widgets::Rect(r.x, r.y + r.height - rad, r.width, rad), fill);
                cv.Line(r.x, r.y + rad, r.x, r.y + r.height, borderC, W(1));
                cv.Line(r.x + r.width - bw, r.y + rad, r.x + r.width - bw, r.y + r.height,
                        borderC, W(1));
            }
            m_coverFill[i] = br;
            d.coverNameLen[i] = 0;
            d.coverMetaLen[i] = 0;
            if (i >= rowN) continue;                 // 空态/书少：留空脊，不写字
            const Row& row = d.rows[static_cast<size_t>(i)];
            const int innerH = std::max(1, br.height - 2 * kSpinePadY);
            // 竖排：书名顶对齐（上距 10），作者底对齐（下距 10），两者间隔 ≥10。
            const int authorCap = std::max(0, innerH / 2);
            const std::wstring metaFull = draw::U8(row.coverMeta);
            const std::wstring metaShown =
                metaFull.empty() ? std::wstring()
                                 : draw::Ellipsize(cv, metaFull, f.spineAuthor, W(authorCap));
            const int metaLen =
                metaShown.empty()
                    ? 0
                    : static_cast<int>(std::lround(cv.Measure(metaShown, f.spineAuthor).x / sc));
            const int titleAvail = std::max(0, innerH - (metaLen > 0 ? metaLen + kSpineTextGap : 0));
            const std::wstring titleFull = draw::U8(row.title);
            const std::wstring titleShown = draw::Ellipsize(cv, titleFull, f.spineTitle, W(titleAvail));
            const bool cut = titleShown.size() < titleFull.size();
            d.coverFit[i].capacity = static_cast<int>(titleFull.size());
            d.coverFit[i].shown = static_cast<int>(titleShown.size()) - (cut ? 1 : 0);
            d.coverFit[i].ellipsis = cut;
            d.coverNameLen[i] = static_cast<int>(titleFull.size());
            d.coverMetaLen[i] = static_cast<int>(metaFull.size());
            // 单列居中：书名在上、作者在下（整串旋转 90°，字形跟着转）。
            const widgets::Size tn = cv.Measure(titleShown, f.spineTitle);
            const int colH = static_cast<int>(tn.y);
            const int colX = br.x + (br.width - colH) / 2;
            m_coverName[i] = widgets::Rect(colX, br.y + kSpinePadY, colH, titleAvail);
            cv.TextRot90(titleShown, X(colX), Y(br.y + kSpinePadY), f.spineTitle, nameInk);
            if (!metaShown.empty()) {
                const widgets::Size ma = cv.Measure(metaShown, f.spineAuthor);
                const int metaColH = static_cast<int>(ma.y);
                const int metaX = br.x + (br.width - metaColH) / 2;
                const int metaY = br.y + br.height - kSpinePadY - metaLen;
                m_coverMeta[i] = widgets::Rect(metaX, metaY, metaColH, metaLen);
                cv.TextRot90(metaShown, X(metaX), Y(metaY), f.spineAuthor, metaInk);
            }
        }
        // 基线：1 DIP border，书脊底边贴线（间距 0）。
        cv.Line(X(m_sideFootRule.x), Y(m_sideFootRule.y),
                X(m_sideFootRule.x + m_sideFootRule.width), Y(m_sideFootRule.y), s.line, W(1));
        if (rowN == 0 && rec) {
            // 只有一本书时书架是空的（当前书在左侧主卡）：明说，而不是留一块空白。
            const int noteY = m_sideFootRule.y - 22;
            const widgets::Rect note(m_rows[0].x, noteY,
                              std::max(40, m_sideFootRule.x + m_sideFootRule.width - m_rows[0].x),
                              line_h(cv, f.footWide, sc));
            put_ell(std::string(lang::tr_or("home.recent.only", "暂无其它阅读记录")), f.meta,
                    s.ink3, note, 0);
        }
    }

    // ---- 页脚 ----
    cv.Line(X(m_pageFootRule.x), Y(m_pageFootRule.y),
            X(m_pageFootRule.x + m_pageFootRule.width), Y(m_pageFootRule.y), s.line, W(1));
    const std::wstring formats =
        widgets::to_wide("EPUB \xC2\xB7 MOBI \xC2\xB7 AZW3 \xC2\xB7 PDF \xC2\xB7 DjVu \xC2\xB7 "
                           "CHM \xC2\xB7 CBZ \xC2\xB7 CBR \xC2\xB7 TXT \xC2\xB7 HTML \xC2\xB7 MD");
    const std::wstring hint = draw::U8(d.hint);
    // 窄窗两行页脚：盒高 = 2 行 + 4 间隔，故每行步进 = (高 + 4) / 2。
    const int halfH = narrow ? (m_pageFoot.height + 4) / 2 : m_pageFoot.height;
    if (narrow) {
        const std::wstring cut = draw::Ellipsize(cv, formats, footF, W(m_pageFoot.width));
        cv.Text(cut, X(m_pageFoot.x), Y(m_pageFoot.y), footF, s.ink3);
        const std::wstring cutHint = draw::Ellipsize(cv, hint, footF, W(m_pageFoot.width));
        cv.Text(cutHint, X(m_pageFoot.x), Y(m_pageFoot.y + halfH), footF, s.ink3);
    } else {
        cv.Text(formats, X(m_pageFoot.x), Y(m_pageFoot.y), footF, s.ink3);
        cv.Text(hint, X(m_pageFoot.x + m_pageFoot.width) - cv.Measure(hint, footF).x,
                Y(m_pageFoot.y), footF, s.ink3);
    }
}

int Panel::Hit(int x, int y) const
{
    if (!m_built || m_scale <= 0.0) return kActNone;
    const double px = static_cast<double>(x) / m_scale;
    const double py = static_cast<double>(y) / m_scale + m_scroll;

    for (int i = 0; i < 4; ++i) {
        if (inside(m_nav[i], px, py)) return kActOpen + i;
    }

    if (m_data.hasContinue) {
        const int rn = std::min<int>(static_cast<int>(m_data.rows.size()), 3);
        for (int i = 0; i < rn; ++i)
            if (inside(m_rows[i], px, py)) return kActRow + i;
        if (inside(m_continueHit, px, py)) return kActContinue;
    } else {
        if (inside(m_go, px, py)) return kActOpen;
    }
    return kActNone;
}

int Panel::StepSelection(int step) const
{
    std::vector<int> ids;
    if (m_data.hasContinue) ids.push_back(kActContinue);
    const int n = std::min<int>(static_cast<int>(m_data.rows.size()), 3);
    for (int i = 0; i < n; ++i) ids.push_back(kActRow + i);
    if (ids.empty()) return kActNone;
    if (m_sel == kActNone) return step > 0 ? ids.front() : ids.back();
    const auto it = std::find(ids.begin(), ids.end(), m_sel);
    if (it == ids.end()) return step > 0 ? ids.front() : ids.back();
    const int idx = static_cast<int>(it - ids.begin()) + (step > 0 ? 1 : -1);
    const int count = static_cast<int>(ids.size());
    return ids[static_cast<size_t>((idx % count + count) % count)];
}

} // namespace home
