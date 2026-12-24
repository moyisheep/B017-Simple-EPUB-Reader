// HtmlPanel 无头核心 + 关于页回归（独立于 wx / GUI）。
//   1) set_html 后 litehtml 排版 + Skia 光栅产出非空 RGBA；
//   2) 主题变量注入生效（改色后重绘像素变化）；
//   3) 链接命中回调 + 视口坐标→文档坐标（含滚动偏移）；
//   4) 关于页模板占位零残留 + 用户数据转义 + 双语；
//   5) PNG 导出可用；滚动范围 clamp。
// 链接：test_html_panel（cmake/tests_features.cmake，编译 HtmlPanel.cpp/AboutPage.cpp
//      + Skia 后端/度量，链接 core + skia + platform）。

#include "../App/HtmlPanel.h"
#include "../App/AboutPage.h"
#include "../App/BookInfoPage.h"
#include "../Platform/Platform.h"    // 关于页样本落盘：exe_dir / fs_path_from_utf8
#include "../Book/Book.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include "TempDir.h"

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static bool contains(const std::string& s, const std::string& needle)
{
    return s.find(needle) != std::string::npos;
}

// 帧校验和（位置加权，任何像素变化都会体现）。
static std::uint64_t frame_checksum(const std::vector<std::uint8_t>& px)
{
    std::uint64_t h = 1469598103934665603ull;
    for (std::size_t i = 0; i < px.size(); ++i) {
        h ^= static_cast<std::uint64_t>(px[i]) + i * 31u;
        h *= 1099511628211ull;
    }
    return h;
}

static htmlpanel::ThemeVars light_vars()
{
    htmlpanel::ThemeVars v;
    v.bg     = "#FFFFFFFF";
    v.text   = "#000000FF";
    v.text2  = "#444444FF";
    v.accent = "#E8915AFF";
    v.border = "#DDDDDDFF";
    v.card   = "#FFFFFFFF";
    v.inset  = "#F2F2F5FF";
    return v;
}

static htmlpanel::ThemeVars dark_vars()
{
    htmlpanel::ThemeVars v = light_vars();
    v.bg     = "#101018FF";
    v.text   = "#F5F5F5FF";
    v.text2  = "#BBBBBBFF";
    v.accent = "#FFC078FF";
    v.border = "#333344FF";
    v.card   = "#1C1C24FF";
    v.inset  = "#08080CFF";
    return v;
}

static void test_set_html_renders()
{
    htmlpanel::HtmlDocumentView view(640, 480);
    view.set_theme_variables(light_vars());
    const std::string html =
        "<!DOCTYPE html><html><head><style>"
        "body{margin:0;padding:16px;background:var(--sr-bg);color:var(--sr-text);}"
        "h1{font-size:28px;color:var(--sr-accent);margin-bottom:12px;}"
        "p{font-size:16px;color:var(--sr-text2);}"
        "</style></head><body><h1>SimpleReader</h1>"
        "<p>独立 HtmlPanel 渲染基座</p></body></html>";
    CHECK(view.set_html(html));
    CHECK(view.has_document());
    CHECK(view.content_height() > 0);
    CHECK(view.viewport_width() == 640 && view.viewport_height() == 480);
    CHECK(view.html() == html);
    const auto& px = view.rgba();
    CHECK(px.size() == static_cast<std::size_t>(640) * 480 * 4);
    // 非空帧：红色通道有跨度（背景与文字/标题不同）。
    int rmin = 255, rmax = 0;
    for (std::size_t i = 0; i < px.size(); i += 4) {
        rmin = std::min(rmin, static_cast<int>(px[i]));
        rmax = std::max(rmax, static_cast<int>(px[i]));
    }
    CHECK(rmax - rmin > 20);
    std::printf("[SET_HTML] r=[%d..%d] %s\n", rmin, rmax, g_fail == 0 ? "OK" : "FAIL");
}

