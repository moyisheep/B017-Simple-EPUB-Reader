// Types.h —— SDL3 原生 UI 层：值类型（几何 / 颜色 / 字体 / 图像）。
//
// 本层是 App 层唯一依赖的 UI 基础设施：窗口与事件来自 SDL3（SDL_Window / SDL_Event），
// 绘制落在 SDL_Surface（软件光栅），文本走 FreeType。不再有任何 wx 命名的中间层。
#pragma once

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace widgets {

// UTF-8 ↔ wide（SDK 字符串统一 UTF-8；内部文本仍用 wchar_t，便于与既有排版代码互通）
std::wstring to_wide(const std::string& utf8);
std::wstring to_wide(const char* utf8, size_t n);
std::string to_utf8(const std::wstring& wide);
std::string to_utf8(const wchar_t* wide, size_t n);


// ---- 几何 ----
struct Point {
    int x = 0;
    int y = 0;
    Point() = default;
    Point(int px, int py) : x(px), y(py) {}
};

// 尺寸（x = 宽，y = 高）。
struct Size {
    union { int x = 0; int width; };
    union { int y = 0; int height; };
    Size() = default;
    Size(int w, int h) : x(w), y(h) {}
    bool operator==(const Size& o) const { return x == o.x && y == o.y; }
    bool operator!=(const Size& o) const { return !(*this == o); }
};

struct Rect {
    int x = 0;
    int y = 0;
    union { int w = 0; int width; };
    union { int h = 0; int height; };
    Rect() = default;
    Rect(int px, int py, int pw, int ph) : x(px), y(py), w(pw), h(ph) {}
    Rect(Point p, Size s) : x(p.x), y(p.y), w(s.x), h(s.y) {}

    int right() const { return x + w; }
    int bottom() const { return y + h; }
    Point top_left() const { return Point(x, y); }
    Point bottom_right() const { return Point(x + w, y + h); }
    Size size() const { return Size(w, h); }
    bool operator==(const Rect& o) const { return x == o.x && y == o.y && w == o.w && h == o.h; }
    bool operator!=(const Rect& o) const { return !(*this == o); }
    bool empty() const { return w <= 0 || h <= 0; }
    bool contains(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
    bool contains(Point p) const { return contains(p.x, p.y); }
    Rect inset(int dx, int dy) const { return Rect(x + dx, y + dy, w - dx * 2, h - dy * 2); }
    Rect Union(const Rect& o) const
    {
        if (empty()) return o;
        if (o.empty()) return *this;
        const int x0 = std::min(x, o.x), y0 = std::min(y, o.y);
        const int x1 = std::max(right(), o.right()), y1 = std::max(bottom(), o.bottom());
        return Rect(x0, y0, x1 - x0, y1 - y0);
    }
    Rect Inflate(int d) const { return inset(-d, -d); }
    Rect Intersect(const Rect& o) const
    {
        const int x0 = std::max(x, o.x), y0 = std::max(y, o.y);
        const int x1 = std::min(right(), o.right()), y1 = std::min(bottom(), o.bottom());
        if (x1 <= x0 || y1 <= y0) return Rect();
        return Rect(x0, y0, x1 - x0, y1 - y0);
    }
};

// ---- 颜色：SDL3 原生 SDL_Color ----
using Color = SDL_Color;

inline Color rgb(int r, int g, int b, int a = 255)
{
    return Color{static_cast<Uint8>(std::clamp(r, 0, 255)), static_cast<Uint8>(std::clamp(g, 0, 255)),
                 static_cast<Uint8>(std::clamp(b, 0, 255)), static_cast<Uint8>(std::clamp(a, 0, 255))};
}

// ---- 字体：px 绝对字号 + 1..1000 字重（比 wxFont 的布尔粗体多一档 550）----
struct Font {
    std::wstring face;   // 字体族（空 = 系统默认界面字体）
    int px = 12;         // 像素字号
    int weight = 400;    // 100..900
    bool italic = false;

    Font() = default;
    Font(int pixel, int wgt = 400) : px(pixel), weight(wgt) {}
    bool ok() const { return px > 0; }
};

// ---- 图像（RGBA8 直存）/ 位图（RGBA8 + 逻辑尺寸）----
class Image {
public:
    Image() = default;
    Image(int w, int h);
    Image(Image&&) noexcept = default;
    Image& operator=(Image&&) noexcept = default;
    Image(const Image&) = default;
    Image& operator=(const Image&) = default;

    bool ok() const { return w_ > 0 && h_ > 0 && !rgb_.empty(); }
    int width() const { return w_; }
    int height() const { return h_; }
    unsigned char* data() { return rgb_.data(); }
    const unsigned char* data() const { return rgb_.data(); }
    unsigned char* alpha() { return alpha_.empty() ? nullptr : alpha_.data(); }
    const unsigned char* alpha() const { return alpha_.empty() ? nullptr : alpha_.data(); }
    void ensure_alpha();
    bool save_png(const std::string& path) const;

private:
    int w_ = 0, h_ = 0;
    std::vector<unsigned char> rgb_;    // RGB24
    std::vector<unsigned char> alpha_;  // 可选
};

class Bitmap {
public:
    Bitmap() = default;
    explicit Bitmap(const Image& img);
    Bitmap(int w, int h);

    bool ok() const { return w_ > 0 && h_ > 0 && !px_.empty(); }
    int width() const { return w_; }
    int height() const { return h_; }
    unsigned char* rgba() { return px_.data(); }
    const unsigned char* rgba() const { return px_.data(); }
    Image to_image() const;

private:
    int w_ = 0, h_ = 0;
    std::vector<unsigned char> px_;  // RGBA8 straight
};

}  // namespace widgets
