#include "SdlOpacityMask.h"
#include "SdlUtils.h"
#include <algorithm>

namespace render {

void apply_opacity_layer(std::vector<std::uint8_t>& buf,
                         const std::vector<std::uint8_t>& backdrop,
                         float opacity) {
    const size_t n = buf.size();
    const float op = opacity;
    for (size_t i = 0; i < n; i += 4) {
        const int a = static_cast<int>(buf[i+3] * op);
        const int inv = 255 - a;
        buf[i+0] = clamp8((buf[i+0]*a + backdrop[i+0]*inv)/255);
        buf[i+1] = clamp8((buf[i+1]*a + backdrop[i+1]*inv)/255);
        buf[i+2] = clamp8((buf[i+2]*a + backdrop[i+2]*inv)/255);
        buf[i+3] = clamp8(a + backdrop[i+3]*inv/255);
    }
}

void apply_mask_layer(std::vector<std::uint8_t>& buf,
                      const std::vector<std::uint8_t>& backdrop,
                      const std::vector<MaskLayerPaint>& masks,
                      int width, int height) {
    const size_t n = static_cast<size_t>(width) * height;
    const bool has_img = !masks.empty() && masks[0].rgba &&
                         masks[0].img_w > 0 && masks[0].img_h > 0;
    for (size_t i = 0; i < n; ++i) {
        int ma = 255;
        if (has_img) {
            const auto& m = masks[0];
            const int mx = static_cast<int>(i % width), my = static_cast<int>(i / width);
            const int sx = std::min(m.img_w - 1, mx), sy = std::min(m.img_h - 1, my);
            const std::size_t st = m.stride ? m.stride : static_cast<std::size_t>(m.img_w) * 4;
            ma = m.rgba[static_cast<size_t>(sy) * st + sx * 4 + 3];
        }
        const int a = buf[i*4+3] * ma / 255;
        const int inv = 255 - a;
        buf[i*4+0] = clamp8((buf[i*4+0]*a + backdrop[i*4+0]*inv)/255);
        buf[i*4+1] = clamp8((buf[i*4+1]*a + backdrop[i*4+1]*inv)/255);
        buf[i*4+2] = clamp8((buf[i*4+2]*a + backdrop[i*4+2]*inv)/255);
        buf[i*4+3] = clamp8(a + backdrop[i*4+3]*inv/255);
    }
}

} // namespace render