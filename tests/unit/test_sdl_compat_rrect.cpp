// ============================================================
// test_sdl_compat_rrect.cpp —— 软画布圆角/椭圆解析覆盖度（抗锯齿）回归
//
// 被测：SrSoftCanvas::fillRRect / strokeRRect / fillOval / strokeOval（SdlCompatSoft.cpp）。
// 旧实现按像素中心二值判定（insideRRect），圆弧段必然是硬台阶；现改为按有向距离取
// 覆盖度 cov = clamp(0.5 + 内距, 0, 1)，描边取「外覆盖 − 内覆盖」。
//
// 锁定五条语义：
//   1. 弧段必须存在 0 < alpha < 255 的过渡像素（旧实现为 0，是本缺陷的直接判据）
//   2. 直边行/列不得出现半透明灰边（半透明只允许出现在圆弧段）
//   3. 每行覆盖度积分必须等于该行解析弦长（±1.5px），防过冲与欠覆盖
//   4. r < 1 物理像素走矩形快路径：与 fillRect 逐字节相同
//   5. 50% 等值线守恒：旧实现判「内」的像素新实现 alpha ≥ 128、判「外」的 ≤ 127，
//      且四角方框之外的像素与旧实现逐字节相同（抗锯齿只细化边界，不改形状归属与直边）
//
// 参考实现在文件内独立重写（legacyFillRRect 即旧实现原样），与被测代码不共享逻辑。
// ============================================================
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "SdlCompatSoft.h"

// sdl_compat 静态库整对象链接会带进 SdlCompatCore.cpp 的 wxEntry，它引用应用侧的
// wxCreateApp；本测试不进入 wxEntry，占位实现满足链接即可（同 test_sdl_compat_pixels）。
class wxApp;
wxApp* wxCreateApp() { return nullptr; }

namespace {

int g_fail = 0;
int g_pass = 0;

void check(bool ok, const char* what, int got, int want)
{
    if (ok) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("[rrectaa] FAIL %s (got %d, want %d)\n", what, got, want);
    }
}

void note(const char* what, double value) { std::printf("[rrectaa] %s = %.4f\n", what, value); }
void note_int(const char* what, int value) { std::printf("[rrectaa] %s = %d\n", what, value); }

struct Image {
    int w = 0, h = 0;
    std::vector<std::uint8_t> px;
};

Image grab(SrSoftCanvas& canvas)
{
    Image im;
    im.w = canvas.width();
    im.h = canvas.height();
    const std::uint8_t* src = canvas.pixels();
    im.px.assign(src, src + static_cast<size_t>(im.w) * im.h * 4);
    return im;
}

int alpha_at(const Image& im, int x, int y)
{
    if (x < 0 || y < 0 || x >= im.w || y >= im.h) return 0;
    return im.px[(static_cast<size_t>(y) * im.w + x) * 4 + 3];
}

// 行内 alpha 之和 / 255 = 该行覆盖的等效像素宽度。
double row_coverage(const Image& im, int y)
{
    double sum = 0.0;
    for (int x = 0; x < im.w; ++x) sum += alpha_at(im, x, y);
    return sum / 255.0;
}

int count_partial(const Image& im, int x0, int y0, int x1, int y1)
{
    int n = 0;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            const int a = alpha_at(im, x, y);
            if (a > 0 && a < 255) ++n;
        }
    return n;
}

bool row_has_gray(const Image& im, int y, int x0, int x1)
{
    for (int x = x0; x < x1; ++x) {
        const int a = alpha_at(im, x, y);
        if (a > 0 && a < 255) return true;
    }
    return false;
}

bool col_has_gray(const Image& im, int x, int y0, int y1)
{
    for (int y = y0; y < y1; ++y) {
        const int a = alpha_at(im, x, y);
        if (a > 0 && a < 255) return true;
    }
    return false;
}

