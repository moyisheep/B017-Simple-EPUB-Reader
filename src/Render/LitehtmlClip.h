// LitehtmlClip.h —— 把 litehtml 的裁剪链（clipping*）应用到 render::RenderTarget 的
// 裁剪栈。新版 litehtml 删除了容器 set_clip/del_clip 回调，改为每次绘制传入一条
// 由内向外链接的区域链；本 RAII 在绘制调用期间临时压栈、结束后弹栈。
#pragma once

#include "RenderInterfaces.h"
#include "litehtml/clipping.h"

namespace render {

class ScopedClip
{
public:
    ScopedClip(IRenderTarget* rt, const litehtml::clipping* clip) : rt_(rt)
    {
        litehtml::clipping::apply(clip,
            [this](const litehtml::position& p, const litehtml::border_radiuses& r) {
                rt_->push_clip(p, r);
                ++depth_;
            });
    }
    ~ScopedClip()
    {
        while (depth_ > 0) { rt_->pop_clip(); --depth_; }
    }
    ScopedClip(const ScopedClip&) = delete;
    ScopedClip& operator=(const ScopedClip&) = delete;

private:
    IRenderTarget* rt_;
    int depth_ = 0;
};

} // namespace render
