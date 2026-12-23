#pragma once

// ============================================================
// UiScrollBar.h —— 自绘竖直滚动条（替代原生 wxScrollBar / NoFocusScrollBar）
//
// 对外行为面与 wxScrollBar 兼容：SetScrollbar / SetThumbPosition /
// GetThumbPosition / GetRange / GetPageSize，并发出 wxEVT_SCROLL_* 命令事件
//（THUMBTRACK / THUMBRELEASE / PAGEUP / PAGEDOWN / LINEUP / LINEDOWN / CHANGED），
// 既有 Bind 无需改动。差异只在绘制：细轨 + 圆角滑块，颜色取当前主题 token；
// 不参与键盘焦点（点击滚动条不抢宿主焦点，沿用 NoFocusScrollBar 的教训）。
// ============================================================
#include <wx/event.h>
#include <wx/window.h>

#include "ScrollBarPaint.h"   // scrollbar::Rect 等共用几何
#include "ScrollMarks.h"

#include <functional>
#include <string>
#include <vector>

class wxDC;
class wxPaintEvent;
class wxMouseEvent;

namespace scrollbar {
struct Geometry;
struct Metrics;
struct Range;
} // namespace scrollbar

class UiScrollBar : public wxWindow
{
public:
    UiScrollBar(wxWindow* parent, wxWindowID id, const wxPoint& pos,
                const wxSize& size, long style = wxSB_VERTICAL);

    bool AcceptsFocus() const override { return false; }
    bool AcceptsFocusFromKeyboard() const override { return false; }

    // 语义同 wxScrollBar::SetScrollbar：position 为滑块位置，thumbSize 为
    // 可视区（页）大小，range 为内容总长，pageSize 为翻页步长。
    void SetScrollbar(int position, int thumbSize, int range, int pageSize,
                      bool refresh = true);
    void SetThumbPosition(int viewStart);
    int  GetThumbPosition() const { return m_pos; }
    int  GetRange() const { return m_range; }
    int  GetPageSize() const { return m_page; }
    void SetLineSize(int px) { m_line = px; }
    // 拖动中：chrome 淡出必须让路（拖拽时看不见滑块等于失去反馈）。
    bool IsDragging() const { return m_dragging; }
    // 轨道像素长（已扣上下内缩；不可滚动时为 0）。章节刻度的密度与下标换算必须按它
    // 生成，否则刻度用「窗口高」而绘制用「轨道高」，底部一章会整体错位。
    int TrackSpan() const { return track_height(); }

    // 章节分隔：轨道上画 1px 细刻度（位置 = norm × 轨道高，密度由
    // scrollmarks::chapter_marks 自适应合并）。空表 = 不画。
    void SetChapterMarks(std::vector<scrollmarks::Mark> marks);
    // hover 提示的章名来源（spine → 标题）；未设置时只显示「第 N 章 · x%」。
    void SetChapterNameSource(std::function<std::string(int)> fn);
    // 悬停带可用的最大宽度（DIP）：host 侧取「正文列右缘之外的净空」与「画布宽 − 32」的
    // 较小者。带子只许用这块宽度——判据是「与正文墨迹相交面积为 0」，宁可折行也不压正文。
    // 返回 <=0 表示不限制。
    void SetHintMaxWidth(std::function<int()> fn);
    // 正文墨迹右缘 → 轨道左缘的净空（DIP）。低于 16 时按 spec §16 降级
    // （右缩 2 / 轨宽 3 / 保护带 4）；未设置按 24 处理（本窗是正文右侧的独立窄列）。
    void SetGutterRight(std::function<int()> fn);

#ifdef SR_ENABLE_TEST_HOOKS
    // 几何快照（一行）：轨道/滑块/热区矩形 + 逐点命中的结果（点按本窗客户坐标 DIP），
    // 供探针与判据使用；布尔逐点列出，便于「行尾最后一字」这类边界取证。
    std::string geometry_line(const std::vector<wxPoint>& clientPoints) const;
    // 探针：强制 hover / 拖动档（只改绘制状态，不动滚动值），用于 hover / 拖动取色。
    void probe_set_state(bool hover, bool drag);
    // 探针：按客户端 y 合成一次 hover（含浮层），返回浮层文本；pngPath 非空时另存一张
    // 浮层自身的 PNG——浮层是独立 popup 窗口，整窗截图抓不到它。
    std::string probe_hover(int y, const std::string& pngPath);
    // 探针：浮层现场诊断一行（live/shown/空文本数/各浮层矩形/刻度对齐）。
    // 判据口径：live>1 即「多实例同时在世」，shown>1 即「多层同时在场」，
    // empty>0 即「空文本浮层被显示」，|hc-tick|>8 即刻度对不齐。
    std::string probe_hint_diag(int y) const;
#endif

protected:
    wxSize DoGetBestSize() const override;

private:
    // 几何全部来自 ScrollBarPaint 的共用实现（轨/滑块/热区与统计页同源同值）。
    scrollbar::Range range() const;
    scrollbar::Metrics metrics() const;
    scrollbar::Geometry geometry() const;
    scrollbar::Rect area() const;

    int  max_pos() const;
    int  gutter_right() const;
    // 正文墨迹右缘（本窗客户坐标，可小于 0）；热区左扩由它与净空共同决定。
    int  text_right() const;
    int  track_height() const;
    int  thumb_height() const;
    int  thumb_top() const;
    bool thumb_hit(int y) const;
    bool hot_zone_hit(int x, int y) const;

    void send_event(const wxEventType& type, int position);
    void paint(wxDC& dc);
    void on_paint(wxPaintEvent& event);
    void on_left_down(wxMouseEvent& event);
    void on_motion(wxMouseEvent& event);
    void on_left_up(wxMouseEvent& event);
    void on_leave(wxMouseEvent& event);
    void on_mouse_wheel(wxMouseEvent& event);

    int  m_pos = 0;
    int  m_thumb = 1;
    int  m_range = 0;
    int  m_page = 1;
    int  m_line = 40;
    bool m_dragging = false;
    bool m_hot = false;
    int  m_drag_grab = 0;   // 按下点相对滑块顶部的偏移

    void update_hint(int y);
    void hide_hint();
    // 浮层文本的唯一来源：update_hint 与探针共用，避免两处各算一遍走偏。
    std::string hint_text_at(int y) const;
    // y 处对应的刻线下标（-1 = 无）；hint_text_at 与探针/对齐判断共用同一处取法。
    int  hint_mark_index(int y) const;
    // 该刻线在滚动条客户区里的 y（-1 = 无刻度）；刻度绘制与浮层对齐共用同一公式。
    int  hint_tick_y(int y) const;

    std::vector<scrollmarks::Mark> m_marks;
    std::function<std::string(int)> m_chapterName;
    std::function<int()> m_hintMaxW;
    std::function<int()> m_gutterRight;
    wxWindow* m_hint = nullptr;   // 惰性创建的浮动提示（ScrollBarHint）
};
