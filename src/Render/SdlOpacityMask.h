#pragma once

#include "SdlUtils.h"
#include "RenderInterfaces.h"
#include <vector>

namespace render {

struct OpacityLayer {
    std::vector<std::uint8_t> backdrop;
    float opacity = 1.0f;
    bool is_mask = false;
    std::vector<MaskLayerPaint> masks;
};

inline void blend_opacity(std::vector<std::uint8_t>& dst, const std::vector<std::uint8_t>& src,
                          std::size_t stride, int w, int h, float opacity) {
    if (opacity >= 1.0f) return;
    if (opacity <= 0.0f) { std::fill(dst.begin(), dst.end(), 0); return; }
    const int a = static_cast<int>(opacity * 255 + 0.5f);
    for (int y = 0; y < h; ++y) {
        std::size_t off = static_cast<std::size_t>(y) * stride;
        for (int x = 0; x < w; ++x) {
            std::size_t i = off + x * 4;
            dst[i] = static_cast<std::uint8_t>((dst[i] * a + 127) >> 8);
            dst[i+1] = static_cast<std::uint8_t>((dst[i+1] * a + 127) >> 8);
            dst[i+2] = static_cast<std::uint8_t>((dst[i+2] * a + 127) >> 8);
            dst[i+3] = static_cast<std::uint8_t>((dst[i+3] * a + 127) >> 8);
        }
    }
}

void apply_opacity_layer(std::vector<std::uint8_t>& buf,
                         const std::vector<std::uint8_t>& backdrop,
                         float opacity);

void apply_mask_layer(std::vector<std::uint8_t>& buf,
                      const std::vector<std::uint8_t>& backdrop,
                      const std::vector<MaskLayerPaint>& masks,
                      int width, int height);

} // namespace render