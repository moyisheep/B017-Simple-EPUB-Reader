// host_image_util.cpp —— 见 host_image_util.h。
#include "HostImageUtil.h"

namespace host_image {

wxImage rgba_to_wx_image(const std::uint8_t* rgba, int w, int h) {
    wxImage img(w, h);
    if (!img.IsOk() || !rgba || w <= 0 || h <= 0) return img;

    // 单遍：先分配 alpha 缓冲（InitAlpha 初始化为 255），随后同一循环写 RGB + Alpha。
    img.InitAlpha();
    unsigned char* rgb = img.GetData();
    unsigned char* alpha = img.GetAlpha();
    if (!rgb || !alpha) return img;

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const std::size_t si = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w)
                                    + static_cast<std::size_t>(x)) * 4;
            const std::size_t di = static_cast<std::size_t>(y) * static_cast<std::size_t>(w)
                                   + static_cast<std::size_t>(x);
            rgb[di * 3 + 0] = rgba[si + 0];
            rgb[di * 3 + 1] = rgba[si + 1];
            rgb[di * 3 + 2] = rgba[si + 2];
            alpha[di] = rgba[si + 3];
        }
    }
    return img;
}

void rgba_to_rgb_into(const std::uint8_t* rgba, int w, int h, unsigned char* rgb_dst) {
    if (!rgba || !rgb_dst || w <= 0 || h <= 0) return;
    const std::size_t n = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    for (std::size_t i = 0; i < n; ++i) {
        rgb_dst[i * 3 + 0] = rgba[i * 4 + 0];
        rgb_dst[i * 3 + 1] = rgba[i * 4 + 1];
        rgb_dst[i * 3 + 2] = rgba[i * 4 + 2];
    }
}

bool paint_source_changed(bool have_prev, std::uint64_t prev_sync, std::size_t prev_size,
                          std::uint64_t cur_sync, std::size_t cur_size,
                          const void* prev_target, const void* cur_target) {
    // 首帧必转；其后仅当后端实际同步计数推进、缓冲尺寸变化或目标对象更换才重转。
    if (!have_prev || prev_target != cur_target) return true;
    return prev_sync != cur_sync || prev_size != cur_size;
}

} // namespace host_image
