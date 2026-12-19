// RgbConvertAvx2.cpp —— rgb24 → 32 位窗口表面的 AVX2 实现。
//
// 单独成一个编译单元的理由：这份 AVX2 代码必须由 /arch:AVX2 编译，而
// SdlCompatWindow.cpp 是 SSE2 基线。两者混进同一个 TU 会让编译器可能给无关函数
// 也生成 AVX 指令，不支持 AVX2 的机器就会在别处崩；分文件后由
// plat::cpu_supports_avx2() 在运行期守住入口（探测函数在无 AVX 的 TU 里）。
//
// 与 plat::rgb24_to_x32_scalar 逐字节等价，由 test_sdl_compat_pixels 对拍。
// 编译开关 SR_RGB_AVX2（CMake: SIMPLEADER_ENABLE_AVX2）关闭时本函数退化为标量，
// 保证符号始终存在、链接不依赖开关组合。
//
// 展开方式：24 位源无法在单个 256 位通道里 across-lane 取址（pshufb 的掩码只在
// 128 位通道内有效），所以每次 8 像素做两次重叠的 128 位装载（s 与 s+12），
// 各自用同一张 128 位掩码展开成 4 像素，再用 set_m128i 拼成 32 字节一次写出。

#include "SdlCompatInternal.h"

#include <immintrin.h>

#include <cstddef>

#if defined(SR_RGB_AVX2) && SR_RGB_AVX2

namespace {

// 一次 16 字节装载展开 4 像素：RGB 顺序直排，BGRA 顺序同时完成通道交换。
__m128i shuffle_mask(bool bgra)
{
    return bgra
        ? _mm_setr_epi8(2, 1, 0, -128, 5, 4, 3, -128, 8, 7, 6, -128, 11, 10, 9, -128)
        : _mm_setr_epi8(0, 1, 2, -128, 3, 4, 5, -128, 6, 7, 8, -128, 9, 10, 11, -128);
}

} // namespace

#endif // SR_RGB_AVX2

void plat::rgb24_to_x32_avx2(const unsigned char* src, int w, int h, int srcStride,
                             unsigned char* dst, int dstStride, bool bgra)
{
    if (!src || !dst || w <= 0 || h <= 0) return;
#if defined(SR_RGB_AVX2) && SR_RGB_AVX2
    const __m128i sh = shuffle_mask(bgra);
    const __m256i fill = _mm256_set1_epi32(static_cast<int>(0xFF000000u));
    for (int y = 0; y < h; ++y) {
        const unsigned char* s = src + static_cast<std::size_t>(y) * srcStride;
        unsigned char* d = dst + static_cast<std::size_t>(y) * dstStride;
        int x = 0;
        // 第二次装载读 s+12 起 16 字节，最深触到行内第 28 字节 ⇒ 必须留 ≥10 像素余量。
        for (; x + 10 <= w; x += 8, s += 24, d += 32) {
            const __m128i lo = _mm_shuffle_epi8(
                _mm_loadu_si128(reinterpret_cast<const __m128i*>(s)), sh);
            const __m128i hi = _mm_shuffle_epi8(
                _mm_loadu_si128(reinterpret_cast<const __m128i*>(s + 12)), sh);
            const __m256i o = _mm256_or_si256(_mm256_set_m128i(hi, lo), fill);
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(d), o);
        }
        // 15 像素以内的尾巴直接标量收尾：单行尾巴不足 32 字节，再开一段 SSE 不划算。
        for (; x < w; ++x, s += 3, d += 4) {
            const unsigned char r = s[0], g = s[1], b = s[2];
            if (bgra) { d[0] = b; d[1] = g; d[2] = r; }
            else      { d[0] = r; d[1] = g; d[2] = b; }
            d[3] = 0xFF;
        }
    }
#else
    // 开关关闭：只可能被单测/诊断直接点名，退化为标量，绝不进入 AVX2 路径。
    plat::rgb24_to_x32_scalar(src, w, h, srcStride, dst, dstStride, bgra);
#endif
}
