#include "el_svg.h"
#include <cstring>
#include "render_image.h"
#include "document_container.h"

litehtml::el_svg::el_svg(const document::ptr& doc) :
    html_tag(doc)
{
    m_css->set_display(display_inline_block);
}

void litehtml::el_svg::ensure_loaded()
{
    if(m_svg_id == 0 && !m_source.empty())
    {
        m_svg_id = get_document()->container()->svg_load(m_source.c_str());
    }
}

void litehtml::el_svg::set_svg_source(std::string source)
{
    m_source = std::move(source);
}

void litehtml::el_svg::get_content_size(size& sz, pixel_t /*max_width*/)
{
    ensure_loaded();
    sz = {};
    if(m_svg_id)
    {
        sz = get_document()->container()->svg_size(m_svg_id);
    }
}

bool litehtml::el_svg::is_replaced() const
{
    return true;
}

void litehtml::el_svg::parse_attributes()
{
    // https://www.w3.org/TR/SVG2/struct.html#SVGElementWidthAttribute
    // width/height 写成百分比时（EPUB2 封面常见 <svg width="100%" height="100%">），
    // 父块高度是 auto，百分比没有可解析的参照 → 解析成 0，替换元素盒高塌成 0，
    // 首屏整幅纯白。百分比在本层拿不到可靠参照，直接不采纳，退回 container 的
    // svg_size() 固有尺寸（viewBox 宽高，或 SvgCache 的 300x150 兜底）。
    auto px_or_absolute = [](const char* value) {
        return value && value[0] != '\0' && std::strchr(value, '%') == nullptr;
    };

    const char* str = get_attr("width");
    if(px_or_absolute(str))
    {
        map_to_dimension_property(_width_, str);
    }

    str = get_attr("height");
    if(px_or_absolute(str))
    {
        map_to_dimension_property(_height_, str);
    }
}

void litehtml::el_svg::draw(uint_ptr hdc, pixel_t x, pixel_t y, const position* clip, const clipping* clip_chain,
                            const std::shared_ptr<render_item>& ri)
{
    html_tag::draw(hdc, x, y, clip, clip_chain, ri);
    position pos  = ri->pos();
    pos.x        += x;
    pos.y        += y;
    pos.round();

    if(pos.does_intersect(clip) && pos.width > 0_px && pos.height > 0_px)
    {
        ensure_loaded();
        if(m_svg_id)
        {
            get_document()->container()->svg_draw(hdc, m_svg_id, pos, css().get_color(), clip_chain);
        }
    }
}

void litehtml::el_svg::compute_styles(bool recursive)
{
    html_tag::compute_styles(recursive);
    ensure_loaded();
}

std::string litehtml::el_svg::dump_get_name()
{
    return "svg";
}

std::shared_ptr<litehtml::render_item> litehtml::el_svg::create_render_item(
    const std::shared_ptr<render_item>& parent_ri)
{
    if(css().get_display() == display_none)
    {
        return nullptr;
    }
    auto ret = std::make_shared<render_item_image>(shared_from_this());
    ret->parent(parent_ri);
    return ret;
}
