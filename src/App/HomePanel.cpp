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
constexpr int kMaxRows     = 5;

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
    f.pageFoot = uikit::Font(px(11));
    f.emptyTitle = uikit::Font(px(32), true);
    f.emptyText  = uikit::Font(px(13));
    f.emptyCta   = uikit::Font(px(12.5), true);
    f.emptyLink  = uikit::Font(px(12.5));
    return f;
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
struct TimeToken {
    wxString text;
    bool is_number = false;
};

std::vector<TimeToken> split_time(const std::string& s)
{
    std::vector<TimeToken> out;
    std::string cur;
    auto flush = [&]() {
        if (cur.empty()) return;
        bool numeric = true;
        for (char ch : cur)
            if (!std::isdigit(static_cast<unsigned char>(ch)) && ch != '.' && ch != ',')
                numeric = false;
        out.push_back(TimeToken{ uikit::U8(cur), numeric });
        cur.clear();
    };
    for (char ch : s) {
        if (ch == ' ' || ch == '\t') { flush(); continue; }
        cur += ch;
    }
    flush();
    return out;
}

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
    const std::string bookUnit = std::string(lang::tr_or("home.unit.books", en ? "books" : "本"));
    d.bookCount = std::to_string(sd.bookCount) + " " + bookUnit;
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

    for (int i = 0; i < 5; ++i) m_rows[i] = wxRect();
    for (int i = 0; i < 3; ++i) m_emptyLinks[i] = wxRect();
    m_go = m_pct = m_grid = m_sideFootRule = m_sideFoot = wxRect();
    m_empty = wxRect();

    if (!m_data.hasContinue) {
        // ---- 空状态：引导 + 主按钮 + 次级入口 + 右侧书脊（结构同基线版，只换 token）----
        const int padX = 40, padTop = 42, padBot = 38;
        const int artW = 190;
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
        ey += kPillH + 18;
        int lx = m_x0 + padX;
        const wxString linkText[3] = { uikit::U8(m_data.actStats), uikit::U8(m_data.actPrefs),
                                       uikit::U8(m_data.actFont) };
        for (int i = 0; i < 3; ++i) {
            const int w = phys_w(linkText[i], f.emptyLink);
            m_emptyLinks[i] = wxRect(lx, ey, w, linkH);
            lx += w + 18;
        }
        const int leftH = (ey + linkH) - (panelTop + padTop);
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

    // ---- 左列：继续阅读 ----
    int ly = panelTop + kPanelPadTop;
    m_eyeLeft = wxRect(leftX, ly, leftInnerW, eyeH);
    ly += eyeH + 12;
    // 书名折行：长书名不再被省略号截断，卡片随行数增高（右侧统计卡同高对齐）。
    const int titleLH = line_h(cv, f.title, sc);
    m_titleLines = uikit::WrapText(cv, uikit::U8(m_data.bookTitle), f.title, leftInnerW,
                                   kTitleMaxLines);
    const int titleLines = static_cast<int>(std::max<size_t>(1, m_titleLines.size()));
    m_title = wxRect(leftX, ly, leftInnerW, titleLines * titleLH);
    ly += m_title.height + 6;
    m_meta = wxRect(leftX, ly, leftInnerW, line_h(cv, f.meta, sc));
    ly += m_meta.height;
    const int leftBlock = (ly - panelTop) + 18 + kPillH;

    // ---- 右列：阅读统计 ----
    int sy = panelTop + kPanelPadTop;
    m_eyeSide = wxRect(sideX, sy, sideInnerW, eyeH);
    sy += eyeH + 12;
    m_big = wxRect(sideX, sy, sideInnerW, kBigBox);
    sy += m_big.height + 14;
    const int cellH = 10 + kGridNumBox + 3 + kGridKeyBox;
    const int gridH = 1 + 2 * cellH;
    m_grid = wxRect(sideX, sy, sideInnerW, gridH);
    const int halfW = sideInnerW / 2;
    m_gridCell[0] = wxRect(sideX, sy + 1, halfW, cellH);
    m_gridCell[1] = wxRect(sideX + halfW, sy + 1, sideInnerW - halfW, cellH);
    m_gridCell[2] = wxRect(sideX, sy + 1 + cellH, halfW, cellH);
    m_gridCell[3] = wxRect(sideX + halfW, sy + 1 + cellH, sideInnerW - halfW, cellH);
    sy += gridH;
    const int footH = 10 + kFootBox;
    const int sideBlock = (sy - panelTop) + footH;

    const int contentH = std::max(leftBlock, sideBlock);
    m_panel = wxRect(m_x0, panelTop, m_contentW, kPanelPadTop + contentH + kPanelPadBot);
    const int panelBottom = m_panel.y + m_panel.height;

    // 胶囊贴面板底；百分比与之同排右对齐。
    const int arrowW = phys_w(wxString::FromUTF8("\xE2\x86\x92"), f.go);
    const int goW = phys_w(uikit::U8(m_data.resume), f.go) + 7 + arrowW + 2 * kPillPadX;
    m_go = wxRect(leftX, panelBottom - kPanelPadBot - kPillH, goW, kPillH);
    const int pctW = m_data.progressPct >= 0
        ? phys_w(wxString::Format(wxT("%d%%"), m_data.progressPct), f.pct)
        : 0;
    m_pct = wxRect(leftX + leftInnerW - pctW, m_go.y, pctW, kPillH);
    m_continueHit = wxRect(m_panel.x, m_panel.y, m_contentW - kSideW, m_panel.height);
    m_sideFootRule = wxRect(sideX, panelBottom - kPanelPadBot - footH, sideInnerW, 1);
    m_sideFoot = wxRect(sideX, panelBottom - kPanelPadBot - footH + 10, sideInnerW, footH - 10);

    // ---- 最近阅读 ----
    int ry = panelBottom + kSecGap;
    m_sec = wxRect(m_x0, ry, m_contentW, line_h(cv, f.sec, sc) + kSecPadB + 1);
    ry += m_sec.height;
    const int n = std::min<int>(static_cast<int>(m_data.rows.size()), kMaxRows);
    for (int i = 0; i < n; ++i) m_rows[i] = wxRect(m_x0, ry + i * kRowH, m_contentW, kRowH);
    ry += n * kRowH;

    // ---- 页脚 ----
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
        {
            // 逐行绘制 Layout 里算好的折行结果（同一份测量，避免 Layout/Draw 不一致）。
            const int titleLH = line_h(cv, f.title, sc);
            for (size_t i = 0; i < m_titleLines.size(); ++i) {
                cv.Text(m_titleLines[i], X(m_title.x),
                        Y(m_title.y + static_cast<int>(i) * titleLH), f.title, s.ink1);
            }
        }
        put_ell(d.bookMeta, f.meta, s.ink3, m_meta, 0);

        {
            const wxRect r = R(m_go);
            cv.Round(r, r.height / 2.0, m_hover == kActContinue ? s.panel : s.page);
            cv.RoundStroke(r, r.height / 2.0, s.strong, W(1));
            const wxString label = uikit::U8(d.resume);
            const int ty = m_go.y + (kPillH - line_h(cv, f.go, sc)) / 2;
            cv.Text(label, X(m_go.x + kPillPadX), Y(ty), f.go, s.ink1);
            cv.Text(wxString::FromUTF8("\xE2\x86\x92"),
                    X(m_go.x + kPillPadX) + cv.Measure(label, f.go).x + W(7), Y(ty), f.go,
                    s.ink3);
        }
        if (d.progressPct >= 0)
            put(wxString::Format(wxT("%d%%"), d.progressPct), f.pct, s.ink3, m_pct, 2);

        eyebrow(m_eyeSide, d.secTime);
        {
            // 总时长：数字段 24 等宽 ink1、单位段 12 常规 ink3，数字与单位间留 6。
            int tx = m_big.x;
            const int bigH = line_h(cv, f.big, sc);
            const int unitH = line_h(cv, f.unit, sc);
            const int ty = m_big.y + (m_big.height - bigH) / 2;
            for (const TimeToken& tok : split_time(d.totalTime)) {
                const wxFont& fo = tok.is_number ? f.big : f.unit;
                const wxColour& co = tok.is_number ? s.ink1 : s.ink3;
                const int oy = tok.is_number ? ty : ty + (bigH - unitH);
                cv.Text(tok.text, X(tx), Y(oy), fo, co);
                tx += tw(tok.text, fo) + 6;
            }
        }

        cv.Line(X(m_grid.x), Y(m_grid.y), X(m_grid.x + m_grid.width), Y(m_grid.y), s.line, W(1));
        const int gx = m_grid.x + m_grid.width / 2;
        cv.Line(X(gx), Y(m_grid.y), X(gx), Y(m_grid.y + m_grid.height), s.line, W(1));
        const std::string cellNum[4] = { d.today, d.week, d.month, d.streak };
        const std::string cellKey[4] = { d.labToday, d.labWeek, d.labMonth, d.labStreak };
        for (int i = 0; i < 4; ++i) {
            wxRect c = m_gridCell[i];
            const int padL = (i % 2 == 1) ? 16 : 0;
            c.x += padL;
            c.width -= padL;
            put(uikit::Ellipsize(cv, uikit::U8(cellNum[i]), f.num, W(c.width)),
                f.num, s.ink1, wxRect(c.x, c.y + 10, c.width, kGridNumBox), 0);
            put(uikit::Ellipsize(cv, uikit::U8(cellKey[i]), f.key, W(c.width)),
                f.key, s.ink3, wxRect(c.x, c.y + 10 + kGridNumBox + 3, c.width, kGridKeyBox), 0);
        }

        cv.Line(X(m_sideFootRule.x), Y(m_sideFootRule.y),
                X(m_sideFootRule.x + m_sideFootRule.width), Y(m_sideFootRule.y), s.line, W(1));
        put(uikit::U8(d.labBooks), f.footLab, s.ink3, m_sideFoot, 0);
        put(uikit::U8(d.bookCount), f.footVal, s.ink1, m_sideFoot, 2);

        // ---- 最近阅读 ----
        {
            const int secH = line_h(cv, f.sec, sc);
            cv.Circle(X(m_sec.x + 2), Y(m_sec.y + secH / 2), std::max(1, W(2)), s.ink3);
            cv.Text(uikit::U8(d.secRecent), X(m_sec.x + 8), Y(m_sec.y), f.sec, s.ink3);
            const int lineY = m_sec.y + m_sec.height - 1;
            cv.Line(X(m_sec.x), Y(lineY), X(m_sec.x + m_sec.width), Y(lineY), s.line, W(1));
        }
        const int n = std::min<int>(static_cast<int>(d.rows.size()), kMaxRows);
        const int idxH = line_h(cv, f.idx, sc);
        const int titleH = line_h(cv, f.rowTitle, sc);
        const int metaH = line_h(cv, f.rowMeta, sc);
        for (int i = 0; i < n; ++i) {
            const wxRect rr = m_rows[i];
            const int id = kActRow + i;
            if (m_hover == id || m_sel == id)
                cv.Rect(wxRect(X(rr.x), Y(rr.y), W(rr.width), W(rr.height - 1)), s.hover);
            const Row& row = d.rows[static_cast<size_t>(i)];
            cv.Text(wxString::Format(wxT("%02d"), i + 1), X(rr.x), Y(rr.y + (kRowH - idxH) / 2),
                    f.idx, s.ink3);
            const int metaW = tw(uikit::U8(row.meta), f.rowMeta);
            const int titleW = std::max(60, rr.width - kIdxW - kRowMetaPad - metaW);
            cv.Text(uikit::Ellipsize(cv, uikit::U8(row.title), f.rowTitle, W(titleW)),
                    X(rr.x + kIdxW), Y(rr.y + (kRowH - titleH) / 2), f.rowTitle, s.ink1);
            put(uikit::U8(row.meta), f.rowMeta, s.ink3,
                wxRect(rr.x, rr.y, rr.width, kRowH), 2);
            if (i + 1 < n)
                cv.Line(X(rr.x), Y(rr.y + kRowH - 1), X(rr.x + rr.width), Y(rr.y + kRowH - 1),
                        s.line, W(1));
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
        const std::string linkLabel[3] = { d.actStats, d.actPrefs, d.actFont };
        for (int i = 0; i < 3; ++i) {
            const int id = kActStats + i;
            if (m_hover == id) {
                wxRect r = R(m_emptyLinks[i]);
                r.Inflate(W(6), W(4));
                cv.Round(r, W(6), s.hover);
            }
            put(uikit::U8(linkLabel[i]), f.emptyLink, s.ink2, m_emptyLinks[i], 0);
            if (i < 2)
                cv.Circle(X(m_emptyLinks[i].x + m_emptyLinks[i].width + 9),
                          Y(m_emptyLinks[i].y + m_emptyLinks[i].height / 2), std::max(1, W(1)),
                          s.ink3);
        }
        // 书架图形：四根书脊 + 底座发丝线，纯 token 配色（无图片资源）。
        const int baseY = m_empty.y + m_empty.height - 38;
        const int artRight = m_x0 + m_contentW - 40;
        const int artW = 17 + 24 + 26 + 14 + 3 * 6;
        const int artLeft = artRight - artW;
        const int spec[4][3] = { { 17, 86, 0 }, { 24, 122, 1 }, { 26, 96, 2 }, { 14, 108, 3 } };
        int bx = artLeft;
        for (int i = 0; i < 4; ++i) {
            const int bw = spec[i][0], bh = spec[i][1];
            const wxRect bk(X(bx), Y(baseY - bh), W(bw), W(bh));
            if (spec[i][2] == 1) cv.Round(bk, W(4), s.accent);
            else if (spec[i][2] == 2) {
                cv.Round(bk, W(4), s.panel);
                cv.RoundStroke(bk, W(4), s.line, W(1));
            } else if (spec[i][2] == 3) cv.Round(bk, W(4), s.hover);
            else cv.Round(bk, W(4), s.line);
            bx += bw + 6;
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
        if (inside(m_continueHit, px, py)) return kActContinue;
    } else {
        if (inside(m_emptyCta, px, py)) return kActOpen;
        for (int i = 0; i < 3; ++i)
            if (inside(m_emptyLinks[i], px, py)) return kActStats + i;
    }
    const int n = std::min<int>(static_cast<int>(m_data.rows.size()), kMaxRows);
    for (int i = 0; i < n; ++i)
        if (inside(m_rows[i], px, py)) return kActRow + i;
    return kActNone;
}

int Panel::StepSelection(int step) const
{
    std::vector<int> ids;
    if (m_data.hasContinue) ids.push_back(kActContinue);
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
