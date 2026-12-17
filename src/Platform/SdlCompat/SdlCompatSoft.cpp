// SdlCompatSoft.cpp —— 软件画布实现（替代 SkCanvas）。直 alpha source-over 光栅。
#include "SdlCompatSoft.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {
inline int div255(int x) { return (x + 128 + ((x + 128) >> 8)) >> 8; }
inline int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

// 圆角矩形内判定（物理坐标）。
inline bool insideRRect(double px, double py, double x, double y, double w, double h, double rad) {
    if (px < x || px >= x + w || py < y || py >= y + h) return false;
    if (rad <= 0) return true;
    double cx, cy;
    if (px < x + rad && py < y + rad) { cx = x + rad; cy = y + rad; }
    else if (px >= x + w - rad && py < y + rad) { cx = x + w - rad; cy = y + rad; }
    else if (px >= x + w - rad && py >= y + h - rad) { cx = x + w - rad; cy = y + h - rad; }
    else if (px < x + rad && py >= y + h - rad) { cx = x + rad; cy = y + h - rad; }
    else return true;
    const double dx = px - cx, dy = py - cy;
    return dx * dx + dy * dy <= rad * rad;
}
} // namespace

SrSoftCanvas::SrSoftCanvas(int w, int h) { resize(w, h); }

void SrSoftCanvas::resize(int w, int h) {
    w_ = std::max(1, w); h_ = std::max(1, h);
    px_.assign(static_cast<size_t>(w_) * h_ * 4, 0);
    scale_ = 1.0; tx_ = ty_ = 0.0;
    cx0_ = cy0_ = 0; cx1_ = w_; cy1_ = h_;
    stack_.clear();
}

void SrSoftCanvas::save() { stack_.push_back(State{scale_, tx_, ty_, cx0_, cy0_, cx1_, cy1_}); }
void SrSoftCanvas::restore() {
    if (stack_.empty()) return;
    State s = stack_.back(); stack_.pop_back();
    scale_ = s.scale; tx_ = s.tx; ty_ = s.ty;
    cx0_ = s.cx0; cy0_ = s.cy0; cx1_ = s.cx1; cy1_ = s.cy1;
}
void SrSoftCanvas::translate(double dx, double dy) { tx_ += dx * scale_; ty_ += dy * scale_; }
void SrSoftCanvas::scale(double s) { scale_ *= s; }
void SrSoftCanvas::setMatrixIdentity() { scale_ = 1.0; tx_ = ty_ = 0.0; }
void SrSoftCanvas::clipRect(double x, double y, double w, double h) {
    const int x0 = static_cast<int>(std::floor(mapX(x)));
    const int y0 = static_cast<int>(std::floor(mapY(y)));
    const int x1 = static_cast<int>(std::ceil(mapX(x + w)));
    const int y1 = static_cast<int>(std::ceil(mapY(y + h)));
    cx0_ = std::max(cx0_, x0); cy0_ = std::max(cy0_, y0);
    cx1_ = std::min(cx1_, x1); cy1_ = std::min(cy1_, y1);
}

void SrSoftCanvas::blend(int x, int y, SrRGBA c, int a) {
    if (x < cx0_ || x >= cx1_ || y < cy0_ || y >= cy1_ || a <= 0) return;
    if (x < 0 || x >= w_ || y < 0 || y >= h_) return;
    std::uint8_t* p = px_.data() + (static_cast<size_t>(y) * w_ + x) * 4;
    if (a >= 255) { p[0] = c.r; p[1] = c.g; p[2] = c.b; p[3] = 255; return; }
    const int inv = 255 - a;
    p[0] = static_cast<std::uint8_t>(div255(c.r * a + p[0] * inv));
    p[1] = static_cast<std::uint8_t>(div255(c.g * a + p[1] * inv));
    p[2] = static_cast<std::uint8_t>(div255(c.b * a + p[2] * inv));
    p[3] = static_cast<std::uint8_t>(div255(a * 255 + p[3] * inv));
}

