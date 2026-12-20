// DiagChannel.h — 诊断命令通道（测试/取证专用，生产构建整段裁掉）。
//
// 为什么是命名管道而不是 localhost socket / 内存队列：
//   * 不开监听端口 —— 没有对外可达面，也不会触发 Windows 防火墙确认；
//   * 句柄 ACL 由内核按创建者身份限定，别的用户连不上（文件钩子谁都能写）；
//   * 管道名带 PID —— 多实例并行取证天然不撞名，而文件钩子撞名会让先注册者
//     永远吃掉文件（今天那串假结论的直接成因）；
//   * 内存队列只在同进程内可用，脚本/外部工具驱动不了，不满足取证需求；
//   * AF_UNIX 在本机 Windows SDK（19041/22621）没有 afunix.h，做不成唯一实现。
//
// 协议（UTF-8，行分隔，参数与返回体都是原样文本，不需要转义）：
//   请求：<id> <命令> <参数个数>\n<参数1>\n…<参数n>\n
//   成功：<id> ok <返回行数>\n<返回体原文>
//   失败：<id> err <单行可读原因>\n
// id 由客户端生成，仅用于把响应配对回请求（通道串行处理）；未知命令会附最接近的
// 命令名。失败一定有原因，不存在「静默 0 次循环」这条路径。
#pragma once

// 双重锁：源集只在 SIMPLEADER_ENABLE_TEST_HOOKS=ON 时登记本文件；同时文件内整段
// 由 SR_ENABLE_TEST_HOOKS 裁掉，误登记时也不会在二进制里留下管道名与命令名。
#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS

#include <functional>
#include <string>
#include <vector>

namespace diag {

// 一次命令的返回：ok=true 时 text 是返回体；ok=false 时 text 是可读原因。
struct Reply {
    bool ok = false;
    std::string text;

    static Reply success(std::string body);
    static Reply error(std::string reason);
};

using Handler = std::function<Reply(const std::vector<std::string>& args)>;

// 命令注册表：命令名带命名空间（如 `view.scroll`），一个通道挂多条命令。
// 重名不允许静默：add 返回 false 并记下两处注册点，finalize() 在启动末尾打印并 abort。
class Registry {
public:
    struct Entry {
        std::string name;
        Handler handler;
        std::string where;
    };

    bool add(const std::string& name, Handler handler, const char* where);
    bool has(const std::string& name) const;
    std::vector<std::string> names() const;
    const std::string& duplicate_error() const { return m_duplicate; }
    // 启动期断言：命令名有重名 → stderr 打印两处注册点后 abort（不留静默降级）。
    // log_dir 非空时同一行也追加到 <log_dir>/diag_startup_error.txt：app_wx 是 GUI 子系统，
    // 没有控制台时 stderr 会被丢掉，文件保证这条断言在无人值守脚本里也看得见。
    void finalize(const char* where, const char* log_dir) const;

    Reply invoke(const std::string& name, const std::vector<std::string>& args) const;

private:
    std::vector<Entry> m_entries;
    std::string m_duplicate;
};

Registry& registry();

// 单实例通道：命名管道服务线程 + UI 线程泵。
// 服务线程只做协议收发，命令一律回投到 UI 线程执行（处理器要碰 wx 控件）。
class Channel {
public:
    // 起服务线程。返回管道名（\\.\pipe\simplereader-diag-<pid>），失败返回空串。
    std::string start(const std::string& pipe_name);
    void stop();
    static std::string default_name();

    // 运行期闸门：非空时所有命令一律回这条可读原因（用于「构建含通道但
    // SR_ENABLE_TEST_HOOKS 未置 1」这种过去会静默失效的状态）。
    void set_gate(const std::string& reason);

    // UI 线程调用：取出待执行请求、执行、写回响应；返回本次执行的请求数。
    int pump(const Registry& commands);

private:
    std::string m_pipe;
    std::string m_gate;
};

Channel& channel();

} // namespace diag

#endif // SR_ENABLE_TEST_HOOKS
