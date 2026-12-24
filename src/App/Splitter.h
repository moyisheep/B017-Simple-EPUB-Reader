// Splitter.h —— 可拖分栏容器（替代 wxSplitterWindow）：并排两窗 + 中间一条可拖动 sash。
#pragma once

#include "../Widgets/Widgets.h"

namespace ui_portable {

class Splitter : public widgets::Widget {
public:
    explicit Splitter(widgets::Widget* parent, widgets::Rect geom = {});

    // 单窗：win1 独占整幅（另一窗摘掉）。
    void Initialize(widgets::Widget* win1);
    bool IsSplit() const { return win1_ && win2_; }
    // 竖向分栏：win1 在左（宽 sash），win2 占其余。
    void SplitVertically(widgets::Widget* win1, widgets::Widget* win2, int sash);
    // 摘掉某一窗（连带隐藏），另一窗独占整幅。
    void Unsplit(widgets::Widget* win);

    void Layout();                        // 按当前 rect 与 sash 摆放两窗
    void on_paint(widgets::Canvas& c) override;
    bool on_event(const SDL_Event& e) override;

private:
    widgets::Rect SashRect() const;

    widgets::Widget* win1_ = nullptr;
    widgets::Widget* win2_ = nullptr;
    int sash_ = 220;
    bool dragging_ = false;
};

}  // namespace ui_portable
