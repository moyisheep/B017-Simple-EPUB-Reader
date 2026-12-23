// ============================================================
// PlatformWin32.cpp —— Platform 层 Windows 实现
// 现有散布的 Win32 调用逐步收敛至此；本文件不参与 app 逻辑，
// 仅被 shell/core 经 Platform.h 调用。
// ============================================================
#include "Platform.h"
#include "TimerLifecycle.h"

// 平台择一由 CMake `if(WIN32)` 源集排除保证（见 CMakeLists.txt PLATFORM_SOURCES），
// 本文件不再内置 #ifndef _WIN32 #error 守卫。

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <mmsystem.h>      // timeBeginPeriod / timeEndPeriod
#include <ShlObj.h>        // SHGetKnownFolderPath
#include <cstdio>
#include <cstdlib>
#include <filesystem>

namespace fs = std::filesystem;

namespace {
// UTF-8 ↔ UTF-16(wchar_t) 本地转换：经保留的 u16 API，不暴露 wstring 包装到平台接口。
std::wstring utf8_to_w(const std::string& s)
{
    const std::u16string u16 = plat::utf8_to_utf16(s);
    std::wstring w;
    w.reserve(u16.size());
    for (char16_t c : u16) w.push_back(static_cast<wchar_t>(c));
    return w;
}
std::string w_to_utf8(const std::wstring& w)
{
    std::u16string u16;
    u16.reserve(w.size());
    for (wchar_t c : w) u16.push_back(static_cast<char16_t>(c));
    return plat::utf16_to_utf8(u16);
}
} // namespace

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
    return plat::utf16_to_utf8(u16) + "\\";
}

std::string temp_dir()
{
    wchar_t tmp[MAX_PATH]{};
    if (GetTempPathW(MAX_PATH, tmp) == 0) return {};
    std::wstring dir(tmp);
    const std::u16string u16(reinterpret_cast<const char16_t*>(dir.c_str()), dir.size());
    return plat::utf16_to_utf8(u16);
}

namespace {
// GetModuleFileNameW 取自身 exe 完整路径（UTF-8）。MAX_PATH 不够时按需扩容。
std::string module_file_path()
{
    std::wstring buf(MAX_PATH, L'\x00');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return {};
        if (n < static_cast<DWORD>(buf.size())) { buf.resize(n); break; }
        buf.resize(buf.size() * 2);   // 截断：扩容重取
    }
    const auto u8 = fs::path(buf).generic_u8string();
    return std::string(u8.begin(), u8.end());
}
} // namespace

std::string exe_dir()
{
    std::string path = module_file_path();
    if (path.empty()) return {};
    const auto slash = path.find_last_of('/');
    return slash == std::string::npos ? path + "/" : path.substr(0, slash + 1);
}

std::string exe_path() { return module_file_path(); }

// ---------- 精确定时器（timeSetEvent 包装） ----------
// P2-11：生命周期由 timer_lifecycle.h 共享核心统一管理（注册表 + 在途计数 +
// 共享引用保活 + stop 等待在途回调归零），消除 timeKillEvent 后回调仍在执行的 UAF 窗口。
namespace {

void CALLBACK timer_proc(UINT /*uTimerID*/, UINT /*uMsg*/, DWORD_PTR dwUser,
                         DWORD_PTR /*dw1*/, DWORD_PTR /*dw2*/)
{
    auto* core = reinterpret_cast<timer_detail::TimerCore*>(dwUser);
    // 与 stop 串行化“检查 stopping + 在途计数 +1”；stop 已取消则直接返回。
    if (!timer_detail::enter_callback(core)) return;
    // 回调期间持有共享引用保活（stop 已摘除注册表时可能为空，此时 stop 正等待在途归零）。
    std::shared_ptr<timer_detail::TimerCore> keep =
        timer_detail::registry_get(reinterpret_cast<std::uintptr_t>(core));
    timer_detail::mark_callback_thread(core);
    if (core->cb) core->cb(core->user_ctx);
    timer_detail::clear_callback_thread(core);
    if (!core->periodic) {
        // oneshot 自回收：从注册表摘除并释放注册表引用；keep 保活至本函数退出。
        auto taken = timer_detail::registry_take(reinterpret_cast<std::uintptr_t>(core));
        (void)taken;
    }
    timer_detail::leave_callback(core);
}

} // namespace

uintptr_t start_precise_timer(int interval_ms, bool periodic, TimerCallback cb, void* ctx)
{
    if (!cb || interval_ms <= 0) return 0;
    auto core = std::make_shared<timer_detail::TimerCore>();
    core->cb = cb;
    core->user_ctx = ctx;
    core->interval_ms = interval_ms;
    core->periodic = periodic;
    const UINT flag = periodic ? (TIME_PERIODIC | TIME_CALLBACK_FUNCTION)
                               : (TIME_ONESHOT  | TIME_CALLBACK_FUNCTION);
    core->native_id = static_cast<std::uintptr_t>(
        timeSetEvent(static_cast<UINT>(interval_ms), 0, timer_proc,
                     reinterpret_cast<DWORD_PTR>(core.get()), flag));
    if (core->native_id == 0) return 0;  // core 随局部 shared_ptr 释放
    const std::uintptr_t id = reinterpret_cast<std::uintptr_t>(core.get());
    timer_detail::registry_put(id, std::move(core));
    return id;
}

