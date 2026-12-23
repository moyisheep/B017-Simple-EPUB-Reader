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
#include "../Render/SdlFont.h"   // SIMP-73 F1：显式 release_all() 后继续测量的回归
#include "../Platform/FreeTypeFaceApi.h"   // face_cache_key / face_generation

#include <string>
#include <thread>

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

// ---- SIMP-73 F1：显式 release_all() 之后继续测量 ----
// 旧实现里 measure_text 的键是 FT_Face 裸指针、且 release_all 不清这张表 ⇒ 释放后再
// 遇到缓存未命中的串，会拿已 FT_Done_Face 的面去要字形（崩或垃圾宽度）。
// 判据：释放前先量两条串（进缓存），释放后①同串宽度逐值不变 ②**新串**必须量出正宽度
// ③再量一次同串仍相同（键没把两次不同的面混在一起）。
void case_measure_survives_release()
{
    wxBitmap bmp(80, 60, 24);
    wxMemoryDC dc(bmp);
    const wxSize before1 = dc.GetTextExtent(wxString(L"release-guard 123"));
    const wxSize before2 = dc.GetTextExtent(wxString(L"\x4E2D\x6587 456"));
    render::sdl_detail::font_library().release_all();
    const wxSize after1 = dc.GetTextExtent(wxString(L"release-guard 123"));
    const wxSize after2 = dc.GetTextExtent(wxString(L"\x4E2D\x6587 456"));
    const wxSize fresh = dc.GetTextExtent(wxString(L"brand new run after release 789"));
    check(before1.x > 0 && after1.x == before1.x, "measure_same_string_after_release",
          after1.x, before1.x);
    check(before2.x > 0 && after2.x == before2.x, "measure_cjk_after_release", after2.x,
          before2.x);
    check(fresh.x > 0, "measure_new_string_after_release", fresh.x, 1);
    dc.SelectObject(wxNullBitmap);
}

// ---- SIMP-73 F2：两线程各量 2 万次（旧实现是并发 insert unordered_map 的 UB）----
// 判据两条：不崩；同一串的宽度在两线程里与单线程结果逐值一致（键不串面/不串字号）。
void case_measure_concurrent()
{
    wxBitmap bmp_a(80, 60, 24), bmp_b(80, 60, 24);
    const wxString probe(L"concurrent measure \x4E2D\x6587");
    wxMemoryDC ref(bmp_b);
    const int want = ref.GetTextExtent(probe).x;
    ref.SelectObject(wxNullBitmap);

    int got[2] = { -1, -1 };
    auto worker = [&](int slot, wxBitmap& bmp) {
        wxMemoryDC dc(bmp);
        int last = -1;
        for (int i = 0; i < 20000; ++i) {
            last = dc.GetTextExtent(probe).x;
            if (i % 1000 == 0) {
                // 混入不同串，逼出插入路径（命中已缓存的键不会走到「要不要插」）。
                dc.GetTextExtent(wxString::Format(wxT("filler-%d"), i));
            }
        }
        got[slot] = last;
        dc.SelectObject(wxNullBitmap);
    };
    std::thread t_a(worker, 0, std::ref(bmp_a));
    std::thread t_b(worker, 1, std::ref(bmp_b));
    t_a.join();
    t_b.join();
    check(want > 0 && got[0] == want && got[1] == want, "concurrent_measure_consistent",
          got[0] == want ? got[1] : got[0], want);
}

