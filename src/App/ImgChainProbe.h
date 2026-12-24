// ImgChainProbe.height — SIMP-38 取证：点击图片 → 查看器 全链时间戳。
//
// 只做一件事：把「按下 → 命中 → 建窗 → 首帧」四点写成同一 steady_clock 口径的
// 行落盘。env SR_IMGCHAIN=<绝对路径> 时生效；不设时每次调用只做一次 static bool。
// 平台层（Platform/SdlCompat）不能依赖 App，那边有一份等价的最小实现。
#pragma once

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace imgprobe {

inline bool on()
{
    static const bool v = [] {
        const char* p = std::getenv("SR_IMGCHAIN");
        return p && *p;
    }();
    return v;
}

// steady_clock epoch 微秒（各 TU 同一口径，可直接相减）。
inline long long now_us()
{
    return static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

inline std::string fmt(const char* f, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(buf, sizeof(buf), f, ap);
    va_end(ap);
    return std::string(buf);
}

inline void log(const char* tag, const std::string& kv)
{
    if (!on()) return;
    const char* path = std::getenv("SR_IMGCHAIN");
    if (!path || !*path) return;
    FILE* f = std::fopen(path, "a");
    if (!f) return;
    const long long us = now_us();
    std::fprintf(f, "us=%lld ts=%.3f tag=%s %s\n", us, static_cast<double>(us) / 1000.0, tag,
                 kv.c_str());
    std::fclose(f);
}

}  // namespace imgprobe
