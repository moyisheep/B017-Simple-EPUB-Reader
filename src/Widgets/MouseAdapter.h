#pragma once
// MouseAdapter.h —— 鼠标事件适配器：子类覆写需要的虚方法，替代完整 switch。
//
// 重复模式（改前）：FindBar、GotoBar、FontPicker、SettingsWindow、StatsPanel、
// Splitter、ScrollBar、ImageViewer 等 8+ 个文件各自写一遍完整的
// SDL_EVENT_MOUSE_* switch + button 判断 + 类型转换。
// 用法：
//   class MyPanel : public widgets::MouseAdapter {
//   public:
//       using MouseAdapter::MouseAdapter;
//   private:
//       void on_left_down(int x, int y) override { ... }
//       void on_wheel(float dx, float dy) override { ... }
//   };
#include "Widgets.h"

namespace widgets {

class MouseAdapter : public Widget {
public:
    using Widget::Widget;

    bool on_event(const SDL_Event& e) override {
        switch (e.type) {
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (e.button.button == SDL_BUTTON_LEFT)   { on_left_down(e.button.x, e.button.y); return true; }
            if (e.button.button == SDL_BUTTON_RIGHT)  { on_right_down(e.button.x, e.button.y); return true; }
            if (e.button.button == SDL_BUTTON_MIDDLE) { on_middle_down(e.button.x, e.button.y); return true; }
            return false;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button == SDL_BUTTON_LEFT)   { on_left_up(e.button.x, e.button.y); return true; }
            if (e.button.button == SDL_BUTTON_RIGHT)  { on_right_up(e.button.x, e.button.y); return true; }
            if (e.button.button == SDL_BUTTON_MIDDLE) { on_middle_up(e.button.x, e.button.y); return true; }
            return false;
        case SDL_EVENT_MOUSE_MOTION:
            on_motion(e.motion.x, e.motion.y, e.motion.state);
            return false;   // motion 不消费——父控件也要看 hover
        case SDL_EVENT_MOUSE_WHEEL:
            on_wheel(e.wheel.x, e.wheel.y);
            return true;
        case SDL_EVENT_WINDOW_MOUSE_LEAVE:
            on_leave();
            return false;
        default:
            return false;
        }
    }

protected:
    // 覆写需要的——不需要的不用写（坐标是控件客户区局部坐标）
    virtual void on_left_down(int x, int y) {}
    virtual void on_right_down(int x, int y) {}
    virtual void on_middle_down(int x, int y) {}
    virtual void on_left_up(int x, int y) {}
    virtual void on_right_up(int x, int y) {}
    virtual void on_middle_up(int x, int y) {}
    virtual void on_motion(int x, int y, Uint32 state) {}
    virtual void on_wheel(float dx, float dy) {}
    virtual void on_leave() {}
};

} // namespace widgets
