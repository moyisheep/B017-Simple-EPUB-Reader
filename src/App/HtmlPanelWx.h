#pragma once

// ============================================================
// HtmlPanelWx.height —— HtmlPanel 的 widgets 外壳（仅 app_wx 源集）
//
// 无头核心见 HtmlPanel.height（HtmlDocumentView）。本类只负责：
//   * 离屏 RGBA → widgets::Bitmap → Canvas::draw_bitmap 落屏
//   * 鼠标滚轮 + 垂直滚动条 → 核心 set_scroll_y
//   * 左键点击 → 核心 hit_test → on_link_click 回调
//   * 尺寸变化 → 核心 set_viewport → 重排 + 重绘
//   * 主题变化 → theme_vars_from_current() → 核心 set_theme_variables
// 本文件不进入测试目标（测试只链无头核心）。
// ============================================================

#include "../Widgets/Widgets.h"
#include "Draw.h"

#include <memory>
#include <string>

#include "HtmlPanel.h"

class ScrollBar;

class HtmlPanel : public widgets::Widget {
public:
    using LinkClickHandler = htmlpanel::HtmlDocumentView::LinkClickHandler;

    HtmlPanel(widgets::Widget* parent, widgets::Rect geom = widgets::Rect(0, 0, 0, 0));

    // 设置展示页 HTML（UTF-8）。base_css 为主题变量之后的附加样式。
    // keep_scroll=true 时保留当前滚动位置（同页重刷，如设置页换主题）。
    void set_html(const std::string& html_utf8, const std::string& base_css = {},
                  bool keep_scroll = false);
    // 用当前主题 + 新 HTML 一次性重建。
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
    void set_text_selectable(bool on);
    bool select_all_text();
    std::string selected_text() const;

    void on_paint(widgets::Canvas& c) override;
    bool on_event(const SDL_Event& e) override;

    htmlpanel::HtmlDocumentView& core() { return *core_; }

private:
    void on_size();
    void on_mouse_wheel(const SDL_Event& e);
    // 拖选状态：按下起点 + 是否越过拖动阈值（未越过按单击处理）。
    bool dragging_ = false;
    bool drag_moved_ = false;
    widgets::Point drag_origin_;
    void on_left_down(const widgets::Point& pt);
    void on_left_up(const widgets::Point& pt);
    void on_motion(const SDL_Event& e);
    void on_leave_window();
    void on_scroll(int position);
    // 键盘（面板自身聚焦时的后备路径）。
    void on_text_input(const SDL_Event& e);
    void on_key_down(const SDL_Event& e);
    void clipboard_copy(bool cut);
    void clipboard_paste();

    // ---- 原生编辑承接器：焦点落在文本控件时把编辑面交给 widgets::TextInput ----
    void ensure_editor();
    void activate_editor();
    void deactivate_editor();
    void position_editor();
    void restyle_editor();
    void sync_editor_from_core();
    void push_editor_to_core();
    bool on_editor_key(const SDL_Event& e);

    void sync_scrollbar();
    void rebuild_bitmap();
    void sync_viewport();
    void refresh_after_core_change();
    widgets::Point content_probe_point() const;
    int  capture_inner_pos() const;
    void restore_inner_pos(int pos);

    std::unique_ptr<htmlpanel::HtmlDocumentView> core_;
    widgets::Bitmap frame_bitmap_;
    ScrollBar* vscroll_ = nullptr;
    draw::TextSink* editor_ = nullptr;
    bool editor_sync_guard_ = false;
    int scroll_y_ = 0;
    bool inner_mode_ = false;
    htmlpanel::ThemeVars last_vars_{};
    bool has_last_vars_ = false;
};

// 从 theme::current() 生成 HtmlPanel 主题变量（app 侧桥接；测试不链此函数）。
htmlpanel::ThemeVars theme_vars_from_current();
