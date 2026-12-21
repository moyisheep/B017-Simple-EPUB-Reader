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
        // 上游 97a0c1ba 起回调收整条 clipping 节点（含 clips_x/clips_y 与变换深度），
        // 不再是 (position, border_radiuses) 两个参数。
        litehtml::clipping::apply(clip, [this](const litehtml::clipping& c) {
            rt_->push_clip(c.pos(), c.radius());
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
