#include "SdlGradients.h"
#include "SdlUtils.h"
#include <algorithm>
#include <cmath>

namespace render {

litehtml::web_color sample_gradient(const std::vector<litehtml::background_layer::color_point>& pts, float t) {
    if (pts.empty()) return litehtml::web_color(0, 0, 0, 0);
    if (t <= pts.front().offset) return pts.front().color;
    if (t >= pts.back().offset) return pts.back().color;
    for (size_t s = 0; s + 1 < pts.size(); ++s) {
        const auto& a = pts[s]; const auto& b = pts[s + 1];
        if (t >= a.offset && t <= b.offset && b.offset > a.offset) {
            float f = (t - a.offset) / (b.offset - a.offset);
            return litehtml::web_color(
                static_cast<litehtml::byte>(a.color.red + (b.color.red - a.color.red) * f),
                static_cast<litehtml::byte>(a.color.green + (b.color.green - a.color.green) * f),
                static_cast<litehtml::byte>(a.color.blue + (b.color.blue - a.color.blue) * f),
                static_cast<litehtml::byte>(a.color.alpha + (b.color.alpha - a.color.alpha) * f));
        }
    }
    return pts.back().color;
}

void draw_linear_gradient(const litehtml::background_layer::linear_gradient& g,
                          const litehtml::background_layer& layer,
                          const std::vector<std::uint8_t>& buf,
                          int width, int height, float sx, float sy, float ox, float oy,
                          const std::vector<ClipEntry>& clips)
{
    const auto& box = layer.border_box;
    const float kx = sx, ky = sy;
    int dx0 = static_cast<int>((box.x - ox) * kx);
    int dy0 = static_cast<int>((box.y - oy) * ky);
    int dx1 = static_cast<int>((box.x + box.width - ox) * kx);
    int dy1 = static_cast<int>((box.y + box.height - oy) * ky);
    
    ClipEntry clip = intersect_clip(clips);
    dx0 = std::max({dx0, clip.x0, 0});
    dy0 = std::max({dy0, clip.y0, 0});
    dx1 = std::min({dx1, clip.x1, width});
    dy1 = std::min({dy1, clip.y1, height});
    
    const float x0 = g.start.x, y0 = g.start.y;
    const float x1 = g.end.x, y1 = g.end.y;
    const float vx = x1 - x0, vy = y1 - y0;
    const float len2 = vx*vx + vy*vy;
    
    for (int yy = dy0; yy < dy1; ++yy) {
        const float docy = yy / ky + oy;
        const std::uint8_t* row = buf.data() + (static_cast<size_t>(yy) * width) * 4;
        for (int xx = dx0; xx < dx1; ++xx) {
            const float docx = xx / kx + ox;
            float t = len2 > 0 ? ((docx - x0)*vx + (docy - y0)*vy) / len2 : 0.0f;
            t = std::clamp(t, 0.0f, 1.0f);
            RGBA c = to_rgba(sample_gradient(g.color_points, t));
            std::uint8_t* p = const_cast<std::uint8_t*>(row + xx*4);
            const int a = c.a, inv = 255 - a;
            p[0] = clamp8((c.r*a + p[0]*inv)/255);
            p[1] = clamp8((c.g*a + p[1]*inv)/255);
            p[2] = clamp8((c.b*a + p[2]*inv)/255);
            p[3] = clamp8(a + p[3]*inv/255);
        }
    }
}

void draw_radial_gradient(const litehtml::background_layer::radial_gradient& g,
                          const litehtml::background_layer& layer,
                          const std::vector<std::uint8_t>& buf,
                          int width, int height, float sx, float sy, float ox, float oy,
                          const std::vector<ClipEntry>& clips)
{
    const auto& box = layer.border_box;
    const float cx = g.position.x, cy = g.position.y;
    const float rad = std::max(1.0f, std::max(g.radius.x, g.radius.y));
    const float kx = sx, ky = sy;
    int dx0 = static_cast<int>((box.x - ox) * kx);
    int dy0 = static_cast<int>((box.y - oy) * ky);
    int dx1 = static_cast<int>((box.x + box.width - ox) * kx);
    int dy1 = static_cast<int>((box.y + box.height - oy) * ky);
    
    ClipEntry clip = intersect_clip(clips);
    dx0 = std::max({dx0, clip.x0, 0});
    dy0 = std::max({dy0, clip.y0, 0});
    dx1 = std::min({dx1, clip.x1, width});
    dy1 = std::min({dy1, clip.y1, height});
    
    for (int yy = dy0; yy < dy1; ++yy) {
        const float docy = yy / ky + oy;
        const std::uint8_t* row = buf.data() + (static_cast<size_t>(yy) * width) * 4;
        for (int xx = dx0; xx < dx1; ++xx) {
            const float docx = xx / kx + ox;
            float t = std::clamp(std::sqrt((docx-cx)*(docx-cx) + (docy-cy)*(docy-cy)) / rad, 0.0f, 1.0f);
            RGBA c = to_rgba(sample_gradient(g.color_points, t));
            std::uint8_t* p = const_cast<std::uint8_t*>(row + xx*4);
            const int a = c.a, inv = 255 - a;
            p[0] = clamp8((c.r*a + p[0]*inv)/255);
            p[1] = clamp8((c.g*a + p[1]*inv)/255);
            p[2] = clamp8((c.b*a + p[2]*inv)/255);
            p[3] = clamp8(a + p[3]*inv/255);
        }
    }
}

void draw_conic_gradient(const litehtml::background_layer::conic_gradient& g,
                         const litehtml::background_layer& layer,
                         const std::vector<std::uint8_t>& buf,
                         int width, int height, float sx, float sy, float ox, float oy,
                         const std::vector<ClipEntry>& clips)
{
    const auto& box = layer.border_box;
    const float cx = g.position.x, cy = g.position.y;
    const float kx = sx, ky = sy;
    int dx0 = static_cast<int>((box.x - ox) * kx);
    int dy0 = static_cast<int>((box.y - oy) * ky);
    int dx1 = static_cast<int>((box.x + box.width - ox) * kx);
    int dy1 = static_cast<int>((box.y + box.height - oy) * ky);
    
    ClipEntry clip = intersect_clip(clips);
    dx0 = std::max({dx0, clip.x0, 0});
    dy0 = std::max({dy0, clip.y0, 0});
    dx1 = std::min({dx1, clip.x1, width});
    dy1 = std::min({dy1, clip.y1, height});
    
    const float start = g.angle * 3.14159265f / 180.0f;
    for (int yy = dy0; yy < dy1; ++yy) {
        const float docy = yy / ky + oy;
        const std::uint8_t* row = buf.data() + (static_cast<size_t>(yy) * width) * 4;
        for (int xx = dx0; xx < dx1; ++xx) {
            const float docx = xx / kx + ox;
            float ang = std::atan2(docy - cy, docx - cx) - start;
            float t = std::fmod(ang / (2.0f * 3.14159265f), 1.0f);
            if (t < 0) t += 1.0f;
            RGBA c = to_rgba(sample_gradient(g.color_points, t));
            std::uint8_t* p = const_cast<std::uint8_t*>(row + xx*4);
            const int a = c.a, inv = 255 - a;
            p[0] = clamp8((c.r*a + p[0]*inv)/255);
            p[1] = clamp8((c.g*a + p[1]*inv)/255);
            p[2] = clamp8((c.b*a + p[2]*inv)/255);
            p[3] = clamp8(a + p[3]*inv/255);
        }
    }
}

} // namespace render