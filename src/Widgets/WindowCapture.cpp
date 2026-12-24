// WindowCapture.cpp —— 顶层窗口取帧（PNG / RGB24），测试与取证钩子用。
#include "Detail.h"

#include <SDL3/SDL.h>

#include <cstring>
#include <vector>

namespace widgets {

bool dump_window_png(Widget* w, const std::string& utf8_path)
{
    if (!w || utf8_path.empty()) return false;
    Widget* t = w->top_level();
    if (!t) return false;
    detail::sdlui_paint_toplevels();
    std::vector<unsigned char> rgba;
    int pw = 0, ph = 0;
    if (!detail::grab_surface_rgba(detail::window_of(t), rgba, &pw, &ph)) return false;
    const size_t n = static_cast<size_t>(pw) * static_cast<size_t>(ph);
    Image img(pw, ph);
    for (size_t i = 0; i < n; ++i) {
        img.data()[i * 3 + 0] = rgba[i * 4 + 0];
        img.data()[i * 3 + 1] = rgba[i * 4 + 1];
        img.data()[i * 3 + 2] = rgba[i * 4 + 2];
    }
    return img.save_png(utf8_path);
}

bool capture_window_rgb(Widget* w, std::vector<unsigned char>& out, int* pw, int* ph)
{
    if (!w) return false;
    Widget* t = w->top_level();
    if (!t) return false;
    detail::sdlui_paint_toplevels();
    std::vector<unsigned char> rgba;
    int ww = 0, hh = 0;
    if (!detail::grab_surface_rgba(detail::window_of(t), rgba, &ww, &hh)) return false;
    const size_t n = static_cast<size_t>(ww) * static_cast<size_t>(hh);
    out.resize(n * 3);
    for (size_t i = 0; i < n; ++i) {
        out[i * 3 + 0] = rgba[i * 4 + 0];
        out[i * 3 + 1] = rgba[i * 4 + 1];
        out[i * 3 + 2] = rgba[i * 4 + 2];
    }
    if (pw) *pw = ww;
    if (ph) *ph = hh;
    return true;
}

}  // namespace widgets
