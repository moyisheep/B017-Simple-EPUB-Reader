// TocListView.height —— 目录栏自绘扁平分级列表（UI 重设计批 6）。
//
// 显示模式：不再用缩进表示层级。每行 = 层级编号（1 / 1.2 / 1.2.3，次要色）+ 标签
//（有子项的分组行加粗）+ 自绘折叠三角；左侧最多两级 1px 细轨提示归属（depth≥2
// 收敛为两级，避免深层缩进挤压标签）；选中行 = accent_soft 淡底 + 2px accent 脊；
// 悬停行 = hover_bg；仅分组行底部画 hairline。颜色全部取自 theme::current()，
// 主题切换后重绘即可；零平台特定 API（wxMSW / wxGTK3 同源）。
#pragma once


#include <functional>
#include <string>
#include <vector>

#include "../Widgets/Widgets.h"
#include "../Platform/Platform.h"
#include "../Core/Theme.h"
#include "TocHoverTip.h"
#include "TocModel.h"
#include "Draw.h"   // v7：过滤框的 1px 输入承接器（TextSink）/ 自绘光标（CaretBlink）

class TocListView : public widgets::Widget {
public:
    // 宿主注入的回调（节点下标即稳定 id；-1 表示无命中）。
    std::function<void(int)> OnActivate;                                   // 单击/回车导航
    std::function<void(int, const widgets::Point&)> OnContextMenu;                // 右键（屏幕坐标）
    std::function<void(const std::string&, const widgets::Point&)> OnHover;       // 悬停（标签, 屏幕坐标）
    std::function<void()> OnLeave;

    explicit TocListView(widgets::Widget* parent);

    // ---- v7：目录内过滤（面板顶部常驻过滤框）--------------------------------
    // 输入即时过滤（不区分大小写的子串）；Esc 只清过滤、不关面板；
    // 清空后行序与滚动位置回到过滤前（m_topBeforeFilter）。
    void SetFilter(const std::string& query);
    // 等价于在过滤框里输入（写入 1px 承接器 → on_change）：测试钩子走真实输入路径。
    void SetFilterText(const std::string& query);
    const std::string& GetFilter() const { return m_filter; }
    int FilterKept() const { return m_plan.kept; }       // 过滤后行数（0 = 未过滤）
    int FilterMatches() const { return m_plan.matches; }  // 标签命中条数
    int ScrollTop() const { return m_top; }             // 首行下标（钩子取证用）
    void FocusFilter();
    bool FilterFocused() const;

    void SetModel(toc_model::Model model);
    const toc_model::Model& GetModel() const { return m_model; }
    void Relayout();                       // 模型/展开态变更后重算可见行

    int SelectedNode() const { return m_sel; }
    void SetSelectedNode(int node, bool ensureVisible);
    void ClearSelection();
    void EnsureVisible(int node);          // 不可见时自动展开祖先链

    void ExpandAll();
    void CollapseAll();
    void ToggleNode(int node);

