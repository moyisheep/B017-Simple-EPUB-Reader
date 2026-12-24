// HomePanel.height —— 主页自绘面板（设计系统 v2，零 HTML/零 litehtml）。
//
// 口径（数值唯一来源 `docs/design-spec-v1.md` §3 §4，Gemini Helium 定稿）：
//   1. 版心 880（含左右 48）/ 窄窗 480（含左右 20）；报头 60 高、下 1 DIP hairline；
//   2. 单焦点卡（左文右脊）：卡内边距 44/48/60（窄窗 24/24/52）、圆角 12、描边 1；
//   3. 书脊条宽 41、条高 132/168/146（窄窗 96/120/106）、间距 14（窄窗 12）；
//      基线只覆盖书脊组所在的 171 盒子（宽窗）/ 整行（窄窗）；
//   4. 进度条：左右内缩 12、距卡底 15、高 3、轨道 border、填充 ink2；无数据不画；
//   5. 全部颜色取自 theme token（三套主题见 spec §1），字号/间距按设计像素。
//
// 数据由 load_data() 从既有统计链（stats_load / stats_fmt_* / home_meta_line）聚合，
// 与 HTML 模板版（Panels.cpp compose_homepage_html）同源，仅呈现端不同。
#pragma once

#include "../Widgets/Widgets.h"

#include <string>
#include <vector>

#include "Draw.h"

namespace home {

// 命中/激活动作：0 = 空白；1..4 报头入口；10 继续阅读卡；20+i 最近阅读第 i 行。
enum ActId {
    kActNone     = 0,
    kActOpen     = 1,
    kActStats    = 2,
    kActPrefs    = 3,
    kActFont     = 4,
    kActContinue = 10,
    kActOpenLink = 5,   // 续读卡里的次要动作「打开文件」（主按钮是继续阅读）
    kActRow      = 20,
};

struct Row {
    std::string title;
    std::string meta;   // 作者 · 相对时间 · 已读时长（缺项自动省略）
    std::string path;   // 空串 = 该行退化为「打开文件」
    std::string coverMeta;   // 书脊第二排：作者 · 本书阅读时长（缺项自动省略）
};

struct Data {
    bool loaded = false;
    bool hasContinue = false;
    // 章节进度百分比；<0 表示无数据（无章节序号或无总章数）→ 整块省略。
    int progressPct = -1;
    // 「上次读到哪」（审评扣分项）：章序号 / 总章数，与百分比同一行。
    int spineNo = 0;          // 1 基；0 = 无数据
    int spineTotal = 0;
    std::string title;        // 字标
    std::string subtitle;     // 副标题
    std::string hint;         // 页脚右侧提示
    std::string actOpen;      // 报头胶囊
    std::string actStats;
    std::string actPrefs;
    std::string actFont;
    std::string secContinue;  // 眉题「继续阅读」
    std::string secTime;      // 眉题「总阅读时长」
    std::string secRecent;    // 分区标题「最近阅读」
    std::string resume;       // 胶囊「继续阅读」
    std::string bookTitle;    // 续读书名（不预截断，绘制时按列宽省略）
    std::string bookMeta;     // 续读元信息（作者 · 相对时间 · 本书时长）
    // 主卡要给时长加主语（「本书 10 秒」对「今日 21 分」），所以三段分开存。
    std::string bookAuthor, bookRel, bookDur;
    std::string lastSeen;     // 上次阅读的相对时间（同上 stats 派生；空 = 无数据不画）
    std::string bookPath;     // 续读书文件路径（空 = 退化为「打开文件」）
    std::string totalTime;    // 总时长复合串（数字与单位混排，如 "16 小时 10 分"）
    std::string today;
    std::string week;
    std::string month;
    std::string streak;
    std::string labToday;
    std::string labWeek;
    std::string labMonth;
    std::string labStreak;
    std::string labBooks;
    std::string bookCount;
    std::string bookUnit;     // 「本 / books」单位；本数与画出来的本数在绘制时拼，避免取到空 rows
    // 每格书脊竖排书名的容量/实际字数/是否省略（绘制时记，供取证钩子回报；不改数据流）。
    struct CoverFit {
        int capacity = 0;
        int shown = 0;
        bool ellipsis = false;
    };
    mutable CoverFit coverFit[4];
    mutable int coverNameLen[4] = { 0, 0, 0, 0 };   // 书名/信息列的实际字符数（0 = 数据缺项）
    mutable int coverMetaLen[4] = { 0, 0, 0, 0 };
    std::string emptyTitle;
    std::string emptyText;
    std::string emptyCta;
    std::vector<Row> rows;    // 最近阅读（第 2 本起，最多 5 行）
};

// 书脊书名截断前去掉尾部的悬空开括号/标点（`（「『《〈【( [ {` 与空格），
// 避免出现「三体全集（十周年…」这种行末挂半个括号的观感。钩子直接调它做用例。
std::wstring trim_open_tail(const std::wstring& in);

// 聚合主页数据（统计/书目 → 呈现层模型）。成本 = 一次 stats_load，调用方按需缓存。
Data load_data();

// 执行命中项：走既有 navigate_link 的 sr:// 命令面，不新增平台件。
void activate(int id);

class Panel {
public:
    void SetData(Data data);
    const Data& data() const { return m_data; }

