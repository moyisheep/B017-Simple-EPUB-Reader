// Menu.h —— SDL3 原生 UI 层的菜单数据模型（Menu / MenuItem / MenuBar）。
// SDL3 本身不提供原生菜单，自绘层（UiMenuBar）直接读这份模型绘制与命中。
#pragma once

#include "Types.h"

#include <list>
#include <string>
#include <vector>

namespace widgets {

class Menu;

enum MenuItemKind {
    kItemNormal = 0,
    kItemCheck = 1,
    kItemRadio = 2,
    kItemSeparator = 3,
};

class MenuItem {
public:
    MenuItem(Menu* parent, int id, const std::wstring& label, int kind = kItemNormal,
             Menu* submenu = nullptr);
    ~MenuItem();

    int id() const { return id_; }
    std::wstring label() const { return label_; }
    void set_label(const std::wstring& s) { label_ = s; }
    static std::wstring label_text(const std::wstring& text);
    bool is_separator() const { return separator_; }
    int kind() const { return kind_; }
    bool checkable() const { return kind_ == kItemCheck || kind_ == kItemRadio; }
    bool checked() const { return checked_; }
    void check(bool on = true);
    void enable(bool on = true) { enabled_ = on; }
    bool enabled() const { return enabled_; }
    Menu* submenu() const { return submenu_; }

private:
    Menu* menu_ = nullptr;
    int id_ = 0;
    std::wstring label_;
    int kind_ = kItemNormal;
    Menu* submenu_ = nullptr;
    bool checked_ = false;
    bool enabled_ = true;
    bool separator_ = false;
};

class Menu {
public:
    Menu() = default;
    ~Menu();

    MenuItem* append(int id, const std::wstring& label = std::wstring());
    MenuItem* append_check(int id, const std::wstring& label);
    MenuItem* append_radio(int id, const std::wstring& label);
    MenuItem* append_separator();
    MenuItem* append_submenu(Menu* submenu, const std::wstring& label);

    const std::list<MenuItem*>& items() const { return items_; }
    std::list<MenuItem*>& items() { return items_; }
    MenuItem* find(int id) const;
    void destroy(MenuItem* item);

private:
    std::list<MenuItem*> items_;
};

class MenuBar {
public:
    MenuBar() = default;
    ~MenuBar();

    bool append(Menu* menu, const std::wstring& title);
    Menu* get_menu(size_t i) const { return i < menus_.size() ? menus_[i].menu : nullptr; }
    std::wstring get_menu_label(size_t i) const { return i < menus_.size() ? menus_[i].label : std::wstring(); }
    size_t count() const { return menus_.size(); }

private:
    struct Entry { Menu* menu = nullptr; std::wstring label; };
    std::vector<Entry> menus_;
};

}  // namespace widgets