    // 悬浮全名：单行横向延伸的覆盖窗（栏内只盖本行，越栏后按正文行距网格加高）。
    bool SaveHoverProbe(const std::string& path, std::string* diag = nullptr);
    bool TipVisible() const;
    bool TipActive() const { return m_tip.Visible(); }   // Esc 分段：第一段只收浮层
    // 三态拆分（HostNav sync_nav）：写入计数，用来判「同值不重写」。
    int SelWriteCount() const { return m_selWrites; }
    // 取证：浮层屏幕矩形（与目录面板矩形同一坐标系：屏幕坐标）。
    widgets::Rect TipScreenRectForProbe() const;
    // 浮层改为**主窗内叠加**（与底部提示带同一套）：不建窗口，由画布 paint 末尾画，
    // 因为本构建的 wx 兼容层里独立顶层浮窗 IsShown() 恒为 false。
    bool TipOverlayActive() const { return m_tipOverlayActive; }
    widgets::Rect TipOverlayRect() const { return m_tipOverlayRect; }   // 控件内 DIP
    int TipPaintCount() const { return m_tipPaintCount; }         // 被画过几次
    void HideTipOverlay();
    void PaintTipOverlay(widgets::Canvas& dc, const widgets::Point& offset);
    // 取证：取第一行被截断的可见行号（-1 = 没有），供探针直接触发覆盖窗。
    int FirstTruncatedRow() const;
    // 当前可见区内被截断的行（上限 maxRows）：探针要同时覆盖「文字驱动」与「行宽驱动」两条分支。
    std::vector<int> TruncatedRows(int maxRows) const;
    void SelectRow(int row);
    // 正文行距（px）：band 越栏段的高度要对齐它；0 = 未知，退化为行高。
    void SetBodyLinePx(int px) { m_bodyLinePx = px; }
    int NodeAt(const widgets::Point& p) const;    // 命中测试（钩子/右键共用）
    // 取证：逐行中点/顶/底命中反查必须等于该行；collapseToVolume 时先折叠到卷并断言当前章仍可见。
    std::string VerifyRowHitTest(bool collapseToVolume);
    // 取证：右侧折叠列左边界 / 列宽 / 8x8 画盒宽（DIP）。
    int TriColLeftForProbe() const { return TriColLeft(); }
    int TriZoneWForProbe() const { return TriZoneW(); }
    int TriBoxWForProbe() const { return TriBoxW(); }
    int NodeAtRow(int row) const;          // 可见行号 → 节点（钩子取证/过滤断言）
    int RowCount() const { return static_cast<int>(m_rows.size()); }
    // 模型身份版本：换书/重建目录时自增。Ctrl+G 的章表缓存靠它判定失效
    //（展开/折叠不算换模型，章表不变）。
    int ModelVersion() const { return m_modelVersion; }
    int RowNode(int row) const {
        return row >= 0 && row < static_cast<int>(m_rows.size()) ? m_rows[static_cast<size_t>(row)].node : -1;
    }
    int RowDepth(int row) const {
        return row >= 0 && row < static_cast<int>(m_rows.size()) ? m_rows[static_cast<size_t>(row)].depth : -1;
    }
    // 最近一次换模型的耗时（可见行物化 + 高度表），钩子取证用。
    double LastSetModelMs() const { return m_lastSetModelMs; }
    // 钩子取证：滚到列表末尾，报告「首屏行数 / 累计行数（=全部可见行）/ 末尾行是否可见并命中」。
    std::string VerifyScrollToEnd();
    // 钩子取证：行顶（DIP）与行高（DIP）——「垂直节奏是不是 24」要看这两个数的差，
    // 不是靠肉眼比对截图。
    int RowTopForProbe(int row) const { return RowTopOf(row); }
    // 取证：paint 时**真实落笔**的标题起点（设备像素）。不是公式算的那个值——
    // 上一轮拿公式值当证据，导致「深层回弹」没被抓到。
    int RowPaintX(int row) const;
    int RowPaintDepth(int row) const;
    std::string RowPaintLabel(int row) const;
    int RowPaintCount() const { return static_cast<int>(m_paintX.size()); }
    int RowHeightForProbe(int row) const { return RowHeightAt(row); }
    // 取证（spec §12）：逐行栅格 —— depth / 字号 px / 字重 / 行高 / L1 前上距 / 标题列 x /
    // 编号列宽与右缘 / 编号实测宽。数字全部取自绘制同源的 RowFont()/RowHeightAt()，
    // 不是从公式另算一套。
    std::string ProbeRowGrid();
    int PinnedRowForProbe() const;   // 当前钉在顶部的 L1 行号；没钉住返回 -1
    void ScrollToForProbe(int top) { ScrollTo(top); }   // 吸顶取证：把列表滚到指定首行
    // 取证（判据）：在目录面板**实际宽度**下，全模型逐行算「标题测量宽 > 可用宽」的比例，
    // 分别按「无缩进（spec §12）」与「有缩进（旧口径 12 DIP/级，封顶 3 级）」两种栅格。
    // 用来回答「去缩进会不会让截断变多」——不是靠肉眼，是逐行测量。
    std::string ProbeTruncation();
    int TitleColXForProbe() const { return TitleColX(); }
    int RowTopGapForProbe(int row) const { return RowTopGapAt(row); }
    int CollapsibleRowsForProbe() const;   // 有子项的可见行数（折叠承载得住缩到 20–40 行）
    int CollapsedRowsForProbe() const;     // 当前处于折叠态的行数
    void ApplyTheme() { invalidate(); }
    // 取证用：把某一行置为 hover 态（mock 要拍 hover 态；桌面抓图不可用，无法真移鼠标）。
    void HoverRowForProbe(int row);

