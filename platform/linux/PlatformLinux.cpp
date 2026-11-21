// ============================================================
// PlatformLinux.cpp —— Platform 层 Linux 实现（骨架）
// 一期以 POSIX + wx 事件源为主；标注 TODO 的接口在壳层 wx 化批次接入。
// ============================================================
#if !defined(_WIN32)

#include "../Platform.h"

#include <cstdlib>
#include <filesystem>
#include <thread>
#include <chrono>
#include <atomic>
#include <mutex>
#include <vector>

namespace fs = std::filesystem;

namespace plat {

std::string documents_dir()
{
    // XDG: $XDG_DOCUMENTS_DIR > ~/Documents（先不加 libxdg 依赖）
    if (const char* xdg = std::getenv("XDG_DOCUMENTS_DIR"); xdg && *xdg)
        return std::string(xdg) + "/";
    if (const char* home = std::getenv("HOME"); home && *home)
        return std::string(home) + "/Documents/";
    return {};
}

std::string temp_dir()
{
    if (const char* t = std::getenv("TMPDIR"); t && *t)
        return std::string(t) + "/";
    return "/tmp/";
}

std::string exe_dir()
{
    std::error_code ec;
    auto p = fs::read_symlink("/proc/self/exe", ec);
    if (ec) return {};
    // POSIX 窄字符原生编码即 UTF-8：直接取 string()，避免 C++20 char8_t 转换问题
    return p.parent_path().string() + "/";
}

int dpi_for_system()
{
    // 一期：GTK 设置 Xft.dpi 由壳层注入；此处读环境变量兜底（未设置 = 96）
    if (const char* s = std::getenv("SIMPLEADER_DPI"); s && *s)
        return std::atoi(s);
    return 96;
}

int dpi_for_window(void* /*native_window*/) { return dpi_for_system(); }

// ---------- 精确定时器：std::thread 实现（线程生命周期由句柄管理） ----------
namespace {
struct TimerCtx
{
    TimerCallback cb;
    void*         ctx;
    int           interval_ms;
    bool          periodic;
    std::atomic<bool> stop{ false };
    std::thread       th;
};

void timer_loop(TimerCtx* t)
{
    const auto iv = std::chrono::milliseconds(t->interval_ms);
    do {
        std::this_thread::sleep_for(iv);
        if (t->stop.load(std::memory_order_acquire)) break;
        if (t->cb) t->cb(t->ctx);
    } while (t->periodic);
}
} // namespace

uintptr_t start_precise_timer(int interval_ms, bool periodic, TimerCallback cb, void* ctx)
{
    auto* t     = new TimerCtx{ cb, ctx, interval_ms, periodic };
    t->th       = std::thread(timer_loop, t);
    return reinterpret_cast<uintptr_t>(t);
}

void stop_precise_timer(uintptr_t id)
{
    if (!id) return;
    auto* t = reinterpret_cast<TimerCtx*>(id);
    t->stop.store(true, std::memory_order_release);
    if (t->th.joinable()) t->th.join();
    delete t;
}

// TODO(壳层 wx 化批次)：post_to_ui 经 wxQueueEvent/wxEVT 平台事件源派发；
// 一期 Linux 渲染线程通知由 VirtualDoc 的条件变量轮询链路兜底（功能不受阻）。
void post_to_ui(void* /*native_window*/, std::uint32_t /*msg*/, std::uintptr_t, std::uintptr_t)
{
}

} // namespace plat

#endif // !_WIN32
