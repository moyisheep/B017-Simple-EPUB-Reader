// SdlCompatSoft.cpp —— 软件画布实现（替代 SkCanvas）。直 alpha source-over 光栅。
#include "SoftCanvas.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace soft_detail {
inline int div255(int x) { return (x + 128 + ((x + 128) >> 8)) >> 8; }
inline int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

// 圆角矩形有向距离（>0 在内部，单位=物理像素）。把点折到第一象限后，
// 到「内缩圆角盒」的偏移 qx/qy 在角上取外接圆、在直边上取 max(qx,qy)，
// 与 CSS/Skia 的圆角几何一致（同一公式同时给出直边与圆弧距离）。
inline double rrectInsideDistance(double px, double py, double x, double y,
                                  double w, double h, double rad) {
    if (w <= 0.0 || h <= 0.0) return -1e9;
    const double halfW = w * 0.5, halfH = h * 0.5;
    const double r = std::min(rad, std::min(halfW, halfH));
    const double qx = std::fabs(px - (x + halfW)) - (halfW - r);
    const double qy = std::fabs(py - (y + halfH)) - (halfH - r);
    const double ox = qx > 0.0 ? qx : 0.0, oy = qy > 0.0 ? qy : 0.0;
    return r - (std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0));
}

// 椭圆有向距离一阶近似：q 为归一化半径，|∇q| 把归一化距离折回物理像素。
inline double ellipseInsideDistance(double px, double py, double cx, double cy,
                                   double rx, double ry) {
    if (rx <= 0.0 || ry <= 0.0) return -1e9;
    const double nx = (px - cx) / rx, ny = (py - cy) / ry;
    const double q = std::sqrt(nx * nx + ny * ny);
    const double gx = nx / rx, gy = ny / ry;
    const double g = std::sqrt(gx * gx + gy * gy);
    if (g <= 1e-9) return std::min(rx, ry);   // 圆心：到边界取短半轴
    return (1.0 - q) / g;
}

// 单像素覆盖度：以边界为中心、宽 1 物理像素的线性斜坡（边界上恰 0.5）。
inline double edgeCoverage(double insideDistance) {
    const double cov = 0.5 + insideDistance;
    return cov < 0.0 ? 0.0 : (cov > 1.0 ? 1.0 : cov);
}
}  // namespace soft_detail

using namespace soft_detail;   // 本 TU 内部实现细节（原先靠匿名 namespace 的隐式 using）

SoftCanvas::SoftCanvas(int w, int h) { resize(w, h); }

void SoftCanvas::resize(int w, int h) {
    w_ = std::max(1, w); h_ = std::max(1, h);
    px_.assign(static_cast<size_t>(w_) * h_ * 4, 0);
    scale_ = 1.0; tx_ = ty_ = 0.0;
    cx0_ = cy0_ = 0; cx1_ = w_; cy1_ = h_;
    stack_.clear();
}

void SoftCanvas::save() { stack_.push_back(State{scale_, tx_, ty_, cx0_, cy0_, cx1_, cy1_}); }
void SoftCanvas::restore() {
    if (stack_.empty()) return;
    State s = stack_.back(); stack_.pop_back();
    scale_ = s.scale; tx_ = s.tx; ty_ = s.ty;
    cx0_ = s.cx0; cy0_ = s.cy0; cx1_ = s.cx1; cy1_ = s.cy1;
}
void SoftCanvas::translate(double dx, double dy) { tx_ += dx * scale_; ty_ += dy * scale_; }
void SoftCanvas::scale(double s) { scale_ *= s; }
void SoftCanvas::setMatrixIdentity() { scale_ = 1.0; tx_ = ty_ = 0.0; }
void SoftCanvas::clipRect(double x, double y, double w, double h) {
    const int x0 = static_cast<int>(std::floor(mapX(x)));
    const int y0 = static_cast<int>(std::floor(mapY(y)));
    const int x1 = static_cast<int>(std::ceil(mapX(x + w)));
    const int y1 = static_cast<int>(std::ceil(mapY(y + h)));
    cx0_ = std::max(cx0_, x0); cy0_ = std::max(cy0_, y0);
    cx1_ = std::min(cx1_, x1); cy1_ = std::min(cy1_, y1);
}

