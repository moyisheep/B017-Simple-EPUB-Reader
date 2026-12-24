// TextInput.h —— SDL3 原生文本输入模型（编辑缓冲区 / 选区 / 组字 / 剪贴板）。
//
// 替代原 wxTextCtrl 承接器：显示仍由调用方自绘（on_paint），本控件只负责
// SDL_StartTextInput 唤起 IME、把 SDL_EVENT_TEXT_INPUT / SDL_EVENT_TEXT_EDITING
// 落进缓冲区，并把键盘编辑键（退格/方向/Home/End/Ctrl+A/C/V/X）译成编辑动作。
#pragma once

#include "Widgets.h"

#include <string>

namespace widgets {

class TextInput : public Widget {
public:
    TextInput(Widget* parent, Rect geom = {}, uint32_t flags = kNoFlags);
    ~TextInput() override = default;

    std::function<void()> on_change;                    // 文本或选区变化
    std::function<bool(const SDL_Event&)> on_key;       // 先于内置编辑键；返回 true 表示已消费
    std::function<void()> on_submit;                    // 回车（未被子类消费）

    // ---- 缓冲区 ----
    const std::wstring& value() const { return value_; }
    void set_value(const std::wstring& v);              // 不触发 on_change
    void insert_text(const std::wstring& s);            // 覆盖选区后插入

    // ---- 光标与选区 ----
    long caret() const { return caret_; }
    long anchor() const { return anchor_; }
    void set_insertion(long pos);
    void set_selection(long from, long to);
    void select_all();
    long sel_from() const { return anchor_ < caret_ ? anchor_ : caret_; }
    long sel_to() const { return anchor_ < caret_ ? caret_ : anchor_; }
    bool has_selection() const { return sel_from() != sel_to(); }
    void clear_selection() { anchor_ = caret_; }

    // ---- 输入法组字（尚未提交）----
    bool has_preedit() const { return !preedit_.empty(); }
    const std::wstring& preedit() const { return preedit_; }
    long preedit_caret() const { return preedit_caret_; }
    // 测试钩子：直接设定 IME 组字串与组字光标（不经过平台 IME 事件）。
    void set_preedit_for_test(const std::wstring& s, long caret)
    {
        preedit_ = s;
        preedit_caret_ = caret;
    }

    // ---- 控件事件 ----
    void on_focus(bool got) override;
    bool on_event(const SDL_Event& e) override;

private:
    void notify_change();
    void clamp_caret();
    void erase_selection();

    std::wstring value_;
    long caret_ = 0;
    long anchor_ = 0;
    std::wstring preedit_;
    long preedit_caret_ = 0;
    bool guard_ = false;
};

}  // namespace widgets
