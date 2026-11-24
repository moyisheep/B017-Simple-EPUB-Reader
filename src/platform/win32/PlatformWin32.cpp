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
struct TimerCtx { TimerCallback cb; void* ctx; UINT id; bool periodic; };

void CALLBACK timer_proc(UINT, UINT, DWORD_PTR user, DWORD_PTR, DWORD_PTR)
{
    auto* wrap = reinterpret_cast<TimerCtx*>(user);
    if (wrap && wrap->cb) wrap->cb(wrap->ctx);
    // 一次性定时器：回调返回后 wrap 自释放（mm id 已到期，无需 timeKillEvent）。
    // 契约：oneshot 触发后调用方不得再用该句柄调 stop_precise_timer（避免双重释放）。
    if (!wrap->periodic) delete wrap;
}
} // namespace

uintptr_t start_precise_timer(int interval_ms, bool periodic, TimerCallback cb, void* ctx)
{
    auto* wrap      = new TimerCtx{ cb, ctx, 0, periodic };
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
    // 周期定时器由本函数回收；一次性 oneshot 已在回调内自释放，调用方不得传入
    // 已触发的 oneshot 句柄（与旧 timeSetEvent TIME_ONESHOT 语义对齐）。
    delete wrap;
}

void post_to_ui(void* native_window, std::uint32_t msg, std::uintptr_t wp, std::uintptr_t lp)
{
    if (native_window)
        PostMessageW(static_cast<HWND>(native_window), static_cast<UINT>(msg),
                     static_cast<WPARAM>(wp), static_cast<LPARAM>(lp));
}

// ---------- 代码页降级解码（batch14，Book/TextUtil.h 的 ACP 回退收敛至此） ----------
namespace {

// 多字节代码页 → UTF-16 → UTF-8（经本层 UTF 实现，不直接调 WideCharToMultiByte）
std::string codepage_to_utf8_impl(UINT codepage, const char* data, size_t len)
{
    if (!data || len == 0) return {};
    // flags=0：非法字节→系统替换符，不整段失败（与既有调用点行为一致）
    const int wl = MultiByteToWideChar(codepage, 0, data, static_cast<int>(len), nullptr, 0);
    if (wl <= 0) return std::string(data, len);   // 解码失败 = 原样透传
    std::wstring w(static_cast<size_t>(wl), L'\0');
    MultiByteToWideChar(codepage, 0, data, static_cast<int>(len), w.data(), wl);
    const std::u16string u16(reinterpret_cast<const char16_t*>(w.c_str()), w.size());
    return utf16_to_utf8(u16);
}

} // namespace

std::string acp_to_utf8(const char* data, size_t len)
{
    return codepage_to_utf8_impl(CP_ACP, data, len);
}

std::string codepage_to_utf8(int codepage, const char* data, size_t len)
{
    return codepage_to_utf8_impl(static_cast<UINT>(codepage), data, len);
}

} // namespace plat
