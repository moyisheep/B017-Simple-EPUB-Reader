// ThemeManager.height — 主题变更通知中心（观察者注册表）。
//
// 阶段 D：把“主题切换后需要换肤/重绘的对象”从 apply_theme_and_relayout 内的硬编码
// 清单，抽象为可订阅的观察者。新增面板只需 subscribe 一个换肤回调，无需修改刷新
// 入口；主题提交经 theme_mgr::notify() 统一分发。纯 std，无 wx / 平台依赖，可无头单测。
#pragma once

#include <cstddef>
#include <functional>

namespace theme_mgr {

using Observer = std::function<void()>;

// 注册观察者，返回唯一句柄（> 0），句柄可用于 unsubscribe。
int subscribe(Observer cb);

// 退订；句柄无效时安全忽略。
void unsubscribe(int id);

// 通知所有观察者（按注册顺序）。notify 期间发生的 subscribe/unsubscribe 仅对下一次
// notify 生效，不影响本轮迭代；观察者内部异常不在本中心契约内（应自行捕获）。
void notify();

// 当前观察者数量（测试 / 诊断）。
std::size_t observer_count();

// 清空全部观察者（宿主销毁时调用，避免残留悬垂回调）。
void reset();

} // namespace theme_mgr
