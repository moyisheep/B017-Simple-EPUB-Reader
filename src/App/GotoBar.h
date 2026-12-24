// GotoBar.height —— Ctrl+G 快速跳转条：一行输入 + 候选行。
//
// 视觉跟目录 v8 同一套：**零 bold**、主行 15px 主色、次行 14px 次要灰度、
// 左边界恒定（所有行从同一个 x 起，不随行类型缩进）；底/边线取 find_popup_* token，
// 与查找/命令面板浮层同族。输入承接走 draw::TextSink（1px 原生编辑框接 IME，
// 显示由本面板自绘），与目录过滤框同一套做法。
#pragma once

#include "../Widgets/Widgets.h"

#include <functional>
#include <string>
#include <vector>

#include "Draw.h"

class GotoBar : public widgets::Widget {
public:
    // 一行候选：主文案 + 次要说明（如「第 12 章」+「共 543 章」）。
    struct Row {
        std::string label;
        std::string hint;
    };

    std::function<void()> OnSubmit;      // 回车：跳到当前选中候选
    std::function<void(int)> OnActivate; // 鼠标点选候选
    std::function<void()> OnCancel;      // Esc
    std::function<void()> OnChange;      // 输入变化（调用方据此重算候选）

    explicit GotoBar(widgets::Widget* parent);

    // rows 为空 + hint 非空 = 用一行灰字说明原因（越界/无法识别时不留白）。
    void SetRows(std::vector<Row> rows, const std::string& emptyHint);
    int RowCount() const { return static_cast<int>(m_rows.size()); }
    int Selected() const { return m_sel; }
    void MoveSelection(int delta);
    void SelectRow(int row);

    std::string Input() const;                 // UTF-8
    void SetInput(const std::string& utf8);    // 不触发 OnChange
    void FocusInput();
    void RelayoutPublic() { Relayout(); }   // 宿主在显示/尺寸变化后重摆
    bool InputFocused() const;
    int InputCaret() const { return m_caret; }

private:
    void Relayout();
    void on_paint(widgets::Canvas& c) override;
    bool on_event(const SDL_Event& e) override;
    void DrawInputRow(widgets::Canvas& c, const widgets::Rect& area);
    int InputH() const;
    int RowH() const;
    int PadX() const;
    int Em() const;
    int HitRow(const widgets::Point& p) const;

    draw::TextSink m_sink;
    draw::CaretBlink m_caretBlink;
    std::vector<Row> m_rows;
    std::string m_emptyHint;
    int m_sel = -1;
    int m_hover = -1;
    int m_caret = 0;
};
