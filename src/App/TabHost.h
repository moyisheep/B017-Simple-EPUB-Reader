// TabHost.height —— 标签主机（替代 wxSimplebook 的页宿主）：只存标签标题与当前选中，
// 可见标签条由 TabStripView 自绘；页面切换由宿主自己按 selection 决定画哪一页。
#pragma once

#include <functional>
#include <string>
#include <vector>

class TabHost {
public:
    std::function<void(int)> on_select;

    int add_tab(const std::wstring& title)
    {
        titles_.push_back(title);
        if (sel_ < 0) sel_ = 0;
        return static_cast<int>(titles_.size()) - 1;
    }

    void set_tab_title(int i, const std::wstring& title)
    {
        if (i < 0 || i >= static_cast<int>(titles_.size())) return;
        titles_[static_cast<size_t>(i)] = title;
    }

    int tab_count() const { return static_cast<int>(titles_.size()); }

    int selection() const { return sel_; }

    void set_selection(int i)
    {
        if (i < 0 || i >= static_cast<int>(titles_.size())) return;
        if (sel_ == i) return;
        sel_ = i;
        if (on_select) on_select(i);
    }

    std::wstring title(int i) const
    {
        return (i >= 0 && i < static_cast<int>(titles_.size())) ? titles_[static_cast<size_t>(i)]
                                                                : std::wstring();
    }

    void clear()
    {
        titles_.clear();
        sel_ = -1;
    }

    void remove_tab(int i)
    {
        if (i < 0 || i >= static_cast<int>(titles_.size())) return;
        titles_.erase(titles_.begin() + i);
        if (sel_ >= static_cast<int>(titles_.size())) sel_ = static_cast<int>(titles_.size()) - 1;
    }

    const std::vector<std::wstring>& titles() const { return titles_; }

private:
    std::vector<std::wstring> titles_;
    int sel_ = -1;
};
