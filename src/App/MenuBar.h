#pragma once

// ============================================================
// MenuBar.height —— 自绘菜单栏 + 主题化菜单弹层
//
// 数据源是壳层构建的 widgets::MenuBar / widgets::Menu 树：勾选与单选状态、最近书目
// 动态子菜单、快捷键右列全部沿用既有同步链路，本组件只负责把树画成跟随
// theme::current() 的顶栏与下拉。条目点击回调 on_command(id)。
// 弹层为非模态（点外关闭、Esc 关闭、键盘上下/左右/Enter 导航）。
// 颜色全部取主题 token；零平台专有 API。
// ============================================================

#include "../Widgets/Widgets.h"
#include "../Widgets/Menu.h"

#include <functional>
#include <string>
#include <vector>

class MenuPopup;

namespace uimenu {

// 助记符：标签里 "(&F)"/"&File" 的字母（大写 ASCII）；无则 0。
wchar_t mnemonic_of(const std::wstring& raw);

// 在 anchor 的 screenPos 处展开 menu。takeOwnership=true 时由弹层在关闭后
// 销毁 menu（右键菜单请用堆分配并传 true；主菜单树归 widgets::MenuBar 所有传 false）。
void popup(widgets::Widget* anchor, widgets::Menu* menu, const widgets::Point& screenPos,
           bool takeOwnership = false);

// 带条目回调的弹层：onPick 收到被点条目的 id（右键菜单等局部菜单用，不走全局命令口）。
void popup_with_handler(widgets::Widget* anchor, widgets::Menu* menu,
                        const widgets::Point& screenPos, std::function<void(int)> onPick,
                        bool takeOwnership = true);

// 关闭当前打开的弹层（如弹层的菜单树即将被重建/销毁时调用）。
void close_all();

// 菜单条目点击的全局出口（宿主装配：按命令 id 派发）。
void set_command_sink(std::function<void(int)> fn);

#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS
// 测试探针（仅取证构建）：把最深层弹层画到离屏位图并存 PNG。
bool save_probe(const char* utf8Path);
// 根弹层窗口本身（圆角/透明取证用）。
widgets::Widget* root_popup_window();
std::string live_state();      // 存活弹层一屏状态（含孤儿）
bool hover_root_row(int row);  // 对根弹层第 row 行按「悬停」处理
widgets::Rect last_switch_old();      // 上一次切换前的弹层矩形（屏幕坐标）
#endif

} // namespace uimenu

class MenuBar : public widgets::Widget {
public:
    explicit MenuBar(widgets::Widget* parent);

    // 语言切换重建 widgets::MenuBar 后重挂模型（标题、勾选态全部现读）。
    void SetModel(widgets::MenuBar* bar);
    // 打开 / 同索引再按关闭第 index 个顶级菜单。
    void ToggleMenu(int index);
    void OpenMenu(int index);
    void CloseMenu();
    bool MenuOpen() const { return m_popup != nullptr; }
    void FocusBar();

    // 屏幕坐标命中顶级标签（弹层展开时鼠标回移到顶栏用）；-1 未命中。
    int HitTest(const widgets::Point& screenPt) const;
    // Alt+助记键：返回该字母对应的顶级菜单索引；-1 未命中。
    int MnemonicIndex(wchar_t upper) const;

    // 弹层展开前回调（壳层注入 RefreshMenuChecks 与最近书目重建）。
    std::function<void(widgets::Menu*)> OnBeforeOpen;
    // 菜单条目点击：交给壳层派发命令。
    std::function<void(int)> on_command;
    // 顶栏聚焦时的功能键回交（F1-F12 等）。
    void SetGlobalKeySink(std::function<bool(const SDL_Event&)> fn) { m_globalKeySink = std::move(fn); }
    void ApplyTheme() { invalidate(); }

    // 助记符显隐（spec §13）：标签里的 "(&F)" 默认**不画**，只在按住 Alt、顶栏有焦点、
    // 或某个菜单已展开时显示，并在助记字母下画 1 DIP 下划线（Win10/11 惯例）。
    bool MnemonicVisible() const;
    void SetMnemonicVisibleForProbe(bool on);   // 探针强制打开（与真实路径同一段绘制）

    // 取证：顶栏几何与文案（DIP / 未缩放前的值）。
    std::string ProbeBar() const;

    void on_paint(widgets::Canvas& c) override;
    bool on_event(const SDL_Event& e) override;

private:
    struct Entry {
        std::wstring text;         // 常态文案（助记符已剥掉）
        std::wstring mnText;       // 助记态文案（"文件(F)"；无括号形式时与 text 同）
        int mnIndex = -1;          // mnText 里助记字母的字符下标（-1 = 无下划线）
        wchar_t mnemonic = 0;      // 大写 ASCII，0 表示无
        widgets::Rect rect;
    };

    void Rebuild();
    void SyncMnemonicVisual();
    void OnDown(const widgets::Point& p);
    void OnMotion(const widgets::Point& p);
    void OnLeave();
    void OnKey(const SDL_Event& e);
    void PopupClosed();

    widgets::MenuBar* m_bar = nullptr;
    std::vector<Entry> m_entries;
    int m_hover = -1;
    int m_open = -1;
    bool m_mnForced = false;
    bool m_mnShown = false;
    MenuPopup* m_popup = nullptr;
    std::function<bool(const SDL_Event&)> m_globalKeySink;
};
