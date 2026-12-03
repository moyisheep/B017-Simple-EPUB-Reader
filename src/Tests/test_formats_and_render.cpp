#include "../Render/HeadlessRenderer.h"
#include "../App/AppSettings.h"
#include "../Core/Theme.h"
#include "../Core/Lang.h"
#include "../Book/TextUtil.h"
#include "../Platform/Platform.h"

#include "../Book/TxtBook.h"
#include "../Book/HtmlBook.h"
#include "../Book/MobiBook.h"
#include "../Book/CHMBook.h"
#include "../Book/CbrBook.h"
// DJVUBook.h 仅依赖标准头（miniz/stb 是其 .cpp 的私有依赖，core 已无条件编译该 TU），
// 这里直接包含；对应分区在 fixture 缺失时打印 [SKIP]。
#include "../Book/DjvuBook.h"
#include "../Book/PdfBook.h"

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

AppSettings g_cfg;

// fixture 目录：argv[1] > SR_TEST_FIXTURES > <temp>/sr_test_fixtures。
// 产物目录：SR_TEST_OUT > <cwd>/test-output。产物保留，测试不做删除。
static bool dir_exists(const std::string& p) {
    std::error_code ec;
    return std::filesystem::exists(p, ec);
}

static std::string wrap_theme_html(const std::string& body_html, int theme_id, const std::string& label) {
    theme::apply(theme_id);
    const ColorRGBA8 bg = theme::current().window_bg;
    const ColorRGBA8 fg = theme::current().text_primary;
    auto hex_rgb = [](const ColorRGBA8& c) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "#%02x%02x%02x", c.r, c.g, c.b);
        return std::string(buf);
    };
    const std::string bg_hex = hex_rgb(bg);
    const std::string fg_hex = hex_rgb(fg);
    const std::string card_bg = (theme_id == theme::DARK) ? "#2b2b2b" :
                                (theme_id == theme::SEPIA) ? "#eee0c5" : "#f2f5fa";
    const std::string border_c = (theme_id == theme::DARK) ? "#555555" : "#b8c4d4";

    return "<!DOCTYPE html><html><head><meta charset='utf-8'><style>"
           "body{margin:16px;background:" + bg_hex + ";color:" + fg_hex + ";font-family:sans-serif;font-size:16px;}"
           "h1{font-size:22px;border-bottom:2px solid " + border_c + ";padding-bottom:6px;}"
           ".box{background:" + card_bg + ";border:1px solid " + border_c + ";padding:10px;margin:10px 0;}"
           "</style></head><body>"
           "<div class='box'><strong>Theme: " + label + "</strong></div>" +
           body_html + "</body></html>";
}

int main_impl(const std::vector<std::string>& args);

int main(int argc, char** argv) {
    return main_impl(std::vector<std::string>(argv, argv + argc));
}