// ---- 旧实现原样重写：像素中心二值判定 ----
bool legacy_inside_rrect(double px, double py, double x, double y, double w, double h, double rad)
{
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

// ---- 解析弦长：圆角矩形在行中心 sy 处的水平宽度（shape 竖直范围外为 0）----
double rrect_chord(double y0, double w, double h, double rad, double sy)
{
    if (sy < y0 || sy > y0 + h) return 0.0;
    const double r = std::min(rad, std::min(w, h) * 0.5);
    double inset = 0.0;
    if (sy < y0 + r) {
        const double dy = y0 + r - sy;
        inset = r - std::sqrt(std::max(0.0, r * r - dy * dy));
    } else if (sy > y0 + h - r) {
        const double dy = sy - (y0 + h - r);
        inset = r - std::sqrt(std::max(0.0, r * r - dy * dy));
    }
    return w - 2 * inset;
}

// 每行覆盖度 vs 解析弦长，返回最大偏差（等效像素）。
double max_chord_error(const Image& im, double y0, double w, double h, double rad)
{
    double worst = 0.0;
    for (int y = 0; y < im.h; ++y) {
        const double chord = rrect_chord(y0, w, h, rad, y + 0.5);
        const double err = std::fabs(row_coverage(im, y) - chord);
        if (err > worst) worst = err;
    }
    return worst;
}

// ---------------------------------------------------------------------------
// 1. 弧段覆盖度：存在过渡像素 + 每行覆盖度等于解析弦长
// ---------------------------------------------------------------------------
void case_fill_arc_coverage()
{
    SrSoftCanvas canvas(64, 64);
    canvas.fillRRect(8.0, 8.0, 48.0, 48.0, 12.0, SrRGBA{20, 40, 60, 255});
    const Image im = grab(canvas);

    const int partial = count_partial(im, 0, 0, im.w, im.h);
    note_int("fill_partial_pixels", partial);
    // 四段 1/4 弧，半径 12 → 弧长约 18.8px/段；1px 斜坡使过渡像素约为弧长的 1~2 倍。
    check(partial >= 40 && partial <= 320, "fill_arc_partial_band", partial, 40);

    double total = 0.0, expected = 0.0;
    for (int y = 0; y < im.h; ++y) {
        total += row_coverage(im, y);
        expected += rrect_chord(8.0, 48.0, 48.0, 12.0, y + 0.5);
    }
    note("fill_area_px", total);
    note("fill_area_analytic", expected);
    check(std::fabs(total - expected) <= 12.0, "fill_area_within_arc_error",
          static_cast<int>(std::lround(std::fabs(total - expected))), 0);

    const double worst = max_chord_error(im, 8.0, 48.0, 48.0, 12.0);
    note("fill_max_row_chord_error_px", worst);
    check(worst <= 1.5, "fill_row_chord_error", static_cast<int>(std::lround(worst * 100)), 150);
}

// ---------------------------------------------------------------------------
// 2. 直边不得出现半透明灰边（半透明只允许出现在圆弧段）
// ---------------------------------------------------------------------------
void case_straight_edges_clean()
{
    SrSoftCanvas canvas(64, 64);
    canvas.fillRRect(8.0, 8.0, 48.0, 48.0, 12.0, SrRGBA{20, 40, 60, 255});
    const Image im = grab(canvas);

    int gray_rows = 0, gray_cols = 0;
    for (int y = 20; y < 44; ++y) if (row_has_gray(im, y, 8, 56)) ++gray_rows;
    for (int x = 20; x < 44; ++x) if (col_has_gray(im, x, 8, 56)) ++gray_cols;
    check(gray_rows == 0, "fill_straight_rows_no_gray", gray_rows, 0);
    check(gray_cols == 0, "fill_straight_cols_no_gray", gray_cols, 0);

    SrSoftCanvas stroke(64, 64);
    stroke.strokeRRect(8.0, 8.0, 48.0, 48.0, 12.0, 2.0, SrRGBA{0, 0, 0, 255});
    const Image sim = grab(stroke);
    int stroke_gray_rows = 0;
    for (int y = 22; y < 42; ++y) if (row_has_gray(sim, y, 0, 64)) ++stroke_gray_rows;
    check(stroke_gray_rows == 0, "stroke_straight_rows_no_gray", stroke_gray_rows, 0);
}

// ---------------------------------------------------------------------------
// 3. r < 1 物理像素：与 fillRect 逐字节相同（不留软边、不改形状）
// ---------------------------------------------------------------------------
void case_small_radius_is_rect()
{
    const double radii[] = {0.0, 0.4, 0.75};
    for (double rad : radii) {
        SrSoftCanvas a(32, 32), b(32, 32);
        a.fillRRect(4.0, 4.0, 24.0, 24.0, rad, SrRGBA{200, 10, 10, 255});
        b.fillRect(4.0, 4.0, 24.0, 24.0, SrRGBA{200, 10, 10, 255});
        const bool same = std::memcmp(a.pixels(), b.pixels(),
                                      static_cast<size_t>(32) * 32 * 4) == 0;
        check(same, "small_radius_matches_fill_rect", static_cast<int>(rad * 100), -1);
    }
}

// ---------------------------------------------------------------------------
// 4. 50% 等值线守恒 + 四角方框之外与旧实现逐字节相同
// ---------------------------------------------------------------------------
void case_mask_preserved_and_straight_identical()
{
    const double x = 6.3, y = 7.7, w = 52.0, h = 40.0, rad = 10.0;
    SrSoftCanvas canvas(64, 64);
    canvas.fillRRect(x, y, w, h, rad, SrRGBA{0, 0, 0, 255});
    const Image im = grab(canvas);

    SrSoftCanvas ref(64, 64);
    for (int py = 0; py < 64; ++py)
        for (int px = 0; px < 64; ++px)
            if (legacy_inside_rrect(px + 0.5, py + 0.5, x, y, w, h, rad))
                ref.fillRect(px, py, 1.0, 1.0, SrRGBA{0, 0, 0, 255});
    const Image rim = grab(ref);

    int mask_violations = 0;
    for (int py = 0; py < 64; ++py) {
        for (int px = 0; px < 64; ++px) {
            const int a = alpha_at(im, px, py);
            const bool legacy_inside = alpha_at(rim, px, py) == 255;
            if (legacy_inside && a < 128) ++mask_violations;
            if (!legacy_inside && a > 127) ++mask_violations;
        }
    }
    check(mask_violations == 0, "fifty_percent_contour_preserved", mask_violations, 0);

    // 四角方框与实现同一套取整规则（lround(边 + 半径)）
    const int cx0 = static_cast<int>(std::lround(x)), cx1 = static_cast<int>(std::lround(x + rad));
    const int cx0r = static_cast<int>(std::lround(x + w - rad)), cx1r = static_cast<int>(std::lround(x + w));
    const int cy0 = static_cast<int>(std::lround(y)), cy1 = static_cast<int>(std::lround(y + rad));
    const int cy0r = static_cast<int>(std::lround(y + h - rad)), cy1r = static_cast<int>(std::lround(y + h));
    int diff_outside = 0, diff_inside = 0;
    for (int py = 0; py < 64; ++py) {
        for (int px = 0; px < 64; ++px) {
            const bool in_corner = (px >= cx0 && px < cx1 && py >= cy0 && py < cy1) ||
                                   (px >= cx0r && px < cx1r && py >= cy0 && py < cy1) ||
                                   (px >= cx0 && px < cx1 && py >= cy0r && py < cy1r) ||
                                   (px >= cx0r && px < cx1r && py >= cy0r && py < cy1r);
            const bool differs = im.px[(static_cast<size_t>(py) * 64 + px) * 4 + 3] !=
                                 rim.px[(static_cast<size_t>(py) * 64 + px) * 4 + 3];
            if (!differs) continue;
            if (in_corner) ++diff_inside;
            else ++diff_outside;
        }
    }
    note_int("changed_pixels_in_corners", diff_inside);
    check(diff_outside == 0, "straight_region_identical_to_legacy", diff_outside, 0);
    check(diff_inside > 0, "corner_region_actually_smoothed", diff_inside, 1);
}

// ---------------------------------------------------------------------------
// 5. 描边：厚度、内圈不填、弧带位置（45° 方向三点）
// ---------------------------------------------------------------------------
void case_stroke_geometry()
{
    SrSoftCanvas canvas(64, 64);
    canvas.strokeRRect(8.0, 8.0, 48.0, 48.0, 12.0, 2.0, SrRGBA{0, 0, 0, 255});
    const Image im = grab(canvas);

    int thickness = 0;   // 只数左臂：右臂同样宽，一起数会得到双倍
    for (int x = 0; x < 32; ++x) if (alpha_at(im, x, 32) == 255) ++thickness;
    note_int("stroke_thickness_mid_row", thickness);
    check(thickness == 2, "stroke_thickness_equals_pen", thickness, 2);

    check(alpha_at(im, 31, 31) == 0, "stroke_interior_empty", alpha_at(im, 31, 31), 0);
    check(alpha_at(im, 45, 45) == 0, "stroke_bottom_right_interior_empty", alpha_at(im, 45, 45), 0);

    const int partial = count_partial(im, 0, 0, 64, 64);
    note_int("stroke_partial_pixels", partial);
    check(partial >= 40 && partial <= 320, "stroke_arc_partial_band", partial, 40);

    // 左上角圆心 (20,20)：r=12、pen=2 → 弧带半径 10..12
    check(alpha_at(im, 12, 12) == 255, "stroke_arc_band_mid_radius", alpha_at(im, 12, 12), 255);
    check(alpha_at(im, 10, 10) == 0, "stroke_arc_band_outside", alpha_at(im, 10, 10), 0);
    check(alpha_at(im, 14, 14) == 0, "stroke_arc_band_inside", alpha_at(im, 14, 14), 0);
}

// ---------------------------------------------------------------------------
// 6. ui_scale = 1.25 + 非整数平移：物理空间弦长仍成立（非整数缩放不退化）
// ---------------------------------------------------------------------------
void case_scaled_arc_coverage()
{
    const double scale = 1.25, tx = 0.3, ty = 0.7;
    const double x = 4.0, y = 4.0, w = 48.0, h = 40.0, rad = 10.0;
    SrSoftCanvas canvas(80, 80);
    canvas.translate(tx, ty);
    canvas.scale(scale);
    canvas.fillRRect(x, y, w, h, rad, SrRGBA{0, 0, 0, 255});
    const Image im = grab(canvas);

    const double px0 = x * scale + tx, py0 = y * scale + ty;
    const double pw = w * scale, ph = h * scale, pr = rad * scale;
    const double worst = max_chord_error(im, py0, pw, ph, pr);
    note("scaled_max_row_chord_error_px", worst);
    check(worst <= 1.5, "scaled_row_chord_error", static_cast<int>(std::lround(worst * 100)), 150);

    const int partial = count_partial(im, 0, 0, im.w, im.h);
    note_int("scaled_partial_pixels", partial);
    check(partial > 0, "scaled_arc_partial_present", partial, 1);
}

// ---------------------------------------------------------------------------
// 7. 椭圆：有过渡像素且面积接近 π·rx·ry
// ---------------------------------------------------------------------------
void case_oval()
{
    SrSoftCanvas canvas(80, 80);
    canvas.fillOval(10.0, 20.0, 60.0, 40.0, SrRGBA{0, 0, 0, 255});
    const Image im = grab(canvas);

    const int partial = count_partial(im, 0, 0, im.w, im.h);
    note_int("oval_partial_pixels", partial);
    check(partial >= 40 && partial <= 400, "oval_arc_partial_band", partial, 40);

    double area = 0.0;
    for (int y = 0; y < im.h; ++y) area += row_coverage(im, y);
    const double analytic = 3.14159265358979 * 30.0 * 20.0;
    note("oval_area_px", area);
    note("oval_area_analytic", analytic);
    check(std::fabs(area - analytic) / analytic < 0.01, "oval_area_within_one_percent",
          static_cast<int>(std::lround(std::fabs(area - analytic))), 0);

    SrSoftCanvas stroke(80, 80);
    stroke.strokeOval(10.0, 20.0, 60.0, 40.0, 2.0, SrRGBA{0, 0, 0, 255});
    const Image sim = grab(stroke);
    check(alpha_at(sim, 40, 40) == 0, "oval_stroke_interior_empty", alpha_at(sim, 40, 40), 0);
    check(alpha_at(sim, 9, 40) == 0, "oval_stroke_outside_empty", alpha_at(sim, 9, 40), 0);
}

// ---------------------------------------------------------------------------
// 8. 退化参数：pen 宽于半径、极小矩形、零尺寸（不得崩、不得涂错）
// ---------------------------------------------------------------------------
void case_degenerate()
{
    SrSoftCanvas canvas(32, 32);
    canvas.strokeRRect(4.0, 4.0, 24.0, 24.0, 1.5, 4.0, SrRGBA{0, 0, 0, 255});
    canvas.fillRRect(4.0, 4.0, 0.0, 24.0, 6.0, SrRGBA{0, 255, 0, 255});
    canvas.fillRRect(30.0, 30.0, 2.0, 2.0, 8.0, SrRGBA{0, 0, 255, 255});
    const Image im = grab(canvas);
    int lit = 0;
    for (int y = 0; y < im.h; ++y)
        for (int x = 0; x < im.w; ++x)
            if (alpha_at(im, x, y) > 0) ++lit;
    note_int("degenerate_lit_pixels", lit);
    check(lit > 0 && lit < im.w * im.h, "degenerate_shapes_stay_inside", lit, 1);
}

// ---------------------------------------------------------------------------
// 9. 单次调用耗时：新实现 vs 旧实现原样循环（同进程、同画布、交错多轮取最小）
// ---------------------------------------------------------------------------
void case_timing()
{
    const int w = 320, h = 320;
    SrSoftCanvas canvas(w, h);
    std::vector<std::uint8_t> plane(static_cast<size_t>(w) * h * 4, 0);
    const SrRGBA color{30, 30, 30, 255};
    const int rounds = 60, reps = 20;

    double best_new = 1e18, best_old = 1e18;
    for (int r = 0; r < rounds; ++r) {
        auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < reps; ++i) canvas.fillRRect(10.3, 10.7, 300.3, 200.7, 8.0, color);
        auto t1 = std::chrono::steady_clock::now();
        for (int i = 0; i < reps; ++i) {
            // 旧实现原样：整个包围盒逐像素二值判定（不透明直写，比旧代码的 blend 更快，
            // 即这条基线对新实现是偏袒的）。
            for (int py = 10; py < 212; ++py) {
                std::uint8_t* row = plane.data() + static_cast<size_t>(py) * w * 4;
                for (int px = 10; px < 311; ++px) {
                    if (!legacy_inside_rrect(px + 0.5, py + 0.5, 10.3, 10.7, 300.3, 200.7, 8.0)) continue;
                    row[px * 4 + 0] = color.r;
                    row[px * 4 + 1] = color.g;
                    row[px * 4 + 2] = color.b;
                    row[px * 4 + 3] = 255;
                }
            }
        }
        auto t2 = std::chrono::steady_clock::now();
        const double dn = std::chrono::duration<double, std::micro>(t1 - t0).count() / reps;
        const double old_us = std::chrono::duration<double, std::micro>(t2 - t1).count() / reps;
        if (dn < best_new) best_new = dn;
        if (old_us < best_old) best_old = old_us;
    }
    std::printf("[rrectaa] fillRRect_300x200_r8_us new=%.2f legacy=%.2f\n", best_new, best_old);
    // 一帧里圆角图元数量是个位到几十，单次 200µs 已是保守上限。
    check(best_new < 200.0, "fill_rrect_cost_under_200us",
          static_cast<int>(std::lround(best_new)), 200);
}