void SrSoftCanvas::fillRectPhys(int x0, int y0, int x1, int y1, SrRGBA c) {
    x0 = clampi(x0, cx0_, cx1_); x1 = clampi(x1, cx0_, cx1_);
    y0 = clampi(y0, cy0_, cy1_); y1 = clampi(y1, cy0_, cy1_);
    x0 = std::max(0, x0); y0 = std::max(0, y0);
    x1 = std::min(w_, x1); y1 = std::min(h_, y1);
    if (x0 >= x1 || y0 >= y1) return;
    const int a = c.a;
    if (a >= 255) {
        // 不透明纯色：填首行（32 位整写）+ memcpy 复制到其余行，避免逐像素四字节写。
        const int run = x1 - x0;
        std::uint8_t* row0 = px_.data() + (static_cast<size_t>(y0) * w_ + x0) * 4;
        const std::uint32_t p32 = static_cast<std::uint32_t>(c.r) |
                                (static_cast<std::uint32_t>(c.g) << 8) |
                                (static_cast<std::uint32_t>(c.b) << 16) |
                                (0xFFu << 24);
        std::uint32_t* r32 = reinterpret_cast<std::uint32_t*>(row0);
        for (int x = 0; x < run; ++x) r32[x] = p32;
        const size_t rowBytes = static_cast<size_t>(run) * 4;
        for (int y = y0 + 1; y < y1; ++y)
            std::memcpy(px_.data() + (static_cast<size_t>(y) * w_ + x0) * 4, row0, rowBytes);
    } else {
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x) blend(x, y, c, a);
    }
}

void SrSoftCanvas::drawPaint(SrRGBA c) { fillRectPhys(cx0_, cy0_, cx1_, cy1_, c); }

void SrSoftCanvas::fillRect(double x, double y, double w, double h, SrRGBA c) {
    fillRectPhys(static_cast<int>(std::lround(mapX(x))), static_cast<int>(std::lround(mapY(y))),
                 static_cast<int>(std::lround(mapX(x + w))), static_cast<int>(std::lround(mapY(y + h))), c);
}

void SrSoftCanvas::strokeRect(double x, double y, double w, double h, double width, SrRGBA c) {
    const double pw = std::max(1.0, width) * scale_;
    const double x0 = mapX(x), y0 = mapY(y), x1 = mapX(x + w), y1 = mapY(y + h);
    fillRectPhys(static_cast<int>(x0), static_cast<int>(y0), static_cast<int>(x1), static_cast<int>(y0 + pw), c);
    fillRectPhys(static_cast<int>(x0), static_cast<int>(y1 - pw), static_cast<int>(x1), static_cast<int>(y1), c);
    fillRectPhys(static_cast<int>(x0), static_cast<int>(y0), static_cast<int>(x0 + pw), static_cast<int>(y1), c);
    fillRectPhys(static_cast<int>(x1 - pw), static_cast<int>(y0), static_cast<int>(x1), static_cast<int>(y1), c);
}

void SrSoftCanvas::fillRRect(double x, double y, double w, double h, double rad, SrRGBA c) {
    const double x0 = mapX(x), y0 = mapY(y), x1 = mapX(x + w), y1 = mapY(y + h);
    const double r = rad * scale_;
    const int bx0 = clampi(static_cast<int>(std::floor(x0)), cx0_, cx1_);
    const int bx1 = clampi(static_cast<int>(std::ceil(x1)), cx0_, cx1_);
    const int by0 = clampi(static_cast<int>(std::floor(y0)), cy0_, cy1_);
    const int by1 = clampi(static_cast<int>(std::ceil(y1)), cy0_, cy1_);
    for (int py = by0; py < by1; ++py) {
        for (int px = bx0; px < bx1; ++px) {
            if (insideRRect(px + 0.5, py + 0.5, x0, y0, x1 - x0, y1 - y0, r))
                blend(px, py, c, c.a);
        }
    }
}