    // 量版式并返回内容总高（设计像素）。尺寸/缩放不变时复用上次结果。
    int Measure(int width, int height, double scale);
    // 绘制到 dc：窗口 DC 的 area 是设计 DIP（本后端画布 DC 已按 DPI 缩放），
    // 离屏物理位图则 area 是物理像素、scale 是折算倍率；scroll 为纵向滚动量（DIP）。
    void Paint(widgets::Canvas& c, const widgets::Rect& area, float scroll, double scale);
    int ContentHeight() const { return m_contentH; }

    // 钩子取证：版式盒（设计像素，未含滚动）。
    const widgets::Rect& geom_title() const { return m_title; }
    const widgets::Rect& geom_go() const { return m_go; }
    const widgets::Rect& geom_open_link() const { return m_openLink; }
    const widgets::Rect& geom_meta() const { return m_meta; }
    const widgets::Rect& geom_summary() const { return m_summary; }
    widgets::Rect geom_row(int i) const { return (i >= 0 && i < 8) ? m_rows[i] : widgets::Rect(); }
    const widgets::Rect& geom_card() const { return m_card; }
    const widgets::Rect& geom_shelf_rule() const { return m_sideFootRule; }
    const widgets::Rect& geom_progress() const { return m_progress; }
    // 书脊两排文字（书名 / 作者·时长）的矩形，供钩子断言"矩形在书脊内且互不重叠"。
    widgets::Rect geom_cover_name(int i) const { return (i >= 0 && i < 4) ? m_coverName[i] : widgets::Rect(); }
    widgets::Rect geom_cover_meta(int i) const { return (i >= 0 && i < 4) ? m_coverMeta[i] : widgets::Rect(); }
    widgets::Rect geom_cover_fill(int i) const { return (i >= 0 && i < 4) ? m_coverFill[i] : widgets::Rect(); }

    // 命中测试：客户端物理像素坐标；无命中返回 kActNone。
    int Hit(int x, int y) const;
    void SetHover(int id) { m_hover = id; }
    int Hover() const { return m_hover; }
    void SetSelection(int id) { m_sel = id; }
    int Selection() const { return m_sel; }
    // 上/下移动选中项（只走过可激活项），返回新的选中 id。
    int StepSelection(int step) const;

private:
    void Layout(draw::Canvas& cv, int width, int height, double draw_scale,
                double metrics_scale);
    void Draw(draw::Canvas& cv, int dx, int dy) const;

    Data m_data;
    bool m_built = false;
    int m_viewW = 0;
    int m_viewH = 0;
    double m_scale = 1.0;
    int m_contentW = 0;
    int m_contentH = 0;
    int m_x0 = 0;
    int m_hover = kActNone;
    int m_sel = kActNone;
    float m_scroll = 0.0f;   // 最近一次绘制的滚动量（命中测试换算用）

    // 版式盒（设计像素、未含滚动）。
    widgets::Rect m_mark, m_wordmark, m_tagline;
    widgets::Rect m_nav[4];
    int m_mastRuleY = 0;
    widgets::Rect m_card;
    widgets::Rect m_continueHit, m_title, m_meta, m_go, m_pct;
    bool m_titleTwoLines = false;   // 书名是否已在版式里换成两行（评审 1）
    // 续读卡书名折行结果（Layout 里按当前宽度算好，Draw 直接画，避免两处测量不一致）。
    widgets::Rect m_summary, m_openLink;          // 按钮下方摘要行 / 次要入口「打开文件」
    widgets::Rect m_progress;                     // 已读进度行
    widgets::Rect m_sideFootRule;   // 书架基线
    widgets::Rect m_rows[8];                      // 右列「最近阅读」书名行（点击直接打开）
    widgets::Rect m_pageFootRule, m_pageFoot;
    widgets::Rect m_emptyCta;
    // 书脊两排文字 + 填充区（Draw 是 const，绘制时顺手记下来给钩子取证）。
    mutable widgets::Rect m_coverName[4], m_coverMeta[4], m_coverFill[4];
};

// 进程内唯一主页面板（UI 线程独占）。
Panel& panel();

} // namespace home
