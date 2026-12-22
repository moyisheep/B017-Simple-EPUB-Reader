// HomePanel.cpp —— 主页自绘实现（v5 定稿版式）。
//
// 版式口径见 HomePanel.h 顶部注释与 handoffs/SIMP-17/home-page-contract.md：
// 内容宽 780 居中、内边距 22/32、报头 1px 下边线、唯一描边胶囊 30 高、
// 双栏面板 radius 10 + 右列 330 + 1px 竖线、最近阅读行高 42 / 编号列 38。
// 所有尺寸以 96dpi 设计像素书写，绘制时按 DPI 缩放（与 StatsWindow 等自绘页同口径）。
#include "HomePanel.h"

#include "HostInternal.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cmath>

namespace home {

namespace {

// ---- 设计常量（96dpi 基准设计像素）----
constexpr int kPageMaxW    = 780;
constexpr int kPadX        = 32;
constexpr int kPadY        = 22;
constexpr int kSideW       = 330;
constexpr int kColPadX     = 22;
constexpr int kPillH       = 30;
constexpr int kPillPadX    = 15;
constexpr int kNavGap      = 18;
constexpr int kRowH        = 42;
constexpr int kIdxW        = 38;
constexpr int kMastPadB    = 16;
constexpr int kPanelGap    = 20;
constexpr int kPanelPadTop = 18;
constexpr int kPanelPadBot = 16;
constexpr int kSecGap      = 22;
constexpr int kSecPadB     = 8;
constexpr int kRowMetaPad  = 24;
// 续读卡书名最多折几行：30 字级标题在 60% 栏宽里约 3 行；上限只防病态超长标题把卡片拉满屏，
// 正常书名的完整显示不受影响（用户要的是"能看全书名"，不是省略号）。
constexpr int kTitleMaxLines = 4;
// 行盒（设计像素）：定稿图实测格高 61 = 上内边距 10 + 数值盒 24 + 间隙 3 + 标签盒 24，
// 脚注行盒 24；眉题盒 17、总时长盒 29 亦取自同一张图的字形带位置。
constexpr int kGridNumBox  = 24;
constexpr int kGridKeyBox  = 24;
constexpr int kFootBox     = 24;
constexpr int kEyebrowBox  = 17;
constexpr int kBigBox      = 29;
constexpr int kMaxRows     = 4;    // 右列书架最多 4 本（与空态插画同一构件）
constexpr int kShelfGap    = 10;   // 书与书之间的缝
constexpr int kShelfMaxH   = 122;  // 最高一本（空态插画里最高那本的高度）
constexpr int kShelfHeights[4] = { 86, 122, 96, 108 };    // 四本的高度序列（沿用插画）
constexpr int kShelfWidths[4]  = { 17, 24, 26, 14 };      // 四本的宽度序列（沿用插画）
constexpr int kShelfArtW = 17 + 24 + 26 + 14 + 3 * 6;     // 插画原宽（99）

// 设计字号是 CSS 像素（96dpi 基准），字体接口收点值：1px = 0.75pt。
// 直接按点数传设计数值会让整页放大 4/3（实测字形比定稿图大一圈）。
double px(double design_px) { return design_px * 0.75; }

// 等宽数字：数字列宽必须与字形无关，取系统等宽族（Windows = Consolas；
// 族缺失时由字体后端回退，不影响版式——宽度由固定容器兜底）。
wxFont mono_font(double design_px, bool bold = false)
{
    wxFont f = uikit::Font(px(design_px), bold);
    f.SetFaceName(wxT("Consolas"));
    return f;
}

struct Fonts {
    wxFont word, tag, pill, nav, eye, title, meta, go, pct;
    wxFont big, unit, num, key, footLab, footVal;
    wxFont sec, idx, rowTitle, rowMeta, pageFoot;
    wxFont summary, bookTitle;
    wxFont emptyTitle, emptyText, emptyCta, emptyLink;
};

Fonts make_fonts()
{
    Fonts f;
    f.word     = uikit::Font(px(13.5), true);
    f.tag      = uikit::Font(px(11.5));
    f.pill     = uikit::Font(px(12.5), true);
    f.nav      = uikit::Font(px(12.5));
    f.eye      = uikit::Font(px(11.5));
    f.title    = uikit::Font(px(24), true);
    f.meta     = uikit::Font(px(12.5));
    f.go       = uikit::Font(px(12.5));
    f.pct      = mono_font(12.5);
    f.big      = mono_font(24, true);
    f.unit     = uikit::Font(px(12));
    f.num      = mono_font(12.5);
    f.key      = uikit::Font(px(11));
    f.footLab  = uikit::Font(px(11.5));
    f.footVal  = mono_font(12.5);
    f.sec      = uikit::Font(px(13.5));
    f.idx      = mono_font(11.5);
    f.rowTitle = uikit::Font(px(14.5));
    f.rowMeta  = uikit::Font(px(12.5));
    f.summary  = uikit::Font(px(11.5));
    f.bookTitle = uikit::Font(px(11.0), true);
    f.pageFoot = uikit::Font(px(11));
    f.emptyTitle = uikit::Font(px(32), true);
    f.emptyText  = uikit::Font(px(13));
    f.emptyCta   = uikit::Font(px(12.5), true);
    f.emptyLink  = uikit::Font(px(12.5));
    return f;
}

// 书架配色：按书名哈希取预设色（同一本书恒定、刷新不变色）；暗色下向深底压亮度。
struct ShelfTone {
    unsigned char r = 200, g = 200, b = 200;
};

unsigned hash_title(const std::string& s)
{
    unsigned h = 2166136261u;
    for (unsigned char c : s) {
        h ^= c;
        h *= 16777619u;
    }
    return h;
}

ShelfTone shelf_tone(const std::string& key, bool dark)
{
    static const ShelfTone kTones[5] = {
        { 214, 205, 189 }, { 197, 179, 152 }, { 176, 196, 190 },
        { 203, 188, 202 }, { 212, 196, 178 },
    };
    const ShelfTone base = kTones[hash_title(key) % 5u];
    if (!dark) return base;
    auto dim = [](unsigned char c) {
        const int v = static_cast<int>(std::lround(static_cast<double>(c) * 0.30 + 44.0 * 0.70));
        return static_cast<unsigned char>(std::clamp(v, 32, 96));
    };
    return ShelfTone{ dim(base.r), dim(base.g), dim(base.b) };
}

struct Skin {
    wxColour page;     // page_bg = content_bg
    wxColour panel;    // panel_fill = status_bg
    wxColour line;     // panel_line / rule = border（同一发丝线 token）
    wxColour strong;   // rule_strong
    wxColour ink1;
    wxColour ink2;
    wxColour ink3;
    wxColour accent;
    wxColour hover;
    wxColour onAccent;
};

unsigned char to8(float v)
{
    return static_cast<unsigned char>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
}

Skin make_skin()
{
    const theme::ThemeTokens& t = theme::current();
    Skin s;
    s.page   = wxColour(to8(t.content_bg.r), to8(t.content_bg.g), to8(t.content_bg.b));
    s.panel  = uikit::Col(t.status_bg);
    s.line   = uikit::Col(t.border);
    s.strong = uikit::Col(t.rule_strong);
    s.ink1   = uikit::Col(t.text_primary);
    s.ink2   = uikit::Col(t.text_secondary);
    s.ink3   = uikit::Col(t.text_muted);
    s.accent = uikit::Col(t.accent);
    s.hover  = uikit::Col(t.hover_bg);
    if (std::getenv("SR_HOME_TRACE")) {
        char dbg[400];
        std::snprintf(dbg, sizeof(dbg),
                      "[home-skin] id=%d dark=%d win=%u,%u,%u border=%u,%u,%u accent=%u,%u,%u "
                      "primary=%u,%u,%u muted=%u,%u,%u,a%u strong=%u,%u,%u mode=%d\n",
                      theme::id(), theme::is_dark() ? 1 : 0,
                      t.window_bg.r, t.window_bg.g, t.window_bg.b,
                      t.border.r, t.border.g, t.border.b,
                      t.accent.r, t.accent.g, t.accent.b,
                      t.text_primary.r, t.text_primary.g, t.text_primary.b,
                      t.text_muted.r, t.text_muted.g, t.text_muted.b, t.text_muted.a,
                      t.rule_strong.r, t.rule_strong.g, t.rule_strong.b,
                      g_cfg.theme_mode);
        plat::debug_log(dbg);
        std::fputs(dbg, stderr);
    }
    // accent 上的文字：亮 accent 用墨色，深 accent 用白色（与查找条同口径）。
    const double lum = (0.2126 * t.accent.r + 0.7152 * t.accent.g + 0.0722 * t.accent.b) / 255.0;
    s.onAccent = lum > 0.62 ? s.ink1 : wxColour(255, 255, 255);
    return s;
}

// 版式单位一律设计像素：度量出的物理高度按 DPI 缩放折回设计像素，
// 避免 125% 下「设计像素 + 物理像素」混算出双倍间距。
int line_h(uikit::Canvas& cv, const wxFont& f, double scale)
{
    const int phys = cv.Measure(wxT("Ag"), f).y;
    return static_cast<int>(std::lround(phys / std::max(0.05, scale)));
}


// 总时长复合串拆分：数字段（24 等宽）与单位段（12 常规）分别取字体与颜色。
bool inside(const wxRect& r, double x, double y)
{
    return r.width > 0 && r.height > 0 &&
           x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
}

} // namespace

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
        d.bookPath    = b.path;
        d.lastSeen    = stats_fmt_relative(b.lastOpenUs, sd.todayNum);
        // 进度 = 章节序号/总章数；分母缺失或为 0 按无数据处理（不画占位 0%）。
        if (b.spineCount > 0) {
            const int pct = static_cast<int>(std::lround(
                100.0 * static_cast<double>(std::clamp(b.lastSpine + 1, 0, b.spineCount)) /
                static_cast<double>(b.spineCount)));
            d.progressPct = std::clamp(pct, 0, 100);
        }
    }

    const int n = std::min<int>(static_cast<int>(recent.size()), kMaxRows + 1);
    for (int i = 1; i < n; ++i) {
        const BookStat& b = recent[static_cast<size_t>(i)];
        Row r;
        r.title = b.title;
        r.meta  = home_meta_line(b, sd, true);
        r.path  = b.path;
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
    case kActOpenLink:
        open_file_dialog();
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
    wxBitmap bmp(1, 1);
    wxMemoryDC mdc(bmp);
    uikit::Canvas cv(mdc);
    Layout(cv, width, height, scale);
    return m_contentH;
}