void SrSoftCanvas::strokeRRect(double x, double y, double w, double h, double rad, double width, SrRGBA c) {
    const double x0 = mapX(x), y0 = mapY(y), x1 = mapX(x + w), y1 = mapY(y + h);
    const double r = rad * scale_;
    const double pw = std::max(1.0, width) * scale_;
    const int bx0 = clampi(static_cast<int>(std::floor(x0)), cx0_, cx1_);
    const int bx1 = clampi(static_cast<int>(std::ceil(x1)), cx0_, cx1_);
    const int by0 = clampi(static_cast<int>(std::floor(y0)), cy0_, cy1_);
    const int by1 = clampi(static_cast<int>(std::ceil(y1)), cy0_, cy1_);
    for (int py = by0; py < by1; ++py) {
        for (int px = bx0; px < bx1; ++px) {
            const bool outer = insideRRect(px + 0.5, py + 0.5, x0, y0, x1 - x0, y1 - y0, r);
            const bool inner = insideRRect(px + 0.5, py + 0.5, x0 + pw, y0 + pw,
                                           (x1 - x0) - 2 * pw, (y1 - y0) - 2 * pw, std::max(0.0, r - pw));
            if (outer && !inner) blend(px, py, c, c.a);
        }
    }
}

void SrSoftCanvas::line(double x1, double y1, double x2, double y2, double width, SrRGBA c) {
    const double ax = mapX(x1), ay = mapY(y1), bx = mapX(x2), by = mapY(y2);
    const double half = std::max(0.5, width * scale_ * 0.5);
    const int bx0 = clampi(static_cast<int>(std::floor(std::min(ax, bx) - half)), cx0_, cx1_);
    const int bx1 = clampi(static_cast<int>(std::ceil(std::max(ax, bx) + half)), cx0_, cx1_);
    const int by0 = clampi(static_cast<int>(std::floor(std::min(ay, by) - half)), cy0_, cy1_);
    const int by1 = clampi(static_cast<int>(std::ceil(std::max(ay, by) + half)), cy0_, cy1_);
    const double dx = bx - ax, dy = by - ay;
    const double len2 = dx * dx + dy * dy;
    for (int py = by0; py < by1; ++py) {
        for (int px = bx0; px < bx1; ++px) {
            const double cx = px + 0.5, cy = py + 0.5;
            double t = len2 > 0 ? ((cx - ax) * dx + (cy - ay) * dy) / len2 : 0.0;
            t = std::clamp(t, 0.0, 1.0);
            const double ddx = cx - (ax + t * dx), ddy = cy - (ay + t * dy);
            const double dist = std::sqrt(ddx * ddx + ddy * ddy);
            if (dist <= half) blend(px, py, c, c.a);
            else if (dist < half + 1.0) blend(px, py, c, static_cast<int>(c.a * (half + 1.0 - dist)));
        }
    }
}

void SrSoftCanvas::fillCircle(double cx, double cy, double r, SrRGBA c) {
    const double pcx = mapX(cx), pcy = mapY(cy), pr = r * scale_;
    const int bx0 = clampi(static_cast<int>(std::floor(pcx - pr)), cx0_, cx1_);
    const int bx1 = clampi(static_cast<int>(std::ceil(pcx + pr)), cx0_, cx1_);
    const int by0 = clampi(static_cast<int>(std::floor(pcy - pr)), cy0_, cy1_);
    const int by1 = clampi(static_cast<int>(std::ceil(pcy + pr)), cy0_, cy1_);
    for (int py = by0; py < by1; ++py) {
        for (int px = bx0; px < bx1; ++px) {
            const double dx = px + 0.5 - pcx, dy = py + 0.5 - pcy;
            const double dist = std::sqrt(dx * dx + dy * dy);
            if (dist <= pr) blend(px, py, c, c.a);
            else if (dist < pr + 1.0) blend(px, py, c, static_cast<int>(c.a * (pr + 1.0 - dist)));
        }
    }
}

void SrSoftCanvas::strokeCircle(double cx, double cy, double r, double width, SrRGBA c) {
    const double pcx = mapX(cx), pcy = mapY(cy), pr = r * scale_;
    const double half = std::max(0.5, width * scale_ * 0.5);
    const int bx0 = clampi(static_cast<int>(std::floor(pcx - pr - half)), cx0_, cx1_);
    const int bx1 = clampi(static_cast<int>(std::ceil(pcx + pr + half)), cx0_, cx1_);
    const int by0 = clampi(static_cast<int>(std::floor(pcy - pr - half)), cy0_, cy1_);
    const int by1 = clampi(static_cast<int>(std::ceil(pcy + pr + half)), cy0_, cy1_);
    for (int py = by0; py < by1; ++py) {
        for (int px = bx0; px < bx1; ++px) {
            const double dx = px + 0.5 - pcx, dy = py + 0.5 - pcy;
            const double dist = std::sqrt(dx * dx + dy * dy);
            const double band = std::abs(dist - pr);
            if (band <= half) blend(px, py, c, c.a);
            else if (band < half + 1.0) blend(px, py, c, static_cast<int>(c.a * (half + 1.0 - band)));
        }
    }
}

