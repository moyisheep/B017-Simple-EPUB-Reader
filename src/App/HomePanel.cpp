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
// 行盒（设计像素）：定稿图实测格高 61 = 上内边距 10 + 数值盒 24 + 间隙 3 + 标签盒 24，
// 脚注行盒 24；眉题盒 17、总时长盒 29 亦取自同一张图的字形带位置。
constexpr int kGridNumBox  = 24;
constexpr int kGridKeyBox  = 24;
constexpr int kFootBox     = 24;
constexpr int kEyebrowBox  = 17;
constexpr int kBigBox      = 29;
constexpr int kMaxRows     = 4;    // 右列书架最多 4 本（与空态插画同一构件）
// 书脊书名竖排是默认；`SR_HOME_COVER_HORIZ=1` 临时切回横排，只为同一份数据出 A/B 对比图。
bool home_cover_horizontal()
{
    static const bool horiz = [] {
        const char* e = std::getenv("SR_HOME_COVER_HORIZ");
        return e != nullptr && e[0] == '1';
    }();
    return horiz;
}

constexpr int kShelfGap    = 10;   // 书与书之间的缝
constexpr int kShelfMaxH   = 122;  // 最高一本（空态插画里最高那本的高度）
constexpr int kShelfHeights[3] = { 86, 122, 96 };          // 三本的高度序列（沿用插画前三本）
// 记录态书脊要放下**两排**竖排字（书名 11 DIP + 作者·时长 9 DIP + 2 间距 + 左右各 4），
// 所以按插画顺序加宽到 32–42 DIP：顺序与相对高低保留，只放大。空态**同宽**——
// 两态切换时书组不整体跳动（Captain 让我判：同宽更稳，取同宽）。
// 再放宽一档（32→40）：9 DIP 的信息列 + 11 DIP 的书名列 + 5 DIP 列距 + 左右各 4
// 需要 33 DIP 净宽，40 宽才有 7 DIP 余量，不再靠压缩间距硬塞。
// 审评：4 根脊占近一半横向预算只为装饰。收到 3 根、总宽 ≤150 DIP；
// **减根数不减脊宽**：实宽 = base × 1.1 = 41.8/46.2/41.8，仍 ≥40 → 作者竖排不变短。
constexpr int kShelfWidths[3]  = { 38, 42, 38 };
constexpr int kShelfInkPadX    = 4;    // 文字距书脊左右边缘
constexpr int kShelfInkPadY    = 8;    // 文字距书脊上下边缘
constexpr int kShelfColGap     = 5;    // 两排之间的间距（盒间距；墨迹间隙实测见报告）
constexpr int kShelfRadius     = 3;    // 书脊圆角
constexpr int kShelfArtW = 17 + 24 + 26 + 14 + 3 * 6;     // 插画原宽（99）
// 参照图（1282 px / 1.25）量测 → 按卡宽 716 / 参照卡宽 894 折算后，插画≈原尺寸 1.1×。
constexpr double kShelfScale = 1.1;                       // 插画等比放大倍数（两态共用）
// 卡片内边距：空态与有记录态**逐项同一套**（同源，不各写一份）。
constexpr int kHomePadX   = 46;   // 参照图 57.6 DIP × 0.80
constexpr int kHomePadTop = 58;   // 参照图 84.8 DIP × 0.80 … 取整后与内容高度配合
constexpr int kHomePadBot = 46;   // 参照图 62.4 DIP × 0.80
constexpr int kCardProgH  = 2;    // 记录态贴底进度条高度（细到不像分割线）
constexpr int kCardProgInsetX = 12;   // 左右各内缩，不顶到卡片圆角
constexpr int kCardProgInsetY = 6;    // 离卡片下边缘的距离（不压边框）

int shelf_slot_w(int i)
{
    return static_cast<int>(std::lround(kShelfWidths[i] * kShelfScale));
}

int shelf_total_w()
{
    int w = -kShelfGap;
    for (int i = 0; i < 3; ++i) w += shelf_slot_w(i) + kShelfGap;
    return w;
}