void Panel::Paint(wxDC& dc, const wxRect& area, float scroll, double scale)
{
    uikit::Canvas cv(dc);
    if (!m_built || m_viewW != area.width || m_scale != scale)
        Layout(cv, area.width, area.height, scale);
    m_scroll = std::max(0.0f, scroll);
    const Skin s = make_skin();
    cv.Rect(area, s.page);
    Draw(cv, area.x, area.y - static_cast<int>(std::lround(m_scroll * m_scale)));
}

void Panel::Layout(uikit::Canvas& cv, int width, int height, double scale)
{
    (void)height;
    m_scale = scale > 0.0 ? scale : 1.0;
    m_viewW = width;
    m_built = true;
    const Fonts f = make_fonts();
    const double sc = m_scale;

    const double dipW = static_cast<double>(width) / sc;
    // 契约「页宽 780、左右内边距 32」是页面盒宽：780 含 64 内边距，内容宽 716。
    const int pageW = std::min(kPageMaxW, std::max(360, static_cast<int>(std::lround(dipW))));
    m_contentW = pageW - 2 * kPadX;
    m_x0 = static_cast<int>(std::lround((dipW - pageW) / 2.0)) + kPadX;

    // ---- 报头 ----
    const int wordH = line_h(cv, f.word, sc);
    const int tagH = line_h(cv, f.tag, sc);
    const int brandH = wordH + 3 + tagH;
    const int navH = kPillH + 2;
    const int mastH = std::max(brandH, navH);
    const int y = kPadY;

    m_mark     = wxRect(m_x0, y + (brandH - 24) / 2, 4, 24);
    m_wordmark = wxRect(m_x0 + 4 + 11, y, m_contentW, wordH);
    m_tagline  = wxRect(m_x0 + 4 + 11, y + wordH + 3, m_contentW, tagH);

    const wxString navText[3] = { uikit::U8(m_data.actStats), uikit::U8(m_data.actPrefs),
                                  uikit::U8(m_data.actFont) };
    auto phys_w = [&](const wxString& t, const wxFont& fo) {
        return static_cast<int>(std::lround(cv.Measure(t, fo).x / sc));
    };
    const int pillW = phys_w(uikit::U8(m_data.actOpen), f.pill) + 2 * kPillPadX;
    int navW = pillW;
    for (int i = 0; i < 3; ++i) navW += kNavGap + phys_w(navText[i], f.nav);

    int nx = m_x0 + m_contentW - navW;
    const int navY = y + mastH - navH;
    m_pill = wxRect(nx, navY, pillW, kPillH);
    nx += pillW + kNavGap;
    const int navTextH = line_h(cv, f.nav, sc);
    for (int i = 0; i < 3; ++i) {
        const int w = phys_w(navText[i], f.nav);
        m_nav[i] = wxRect(nx, navY + (kPillH - navTextH) / 2, w, navTextH);
        nx += w + kNavGap;
    }
    m_mastRuleY = y + mastH + kMastPadB;

    const int panelTop = m_mastRuleY + kPanelGap;

    for (int i = 0; i < 8; ++i) m_rows[i] = wxRect();
    m_go = m_pct = m_sideFootRule = m_sideFoot = wxRect();
    m_summary = m_openLink = m_progress = wxRect();
    m_empty = wxRect();

    if (!m_data.hasContinue) {
        // ---- 空状态：引导 + 主按钮 + 次级入口 + 右侧书脊（结构同基线版，只换 token）----
        const int padX = 40, padTop = 42, padBot = 38;
        const int artW = 248;   // 放大后的四本书总宽（与右侧书架同尺寸）
        const int textW = std::max(220, m_contentW - 2 * padX - artW - 24);
        const int textH = line_h(cv, f.emptyText, sc);
        const int ctaW = phys_w(uikit::U8(m_data.emptyCta), f.emptyCta) + 2 * 18;
        const int linkH = line_h(cv, f.emptyLink, sc);
        int ey = panelTop + padTop;
        m_title = wxRect(m_x0 + padX, ey, textW, line_h(cv, f.emptyTitle, sc));
        ey += m_title.height + 12;
        m_meta = wxRect(m_x0 + padX, ey, textW, textH);
        ey += textH + 26;
        m_emptyCta = wxRect(m_x0 + padX, ey, ctaW, kPillH);
        ey += kPillH;
        // 空态不再放「阅读统计 · 设置 · 字体」三个重复入口（右上角已有一份，重复即噪音）。
        (void)linkH;
        const int leftH = ey - (panelTop + padTop);
        const int artH = 122 + 8;
        const int blockH = std::max(leftH, artH) + padTop + padBot;
        m_empty = wxRect(m_x0, panelTop, m_contentW, blockH);

        const int footTextH = line_h(cv, f.pageFoot, sc);
        m_pageFootRule = wxRect(m_x0, m_empty.y + m_empty.height + 20, m_contentW, 1);
        m_pageFoot = wxRect(m_x0, m_empty.y + m_empty.height + 20 + 11, m_contentW, footTextH);
        m_contentH = m_pageFoot.y + footTextH + kPadY;
        return;
    }

    const int eyeH = kEyebrowBox;
    const int leftX = m_x0 + kColPadX;
    const int leftInnerW = m_contentW - kSideW - 2 * kColPadX;
    const int sideX = m_x0 + m_contentW - kSideW + kColPadX;
    const int sideInnerW = kSideW - 2 * kColPadX;

    // ---- 左列：最近在读那本书（书名一行 + 省略号 / 作者·时长 / 进度 / 按钮 / 摘要）----
    int ly = panelTop + kPanelPadTop;
    m_eyeLeft = wxRect(leftX, ly, leftInnerW, eyeH);
    ly += eyeH + 12;
    // 书名**单行 + 省略号**（用户定：折行不好看）。Ellipsize 先量 `…` 再逐字回退，
    // 所以不会出现「最后半个字被切」；宽度按本列可用宽。
    m_titleLines.clear();
    m_title = wxRect(leftX, ly, leftInnerW, line_h(cv, f.title, sc));
    ly += m_title.height + 6;
    m_meta = wxRect(leftX, ly, leftInnerW, line_h(cv, f.meta, sc));
    ly += m_meta.height + 4;
    m_progress = wxRect(leftX, ly, leftInnerW, line_h(cv, f.meta, sc));
    ly += m_progress.height;

    const int leftBlock = (ly - panelTop) + 18 + kPillH;

    // ---- 右列：书架（与空态同一构件——几本书立在一条架线上，有记录时书名画在书面上）----
    int sy = panelTop + kPanelPadTop;
    m_eyeSide = wxRect(sideX, sy, sideInnerW, eyeH);
    sy += eyeH + 10;
    // 与空态插画**同一构件、同一比例、同一右缘**：四本的位置序列恒定（记录不足四本
    // 时其余位置仍立着空书），所以两态是"同一页的同一处"，不是两套图形。
    const double shelfScale =
        std::min(2.2, static_cast<double>(sideInnerW) / static_cast<double>(kShelfArtW));
    int artW = -kShelfGap;
    for (int i = 0; i < kMaxRows; ++i) {
        artW += static_cast<int>(std::lround(kShelfWidths[i] * shelfScale)) + kShelfGap;
    }
    int bx = sideX + sideInnerW - artW;
    for (int i = 0; i < kMaxRows; ++i) {
        const int bw = static_cast<int>(std::lround(kShelfWidths[i] * shelfScale));
        const int bh = kShelfHeights[i];
        m_rows[i] = wxRect(bx, sy + (kShelfMaxH - bh), bw, bh);   // 底边齐架线
        bx += bw + kShelfGap;
    }
    const int shelfBaseY = sy + kShelfMaxH;
    const int sideFootH = line_h(cv, f.footLab, sc);
    m_sideFootRule = wxRect(sideX, shelfBaseY + 10, sideInnerW, 1);
    m_sideFoot = wxRect(sideX, shelfBaseY + 10 + 9, sideInnerW, sideFootH);
    const int sideBlock = (m_sideFoot.y + m_sideFoot.height) - panelTop;

    const int contentH = std::max(leftBlock, sideBlock);
    m_panel = wxRect(m_x0, panelTop, m_contentW, kPanelPadTop + contentH + kPanelPadBot);
    const int panelBottom = m_panel.y + m_panel.height;

    // 主按钮「继续阅读」贴面板底；旁边是次要入口「打开文件」；百分比右对齐同排。
    const int arrowW = phys_w(wxString::FromUTF8("â"), f.go);
    const int goW = phys_w(uikit::U8(m_data.resume), f.go) + 7 + arrowW + 2 * kPillPadX;
    m_go = wxRect(leftX, panelBottom - kPanelPadBot - kPillH, goW, kPillH);
    const int openW = phys_w(uikit::U8(m_data.actOpen), f.go);
    const int openH = line_h(cv, f.go, sc);
    m_openLink = wxRect(m_go.x + m_go.width + kNavGap,
                        m_go.y + (kPillH - openH) / 2, openW, openH);
    const int pctW = m_data.progressPct >= 0
        ? phys_w(wxString::Format(wxT("%d%%"), m_data.progressPct), f.pct)
        : 0;
    m_pct = wxRect(leftX + leftInnerW - pctW, m_go.y, pctW, kPillH);
    // 摘要行在按钮**下方**：今日时长 · 上次阅读时间（都来自既有 stats，无则不画）。
    const int sumH = line_h(cv, f.summary, sc);
    m_summary = wxRect(leftX, m_go.y + kPillH + 10, leftInnerW, sumH);
    m_panel.height = (m_summary.y + sumH + 10) - m_panel.y;
    m_continueHit = wxRect(m_panel.x, m_panel.y, m_contentW - kSideW, m_panel.height);

    // ---- 页脚 ----
    int ry = m_panel.y + m_panel.height;
    const int footTextH = line_h(cv, f.pageFoot, sc);
    m_pageFootRule = wxRect(m_x0, ry + 20, m_contentW, 1);
    m_pageFoot = wxRect(m_x0, ry + 20 + 11, m_contentW, footTextH);
    m_contentH = m_pageFoot.y + footTextH + kPadY;
}


