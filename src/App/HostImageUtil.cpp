// host_image_util.cpp —— 见 host_image_util.height。
#include "HostImageUtil.h"
#include <cstring>
#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86)
#include <immintrin.h>
#define SR_HAS_X86_SIMD 1
#endif

namespace host_image {

widgets::Image rgba_to_image(const std::uint8_t* rgba, int w, int h) {
    if (!rgba || w <= 0 || h <= 0) return widgets::Image();
    widgets::Image img(w, h);
    if (!img.ok()) return img;

    // 单遍：先分配 alpha 缓冲（确保 255 初值），随后同一循环写 RGB + Alpha。
    img.ensure_alpha();
    unsigned char* rgb = img.data();
    unsigned char* alpha = img.alpha();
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
    std::size_t i = 0;
#if SR_HAS_X86_SIMD
    // SSSE3：每指令压缩 4 像素 RGBA→RGB。读 16 字节写 12 字节均不越界（i+4<=n）。
    const __m128i sh = _mm_setr_epi8(0,1,2, 4,5,6, 8,9,10, 12,13,14, -128,-128,-128,-128);
    for (; i + 4 <= n; i += 4) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(rgba + i * 4));
        const __m128i o = _mm_shuffle_epi8(v, sh);
        _mm_storel_epi64(reinterpret_cast<__m128i*>(rgb_dst + i * 3), o);
        const __m128i hi = _mm_srli_si128(o, 8);
        const std::uint32_t tail = static_cast<std::uint32_t>(_mm_cvtsi128_si32(hi));
        std::memcpy(rgb_dst + i * 3 + 8, &tail, 4);
    }
#endif
    for (; i < n; ++i) {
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
