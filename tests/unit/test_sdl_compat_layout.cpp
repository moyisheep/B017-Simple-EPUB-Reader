// ============================================================
// test_sdl_compat_layout.cpp —— SDL 兼容层 sizer 布局回归
//
// 锁定 wxBoxSizer 的一条语义：proportion > 0（可伸缩）项的最小长度来自
// 「显式 MinSize / 子 sizer 的 CalcMin」，**不含该窗口的当前尺寸**。
//
// 背景（SIMP-16）：旧实现用 GetBestSize() 求可伸缩项下限，而
// wxWindow::DoGetBestSize() 对没设 best 的普通窗口回落到 impl_->rect（当前矩形）。
// 于是布局成了单向棘轮：容器变宽后子窗跟着变宽，之后容器再变窄，子窗宽度仍是
// 曾经的最大值。落到界面上就是「目录展开后正文偏右」——目录 220 DIP 从左侧插入后
// 画布容器由 1024 收窄到 804，画布却停在 1008，正文按 1008 居中，相对可见区偏右
// (1008-788)/2 = 110 DIP。
//
// 用例：
//   1. 变宽：1000 → 1200，可伸缩子窗跟随（不应被旧的 1000 卡住）
//   2. 变窄：1200 → 700 → 400，可伸缩子窗必须缩到「容器宽 - 固定项」（棘轮回归点）
//   3. 显式 MinSize 仍生效：可伸缩子窗的最小值取 MinSize，不受当前尺寸影响
//   4. 反复开合 5 次不累积偏移（对应目录展开/收起的现场操作）
//   5. 反向用例：固定项（proportion = 0）宽度只由 best/min 决定，不随容器变化
//
// 注：本测试刻意不析构窗口（进程退出即回收）。wxWindow 析构会连锁删除子窗，而
// 兼容层的 sizer 仍持有这些指针，析构路径与被测的布局语义无关，没必要踩。
// ============================================================
#include <cstdio>

#include "SdlCompatInternal.h"

// sdl_compat 静态库整对象链接会带进 SdlCompatCore.cpp 的 wxEntry，它引用应用侧
// 的 wxCreateApp；本测试不进入 wxEntry，占位实现满足链接即可（同 test_sdl_compat_pixels）。
wxApp* wxCreateApp() { return nullptr; }

namespace {

int g_fail = 0;
int g_pass = 0;

void check(bool ok, const char* what, int got, int want)
{
    if (ok) {
        ++g_pass;
        return;
    }
    std::printf("[FAIL] %s (got %d, want %d)\n", what, got, want);
    std::fflush(stdout);
    ++g_fail;
}

// 造一个「横向容器 + 一个可伸缩子窗 + 一个固定宽子窗」的布局（1000x200 起步）。
struct Row {
    wxWindow* host = nullptr;
    wxWindow* stretch = nullptr;
    wxWindow* fixed = nullptr;
};

Row* make_row(int fixed_width)
{
    Row* row = new Row();
    row->host = new wxWindow(nullptr, wxID_ANY);
    row->fixed = new wxWindow(row->host, wxID_ANY);
    row->fixed->SetMinSize(wxSize(fixed_width, 0));
    row->stretch = new wxWindow(row->host, wxID_ANY);
    auto* sizer = new wxBoxSizer(wxHORIZONTAL);
    sizer->Add(row->stretch, 1, wxEXPAND);
    sizer->Add(row->fixed, 0, wxEXPAND);
    row->host->SetSizer(sizer);
    return row;
}

void resize(Row* row, int w) { row->host->SetSize(wxRect(0, 0, w, 200)); }

// 1/2：可伸缩项必须随容器双向变化（旧实现只能变宽，缩不回去）。
void test_stretch_tracks_both_ways()
{
    Row* row = make_row(16);
    resize(row, 1000);
    check(row->stretch->GetSize().x == 984, "stretch 首次布局：1000 - 16", row->stretch->GetSize().x, 984);

    resize(row, 1200);
    check(row->stretch->GetSize().x == 1184, "stretch 变宽跟随：1200 - 16", row->stretch->GetSize().x, 1184);

    // 棘轮回归点：旧实现此处仍为 1184。
    resize(row, 700);
    check(row->stretch->GetSize().x == 684, "stretch 变窄必须跟随：700 - 16", row->stretch->GetSize().x, 684);

    resize(row, 400);
    check(row->stretch->GetSize().x == 384, "stretch 连续收窄：400 - 16", row->stretch->GetSize().x, 384);
}

// 3：显式 MinSize 是下限，但不参与「记住历史最大宽度」。
void test_declared_min_size_is_the_floor()
{
    Row* row = make_row(16);
    row->stretch->SetMinSize(wxSize(500, 0));
    resize(row, 1000);
    check(row->stretch->GetSize().x == 984, "MinSize 小于可用宽时按可用宽铺满", row->stretch->GetSize().x, 984);

    resize(row, 300);
    check(row->stretch->GetSize().x == 500, "MinSize 大于可用宽时按下限保留", row->stretch->GetSize().x, 500);
}

// 4：反复开合（模拟目录展开/收起 5 次）不得累积偏移——每次布局只由容器当前宽度决定。
void test_repeated_toggle_has_no_drift()
{
    Row* row = make_row(16);
    for (int i = 1; i <= 5; ++i) {
        resize(row, 1000);   // 目录收起：容器全宽
        check(row->stretch->GetSize().x == 984, "第 N 次收起：画布 1000 - 16", row->stretch->GetSize().x, 984);
        resize(row, 804);    // 目录展开：容器让出 220
        check(row->stretch->GetSize().x == 788, "第 N 次展开：画布 804 - 16", row->stretch->GetSize().x, 788);
    }
}

// 5：固定项宽度不随容器变化（反向用例，锁住「只有可伸缩项改写下限口径」）。
void test_fixed_item_is_stable()
{
    Row* row = make_row(16);
    resize(row, 1000);
    const int w0 = row->fixed->GetSize().x;
    resize(row, 1600);
    check(row->fixed->GetSize().x == w0, "固定项宽度不随容器变大而变", row->fixed->GetSize().x, w0);
    resize(row, 300);
    check(row->fixed->GetSize().x == w0, "固定项宽度不随容器变小而变", row->fixed->GetSize().x, w0);
}

}  // namespace

int main()
{
    test_stretch_tracks_both_ways();
    test_declared_min_size_is_the_floor();
    test_repeated_toggle_has_no_drift();
    test_fixed_item_is_stable();

    std::printf("sdl_compat_layout: %d passed, %d failed\n", g_pass, g_fail);
    std::fflush(stdout);
    return g_fail == 0 ? 0 : 1;
}
