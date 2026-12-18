#include "SdlClipping.h"
#include "SdlUtils.h"
#include <algorithm>

namespace render {

bool is_empty_clip(const ClipEntry& clip, int width, int height) {
    return clip.x0 >= clip.x1 || clip.y0 >= clip.y1 ||
           clip.x0 >= width || clip.y0 >= height ||
           clip.x1 <= 0 || clip.y1 <= 0;
}

void apply_clip_transform(ClipEntry& clip, float sx, float sy, float ox, float oy) {
    if (sx == 1.0f && sy == 1.0f && ox == 0.0f && oy == 0.0f) return;
    clip.x0 = static_cast<int>(clip.x0 * sx + ox);
    clip.y0 = static_cast<int>(clip.y0 * sy + oy);
    clip.x1 = static_cast<int>(clip.x1 * sx + ox);
    clip.y1 = static_cast<int>(clip.y1 * sy + oy);
    clip.rtl *= sx;
    clip.rtr *= sx;
    clip.rbr *= sx;
    clip.rbl *= sx;
}

ClipEntry intersect_clip(const std::vector<ClipEntry>& clips) {
    if (clips.empty()) return ClipEntry{0, 0, 0, 0, 0, 0, 0, 0, false};
    ClipEntry c = clips.back();
    for (const auto& e : clips) {
        c.x0 = std::max(c.x0, e.x0); c.y0 = std::max(c.y0, e.y0);
        c.x1 = std::min(c.x1, e.x1); c.y1 = std::min(c.y1, e.y1);
        c.rtl = std::min(c.rtl, e.rtl);
        c.rtr = std::min(c.rtr, e.rtr);
        c.rbr = std::min(c.rbr, e.rbr);
        c.rbl = std::min(c.rbl, e.rbl);
        c.has_radius = c.has_radius || e.has_radius;
    }
    return c;
}

bool clips_have_radius(const std::vector<ClipEntry>& clips) {
    for (const auto& c : clips) if (c.has_radius) return true;
    return false;
}

bool clip_pixel(const std::vector<ClipEntry>& clips, int x, int y) {
    for (const auto& c : clips) {
        if (x < c.x0 || x >= c.x1 || y < c.y0 || y >= c.y1) return false;
        if (!c.has_radius) continue;
        float r = 0.0f;
        if (x < c.x0 + c.rtl && y < c.y0 + c.rtl) r = c.rtl;
        else if (x >= c.x1 - c.rtr && y < c.y0 + c.rtr) r = c.rtr;
        else if (x >= c.x1 - c.rbr && y >= c.y1 - c.rbr) r = c.rbr;
        else if (x < c.x0 + c.rbl && y >= c.y1 - c.rbl) r = c.rbl;
        if (r > 0.0f) {
            const float cx = (x < c.x0 + r) ? c.x0 + r : c.x1 - r;
            const float cy = (y < c.y0 + r) ? c.y0 + r : c.y1 - r;
            const float dx = x - cx, dy = y - cy;
            if (dx * dx + dy * dy > r * r) return false;
        }
    }
    return true;
}

} // namespace render