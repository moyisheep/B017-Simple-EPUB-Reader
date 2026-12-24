// TextInput.cpp —— SDL3 原生文本输入模型实现。
#include "TextInput.h"

#include <algorithm>

namespace widgets {

TextInput::TextInput(Widget* parent, Rect geom, uint32_t flags) : Widget(parent, geom, flags) {}

void TextInput::clamp_caret()
{
    const long n = static_cast<long>(value_.size());
    caret_ = std::clamp(caret_, 0L, n);
    anchor_ = std::clamp(anchor_, 0L, n);
}

void TextInput::notify_change()
{
    if (guard_) return;
    if (on_change) on_change();
}

void TextInput::set_value(const std::wstring& v)
{
    guard_ = true;
    value_ = v;
    caret_ = static_cast<long>(value_.size());
    anchor_ = caret_;
    preedit_.clear();
    preedit_caret_ = 0;
    guard_ = false;
}

void TextInput::erase_selection()
{
    const long a = sel_from();
    const long b = sel_to();
    if (a == b) return;
    value_.erase(static_cast<size_t>(a), static_cast<size_t>(b - a));
    caret_ = a;
    anchor_ = a;
}

void TextInput::insert_text(const std::wstring& s)
{
    if (s.empty()) return;
    erase_selection();
    value_.insert(static_cast<size_t>(caret_), s);
    caret_ += static_cast<long>(s.size());
    anchor_ = caret_;
    preedit_.clear();
    preedit_caret_ = 0;
    notify_change();
}

void TextInput::set_insertion(long pos)
{
    caret_ = pos;
    anchor_ = pos;
    clamp_caret();
}

void TextInput::set_selection(long from, long to)
{
    anchor_ = from;
    caret_ = to;
    clamp_caret();
}

void TextInput::select_all()
{
    anchor_ = 0;
    caret_ = static_cast<long>(value_.size());
}

void TextInput::on_focus(bool got)
{
    SDL_Window* w = sdl_window();
    if (!w) return;
    if (got) SDL_StartTextInput(w);
    else {
        SDL_StopTextInput(w);
        preedit_.clear();
        preedit_caret_ = 0;
    }
}

bool TextInput::on_event(const SDL_Event& e)
{
    if (on_key && on_key(e)) return true;

    switch (e.type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        set_focus();
        return true;

    case SDL_EVENT_TEXT_INPUT: {
        const std::wstring s = to_wide(e.text.text ? e.text.text : "");
        if (s.empty()) return false;
        insert_text(s);
        return true;
    }
    case SDL_EVENT_TEXT_EDITING: {
        preedit_ = to_wide(e.edit.text ? e.edit.text : "");
        preedit_caret_ = 0;
        const long n = static_cast<long>(preedit_.size());
        long b = e.edit.start;   // SDL 给的是组字串内的光标字节偏移
        if (b < 0) b = 0;
        if (b > n) b = n;
        preedit_caret_ = b;
        return true;
    }
    case SDL_EVENT_KEY_DOWN: {
        const SDL_Keymod mod = e.key.mod;
        const bool ctrl = (mod & SDL_KMOD_CTRL) != 0;
        const bool shift = (mod & SDL_KMOD_SHIFT) != 0;

        if (ctrl) {
            switch (e.key.key) {
            case SDLK_A: select_all(); return true;
            case SDLK_C: {
                if (SDL_Window* w = sdl_window()) {
                    if (has_selection()) {
                        const std::wstring sub = value_.substr(static_cast<size_t>(sel_from()),
                                                               static_cast<size_t>(sel_to() - sel_from()));
                        SDL_SetClipboardText(to_utf8(sub).c_str());
                    }
                }
                return true;
            }
            case SDLK_X: {
                if (has_selection()) {
                    if (SDL_Window* w = sdl_window())
                        SDL_SetClipboardText(to_utf8(value_.substr(static_cast<size_t>(sel_from()),
                                                                     static_cast<size_t>(sel_to() - sel_from()))).c_str());
                    erase_selection();
                    notify_change();
                }
                return true;
            }
            case SDLK_V: {
                if (SDL_Window* w = sdl_window()) {
                    if (char* txt = SDL_GetClipboardText()) {
                        const std::wstring s = to_wide(txt);
                        SDL_free(txt);
                        insert_text(s);
                    }
                }
                return true;
            }
            default: break;
            }
        }

        const long n = static_cast<long>(value_.size());
        switch (e.key.key) {
        case SDLK_BACKSPACE:
            if (!has_selection() && caret_ > 0) { anchor_ = caret_ - 1; }
            if (has_selection()) { erase_selection(); notify_change(); }
            return true;
        case SDLK_DELETE:
            if (!has_selection() && caret_ < n) { anchor_ = caret_ + 1; }
            if (has_selection()) { erase_selection(); notify_change(); }
            return true;
        case SDLK_LEFT:
            if (has_selection() && !shift) { caret_ = sel_from(); anchor_ = caret_; }
            else { caret_ = std::max(0L, caret_ - 1); if (!shift) anchor_ = caret_; }
            return true;
        case SDLK_RIGHT:
            if (has_selection() && !shift) { caret_ = sel_to(); anchor_ = caret_; }
            else { caret_ = std::min(n, caret_ + 1); if (!shift) anchor_ = caret_; }
            return true;
        case SDLK_HOME:
            caret_ = 0;
            if (!shift) anchor_ = caret_;
            return true;
        case SDLK_END:
            caret_ = n;
            if (!shift) anchor_ = caret_;
            return true;
        case SDLK_RETURN:
        case SDLK_RETURN2:
        case SDLK_KP_ENTER:
            if (on_submit) on_submit();
            return true;
        default:
            return false;
        }
    }
    default:
        return false;
    }
}

}  // namespace widgets
