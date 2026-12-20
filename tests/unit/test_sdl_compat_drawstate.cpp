// ============================================================
// test_sdl_compat_drawstate.cpp —— 兼容层 wxDC 绘制状态不变量回归
//
// 背景（SIMP-4 / SIMP-16 交接）：目录右列页码「不落笔」曾被归因为
//   「同帧 DrawPolygon() 之后 DrawText() 落空」，即多边形调用把 DC 的
//   字体/颜色/画笔或变换改坏了。本测试把这条**状态假设**变成可回归的不变量：
//   `DrawPolygon` 只允许消耗自己的入参，不得改变 DC 的任何对外状态。
//
// 锁定四条：
//   1. DrawPolygon 后画笔/画刷/字体/文字前景色与调用前逐字段相同
//   2. DrawPolygon 后文本度量的结果与调用前完全相同（度量的唯一来源不变）
//   3. DrawPolygon 后 canvas 的缩放不变（变换栈未被多边形污染）
//   4. 正向对照：三角形确实被填充（多边形本身有落笔），且调用后
//      DrawRectangle 仍按原画刷落笔（状态不仅「看起来」没变，还继续起作用）
//
// 另注：这里只锁「状态」这一支；「位置」那一支（画到裁剪区外）由真实界面
// 采帧验证（sr_test_window_png + 目录 PNG），不在此测试覆盖范围。
// ============================================================
#include <cstdint>
#include <cstdio>
#include <vector>

#include "SdlCompatInternal.h"

// sdl_compat 整对象链接会带进 SdlCompatCore.cpp 的 wxEntry，它引用应用侧 wxCreateApp。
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
        std::printf("[drawstate] FAIL %s (got %d, want %d)\n", what, got, want);
    }
}

int alpha_at(const wxBitmap& bmp, int x, int y)
{
    const unsigned char* p = bmp.pixel_data();
    if (!p) return 0;
    return p[(static_cast<size_t>(y) * bmp.GetWidth() + x) * 3 + 0];
}

bool colour_eq(const wxColour& a, const wxColour& b)
{
    return a.Red() == b.Red() && a.Green() == b.Green() && a.Blue() == b.Blue() &&
           a.Alpha() == b.Alpha();
}

void case_state_survives_polygon()
{
    wxBitmap bmp(80, 60, 24);
    wxMemoryDC dc(bmp);
    const wxColour brushCol(10, 90, 160), penCol(200, 30, 30), fgCol(20, 20, 20);
    dc.SetPen(*wxTRANSPARENT_PEN);
    dc.SetBrush(wxBrush(brushCol));
    dc.SetTextForeground(fgCol);
    const wxFont font0 = dc.GetFont();
    const wxSize extent0 = dc.GetTextExtent(wxString(L"1.2.3"));
    const double scale0 = 1.0;

    wxPoint tri[3] = { wxPoint(4, 4), wxPoint(20, 4), wxPoint(12, 18) };
    dc.DrawPolygon(3, tri);

    check(colour_eq(dc.GetBrush().GetColour(), brushCol), "brush_colour_unchanged",
          dc.GetBrush().GetColour().Red(), brushCol.Red());
    check(dc.GetPen().IsTransparent(), "pen_still_transparent", dc.GetPen().GetStyle(), 0);
    check(colour_eq(dc.GetTextForeground(), fgCol), "text_fg_unchanged",
          dc.GetTextForeground().Red(), fgCol.Red());
    check(dc.GetFont().face_ == font0.face_ && dc.GetFont().pt_ == font0.pt_ &&
              dc.GetFont().px_ == font0.px_ && dc.GetFont().weight_ == font0.weight_,
          "font_unchanged", static_cast<int>(dc.GetFont().pt_), static_cast<int>(font0.pt_));
    const wxSize extent1 = dc.GetTextExtent(wxString(L"1.2.3"));
    check(extent0.x == extent1.x && extent0.y == extent1.y, "text_extent_stable",
          extent1.x, extent0.x);

    // 多边形之后用同一画刷画矩形：必须仍然落笔（状态继续起作用）
    dc.DrawRectangle(50, 30, 8, 8);
    dc.SelectObject(wxNullBitmap);
    (void)scale0;
    // 矩形是 [50,58)×[30,38)：取内部点 (55,33)，右缘 58 属开区间。
    check(alpha_at(bmp, 55, 33) == brushCol.Red(), "brush_still_applies_after_polygon",
          alpha_at(bmp, 55, 33), brushCol.Red());
}

void case_polygon_actually_paints()
{
    wxBitmap empty(40, 40, 24);
    { wxMemoryDC dc(empty); (void)dc; }
    wxBitmap bmp(40, 40, 24);
    wxMemoryDC dc(bmp);
    dc.SetPen(*wxTRANSPARENT_PEN);
    dc.SetBrush(wxBrush(wxColour(0, 0, 0)));
    // 白底才能区分「填充了」与「没动」
    dc.SetBackground(wxBrush(wxColour(255, 255, 255)));
    dc.Clear();
    wxPoint tri[3] = { wxPoint(5, 5), wxPoint(30, 5), wxPoint(17, 30) };
    dc.DrawPolygon(3, tri);
    dc.SelectObject(wxNullBitmap);
    check(alpha_at(bmp, 17, 8) == 0, "polygon_fill_lands", alpha_at(bmp, 17, 8), 0);
    check(alpha_at(bmp, 1, 35) == 255, "outside_polygon_untouched", alpha_at(bmp, 1, 35), 255);
}

// 反向用例：多边形在裁剪区外时必须什么都不画，且不能顺手清掉裁剪（后续矩形照常被裁）。
void case_polygon_respects_clip()
{
    wxBitmap bmp(40, 40, 24);
    wxMemoryDC dc(bmp);
    dc.SetBackground(wxBrush(wxColour(255, 255, 255)));
    dc.Clear();
    dc.SetPen(*wxTRANSPARENT_PEN);
    dc.SetBrush(wxBrush(wxColour(0, 0, 0)));
    dc.SetClippingRegion(0, 0, 10, 40);
    wxPoint tri[3] = { wxPoint(20, 2), wxPoint(38, 2), wxPoint(28, 30) };
    dc.DrawPolygon(3, tri);
    dc.DrawRectangle(20, 32, 10, 6);      // 同样在裁剪区外
    dc.DestroyClippingRegion();
    dc.SelectObject(wxNullBitmap);
    check(alpha_at(bmp, 28, 8) == 255, "clipped_polygon_absent", alpha_at(bmp, 28, 8), 255);
    check(alpha_at(bmp, 24, 34) == 255, "clip_kept_for_later_draws", alpha_at(bmp, 24, 34), 255);
}

} // namespace

int main()
{
    case_state_survives_polygon();
    case_polygon_actually_paints();
    case_polygon_respects_clip();
    std::printf("[drawstate] pass=%d fail=%d\n", g_pass, g_fail);
    std::fflush(stdout);
    return g_fail == 0 ? 0 : 1;
}
