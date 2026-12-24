// SoftCanvas.h —— SDL3 原生 UI 层的软件画布（RGBA8 直存 + 变换/裁剪栈）。
// 物理 RGBA8 straight 缓冲 + 缩放/平移变换栈 + 矩形裁剪栈 + 软件光栅图元。
// 文本经 FreeType（复用 render::sdl_detail 字形缓存）；坐标模型与 SkCanvas 一致：
// 绘制传逻辑坐标，内部按当前 scale/translate 映射到物理像素并裁剪。
#pragma once
#ifndef SR_WIDGETS_SOFT_CANVAS_H
#define SR_WIDGETS_SOFT_CANVAS_H

#include <SDL3/SDL.h>
#include <cstdint>
#include <vector>

class SoftCanvas {
public:
    SoftCanvas(int w, int h);
    void resize(int w, int h);
    int width() const { return w_; }
    int height() const { return h_; }
    std::uint8_t* pixels() { return px_.data(); }
    const std::uint8_t* pixels() const { return px_.data(); }

    // ---- 变换 / 裁剪栈 ----
    void save();
    void restore();
    void translate(double dx, double dy);
    void scale(double s);
    void setMatrixIdentity();
    void clipRect(double x, double y, double w, double h);   // 逻辑坐标
    void drawPaint(SDL_Color c);                                 // 填充当前裁剪区
    double curScale() const { return scale_; }
    double mapX(double x) const { return x * scale_ + tx_; }
    double mapY(double y) const { return y * scale_ + ty_; }

    // ---- 图元（逻辑坐标）----
    void fillRect(double x, double y, double w, double h, SDL_Color c);
    void strokeRect(double x, double y, double w, double h, double width, SDL_Color c);
    void fillRRect(double x, double y, double w, double h, double rad, SDL_Color c);
    void strokeRRect(double x, double y, double w, double h, double rad, double width, SDL_Color c);
    void line(double x1, double y1, double x2, double y2, double width, SDL_Color c);
    void fillCircle(double cx, double cy, double r, SDL_Color c);
    void strokeCircle(double cx, double cy, double r, double width, SDL_Color c);
    void fillOval(double x, double y, double w, double h, SDL_Color c);
    void strokeOval(double x, double y, double w, double h, double width, SDL_Color c);
    void fillPolygon(const double* xs, const double* ys, int n, SDL_Color c);
    void strokePolygon(const double* xs, const double* ys, int n, double width, SDL_Color c);
    void blitRGBA(const std::uint8_t* rgba, int w, int h, double x, double y);
    // 设备坐标 1:1 直拷（位图逻辑尺寸=像素/scale 的 wx 语义；滚动落屏快路径）。
    void blitDevice(const std::uint8_t* rgba, int w, int h, int physX, int physY, bool opaque = false);

    // ---- 字形覆盖混合（物理坐标；文本由 draw_text 驱动）----
    void blendCoverage(const std::uint8_t* cov, int cw, int ch, int cpitch,
                       int physX, int physY, SDL_Color c);
    // 字形覆盖混合（顺时针 90°）：源像素 (r,c) 落到 (physX-r, physY+c)。
    // 90° 只是像素重排，不做重采样；字形仍按物理分辨率栅格化。
    void blendCoverageRot90(const std::uint8_t* cov, int cw, int ch, int cpitch,
                            int physX, int physY, SDL_Color c);

private:
    struct State {
        double scale = 1.0, tx = 0.0, ty = 0.0;
        int cx0 = 0, cy0 = 0, cx1 = 0, cy1 = 0;   // 物理裁剪
    };
    void blend(int x, int y, SDL_Color c, int a);
    void fillRectPhys(int x0, int y0, int x1, int y1, SDL_Color c);
    // 圆角弧段的一个像素框（物理坐标）：按外圈圆角矩形的有向距离取覆盖度，
    // 描边再扣掉内圈覆盖度。iw <= 0 表示不扣内圈。
    struct ArcBox {
        int px0 = 0, px1 = 0, py0 = 0, py1 = 0;            // 物理像素半开区间
        double x = 0, y = 0, w = 0, h = 0, rad = 0;         // 外圈
        double ix = 0, iy = 0, iw = 0, ih = 0, irad = 0;    // 内圈
    };
    void blendArcBox(const ArcBox& box, SDL_Color c);
    int w_ = 0, h_ = 0;
    std::vector<std::uint8_t> px_;
    double scale_ = 1.0, tx_ = 0.0, ty_ = 0.0;
    int cx0_ = 0, cy0_ = 0, cx1_ = 0, cy1_ = 0;
    std::vector<State> stack_;
};

#endif // SR_SDLUI_SOFT_H