void Panel::Draw(uikit::Canvas& cv, int dx, int dy) const
{
    const Data& d = m_data;
    const Skin s = make_skin();
    const Fonts f = make_fonts();
    const double sc = m_scale;

    auto X = [&](double v) { return static_cast<int>(std::lround(v * sc)) + dx; };
    auto Y = [&](double v) { return static_cast<int>(std::lround(v * sc)) + dy; };
    auto W = [&](double v) { return static_cast<int>(std::lround(v * sc)); };
    auto R = [&](const wxRect& r) { return wxRect(X(r.x), Y(r.y), W(r.width), W(r.height)); };
    auto tw = [&](const wxString& t, const wxFont& fo) {
        return static_cast<int>(std::lround(cv.Measure(t, fo).x / sc));
    };

    // align: 0 左 / 1 居中 / 2 右；纵向在盒内居中。
    auto put = [&](const wxString& t, const wxFont& fo, const wxColour& c,
                   const wxRect& r, int align) {
        const wxSize m = cv.Measure(t, fo);
        int x = X(r.x);
        if (align == 1) x = X(r.x) + (W(r.width) - m.x) / 2;
        else if (align == 2) x = X(r.x + r.width) - m.x;
        cv.Text(t, x, Y(r.y) + (W(r.height) - m.y) / 2, fo, c);
    };
    auto put_ell = [&](const std::string& t, const wxFont& fo, const wxColour& c,
                       const wxRect& r, int align) {
        const wxString view = uikit::Ellipsize(cv, uikit::U8(t), fo, W(r.width));
        put(view, fo, c, r, align);
    };
    auto eyebrow = [&](const wxRect& r, const std::string& t) {
        // 行盒内垂直居中：盒高取 1.5 倍字号（定稿图眉题字形带 21..32，盒 18..35）。
        const wxString view = uikit::U8(t);
        const int glyphH = cv.Measure(view, f.eye).y;
        cv.Circle(X(r.x + 2), Y(r.y + r.height / 2), std::max(1, W(2)), s.ink3);
        cv.Text(view, X(r.x + 8), Y(r.y) + (W(r.height) - glyphH) / 2, f.eye, s.ink3);
    };

    // ---- 报头 ----
    cv.Round(R(m_mark), W(2), s.accent);
    cv.Text(uikit::U8(d.title), X(m_wordmark.x), Y(m_wordmark.y), f.word, s.ink1);
    cv.Text(uikit::U8(d.subtitle), X(m_tagline.x), Y(m_tagline.y), f.tag, s.ink3);
    {
        const wxRect r = R(m_pill);
        cv.Round(r, r.height / 2.0, m_hover == kActOpen ? s.hover : s.page);
        cv.RoundStroke(r, r.height / 2.0, s.accent, W(1));
        put(uikit::U8(d.actOpen), f.pill, s.ink1, m_pill, 1);
    }
    const std::string navLabel[3] = { d.actStats, d.actPrefs, d.actFont };
    for (int i = 0; i < 3; ++i) {
        const int id = kActStats + i;
        if (m_hover == id) {
            wxRect r = R(m_nav[i]);
            r.Inflate(W(8), W(5));
            cv.Round(r, W(6), s.hover);
        }
        put(uikit::U8(navLabel[i]), f.nav, s.ink2, m_nav[i], 0);
    }
    cv.Line(X(m_x0), Y(m_mastRuleY), X(m_x0 + m_contentW), Y(m_mastRuleY), s.line, W(1));

    if (d.hasContinue) {
        // ---- 双栏面板 ----
        const wxRect panel = R(m_panel);
        cv.Round(panel, W(10), s.panel);
        cv.RoundStroke(panel, W(10), s.line, W(1));
        const int dividerX = m_panel.x + m_contentW - kSideW;
        cv.Line(X(dividerX), Y(m_panel.y + 1), X(dividerX), Y(m_panel.y + m_panel.height - 1),
                s.line, W(1));

        eyebrow(m_eyeLeft, d.secContinue);
        // 书名：单行 + 省略号（用户定：折行不好看）。Ellipsize 内部先量 `…` 再逐字回退，
        // 末尾始终给省略号留出宽度，不会把最后一个字切半。
        put_ell(d.bookTitle, f.title, s.ink1, m_title, 0);
        put_ell(d.bookMeta, f.meta, s.ink3, m_meta, 0);
        if (d.progressPct >= 0) {
            const std::string prog = std::string(lang::tr_or("home.progress.read", "已读 "))
                                     + std::to_string(d.progressPct) + "%";
            put_ell(prog, f.meta, s.ink2, m_progress, 0);
            // 进度条：与"已读 N%"同义的一条 4 DIP 细轨，填满主卡中段的空档。
            const wxRect track(m_progress.x, m_progress.y + m_progress.height + 8, m_progress.width, 4);
            cv.Round(R(track), W(2), s.line);
            const int fw = std::max(4, static_cast<int>(std::lround(track.width * d.progressPct / 100.0)));
            cv.Round(R(wxRect(track.x, track.y, fw, track.height)), W(2), s.accent);
        }

        {
            // 主按钮「继续阅读」：accent 实心（唯一的强调动作）。
            const wxRect r = R(m_go);
            cv.Round(r, r.height / 2.0, s.accent);
            const wxString label = uikit::U8(d.resume);
            const int ty = m_go.y + (kPillH - line_h(cv, f.go, sc)) / 2;
            cv.Text(label, X(m_go.x + kPillPadX), Y(ty), f.go, s.onAccent);
            cv.Text(wxString::FromUTF8("\xE2\x86\x92"),
                    X(m_go.x + kPillPadX) + cv.Measure(label, f.go).x + W(7), Y(ty), f.go,
                    s.onAccent);
        }
        {
            // 次要入口「打开文件」：文字按钮（降级，主按钮是继续阅读）。
            if (m_hover == kActOpenLink) {
                wxRect r = R(m_openLink);
                r.Inflate(W(6), W(4));
                cv.Round(r, W(6), s.hover);
            }
            put_ell(d.actOpen, f.go, s.ink2, m_openLink, 0);
        }

        // 摘要行（按钮下方）：今日时长 · 上次阅读时间（缺项不画，不编数）。
        {
            std::string sum;
            auto add = [&](const std::string& s2) {
                if (s2.empty()) return;
                if (!sum.empty()) sum += "  \xC2\xB7  ";
                sum += s2;
            };
            if (!d.today.empty()) add(d.labToday + " " + d.today);
            if (!d.lastSeen.empty())
                add(std::string(lang::tr_or("home.summary.last", "上次 ")) + d.lastSeen);
            if (!sum.empty()) put_ell(sum, f.summary, s.ink3, m_summary, 0);
        }

        // ---- 右列：书架（同一构件——空态是空书，有记录时书面上写书名，整本可点）----
        eyebrow(m_eyeSide, d.secRecent);
        const int shelfN = std::min<int>(static_cast<int>(d.rows.size()), kMaxRows);
        const int bookTitleH = line_h(cv, f.bookTitle, sc);
        const bool dark = theme::is_dark();
        const wxColour coverInk = dark ? s.ink1 : wxColour(60, 52, 44);
        // 一格书：空书与真书共用同一套几何/底色/书脊，差别只有书名与命中区。
        auto draw_bar = [&](int i, const ShelfTone& tone, const Row* row) {
            const wxRect r = R(m_rows[i]);
            cv.Round(r, W(3), wxColour(tone.r, tone.g, tone.b));
            // 书脊：左侧一条同色深阴影带，让"这是一本书"立起来。
            cv.Rect(wxRect(r.x, r.y, W(5), r.height),
                    wxColour(std::max(0, static_cast<int>(tone.r) - 26),
                             std::max(0, static_cast<int>(tone.g) - 26),
                             std::max(0, static_cast<int>(tone.b) - 26)));
            if (row == nullptr) return;
            if (m_hover == kActRow + i || m_sel == kActRow + i) {
                // 悬停/选中：只加一层淡描边，不改变几何 → 命中区稳定、不会闪。
                cv.RoundStroke(r, W(3), s.accent, W(1.5));
            }
            // 书名横排、单行、省略号（先量 `…` 再截，末尾不切字）。
            const wxRect inner(m_rows[i].x + 8, m_rows[i].y + 10, std::max(10, m_rows[i].width - 12),
                               bookTitleH);
            cv.Text(uikit::Ellipsize(cv, uikit::U8(row->title), f.bookTitle, W(inner.width)),
                    X(inner.x), Y(inner.y), f.bookTitle, coverInk);
        };
        for (int i = 0; i < kMaxRows; ++i) {
            if (i < shelfN) {
                const Row& row = d.rows[static_cast<size_t>(i)];
                draw_bar(i, shelf_tone(row.path.empty() ? row.title : row.path, dark), &row);
            } else {
                // 空位：与空态插画同色同形（没有书名 → 没有哈希）。
                draw_bar(i, shelf_tone(std::string("empty") + std::to_string(i), dark), nullptr);
            }
        }
        if (shelfN == 0) {
            // 只有一本书时书架上是空的（当前书在左侧主卡）：明说，而不是留一块空白。
            put_ell(std::string(lang::tr_or("home.recent.only", "暂无其它阅读记录")), f.footLab,
                    s.ink3, m_sideFoot, 0);
        } else {
            // 架线：四本共用的那条底线。
            cv.Line(X(m_sideFootRule.x), Y(m_sideFootRule.y - 10),
                    X(m_sideFootRule.x + m_sideFootRule.width), Y(m_sideFootRule.y - 10),
                    s.line, W(1));
            put(uikit::U8(d.labBooks), f.footLab, s.ink3, m_sideFoot, 0);
            // 数字取画出来的本数（rows 在 load_data 末尾才填，拼串必须留到绘制时）。
            put(uikit::U8(std::to_string(shelfN) + " " + d.bookUnit), f.footVal, s.ink1,
                m_sideFoot, 2);
        }
    } else {
        // ---- 空状态 ----
        const wxRect box = R(m_empty);
        cv.Round(box, W(10), s.panel);
        cv.RoundStroke(box, W(10), s.line, W(1));
        put_ell(d.emptyTitle, f.emptyTitle, s.ink1, m_title, 0);
        put_ell(d.emptyText, f.emptyText, s.ink2, m_meta, 0);
        {
            const wxRect r = R(m_emptyCta);
            cv.Round(r, r.height / 2.0, s.accent);
            put(uikit::U8(d.emptyCta), f.emptyCta, s.onAccent, m_emptyCta, 1);
        }
        // 书架图形：**与"有记录"时的右列书架同一构件、同一尺寸**（只是没有书名）。
        const int baseY = m_empty.y + m_empty.height - 38;
        // 右缘与"有记录"时右列书架的右缘**同一处**（= 面板内边距），两态书架才落在同一 x 序列上。
        const int artRight = m_x0 + m_contentW - kColPadX;
        const double shelfScale = 2.2;
        int totalW = 0;
        for (int i = 0; i < 4; ++i)
            totalW += static_cast<int>(std::lround(kShelfWidths[i] * shelfScale)) + kShelfGap;
        totalW -= kShelfGap;
        int bx = artRight - totalW;
        const int artLeft = bx;
        for (int i = 0; i < 4; ++i) {
            const int bw = static_cast<int>(std::lround(kShelfWidths[i] * shelfScale));
            const int bh = kShelfHeights[i];
            const wxRect bk(X(bx), Y(baseY - bh), W(bw), W(bh));
            // 空书：与真书同一套底色逻辑，但统一取淡色（没有书名 → 没有哈希）。
            const ShelfTone tone = shelf_tone(std::string("empty") + std::to_string(i),
                                              theme::is_dark());
            cv.Round(bk, W(3), wxColour(tone.r, tone.g, tone.b));
            cv.Rect(wxRect(bk.x, bk.y, W(5), bk.height),
                    wxColour(std::max(0, static_cast<int>(tone.r) - 26),
                             std::max(0, static_cast<int>(tone.g) - 26),
                             std::max(0, static_cast<int>(tone.b) - 26)));
            bx += bw + kShelfGap;
        }
        cv.Line(X(artLeft), Y(baseY + 8), X(artRight), Y(baseY + 8), s.line, W(1));
    }

    // ---- 页脚 ----
    cv.Line(X(m_pageFootRule.x), Y(m_pageFootRule.y),
            X(m_pageFootRule.x + m_pageFootRule.width), Y(m_pageFootRule.y), s.line, W(1));
    const wxString formats =
        wxString::FromUTF8("EPUB \xC2\xB7 MOBI \xC2\xB7 AZW3 \xC2\xB7 PDF \xC2\xB7 DjVu \xC2\xB7 "
                           "CHM \xC2\xB7 CBZ \xC2\xB7 CBR \xC2\xB7 TXT \xC2\xB7 HTML \xC2\xB7 MD");
    cv.Text(formats, X(m_pageFoot.x), Y(m_pageFoot.y), f.pageFoot, s.ink3);
    const wxString hint = uikit::U8(d.hint);
    cv.Text(hint, X(m_pageFoot.x + m_pageFoot.width) - cv.Measure(hint, f.pageFoot).x,
            Y(m_pageFoot.y), f.pageFoot, s.ink3);
}