void SoftCanvas::blend(int x, int y, SDL_Color c, int a) {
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

void SoftCanvas::fillRectPhys(int x0, int y0, int x1, int y1, SDL_Color c) {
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

void SoftCanvas::drawPaint(SDL_Color c) { fillRectPhys(cx0_, cy0_, cx1_, cy1_, c); }

void SoftCanvas::fillRect(double x, double y, double w, double h, SDL_Color c) {
    fillRectPhys(static_cast<int>(std::lround(mapX(x))), static_cast<int>(std::lround(mapY(y))),
                 static_cast<int>(std::lround(mapX(x + w))), static_cast<int>(std::lround(mapY(y + h))), c);
}

void SoftCanvas::strokeRect(double x, double y, double w, double h, double width, SDL_Color c) {
    const double pw = std::max(1.0, width) * scale_;
    const double x0 = mapX(x), y0 = mapY(y), x1 = mapX(x + w), y1 = mapY(y + h);
    fillRectPhys(static_cast<int>(x0), static_cast<int>(y0), static_cast<int>(x1), static_cast<int>(y0 + pw), c);
    fillRectPhys(static_cast<int>(x0), static_cast<int>(y1 - pw), static_cast<int>(x1), static_cast<int>(y1), c);
    fillRectPhys(static_cast<int>(x0), static_cast<int>(y0), static_cast<int>(x0 + pw), static_cast<int>(y1), c);
    fillRectPhys(static_cast<int>(x1 - pw), static_cast<int>(y0), static_cast<int>(x1), static_cast<int>(y1), c);
}

void SoftCanvas::blendArcBox(const ArcBox& box, SDL_Color c) {
    const int px0 = std::max(std::max(box.px0, cx0_), 0);
    const int px1 = std::min(std::min(box.px1, cx1_), w_);
    const int py0 = std::max(std::max(box.py0, cy0_), 0);
    const int py1 = std::min(std::min(box.py1, cy1_), h_);
    const bool hasInner = box.iw > 0.0 && box.ih > 0.0;
    for (int py = py0; py < py1; ++py) {
        const double sy = py + 0.5;
        for (int px = px0; px < px1; ++px) {
            const double sx = px + 0.5;
            double cov = edgeCoverage(rrectInsideDistance(sx, sy, box.x, box.y, box.w, box.h, box.rad));
            if (cov <= 0.0) continue;
            if (hasInner) {
                cov -= edgeCoverage(rrectInsideDistance(sx, sy, box.ix, box.iy, box.iw, box.ih, box.irad));
                if (cov <= 0.0) continue;
                if (cov > 1.0) cov = 1.0;
            }
            blend(px, py, c, static_cast<int>(std::lround(c.a * cov)));
        }
    }
}

void SoftCanvas::fillRRect(double x, double y, double w, double h, double rad, SDL_Color c) {
    const double x0 = mapX(x), y0 = mapY(y), x1 = mapX(x + w), y1 = mapY(y + h);
    if (x1 <= x0 || y1 <= y0) return;
    const double r = std::min(rad * scale_, std::min(x1 - x0, y1 - y0) * 0.5);
    if (r < 1.0) {   // 半径不足 1 物理像素：几何上等价直角，走矩形快路径（不留软边）
        fillRectPhys(static_cast<int>(std::lround(x0)), static_cast<int>(std::lround(y0)),
                     static_cast<int>(std::lround(x1)), static_cast<int>(std::lround(y1)), c);
        return;
    }
    const int xi0 = static_cast<int>(std::lround(x0)), xi1 = static_cast<int>(std::lround(x1));
    const int yi0 = static_cast<int>(std::lround(y0)), yi1 = static_cast<int>(std::lround(y1));
    const int xr0 = static_cast<int>(std::lround(x0 + r)), xr1 = static_cast<int>(std::lround(x1 - r));
    const int yr0 = static_cast<int>(std::lround(y0 + r)), yr1 = static_cast<int>(std::lround(y1 - r));
    // 直边带整块快填（与旧行为逐像素一致），圆角只处理四角 r×r 方框。
    fillRectPhys(xi0, yr0, xi1, yr1, c);
    fillRectPhys(xr0, yi0, xr1, yr0, c);
    fillRectPhys(xr0, yr1, xr1, yi1, c);
    ArcBox box;
    box.x = x0; box.y = y0; box.w = x1 - x0; box.h = y1 - y0; box.rad = r;
    box.py0 = yi0; box.py1 = yr0;
    box.px0 = xi0; box.px1 = xr0;
    blendArcBox(box, c);   // 左上
    box.px0 = xr1; box.px1 = xi1;
    blendArcBox(box, c);   // 右上
    box.py0 = yr1; box.py1 = yi1;
    blendArcBox(box, c);   // 右下
    box.px0 = xi0; box.px1 = xr0;
    blendArcBox(box, c);   // 左下
}

void SoftCanvas::strokeRRect(double x, double y, double w, double h, double rad, double width, SDL_Color c) {
    const double x0 = mapX(x), y0 = mapY(y), x1 = mapX(x + w), y1 = mapY(y + h);
    if (x1 <= x0 || y1 <= y0) return;
    const double r = std::min(rad * scale_, std::min(x1 - x0, y1 - y0) * 0.5);
    const double pw = std::max(1.0, width) * scale_;
    if (r < 1.0) {   // 半径不足 1 物理像素：等价直角描边，走矩形快路径
        const int bx0 = clampi(static_cast<int>(std::lround(x0)), cx0_, cx1_);
        const int bx1 = clampi(static_cast<int>(std::lround(x1)), cx0_, cx1_);
        const int by0 = clampi(static_cast<int>(std::lround(y0)), cy0_, cy1_);
        const int by1 = clampi(static_cast<int>(std::lround(y1)), cy0_, cy1_);
        const int ix0 = clampi(static_cast<int>(std::lround(x0 + pw)), cx0_, cx1_);
        const int ix1 = clampi(static_cast<int>(std::lround(x1 - pw)), cx0_, cx1_);
        const int iy0 = clampi(static_cast<int>(std::lround(y0 + pw)), cy0_, cy1_);
        const int iy1 = clampi(static_cast<int>(std::lround(y1 - pw)), cy0_, cy1_);
        fillRectPhys(bx0, by0, bx1, iy0, c);
        fillRectPhys(bx0, iy1, bx1, by1, c);
        fillRectPhys(bx0, iy0, ix0, iy1, c);
        fillRectPhys(ix1, iy0, bx1, iy1, c);
        return;
    }
    const int xi0 = static_cast<int>(std::lround(x0)), xi1 = static_cast<int>(std::lround(x1));
    const int yi0 = static_cast<int>(std::lround(y0)), yi1 = static_cast<int>(std::lround(y1));
    const int xr0 = static_cast<int>(std::lround(x0 + r)), xr1 = static_cast<int>(std::lround(x1 - r));
    const int yr0 = static_cast<int>(std::lround(y0 + r)), yr1 = static_cast<int>(std::lround(y1 - r));
    const int xp1 = static_cast<int>(std::lround(x0 + pw)), xp0 = static_cast<int>(std::lround(x1 - pw));
    const int yp1 = static_cast<int>(std::lround(y0 + pw)), yp0 = static_cast<int>(std::lround(y1 - pw));
    // 直边段整块快填，圆角弧段按「外覆盖 − 内覆盖」解析求值。
    fillRectPhys(xr0, yi0, xr1, yp1, c);
    fillRectPhys(xr0, yp0, xr1, yi1, c);
    fillRectPhys(xi0, yr0, xp1, yr1, c);
    fillRectPhys(xp0, yr0, xi1, yr1, c);
    ArcBox box;
    box.x = x0; box.y = y0; box.w = x1 - x0; box.h = y1 - y0; box.rad = r;
    box.ix = x0 + pw; box.iy = y0 + pw;
    box.iw = (x1 - x0) - 2 * pw; box.ih = (y1 - y0) - 2 * pw;
    box.irad = std::max(0.0, r - pw);
    box.py0 = yi0; box.py1 = yr0;
    box.px0 = xi0; box.px1 = xr0;
    blendArcBox(box, c);   // 左上
    box.px0 = xr1; box.px1 = xi1;
    blendArcBox(box, c);   // 右上
    box.py0 = yr1; box.py1 = yi1;
    blendArcBox(box, c);   // 右下
    box.px0 = xi0; box.px1 = xr0;
    blendArcBox(box, c);   // 左下
}

void SoftCanvas::line(double x1, double y1, double x2, double y2, double width, SDL_Color c) {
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

void SoftCanvas::fillCircle(double cx, double cy, double r, SDL_Color c) {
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

void SoftCanvas::strokeCircle(double cx, double cy, double r, double width, SDL_Color c) {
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

void SoftCanvas::fillOval(double x, double y, double w, double h, SDL_Color c) {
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
            const double cov = edgeCoverage(ellipseInsideDistance(px + 0.5, py + 0.5, pcx, pcy, rx, ry));
            if (cov > 0.0) blend(px, py, c, static_cast<int>(std::lround(c.a * cov)));
        }
    }
}

void SoftCanvas::strokeOval(double x, double y, double w, double h, double width, SDL_Color c) {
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
            const double sx = px + 0.5, sy = py + 0.5;
            double cov = edgeCoverage(ellipseInsideDistance(sx, sy, pcx, pcy, rx, ry));
            if (cov <= 0.0) continue;
            if (irx > 0.0 && iry > 0.0) {
                cov -= edgeCoverage(ellipseInsideDistance(sx, sy, pcx, pcy, irx, iry));
                if (cov <= 0.0) continue;
                if (cov > 1.0) cov = 1.0;
            }
            blend(px, py, c, static_cast<int>(std::lround(c.a * cov)));
        }
    }
}

void SoftCanvas::fillPolygon(const double* xs, const double* ys, int n, SDL_Color c) {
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

void SoftCanvas::strokePolygon(const double* xs, const double* ys, int n, double width, SDL_Color c) {
    if (n < 2) return;
    for (int i = 0; i < n; ++i) {
        const int j = (i + 1) % n;
        line(xs[i], ys[i], xs[j], ys[j], width, c);
    }
}

void SoftCanvas::blitRGBA(const std::uint8_t* rgba, int w, int h, double x, double y) {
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
            blend(xx, yy, SDL_Color{s[0], s[1], s[2], s[3]}, s[3]);
        }
    }
}

void SoftCanvas::blendCoverage(const std::uint8_t* cov, int cw, int ch, int cpitch,
                                 int physX, int physY, SDL_Color c) {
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

void SoftCanvas::blendCoverageRot90(const std::uint8_t* cov, int cw, int ch, int cpitch,
                                       int physX, int physY, SDL_Color c) {
    for (int r = 0; r < ch; ++r) {
        const int xx = physX - r;
        if (xx < cx0_ || xx >= cx1_ || xx < 0 || xx >= w_) continue;
        const std::uint8_t* src = cov + static_cast<size_t>(r) * cpitch;
        for (int col = 0; col < cw; ++col) {
            const int yy = physY + col;
            if (yy < cy0_ || yy >= cy1_ || yy < 0 || yy >= h_) continue;
            const int a = static_cast<int>(src[col]) * c.a / 255;
            if (a > 0) blend(xx, yy, c, a);
        }
    }
}

void SoftCanvas::blitDevice(const std::uint8_t* rgba, int w, int h, int physX, int physY, bool opaque)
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
                blend(x, y, SDL_Color{s[0], s[1], s[2], s[3]}, s[3]);
            }
        }
    }
}
