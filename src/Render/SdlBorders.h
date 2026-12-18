#pragma once

#include "SdlUtils.h"
#include "RenderInterfaces.h"
#include <litehtml.h>

namespace render {

struct BorderSide {
    int width = 0;
    litehtml::web_color color;
    int style = 0; // 0=none, 1=solid, 2=dashed, 3=dotted
};

struct BorderEdges {
    BorderSide top, right, bottom, left;
};

BorderSide parse_border_side(const litehtml::border& side);
BorderEdges parse_borders(const litehtml::borders& bdrs);

void draw_border_rect(const std::vector<std::uint8_t>& buf, int width, int height,
                      int x0, int y0, int x1, int y1,
                      const BorderEdges& borders, const litehtml::border_radiuses& radius);

void draw_box_shadow(const std::vector<std::uint8_t>& buf, int width, int height,
                     const litehtml::position& box,
                     const litehtml::border_radiuses& radius,
                     const litehtml::shadow_paint& shadow);

} // namespace render