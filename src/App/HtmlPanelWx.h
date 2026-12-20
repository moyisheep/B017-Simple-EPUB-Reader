#pragma once

// ============================================================
// HtmlPanelWx.h —— HtmlPanel 的 wxPanel 外壳（仅 app_wx 源集）
//
// 无头核心见 HtmlPanel.h（HtmlDocumentView）。本类只负责：
//   * Skia 离屏 RGBA → wxImage → DrawBitmap 落屏（复用 host_image 助手）
//   * 鼠标滚轮 + 垂直滚动条 → 核心 set_scroll_y
//   * 左键点击 → 核心 hit_test → on_link_click 回调
//   * 尺寸变化 → 核心 set_viewport → 重排 + 重绘
//   * 主题变化 → theme_vars_from_current() → 核心 set_theme_variables
// 本文件不进入测试目标（测试只链无头核心）。
// ============================================================

#include <wx/panel.h>
#include <wx/image.h>
#include <wx/bitmap.h>

#include <memory>
#include <string>

#include "HtmlPanel.h"

class wxScrollBar;
class wxTextCtrl;
class wxPaintEvent;
class wxSizeEvent;
class wxMouseEvent;
class wxCommandEvent;
class wxScrollEvent;
class wxKeyEvent;
class wxFocusEvent;
class UiScrollBar;

class HtmlPanel : public wxPanel {
public:
    using LinkClickHandler = htmlpanel::HtmlDocumentView::LinkClickHandler;

    HtmlPanel(wxWindow* parent, wxWindowID id = wxID_ANY,
              const wxPoint& pos = wxDefaultPosition,
              const wxSize& size = wxDefaultSize);

    // 设置展示页 HTML（UTF-8）。base_css 为主题变量之后的附加样式。
    // keep_scroll=true 时保留当前滚动位置（同页重刷，如设置页换主题）。
    void set_html(const std::string& html_utf8, const std::string& base_css = {},
                  bool keep_scroll = false);
    // 用当前主题 + 新 HTML 一次性重建（避免 refresh_theme + set_html 的两次全量重建）。
    void set_html_with_theme(const std::string& html_utf8, const std::string& base_css = {},
                             bool keep_scroll = false);
    // 注入主题变量并重绘（主题切换时由宿主调用）。
    void set_theme_variables(const htmlpanel::ThemeVars& vars);
    // 从 theme::current() 重新生成变量并重绘。
    void refresh_theme();
    // 链接点击回调（容器 on_anchor_click → 此处转发）。
    void on_link_click(LinkClickHandler handler);
    // 表单控件（checkbox/radio）值变化回调。
    void set_form_change_handler(std::function<void(const std::string&, bool)> handler);
    // 文本控件值变化回调（键入/粘贴/删除后触发；光标移动不触发）。
    void set_text_change_handler(std::function<void(const std::string&, const std::string&)> handler);

    // 滚动到指定视口像素偏移（clamp 到合法范围）。
    void scroll_to(int y);

    // ---- 正文鼠标选区（只读页：浮层内可选中、可复制）----
    // 开启后左键拖选正文，Ctrl+A 全选、Ctrl+C 复制；未拖动（单击）仍走链接命中。
    void set_text_selectable(bool on);
    bool select_all_text();
    std::string selected_text() const;

    // wxPanel 默认不作为键盘焦点承担者；显式接受焦点，点击后 CHAR/KEY_DOWN 才能到达。
    bool AcceptsFocus() const override { return true; }
    bool AcceptsFocusFromKeyboard() const override { return true; }

    htmlpanel::HtmlDocumentView& core() { return *core_; }

private:
    void on_paint(wxPaintEvent& event);
    void on_size(wxSizeEvent& event);
    void on_mouse_wheel(wxMouseEvent& event);
    // 拖选状态：按下起点 + 是否越过拖动阈值（未越过按单击处理）。
    bool   dragging_ = false;
    bool   drag_moved_ = false;
    wxPoint drag_origin_;
    void on_left_down(wxMouseEvent& event);
    void on_left_up(wxMouseEvent& event);
    void on_motion(wxMouseEvent& event);
    void on_leave_window(wxMouseEvent& event);
    void on_scroll(wxScrollEvent& event);
    // 键盘（面板自身聚焦时的后备路径）：CHAR_HOOK/CHAR 插入字符，KEY_DOWN 编辑/导航。
    void on_char_hook(wxKeyEvent& event);
    void on_char(wxKeyEvent& event);
    void on_key_down(wxKeyEvent& event);
    void clipboard_copy(bool cut);
    void clipboard_paste();

    // ---- 原生编辑控件：焦点落在文本控件时，把编辑面交给 wxTextCtrl ----
    // 通用 wxWindow 收不到原生 IME 提交（仅原生 EDIT 能承接），故以 wxTextCtrl
    // 叠放承接全部输入（含输入法），再把状态同步回无头核心；核心仍负责配置回调。
    void ensure_editor();
    void activate_editor();          // 定位/同步/显示并聚焦原生控件
    void deactivate_editor();        // 隐藏并交还焦点给面板
    void position_editor();          // 按核心焦点控件矩形重新叠放
    void restyle_editor();           // 主题变化时同步原生控件配色/字号
    void sync_editor_from_core();    // 核心状态 → 原生控件（不触发回写）
    void push_editor_to_core();      // 原生控件状态 → 核心
    void on_editor_edit(wxCommandEvent& event);   // TEXT/KEY_UP/LEFT_UP 统一回写
    void on_editor_key(wxKeyEvent& event);
    void on_editor_kill_focus(wxFocusEvent& event);

    void sync_scrollbar();
    void rebuild_bitmap();
    void sync_viewport();
    // 核心帧变化后的统一落屏（位图 + 滚动条 + 重绘）。
    void refresh_after_core_change();
    // 内滚动容器探测点：优先上次鼠标位置，越界时退化为内容列中部。
    wxPoint content_probe_point() const;
    int  capture_inner_pos() const;
    void restore_inner_pos(int pos);

    std::unique_ptr<htmlpanel::HtmlDocumentView> core_;
    wxBitmap frame_bitmap_;   // 缓存落屏位图（避免 on_paint 每次构造拷贝整帧）
    UiScrollBar* vscroll_ = nullptr;
    wxTextCtrl*  editor_ = nullptr;   // 焦点文本控件的原生编辑面（懒创建）
    bool editor_sync_guard_ = false;  // 程序性写入原生控件时抑制回写
    int scroll_y_ = 0;
    bool inner_mode_ = false; // 滚动条当前映射内滚动容器（否则映射整页外层滚动）
    htmlpanel::ThemeVars last_vars_{};
    bool has_last_vars_ = false;
};

// 从 theme::current() 生成 HtmlPanel 主题变量（app 侧桥接；测试不链此函数）。
htmlpanel::ThemeVars theme_vars_from_current();
