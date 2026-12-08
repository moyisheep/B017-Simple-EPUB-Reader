// LitehtmlContainerBase.h —— litehtml 容器公共基类（架构债「容器基类抽取」首块）。
//
// 目前承载原生内联 SVG 的三钩子（解析/尺寸/绘制 + 位图缓存），供阅读容器、
// HtmlPanel、Headless 共用，避免三处重复。后续字体/图片/裁剪等公共实现可继续上移。
#pragma once

#include "LitehtmlClip.h"
#include "RenderInterfaces.h"
#include "SvgCache.h"
#include "litehtml/document_container.h"

namespace render {

class LitehtmlContainerBase : public litehtml::document_container
{
public:
    litehtml::uint_ptr svg_load(const char* code) override
    {
        if (!code || !*code) return 0;
        return static_cast<litehtml::uint_ptr>(svg_cache_.load(code));
    }

    litehtml::size svg_size(litehtml::uint_ptr id) override
    {
        litehtml::size sz{0, 0};
        int w = 0, h = 0;
        if (svg_cache_.size(static_cast<std::uint64_t>(id), w, h)) {
            sz.width = static_cast<litehtml::pixel_t>(w);
            sz.height = static_cast<litehtml::pixel_t>(h);
        }
        return sz;
    }

    void svg_draw(litehtml::uint_ptr, litehtml::uint_ptr id, const litehtml::position& pos,
                  const litehtml::web_color& color, const litehtml::clipping* clip) override
    {
        IRenderTarget* rt = svg_target();
        if (!rt) return;
        ScopedClip clip_scope(rt, clip);
        const SvgCache::Raster* r = svg_cache_.render(
            static_cast<std::uint64_t>(id),
            static_cast<int>(pos.width), static_cast<int>(pos.height), color.to_string());
        if (!r) return;
        const float ox = static_cast<float>(pos.x) + (static_cast<float>(pos.width) - r->width) * 0.5f;
        const float oy = static_cast<float>(pos.y) + (static_cast<float>(pos.height) - r->height) * 0.5f;
        rt->draw_image_rgba(ox, oy, static_cast<float>(r->width), static_cast<float>(r->height),
                            r->rgba.data(), static_cast<std::size_t>(r->width) * 4u,
                            static_cast<int>(r->height));
    }

protected:
    virtual IRenderTarget* svg_target() = 0;

    SvgCache svg_cache_;
};

} // namespace render