void stop_precise_timer(uintptr_t id)
{
    if (!id) return;
    // 原子摘除：oneshot 已自回收或重复 stop → null，安全 no-op（幂等，杜绝双重释放）。
    auto core = timer_detail::registry_take(id);
    if (!core) return;
    core->stopping.store(true, std::memory_order_release);
    // 在回调线程里停自己：join 语义的等待就是死等。多媒体定时器的回调线程是进程级
    // 共享的，它一旦卡住，本进程之后所有 timeSetEvent 都不再触发（滚轮节拍会静默失灵）。
    // 这里的约定是「回调里 stop 立刻返回」：只取消原生定时器，不等待任何在途回调。
    // （timeKillEvent 在回调内同步调用实测 20/20 稳定；改成分离线程去 kill 反而会在
    //  进程退出时与 CRT 收尾竞态，20 跑里崩 10 次，故保持同步。）
    const bool self = timer_detail::on_callback_thread(core.get());
    if (core->native_id != 0) {
        const UINT native = static_cast<UINT>(core->native_id);
        core->native_id = 0;
        timeKillEvent(native);
    }
    if (self) return;   // core 由回调线程的 keep 持有，回调返回后自然释放
    // timeKillEvent 不保证在途回调已结束；等待 in_flight 归零（join 语义）后才释放
    // core，杜绝 winmm 回调线程与调用线程竞态导致的 use-after-free。
    timer_detail::wait_callbacks_done(core.get());
}

void begin_high_res_timer() { timeBeginPeriod(1); }
void end_high_res_timer() { timeEndPeriod(1); }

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
    return plat::utf16_to_utf8(u16);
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

// ---------- 文件系统 / 句柄边界 ----------
std::filesystem::path fs_path_from_utf8(const std::string& utf8)
{
    if (utf8.empty()) return {};
    return fs::path(utf8_to_w(utf8));
}

FILE* fopen_utf8(const std::string& path, const char* mode)
{
    const std::wstring wm = utf8_to_w(mode ? mode : "rb");
    // 主路径：窄串按 UTF-8 解码（Book 接口契约）。
    const std::wstring w = utf8_to_w(path);
    FILE* f = nullptr;
    if (!w.empty() && _wfopen_s(&f, w.c_str(), wm.c_str()) == 0) return f;

    // 降级兜底：部分旧调用方/测试枚举器在 Windows 上把路径按 ACP(GBK) 窄化传入，
    // 此时 UTF-8 解码得到替换符导致打不开；按 CP_ACP 再试一次，保证合法书不因
    // 路径编码口径差异被误挡（纯 ASCII 两路结果一致，行为不变）。
    const int al = MultiByteToWideChar(CP_ACP, 0, path.c_str(),
                                       static_cast<int>(path.size()), nullptr, 0);
    if (al > 0) {
        std::wstring wa(static_cast<size_t>(al), L'\0');
        MultiByteToWideChar(CP_ACP, 0, path.c_str(), static_cast<int>(path.size()),
                            wa.data(), al);
        if (_wfopen_s(&f, wa.c_str(), wm.c_str()) == 0) return f;
    }
    return nullptr;
}

int fseek64(FILE* f, long long offset, int origin)
{
    return _fseeki64(f, offset, origin);
}

long long ftell64(FILE* f)
{
    return _ftelli64(f);
}

// ---------- 环境变量 ----------
std::string get_env(const char* name)
{
    if (!name || !*name) return {};
    const std::wstring wn = utf8_to_w(name);
    const int n = GetEnvironmentVariableW(wn.c_str(), nullptr, 0);
    if (n <= 1) return {};   // 0=未设置；1=仅 NUL
    std::wstring w(static_cast<size_t>(n), L'\0');
    GetEnvironmentVariableW(wn.c_str(), w.data(), static_cast<DWORD>(n));
    w.pop_back();
    return w_to_utf8(w);
}

void set_env(const char* name, const char* value)
{
    if (!name || !*name) return;
    const std::wstring wn = utf8_to_w(name);
    if (!value || !*value) SetEnvironmentVariableW(wn.c_str(), nullptr);
    else SetEnvironmentVariableW(wn.c_str(), utf8_to_w(value).c_str());
}

// ---------- 配置目录 ----------
std::string config_dir()
{
    const std::string override = get_env("SR_SETTINGS_DIR");
    if (!override.empty())
    {
        std::string d = override;
        while (!d.empty() && (d.back() == '/' || d.back() == '\\')) d.pop_back();
        return d + "/";
    }
    std::wstring appdata;
    wchar_t buf[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH) > 0) appdata = buf;
    while (!appdata.empty() && (appdata.back() == L'\\' || appdata.back() == L'/'))
        appdata.pop_back();
    if (appdata.empty()) return "SimpleReader/";
    return w_to_utf8(appdata) + "/SimpleReader/";
}

// ---------- 调试输出 ----------
void debug_output(const char* msg)
{
    if (msg) OutputDebugStringA(msg);
}

// ---------- 系统 UI 语言是否中文 ----------
bool system_lang_is_zh()
{
    const LANGID ui = GetSystemDefaultUILanguage();
    return static_cast<LANGID>(ui & 0x03FF) == 0x0004;   // 0x0004 = LANG_CHINESE
}

// ---------- 线程安全 localtime ----------
std::tm* localtime_port(const std::time_t* t, std::tm* out)
{
    if (!t || !out) return nullptr;
    return localtime_s(out, t) == 0 ? out : nullptr;
}

// ---------- 当前显示器刷新率 ----------
int display_refresh_hz()
{
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1)
        return static_cast<int>(dm.dmDisplayFrequency);
    return 0;
}

// ---------- 物理内存总量 ----------
std::uint64_t physical_memory_bytes()
{
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (GlobalMemoryStatusEx(&status)) return static_cast<std::uint64_t>(status.ullTotalPhys);
    return 0;
}
bool ui_reduce_motion()
{
    BOOL anim = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &anim, 0))
        return anim == FALSE;
    return false;
}

} // namespace plat
