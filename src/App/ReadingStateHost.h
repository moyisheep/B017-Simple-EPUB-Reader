#pragma once

// ReadingStateHost.height —— 阅读状态根在宿主层的入口（App 内部使用）。
//
// 规则（SIMP-29）：
//   * 热路径只调 reading_state() 拿不可变快照，不读 g_cfg，也不自己存设置副本；
//   * 任何改动排版项的路径，改完 g_cfg 后必须调一次 reading_state_publish()，
//     由它算掩码并跑失效（清宽度缓存/清章高表/重排/重绘/重画主题）；
//   * 缓存键一律用 reading::layout_key()，禁止再手写字段清单。
//
// 实现在 HostSettings.cpp（设置逻辑单 TU，改设置只重编这一个文件）。

#include <string>

#include "../Render/ReadingState.h"

namespace ui_portable {

// 不可变快照（含 generation / changed / 三把指纹）。未发布前返回默认快照。
const reading::Snapshot& reading_state();

// 当前生效值（g_cfg 字段镜像，书内覆盖生效时即为该书的覆盖值）。
reading::ReadingValues reading_current_values();

// 把当前生效值推入状态根并跑失效路径；返回变更位（0 = 值没变，无需重建）。
reading::StateMask reading_state_publish();

// 显式失效路径：按掩码类别分别清缓存/重排/重绘。每条都写明「不清会怎样」。
void reading_state_invalidate(reading::StateMask changed);

// 设置改动落账：无覆盖 → 更新全局默认；有覆盖 → 写进当前书的覆盖项。
void reading_capture_edits();

// 命令面（字号/行距/版宽快捷键、排版开关命令）改完字段后的统一收尾：
// 落账 → 发布掩码 → 失效重排；值没变时也重画一帧（保持命令的可见反馈）。
void reading_state_commit_and_redraw();

// 当前书的书键（书籍 hash 十六进制串）；无书/无路径返回空串。
std::string reading_book_key();

// 应用书内覆盖层（开书/切书时调用）：把生效值写进 g_cfg 镜像并发布。
// 返回是否真的处于「本书使用自定义设置」。
bool reading_apply_book_layer();

// 面板「本书使用自定义设置」开关。
bool reading_book_custom();
void reading_set_book_custom(bool on);

} // namespace ui_portable
