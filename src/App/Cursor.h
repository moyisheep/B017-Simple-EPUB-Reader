// Cursor.h —— 控件鼠标指针形状（系统光标，按形状缓存不重复创建）。
#pragma once

#include "../Widgets/Widgets.h"

namespace cursor {

enum class Shape { Arrow, Hand, IBeam };

void Set(widgets::Widget* w, Shape shape);

}  // namespace cursor
