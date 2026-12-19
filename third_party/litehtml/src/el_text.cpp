#include "html.h"
#include "el_text.h"
#include "render_item.h"
#include "document_container.h"
#include "utf8_strings.h"

namespace
{
    // 溢出裁切的省略号收尾：文本真的被容器裁掉时（nowrap + overflow 裁切），
    // 用二分法找出「加省略号后仍放得下」的最长前缀。这里不引入新的 CSS 属性——
    // 判定只看已解析的 white-space 与实际产生的裁切矩形，作者写 nowrap + overflow
    // 就是在声明「这一行放不下要收尾」，语义等价于 text-overflow: ellipsis。
    std::string fit_with_ellipsis(const std::string& text, litehtml::document_container* container,
                                  litehtml::uint_ptr font, litehtml::pixel_t max_width)
    {
        const std::u32string ellipsis = U"\u2026";
        const std::string ellipsis_utf8 = litehtml::utf32_to_utf8(ellipsis).c_str();
        const auto ellipsis_width = container->text_width(ellipsis_utf8.c_str(), font);
        if(max_width <= ellipsis_width)
        {
            return ellipsis_utf8;
        }
        const auto limit = max_width - ellipsis_width;
        const std::u32string wide = static_cast<const char32_t*>(litehtml::utf8_to_utf32(text));
        std::size_t lo = 0;
        std::size_t hi = wide.size();
        while(lo < hi)
        {
            const std::size_t mid = (lo + hi + 1) / 2;
            const std::string prefix = litehtml::utf32_to_utf8(wide.substr(0, mid)).c_str();
            if(container->text_width(prefix.c_str(), font) <= limit)
            {
                lo = mid;
            }
            else
            {
                hi = mid - 1;
            }
        }
        return litehtml::utf32_to_utf8(wide.substr(0, lo)).c_str() + ellipsis_utf8;
    }

    // Styles of a text node that has not been styled yet. Shared and never modified: compute_styles() switches the
    // node to its parent's shared text styles (or a private copy) before writing anything.
    const std::shared_ptr<litehtml::css_properties>& unstyled_text_css()
    {
        static const std::shared_ptr<litehtml::css_properties> css = [] {
            auto ret = std::make_shared<litehtml::css_properties>();
            ret->set_display(litehtml::display_inline_text);
            return ret;
        }();
        return css;
    }
} // namespace

litehtml::el_text::el_text(const char* text, const document::ptr& doc) :
    element(doc, unstyled_text_css())
{
    if(text)
    {
        m_text = text;
    }
    m_use_transformed = false;
    m_draw_spaces     = true;
}

void litehtml::el_text::get_content_size(size& sz, pixel_t /*max_width*/)
{
    sz = m_size;
}

void litehtml::el_text::get_text(std::string& text) const
{
    text += m_text;
}

void litehtml::el_text::compute_styles(bool /*recursive*/)
{
    element::ptr el_parent = parent();
    // All text children of one parent get identical styles (everything below depends only on the parent chain), so
    // they share one css_properties owned by the parent instead of each holding a copy.
    if(el_parent)
    {
        if(!el_parent->m_text_css)
        {
            el_parent->m_text_css = std::make_shared<css_properties>();
        }
        m_css = el_parent->m_text_css;
    } else if(m_css == unstyled_text_css())
    {
        m_css = std::make_shared<css_properties>(*m_css);
    }

    if(el_parent)
    {
        css().line_height() = el_parent->css().line_height();
        css().set_font(el_parent->css().get_font());
        css().set_font_metrics(el_parent->css().get_font_metrics());
        css().set_white_space(el_parent->css().get_white_space());
        css().set_text_transform(el_parent->css().get_text_transform());
        css().set_visibility(el_parent->css().get_visibility());
    }
    css().set_display(display_inline_text);
    css().set_float(float_none);

    if(m_css->get_text_transform() != text_transform_none)
    {
        m_transformed_text = m_text;
        m_use_transformed  = true;
        get_document()->container()->transform_text(m_transformed_text, m_css->get_text_transform());
    } else
    {
        m_use_transformed = false;
    }

    element::ptr p = parent();
    while(p && p->css().get_display() == display_inline)
    {
        if(p->css().get_position() == element_position_relative)
        {
            css().set_offsets(p->css().get_offsets());
            css().set_position(element_position_relative);
            break;
        }
        p = p->parent();
    }
    if(p)
    {
        css().set_position(element_position_static);
    }

    if(is_white_space())
    {
        m_transformed_text = " ";
        m_use_transformed  = true;
    } else
    {
        if(m_text == "\t")
        {
            m_transformed_text = "    ";
            m_use_transformed  = true;
        }
        if(m_text == "\n" || m_text == "\r")
        {
            m_transformed_text = "";
            m_use_transformed  = true;
        }
    }

    font_metrics fm;
    uint_ptr     font = 0;
    if(el_parent)
    {
        font = el_parent->css().get_font();
        fm   = el_parent->css().get_font_metrics();
    }
    if(is_break() || !font)
    {
        m_size.height = 0;
        m_size.width  = 0;
    } else
    {
        m_size.height = fm.height;
        m_size.width  = get_document()->container()->text_width(
            m_use_transformed ? m_transformed_text.c_str() : m_text.c_str(), font);
    }
    m_draw_spaces = fm.draw_spaces;
}