    // 悬停（决策表 toc_trunc / toc_popup_dwell_ms）：单行 + U+2026，装不下的靠浮层。
    int HoverRowForProbeRow() const { return m_hover; }
    // 浮层 dwell：同会话首次 400 ms，其后 0 ms；隐藏后 500 ms 内重入也算 0 ms。
    int TipDwellMs() const;
    static long long TipNowMs();
    // 当前行填充 90 ms 进 / 0 出（系统「减少动画」时归 0）。
    void StartSelAnim(int node);
    void OnAnimTimer();
    int RowOfNode(int node) const;
    int TipShowCount() const { return m_tipShows; }
    int TipHideCount() const { return m_tipHides; }
    std::string ProbeHoverLoop();    // 根因取证：覆盖窗与光标/离开事件的闭环
    std::string ProbeRowWidths();    // 几何取证：行可用宽 / 标题实测宽
    int RowRoomPx(widgets::Canvas& dc, int row) const;
    int TitlePx(widgets::Canvas& dc, int row) const;
    int ListBottom() const;

private:

    // 全书一条轴：编号右边缘对齐到 number_end，标题从 title_x 起排（与层级无关）。
    // 按完整模型（不只是可见行）预算，展开/折叠/滚动都不会让轴跳动。
    struct ColumnAxis {
        int column_width = 0;
        int number_end = 0;
        int title_x = 0;
    };

    template <typename C>
    static widgets::Color col(const C& c) { return widgets::rgb(c.r, c.g, c.b, c.a); }

    double DpiS() const { return 1.0; }
    // v8 分层行高：卷 34 / 篇 30 / 章 28 / 节 26（DIP × DPI）。分组行是「段落分隔」，
    // 行高按行类型取；行索引一律走累积高度前缀和 m_rowTop。
    enum class RowKind { Volume, Part, Chapter, Section };
    int RowHeight(RowKind kind) const;
    // spec §12 栅格（全部 DIP）：编号列 52 + 列后间距 10，四级同一列（C3：不缩进）。
    widgets::Font RowFont(int depth) const;      // 层级字号/字重阶梯
    int TitleColX() const;                // C19：标题起排 x = 左内边距（无编号列）
    int RowTopGapAt(int row) const;       // L1 前上距 12（第一行除外）
    RowKind RowKindOf(int row) const;
    int RowHeightAt(int row) const;
    int RowH() const { return RowHeight(RowKind::Chapter); }   // 兼容旧调用点（章行高）
    int Em() const;                                        // 正文字号（DIP）
    int TitleGap() const { return Em() / 2; }              // 编号列→标题 0.5em
    void RebuildAxis(widgets::Canvas& dc);
    ColumnAxis Axis() const { return m_axis; }
    // 行区从过滤框下方开始：VisRows/RowAt/绘制原点/滚动条全部换到同一个内缩值，
    // 否则过滤框会压住第一行、滚动条拇指也会错位。
    // 吸顶过滤框：32 DIP（Captain 2026-12-20 定稿），本面板内部预留这 32，
    // 外部（目录布局）不要再重复留白。
    // 表头（Q-37，spec §23；2026-12-23 封版）：上 12 + 行高 20 + 下 10 + 1 发丝线 + 到首行 11 = 54 DIP，
    // 细线 y = ListTop − 12 = 42。
    // 把「细线到首行 10」并进列表顶（而不是做成首行上距），这样行顶、命中、滚动、
    // 吸顶四处用的是同一个 ListTop()，不会出现绘制与命中的 10 DIP 错位。
    int FilterH() const { return std::max(28, static_cast<int>(54 * DpiS())); }
    // 面板宽：client_size() 在 realize 之前返回 -1/0，而行高（折行判定）要在那之前算出来。
    // 这时按 spec 的 220 DIP 兜底，否则 room 会算成 20/34 这种垃圾值（实测：913 次折行判定
    // 里 113 次因 room 过小而误判成两行）。
    int PanelW() const
    {
        const int w = client_size().x;
        return w > 0 ? w : static_cast<int>(std::lround(220 * DpiS()));
    }
    // 表头下间距 12（封版裁定；判据 ListTop − HeaderHairlineY == 12）。
    int HeaderHairlineY() const { return std::max(0, ListTop() - static_cast<int>(std::lround(12 * DpiS()))); }
    int ListTop() const { return FilterH(); }
    int FieldH() const { return std::max(20, static_cast<int>(24 * DpiS())); }
    widgets::Rect FilterRect() const;
    void DrawFilterBar(widgets::Canvas& dc);
    // 标题行（与过滤行同一行、同一行高）：默认只显示「目录 + 放大镜」，
    // 点放大镜才变成输入态；三态行高一致，列表首行位置不动。
    bool HeaderIdle() const { return !FilterFocused() && m_filter.empty(); }
    widgets::Rect MagnifierRect() const;      // 图标可见尺寸（12 DIP）
    widgets::Rect MagnifierHitRect() const;   // 命中热区（20 DIP，Fitts 下限；不改行高）
    void DrawHeaderIdle(widgets::Canvas& dc);
    void ApplyFilterRows();                                  // 按过滤态重算可见行
    void OnFilterChanged();                                  // 承接器文本变化 → 应用过滤
    bool OnFilterKey(const SDL_Event& e);                         // Esc/↑↓/Enter/组字
    void UpdateSinkCaret();                                  // 把 1px 承接器摆到光标处
    int CaretShift(widgets::Canvas& dc, const widgets::Rect& field) const;     // 长串向右滚，让插入点可见
    // 行高不等：视口末行由累积高度算出，不能再用 listH/RowH 估。
    int VisibleEnd() const;
    int VisRows() const { return std::max(1, VisibleEnd() - m_top); }
    int BarW() const { return std::max(4, static_cast<int>(6 * DpiS())); }
    bool BarShown() const { return static_cast<int>(m_rows.size()) > VisRows(); }
    int MaxTop() const;
    int RowTopOf(int row) const;    // 行顶的客户区 y（含 ListTop 内缩）


