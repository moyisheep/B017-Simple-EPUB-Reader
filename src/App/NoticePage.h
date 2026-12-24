// NoticePage.height —— 错误页 / 空章页自绘面板（零 HTML/零 litehtml）。
//
// 数值唯一来源：docs/design-spec-v1.md §8 / §21 与 ui-consistency-plan：
//   错误圆环 40（描边 1.5）、标题 20 SemiBold、正文 13/20、文件 12/18、
//   主按钮高 36（水平内边距 20、圆角 h÷2）、栏宽 420、字号 ⊆ 8 档、
//   焦点环 focus_ring 2 DIP（inset 1，同 StatsWindow 口径）。
// 两句色：页面底 content_bg；ink1/2/3 取 text_primary / text_secondary / text_muted。
#pragma once

#include "../Widgets/Widgets.h"

#include <string>
#include <vector>

#include "Draw.h"
#include "NotifyPayload.h"

namespace notice {

enum PageKind : int {
    kPageNone = 0,
    kPageError = 1,
    kPageEmptyChapter = 2,
};

struct Action {
    std::string label;
    std::string href;      // sr:// 命令面（navigate_link）
    bool primary = false;
};

struct Data {
    int kind = kPageNone;
    std::string eyebrow;   // 状态标签 / 眉题
    std::string title;     // 20 SemiBold
    std::string body;      // 13/20
    std::string cause;     // 13/20（空则不画）
    std::string fileLabel; // 「涉及文件」
    std::string filePath;  // 收敛后的显示路径
    std::vector<Action> actions;
    std::string hint;      // 底部提示（Esc 返回主页）
};

class Panel {
public:
    void SetData(Data data);
    const Data& data() const { return m_data; }

    // 量版式并返回内容总高（设计 DIP）；尺寸/缩放不变时复用上次结果。
    int Measure(int width, int height, double scale);
    // area 口径与 HomePanel::Paint 一致：窗口 DC 是设计 DIP、离屏物理位图按 scale 折算。
    void Paint(widgets::Canvas& c, const widgets::Rect& area, float scroll, double scale);
    int ContentHeight() const { return m_contentH; }

    // 命中/焦点返回 actions 下标；-1 = 无。
    int Hit(int x, int y) const;
    void SetHover(int idx);
    int Hover() const { return m_hover; }
    void SetFocus(int idx);
    int Focus() const { return m_focus; }
    int StepFocus(int step);

    // 版式盒（设计 DIP，未含滚动）——取证钩子直接读。
    const widgets::Rect& geom_ring() const { return m_ring; }
    const widgets::Rect& geom_title() const { return m_title; }
    const widgets::Rect& geom_body() const { return m_body; }
    const widgets::Rect& geom_cause() const { return m_cause; }
    const widgets::Rect& geom_path() const { return m_path; }
    widgets::Rect geom_action(int i) const {
        return (i >= 0 && i < static_cast<int>(m_actions.size())) ? m_actions[static_cast<size_t>(i)]
                                                                  : widgets::Rect();
    }
    int action_count() const { return static_cast<int>(m_data.actions.size()); }
    int col_width() const { return m_colW; }
    int body_lines() const { return m_bodyLines; }
    int path_lines() const { return m_pathLines; }
    int title_design_px() const { return 20; }
    int ring_design_px() const { return 40; }
    int button_design_h() const { return 36; }

private:
    void Layout(draw::Canvas& cv, int width, int height, double draw_scale,
                double metrics_scale);
    void Draw(draw::Canvas& cv, int dx, int dy) const;

    Data m_data;
    bool m_built = false;
    int m_viewW = 0;
    int m_viewH = 0;
    double m_scale = 1.0;
    int m_contentH = 0;
    int m_colW = 0;
    int m_x0 = 0;
    int m_hover = -1;
    int m_focus = -1;
    int m_bodyLines = 0;
    int m_causeLines = 0;
    int m_pathLines = 0;
    // 文字行（Layout 折行结果，Draw 只按矩形画）。
    std::vector<std::string> m_bodyWrapped;
    std::vector<std::string> m_causeWrapped;
    std::vector<std::string> m_pathWrapped;

    widgets::Rect m_ring;
    widgets::Rect m_eyebrow;
    widgets::Rect m_title;
    widgets::Rect m_body;
    widgets::Rect m_cause;
    widgets::Rect m_path;
    std::vector<widgets::Rect> m_actions;
    widgets::Rect m_hint;
};

Panel& panel();

// 文案构造（走 lang；Panels.cpp 实现，与旧 HTML 页同源）。
Data build_error_data(const notify::LoadFailureInfo& failure);
Data build_empty_chapter_data();

// 执行动作（navigate_link）。
void activate(int action_index);

} // namespace notice
