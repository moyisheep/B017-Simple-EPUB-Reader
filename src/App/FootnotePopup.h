// FootnotePopup.h — epub:type 脚注浮层（wx 弹出窗口 + HtmlPanel 渲染）
//
// 内容由 footnote::note_html_by_id() 从当前 litehtml 文档序列化；本模块只负责
// 展示：点外自动消失（wxPopupTransientWindow 语义）、Esc 关闭、链接点击关闭。
#pragma once

#include <string>

namespace footnoteui {

// 在屏幕坐标 (x,y) 附近弹出脚注浮层；HTML 为空/无宿主窗口时返回 false。
bool show(const std::string& note_html_utf8, int screen_x, int screen_y);

// 关闭已有浮层（文档重建/换章前调用）。
void close();

// 浮层当前是否处于弹出状态。
bool visible();

} // namespace footnoteui
