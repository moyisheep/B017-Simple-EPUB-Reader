#pragma once
// ---------------------------------------------------------------------------
// 图像解码预算（SIMP-18 S5）。
//
// 现状问题（改前实测口径）：图像解码路径（漫画槽位解码、渲染层图像缓存）在
// `stbi_load_from_memory` 之前**没有**任何尺寸预检，解码出来的 RGBA 直接用
// `std::vector::assign` 落缓存；分配失败时 stb 返回空指针那条路有人接，但
// `assign` 抛的 `std::bad_alloc` 一路没人接 → 进程直接 terminate。
// 一张 48MP（8000×6000）图就要 ≈192 MB RGBA，内存紧张时这就是「崩」而不是
// 「提示」。
//
// 本文件只做两件便宜的事：
//   1) 解码前按图像头里声明的尺寸预检（`stbi_info_from_memory` 不分配像素内存），
//      超过 80MP 直接拒绝——48MP 照片仍照常解码，再大基本不是阅读场景；
//   2) 提供统一的「预算关掉」开关 `SR_IMAGE_BUDGET_OFF=1`，只服务于
//      「把防护拿掉必须变红」的反向自证，生产路径不设它。
//
// 声明尺寸之后仍可能因为真实解压需求过大而 bad_alloc，那是调用方的事：
// 编码侧必须 try/catch 后降级为占位，不许裸崩（见两处调用点）。
// ---------------------------------------------------------------------------
#include <stb_image.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <vector>

namespace bookutil {

// 80 MP：48MP 照片照常解码；再大当作异常（扫描件/合成图也不会超过这个量级）。
constexpr uint64_t kMaxDecodedPixels = 80ull * 1024ull * 1024ull;

// 拒绝原因：UI/日志/测试都读这一处，避免"降级了但看不出来"。
enum class ImageReject {
    None = 0,
    UnreadableHeader,
    TooLarge,
    OutOfMemory,      // 落缓存时 bad_alloc（内存压力）——降级为「这张图不显示」
};

inline std::atomic<int>& image_reject_slot()
{
    static std::atomic<int> slot{0};
    return slot;
}
inline void note_image_reject(ImageReject why) { image_reject_slot().store(static_cast<int>(why)); }
inline ImageReject last_image_reject() { return static_cast<ImageReject>(image_reject_slot().load()); }
inline void reset_image_reject_for_test() { image_reject_slot().store(0); }

struct ImageHeader {
    bool     ok = false;
    int      width = 0;
    int      height = 0;
    uint64_t pixels = 0;
    std::string reason;      // 拒绝原因，供日志与测试引用
};

// P3-d（审阅第 1 轮）：热路径上不再每次 getenv——函数内 static 只取一次。
inline bool image_budget_off()
{
    static const bool off = [] {
        const char* v = std::getenv("SR_IMAGE_BUDGET_OFF");
        return v && *v && std::string(v) != "0";
    }();
    return off;
}

// 只读图像头，不分配像素内存。
inline ImageHeader probe_image_header(const void* data, std::size_t len)
{
    ImageHeader h;
    if (!data || len == 0 || len > 0x7FFFFFFFull) {
        h.reason = "empty-or-oversized-input";
        return h;
    }
    int w = 0, hgt = 0, comp = 0;
    if (!stbi_info_from_memory(static_cast<const stbi_uc*>(data), static_cast<int>(len),
                               &w, &hgt, &comp) || w <= 0 || hgt <= 0) {
        h.reason = "unreadable-header";
        note_image_reject(ImageReject::UnreadableHeader);
        return h;
    }
    h.width = w;
    h.height = hgt;
    h.pixels = static_cast<uint64_t>(w) * static_cast<uint64_t>(hgt);
    if (h.pixels > kMaxDecodedPixels && !image_budget_off()) {
        h.reason = "too-large";
        note_image_reject(ImageReject::TooLarge);
        return h;
    }
    h.ok = true;
    return h;
}

// 把解码出来的像素拷进目标缓冲。内存压力下 `resize` 抛 bad_alloc —— 这里接住、
// 记原因、把目标清空并返回 false，调用方据此降级为「这张图不显示」。两个调用点
// （漫画槽位缓存、渲染层图像缓存）共用本函数，保证降级行为只有一份实现。
inline bool copy_decoded_pixels(const stbi_uc* px, int w, int h, std::vector<uint8_t>& out)
{
    out.clear();
    if (!px || w <= 0 || h <= 0) {
        note_image_reject(ImageReject::UnreadableHeader);
        return false;
    }
    const std::size_t bytes = static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u;
    try {
        out.resize(bytes);
    } catch (const std::bad_alloc&) {
        note_image_reject(ImageReject::OutOfMemory);
        out.clear();
        return false;
    }
    std::memcpy(out.data(), px, bytes);
    note_image_reject(ImageReject::None);
    return true;
}

} // namespace bookutil