void litehtml::el_text::draw(uint_ptr hdc, pixel_t x, pixel_t y, const position* clip, const clipping* clip_chain,
                             const std::shared_ptr<render_item>& ri)
{
    if(is_white_space() && !m_draw_spaces)
    {
        return;
    }

    position pos  = ri->pos();
    pos.x        += x;
    pos.y        += y;
    pos.round();

    if(pos.does_intersect(clip))
    {
        element::ptr el_parent = parent();
        if(el_parent)
        {
            document::ptr doc = get_document();

            uint_ptr font = el_parent->css().get_font();
            if(font)
            {
                web_color color = el_parent->css().get_color();
                std::string text  = m_use_transformed ? m_transformed_text : m_text;
                // 不换行的行被容器裁掉时以省略号收尾（等价 text-overflow: ellipsis）。
                if(clip_chain && el_parent->css().get_white_space() == white_space_nowrap)
                {
                    const pixel_t avail = clip_chain->pos().right() - pos.x;
                    if(avail.value() > 0 && pos.width.value() > avail.value())
                    {
                        text      = fit_with_ellipsis(text, doc->container(), font, avail);
                        pos.width = doc->container()->text_width(text.c_str(), font);
                    }
                }
                doc->container()->draw_text(hdc, text.c_str(), font, color, pos, clip_chain);

                // text-emphasis：只有「点」这一形态有绘制路径。其它形态（circle / double-circle /
                // triangle / sesame / 各种字符串）显式降级为不画，并打一次性日志——不能静默，
                // 否则以后会有人以为已经支持了。
                const std::string& emph_style = el_parent->css().get_text_emphasis_style();
                if(!emph_style.empty() && emph_style != "none")
                {
                    const int emph_pos = el_parent->css().get_text_emphasis_position();
                    const bool dot_style = emph_style == "dot" || emph_style == "filled dot" ||
                                           emph_style == "filled";
                    const bool horizontal_pos = (emph_pos & (text_emphasis_position_under |
                                                              text_emphasis_position_over)) != 0;
                    if(dot_style && horizontal_pos)
                    {
                        doc->container()->draw_text_emphasis(
                            hdc, text.c_str(), font, el_parent->css().get_text_emphasis_color(), pos,
                            el_parent->css().get_font_size(), emph_pos, clip_chain);
                    }
                    else
                    {
                        static bool logged = false;
                        if(!logged)
                        {
                            logged = true;
                            fprintf(stderr,
                                    "[litehtml] text-emphasis: 只实现 dot + under/over，"
                                    "当前 style=\"%s\" position=%d 降级为不绘制\n",
                                    emph_style.c_str(), emph_pos);
                        }
                    }
                }
            }
        }
    }
}

std::string litehtml::el_text::dump_get_name()
{
    return "text: \"" + get_escaped_string(m_text) + "\"";
}

std::vector<std::tuple<std::string, std::string>> litehtml::el_text::dump_get_attrs()
{
    return {};
}
