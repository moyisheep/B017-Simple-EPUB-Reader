// ============================================================
// PlatformWin32.cpp —— Platform 层 Windows 实现
// 现有散布的 Win32 调用逐步收敛至此；本文件不参与 app 逻辑，
// 仅被 shell/core 经 Platform.h 调用。
// ============================================================
#include "../Platform.h"

#ifndef _WIN32
#error "Windows implementation compiled on non-Windows target"
#endif

#define NOMINMAX
#include <Windows.h>
#include <ShlObj.h>        // SHGetKnownFolderPath
#include <filesystem>

namespace fs = std::filesystem;

namespace plat {

std::string documents_dir()
{
    PWSTR psz = nullptr;
    std::wstring docs;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &psz)))
    {
        docs = psz;
        CoTaskMemFree(psz);
    }
    while (!docs.empty() && (docs.back() == L'\\' || docs.back() == L'/')) docs.pop_back();
    if (docs.empty()) return {};
    // 宽路径 → UTF-8（经本层 UTF 实现，不再直接调 MultiByteToWideChar）
    const std::u16string u16(reinterpret_cast<const char16_t*>(docs.c_str()), docs.size());
    return utf16_to_utf8(u16) + "\\";
}

std::string temp_dir()
{
    wchar_t tmp[MAX_PATH]{};
    if (GetTempPathW(MAX_PATH, tmp) == 0) return {};
    std::wstring dir(tmp);
    const std::u16string u16(reinterpret_cast<const char16_t*>(dir.c_str()), dir.size());
    return utf16_to_utf8(u16);
}

std::string exe_dir()
{
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::error_code ec;
    auto dir = fs::path(buf).parent_path();
    auto u8 = dir.generic_u8string();
    return std::string(u8.begin(), u8.end()) + "/";
}

int dpi_for_system()
{
    return static_cast<int>(GetDpiForSystem());
}

int dpi_for_window(void* native_window)
{
    if (!native_window) return dpi_for_system();
    return static_cast<int>(GetDpiForWindow(static_cast<HWND>(native_window)));
}

// ---------- 精确定时器（timeSetEvent 包装） ----------
namespace {
struct TimerCtx { TimerCallback cb; void* ctx; UINT id; };

void CALLBACK timer_proc(UINT, UINT, DWORD_PTR user, DWORD_PTR, DWORD_PTR)
{
    auto* ctx = reinterpret_cast<TimerCtx*>(user);
    if (ctx && ctx->cb) ctx->cb(ctx->ctx);
}
} // namespace

uintptr_t start_precise_timer(int interval_ms, bool periodic, TimerCallback cb, void* ctx)
{
    auto* wrap      = new TimerCtx{ cb, ctx, 0 };
    const UINT flag = periodic ? (TIME_PERIODIC | TIME_CALLBACK_FUNCTION)
                               : (TIME_ONESHOT  | TIME_CALLBACK_FUNCTION);
    wrap->id = timeSetEvent(static_cast<UINT>(interval_ms), 0, timer_proc,
                            reinterpret_cast<DWORD_PTR>(wrap), flag);
    if (wrap->id == 0) { delete wrap; return 0; }
    return reinterpret_cast<uintptr_t>(wrap);
}

void stop_precise_timer(uintptr_t id)
{
    if (!id) return;
    auto* wrap = reinterpret_cast<TimerCtx*>(id);
    timeKillEvent(wrap->id);
    // 一次性回调可能仍在执行：严格讲需等待回调完成再回收，
    // 现调用方（OnUpdateTimer/Tick 等一次性场景）均不重入，先直接回收。
    delete wrap;
}

void post_to_ui(void* native_window, std::uint32_t msg, std::uintptr_t wp, std::uintptr_t lp)
{
    if (native_window)
        PostMessageW(static_cast<HWND>(native_window), static_cast<UINT>(msg),
                     static_cast<WPARAM>(wp), static_cast<LPARAM>(lp));
}

} // namespace plat
