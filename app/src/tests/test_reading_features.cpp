// ============================================================================
// test_reading_features.cpp —— 阅读体验功能批 E1 中性逻辑 + 真实渲染回归
//
// 覆盖：
//   F8 AutoScrollController：速度钳制/恒速步进/亚像素累积/手动暂停恢复/
//                            交互临时暂停自动恢复/底部边界安全衔接。
//   F6 compute_spread：封面单页偏移、配对计数、RTL/LTR 槽位顺序、contain 适配。
//   F18 layout_vertical：UTF-8 解码、列从右向左、列内自上而下、标点判定；
//                        经 Skia IRenderTarget 真实绘制并做像素级断言。
//   F5 compute_fxl_fit：单页/双页等比缩放与居中。
//   ReadingViewPrefs：独立 ini 持久化 roundtrip（SR_SETTINGS_DIR 隔离）。
//
// 不创建 wxApp / 不依赖 GUI；F18 像素通道走离屏 Skia 后端。
// ============================================================================
#include "reading_layout.h"
#include "render_interfaces.h"
#include "skia_backend.h"
#include "skia_metrics.h"
#include "platform.h"
#include "epub_book.h"

#include <miniz/miniz.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace {
int g_fail = 0;
void check(bool cond, const char* msg) {
    if (!cond) { std::printf("[FAIL] %s\n", msg); ++g_fail; }
}

std::string utf8_of(uint32_t cp) {
    std::string s;
    if (cp < 0x80) s.push_back(static_cast<char>(cp));
    else if (cp < 0x800) {
        s.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        s.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        s.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        s.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    return s;
}

// 统计矩形区域内暗像素（文字）数量。
int count_dark(const std::vector<uint8_t>& px, int W, int H,
               int x0, int y0, int x1, int y1) {
    int n = 0;
    x0 = std::max(0, x0); y0 = std::max(0, y0);
    x1 = std::min(W, x1); y1 = std::min(H, y1);
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            const uint8_t r = px[(static_cast<size_t>(y) * W + x) * 4 + 0];
            if (r < 140) ++n;
        }
    return n;
}

// 用 miniz 在 dir 下生成最小合法 EPUB；fxl=true 时写入
// rendition:layout=pre-paginated 与 viewport 1024x768。返回 epub 路径，失败空串。
std::string make_minimal_epub(const std::string& dir, bool fxl) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(dir, ec);
    // FXL 与流式负例用不同文件名，避免首个 EPUBBook 仍持有 zip 句柄时同路径覆写。
    const std::string path = dir + (fxl ? "/fxl.epub" : "/flow.epub");
    mz_zip_archive z{};
    if (!mz_zip_writer_init_file(&z, path.c_str(), 0)) return "";
    const std::string mimetype = "application/epub+zip";
    mz_zip_writer_add_mem(&z, "mimetype", mimetype.data(), mimetype.size(), 0);
    const std::string container =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">"
        "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" "
        "media-type=\"application/oebps-package+xml\"/></rootfiles></container>";
    mz_zip_writer_add_mem(&z, "META-INF/container.xml", container.data(),
                           container.size(), MZ_DEFAULT_LEVEL);
    const std::string layout = fxl ? "<meta property=\"rendition:layout\">pre-paginated</meta>" : "";
    const std::string viewport = fxl ? "<meta name=\"viewport\" content=\"width=1024, height=768\"/>" : "";
    const std::string opf =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\" unique-identifier=\"uid\">"
        "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\">"
        "<dc:identifier id=\"uid\">urn:uuid:test-fxl</dc:identifier>"
        "<dc:title>FXL Test</dc:title>" + layout + viewport +
        "</metadata>"
        "<manifest><item id=\"ch1\" href=\"ch1.xhtml\" media-type=\"application/xhtml+xml\"/></manifest>"
        "<spine><itemref idref=\"ch1\"/></spine></package>";
    mz_zip_writer_add_mem(&z, "OEBPS/content.opf", opf.data(), opf.size(), MZ_DEFAULT_LEVEL);
    const std::string xhtml =
        "<?xml version=\"1.0\"?><html xmlns=\"http://www.w3.org/1999/xhtml\">"
        "<body><p>FXL</p></body></html>";
    mz_zip_writer_add_mem(&z, "OEBPS/ch1.xhtml", xhtml.data(), xhtml.size(), MZ_DEFAULT_LEVEL);
    mz_zip_writer_finalize_archive(&z);
    mz_zip_writer_end(&z);
    return path;
}
}  // namespace