void SrSoftCanvas::fillOval(double x, double y, double w, double h, SrRGBA c) {
    const double x0 = mapX(x), y0 = mapY(y), x1 = mapX(x + w), y1 = mapY(y + h);
    const double rx = (x1 - x0) / 2, ry = (y1 - y0) / 2;
    const double pcx = (x0 + x1) / 2, pcy = (y0 + y1) / 2;
    if (rx <= 0 || ry <= 0) return;
    const int bx0 = clampi(static_cast<int>(std::floor(x0)), cx0_, cx1_);
    const int bx1 = clampi(static_cast<int>(std::ceil(x1)), cx0_, cx1_);
    const int by0 = clampi(static_cast<int>(std::floor(y0)), cy0_, cy1_);
    const int by1 = clampi(static_cast<int>(std::ceil(y1)), cy0_, cy1_);
    for (int py = by0; py < by1; ++py) {
        for (int px = bx0; px < bx1; ++px) {
            const double nx = (px + 0.5 - pcx) / rx, ny = (py + 0.5 - pcy) / ry;
            const double d = nx * nx + ny * ny;
            if (d <= 1.0) blend(px, py, c, c.a);
        }
    }
}

void SrSoftCanvas::strokeOval(double x, double y, double w, double h, double width, SrRGBA c) {
    // 外椭圆填充 − 内椭圆（简化：按归一化距离带）。
    const double x0 = mapX(x), y0 = mapY(y), x1 = mapX(x + w), y1 = mapY(y + h);
    const double rx = (x1 - x0) / 2, ry = (y1 - y0) / 2;
    const double pcx = (x0 + x1) / 2, pcy = (y0 + y1) / 2;
    const double pw = std::max(1.0, width) * scale_;
    if (rx <= 0 || ry <= 0) return;
    const int bx0 = clampi(static_cast<int>(std::floor(x0)), cx0_, cx1_);
    const int bx1 = clampi(static_cast<int>(std::ceil(x1)), cx0_, cx1_);
    const int by0 = clampi(static_cast<int>(std::floor(y0)), cy0_, cy1_);
    const int by1 = clampi(static_cast<int>(std::ceil(y1)), cy0_, cy1_);
    const double irx = std::max(0.0, rx - pw), iry = std::max(0.0, ry - pw);
    for (int py = by0; py < by1; ++py) {
        for (int px = bx0; px < bx1; ++px) {
            const double dx = px + 0.5 - pcx, dy = py + 0.5 - pcy;
            const double od = (dx / rx) * (dx / rx) + (dy / ry) * (dy / ry);
            const double id = irx > 0 && iry > 0 ? (dx / irx) * (dx / irx) + (dy / iry) * (dy / iry) : 1e9;
            if (od <= 1.0 && id > 1.0) blend(px, py, c, c.a);
        }
    }
}

void SrSoftCanvas::fillPolygon(const double* xs, const double* ys, int n, SrRGBA c) {
    if (n < 3) return;
    std::vector<double> px(n), py(n);
    double ymin = 1e18, ymax = -1e18;
    for (int i = 0; i < n; ++i) {
        px[i] = mapX(xs[i]); py[i] = mapY(ys[i]);
        ymin = std::min(ymin, py[i]); ymax = std::max(ymax, py[i]);
    }
    const int y0 = clampi(static_cast<int>(std::floor(ymin)), cy0_, cy1_);
    const int y1 = clampi(static_cast<int>(std::ceil(ymax)), cy0_, cy1_);
    std::vector<double> xints;
    for (int y = y0; y < y1; ++y) {
        const double sy = y + 0.5;
        xints.clear();
        for (int i = 0; i < n; ++i) {
            const int j = (i + 1) % n;
            const double ay = py[i], by = py[j];
            if ((ay <= sy && by > sy) || (by <= sy && ay > sy)) {
                const double t = (sy - ay) / (by - ay);
                xints.push_back(px[i] + t * (px[j] - px[i]));
            }
        }
        std::sort(xints.begin(), xints.end());
        for (size_t k = 0; k + 1 < xints.size(); k += 2) {
            const int xa = clampi(static_cast<int>(std::ceil(xints[k])), cx0_, cx1_);
            const int xb = clampi(static_cast<int>(std::floor(xints[k + 1])), cx0_, cx1_);
            for (int x = std::max(0, xa); x < std::min(w_, xb); ++x) blend(x, y, c, c.a);
        }
    }
}