static void test_theme_variables_change_pixels()
{
    const int fail_before = g_fail;
    htmlpanel::HtmlDocumentView view(480, 360);
    const std::string html =
        "<!DOCTYPE html><html><head><style>"
        "body{margin:0;padding:0;background:var(--sr-bg);color:var(--sr-text);}"
        "h1{font-size:30px;}"
        "</style></head><body><h1>Theme</h1><p>变量注入断言</p></body></html>";
    CHECK(view.set_html(html));
    const std::uint64_t before = frame_checksum(view.rgba());

    CHECK(view.set_theme_variables(dark_vars()));
    const std::uint64_t after = frame_checksum(view.rgba());
    CHECK(before != after);   // 主题色变化 → 重绘像素变化

    const std::string css = htmlpanel::theme_css(dark_vars());
    CHECK(contains(css, "--sr-bg:#101018FF"));
    CHECK(contains(css, "--sr-text:#F5F5F5FF"));
    CHECK(contains(css, "--sr-accent:#FFC078FF"));
    CHECK(view.base_css().empty());
    std::printf("[THEME_VARS] %s (checksum %llu -> %llu)\n",
                g_fail == fail_before ? "OK" : "FAIL",
                static_cast<unsigned long long>(before),
                static_cast<unsigned long long>(after));
}

static void test_link_hit()
{
    const int fail_before = g_fail;
    htmlpanel::HtmlDocumentView view(640, 480);
    view.set_theme_variables(light_vars());
    const std::string html =
        "<!DOCTYPE html><html><head><style>"
        "body{margin:0;padding:0;background:var(--sr-bg);}"
        "a{display:block;width:240px;height:80px;color:var(--sr-accent);font-size:20px;}"
        "</style></head><body>"
        "<a href=\"sr://about/license\">License</a>"
        "</body></html>";
    CHECK(view.set_html(html));

    std::string clicked;
    int calls = 0;
    view.set_link_click_handler([&](const std::string& href) {
        clicked = href;
        ++calls;
    });

    CHECK(view.hit_test(30, 30));          // 链接框内
    CHECK(clicked == "sr://about/license");
    CHECK(calls == 1);
    CHECK(view.last_hit_href() == clicked);

    // 框外点击不触发回调；last_hit_href 被清空。
    CHECK(!view.hit_test(500, 400));
    CHECK(calls == 1);
    CHECK(view.last_hit_href().empty());

    // 滚动后视口坐标需叠加 scroll_y：文档下方再放一个链接。
    const std::string scroll_html =
        "<!DOCTYPE html><html><head><style>"
        "body{margin:0;padding:0;background:var(--sr-bg);}"
        "a{display:block;width:240px;height:60px;color:var(--sr-accent);}"
        ".spacer{height:900px;}"
        "</style></head><body>"
        "<a href=\"sr://top\">Top</a><div class=\"spacer\"></div>"
        "<a href=\"sr://bottom\">Bottom</a>"
        "</body></html>";
    CHECK(view.set_html(scroll_html));
    clicked.clear(); calls = 0;
    CHECK(view.max_scroll_y() > 0);
    view.set_scroll_y(view.max_scroll_y());
    CHECK(view.scroll_y() == view.max_scroll_y());
    // 底部链接文档 y≈960..1020，scroll_y=548 → 视口 y≈412..472。
    CHECK(view.hit_test(20, 420));
    CHECK(clicked == "sr://bottom");
    std::printf("[LINK_HIT] %s (scroll=%d/%d)\n",
                g_fail == fail_before ? "OK" : "FAIL", view.scroll_y(), view.max_scroll_y());
}

// 表单控件回调：checkbox/radio 点击 → container::on_change → FormChangeHandler。
// 无头核心只回传 bool 载荷（文本编辑态留到后续阶段），id 必须原样透出，
// 设置窗口据此写回 g_cfg。
static void test_form_checkbox_change()
{
    const int fail_before = g_fail;
    htmlpanel::HtmlDocumentView view(640, 480);
    view.set_theme_variables(light_vars());
    const std::string html =
        "<!DOCTYPE html><html><head><style>"
        "body{margin:0;padding:0;}"
        "input{width:16px;height:16px;}"
        "</style></head><body>"
        "<input type=\"checkbox\" id=\"displayTOC\">"
        "</body></html>";
    CHECK(view.set_html(html));

    std::string hit_id;
    bool hit_checked = false;
    int calls = 0;
    view.set_form_change_handler([&](const std::string& id, bool checked) {
        hit_id = id;
        hit_checked = checked;
        ++calls;
    });

    view.hit_test(8, 8);                    // 勾选框内 → 勾上
    CHECK(calls == 1);
    CHECK(hit_id == "displayTOC");
    CHECK(hit_checked);
    view.hit_test(8, 8);                    // 再点一次 → 取消勾选
    CHECK(calls == 2);
    CHECK(!hit_checked);
    view.hit_test(600, 400);                // 控件外点击不触发
    CHECK(calls == 2);

    std::printf("[FORM_CHANGE] %s\n", g_fail == fail_before ? "OK" : "FAIL");
}

