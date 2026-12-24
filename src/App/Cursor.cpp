// Cursor.cpp —— 把控件指针变成系统光标（Hand/IBeam/Arrow）。
#include "Cursor.h"

#include <SDL3/SDL.h>

namespace cursor {

namespace {

SDL_Cursor* system_cursor(Shape shape)
{
    // 按形状缓存：每次 SDL_CreateSystemCursor 都要新建一个句柄，之前每次都漏一个。
    static SDL_Cursor* cached[3] = { nullptr, nullptr, nullptr };
    const int idx = static_cast<int>(shape);
    if (idx < 0 || idx >= 3) return nullptr;
    if (!cached[idx]) {
        SDL_SystemCursor sc = SDL_SYSTEM_CURSOR_DEFAULT;
        switch (shape) {
        case Shape::Hand:  sc = SDL_SYSTEM_CURSOR_POINTER; break;
        case Shape::IBeam: sc = SDL_SYSTEM_CURSOR_TEXT; break;
        case Shape::Arrow: break;
        }
        cached[idx] = SDL_CreateSystemCursor(sc);
    }
    return cached[idx];
}

}  // namespace

void Set(widgets::Widget* w, Shape shape)
{
    if (!w) return;
    SDL_Window* win = w->sdl_window();
    if (!win) return;
    if (SDL_Cursor* c = system_cursor(shape)) SDL_SetCursor(c);
}

}  // namespace cursor