int Panel::Hit(int x, int y) const
{
    if (!m_built || m_scale <= 0.0) return kActNone;
    const double px = static_cast<double>(x) / m_scale;
    const double py = static_cast<double>(y) / m_scale + m_scroll;

    if (inside(m_pill, px, py)) return kActOpen;
    for (int i = 0; i < 3; ++i)
        if (inside(m_nav[i], px, py)) return kActStats + i;

    if (m_data.hasContinue) {
        // 右列书名行先判：整卡命中区只盖左列，两者不重叠，但先判行更直观。
        const int rn = std::min<int>(static_cast<int>(m_data.rows.size()), kMaxRows);
        for (int i = 0; i < rn; ++i)
            if (inside(m_rows[i], px, py)) return kActRow + i;
        if (inside(m_openLink, px, py)) return kActOpenLink;
        if (inside(m_continueHit, px, py)) return kActContinue;
    } else {
        if (inside(m_emptyCta, px, py)) return kActOpen;
    }
    return kActNone;
}

int Panel::StepSelection(int step) const
{
    std::vector<int> ids;
    if (m_data.hasContinue) {
        ids.push_back(kActContinue);
        ids.push_back(kActOpenLink);
    }
    const int n = std::min<int>(static_cast<int>(m_data.rows.size()), kMaxRows);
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