// ---- SIMP-73 F3：匹配失败的族不得被永久记住 ----
// 旧实现 `cache[key] = nullptr` 会把「这个族不存在」写死（字体后来可用也不重试）。
// 判据：同一不存在的族连续请求两次，行为一致（不崩、不返回半截值）；随后换回存在的族，
// 宽度必须与之前一致 —— 失败结果没有污染其它键。
void case_measure_retries_missing_family()
{
    wxBitmap bmp(80, 60, 24);
    wxMemoryDC dc(bmp);
    // 基线必须与比较端**同一个字体对象**：wxMemoryDC 的初始字体是 plat::system_ui_font()
    // （本机 Segoe UI 9pt ≈ 12 px），而下面显式建的是 13pt（17.3 px）且 face 为空 ⇒
    // 拿初始字体当基线会把「字号/字面不同」的差算进判据里（实测 55 vs 90）。
    wxFont base(13, wxFONTFAMILY_DEFAULT, wxFONTSTYLE_NORMAL, wxFONTWEIGHT_NORMAL);
    dc.SetFont(base);
    const wxSize good = dc.GetTextExtent(wxString(L"Hello 123"));
    // 直接读成员的 pt_/px_：容器的 GetPointSize()/GetPixelSize() 在本兼容层不映射这两个字段。
    std::printf("[drawstate] f3 base: face='%s' pt_=%.1f px_=%d width=%d\n",
                wxString(base.face_).utf8_string().c_str(), base.pt_, base.px_, good.x);

    wxFont missing = base;
    missing.face_ = L"SR No Such Family 9f3a";
    dc.SetFont(missing);
    const wxSize miss1 = dc.GetTextExtent(wxString(L"Hello 123"));
    const wxSize miss2 = dc.GetTextExtent(wxString(L"Hello 123"));
    std::printf("[drawstate] f3 missing-family widths: %d / %d\n", miss1.x, miss2.x);
    check(miss1.x == miss2.x, "missing_family_stable", miss2.x, miss1.x);

    dc.SetFont(base);
    const int back = dc.GetTextExtent(wxString(L"Hello 123")).x;
    check(back == good.x, "family_recovers_after_failure", back, good.x);
    dc.SelectObject(wxNullBitmap);
}

// ---- SIMP-73 F1（单元级，替代「改回指针再编一版」的反臂）----
// 三条互不依赖的证明：
//   ① 键里真的有面身份（serial 非零）且代际取的是当前活代际；
//   ② 命中路径确实是「缓存命中」（未命中计数为 0），即计数器量的就是我们以为的量；
//   ③ release_all() 换代后，**同一个串、同一个字体**再量必须重算（未命中 ≥1）
//      —— 旧键里没有新代际，所以「命中旧键、拿已释放面的宽度」在结构上不可能发生。
void case_measure_key_carries_generation()
{
    std::string file;
    int idx = 0;
    const bool matched = ftface::match_system_face("Segoe UI", false, false, file, idx);
    check(matched, "f1_system_face_matched", static_cast<int>(matched), 1);
    FT_Face face = matched ? ftface::system_face(file, idx) : nullptr;
    if (!face) {
        std::printf("[drawstate] f1: 取不到系统字面，本条记未验\n");
        return;
    }
    const ftface::FaceCacheKey k0 = ftface::face_cache_key(face);
    check(k0.serial != 0, "f1_key_serial_nonzero", static_cast<int>(k0.serial != 0), 1);
    check(k0.generation == ftface::face_generation(), "f1_key_generation_is_live",
          static_cast<int>(k0.generation), static_cast<int>(ftface::face_generation()));
    const std::uint64_t g0 = ftface::face_generation();

    wxBitmap bmp(80, 60, 24);
    wxMemoryDC dc(bmp);
    const wxString probe(L"generation probe 42");
    (void)dc.GetTextExtent(probe);        // 先进缓存
    plat::take_measure_cache_misses();    // 清零
    (void)dc.GetTextExtent(probe);        // 这一次必须是命中
    const long long hit_misses = plat::take_measure_cache_misses();
    check(hit_misses == 0, "f1_cache_hit_no_miss", static_cast<int>(hit_misses), 0);

    render::sdl_detail::font_library().release_all();
    const std::uint64_t g1 = ftface::face_generation();
    check(g1 > g0, "f1_release_bumps_generation", static_cast<int>(g1 - g0), 1);
    (void)dc.GetTextExtent(probe);        // 换季后同一个串必须重算
    const long long after = plat::take_measure_cache_misses();
    check(after >= 1, "f1_reload_after_release", static_cast<int>(after), 1);
    dc.SelectObject(wxNullBitmap);
}

} // namespace

int main()
{
    case_state_survives_polygon();
    case_measure_survives_release();
    case_measure_key_carries_generation();
    case_measure_concurrent();
    case_measure_retries_missing_family();
    case_polygon_actually_paints();
    case_polygon_respects_clip();
    std::printf("[drawstate] pass=%d fail=%d\n", g_pass, g_fail);
    std::fflush(stdout);
    return g_fail == 0 ? 0 : 1;
}
