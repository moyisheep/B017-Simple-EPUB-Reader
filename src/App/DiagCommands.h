// DiagCommands.height — 诊断通道上的应用层命令注册入口（SIMP-31）。
//
// 迁移策略：文件钩子（TestHooks.cpp 里的 sr_test_*）先保留并行，常用命令逐条搬到
// 通道上；每条命令验证通过后删掉对应的文件钩子处理器。
#pragma once

#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS

#define DIAG_STRINGIFY_INNER(x) #x
#define DIAG_STRINGIFY(x) DIAG_STRINGIFY_INNER(x)
// 注册点（文件:行）：重名断言时直接打印两处位置，不需要人去猜是哪两条注册。
#define DIAG_SITE (__FILE__ ":" DIAG_STRINGIFY(__LINE__))

namespace diag {

// 注册本批十条命令（外加 diag.commands 自省）。重复调用是幂等的：
// Registry::add 会把重名记下来，finalize 在启动末尾断言失败。
void register_app_commands();

} // namespace diag

#endif // SR_ENABLE_TEST_HOOKS
