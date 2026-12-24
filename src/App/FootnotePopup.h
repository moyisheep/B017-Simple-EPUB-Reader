// FootnotePopup.height — 脚注就地预览浮层（wx 弹出窗口 + HtmlPanel 渲染）
//
// 内容由 footnote::note_html_by_id() 从当前 litehtml 文档序列化；本模块只负责展示：
//   * 标题行 + 「跳转到注释原文」次要入口；
//   * 正文可滚动、可拖选、Ctrl+A/Ctrl+C 复制；
//   * Esc 关闭、点浮层外部关闭，关闭后焦点回到原处。
// 待并入 SIMP-17 的统一浮层骨架（遮罩/阴影/焦点陷阱会由骨架统一）。
#pragma once

#include <functional>
#include <string>

namespace footnoteui {

// 在屏幕坐标 (x,y) 附近弹出脚注浮层；HTML 为空/无宿主窗口时返回 false。
// jump_on 非空时显示「跳转到注释原文」入口，点击后先关闭浮层再回调（延后到事件循环，
// 避免在 litehtml 点击调用栈里重建文档）。
// parent_host：宿主窗口（wxWindow* 的不透明指针）。SDL 兼容层的 wxApp 没有登记
// 顶层窗口，不能靠 GetTopWindow()；传空时退回「当前焦点窗口」。
bool show(const std::string& note_html_utf8, int screen_x, int screen_y,
          std::function<void()> jump_on = {}, void* parent_host = nullptr);

// 关闭已有浮层（文档重建/换章前调用）。
void close();

// 浮层当前是否处于弹出状态。
bool visible();

// ---- 取证接口（测试钩子；无浮层时均返回 false）----

// 浮层内容离屏帧落 PNG（与屏幕同一帧，含选区高亮）。
bool popup_png(const std::string& utf8_path);
// 浮层窗口本身（同上：圆角/透明取证要顶层窗口表面）。
void* popup_window();
// 浮层内容文本（正文 + 标题行）。
bool popup_text(std::string& out);
// 全选浮层正文并返回选中文本。
bool popup_select_all(std::string& out);
// 在浮层客户区内拖选 (x1,y1)→(x2,y2)，返回选中文本。
bool popup_drag_select(int x1, int y1, int x2, int y2, std::string& out);
// 浮层内容高度（像素）与屏幕矩形（用于合成截图）。
bool popup_metrics(int& width, int& height, int& screen_x, int& screen_y);
// 浮层当前是否持有键盘焦点（关闭后焦点应回到原处）。
bool popup_has_focus();
// 模拟点击「跳转到注释原文」入口（走与真实点击相同的命中链路）。
bool popup_jump();

} // namespace footnoteui
