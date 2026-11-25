// ============================================================
// PlatformWin32.cpp —— Platform 层 Windows 实现
// 现有散布的 Win32 调用逐步收敛至此；本文件不参与 app 逻辑，
// 仅被 shell/core 经 Platform.h 调用。
// ============================================================
#include "../Platform.h"

// 平台择一由 CMake `if(WIN32)` 源集排除保证（见 CMakeLists.txt PLATFORM_SOURCES），
// 本文件不再内置 #ifndef _WIN32 #error 守卫。

#define NOMINMAX
#include <Windows.h>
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

std::string exe_dir()
{
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::error_code ec;
    auto dir = fs::path(buf).parent_path();
    auto u8 = dir.generic_u8string();
    return std::string(u8.begin(), u8.end()) + "/";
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
    const std::wstring w = utf8_to_w(path);
    if (w.empty()) return nullptr;
    const std::wstring wm = utf8_to_w(mode ? mode : "rb");
    FILE* f = nullptr;
    if (_wfopen_s(&f, w.c_str(), wm.c_str()) != 0) return nullptr;
    return f;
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
} // namespace plat
