#ifndef LITEHTML_FONT_DESCRIPTION_H
#define LITEHTML_FONT_DESCRIPTION_H

#include "css_length.h"
#include "web_color.h"
#include <string>

namespace litehtml
{
    struct font_description
    {
        std::string family;                    // Font Family
        pixel_t     size;                      // Font size in pixels, not rounded (14pt is 18.67px)
        font_style  style = font_style_normal; // Font stype, see the enum font_style
        int         weight;                    // Font weight.
        // 字距（CSS px，已按字号解析好的绝对值；0 = normal）。绘制与测量都必须带上它：
        // 同一字号的字体记录若字距不同就是两条不同的记录，否则版式与字形会按字距漂移。
        float       letter_spacing = 0.0f;
        int         decoration_line =
            text_decoration_line_none; // Decoration line. A bitset of flags of the enum text_decoration_line
        css_length            decoration_thickness; // Decoration line thickness in pixels. See predefined values in
                                                    // enumtext_decoration_thickness
        text_decoration_style decoration_style =
            text_decoration_style_solid; // Decoration line style. See enum text_decoration_style
        web_color   decoration_color = web_color::current_color;     // Decoration line color
        std::string emphasis_style;                                  // Text emphasis style
        web_color   emphasis_color    = web_color::current_color;    // Text emphasis color
        int         emphasis_position = text_emphasis_position_over; // Text emphasis position

        std::string hash() const
        {
            std::string out;
            out += family;
            out += ":sz=" + std::to_string(size.value());
            out += ":st=" + std::to_string(static_cast<int>(style));
            out += ":w=" + std::to_string(weight);
            out += ":ls=" + std::to_string(static_cast<int>(letter_spacing * 64.0f + 0.5f));
            out += ":dl=" + std::to_string(decoration_line);
            out += ":dt=" + decoration_thickness.to_string();
            out += ":ds=" + std::to_string(static_cast<int>(decoration_style));
            out += ":dc=" + decoration_color.to_string();
            out += ":ephs=" + emphasis_style;
            out += ":ephc=" + emphasis_color.to_string();
            out += ":ephp=" + std::to_string(emphasis_position);

            return out;
        }
    };
} // namespace litehtml

#endif // LITEHTML_FONT_DESCRIPTION_H