// 文本控件键盘编辑：点击聚焦 → 插入/退格/删除/光标移动/选区/全选。
// 断言口径：文本回调只在值变化时触发（光标移动不触发），多字节字符按码点整体前进。
static void test_form_text_edit()
{
    const int fail_before = g_fail;
    htmlpanel::HtmlDocumentView view(640, 480);
    view.set_theme_variables(light_vars());
    const std::string html =
        "<!DOCTYPE html><html><head><style>"
        "body{margin:0;padding:0;}"
        "input{width:160px;height:24px;}"
        "</style></head><body>"
        "<input type=\"text\" id=\"font_size\" value=\"16\">"
        "</body></html>";
    CHECK(view.set_html(html));

    std::string last_id, last_text;
    int text_calls = 0;
    view.set_text_change_handler([&](const std::string& id, const std::string& text) {
        last_id = id;
        last_text = text;
        ++text_calls;
    });
    int bool_calls = 0;
    view.set_form_change_handler([&](const std::string&, bool) { ++bool_calls; });

    view.hit_test(10, 10);                  // 点击文本框 → 聚焦（caret 在末尾）
    CHECK(view.has_text_focus());
    CHECK(text_calls == 0);                 // 仅聚焦不触发值变化

    CHECK(view.insert_text("8"));           // "16" → "168"
    CHECK(text_calls == 1);
    CHECK(last_id == "font_size");
    CHECK(last_text == "168");

    CHECK(view.backspace());                // "168" → "16"
    CHECK(last_text == "16");
    CHECK(text_calls == 2);
    CHECK(!view.delete_forward());          // 光标在末尾，无可删
    CHECK(text_calls == 2);

    // 光标左移/Home/End：不触发值变化回调。
    CHECK(view.move_caret(-1, false));
    CHECK(view.move_caret_edge(false, false));
    CHECK(view.move_caret_edge(true, false));
    CHECK(text_calls == 2);

    CHECK(view.select_all());
    std::string sel;
    CHECK(view.selected_text(sel));
    CHECK(sel == "16");
    CHECK(view.insert_text("x"));           // 选区被替换 → "x"
    CHECK(last_text == "x");
    CHECK(view.insert_text("码"));          // 多字节插入 → "x码"
    CHECK(last_text == "x码");
    CHECK(view.backspace());                // 按码点整体删除 → "x"
    CHECK(last_text == "x");
    CHECK(bool_calls == 0);                 // 文本控件不应触发 bool 回调

    std::printf("[FORM_TEXT] %s\n", g_fail == fail_before ? "OK" : "FAIL");
}

// :hover 伪类：litehtml 切换伪类后必须真的重绘出悬停态。
// 回归口径——此前展示页既无 MOTION 派发，样式变化本身也不回吐重绘区，
// 结果悬停底色改了却看不见（表现为"hover 有时不起作用"）。
static void test_hover_pseudo_class()
{
    const int fail_before = g_fail;
    htmlpanel::HtmlDocumentView view(200, 120);
    view.set_theme_variables(light_vars());
    const std::string html =
        "<!DOCTYPE html><html><head><style>"
        ".row{width:120px;height:40px;background:#0000FF;}"
        ".row:hover{background:#FF0000;}"
        "</style></head><body><div class='row'>row</div></body></html>";
    CHECK(view.set_html(html));

    auto px = [&](int x, int y) {
        const auto& buf = view.rgba();
        const std::size_t o = (static_cast<std::size_t>(y) * 200 + x) * 4;
        return std::array<int, 4>{ buf[o], buf[o + 1], buf[o + 2], buf[o + 3] };
    };
    // 在帧内找一个蓝底采样点（不依赖具体排版坐标，避免被文字像素抢先命中）。
    int sx = -1, sy = -1;
    for (int y = 0; y < 120 && sx < 0; ++y) {
        for (int x = 0; x < 200; ++x) {
            const auto c = px(x, y);
            if (c[2] > 150 && c[0] < 100) { sx = x; sy = y; break; }
        }
    }
    CHECK(sx >= 0);
    if (sx < 0) { std::printf("[HOVER_PSEUDO] FAIL (no sample point)\n"); return; }

    const auto idle = px(sx, sy);
    CHECK(idle[2] > 150 && idle[0] < 100);        // 未悬停：蓝底

    CHECK(view.mouse_over(sx, sy));               // 悬停 → 样式变化
    const auto hot = px(sx, sy);
    CHECK(hot[0] > 150 && hot[2] < 100);          // 悬停：红底

    CHECK(view.mouse_leave());                    // 移出 → 清除 :hover
    const auto back = px(sx, sy);
    CHECK(back[2] > 150 && back[0] < 100);        // 恢复蓝底

    // 重复悬停（同一元素）不应再报样式变化。
    CHECK(view.mouse_over(sx, sy));
    CHECK(!view.mouse_over(sx, sy));
    std::printf("[HOVER_PSEUDO] %s (idle=%d,%d,%d hot=%d,%d,%d at %d,%d)\n",
                g_fail == fail_before ? "OK" : "FAIL",
                idle[0], idle[1], idle[2], hot[0], hot[1], hot[2], sx, sy);
}

