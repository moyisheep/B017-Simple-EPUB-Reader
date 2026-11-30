// ============================================================================
// CrashHandler —— 崩溃保全中性接口（可观测性批）
//
// 平台实现择一编入：Win32 = SetUnhandledExceptionFilter + MiniDumpWriteDump；
// Linux = SIGSEGV/SIGABRT 信号处理器 + backtrace 文本（无 minidump 等价物）。
// 本头文件零平台依赖，core/壳层只依赖此接口；Win32 命中全部隔离在 win32/ 后端。
// ============================================================================
#pragma once

#include <functional>
#include <string>
#include <vector>

namespace plat {

// 崩溃快照元数据。静态字段（版本/哈希/构建类型/构建时间/OS）由平台实现从编译
// 宏与系统 API 填充；动态字段（当前书格式/主题/分辨率/DPI/设置目录）由宿主经
// provider 回调在崩溃瞬间采集。
struct CrashMeta {
    std::string app_version;
    std::string git_hash;
    std::string build_type;
    std::string build_time;
    std::string os_version;

    std::string book_format;
    std::string theme;
    std::string resolution;
    std::string dpi;
    std::string settings_dir;

    std::string crash_thread;
    std::string fault_module;

    std::vector<std::string> breadcrumbs;
};

// 返回崩溃时刻动态快照；允许返回空字段（平台实现留空即可）。
using CrashMetaProvider = std::function<CrashMeta()>;

// 安装崩溃保全。crash_dir 为 UTF-8 目录（不存在由实现负责创建）；provider 可为空。
// 幂等：重复调用只保留首次注册的处理器。
void install_crash_handler(CrashMetaProvider provider, const std::string& crash_dir);

} // namespace plat
