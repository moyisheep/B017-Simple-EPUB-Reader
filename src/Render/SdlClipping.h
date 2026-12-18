#pragma once

#include "RenderInterfaces.h"
#include <litehtml.h>
#include <vector>

namespace render {

struct ClipEntry {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    float rtl = 0, rtr = 0, rbr = 0, rbl = 0;
    bool has_radius = false;
};

ClipEntry intersect_clip(const std::vector<ClipEntry>& clips);
bool is_empty_clip(const ClipEntry& clip, int width, int height);
void apply_clip_transform(ClipEntry& clip, float sx, float sy, float ox, float oy);
bool clips_have_radius(const std::vector<ClipEntry>& clips);
bool clip_pixel(const std::vector<ClipEntry>& clips, int x, int y);

} // namespace render