static void test_about_page()
{
    const int fail_before = g_fail;
    const std::string zh = aboutpage::about_page_html(aboutpage::make_vars(false));
    const std::string en = aboutpage::about_page_html(aboutpage::make_vars(true));

    CHECK(!contains(zh, "{{"));
    CHECK(!contains(en, "{{"));
    CHECK(contains(zh, "lang=\"zh-CN\""));
    CHECK(contains(en, "lang=\"en-US\""));
    CHECK(contains(en, "1.0.0"));          // CMakeLists project VERSION
    CHECK(contains(en, "MIT License"));    // LICENSE 摘要
    CHECK(contains(en, "litehtml"));       // NOTICE 摘要
    CHECK(contains(en, "about-head"));     // 模板结构标记

    // FreeType FTL 要求在「产品文档」里致谢：关于页本身必须带这句（第二处，
    // 第一处在 NOTICE / licenses）。只放一处不算满足。
    CHECK(contains(en, "Portions of this software are copyright"));
    CHECK(contains(zh, "Portions of this software are copyright"));

    // NOTICE 单一数据源：致谢块从 NOTICE 文本里抽，代码里不另抄一份。
    const std::string notice_sample =
        "NOTICE\n\n6. Required attribution text (verbatim)\n"
        "================================================================================\n\n"
        "Portions of this software are copyright (c) 1996-2024 The FreeType Project\n"
        "(www.freetype.org). All rights reserved.\n\n"
        "================================================================================\n";
    const std::string attribution = aboutpage::attribution_from_notice_text(notice_sample);
    CHECK(contains(attribution, "Portions of this software are copyright"));
    CHECK(contains(attribution, "All rights reserved."));
    CHECK(!contains(attribution, "==="));            // 分隔线不得混进致谢
    // 阴性对照：没有标记时必须返回空串，不得编造一条致谢冒充合规。
    CHECK(aboutpage::attribution_from_notice_text("NOTICE without the marker").empty());

    // 文件读取这一段也验一遍（造样本 → 读回 → 抽取），不依赖部署状态。
    const std::string sample_path = plat::exe_dir() + "notice_test_sample.txt";
    {
        std::ofstream out(plat::fs_path_from_utf8(sample_path), std::ios::binary);
        CHECK(out.good());
        out.write(notice_sample.data(), static_cast<std::streamsize>(notice_sample.size()));
    }
    const std::string from_disk = aboutpage::notice_text_from_path(sample_path);
    CHECK(!from_disk.empty());                                        // 先证明样本真的读到了
    CHECK(contains(aboutpage::attribution_from_notice_text(from_disk), "Portions of this software"));
    std::error_code rm_ec;
    std::filesystem::remove(plat::fs_path_from_utf8(sample_path), rm_ec);
    CHECK(aboutpage::notice_text_from_path(sample_path).empty());      // 删掉后必须是空串

    // ---- 组件清单单一数据源（B4 验收②③）----
    // 真源是仓库根的 NOTICE（构建期由 SR_SOURCE_NOTICE_PATH 注入，见 cmake/tests_features.cmake）。
    const std::string source_notice = aboutpage::notice_text_from_path(SR_SOURCE_NOTICE_PATH);
    CHECK(!source_notice.empty());                       // 先证明样本读到了
    const auto base_components = aboutpage::components_from_notice_text(source_notice);
    std::printf("[ABOUT_NOTICE] entries=%zu bytes=%zu\n", base_components.size(), source_notice.size());
    CHECK(base_components.size() >= 20);                 // 真实条目数下限（当前 23）
    // 页面上的数字必须就是这个数，且名单来自同一次解析。
    const std::string base_paragraph = aboutpage::notice_paragraph_from_notice_text(source_notice, true);
    CHECK(contains(base_paragraph, std::to_string(base_components.size())));
    CHECK(contains(base_paragraph, base_components.front().name));

    // 反向自证：往 NOTICE 文本末尾加一条 → 解析数 +1，且渲染出的关于页里出现这一条。
    std::string augmented = source_notice;
    augmented += "\nZZTempProbe 9.9.9 ................................................ MIT\n";
    const auto plus_components = aboutpage::components_from_notice_text(augmented);
    CHECK(plus_components.size() == base_components.size() + 1);
    CHECK(!plus_components.empty() && plus_components.back().name == "ZZTempProbe 9.9.9");
    aboutpage::AboutVars probe_vars = aboutpage::make_vars(true);
    probe_vars.notice = aboutpage::notice_paragraph_from_notice_text(augmented, true);
    const std::string probe_page = aboutpage::about_page_html(probe_vars);
    CHECK(contains(probe_page, "ZZTempProbe 9.9.9"));    // 页面上真的多出这一条
    CHECK(contains(probe_page, std::to_string(plus_components.size())));
    CHECK(!contains(probe_page, "{{"));

    // 验收③：NOTICE 缺失时必须给明确提示，不许空白。
    const std::string missing_en = aboutpage::notice_paragraph_from_notice_text("", true);
    const std::string missing_zh = aboutpage::notice_paragraph_from_notice_text("", false);
    CHECK(!missing_en.empty() && contains(missing_en, "NOTICE"));
    CHECK(!missing_zh.empty() && contains(missing_zh, "NOTICE"));

    // PDF 支持开关的用户可见性：-DSR_SKIP_PDF=ON（SR_HAS_PDFIUM=0）时构建行末必须
    // 说一句"PDF 支持未启用"，启用时不得出现这句话。NOTICE 里的 "PDFium" 不算命中，
    // 所以按整句判。
#if SR_HAS_PDFIUM
    CHECK(!contains(en, "PDF support not enabled"));
    CHECK(!contains(zh, "PDF 支持未启用"));
#else
    CHECK(contains(en, "PDF support not enabled"));
    CHECK(contains(zh, "PDF 支持未启用"));
#endif

    // 用户数据转义：注入串不得原样落入 DOM。
    aboutpage::AboutVars evil = aboutpage::make_vars(true);
    evil.title = "<script>alert(1)</script> & \"x\"";
    const std::string out = aboutpage::about_page_html(evil);
    CHECK(!contains(out, "<script>"));
    CHECK(contains(out, "&lt;script&gt;"));
    CHECK(contains(out, "&amp;"));
    CHECK(contains(out, "&quot;"));
    CHECK(aboutpage::escape_html("a'b") == "a&#39;b");
    std::printf("[ABOUT_PAGE] %s\n", g_fail == fail_before ? "OK" : "FAIL");
}