// 四本书的槽位：**右缘对齐 + 底边齐架线**，两态共用同一份计算 → 位置/尺寸必然一致。
void layout_shelf_slots(wxRect out[3], int artRight, int baseY)
{
    int bx = artRight - shelf_total_w();
    for (int i = 0; i < 3; ++i) {
        const int bw = shelf_slot_w(i);
        out[i] = wxRect(bx, baseY - kShelfHeights[i], bw, kShelfHeights[i]);
        bx += bw + kShelfGap;
    }
}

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
    wxFont summary, cover, coverMeta;
    wxFont emptyTitle, emptyText, emptyCta, emptyLink;
};

// 截断后括号可能只剩开的一半（`三体全集（十周年`）——把**未闭合的开括号连同其后内容**一起砍掉，
// 比在行末补一个右括号更诚实：读者看到 `三体全集…`，而不是凭空长出来的 `）`。
// 全部用码位判断（ASCII 源码，避开源文件编码陷阱）。
wxString balance_brackets(const wxString& in)
{
    static const wxUniChar kOpens[] = { 0xFF08, 0x300C, 0x300E, 0x300A, 0x3008, 0x3010 };
    static const wxUniChar kCloses[] = { 0xFF09, 0x300D, 0x300F, 0x300B, 0x3009, 0x3011 };
    wxString out = in;
    for (;;) {
        int depth = 0;
        int cutAt = -1;
        for (int i = static_cast<int>(out.length()) - 1; i >= 0; --i) {
            const wxUniChar ch = out[i];
            bool isClose = false;
            for (wxUniChar c : kCloses) {
                if (ch == c) { isClose = true; break; }
            }
            if (isClose) { ++depth; continue; }
            bool isOpen = false;
            for (wxUniChar o : kOpens) {
                if (ch == o) { isOpen = true; break; }
            }
            if (isOpen) {
                if (depth == 0) { cutAt = i; break; }
                --depth;
            }
        }
        if (cutAt < 0) break;
        out = out.Left(static_cast<size_t>(cutAt));
    }
    return out;
}

wxString trim_open_tail_impl(const wxString& in)
{
    // 尾部落单的开括号/顿号/空格：先剥掉，再补省略号。
    static const wxUniChar kTail[] = { 0xFF08, 0x300C, 0x300E, 0x300A, 0x3008, 0x3010,
                                       0x0028, 0x005B, 0x007B, 0x3001, 0x0020 };
    wxString out = in;
    for (;;) {
        if (out.empty()) break;
        bool trimmed = false;
        for (wxUniChar c : kTail) {
            if (out.Last() == c) { out.RemoveLast(); trimmed = true; break; }
        }
        if (!trimmed) break;
    }
    return out;
}

