// SdlCompatMenu.cpp —— wxMenu / wxMenuItem / wxMenuBar 数据模型。
#include "SdlCompatInternal.h"

// ---------------------------------------------------------------------------
// wxMenuItem
// ---------------------------------------------------------------------------
wxMenuItem::wxMenuItem(wxMenu* parentMenu, int id, const wxString& text,
                       const wxString& help, int kind, wxMenu* subMenu)
    : menu_(parentMenu), id_(id), label_(text), kind_(kind), submenu_(subMenu)
{
    (void)help;
    separator_ = (kind == wxITEM_SEPARATOR);
}

wxMenuItem::~wxMenuItem()
{
    if (submenu_) {
        delete submenu_;
        submenu_ = nullptr;
    }
}

wxString wxMenuItem::GetLabelText(const wxString& text)
{
    const std::wstring& s = text.wstr();
    std::wstring out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'&') {
            if (i + 1 < s.size() && s[i + 1] == L'&') {
                out.push_back(L'&');
                ++i;
            }
            // 单个 & 为助记符，去掉
        } else {
            out.push_back(s[i]);
        }
    }
    return wxString(out);
}

void wxMenuItem::Check(bool check)
{
    if (!IsCheckable()) return;
    if (kind_ == wxITEM_RADIO && check && menu_) {
        for (wxMenuItem* it : menu_->items_.items_) {
            if (it && it != this && it->kind_ == wxITEM_RADIO) it->checked_ = false;
        }
    }
    checked_ = check;
}

wxMenuItemList::compatibility_iterator wxMenuItem::GetNext() const
{
    if (!menu_) return wxMenuItemList::compatibility_iterator();
    auto& list = menu_->items_.items_;
    auto it = std::find(list.begin(), list.end(), this);
    if (it == list.end()) return wxMenuItemList::compatibility_iterator();
    ++it;
    if (it == list.end()) return wxMenuItemList::compatibility_iterator();
    return wxMenuItemList::compatibility_iterator(it, &list);
}

// ---------------------------------------------------------------------------
// wxMenu
// ---------------------------------------------------------------------------
wxMenu::wxMenu() {}

wxMenu::~wxMenu()
{
    for (wxMenuItem* it : items_.items_) delete it;
    items_.items_.clear();
}

wxMenuItem* wxMenu::AddItem(wxMenuItem* item)
{
    if (!item) return nullptr;
    items_.items_.push_back(item);
    return item;
}

wxMenuItem* wxMenu::Append(int id, const wxString& label, const wxString& help,
                           wxMenuItem** last)
{
    wxMenuItem* it = AddItem(new wxMenuItem(this, id, label, help, wxITEM_NORMAL, nullptr));
    if (last) *last = it;
    return it;
}

wxMenuItem* wxMenu::AppendCheckItem(int id, const wxString& label, const wxString& help)
{
    return AddItem(new wxMenuItem(this, id, label, help, wxITEM_CHECK, nullptr));
}

wxMenuItem* wxMenu::AppendRadioItem(int id, const wxString& label, const wxString& help)
{
    return AddItem(new wxMenuItem(this, id, label, help, wxITEM_RADIO, nullptr));
}

wxMenuItem* wxMenu::AppendSeparator()
{
    wxMenuItem* it = AddItem(new wxMenuItem(this, wxID_SEPARATOR, wxEmptyString,
                                            wxEmptyString, wxITEM_SEPARATOR, nullptr));
    return it;
}

wxMenuItem* wxMenu::AppendSubMenu(wxMenu* submenu, const wxString& label, const wxString& help)
{
    return AddItem(new wxMenuItem(this, wxID_ANY, label, help, wxITEM_NORMAL, submenu));
}

wxMenuItem* wxMenu::Append(wxMenuItem* item)
{
    if (item) item->menu_ = this;
    return AddItem(item);
}

void wxMenu::Destroy(wxMenuItem* item)
{
    if (!item) return;
    auto& v = items_.items_;
    auto it = std::find(v.begin(), v.end(), item);
    if (it != v.end()) v.erase(it);
    delete item;
}

// ---------------------------------------------------------------------------
// wxMenuBar
// ---------------------------------------------------------------------------
wxMenuBar::~wxMenuBar()
{
    for (auto& e : menus_) delete e.menu;
    menus_.clear();
}

bool wxMenuBar::Append(wxMenu* menu, const wxString& title)
{
    menus_.push_back(Entry{menu, title});
    return true;
}

wxString wxMenuBar::GetMenuLabelText(size_t i) const
{
    return wxMenuItem::GetLabelText(GetMenuLabel(i));
}

static wxMenuItem* find_item_in_menu(wxMenu* menu, int id)
{
    if (!menu) return nullptr;
    for (wxMenuItem* it : menu->items_.items_) {
        if (!it) continue;
        if (it->GetId() == id) return it;
        if (wxMenu* sub = it->GetSubMenu()) {
            if (wxMenuItem* hit = find_item_in_menu(sub, id)) return hit;
        }
    }
    return nullptr;
}

wxMenuItem* wxMenuBar::FindItem(int id, wxMenu** menu) const
{
    for (const auto& e : menus_) {
        if (!e.menu) continue;
        if (wxMenuItem* hit = find_item_in_menu(e.menu, id)) {
            if (menu) *menu = e.menu;
            return hit;
        }
    }
    return nullptr;
}