static void test_book_info_page()
{
    const int fail_before = g_fail;

    // 模板占位符完整性（防止被改成缺键版本）。
    const char* tpl = bookinfopage::template_html();
    CHECK(contains(tpl, "{{title}}"));
    CHECK(contains(tpl, "{{format_name}}"));
    CHECK(contains(tpl, "{{features_html}}"));
    CHECK(contains(tpl, "{{raw_html}}"));

    // 空 BookFormatInfo：安全渲染，零残留，落入空态文案。
    const std::string empty_zh = bookinfopage::book_info_page_html(BookFormatInfo{}, false);
    const std::string empty_en = bookinfopage::book_info_page_html(BookFormatInfo{}, true);
    CHECK(!contains(empty_zh, "{{"));
    CHECK(!contains(empty_en, "{{"));
    CHECK(contains(empty_zh, "lang=\"zh-CN\""));
    CHECK(contains(empty_en, "lang=\"en-US\""));
    CHECK(contains(empty_zh, "当前解析器未报告已识别特性。"));
    CHECK(contains(empty_en, "No recognized features reported by this parser."));
    CHECK(contains(empty_zh, "无解析器原始数据。"));
    CHECK(contains(empty_en, "No raw parser data available."));

    // BookFormatInfo → HTML 映射：20 个 bookfmt 能力键逐个有双语展示文案。
    const char* const kKeys[] = {
        bookfmt::kEncryption, bookfmt::kTextLayer, bookfmt::kTextZones, bookfmt::kScript,
        bookfmt::kOutline, bookfmt::kTocHierarchy, bookfmt::kPaged, bookfmt::kReflow,
        bookfmt::kFixedLayout, bookfmt::kProgressive, bookfmt::kCover, bookfmt::kMetadata,
        bookfmt::kCss, bookfmt::kFont, bookfmt::kImageOnly, bookfmt::kCompression,
        bookfmt::kEncodingDetect, bookfmt::kRtl, bookfmt::kGfm,
    };
    // feature_label 的唯一文案源是 assets/lang 的 bookfmt.*（C26）。
    lang::set_preferred("zh-CN");
    lang::reload();
    for (const char* key : kKeys) {
        CHECK(std::string(bookinfopage::feature_label(key)) != key);
    }

    BookFormatInfo info;
    info.format_name = "EPUB";
    info.format_version = "v3";
    info.features = { bookfmt::kEncryption, bookfmt::kTextLayer, bookfmt::kGfm };
    info.raw_info["OPF version"] = "3.0";
    info.raw_info["spine"] = "12";
    const std::string zh = bookinfopage::book_info_page_html(info, false);
    lang::set_preferred("en-US");
    lang::reload();
    const std::string en = bookinfopage::book_info_page_html(info, true);
    lang::set_preferred("zh-CN");
    lang::reload();
    CHECK(!contains(zh, "{{"));
    CHECK(!contains(en, "{{"));
    CHECK(contains(zh, "内容加密 / DRM"));
    CHECK(contains(zh, "可提取文本层"));
    CHECK(contains(en, "Extractable text layer"));
    CHECK(contains(en, "GFM Markdown dialect"));
    CHECK(contains(zh, "OPF version"));
    CHECK(contains(en, "spine"));
    CHECK(contains(en, "v3"));

    // ---- SIMP-111 A 类：字号 ⊆ 8 档、圆角 ⊆ 6 档、间距在刻度上 ----
    // 反臂：把 11px 改回来（或任何越档字号/圆角）此断言必红。
    {
        const std::set<int> kFontTiers = { 30, 26, 22, 20, 15, 13, 12, 10 };
        const std::set<int> kRadii = { 0, 4, 6, 12, 999 };
        const std::string t(tpl);
        std::size_t p = 0;
        int font_seen = 0, radius_seen = 0;
        while ((p = t.find("font-size:", p)) != std::string::npos) {
            p += 10;
            const int px = std::atoi(t.c_str() + p);
            CHECK(kFontTiers.count(px) == 1);
            ++font_seen;
        }
        p = 0;
        while ((p = t.find("border-radius:", p)) != std::string::npos) {
            p += 14;
            const int r = std::atoi(t.c_str() + p);
            CHECK(kRadii.count(r) == 1);
            ++radius_seen;
        }
        CHECK(font_seen >= 6);
        CHECK(radius_seen >= 1);

        CHECK(!contains(t, "font-size:11px"));
        CHECK(!contains(t, "padding:6px"));
        CHECK(!contains(t, "margin-left:6px"));
        CHECK(!contains(t, "padding:3px 10px"));
        CHECK(!contains(t, "word-break:break-all"));
        CHECK(contains(t, "padding:8px 0"));
        CHECK(contains(t, "padding:4px 12px"));
        CHECK(contains(t, ".sr-section{font-size:15px;font-weight:600;"));
        CHECK(contains(t, "overflow-wrap:anywhere"));
        CHECK(contains(t, "ul.tags code{font-size:12px;color:var(--sr-text2);margin-left:8px;}"));
    }

    // ---- SIMP-111：19 颗胶囊按 ≤4 组、每组 ≤6 颗 ----
    {
        BookFormatInfo all;
        all.format_name = "EPUB";
        all.format_version = "v3";
        for (const char* key : kKeys) all.features.push_back(key);
        const std::string h = bookinfopage::book_info_page_html(all, true);
        int groups = 0, total_items = 0;
        std::size_t p = 0;
        while ((p = h.find("<ul class=\"tags\">", p)) != std::string::npos) {
            ++groups;
            const std::size_t end = h.find("</ul>", p);
            CHECK(end != std::string::npos);
            int items = 0;
            std::size_t q = p;
            while (end != std::string::npos &&
                   (q = h.find("<li>", q)) != std::string::npos && q < end) {
                ++items;
                q += 4;
            }
            CHECK(items > 0 && items <= 6);
            total_items += items;
            p = (end == std::string::npos) ? h.size() : end + 5;
        }
        CHECK(groups >= 1 && groups <= 4);
        CHECK(total_items == static_cast<int>(sizeof(kKeys) / sizeof(kKeys[0])));
        for (const char* g : { "Content &amp; parsing", "Reading layout",
                               "Resources &amp; styling", "Text &amp; language" }) {
            CHECK(contains(h, g));
        }
        // 已知特性胶囊只显示本地化标签（机器键不再与解析明细重复）。
        CHECK(!contains(h, "<code>text_zones</code>"));
        CHECK(contains(h, "<span>Text zones (selectable)</span>"));
    }

    // ---- SIMP-111 A8：未知机器键只在胶囊里出现一次（<code>），不重复标签 ----
    {
        BookFormatInfo u;
        u.format_name = "EPUB";
        u.features = { "weird<script>" };
        const std::string h = bookinfopage::book_info_page_html(u, true);
        CHECK(!contains(h, "<script>"));
        CHECK(contains(h, "<li><code>weird&lt;script&gt;</code></li>"));
    }

    // ---- SIMP-111 A11：空值三态（无法读取 / 未提供 / 不适用）各有可见差异 ----
    {
        const std::string unreadable_zh = bookinfopage::book_info_page_html(BookFormatInfo{}, false);
        BookFormatInfo epub_noversion;
        epub_noversion.format_name = "EPUB";
        const std::string missing_zh = bookinfopage::book_info_page_html(epub_noversion, false);
        BookFormatInfo cbz;
        cbz.format_name = "CBZ";
        const std::string na_zh = bookinfopage::book_info_page_html(cbz, false);
        CHECK(contains(unreadable_zh, "无法读取"));
        CHECK(contains(missing_zh, "未提供"));
        CHECK(contains(na_zh, "不适用"));
        CHECK(unreadable_zh != missing_zh);
        CHECK(missing_zh != na_zh);
        CHECK(unreadable_zh != na_zh);
        CHECK(!contains(na_zh, ">无<"));

        const std::string unreadable_en = bookinfopage::book_info_page_html(BookFormatInfo{}, true);
        CHECK(contains(unreadable_en, "Unreadable"));
        const std::string missing_en = bookinfopage::book_info_page_html(epub_noversion, true);
        CHECK(contains(missing_en, "Not provided"));
        const std::string na_en = bookinfopage::book_info_page_html(cbz, true);
        CHECK(contains(na_en, "Not applicable"));

        // raw_info 的空值也显式写「未提供」，不渲染成空白单元格。
        BookFormatInfo emptyraw;
        emptyraw.format_name = "EPUB";
        emptyraw.raw_info["publisher"] = "";
        const std::string raw_zh = bookinfopage::book_info_page_html(emptyraw, false);
        CHECK(contains(raw_zh, "<span class=\"state\">未提供</span>"));
    }

    // ---- SIMP-111 A10：长 raw 值截断到 120 码点并以 U+2026 收尾 ----
    {
        BookFormatInfo longinfo;
        longinfo.format_name = "EPUB";
        longinfo.raw_info["long_value"] = std::string(200, 'A');
        const std::string h = bookinfopage::book_info_page_html(longinfo, true);
        CHECK(contains(h, "\xE2\x80\xA6"));
        CHECK(!contains(h, std::string(200, 'A')));
        CHECK(contains(h, std::string(120, 'A') + "\xE2\x80\xA6"));
    }

    // ---- SIMP-111 A9：<html lang> 用书语言而非 UI 语言 ----
    {
        const std::string ja = bookinfopage::book_info_page_html(info, false, "ja");
        CHECK(contains(ja, "<html lang=\"ja\">"));
    }

    // 取证：设了 SR_BOOKINFO_PNG_DIR 时把三态各渲染一张 PNG（仅本地取证用）。
    {
        const char* out_dir = std::getenv("SR_BOOKINFO_PNG_DIR");
        if (out_dir && *out_dir) {
            struct Shot { const char* name; const BookFormatInfo& info; };
            BookFormatInfo unreadable;
            BookFormatInfo missing;
            missing.format_name = "EPUB";
            missing.raw_info["publisher"] = "";
            BookFormatInfo na;
            na.format_name = "CBZ";
            const Shot shots[] = {
                { "state_unreadable.png", unreadable },
                { "state_not_provided.png", missing },
                { "state_not_applicable.png", na },
            };
            for (const auto& shot : shots) {
                htmlpanel::HtmlDocumentView view(600, 420);
                view.set_theme_variables(light_vars());
                const std::string html =
                    bookinfopage::book_info_page_html(shot.info, false, "zh-CN");
                if (view.set_html(html)) {
                    const std::string path = std::string(out_dir) + "/" + shot.name;
                    CHECK(view.save_png(path));
                }
            }
        }
    }

    // ---- SIMP-111：只读「复制解析明细」（纯文字、不执行解析）；词表禁用 ----
    {
        CHECK(contains(tpl, "sr://bookinfo/copy"));
        CHECK(contains(zh, "复制解析明细"));
        CHECK(contains(en, "Copy parser details"));
        for (const std::string& out : { zh, en, std::string(tpl) }) {
            CHECK(!contains(out, "重建"));
            CHECK(!contains(out, "修复"));
            CHECK(!contains(out, "重新"));
            CHECK(!contains(out, "导出"));
        }
    }

    // 转义：用户数据（格式名 / raw_info 键值）不得原样落入 DOM。
    BookFormatInfo evil;
    evil.format_name = "<script>alert(1)</script> & \"x\"";
    evil.raw_info["<k>&'\""] = "<v>&'\"";
    evil.features = { "weird<script>" };
    const std::string out = bookinfopage::book_info_page_html(evil, true);
    CHECK(!contains(out, "<script>"));
    CHECK(contains(out, "&lt;script&gt;"));
    CHECK(contains(out, "&amp;"));
    CHECK(contains(out, "&quot;"));
    CHECK(contains(out, "&#39;"));
    CHECK(bookinfopage::escape_html("a'b") == "a&#39;b");

    // 单遍模板替换：书内容里的 {{footer}} 必须保留字面，不能被后续占位替换展开。
    {
        bookinfopage::BookInfoVars v = bookinfopage::vars_from(BookFormatInfo{}, true, false);
        v.title = "A{{footer}}B";
        v.footer = "FOOT-OK";
        const std::string out2 = bookinfopage::book_info_page_html(v);
        CHECK(contains(out2, "A{{footer}}B"));
    }
    std::printf("[BOOK_INFO_PAGE] %s (keys=%zu)\n",
                g_fail == fail_before ? "OK" : "FAIL", sizeof(kKeys) / sizeof(kKeys[0]));
}