    // v9：层级颜色阶梯（一级主色 / 二级 70% / 三级 50% / 四级以下 40%，向底色混）。
    widgets::Color DepthInk(const theme::ThemeTokens& tk, int depth) const;
    // 当前行字色：在 DepthInk 之上做「对 bg_row_active ≥ 4.5」的守卫。
    widgets::Color RowInk(const theme::ThemeTokens& tk, int depth, bool selected) const;
    int LineHeightDip(int depth) const;                              // spec §23 文本行高
    int WrapLinesFor(const std::wstring& label, int room, int depth) const;   // 1 或 2 行
    std::string HeaderTitle() const;   // 表头文案：书名 → 文件名 → 本地化「目录」
    // v9：统一的左侧起点（含竖条槽位，>= 12 DIP）；所有层级都从它起算缩进。
    int TextOriginX() const;
    int TotalHeight() const { return m_totalH; }
    int ContentW() const;
    int RowAt(const widgets::Point& p) const;
    widgets::Rect BarRect() const;
    widgets::Rect BarHitRect() const;   // SIMP-97：≥24 DIP 透明热区（视觉条宽不变）
    widgets::Rect ThumbRect() const;
    // 右侧折叠列：20 DIP（比 8 DIP 图标宽，鼠标/手指都够得着）。
    // 标题截断、指示器绘制与点击判定共用它，所以三者不会错位。
    int TriZoneW() const { return std::max(16, static_cast<int>(20 * DpiS() + 0.5)); }
    int TriBoxW() const { return std::max(6, static_cast<int>(8 * DpiS() + 0.5)); }
    int TriColLeft() const { return std::max(0, client_size().x - RightPad() - TriZoneW()); }
    widgets::Rect TriSlot(int row) const;
    widgets::Color TriInk(const theme::ThemeTokens& tk) const;
    int PadX() const { return static_cast<int>(10 * DpiS()); }
    // 右内边距 12（spec §23：可用宽 196 = 220 − 左右各 12）。旧值 24 让标题可用宽
    // 只有 170–184，正是「196 vs 172」那笔差；细滚动条现在画在这 12 DIP 里。
    int RightPad() const { return static_cast<int>(12 * DpiS()); }

    // 被省略号截断的行在悬浮/键盘选中后于原位置展开全名（浮层覆盖邻行，不重排布局）。
    void OnHoverTimer();
    void SetExpandedRow(int row);
    void ShowHoverTip(int row);
    // 键盘聚焦行的全名揭示（被截断时才弹浮层）。
    void RevealFocusedTitle();
    std::vector<std::wstring> WrapLabel(widgets::Canvas& dc, const std::wstring& text, int maxW, int maxLines) const;

