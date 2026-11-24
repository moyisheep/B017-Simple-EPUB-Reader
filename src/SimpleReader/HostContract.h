#pragma once

// ============================================================================
// B2 宿主契约中间层（docs/wx-crossplatform-plan.md §1.4）
//
// 命令面自由函数集合 + 适配器注册接口，跨平台中性：本头不出现 HWND/RECT/
// WPARAM/LPARAM 等平台类型；异步回调载荷走 NotifyPayload.h 的 notify::Payload。
//
// 分层（方案 §1.2）：
//   命令层 cmds（COMMON）只调 host::* 自由函数，不直连任一平台宿主实现；
//   Win 适配器：RenderHost.cpp 在宿主创建时 set_contract 委托既有实现体；
//   Linux 适配器：wx_portable_host 在 create_host() 注册操作 g_host 的槽位；
//   未注册的槽位自由函数空转（查询类返回默认值），宿主能力可渐进接入。
//
// 本头 header-only：inline 函数内的静态实例在整份程序内共享一份（C++17
// inline 函数静态局部语义），无需配套 TU。
// ============================================================================

#include <functional>
#include <string>
#include <cstdint>

#include "NotifyPayload.h"

namespace host {

// 适配器槽位集合：各平台宿主在初始化时填注并经 set_contract 注册。
struct Contract {
    // ---- 命令面（Commands.cpp 直接依赖的 9 项） ----
    std::function<void()>          reload;
    std::function<void(float)>     font_size_step;
    std::function<void()>          font_size_reset;
    std::function<void(float)>     line_height_step;
    std::function<void()>          line_height_reset;
    std::function<void(float)>     doc_width_step;
    std::function<void()>          doc_width_reset;
    std::function<void(float)>     zoom_step;
    std::function<void()>          zoom_reset;

    // ---- 生命周期 / 导航 / 查询（B2 桩；标签实例层 API 随 B5 接入） ----
    std::function<void()>          destroy_host;
    std::function<void(int)>       goto_spine;
    std::function<bool()>          is_book_loaded;

    // ---- 异步完成回调（host → 壳；中性载荷）。worker 链路 B4 接线；
    //      B2 Linux 侧留空桩，Win 侧仍走既有投递层，不经本面转发。 ----
    std::function<void(const notify::Payload&)> on_book_parsed;
    std::function<void(const notify::Payload&)> on_book_load_error;
    std::function<void(const notify::Payload&)> on_cache_updated;
    std::function<void()>                       flush_pending_open;
};

// 进程内单份适配器（header-only 共享实例）。
inline Contract& contract_ref()
{
    static Contract c;
    return c;
}

// 注册宿主适配器（覆盖既有注册）。
inline void set_contract(Contract c) { contract_ref() = std::move(c); }

// ================= 命令面自由函数（槽位未注册时空转） =================

inline void reload()
{
    if (contract_ref().reload) contract_ref().reload();
}
inline void font_size_step(float delta)
{
    if (contract_ref().font_size_step) contract_ref().font_size_step(delta);
}
inline void font_size_reset()
{
    if (contract_ref().font_size_reset) contract_ref().font_size_reset();
}
inline void line_height_step(float delta)
{
    if (contract_ref().line_height_step) contract_ref().line_height_step(delta);
}
inline void line_height_reset()
{
    if (contract_ref().line_height_reset) contract_ref().line_height_reset();
}
inline void doc_width_step(float delta)
{
    if (contract_ref().doc_width_step) contract_ref().doc_width_step(delta);
}
inline void doc_width_reset()
{
    if (contract_ref().doc_width_reset) contract_ref().doc_width_reset();
}
inline void zoom_step(float delta)
{
    if (contract_ref().zoom_step) contract_ref().zoom_step(delta);
}
inline void zoom_reset()
{
    if (contract_ref().zoom_reset) contract_ref().zoom_reset();
}

// ================= 生命周期 / 导航 / 查询 =================

inline void destroy_host()
{
    if (contract_ref().destroy_host) contract_ref().destroy_host();
}
inline void goto_spine(int spine_id)
{
    if (contract_ref().goto_spine) contract_ref().goto_spine(spine_id);
}
inline bool is_book_loaded()
{
    const auto& f = contract_ref().is_book_loaded;
    return f ? f() : false;
}

// ================= 异步回调（中性载荷；B2 桩） =================

inline void on_book_parsed(const notify::Payload& p)
{
    if (contract_ref().on_book_parsed) contract_ref().on_book_parsed(p);
}
inline void on_book_load_error(const notify::Payload& p)
{
    if (contract_ref().on_book_load_error) contract_ref().on_book_load_error(p);
}
inline void on_cache_updated(const notify::Payload& p)
{
    if (contract_ref().on_cache_updated) contract_ref().on_cache_updated(p);
}
inline void flush_pending_open()
{
    if (contract_ref().flush_pending_open) contract_ref().flush_pending_open();
}

} // namespace host
