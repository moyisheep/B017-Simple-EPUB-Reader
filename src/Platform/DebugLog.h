#pragma once
// ---------------------------------------------------------------------------
// plat::debug_log：常驻调试日志（供排障期使用，非功能代码路径）
//
// 启用方式：环境变量 SR_DEBUG=1（无需重新编译；未设置时单次原子判定后直接
// 返回，零开销、零文件 IO）。
// 输出：追加写当前工作目录 sr_debug.log；文件不可写时回落 stderr。
// 日志文件属构建产物，不入库。
// ---------------------------------------------------------------------------
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <string>

namespace plat {
    inline void debug_log(const std::string& s)
    {
        static const bool s_on = [] {
            const char* v = std::getenv("SR_DEBUG");
            return v && *v;
        }();
        if (!s_on) return;

        static std::mutex s_mtx;
        std::lock_guard<std::mutex> lk(s_mtx);

        std::ofstream f("sr_debug.log", std::ios::app);
        if (f) { f << s << "\n"; f.flush(); }
        else std::fprintf(stderr, "%s\n", s.c_str());
    }
} // namespace plat
