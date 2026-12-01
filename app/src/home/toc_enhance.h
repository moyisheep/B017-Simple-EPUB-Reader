// TocEnhance.h — F15：目录面板运行时增强（百分比直达浮条 + 章节缩略图）。
//
// 不修改 E1 独占的 host_contract.cpp：宿主在 on_record_tick 周期调用
// ensure_toc_enhancements()，函数内部幂等安装浮条并惰性刷新缩略图。
#pragma once

namespace ui_portable {

// 幂等：首次调用在 g_host.toc 上安装百分比直达浮条；之后每次调用惰性生成
// 可见章节缩略图（有界 LRU 缓存）。g_host.toc 为空时直接返回。
void ensure_toc_enhancements();

} // namespace ui_portable
