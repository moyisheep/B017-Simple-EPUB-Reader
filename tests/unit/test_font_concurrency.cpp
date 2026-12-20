// ============================================================
// test_font_concurrency.cpp —— 字体服务重构 S3：线程字面下的并发排版/绘制回归
//
// 断言：
//   1) 4 线程各自反复「排版 + 绘制到自己的 target」，产物与单线程基准逐字节一致
//      （线程字面等价 → 不能出现任何字形/宽度差异）。
//   2) 并发期间不崩溃、不死锁（全局 ft_mutex 已从绘制/测量路径撤出）。
//   3) 结束后线程 face 池仍受上限约束（无随调用次数增长的泄漏）。
// ============================================================
#include "../Platform/OutputDir.h"
#include "../Render/HeadlessRenderer.h"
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

// FNV-1a：整幅 PPM 的指纹，用于跨线程逐字节比对。
static std::uint64_t fingerprint(const std::vector<std::uint8_t>& bytes)
{
    std::uint64_t h = 1469598103934665603ull;
    for (std::uint8_t b : bytes) { h ^= b; h *= 1099511628211ull; }
    return h;
}

static std::vector<std::uint8_t> read_file(const std::string& path)
{
    std::vector<std::uint8_t> out;
    if (FILE* f = std::fopen(path.c_str(), "rb")) {
        std::uint8_t chunk[64 * 1024];
        std::size_t n = 0;
        while ((n = std::fread(chunk, 1, sizeof(chunk), f)) > 0) out.insert(out.end(), chunk, chunk + n);
        std::fclose(f);
    }
    return out;
}

int main()
{
    const char* kHtml =
        "<html><body style='background:#ffffff;color:#202020;font-size:17px;padding:10px'>"
        "<h2>并发排版 concurrency</h2>"
        "<p>Mixed 中文 and Latin text 0123456789, punctuation ,.;:!? 混排回归。</p>"
        "<p>Second paragraph 第二段 - with faux <b>bold</b> and <i>italic</i> runs.</p>"
        "</body></html>";

    std::string dir = plat::output_dir("font-concurrency").string();
    std::string ref_path = dir + "/font_concurrency_ref.ppm";
    if (!render::render_html_to_ppm(kHtml, ref_path, 560, 220, nullptr,
                                    render::HeadlessBackend::Skia)) {
        std::printf("test_font_concurrency: reference render failed\n");
        return 1;
    }
    const std::vector<std::uint8_t> ref_bytes = read_file(ref_path);
    const std::uint64_t ref_hash = fingerprint(ref_bytes);
    check(!ref_bytes.empty(), "参考渲染产物非空");

    constexpr int kThreads = 4;
    constexpr int kRounds = 8;
    std::atomic<int> mismatch{0};
    std::atomic<int> renderFail{0};
    std::vector<std::thread> workers;
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&, t] {
            for (int r = 0; r < kRounds; ++r) {
                const std::string path = dir + "/font_concurrency_" +
                                         std::to_string(t) + ".ppm";
                if (!render::render_html_to_ppm(kHtml, path, 560, 220, nullptr,
                                                render::HeadlessBackend::Skia)) {
                    renderFail.fetch_add(1);
                    continue;
                }
                const std::vector<std::uint8_t> bytes = read_file(path);
                if (fingerprint(bytes) != ref_hash) mismatch.fetch_add(1);
            }
        });
    }
    for (std::thread& worker : workers) worker.join();

    check(renderFail.load() == 0, "并发渲染全部成功");
    check(mismatch.load() == 0, "并发产物与单线程基准逐字节一致");
    check(sd::thread_face_total_count() <= 64, "线程 face 总数受全局上限约束");

    if (g_fail) {
        std::printf("test_font_concurrency: %d FAILED\n", g_fail);
        return 1;
    }
    std::printf("test_font_concurrency: %d passed\n", g_pass);
    return 0;
}