Fonts make_fonts()
{
    Fonts f;
    f.word     = uikit::Font(px(13.5), true);
    f.tag      = uikit::Font(px(11.5));
    f.pill     = uikit::Font(px(12.5), true);
    // 三枚文字链接与主按钮（12.5 bold）同高同色→层级没拉开：
    // 只动一个杠杆——字号降一档（颜色本就已经是 ink2 次级）。
    // 与主按钮（12.5 bold）拉开层级：11.5 在 1.25 倍下只差 1.2 px（判据要 ≥2 px），
    // 所以取 10.5（= 13.1 px，差 2.5 px）；字号层级里 10–11 正是「区块标题/辅助链接」那一档。
    f.nav      = uikit::Font(px(10.5));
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
    // 书脊两排竖排字：书名 11 DIP 中等字重 / 作者·时长 9 DIP 次级色（Captain 指定的层次）。
    f.cover     = uikit::Font(px(11.0));
    f.coverMeta = uikit::Font(px(9.0));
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

// 参照图是去色的灰阶：浅灰三档 + 一根深色强调。强调**钉在最高那一格**（slot 1），
// 两态因此是同一套构图；暗色主题反过来（深灰三档 + 一根浅色强调）。
constexpr int kShelfAccentSlot = 1;   // 参照图里第二根（最高的那根）是深色

ShelfTone shelf_slot_tone(int slot, const std::string& key, bool dark)
{
    const unsigned hash = hash_title(key);
    if (dark) {
        if (slot == kShelfAccentSlot) return ShelfTone{ 210, 210, 210 };
        const unsigned char v = static_cast<unsigned char>(46 + (hash % 3u) * 9);
        return ShelfTone{ v, v, v };
    }
    if (slot == kShelfAccentSlot) return ShelfTone{ 60, 60, 60 };
    // 卡片底 ~250：222/230/237 相对亮差 11.0% / 7.8% / 5.1%，都 ≥4%，最浅那根也看得见。
    static const unsigned char kLight[3] = { 222, 230, 237 };
    const unsigned char v = kLight[hash % 3u];
    return ShelfTone{ v, v, v };
}

// 按**书脊底色**取一个能拉开指定亮度差的中性字色（浅脊往暗走、深脊往亮走）。
// contrast = 目标亮度差（0..1）。这样浅脊/深脊两个方向都由同一条规则保证可读。
wxColour ink_on(const ShelfTone& t, double contrast)
{
    const double lum = (0.299 * t.r + 0.587 * t.g + 0.114 * t.b) / 255.0;
    const double target = lum > 0.5 ? std::max(0.0, lum - contrast)
                                    : std::min(1.0, lum + contrast);
    const int v = std::clamp(static_cast<int>(std::lround(target * 255.0)), 0, 255);
    return wxColour(v, v, v);
}

ShelfTone shelf_tone(const std::string& key, bool dark)
{
    // 参照图是**去色的灰阶**：浅灰三档 + 一根深色强调（深色钉在最高的那一格）。
    static const ShelfTone kTones[3] = {
        { 229, 229, 229 }, { 240, 240, 240 }, { 246, 246, 246 },
    };
    const ShelfTone base = kTones[hash_title(key) % 3u];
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
    wxColour track;   // 进度轨道：面板底色 + 8% 墨（满格时两端能看见的那一点点浅色）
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
    // 轨道 = 面板底 92% + 正文墨 8%：亮/暗主题都只是"比底色深一点点"。
    {
        const int tr = (s.panel.Red() * 82 + s.ink1.Red() * 18) / 100;
        const int tg = (s.panel.Green() * 82 + s.ink1.Green() * 18) / 100;
        const int tb = (s.panel.Blue() * 82 + s.ink1.Blue() * 18) / 100;
        s.track = wxColour(tr, tg, tb);
    }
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

// 对外包装：截断去悬空开括号的规则既是绘制路径的一部，也是可被用例直接验的函数。
// 对外规则 = 先砍掉未闭合的括号段，再剥掉尾部的悬空开括号/顿号/空格。

wxString trim_open_tail(const wxString& in)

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
        // 书脊第二排**只放第一段（作者）**：竖排一列能放的字符有限，把「作者 · 时长」拼一起
        // 在 40–50 DIP 的脊上会被截成半截词（实测出现过孤零零一个「秒」）。放不下整体省略。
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
        const int padX = kHomePadX, padTop = kHomePadTop, padBot = kHomePadBot;
        const int artW = shelf_total_w();   // 放大后的四本书总宽（与有记录态同一份计算）
        const int textW = std::max(220, m_contentW - 2 * padX - artW - 24);
        const int textH = line_h(cv, f.emptyText, sc);
        const int ctaW = phys_w(uikit::U8(m_data.emptyCta), f.emptyCta) + 2 * 20;
        const int linkH = line_h(cv, f.emptyLink, sc);
        int ey = panelTop + padTop;
        m_title = wxRect(m_x0 + padX, ey, textW, line_h(cv, f.emptyTitle, sc));
        ey += m_title.height + 16;   // 与记录态同值（标题 → 正文 16）
        m_meta = wxRect(m_x0 + padX, ey, textW, textH);
        ey += textH + 30;
        m_emptyCta = wxRect(m_x0 + padX, ey, ctaW, kPillH);
        ey += kPillH;
        // 空态不再放「阅读统计 · 设置 · 字体」三个重复入口（右上角已有一份，重复即噪音）。
        (void)linkH;
        const int leftH = ey - (panelTop + padTop);
        const int artH = kShelfMaxH + 12;
        const int blockH = std::max(leftH, artH) + padTop + padBot;
        m_empty = wxRect(m_x0, panelTop, m_contentW, blockH);

        layout_shelf_slots(m_rows, m_x0 + m_contentW - kHomePadX,
                           m_empty.y + m_empty.height - padBot);
        m_sideFootRule = wxRect(m_rows[0].x - 6, m_rows[0].y + m_rows[0].height,
                                m_rows[2].x + m_rows[2].width - m_rows[0].x + 12, 1);
        // 空态的占位书没有文字，但填充区要给取证（可见度断言要在 PNG 上量 ΔL）。
        for (int i = 0; i < 3; ++i) {
            m_coverFill[i] = m_rows[i];
            m_coverName[i] = m_coverMeta[i] = wxRect();
        }
        const int footTextH = line_h(cv, f.pageFoot, sc);
        m_pageFootRule = wxRect(m_x0, m_empty.y + m_empty.height + 20, m_contentW, 1);
        m_pageFoot = wxRect(m_x0, m_empty.y + m_empty.height + 20 + 11, m_contentW, footTextH);
        m_contentH = m_pageFoot.y + footTextH + kPadY;
        return;
    }

    // ---- 有记录：**同一套骨架**（单栏 + 右插画区，无竖分栏线；间距逐项抄空态）----
    const int artW = shelf_total_w();
    const int leftX = m_x0 + kHomePadX;
    const int textW = std::max(200, m_contentW - 2 * kHomePadX - artW - 24);
    const int titleH = line_h(cv, f.emptyTitle, sc);   // 大标题 = 空态标题字号
    const int metaH = line_h(cv, f.meta, sc);
    const int pctH = line_h(cv, f.pct, sc);
    const int weakH = line_h(cv, f.summary, sc);
    const int arrowW = phys_w(wxString::FromUTF8("\xE2\x86\x92"), f.go);
    const int goW = phys_w(uikit::U8(m_data.resume), f.go) + 7 + arrowW + 2 * kPillPadX;
    const int openW = phys_w(uikit::U8(m_data.actOpen), f.go);
    const int openH = line_h(cv, f.go, sc);

    // 四段 + 主按钮，间距**与空态同一组数**：标题 → (12) 正文 → (26) 主按钮 → (10) 弱化小字；
    // 进度细轨（4 DIP）放在正文与主按钮之间那段留白里，不占额外行高。
    int ly = panelTop + kHomePadTop;
    m_title = wxRect(leftX, ly, textW, titleH);
    ly += titleH + 16;   // 标题 → 正文（视觉墨迹间距 ≈ 21 DIP，见报告 §40.2）
    m_meta = wxRect(leftX, ly, textW, metaH);
    ly += metaH + 22;    // 22：把左块压到 134 = 插画高，两态卡高严格相等
    m_go = wxRect(leftX, ly, goW, kPillH);
    m_openLink = wxRect(m_go.x + m_go.width + kNavGap,
                        m_go.y + (kPillH - openH) / 2, openW, openH);
    ly += kPillH + 6;
    m_summary = wxRect(leftX, ly, textW, weakH);

    // 百分比并进正文行（与「作者 · 时长」同排），不再在栏右端单独漂一行。
    (void)pctH;
    m_pct = wxRect();

    const int leftH = (m_summary.y + weakH) - (panelTop + kHomePadTop);
    const int artH = kShelfMaxH + 12;
    // **卡片高度与空态同式同值**：内容比插画矮时由插画撑高 → 两态卡高一致（不加高卡片）。
    const int blockH = std::max(leftH, artH) + kHomePadTop + kHomePadBot;
    m_panel = wxRect(m_x0, panelTop, m_contentW, blockH);
    m_continueHit = wxRect(leftX, panelTop + kHomePadTop, textW, blockH - kHomePadTop - kHomePadBot);

    // 插画区：右缘 + 底边与空态**同一处**（同一份 layout_shelf_slots）。
    const int artRight = m_x0 + m_contentW - kHomePadX;
    const int shelfBaseY = panelTop + blockH - kHomePadBot;
    layout_shelf_slots(m_rows, artRight, shelfBaseY);
    // 架线只覆盖书组（参照图：从第一本左缘略外到最后一本右缘），不拉到右内边距。
    {
        const int books = std::max(1, std::min<int>(static_cast<int>(m_data.rows.size()), kMaxRows));
        const int lx = m_rows[0].x - 6;
        const int rx = m_rows[books - 1].x + m_rows[books - 1].width + 6;
        m_sideFootRule = wxRect(lx, shelfBaseY, rx - lx, 1);
    }
    // 卡底进度条：左右内缩 12、离下边缘 6、2 DIP 高、两端圆角 —— 看得见轨道才像进度，
    // 满格时两端各露 1 DIP 轨道，避免被读成"给卡片加了一道下划线"。
    m_progress = wxRect(m_panel.x + kCardProgInsetX,
                        m_panel.y + m_panel.height - kCardProgInsetY - kCardProgH,
                        m_panel.width - 2 * kCardProgInsetX, kCardProgH);

    const int footTextH = line_h(cv, f.pageFoot, sc);
    m_pageFootRule = wxRect(m_x0, m_panel.y + m_panel.height + 20, m_contentW, 1);
    m_pageFoot = wxRect(m_x0, m_panel.y + m_panel.height + 20 + 11, m_contentW, footTextH);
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
        // ---- 有记录：单栏构图，与空态同一套内边距、同一处书架（没有竖分栏线）----
        const wxRect card = R(m_panel);
        cv.Round(card, W(10), s.panel);
        cv.RoundStroke(card, W(10), s.line, W(1));

        // 层级：书名（空态标题字号）= 焦点；正文压成**一行**；进度是一条细轨。
        put_ell(d.bookTitle, f.emptyTitle, s.ink1, m_title, 0);
        // 「上次读到哪」跟在百分比后面，不新增行：读者最在意的一个量。
        // 两处时长不是同一个量（本书累计 vs 今日合计），不能并成一个数；
        // 给它们各自加主语，读者一眼知道哪个是哪个。
        std::string metaLine;
        {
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
        }
        if (d.progressPct >= 0) {
            metaLine += "  ·  " + std::to_string(d.progressPct) + "%";
        }
        // 只有一章的书（小说集篇类）不报位置：「第 1/1 章」不告诉读者任何东西。
        if (d.spineTotal > 1 && d.spineNo > 0) {
            metaLine += "  ·  第 " + std::to_string(d.spineNo) + "/" +
                        std::to_string(d.spineTotal) + " 章";
        }
        put_ell(metaLine, f.meta, s.ink3, m_meta, 0);
        if (d.progressPct >= 0) {
            // 卡底进度条：极浅轨道 + accent 填充；填充两端留 1 DIP 轨道，
            // 所以 100% 也看得出这是"填满的进度条"而不是一条通栏线。
            const wxRect tr = R(m_progress);
            const double radius = tr.height / 2.0;
            // 轨道提到与卡片底≥3:1：旧值太浅，读起来像误画的装饰线。
            const wxColour track((s.panel.Red() + s.accent.Red()) / 2,
                                 (s.panel.Green() + s.accent.Green()) / 2,
                                 (s.panel.Blue() + s.accent.Blue()) / 2);
            cv.Round(tr, radius, track);
            const double ratio = static_cast<double>(d.progressPct) / 100.0;
            // 填充不取纯 accent（100% 时会被读成一条黑粗线）：往面板底混 40%。
            const wxColour fill((s.accent.Red() * 60 + s.panel.Red() * 40) / 100,
                                (s.accent.Green() * 60 + s.panel.Green() * 40) / 100,
                                (s.accent.Blue() * 60 + s.panel.Blue() * 40) / 100);
            const int reveal = W(2);   // 两端各露 2 DIP 轨道（1.25 缩放下约 2.5 设备像素，肉眼可见）
            const int wMax = std::max(W(kCardProgH), tr.width - 2 * reveal);
            const int fw = std::clamp(static_cast<int>(std::lround(wMax * ratio)), W(kCardProgH), wMax);
            cv.Round(wxRect(tr.x + reveal, tr.y, fw, tr.height), radius, fill);
        }
        {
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
            if (m_hover == kActOpenLink) {
                wxRect r = R(m_openLink);
                r.Inflate(W(6), W(4));
                cv.Round(r, W(6), s.hover);
            }
            put_ell(d.actOpen, f.go, s.ink2, m_openLink, 0);
        }
        // 弱化小字：今日 X 分 · 上次 今天（缺项不画，不编数）。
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
        // ---- 书架：与空态**同一处、同一尺寸**；有记录的书写竖排书名，整本可点 ----
        const int shelfN = std::min<int>(static_cast<int>(d.rows.size()), kMaxRows);
        const bool dark = theme::is_dark();
        // 书名 ≥45% 亮度差、信息列 ≥28%——两个方向（浅脊/深脊）都按底色算，不按主题猜。
        auto spine_ink = [](const ShelfTone& t) { return ink_on(t, 0.50); };
        const bool horiz = home_cover_horizontal();
        for (int i = 0; i < shelfN; ++i) {
            const wxRect& br = m_rows[i];
            const Row& row = d.rows[static_cast<size_t>(i)];
            const ShelfTone tone =
                shelf_slot_tone(i, row.path.empty() ? row.title : row.path, dark);
            const wxColour coverInk = spine_ink(tone);
            const wxRect r = R(br);
            // 底部轻微投影：书"坐"在架上，不是浮着的色块。
            cv.Rect(wxRect(r.x + W(1), r.y + r.height, r.width, W(1)), s.line);
            cv.Round(r, W(3), wxColour(tone.r, tone.g, tone.b));
            // 书脊：左侧 3 DIP 同色深带（厚度感），右缘一条 1 DIP 高光把书从色块变成书。
            cv.Rect(wxRect(r.x, r.y, W(3), r.height),
                    wxColour(std::max(0, static_cast<int>(tone.r) - 30),
                             std::max(0, static_cast<int>(tone.g) - 30),
                             std::max(0, static_cast<int>(tone.b) - 30)));
            cv.Rect(wxRect(r.x + r.width - W(1), r.y, W(1), r.height),
                    wxColour(std::min(255, static_cast<int>(tone.r) + 18),
                             std::min(255, static_cast<int>(tone.g) + 18),
                             std::min(255, static_cast<int>(tone.b) + 18)));
            if (m_hover == kActRow + i || m_sel == kActRow + i) {
                // 悬停/选中：只加一层淡描边，不改变几何 → 命中区稳定、不会闪。
                cv.RoundStroke(r, W(3), s.accent, W(1.5));
            }
            Data::CoverFit& fit = d.coverFit[i];
            fit = Data::CoverFit{};
            const wxString title = uikit::U8(row.title);
            m_coverFill[i] = br;
            if (horiz) {
                // 横排（对照用，`SR_HOME_COVER_HORIZ=1`）：单行 + 省略号，单排。
                const wxRect inner(br.x + 6, br.y + 10, std::max(10, br.width - 10),
                                   line_h(cv, f.cover, sc));
                const wxString cut = uikit::Ellipsize(cv, title, f.cover, W(inner.width));
                fit.capacity = static_cast<int>(title.length());
                fit.ellipsis = cut.length() < title.length();
                fit.shown = static_cast<int>(cut.length()) - (fit.ellipsis ? 1 : 0);
                cv.Text(cut, X(inner.x), Y(inner.y), f.cover, coverInk);
                m_coverName[i] = inner;
                m_coverMeta[i] = wxRect();
                continue;
            }
            // ---- 两排竖排：**右列书名、左列作者·时长** ----
            // 理由：中文竖排右起为先读 → 书名在右（靠书脊中线一侧），作者·时长在左（贴书脊接缝，
            // 作次要信息）；两列间距 2 DIP，四边留白 上/下 ≥8、左/右 ≥4（见 kShelfInkPad*）。
            const wxSize gName = cv.Measure(wxString::FromUTF8("\xE5\xAD\x97"), f.cover);
            const wxSize gMeta = cv.Measure(wxString::FromUTF8("\xE5\xAD\x97"), f.coverMeta);
            const int colNameW = std::max(1, static_cast<int>(std::lround(gName.x / sc)));
            const int colMetaW = std::max(1, static_cast<int>(std::lround(gMeta.x / sc)));
            // 两列作为一个整体水平居中：宽脊不会一边挤一边空（左右留白因此相等且 ≥4）。
            const int blockW = colMetaW + kShelfColGap + colNameW;
            const int blockX = br.x + (br.width - blockW) / 2;
            const int leftX2 = blockX;
            const int rightX = blockX + colMetaW + kShelfColGap;
            const int innerH = std::max(1, br.height - 2 * kShelfInkPadY);
            m_coverName[i] = wxRect(rightX, br.y + kShelfInkPadY, colNameW, innerH);
            m_coverMeta[i] = wxRect(leftX2, br.y + kShelfInkPadY, colMetaW, innerH);

            // 逐字从上往下堆；放不下先量 `…` 再截，末尾留省略号而不是切半个字。
            auto stack = [&](const std::string& text, const wxFont& fo, int colX, int colW,
                             const wxColour& ink, bool countFit, wxFont& dummy) {
                (void)dummy;
                const wxSize g = cv.Measure(wxString::FromUTF8("\xE5\xAD\x97"), fo);
                const int step = std::max(1, static_cast<int>(std::lround(g.y / sc * 0.95)));
                const int cap = std::max(1, innerH / step);
                wxString shown = uikit::U8(text);
                bool cut = false;
                if (static_cast<int>(shown.length()) > cap) {
                    shown = shown.Left(static_cast<size_t>(std::max(1, cap - 1)));
                    shown = trim_open_tail(shown);   // 半截括号整段砍掉 + 行末不留悬空开括号
                    shown += wxString::FromUTF8("\xE2\x80\xA6");
                    cut = true;
                }
                if (countFit) {
                    fit.capacity = cap;
                    fit.shown = static_cast<int>(shown.length()) - (cut ? 1 : 0);
                    fit.ellipsis = cut;
                }
                int y = br.y + kShelfInkPadY + std::max(0, (innerH - cap * step) / 2);
                for (size_t k = 0; k < static_cast<size_t>(shown.length()); ++k) {
                    const wxString ch = shown.Mid(k, 1);
                    const int cw = cv.Measure(ch, fo).x;
                    cv.Text(ch, X(colX) + (W(colW) - cw) / 2, Y(y), fo, ink);
                    y += step;
                }
            };
            const wxColour metaInk = ink_on(tone, 0.34);
            d.coverNameLen[i] = static_cast<int>(uikit::U8(row.title).length());
            d.coverMetaLen[i] = static_cast<int>(uikit::U8(row.coverMeta).length());
            wxFont noop1 = f.cover, noop2 = f.coverMeta;
            stack(row.title, f.cover, rightX, colNameW, coverInk, true, noop1);
            stack(row.coverMeta, f.coverMeta, leftX2, colMetaW, metaInk, false, noop2);
        }
        for (int i = shelfN; i < kMaxRows; ++i) {
            d.coverFit[i] = Data::CoverFit{};
            d.coverNameLen[i] = d.coverMetaLen[i] = 0;
            m_coverName[i] = m_coverMeta[i] = m_coverFill[i] = wxRect();
        }
        (void)spine_ink;
        // 架线：书坐在这条线上（与空态同一条）。
        cv.Line(X(m_sideFootRule.x), Y(m_sideFootRule.y),
                X(m_sideFootRule.x + m_sideFootRule.width), Y(m_sideFootRule.y), s.line, W(1));
        if (shelfN == 0) {
            // 只有一本书时书架上是空的（当前书在左侧主卡）：明说，而不是留一块空白。
            // 只有一本书时书架是空的：说明写在整个插画区宽度内（不能只写成一根书脊宽）。
            const wxRect note(m_rows[0].x - 6, m_sideFootRule.y - 22,
                              m_x0 + m_contentW - kHomePadX - m_rows[0].x + 6,
                              line_h(cv, f.footLab, sc));
            put_ell(std::string(lang::tr_or("home.recent.only", "暂无其它阅读记录")), f.footLab,
                    s.ink3, note, 0);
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
        // 书架图形：**与"有记录"态同一处、同一尺寸**（槽位来自同一份 layout_shelf_slots），
        // 只是没有书名。空态允许四根全是空书——有记录态不许留空装饰条。
        const bool darkEmpty = theme::is_dark();
        for (int i = 0; i < 3; ++i) {
            const wxRect& br = m_rows[i];
            const ShelfTone tone =
                shelf_slot_tone(i, std::string("empty") + std::to_string(i), darkEmpty);
            const wxRect r = R(br);
            cv.Rect(wxRect(r.x + W(1), r.y + r.height, r.width, W(1)), s.line);
            cv.Round(r, W(3), wxColour(tone.r, tone.g, tone.b));
            cv.Rect(wxRect(r.x, r.y, W(3), r.height),
                    wxColour(std::max(0, static_cast<int>(tone.r) - 30),
                             std::max(0, static_cast<int>(tone.g) - 30),
                             std::max(0, static_cast<int>(tone.b) - 30)));
            cv.Rect(wxRect(r.x + r.width - W(1), r.y, W(1), r.height),
                    wxColour(std::min(255, static_cast<int>(tone.r) + 18),
                             std::min(255, static_cast<int>(tone.g) + 18),
                             std::min(255, static_cast<int>(tone.b) + 18)));
        }
        cv.Line(X(m_rows[0].x - 8), Y(m_rows[0].y + m_rows[0].height),
                X(m_rows[2].x + m_rows[2].width), Y(m_rows[0].y + m_rows[0].height), s.line, W(1));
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
