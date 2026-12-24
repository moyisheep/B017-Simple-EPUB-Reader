// Menu.cpp —— SDL3 原生 UI 层菜单数据模型实现。
#include "Menu.h"

#include <algorithm>

namespace widgets {

MenuItem::MenuItem(Menu* parent, int id, const std::wstring& label, int kind, Menu* submenu)
    : menu_(parent), id_(id), label_(label), kind_(kind), submenu_(submenu)
{
    separator_ = (kind == kItemSeparator);
}

MenuItem::~MenuItem()
{
    if (submenu_) {
        delete submenu_;
        submenu_ = nullptr;
    }
}

std::wstring MenuItem::label_text(const std::wstring& text)
{
    std::wstring out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'&') {
            if (i + 1 < text.size() && text[i + 1] == L'&') { out.push_back(L'&'); ++i; }
        } else out.push_back(text[i]);
    }
    return out;
}

void MenuItem::check(bool on)
{
    if (!checkable()) return;
    if (kind_ == kItemRadio && on && menu_) {
        for (MenuItem* it : menu_->items())
            if (it && it != this && it->kind_ == kItemRadio) it->checked_ = false;
    }
    checked_ = on;
}

Menu::~Menu()
{
    for (MenuItem* it : items_) delete it;
    items_.clear();
}

MenuItem* Menu::append(int id, const std::wstring& label)
{
    auto* it = new MenuItem(this, id, label, kItemNormal, nullptr);
    items_.push_back(it);
    return it;
}

MenuItem* Menu::append_check(int id, const std::wstring& label)
{
    auto* it = new MenuItem(this, id, label, kItemCheck, nullptr);
    items_.push_back(it);
    return it;
}

MenuItem* Menu::append_radio(int id, const std::wstring& label)
{
    auto* it = new MenuItem(this, id, label, kItemRadio, nullptr);
    items_.push_back(it);
    return it;
}

MenuItem* Menu::append_separator()
{
    auto* it = new MenuItem(this, 0, std::wstring(), kItemSeparator, nullptr);
    items_.push_back(it);
    return it;
}

MenuItem* Menu::append_submenu(Menu* submenu, const std::wstring& label)
{
    auto* it = new MenuItem(this, 0, label, kItemNormal, submenu);
    items_.push_back(it);
    return it;
}

MenuItem* Menu::find(int id) const
{
    for (MenuItem* it : items_)
        if (it && it->id() == id) return it;
    return nullptr;
}

void Menu::destroy(MenuItem* item)
{
    auto it = std::find(items_.begin(), items_.end(), item);
    if (it != items_.end()) { items_.erase(it); delete item; }
}

MenuBar::~MenuBar()
{
    for (auto& e : menus_) delete e.menu;
    menus_.clear();
}

bool MenuBar::append(Menu* menu, const std::wstring& title)
{
    menus_.push_back(Entry{menu, title});
    return true;
}

}  // namespace widgets
