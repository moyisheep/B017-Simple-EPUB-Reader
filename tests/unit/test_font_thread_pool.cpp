// ============================================================
// test_font_thread_pool.cpp —— 字体服务重构 S2：线程局部 face 池回归
//
// 断言：
//   1) 同一 canonical 字面在同线程内复用同一个克隆；不同线程各自持有不同 FT_Face。
//   2) 克隆面的 shaping 结果与 canonical 完全一致（scale/char map 等价）。
//   3) 每线程上限生效：超出后池内数量不增长（LRU 淘汰）。
//   4) 并发测量/绘制（各线程用自己的 target）无崩溃，宽度与单线程一致。
//   5) 线程 face 总数被登记（release_all 有唯一所有权可释放）。
// ============================================================
#include "../Render/SdlBackend.h"
#include "../Render/SdlFont.h"

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace sd = render::sdl_detail;

static int g_fail = 0;
static int g_pass = 0;

static void check(bool ok, const char* what)
{
    if (ok) { ++g_pass; }
    else { std::printf("[FAIL] %s\n", what); ++g_fail; }
}

static FT_Face match_face(const char* family)
{
    render::sdl_detail::FontLibrary& lib = render::sdl_detail::font_library();
    std::string file;
    int idx = 0;
    if (!lib.match_system(family, false, false, file, idx)) return nullptr;
    return lib.system_face(file, idx);
}

int main()
{
    FT_Face serif = match_face("serif");
    FT_Face mono = match_face("monospace");
    FT_Face sans = match_face("sans-serif");
    check(serif != nullptr, "match serif");
    check(mono != nullptr, "match monospace");
    check(sans != nullptr, "match sans-serif");
    if (!serif || !mono || !sans) {
        std::printf("test_font_thread_pool: 系统字体不足，跳过其余断言\n");
        return g_fail ? 1 : 0;
    }

    const char* kText = "Thread pool shaping 中文混排 0123456789";
    const float kPx = 18.0f;
    const float refW = sd::shape_width(serif, kText, std::char_traits<char>::length(kText), kPx);
    check(refW > 0.0f, "canonical shape_width > 0");

    // ---- 1) 同线程复用 + 跨线程独立 + 2) 宽度一致 ----
    std::atomic<int> threadErr{0};
    std::atomic<int> distinctFaces{0};
    std::vector<FT_Face> seen(4, nullptr);
    std::vector<std::thread> pool;
    for (int t = 0; t < 4; ++t) {
        pool.emplace_back([&, t] {
            sd::set_thread_face_pool_limit(8);
            FT_Face a = sd::thread_face(serif);
            FT_Face b = sd::thread_face(serif);
            if (!a || a != b) threadErr.fetch_add(1);
            seen[static_cast<std::size_t>(t)] = a;
            const float w = sd::shape_width(a, kText, std::char_traits<char>::length(kText), kPx);
            if (std::abs(w - refW) > 0.01f) threadErr.fetch_add(1);
            // 4) 各线程自己的绘制目标：并发绘制不与他人共享 face
            auto rt = render::create_sdl_target(64, 32);
            rt->begin(64, 32);
            rt->clear_background(litehtml::web_color{255, 255, 255, 255});
            rt->fill_rect(0, 0, 8, 8, litehtml::web_color{255, 0, 0, 255});
            rt->end();
            if (rt->rgba().size() != 64u * 32u * 4u) threadErr.fetch_add(1);
        });
    }
    for (auto& th : pool) th.join();
    check(threadErr.load() == 0, "并发：同线程复用、跨线程宽度一致、绘制无异常");

    // 跨线程拿到的是不同 FT_Face（克隆），且都非空
    int distinct = 0;
    for (int i = 0; i < 4; ++i)
        for (int j = i + 1; j < 4; ++j)
            if (seen[static_cast<std::size_t>(i)] != seen[static_cast<std::size_t>(j)]) ++distinct;
    check(distinct > 0, "不同线程持有不同的线程 face");
    check(sd::thread_face_total_count() >= 2, "线程 face 已登记到全局表（release_all 可释放）");

    // ---- 3) 每线程上限（LRU 淘汰）----
    {
        sd::set_thread_face_pool_limit(2);
        sd::thread_face(serif);
        sd::thread_face(mono);
        sd::thread_face(sans);
        check(sd::thread_face_pool_size() <= 2, "每线程 face 池上限生效（LRU 淘汰）");
        // 关池后退回 canonical：不应崩溃，宽度仍正确
        sd::set_thread_face_pool_limit(0);
        FT_Face shared = sd::thread_face(serif);
        check(shared == serif, "池关闭时退回 canonical face");
        const float w = sd::shape_width(shared, kText, std::char_traits<char>::length(kText), kPx);
        check(std::abs(w - refW) < 0.01f, "退回 canonical 后宽度一致");
        sd::set_thread_face_pool_limit(8);
    }

    check(sd::thread_face(nullptr) == nullptr, "thread_face(nullptr) == nullptr");

    // 进程退出由 FontLibrary::release_all 统一释放线程 face（font_face_lifetime 用例覆盖
    // 退出不重复释放）；此处只确认当前线程池仍可用。
    check(sd::thread_face_pool_size() > 0, "主线程池非空");

    if (g_fail) {
        std::printf("test_font_thread_pool: %d FAILED\n", g_fail);
        return 1;
    }
    std::printf("test_font_thread_pool: %d checks passed\n", g_pass);
    return 0;
}