static void test_png_export()
{
    const int fail_before = g_fail;
    htmlpanel::HtmlDocumentView view(320, 240);
    view.set_theme_variables(light_vars());
    CHECK(view.set_html("<!DOCTYPE html><html><body><p>PNG export</p></body></html>"));

    const std::filesystem::path path =
        sr_test::temp_root("html_panel") / "sr_html_panel_test.png";
    CHECK(view.save_png(path.string()));
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    CHECK(f.good());
    if (f.good()) {
        const auto size = f.tellg();
        CHECK(size > 8);
        // PNG magic
        f.seekg(0);
        char magic[8] = {};
        f.read(magic, 8);
        CHECK(magic[1] == 'P' && magic[2] == 'N' && magic[3] == 'G');
    }
    std::printf("[PNG_EXPORT] %s\n", g_fail == fail_before ? "OK" : "FAIL");
}

int main()
{
    test_set_html_renders();
    test_theme_variables_change_pixels();
    test_link_hit();
    test_form_checkbox_change();
    test_form_text_edit();
    test_hover_pseudo_class();
    test_about_page();
    test_book_info_page();
    test_png_export();
    if (!sr_test::cleanup_temp("html_panel", "test_html_panel")) {
        std::printf("FAIL: temp artifacts not cleaned\n");
        ++g_fail;
    }
    std::printf("TEST_HTML_PANEL: %s (failures=%d)\n", g_fail == 0 ? "ALL PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
