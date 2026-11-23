#pragma once
// ---------------------------------------------------------------------------
// sr_dbg：常驻调试日志（供排障期使用，非功能代码路径）
//
// 启用方式：环境变量 SR_DEBUG=1（与 VirtualDoc 的 VD_DEBUG 同一惯例，
// 无需重新编译；未设置时单次原子判定后直接返回，零开销、零文件 IO）。
// 输出：Windows 追加写 exe 同目录 sr_debug.log；Linux/其他写 stderr
// （保持双平台可用，不依赖 Windows API 部分全部走标准库）。
// 日志文件属构建产物，不入库。
// ---------------------------------------------------------------------------
#include <cstdio>
#include <fstream>
#include <mutex>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

inline void sr_dbg(const std::string& s)
{
    static const bool s_on = [] {
#ifdef _WIN32
        char b[8] = {};
        return GetEnvironmentVariableA("SR_DEBUG", b, sizeof(b)) > 0;
#else
        const char* v = getenv("SR_DEBUG");
        return v && *v;
#endif
    }();
    if (!s_on) return;

    static std::mutex s_mtx;
    std::lock_guard<std::mutex> lk(s_mtx);

#ifdef _WIN32
    char path[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    std::string fpath(path);
    const auto slash = fpath.find_last_of("\\/");
    std::ofstream f((slash != std::string::npos ? fpath.substr(0, slash + 1) : "")
                    + "sr_debug.log", std::ios::app);
    if (f) { f << s << "\n"; f.flush(); }
#else
    std::fprintf(stderr, "%s\n", s.c_str());
#endif
}
