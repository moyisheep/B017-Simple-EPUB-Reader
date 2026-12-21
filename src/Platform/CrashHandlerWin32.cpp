// ============================================================================
// CrashHandlerWin32.cpp —— 崩溃保全 Windows 实现（平台层，零 core 依赖）
//
// SetErrorMode 先压制 WER/系统错误框；SetUnhandledExceptionFilter 捕获未处理异常，
// 写 MiniDump（MiniDumpWithDataSegs，含数据段、控制体积）+ 同目录 *.meta.txt
// （版本/哈希/构建类型/构建时间/OS/动态快照/崩溃线程/故障模块/面包屑）。
// Win32 命中全部隔离在本文件；中性层与壳 TU 不接触 Windows.h。
// ============================================================================
#if defined(_WIN32)

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <dbghelp.h>

#include "CrashHandler.h"
#include "Platform.h"

#include <atomic>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <string>

namespace fs = std::filesystem;

namespace {

plat::CrashMetaProvider g_provider;
std::string g_crash_dir;
// 安装只发生一次（主线程）；并发调用时靠 CAS 兜住，避免重复挂处理器。
std::atomic<bool> g_installed{false};

std::string timestamp_file()
{
    const time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &t);
    char buf[20];
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d-%02d%02d%02d",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec);
    return buf;
}

std::string basename_utf8(const std::string& path)
{
    size_t p = path.find_last_of("/\\");
    return p == std::string::npos ? path : path.substr(p + 1);
}

std::string os_version_string()
{
    // GetVersionEx 自 Windows 8.1 起被标记弃用（C4996），但这里仅用于崩溃报告元信息，
    // 且需要兼容旧系统 / 无 Manifest 场景；显式抑制该单条弃用告警，不整体关闭。
#pragma warning(push)
#pragma warning(disable: 4996)
    OSVERSIONINFOEXA info{};
    info.dwOSVersionInfoSize = sizeof(info);
    if (GetVersionExA(reinterpret_cast<LPOSVERSIONINFOA>(&info))) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "%u.%u build %u SP %u.%u",
                      info.dwMajorVersion, info.dwMinorVersion, info.dwBuildNumber,
                      info.wServicePackMajor, info.wServicePackMinor);
        return buf;
    }
#pragma warning(pop)
    return "unknown";
}

void resolve_fault_module(EXCEPTION_POINTERS* ep, std::string& moduleOut)
{
    moduleOut = "unknown";
    if (!ep || !ep->ExceptionRecord) return;
    const void* addr = ep->ExceptionRecord->ExceptionAddress;
    if (!addr) return;
    HMODULE hMod = nullptr;
    if (GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(addr), &hMod) && hMod) {
        char buf[MAX_PATH]{};
        if (GetModuleFileNameA(hMod, buf, MAX_PATH) > 0)
            moduleOut = basename_utf8(buf);
    }
}

void write_meta(const std::string& base, const plat::CrashMeta& meta)
{
    const std::string path = base + ".meta.txt";
    FILE* f = plat::fopen_utf8(path, "wb");
    if (!f) return;

    std::fprintf(f, "== SimpleReader crash meta ==\n");
    std::fprintf(f, "app_version: %s\n", meta.app_version.c_str());
    std::fprintf(f, "git_hash: %s\n", meta.git_hash.c_str());
    std::fprintf(f, "build_type: %s\n", meta.build_type.c_str());
    std::fprintf(f, "build_time: %s\n", meta.build_time.c_str());
    std::fprintf(f, "os_version: %s\n", meta.os_version.c_str());
    std::fprintf(f, "book_format: %s\n", meta.book_format.c_str());
    std::fprintf(f, "theme: %s\n", meta.theme.c_str());
    std::fprintf(f, "resolution: %s\n", meta.resolution.c_str());
    std::fprintf(f, "dpi: %s\n", meta.dpi.c_str());
    std::fprintf(f, "settings_dir: %s\n", meta.settings_dir.c_str());
    std::fprintf(f, "crash_thread: %s\n", meta.crash_thread.c_str());
    std::fprintf(f, "fault_module: %s\n", meta.fault_module.c_str());
    std::fprintf(f, "\n-- breadcrumbs (oldest -> newest) --\n");
    for (const auto& line : meta.breadcrumbs)
        std::fprintf(f, "%s\n", line.c_str());
    std::fclose(f);
}

std::atomic<bool> g_captured{false};

bool fatal_code(DWORD c)
{
    return c == EXCEPTION_ACCESS_VIOLATION || c == EXCEPTION_STACK_OVERFLOW ||
           c == EXCEPTION_ILLEGAL_INSTRUCTION || c == EXCEPTION_INT_DIVIDE_BY_ZERO ||
           c == EXCEPTION_PRIV_INSTRUCTION || c == 0xC0000374 /* STATUS_HEAP_CORRUPTION */;
}

// 只在 SEH 里调用的瘦函数：作用域内不得有带析构的 C++ 对象（__try 不可展开析构）。
// MiniDumpWriteDump 在异常上下文里可能自己再抛（栈已坏 / 堆元数据已坏），旧实现裸调,
// 等于在异常里再崩一次：进程僵在异常链里、dmp 停在 0 字节（本次事故原形）。
// 包一层 __except 后最坏是「没有 dmp，但进程照常按原异常码退出」。
static bool write_minidump_seh(HANDLE hFile, EXCEPTION_POINTERS* ep)
{
    BOOL ok = FALSE;
    __try {
        MINIDUMP_EXCEPTION_INFORMATION mei{};
        mei.ThreadId = GetCurrentThreadId();
        mei.ExceptionPointers = ep;
        mei.ClientPointers = FALSE;
        ok = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), hFile,
                               MiniDumpWithDataSegs, &mei, nullptr, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = FALSE;
    }
    return ok != FALSE;
}