void SrSoftCanvas::strokePolygon(const double* xs, const double* ys, int n, double width, SrRGBA c) {
    if (n < 2) return;
    for (int i = 0; i < n; ++i) {
        const int j = (i + 1) % n;
        line(xs[i], ys[i], xs[j], ys[j], width, c);
    }
}

void SrSoftCanvas::blitRGBA(const std::uint8_t* rgba, int w, int h, double x, double y) {
    if (!rgba || w <= 0 || h <= 0) return;
    const int dx0 = static_cast<int>(std::lround(mapX(x)));
    const int dy0 = static_cast<int>(std::lround(mapY(y)));
    const int dw = static_cast<int>(std::lround(w * scale_));
    const int dh = static_cast<int>(std::lround(h * scale_));
    for (int j = 0; j < dh; ++j) {
        const int yy = dy0 + j;
        if (yy < cy0_ || yy >= cy1_ || yy < 0 || yy >= h_) continue;
        const int syi = std::min(h - 1, static_cast<int>(static_cast<long long>(j) * h / dh));
        const std::uint8_t* srow = rgba + static_cast<size_t>(syi) * w * 4;
        for (int i = 0; i < dw; ++i) {
            const int xx = dx0 + i;
            if (xx < cx0_ || xx >= cx1_ || xx < 0 || xx >= w_) continue;
            const int sxi = std::min(w - 1, static_cast<int>(static_cast<long long>(i) * w / dw));
            const std::uint8_t* s = srow + sxi * 4;
            blend(xx, yy, SrRGBA{s[0], s[1], s[2], s[3]}, s[3]);
        }
    }
}

void SrSoftCanvas::blendCoverage(const std::uint8_t* cov, int cw, int ch, int cpitch,
                                 int physX, int physY, SrRGBA c) {
    for (int r = 0; r < ch; ++r) {
        const int yy = physY + r;
        if (yy < cy0_ || yy >= cy1_ || yy < 0 || yy >= h_) continue;
        const std::uint8_t* src = cov + static_cast<size_t>(r) * cpitch;
        for (int col = 0; col < cw; ++col) {
            const int xx = physX + col;
            if (xx < cx0_ || xx >= cx1_ || xx < 0 || xx >= w_) continue;
            const int a = static_cast<int>(src[col]) * c.a / 255;
            if (a > 0) blend(xx, yy, c, a);
        }
    }
}

void SrSoftCanvas::blitDevice(const std::uint8_t* rgba, int w, int h, int physX, int physY, bool opaque)
{
    if (!rgba || w <= 0 || h <= 0) return;
    const int x0 = std::max(physX, cx0_);
    const int y0 = std::max(physY, cy0_);
    const int x1 = std::min(physX + w, cx1_);
    const int y1 = std::min(physY + h, cy1_);
    if (x0 >= x1 || y0 >= y1) return;
    const int sx0 = x0 - physX;                 // 源内偏移
    const int run = x1 - x0;
    if (opaque) {
        for (int y = y0; y < y1; ++y) {
            const std::uint8_t* src = rgba + (static_cast<size_t>(y - physY) * w + sx0) * 4;
            std::uint8_t* dst = px_.data() + (static_cast<size_t>(y) * w_ + x0) * 4;
            std::memcpy(dst, src, static_cast<size_t>(run) * 4);
        }
    } else {
        for (int y = y0; y < y1; ++y) {
            const std::uint8_t* srow = rgba + static_cast<size_t>(y - physY) * w * 4;
            for (int x = x0; x < x1; ++x) {
                const std::uint8_t* s = srow + (x - physX) * 4;
                blend(x, y, SrRGBA{s[0], s[1], s[2], s[3]}, s[3]);
            }
        }
    }
}