    void on_paint(widgets::Canvas& c) override;
    bool on_event(const SDL_Event& e) override;
    void OnDown(const widgets::Point& p);
    void OnUp(const widgets::Point& p);
    void OnDClick(const widgets::Point& p);
    void OnMotion(const widgets::Point& p);
    void OnLeaveWindow();
    void OnWheel(float dy);
    void OnKey(const SDL_Event& e);
    void OnContext(const widgets::Point& screenPt);
    void OnSize();
    void ScrollTo(int top);
    void MoveSelection(int delta, bool activate);

    toc_model::Model m_model;
    int m_modelVersion = 0;
    double m_lastSetModelMs = 0.0;
    std::vector<toc_model::Row> m_rows;
    std::vector<int> m_rowTop;   // 累积高度前缀和（长度 = 行数 + 1）
    int m_totalH = 0;
    void RebuildHeights();
    ColumnAxis m_axis;
    std::vector<int> m_numberForm;     // 下标 = 节点：该编号实际采用的段数形式
    bool m_axisStale = true;
    std::vector<bool> m_truncated;     // 下标 = 可见行号：标签是否被省略号截断
    bool m_headerTruncated = false;    // 表头书名是否被省略号截断（Q-37：仅在截断时弹浮层）
    int m_dbgRebuildW = 0;             // 上次 RebuildHeights 时的客户区宽度（SR_TOC_WRAPDBG 诊断用）
    widgets::Timer m_hoverTimer{nullptr, 0};   // 悬浮展开延迟
    int m_expandRow = -1;              // 当前展开全名的可见行号（-1 = 无）
    int m_sel = -1;
    int m_hover = -1;
    int m_top = 0;
    int m_lastGroupDepth = 0;
    int m_bodyLinePx = 0;
    TocHoverTip m_tip;   // 悬浮全名覆盖窗（单行、可伸出栏外；legacy 模式）
    // 叠加层状态（不建窗口）：画布 paint 末尾按这份数据画。
    bool m_tipOverlayActive = false;
    widgets::Rect m_tipOverlayRect;
    std::string m_tipOverlayText;
    std::vector<std::wstring> m_tipOverlayLines;   // 浮层多行文本（≤6 行，按词折行）
    int m_tipOverlayLineH = 0;
    int m_tipOverlayPad = 8;
    int m_tipOverlayTextDx = 0;      // 单行浮层：文字相对底色框左上角的精确偏移
    int m_tipOverlayTextDy = 0;
    widgets::Color m_tipOverlayBg;
    widgets::Font m_tipOverlayFont;
    widgets::Color m_tipOverlayInk;
    int m_tipPaintCount = 0;
    // 取证：上一帧逐行的真实标题起点 / 深度 / 标签。
    std::vector<int> m_paintX;
    std::vector<int> m_paintDepth;
    std::vector<std::string> m_paintLabel;
    // 浮层 dwell 状态（决策表 toc_popup_dwell_ms）。
    widgets::Timer m_animTimer{nullptr, 0};
    int m_animNode = -1;
    int m_selWrites = 0;   // SetSelectedNode 实际写入次数（判「同值不重写」）
    long long m_animStartMs = 0;
    // 行布局缓存（room）：键 = 面板宽 + 主题快照地址 + 行数。
    mutable std::vector<int> m_roomCache;
    mutable int m_roomCacheW = -1;
    mutable const void* m_roomCacheTheme = nullptr;
    mutable int m_roomCacheRows = -1;
    bool m_tipEverShown = false;
    long long m_tipHiddenAtMs = 0;
    int m_tipShows = 0;         // 覆盖窗显示/隐藏次数（闪烁 = 同一行反复 show/hide）
    int m_tipHides = 0;
    bool m_dragBar = false;
    int m_dragOffset = 0;

    // v7 过滤态：过滤串（UTF-8）+ 保留位图；m_topBeforeFilter 只在「过滤中」有效。
    std::string m_filter;
    toc_model::FilterPlan m_plan;
    int m_topBeforeFilter = -1;
    draw::TextSink m_sink;      // 1px 原生编辑承接器：IME/选区/剪贴板
    draw::CaretBlink m_caret;   // 自绘光标闪烁
    std::wstring m_caretKey;     // 光标位置签名（避免每帧重新摆承接器）
};
