#pragma once

// B1 窗口基类共享头（依赖中立化）。
// 历史：本头无条件引入 Windows.h / windowsx.h / resource.h，是面板 TU 链路上
// Win32 头的传播源。现改为：中性共享声明（Constants.h / Tools.h）无条件包含；
// Win32 头（Windows.h / windowsx.h）仅在 _WIN32 下引入。
// 生命周期 / 可见性 / 坐标的抽象接口随面板 wx 迁移（B3/B5/B6）落地，本批只完成
// 头依赖中立化，既有 Windows 面板行为零变化。

#include "Constants.h"
#include "Tools.h"
#include "resource.h"

#ifdef _WIN32
#define NOMINMAX
#include <Windows.h>
#include <windowsx.h>
#endif