// ---------------------------------------------------------------------------
// 10. 取证图：设 SR_RRECT_DUMP=<目录> 时把「旧实现 / 新实现」成对导出 PPM
//     （画布 360×140，浅底深形 + 深底浅形两组），供 8× 最近邻放大人眼对照。
//     不设环境变量则完全跳过——测试本身不往仓库里写任何文件。
// ---------------------------------------------------------------------------
struct Geo {
    const char* tag;
    double x, y, w, h, rad, pen;
    bool stroke;
};

void dump_ppm(const std::string& path, const Image& im)
{
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) {
        std::printf("[rrectaa] dump_failed %s\n", path.c_str());
        return;
    }
    std::fprintf(f, "P6\n%d %d\n255\n", im.w, im.h);
    for (size_t i = 0; i < im.px.size(); i += 4) {
        std::fputc(im.px[i + 0], f);
        std::fputc(im.px[i + 1], f);
        std::fputc(im.px[i + 2], f);
    }
    std::fclose(f);
}

void render_new(SrSoftCanvas& canvas, const Geo& g, SrRGBA ink)
{
    if (g.stroke) canvas.strokeRRect(g.x, g.y, g.w, g.h, g.rad, g.pen, ink);
    else canvas.fillRRect(g.x, g.y, g.w, g.h, g.rad, ink);
}