int main() {
    // ---------------- F8 自动滚屏状态机 ----------------
    {
        reading::AutoScrollController c;
        c.set_speed_px_per_sec(99999.0f);
        check(c.speed_px_per_sec() == 4000.0f, "F8 speed clamped upper");
        c.set_speed_px_per_sec(-5.0f);
        check(c.speed_px_per_sec() == 0.0f, "F8 speed clamped lower");
        c.set_speed_px_per_sec(200.0f);

        // 未启用：不滚动。
        auto t0 = c.tick(0.1, 1000, 600, 2000, 0);
        check(t0.dy == 0.0f && t0.paused, "F8 disabled yields no dy");

        c.set_enabled(true);
        auto t1 = c.tick(0.1, 1000, 600, 2000, 0);
        check(t1.dy == 20.0f, "F8 constant speed 200px/s * 0.1s = 20px");
        auto t2 = c.tick(0.1, 1100, 600, 2000, 20);
        check(t2.dy == 20.0f, "F8 second tick accumulates");

        // 手动暂停/恢复。
        c.pause();
        auto t3 = c.tick(0.1, 1200, 600, 2000, 40);
        check(t3.paused && t3.dy == 0.0f, "F8 manual pause stops dy");
        c.resume();
        auto t4 = c.tick(0.1, 1300, 600, 2000, 40);
        check(!t4.paused && t4.dy == 20.0f, "F8 resume restores dy");

        // 交互临时暂停：2.5s 内暂停，超时自动恢复。
        c.note_interaction(2000);
        auto t5 = c.tick(0.5, 2300, 600, 2000, 60);
        check(t5.paused && t5.dy == 0.0f, "F8 interaction pauses within window");
        auto t6 = c.tick(0.1, 4600, 600, 2000, 60);
        check(!t6.paused, "F8 interaction auto-resumes after idle window");

        // 底部边界：到达 maxScroll 时 hit_bottom 且不越界。
        // 注：tick 对 dt>0.1s 做防卡顿钳制，故用 1000px/s * 0.1s = 100px 单帧抵达剩余 100px。
        c.reset(); c.set_enabled(true); c.set_speed_px_per_sec(1000.0f);
        auto t7 = c.tick(0.1, 5000, 600, 1000, 300);  // maxScroll=400, remain=100
        check(t7.hit_bottom && t7.dy == 100.0f, "F8 clamps at bottom and signals");
        auto t8 = c.tick(0.1, 5100, 600, 1000, 400);
        check(t8.hit_bottom && t8.dy == 0.0f, "F8 at bottom yields zero dy + signal");
    }

    // ---------------- F6 双页几何 ----------------
    {
        // 封面偏移配对：0 单独，其后 (1,2)(3,4)...
        check(reading::spread_count(10, true) == 6, "F6 cover spread count n=10");
        check(reading::first_page_of_spread(0, true) == 0, "F6 cover spread0 first=0");
        check(reading::first_page_of_spread(1, true) == 1, "F6 cover spread1 first=1");
        check(reading::first_page_of_spread(2, true) == 3, "F6 cover spread2 first=3");
        check(reading::first_page_of_spread(5, true) == 9, "F6 cover spread5 first=9");
        check(reading::spread_index_for_page(0, true) == 0, "F6 page0 -> spread0");
        check(reading::spread_index_for_page(1, true) == 1, "F6 page1 -> spread1");
        check(reading::spread_index_for_page(2, true) == 1, "F6 page2 -> spread1");
        check(reading::spread_index_for_page(9, true) == 5, "F6 page9 -> spread5");

        // 无封面：(0,1)(2,3)...
        check(reading::spread_count(10, false) == 5, "F6 plain spread count n=10");
        check(reading::first_page_of_spread(1, false) == 2, "F6 plain spread1 first=2");

        // LTR：较小页在左槽。
        auto ltr = reading::compute_spread(4, 800, 600, 0.75f, false, false, false, 0);
        check(ltr.slots.size() == 2, "F6 LTR spread has 2 slots");
        check(ltr.slots[0].page == 0 && ltr.slots[1].page == 1, "F6 LTR page order");
        check(ltr.slots[0].x < ltr.slots[1].x, "F6 LTR first page on left");

        // RTL：较小页在先读位（右槽）。
        auto rtl = reading::compute_spread(4, 800, 600, 0.75f, false, true, false, 0);
        check(rtl.slots.size() == 2, "F6 RTL spread has 2 slots");
        check(rtl.slots[0].page == 0 && rtl.slots[1].page == 1, "F6 RTL page order");
        check(rtl.slots[0].x > rtl.slots[1].x, "F6 RTL first page on right");

        // 封面单页：spread0 仅 1 槽且为封面。
        auto cov = reading::compute_spread(10, 800, 600, 0.75f, true, false, false, 0);
        check(cov.slots.size() == 1 && cov.slots[0].cover, "F6 cover single slot");
        check(cov.slots[0].page == 0, "F6 cover slot page0");

        // 末页奇数：单页槽不越界。
        auto last = reading::compute_spread(3, 800, 600, 0.75f, false, false, false, 1);
        check(last.slots.size() == 1 && last.slots[0].page == 2, "F6 odd last page single");

        // contain 适配：宽页（aspect=2）按槽宽适配，高度居中。
        auto wide = reading::compute_spread(4, 800, 600, 2.0f, false, false, false, 0);
        check(wide.slots[0].w <= 390.0f + 0.5f, "F6 wide page fits slot width");
        check(wide.slots[0].h <= 580.0f + 0.5f, "F6 wide page fits slot height");
        check(wide.slots[0].y >= 10.0f, "F6 wide page vertically centered");

        // 适宽模式：高页按槽高 contain，不裁切。
        auto tall = reading::compute_spread(4, 800, 600, 0.5f, false, false, true, 0);
        check(tall.slots[0].h <= 580.0f + 0.5f, "F6 fit-width tall page within height");

        // F6 EPUB 流式双栏：连续文档复用两等宽槽（aspect=0 填满槽），LTR/RTL 槽位序正确。
        auto flowL = reading::compute_spread(2, 800, 600, 0.0f, false, false, false, 0);
        check(flowL.slots.size() == 2, "F6 flow dual has 2 column slots");
        check(std::abs(flowL.slots[0].w - 385.0f) < 0.5f, "F6 flow column width ~half (385)");
        check(flowL.slots[0].x < flowL.slots[1].x, "F6 flow LTR first column on left");
        auto flowR = reading::compute_spread(2, 800, 600, 0.0f, false, true, false, 0);
        check(flowR.slots[0].x > flowR.slots[1].x, "F6 flow RTL first column on right");
    }

    // ---------------- F18 竖排布局 + 真实 Skia 像素 ----------------
    {
        const std::string utf8 =
            "天地玄黄宇宙洪荒日月盈昃辰宿列张寒来暑往秋收冬藏闰馀成岁律吕调阳云腾致雨露结为霜";
        std::u32string text = reading::decode_utf8(utf8);
        check(text.size() == utf8.size() / 3, "F18 UTF-8 decode length");
        check(reading::is_cjk_punctuation(U'。'), "F18 CJK period recognized");
        check(reading::is_cjk_punctuation(U'，'), "F18 CJK comma recognized");
        check(!reading::is_cjk_punctuation(U'A'), "F18 latin not punctuation");

        const float W = 400.0f, H = 600.0f;
        auto layout = reading::layout_vertical(text, 300.0f, 24.0f, 1.8f, 12.0f, W - 10.0f);
        check(layout.columns.size() >= 3, "F18 text flows into multiple columns");
        // 列从右向左：index 0（首列）x 最大，其后严格递减。
        bool rtlOrder = true;
        for (size_t i = 1; i < layout.columns.size(); ++i)
            if (layout.columns[i].x >= layout.columns[i - 1].x) rtlOrder = false;
        check(rtlOrder, "F18 columns ordered right-to-left");
        // 列内字形自上而下：y 单调不减。
        bool topDown = true;
        for (const auto& col : layout.columns)
            for (size_t i = 1; i < col.glyphs.size(); ++i)
                if (col.glyphs[i].y < col.glyphs[i - 1].y) topDown = false;
        check(topDown, "F18 glyphs flow top-to-bottom within column");
        check(!layout.columns[0].glyphs.empty(), "F18 first (rightmost) column has glyphs");

        // 真实离屏 Skia 绘制并做像素断言。
        auto metrics = render::create_skia_metrics();
        auto target = render::create_skia_target(static_cast<int>(W), static_cast<int>(H));
        check(metrics && target, "F18 skia metrics/target created");
        if (metrics && target) {
            litehtml::font_description fd;
            fd.family = "sans-serif";
            fd.size = 24.0f;
            fd.weight = 400;
            litehtml::font_metrics fm{};
            litehtml::uint_ptr hf = metrics->create_font(fd, &fm);
            check(hf != 0, "F18 font handle created");

            target->begin(static_cast<int>(W), static_cast<int>(H));
            target->clear_background(litehtml::web_color(255, 255, 255, 255));
            const litehtml::web_color ink(0, 0, 0, 255);
            for (const auto& col : layout.columns) {
                for (const auto& g : col.glyphs) {
                    const std::string ch = utf8_of(g.cp);
                    litehtml::position pos(g.x, g.y, 24.0f, 24.0f);
                    target->draw_text(hf, ch.c_str(), ink, pos);
                }
            }
            target->end();

            const auto& px = target->rgba();
            check(px.size() == static_cast<size_t>(W) * H * 4, "F18 pixel buffer size");
            // 最右列带（首列 x≈366..390）应有墨迹；左侧空白带（x<80）应无墨迹。
            const int rightInk = count_dark(px, (int)W, (int)H, 350, 0, 395, 300);
            const int leftInk = count_dark(px, (int)W, (int)H, 0, 0, 80, 300);
            check(rightInk > 20, "F18 rightmost column actually rasterized ink");
            check(leftInk == 0, "F18 left empty region stays blank (RTL columns)");
            metrics->delete_font(hf);
        }

        // 换行强制换列。
        auto br = reading::layout_vertical(U"甲乙\n丙丁", 1000.0f, 24.0f, 1.8f, 12.0f, 390.0f);
        check(br.columns.size() == 2, "F18 newline breaks column");
    }

    // ---------------- F5 FXL 适配 ----------------
    {
        // 单页 contain：视口扣 10px 边距后 780x580，scale=min(0.78,0.725)=0.725。
        auto single = reading::compute_fxl_fit(1000.0f, 800.0f, 800.0f, 600.0f, false);
        check(std::abs(single.scale - 0.725f) < 1e-4f, "F5 single fit scale=min(0.78,0.725)=0.725");
        check(std::abs(single.page_h - 580.0f) < 1e-3f, "F5 single page height fits slot");
        check(single.draw_x >= 0.0f && single.draw_y >= 0.0f, "F5 single centered origin");

        auto dual = reading::compute_fxl_fit(1000.0f, 800.0f, 800.0f, 600.0f, true);
        check(dual.dual, "F5 dual flag");
        check(std::abs(dual.scale - 0.385f) < 1e-3f, "F5 dual scale fits half-width slot");
        check(dual.page_w <= dual.slot_w + 0.5f, "F5 dual page within slot width");

        auto bad = reading::compute_fxl_fit(0.0f, 0.0f, 800.0f, 600.0f, false);
        check(bad.scale == 1.0f, "F5 invalid page size falls back scale 1");
    }

    // ---------------- F5 EPUB FXL 元数据真实解析 ----------------
    {
        const std::string dir = plat::temp_dir() + "sr_e1_fxl_epub";
        const std::string fxlPath = make_minimal_epub(dir, true);
        check(!fxlPath.empty(), "F5 夹具 FXL EPUB 生成");
        EPUBBook book;
        check(book.load(fxlPath), "F5 EPUBBook::load 成功");
        check(book.is_fxl(), "F5 识别 rendition:layout=pre-paginated");
        float pw = 0.0f, ph = 0.0f;
        check(book.get_fxl_page_size(pw, ph) && pw > 1000.0f && ph > 700.0f,
              "F5 viewport 原始版面尺寸解析为 1024x768");

        const std::string flowPath = make_minimal_epub(dir, false);
        EPUBBook flow;
        check(flow.load(flowPath) && !flow.is_fxl(), "F5 流式 EPUB 不误判为 FXL");
        float fw = 0.0f, fh = 0.0f;
        check(!flow.get_fxl_page_size(fw, fh), "F5 流式 EPUB 无 viewport 尺寸");

        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    // ---------------- ReadingViewPrefs 持久化 ----------------
    {
        const std::string dir =
            plat::temp_dir() + "sr_e1_reading_prefs_" + std::to_string(
                std::hash<std::string>{}(plat::temp_dir()));
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        plat::set_env("SR_SETTINGS_DIR", dir.c_str());

        reading::ReadingViewPrefs p;
        check(!p.two_page && !p.vertical && p.fxl_dual, "Prefs defaults (fxl_dual on)");
        p.two_page = true;
        p.vertical = true;
        p.fxl_dual = false;
        p.save();

        reading::ReadingViewPrefs p2 = reading::ReadingViewPrefs::load();
        check(p2.two_page && p2.vertical && !p2.fxl_dual, "Prefs ini roundtrip");

        // 损坏/缺键文件不崩溃，回落默认。
        plat::set_env("SR_SETTINGS_DIR", (dir + "_missing").c_str());
        reading::ReadingViewPrefs p3 = reading::ReadingViewPrefs::load();
        check(!p3.two_page && p3.fxl_dual, "Prefs missing file falls back defaults");
    }

    if (g_fail != 0) {
        std::printf("[FAIL] test_reading_features: %d check(s) failed\n", g_fail);
        return 1;
    }
    std::printf("[PASS] test_reading_features\n");
    return 0;
}