void capture_crash(EXCEPTION_POINTERS* ep)
{
    if (g_captured.exchange(true)) return;

    std::error_code ec;
    fs::create_directories(plat::fs_path_from_utf8(g_crash_dir), ec);
    const std::string base = g_crash_dir + "m_crash" + timestamp_file();

    // 先落仅含静态字段的 meta；provider/dump 任一失败都不阻断基础取证。
    plat::CrashMeta meta;
#ifdef SR_APP_VERSION
    meta.app_version = SR_APP_VERSION;
#else
    meta.app_version = "unknown";
#endif
#ifdef SR_GIT_HASH
    meta.git_hash = SR_GIT_HASH;
#else
    meta.git_hash = "unknown";
#endif
#ifdef SR_BUILD_TYPE
    meta.build_type = SR_BUILD_TYPE;
#else
    meta.build_type = "unknown";
#endif
    meta.build_time = std::string(__DATE__) + " " + __TIME__;
    meta.os_version = os_version_string();
    meta.crash_thread = std::to_string(GetCurrentThreadId());
    resolve_fault_module(ep, meta.fault_module);
    write_meta(base, meta);

    // 动态快照（宿主 provider）：异常上下文中 wx/堆状态不稳，provider 取值保持轻量。
    if (g_provider) {
        const plat::CrashMeta dynamic = g_provider();
        meta.book_format = dynamic.book_format;
        meta.theme = dynamic.theme;
        meta.resolution = dynamic.resolution;
        meta.dpi = dynamic.dpi;
        meta.settings_dir = dynamic.settings_dir;
        meta.breadcrumbs = dynamic.breadcrumbs;
    }
    write_meta(base, meta);

    // MiniDump（含数据段，体积受控）；写失败不阻断 meta 落盘。
    const std::string dmpPath = base + ".dmp";
    HANDLE hFile = CreateFileA(dmpPath.c_str(), GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile != INVALID_HANDLE_VALUE) {
        if (!write_minidump_seh(hFile, ep))
            write_meta(base, meta);   // dmp 写失败留档：meta 在、dmp 缺，可据此区分
        CloseHandle(hFile);
    }
}

// VEH：先于任何 SEH 帧执行，不被内层 __except 绕过。
// 关键约束：**first-chance 一律 CONTINUE_SEARCH**——这里绝不能 EXECUTE_HANDLER，
// 那等于把故障就地消化，ASan/调试器/内层处理程序全都看不到（今晚报告全空的根因之一）。
// 取证（写 meta/dmp）失败也不改返回值，异常照原路继续走。
LONG CALLBACK veh_handler(EXCEPTION_POINTERS* ep)
{
    if (ep && ep->ExceptionRecord && fatal_code(ep->ExceptionRecord->ExceptionCode))
        capture_crash(ep);
    return EXCEPTION_CONTINUE_SEARCH;
}

// UEF：最后由系统调用的兜底通道（first-chance 已由 VEH 走过一次）。
// 这里返回 EXECUTE_HANDLER 的语义是「终止进程」，不是「吞掉异常继续跑」：
// 进程仍以原异常码退出（探针实测 0xC0000005），只是不再交给 WER。
LONG WINAPI uef_handler(EXCEPTION_POINTERS* ep)
{
    capture_crash(ep);
    return EXCEPTION_EXECUTE_HANDLER;
}
} // namespace

namespace plat {

void install_crash_handler(CrashMetaProvider provider, const std::string& crash_dir)
{
    if (g_installed.load(std::memory_order_acquire)) return;
    g_provider = std::move(provider);
    g_crash_dir = crash_dir;
    if (!g_crash_dir.empty() && g_crash_dir.back() != '/' && g_crash_dir.back() != '\\')
        g_crash_dir.push_back('/');

    // 先压制 GP 错误框 / 关键错误框，避免 WER 抢占。
    SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
    // ASan 运行时（`clang_rt.asan*`）在场时**整套让位**：两个通道都会把 ASan 的结论吃掉。
    //   * uef_handler 返回 EXCEPTION_EXECUTE_HANDLER → 故障就地消化，ASan 来不及打印；
    //   * veh_handler 在异常上下文里走 MiniDumpWriteDump，实测在 ASan 进程里挂死
    //     （dmp 恒 0 字节、进程永久僵住），连「崩在哪」都拿不到。
    // 让位后由 ASan 自己的处理器打印报告。未插桩的正式构建里 clang_rt.asan* 不存在，
    // 本分支不生效，行为与历史一致。
    const bool asan_present = GetModuleHandleA("clang_rt.asan_dynamic-x86_64.dll") != nullptr ||
                              GetModuleHandleA("clang_rt.asan_dbg_dynamic-x86_64.dll") != nullptr;
    if (!asan_present) {
        AddVectoredExceptionHandler(1, &veh_handler);
        SetUnhandledExceptionFilter(&uef_handler);
    }
    g_installed.store(true, std::memory_order_release);
}

} // namespace plat

#endif // _WIN32