void render_legacy(SrSoftCanvas& canvas, const Geo& g, SrRGBA ink)
{
    for (int py = 0; py < canvas.height(); ++py) {
        for (int px = 0; px < canvas.width(); ++px) {
            const double sx = px + 0.5, sy = py + 0.5;
            const bool outer = legacy_inside_rrect(sx, sy, g.x, g.y, g.w, g.h, g.rad);
            if (!outer) continue;
            if (g.stroke) {
                const bool inner = legacy_inside_rrect(sx, sy, g.x + g.pen, g.y + g.pen,
                                                       g.w - 2 * g.pen, g.h - 2 * g.pen,
                                                       std::max(0.0, g.rad - g.pen));
                if (inner) continue;
            }
            canvas.fillRect(px, py, 1.0, 1.0, ink);
        }
    }
}

void case_dump_shots()
{
    const char* dir = std::getenv("SR_RRECT_DUMP");
    if (!dir || !*dir) return;
    const Geo geos[] = {
        {"card", 20.0, 20.0, 300.0, 90.0, 12.0, 0.0, false},
        {"button", 20.0, 20.0, 96.0, 32.0, 16.0, 0.0, false},
        {"thumb", 20.0, 20.0, 8.0, 56.0, 4.0, 0.0, false},
        {"input", 20.0, 20.0, 240.0, 36.0, 9.0, 1.5, true},
    };
    const SrRGBA lightBg{246, 246, 246, 255}, darkBg{30, 30, 30, 255};
    const SrRGBA darkInk{34, 34, 34, 255}, lightInk{234, 234, 234, 255};

    for (const Geo& g : geos) {
        const int scales = (std::strcmp(g.tag, "card") == 0) ? 2 : 1;
        for (int si = 0; si < scales; ++si) {
            const double scale = si == 0 ? 1.0 : 1.25;
            const double tx = si == 0 ? 0.0 : 0.3, ty = si == 0 ? 0.0 : 0.7;
            for (int dark = 0; dark < 2; ++dark) {
                for (int legacy = 0; legacy < 2; ++legacy) {
                    SrSoftCanvas canvas(360, 140);
                    canvas.drawPaint(dark ? darkBg : lightBg);
                    canvas.save();
                    canvas.translate(tx, ty);
                    canvas.scale(scale);
                    const SrRGBA ink = dark ? lightInk : darkInk;
                    if (legacy) render_legacy(canvas, g, ink);
                    else render_new(canvas, g, ink);
                    canvas.restore();
                    char name[256];
                    std::snprintf(name, sizeof(name), "%s/%s%s_%s_x%d.ppm", dir, g.tag,
                                  si == 0 ? "" : "_x125", legacy ? "legacy" : "new",
                                  dark ? 0 : 1);
                    dump_ppm(name, grab(canvas));
                }
            }
        }
    }
    std::printf("[rrectaa] dumped to %s\n", dir);
}

} // namespace

int main()
{
    case_fill_arc_coverage();
    case_straight_edges_clean();
    case_small_radius_is_rect();
    case_mask_preserved_and_straight_identical();
    case_stroke_geometry();
    case_scaled_arc_coverage();
    case_oval();
    case_degenerate();
    case_timing();
    case_dump_shots();

    std::printf("[rrectaa] pass=%d fail=%d\n", g_pass, g_fail);
    std::fflush(stdout);
    return g_fail == 0 ? 0 : 1;
}
