#pragma once

#include "SdlUtils.h"
#include "SdlClipping.h"
#include "RenderInterfaces.h"
#include <litehtml.h>
#include <vector>

namespace render {

litehtml::web_color sample_gradient(const std::vector<litehtml::background_layer::color_point>& pts, float t);

void draw_linear_gradient(const litehtml::background_layer::linear_gradient& g,
                          const litehtml::background_layer& layer,
                          const std::vector<std::uint8_t>& buf,
                          int width, int height, float sx, float sy, float ox, float oy,
                          const std::vector<ClipEntry>& clips);

void draw_radial_gradient(const litehtml::background_layer::radial_gradient& g,
                          const litehtml::background_layer& layer,
                          const std::vector<std::uint8_t>& buf,
                          int width, int height, float sx, float sy, float ox, float oy,
                          const std::vector<ClipEntry>& clips);

void draw_conic_gradient(const litehtml::background_layer::conic_gradient& g,
                         const litehtml::background_layer& layer,
                         const std::vector<std::uint8_t>& buf,
                         int width, int height, float sx, float sy, float ox, float oy,
                         const std::vector<ClipEntry>& clips);

} // namespace render