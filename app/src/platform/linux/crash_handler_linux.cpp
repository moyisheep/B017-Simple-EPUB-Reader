// ============================================================================
// CrashHandlerLinux.cpp —— 崩溃保全 Linux 等效实现（平台层）
//
// SIGSEGV/SIGABRT/SIGILL/SIGBUS 信号处理器：采集 provider 动态快照 + backtrace 符号
// 帧，写入 crash_dir 下 *.meta.txt（无 Windows minidump 等价物，dump 通道留待后续）。
// 注意：信号处理器内调用 provider / C++ 流并非严格 async-signal-safe，当前为
// 初始等效占位；复杂堆状态崩溃下元数据可能不完整，E 清单登记加固项。
// ============================================================================
#if !defined(_WIN32)

#include "../crash_handler.h"

#include <signal.h>
#include <execinfo.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

plat::CrashMetaProvider g_provider;
std::string g_crash_dir;
bool g_installed = false;

std::string timestamp_file()
{
    time_t t = time(nullptr);
    tm tm{};
    localtime_r(&t, &tm);
    char buf[20];
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d-%02d%02d%02d",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec);
    return buf;
}

void write_meta(int signo, void* const* frames, int nframes)
{
    plat::CrashMeta meta = g_provider ? g_provider() : plat::CrashMeta{};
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
    meta.os_version = "Linux";
    meta.crash_thread = "signal " + std::to_string(signo);
    meta.fault_module = "n/a (backtrace below)";

    std::string path = g_crash_dir + "sr_crash_" + timestamp_file() + ".meta.txt";
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;

    auto w = [&](const std::string& s) { write(fd, s.c_str(), s.size()); };
    w("== SimpleReader crash meta ==\n");
    w("app_version: " + meta.app_version + "\n");
    w("git_hash: " + meta.git_hash + "\n");
    w("build_type: " + meta.build_type + "\n");
    w("build_time: " + meta.build_time + "\n");
    w("os_version: " + meta.os_version + "\n");
    w("book_format: " + meta.book_format + "\n");
    w("theme: " + meta.theme + "\n");
    w("resolution: " + meta.resolution + "\n");
    w("dpi: " + meta.dpi + "\n");
    w("settings_dir: " + meta.settings_dir + "\n");
    w("crash_thread: " + meta.crash_thread + "\n");
    w("fault_module: " + meta.fault_module + "\n");
    w("\n-- breadcrumbs (oldest -> newest) --\n");
    for (const auto& line : meta.breadcrumbs) w(line + "\n");

    w("\n-- backtrace --\n");
    char** syms = backtrace_symbols(frames, nframes);
    for (int i = 0; i < nframes; ++i) {
        std::string line = "  #" + std::to_string(i) + " ";
        if (syms && syms[i]) line += syms[i];
        line += "\n";
        w(line);
    }
    if (syms) free(syms);
    close(fd);
}

void handler(int signo, siginfo_t*, void*)
{
    void* frames[64];
    int n = backtrace(frames, 64);
    write_meta(signo, frames, n);
    // 恢复默认处置并重新抛信号，让 shell/调试器看到原始退出状态。
    signal(signo, SIG_DFL);
    raise(signo);
}

} // namespace

namespace plat {

void install_crash_handler(CrashMetaProvider provider, const std::string& crash_dir)
{
    if (g_installed) return;
    g_provider = std::move(provider);
    g_crash_dir = crash_dir;
    if (!g_crash_dir.empty() && g_crash_dir.back() != '/') g_crash_dir.push_back('/');
    mkdir(g_crash_dir.c_str(), 0755);

    struct sigaction sa{};
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sa.sa_sigaction = &handler;
    const int sigs[] = { SIGSEGV, SIGABRT, SIGILL, SIGBUS };
    for (int s : sigs) sigaction(s, &sa, nullptr);
    g_installed = true;
}

} // namespace plat

#endif // !_WIN32
