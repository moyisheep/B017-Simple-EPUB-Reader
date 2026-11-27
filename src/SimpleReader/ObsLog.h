// ============================================================================
// ObsLog —— 分级可观测日志（可观测性批）
//
// 开关：环境变量 SR_DEBUG  0=关（默认，零文件 IO）/ 1=关键日志 / 2=全量（含面包屑
//       转储、渲染追踪）。级别进程内一次读取，未设置即 0。
// 落盘：日志目录由 set_log_dir() 注入（= 有效 SR_DATA_DIR/logs/）；未注入时回落
//       stderr。文件追加写并 flush，属构建产物，不入库。
//
// 不变量守卫：guard(ok, what) 失败时写关键日志 + 入面包屑，不静默崩溃、不 abort。
// ============================================================================
#pragma once

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <string>

#include "Breadcrumbs.h"

namespace obs {

inline int log_level()
{
    static const int s_level = [] {
        const char* v = std::getenv("SR_DEBUG");
        if (!v || !*v) return 0;
        if (v[0] == '2') return 2;
        if (v[0] == '1') return 1;
        return 0;
    }();
    return s_level;
}

namespace detail {
inline std::string& log_dir_ref()
{
    static std::string s_dir;
    return s_dir;
}
} // namespace detail

inline void set_log_dir(const std::string& dir)
{
    static std::mutex mtx;
    std::lock_guard<std::mutex> lk(mtx);
    detail::log_dir_ref() = dir;
}

inline void log(int level, const std::string& msg)
{
    if (level > log_level()) return;

    static std::mutex mtx;
    std::lock_guard<std::mutex> lk(mtx);

    std::ofstream f(detail::log_dir_ref() + "sr_obs.log", std::ios::app);
    if (f) {
        f << msg << "\n";
        f.flush();
    } else {
        std::fprintf(stderr, "%s\n", msg.c_str());
    }
}

// 不变量守卫：失败记关键日志 + 面包屑；返回 ok 供调用方提前回退。
inline bool guard(bool ok, const char* what)
{
    if (!ok) {
        log(1, std::string("invariant failed: ") + (what ? what : "?"));
        crumb("invariant", what ? what : "?");
    }
    return ok;
}

} // namespace obs