int main_impl(const std::vector<std::string>& args) {
    const std::string fix = [&args] {
        std::filesystem::path p;
        if (args.size() > 1) p = std::filesystem::path(args[1]);
        else if (const char* env = std::getenv("SR_TEST_FIXTURES")) p = std::filesystem::path(env);
        else p = std::filesystem::temp_directory_path() / "sr_test_fixtures";
        std::error_code ec;
        std::filesystem::create_directories(p, ec);
        return p.string();
    }();
    const std::string out = [&] {
        std::filesystem::path p;
        if (const char* env = std::getenv("SR_TEST_OUT")) p = std::filesystem::path(env);
        else p = std::filesystem::current_path() / "test-output";
        std::error_code ec;
        std::filesystem::create_directories(p, ec);
        return p.string();
    }();
    std::cout << "fixtures: " << fix << "\n  outputs: " << out << "\n";

    // 1. TXTBook
    if (dir_exists(fix + "/sample.txt")) {
        TextBook tb;
        assert(tb.load(fix + "/sample.txt"));
        assert(tb.get_spine().size() >= 2);
        assert(!tb.get_ocf_package().toc.empty());
        // get_total_words() is optional (base returns 0 if not overridden)
        const std::string ch0 = tb.get_string(tb.get_spine()[0].href);
        const std::string ch1 = tb.get_string(tb.get_spine()[1].href);
        assert(ch0.find("SimpleReader is a lightweight multi-format reader.") != std::string::npos);
        assert(ch1.find("Second chapter content") != std::string::npos);
        assert(render::render_html_to_ppm(ch0, out + "/01_txt_ch1.ppm", 720, 480));
        std::cout << "[PASS] TXTBook: spine=" << tb.get_spine().size()
                  << " toc=" << tb.get_ocf_package().toc.size()
                  << " words=" << tb.get_total_words() << "\n";
    } else {
        std::cout << "[SKIP] TXTBook (no " << fix << "/sample.txt)\n";
    }

    // 2. HtmlBook
    if (dir_exists(fix + "/sample.html")) {
        HtmlBook hb;
        assert(hb.load(fix + "/sample.html"));
        assert(!hb.get_spine().empty());
        const std::string html = hb.get_string(hb.get_spine()[0].href);
        assert(html.find("SimpleReader HTML") != std::string::npos);
        assert(render::render_html_to_ppm(html, out + "/02_html.ppm", 720, 560));
        std::cout << "[PASS] HtmlBook: title=\"" << hb.get_title() << "\"\n";
    } else {
        std::cout << "[SKIP] HtmlBook (no " << fix << "/sample.html)\n";
    }

    // 3. MOBIBook
    if (dir_exists(fix + "/sample.mobi")) {
        mobi::MobiBook mb;
        if (!mb.load(fix + "/sample.mobi")) {
            std::cerr << "[FAIL] MOBIBook load error: " << mb.get_error() << "\n";
            return 1;
        }
        assert(!mb.get_spine().empty());
        const std::string html = mb.get_string(mb.get_spine()[0].href);
        assert(html.find("MOBI Parser") != std::string::npos);
        assert(render::render_html_to_ppm(html, out + "/03_mobi.ppm", 720, 480));
        std::cout << "[PASS] MOBIBook: title=\"" << mb.get_title()
                  << "\" author=\"" << mb.get_author()
                  << "\" spine=" << mb.get_spine().size() << "\n";
    } else {
        std::cout << "[SKIP] MOBIBook (no " << fix << "/sample.mobi)\n";
    }

    // 4. CHMBook
    if (dir_exists(fix + "/sample.chm")) {
        CHMBook cb;
        if (!cb.load(fix + "/sample.chm")) {
            std::cerr << "[FAIL] CHMBook load error: " << cb.get_error() << "\n";
            return 1;
        }
        assert(!cb.get_spine().empty());
        const std::string html = cb.get_string(cb.get_spine()[0].href);
        assert(html.find("CHM Format Test") != std::string::npos);
        assert(render::render_html_to_ppm(html, out + "/04_chm.ppm", 720, 480));
        std::cout << "[PASS] CHMBook: spine=" << cb.get_spine().size()
                  << " toc=" << cb.get_ocf_package().toc.size() << "\n";
    } else {
        std::cout << "[SKIP] CHMBook (no " << fix << "/sample.chm)\n";
    }

    // 5. CBRBook (RAR4 Store)
    if (dir_exists(fix + "/sample.cbr")) {
        CBRBook cbr;
        if (!cbr.load(fix + "/sample.cbr")) {
            std::cerr << "[FAIL] CBRBook load error: " << cbr.get_error() << "\n";
            return 1;
        }
        assert(cbr.is_paged());
        assert(cbr.get_spine().size() == 1);
        const std::string phtml = cbr.get_string(cbr.get_spine()[0].href);
        assert(phtml.find("#img=1") != std::string::npos);
        const auto png = cbr.get_binary("", "#img=1");
        assert(png.size() > 8 && png[0] == 0x89 && png[1] == 'P' && png[2] == 'N' && png[3] == 'G');
        std::ofstream pf(out + "/05_cbr_extracted.png", std::ios::binary);
        pf.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
        std::cout << "[PASS] CBRBook: spine=" << cbr.get_spine().size()
                  << " extracted_png_bytes=" << png.size() << "\n";
    } else {
        std::cout << "[SKIP] CBRBook (no " << fix << "/sample.cbr)\n";
    }

    // 6. DJVUBook
    if (dir_exists(fix + "/sample.djvu")) {
        DjVuBook djvu;
        if (!djvu.load(fix + "/sample.djvu")) {
            std::cerr << "[FAIL] DJVUBook load error: " << djvu.get_error() << "\n";
            return 1;
        }
        assert(djvu.is_paged());
        assert(djvu.get_spine().size() == 1);
        const std::string html = djvu.get_string(djvu.get_spine()[0].href);
        assert(!html.empty());
        {
            const auto png = djvu.get_binary("", "#page=1");
            std::ofstream pf(out + "/djvu_page1.png", std::ios::binary);
            pf.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
            std::ofstream hf(out + "/djvu_page1.html", std::ios::binary);
            hf << html;
            render::render_html_to_ppm(html, out + "/djvu_page1.ppm", 800, 1000);
            // A5 4a：注入 book provider，离屏走后端解码→合成→读回，隔离 Skia 合成层与
            // GUI 上屏通道；落盘 PNG 供像素复核（编码层 PNG 为 djvu_page1.png）。
            auto djvu_provider = [&](const std::string& url) {
                return djvu.get_binary("", url);
            };
            render::render_html_to_png(html, out + "/djvu_page1_offscreen.png", 800, 1000,
                                       djvu_provider);
            std::cout << "[PASS] DJVUBook: spine=" << djvu.get_spine().size()
                      << " version=" << djvu.get_version()
                      << " page1_png_bytes=" << png.size() << "\n";
        }
        // C 批划选接入：get_page_text_lines 查询接口。fixture 无 zone 数据时
        // 返回 false（保持既有空行为）；有 zone 时行矩形必须落在 [0,1] 且带文本。
        {
            std::vector<sel::PageTextLine> plines;
            const bool have = djvu.get_page_text_lines(0, plines);
            if (have) {
                assert(!plines.empty());
                for (const auto& l : plines) {
                    assert(!l.text.empty());
                    assert(l.x >= 0.0f && l.x <= 1.0f && l.w >= 0.0f && l.x + l.w <= 1.0f + 1e-3f);
                    assert(l.y >= 0.0f && l.y <= 1.0f && l.h >= 0.0f && l.y + l.h <= 1.0f + 1e-3f);
                }
            }
            std::vector<sel::PageTextLine> oob;
            assert(!djvu.get_page_text_lines(-1, oob) && oob.empty());
            assert(!djvu.get_page_text_lines(99, oob) && oob.empty());
            std::cout << "[PASS] DJVUBook get_page_text_lines: zone=" << (have ? "yes" : "no")
                      << " lines=" << plines.size() << "\n";
        }
    } else {
        std::cout << "[SKIP] DJVUBook (no " << fix << "/sample.djvu)\n";
    }

    // 7. PDFBook（fixture 缺失或损坏都应优雅失败；有 pdfium 运行时且 fixture
    // 有效时允许加载成功——两种结果都不崩溃即可）
    {
        PDFBook pdf;
        bool ok = pdf.load(fix + "/sample.pdf");
        if (!ok) {
            std::cout << "[PASS] PDFBook: graceful fail (no fixture/pdfium), err=\""
                      << pdf.get_error() << "\"\n";
        } else {
            std::cout << "[PASS] PDFBook: loaded (pdfium runtime present)\n";
        }
    }

    // 8. Theme rendering comparison (Light / Sepia / Dark)
    const std::string sample_body =
        "<h1>Theme &amp; Typography Check</h1>"
        "<p>Reading ergonomics test: contrast, borders, lists, and wrapping.</p>"
        "<ul><li>Line height &amp; spacing</li><li>Border &amp; card fill</li><li>Theme palette accuracy</li></ul>";
    assert(render::render_html_to_ppm(wrap_theme_html(sample_body, theme::LIGHT, "LIGHT"),
                                      out + "/06_theme_light.ppm", 640, 360));
    assert(render::render_html_to_ppm(wrap_theme_html(sample_body, theme::SEPIA, "SEPIA"),
                                      out + "/07_theme_sepia.ppm", 640, 360));
    assert(render::render_html_to_ppm(wrap_theme_html(sample_body, theme::DARK, "DARK"),
                                      out + "/08_theme_dark.ppm", 640, 360));
    std::cout << "[PASS] Themes rendered (LIGHT, SEPIA, DARK)\n";

    return 0;
}
