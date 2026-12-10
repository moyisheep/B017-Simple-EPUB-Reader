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
//   ReadingViewPrefs：settings.toml [reading_view] 持久化 roundtrip + 旧
//                     reading_view.ini 一次性迁移（SR_SETTINGS_DIR 隔离）。
//
// 不创建 wxApp / 不依赖 GUI；F18 像素通道走离屏 Skia 后端。
// ============================================================================
#include "../Render/ReadingLayout.h"
#include "../Render/RenderInterfaces.h"
#include "../Render/SkiaBackend.h"
#include "../Render/SkiaMetrics.h"
#include "../Platform/Platform.h"
#include "../App/PgMath.h"        // 分页设计 B：整页 ±1 步进（pgmath::page_step）
#include "../Book/EPUBBook.h"
#include "../Book/FontObfuscation.h"   // 混淆字体解密夹具（IDPF/Adobe XOR）
#include "../Core/SelectionModel.h"   // C 批：DjVu 划选 zone 提取纯函数
#include "../Core/TocTreeModel.h"     // A2：目录层级化纯函数（build_parents）

#include <miniz/miniz.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {
int g_fail = 0;
int g_checks = 0;
void check(bool cond, const char* msg) {
    ++g_checks;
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

// 双 spine FXL EPUB：ch1=封面（COVER-MARKER-ALPHA），ch2=正文（PAGE2-MARKER-BETA），
// 用于 F5② 相邻两 spine 完整双文档并排的真实书层断言（get_spine/get_string）。
std::string make_two_spine_fxl_epub(const std::string& dir) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(dir, ec);
    const std::string path = dir + "/fxl2.epub";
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
    const std::string opf =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\" unique-identifier=\"uid\">"
        "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\">"
        "<dc:identifier id=\"uid\">urn:uuid:test-fxl2</dc:identifier>"
        "<dc:title>FXL Two Spine Test</dc:title>"
        "<meta property=\"rendition:layout\">pre-paginated</meta>"
        "<meta name=\"viewport\" content=\"width=1024, height=768\"/>"
        "</metadata>"
        "<manifest>"
        "<item id=\"ch1\" href=\"ch1.xhtml\" media-type=\"application/xhtml+xml\"/>"
        "<item id=\"ch2\" href=\"ch2.xhtml\" media-type=\"application/xhtml+xml\"/>"
        "</manifest>"
        "<spine><itemref idref=\"ch1\"/><itemref idref=\"ch2\"/></spine></package>";
    mz_zip_writer_add_mem(&z, "OEBPS/content.opf", opf.data(), opf.size(), MZ_DEFAULT_LEVEL);
    const std::string xhtml1 =
        "<?xml version=\"1.0\"?><html xmlns=\"http://www.w3.org/1999/xhtml\">"
        "<body><p>COVER-MARKER-ALPHA</p></body></html>";
    const std::string xhtml2 =
        "<?xml version=\"1.0\"?><html xmlns=\"http://www.w3.org/1999/xhtml\">"
        "<body><p>PAGE2-MARKER-BETA</p></body></html>";
    mz_zip_writer_add_mem(&z, "OEBPS/ch1.xhtml", xhtml1.data(), xhtml1.size(), MZ_DEFAULT_LEVEL);
    mz_zip_writer_add_mem(&z, "OEBPS/ch2.xhtml", xhtml2.data(), xhtml2.size(), MZ_DEFAULT_LEVEL);
    mz_zip_writer_finalize_archive(&z);
    mz_zip_writer_end(&z);
    return path;
}

// EPUB 修复批次夹具：OPF/NCX/container 全部带命名空间前缀（诊断 §1），且
// FXL viewport 只写在首章 XHTML head（§3）。用于 P0-1 / P0-1扩展 / P1 回归。
std::string make_prefixed_epub(const std::string& dir) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(dir, ec);
    const std::string path = dir + "/prefixed.epub";
    mz_zip_archive z{};
    if (!mz_zip_writer_init_file(&z, path.c_str(), 0)) return "";
    const std::string mimetype = "application/epub+zip";
    mz_zip_writer_add_mem(&z, "mimetype", mimetype.data(), mimetype.size(), 0);
    const std::string container =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<c:container xmlns:c=\"urn:oasis:names:tc:opendocument:xmlns:container\">"
        "<c:rootfiles><c:rootfile full-path=\"OEBPS/content.opf\" "
        "media-type=\"application/oebps-package+xml\"/></c:rootfiles></c:container>";
    mz_zip_writer_add_mem(&z, "META-INF/container.xml", container.data(), container.size(),
                           MZ_DEFAULT_LEVEL);
    const std::string opf =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<opf:package xmlns:opf=\"http://www.idpf.org/2007/opf\" "
        "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" version=\"3.0\" unique-identifier=\"uid\">"
        "<opf:metadata>"
        "<dc:identifier id=\"uid\">urn:uuid:prefixed</dc:identifier>"
        "<dc:title>Prefixed Book</dc:title>"
        "<opf:meta property=\"rendition:layout\">pre-paginated</opf:meta>"
        "</opf:metadata>"
        "<opf:manifest>"
        "<opf:item id=\"ch1\" href=\"ch1.xhtml\" media-type=\"application/xhtml+xml\"/>"
        "<opf:item id=\"ncx\" href=\"toc.ncx\" media-type=\"application/x-dtbncx+xml\"/>"
        "</opf:manifest>"
        "<opf:spine><opf:itemref idref=\"ch1\"/></opf:spine></opf:package>";
    mz_zip_writer_add_mem(&z, "OEBPS/content.opf", opf.data(), opf.size(), MZ_DEFAULT_LEVEL);
    const std::string ncx =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<ncx:ncx xmlns:ncx=\"http://www.daisy.org/z3986/2005/ncx/\">"
        "<ncx:navMap><ncx:navPoint id=\"np1\">"
        "<ncx:navLabel><ncx:text>Prefixed Chapter</ncx:text></ncx:navLabel>"
        "<ncx:content src=\"ch1.xhtml\"/>"
        "</ncx:navPoint></ncx:navMap></ncx:ncx>";
    mz_zip_writer_add_mem(&z, "OEBPS/toc.ncx", ncx.data(), ncx.size(), MZ_DEFAULT_LEVEL);
    // viewport 仅在章 head，OPF metadata 中没有（P1 回退）。
    const std::string xhtml =
        "<?xml version=\"1.0\"?><html xmlns=\"http://www.w3.org/1999/xhtml\">"
        "<head><meta name=\"viewport\" content=\"width=640, height=960\"/></head>"
        "<body><p>PREFIX-CHAPTER-MARKER</p></body></html>";
    mz_zip_writer_add_mem(&z, "OEBPS/ch1.xhtml", xhtml.data(), xhtml.size(), MZ_DEFAULT_LEVEL);
    mz_zip_writer_finalize_archive(&z);
    mz_zip_writer_end(&z);
    return path;
}

// 加密夹具：默认命名空间 OPF（<identifier> 无前缀）+ 规范驼峰 encryption.xml。
// drm=true 声明 aes128-ctr（内容加密，load 必须明确拒绝）；否则 IDPF 字体混淆
// （load 成功且 get_binary 返回解密后的 TTF）。标识符故意用 urn:uuid: 形态，
// 覆盖"去前缀/去连字符/hex 解码"三种候选密钥之外的 ASCII 直用路径。
std::string make_encrypted_epub(const std::string& dir, bool drm) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(dir, ec);
    const std::string path = dir + (drm ? "/drm.epub" : "/obf.epub");
    const std::string ident = "urn:uuid:00112233445566778899aabbccddeeff";

    // 伪 TTF：OTTO 魔数 + 固定填充；按 IDPF 规则 XOR 后写盘（XOR 对称）。
    std::vector<uint8_t> font(1200, 0x5A);
    font[0] = 'O'; font[1] = 'T'; font[2] = 'T'; font[3] = 'O';
    std::vector<uint8_t> fontObf = font;
    obf::deobfuscate(fontObf, ident, true);

    mz_zip_archive z{};
    if (!mz_zip_writer_init_file(&z, path.c_str(), 0)) return "";
    const std::string mimetype = "application/epub+zip";
    mz_zip_writer_add_mem(&z, "mimetype", mimetype.data(), mimetype.size(), 0);
    const std::string container = R"XML(<?xml version="1.0" encoding="UTF-8"?>
<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">
<rootfiles><rootfile full-path="OEBPS/content.opf" media-type="application/oebps-package+xml"/></rootfiles>
</container>)XML";
    mz_zip_writer_add_mem(&z, "META-INF/container.xml", container.data(), container.size(),
                           MZ_DEFAULT_LEVEL);
    const std::string opf = R"XML(<?xml version="1.0" encoding="UTF-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="uid">
<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
<identifier id="uid">urn:uuid:00112233445566778899aabbccddeeff</identifier>
<dc:title>Enc Test</dc:title>
</metadata>
<manifest>
<item id="ch1" href="ch1.xhtml" media-type="application/xhtml+xml"/>
<item id="f1" href="font.otf" media-type="application/vnd.ms-opentype"/>
</manifest>
<spine><itemref idref="ch1"/></spine></package>)XML";
    mz_zip_writer_add_mem(&z, "OEBPS/content.opf", opf.data(), opf.size(), MZ_DEFAULT_LEVEL);
    const std::string target = drm ? "OEBPS/ch1.xhtml" : "OEBPS/font.otf";
    const std::string enc = std::string(R"XML(<?xml version="1.0" encoding="UTF-8"?>
<encryption xmlns="urn:oasis:names:tc:opendocument:xmlns:container" 
xmlns:enc="http://www.w3.org/2001/04/xmlenc#">
<enc:EncryptedData>
<enc:EncryptionMethod Algorithm=")XML") +
        (drm ? "http://www.w3.org/2001/04/xmlenc#aes128-ctr"
             : "http://www.idpf.org/2008/embedding") +
        R"XML("/>)XML" +
        std::string("<enc:CipherData><enc:CipherReference URI=\"" + target +
                    "\"/></enc:CipherData>") +
        std::string(R"XML(
</enc:EncryptedData>
</encryption>)XML");
    mz_zip_writer_add_mem(&z, "META-INF/encryption.xml", enc.data(), enc.size(),
                           MZ_DEFAULT_LEVEL);
    const std::string xhtml =
        "<?xml version=\"1.0\"?><html xmlns=\"http://www.w3.org/1999/xhtml\">"
        "<body><p>ENC-MARKER</p></body></html>";
    mz_zip_writer_add_mem(&z, "OEBPS/ch1.xhtml", xhtml.data(), xhtml.size(), MZ_DEFAULT_LEVEL);
    mz_zip_writer_add_mem(&z, "OEBPS/font.otf", fontObf.data(), fontObf.size(), 0);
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

        // ---- F18 基本禁则（kinsoku）：分类覆盖中文常用标点集 ----
        const char32_t noStartSet[] = {
            U'。', U'，', U'、', U'；', U'：', U'？', U'！', U'）', U'】', U'》',
            U'〕', U'〉', U'」', U'』', U'”', U'’', U'…', U'—', U'～', U'・',
            U'ぁ', U'っ', U'ゃ', U'ァ', U'ッ', U'ャ', U'ー'};
        const char32_t noEndSet[] = {
            U'（', U'【', U'《', U'〔', U'〈', U'「', U'『', U'“', U'‘', U'｛'};
        bool startAll = true, endAll = true;
        for (char32_t c : noStartSet) if (!reading::is_kinsoku_no_start(c)) startAll = false;
        for (char32_t c : noEndSet)   if (!reading::is_kinsoku_no_end(c))   endAll = false;
        check(startAll, "F18 kinsoku no-start covers Chinese closing/small-kana set");
        check(endAll, "F18 kinsoku no-end covers Chinese opening set");
        check(!reading::is_kinsoku_no_start(U'甲') && !reading::is_kinsoku_no_end(U'甲'),
              "F18 normal CJK char is neither kinsoku class");
        check(!reading::is_kinsoku_no_start(U'（') && !reading::is_kinsoku_no_end(U'。'),
              "F18 opening not no-start, closing not no-end");

        // 不变量：多列排版下，任何换列产生的列首（index>=1）不得是行首禁则字；
        // 任何列尾不得是行尾禁则字。覆盖多组含标点的长串与小列高。
        const std::u32string kinsokuTexts[] = {
            U"天地玄黄，宇宙洪荒。日月盈昃，辰宿列张。寒来暑往，秋收冬藏。",
            U"「第一句」第二句『引用』第三句（括号）【注】《书名》",
            U"甲乙丙丁戊己庚辛壬癸，子丑寅卯辰巳午未申酉戌亥。",
            U"他说：“你好。”她答：‘再见！’——于是结束了……",
            U"あいうえおかきくけこさしすせそたちつてとなにぬねの"};
        bool invariant = true;
        int checkedCols = 0;
        for (const auto& t : kinsokuTexts) {
            auto L = reading::layout_vertical(t, 40.0f, 10.0f, 1.0f, 6.0f, 300.0f);
            if (L.columns.size() < 2) continue;  // 小列高应多列；若单列则跳过该串
            for (size_t ci = 0; ci < L.columns.size(); ++ci) {
                const auto& col = L.columns[ci];
                if (col.glyphs.empty()) continue;
                ++checkedCols;
                if (ci >= 1 && reading::is_kinsoku_no_start(col.glyphs.front().cp)) invariant = false;
                if (reading::is_kinsoku_no_end(col.glyphs.back().cp)) invariant = false;
            }
        }
        check(checkedCols >= 4, "F18 kinsoku invariant exercised multiple columns");
        check(invariant, "F18 no wrapped column starts with closing/small-kana or ends with opening");

        // 定向用例 A：闭合句号在列满时被追入当前列底部，而不是居新列首。
        // font=10/line=1.0 → stepY=10、topPad=1.5；col_height=31.5 恰好容纳 3 字。
        auto stay = reading::layout_vertical(U"甲乙丙。", 31.5f, 10.0f, 1.0f, 6.0f, 300.0f);
        check(stay.columns.size() == 1, "F18 closing forced to stay in current column (no wrap)");
        check(!stay.columns.empty() && stay.columns[0].glyphs.back().cp == U'。',
              "F18 closing is last glyph of the overflowed column");

        // 定向用例 B：开括号若其后字形会溢出，则在其前换列，opening 居新列首。
        auto wrapOpen = reading::layout_vertical(U"甲乙「丙", 31.5f, 10.0f, 1.0f, 6.0f, 300.0f);
        check(wrapOpen.columns.size() == 2, "F18 opening wraps before itself to avoid column end");
        check(wrapOpen.columns[1].glyphs.front().cp == U'「',
              "F18 opening starts the new column");
        check(wrapOpen.columns[0].glyphs.back().cp != U'「',
              "F18 opening not left at previous column end");
    }

    // ---------------- ① EPUB 流式双栏：中性分栏几何 + 离屏像素/顺序断言 ----------------
    {
        const std::u32string flowText = reading::decode_utf8(
            "天地玄黄宇宙洪荒日月盈昃辰宿列张寒来暑往秋收冬藏闰馀成岁律吕调阳云腾致雨露结为霜"
            "金生丽水玉出昆冈剑号巨阙珠称夜光果珍李柰菜重芥姜海咸河淡鳞潜羽翔龙师火帝鸟官人皇");
        const float cw = 170.0f, ch = 168.0f, fs = 16.0f, lh = 1.6f, gap = 12.0f, ox = 10.0f;
        auto fl = reading::layout_flow_columns(flowText, cw, ch, fs, lh, gap, ox);
        check(fl.columns.size() >= 2, "Flow dual: text fills >=2 columns");

        // 阅读顺序连续：按列拼接码点 == 源（剔除空白/换行），无跳过/重复。
        std::u32string joined;
        for (const auto& c : fl.columns)
            for (const auto& g : c.glyphs) joined.push_back(g.cp);
        std::u32string expected;
        for (char32_t cp : flowText)
            if (cp != U' ' && cp != U'\n' && cp != U'\r' && cp != U'\t') expected.push_back(cp);
        check(joined == expected, "Flow dual: glyph order continuous, no skip/duplicate");

        // 每列字形落在本列矩形内；相邻列矩形不重叠且保留间隙（无截断/越界）。
        bool bounds = true, disjoint = true;
        for (size_t i = 0; i < fl.columns.size(); ++i) {
            const auto& c = fl.columns[i];
            for (const auto& g : c.glyphs)
                if (g.x < c.x - 0.5f || g.x + fs > c.x + cw + 0.5f ||
                    g.y < c.top - 0.5f || g.y > c.bottom + 0.5f)
                    bounds = false;
            if (i + 1 < fl.columns.size() &&
                fl.columns[i + 1].x < c.x + cw + gap - 0.5f)
                disjoint = false;
        }
        check(bounds, "Flow dual: glyphs inside their column rect (no overflow/truncation)");
        check(disjoint, "Flow dual: column rects disjoint with gap");

        // 宿主 paint_flow_spread 同口径槽位：compute_spread 两等宽槽、LTR 不重叠且在视口内。
        auto slots = reading::compute_spread(2, 800.0f, 600.0f, 0.0f, false, false, false, 0);
        check(slots.slots.size() == 2, "Flow dual: compute_spread yields 2 slots");
        check(slots.slots[0].x + slots.slots[0].w <= slots.slots[1].x + 0.5f,
              "Flow dual: LTR slots non-overlap");
        check(slots.slots[0].x >= 0.0f &&
              slots.slots[1].x + slots.slots[1].w <= 800.0f,
              "Flow dual: slots within viewport");

        // 真实 Skia 渲染全部栏：左右栏均有墨迹、栏间间隙带空白、栏外无墨迹。
        const int W = static_cast<int>(std::ceil(fl.width)) + 12;
        const int H = static_cast<int>(std::ceil(fl.height)) + 12;
        auto metrics = render::create_skia_metrics();
        auto target = render::create_skia_target(W, H);
        check(metrics && target, "Flow dual skia metrics/target created");
        if (metrics && target && fl.columns.size() >= 2) {
            litehtml::font_description fd;
            fd.family = "sans-serif"; fd.size = fs; fd.weight = 400;
            litehtml::font_metrics fm{};
            litehtml::uint_ptr hf = metrics->create_font(fd, &fm);
            check(hf != 0, "Flow dual font handle created");
            target->begin(W, H);
            target->clear_background(litehtml::web_color(255, 255, 255, 255));
            const litehtml::web_color ink(0, 0, 0, 255);
            for (const auto& c : fl.columns)
                for (const auto& g : c.glyphs) {
                    litehtml::position pos(g.x, g.y, fs, fs);
                    target->draw_text(hf, utf8_of(g.cp).c_str(), ink, pos);
                }
            target->end();
            const auto& px = target->rgba();
            check(px.size() == static_cast<size_t>(W) * H * 4, "Flow dual pixel buffer size");
            const auto& c0 = fl.columns[0];
            const auto& c1 = fl.columns[1];
            const int leftInk = count_dark(px, W, H,
                static_cast<int>(c0.x), 0, static_cast<int>(c0.x + cw), H);
            const int rightInk = count_dark(px, W, H,
                static_cast<int>(c1.x), 0, static_cast<int>(c1.x + cw), H);
            const int gapInk = count_dark(px, W, H,
                static_cast<int>(c0.x + cw), 0, static_cast<int>(c1.x), H);
            check(leftInk > 20, "Flow dual left column rasterized ink");
            check(rightInk > 20, "Flow dual right column rasterized ink");
            check(gapInk == 0, "Flow dual inter-column gap stays blank (no overlap/bleed)");
            metrics->delete_font(hf);
        }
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

    // ---------------- EPUB 修复批次：前缀 OPF/NCX + 章头 viewport 回退 ----------------
    // docs/epub-load-diagnosis-2026-12-03.md §1/§3：带前缀的 OPF/NCX 此前精确匹配
    // 全失败 → load 拒绝、目录全空；FXL viewport 只在章 head 时 get_fxl_page_size
    // 返回 false → 整本按流式排版全空白。
    {
        const std::string dir = plat::temp_dir() + "sr_epub_fix_prefix";
        const std::string path = make_prefixed_epub(dir);
        check(!path.empty(), "EPUB-fix fixture generated (prefixed OPF/NCX + head viewport)");
        EPUBBook book;
        check(book.load(path), "P0-1: prefixed OPF book loads (container/manifest/spine fallback)");
        check(book.get_spine().size() == 1, "P0-1: prefixed spine parsed");
        check(book.get_title() == "Prefixed Book", "P0-1: dc:title preserved under prefixed metadata");
        const auto& pkg = book.get_ocf_package();
        check(pkg.toc.size() == 1, "P0-1-ext: prefixed NCX navMap/navPoint parsed");
        if (!pkg.toc.empty())
            check(pkg.toc[0].label == "Prefixed Chapter", "P0-1-ext: prefixed navLabel/text parsed");
        check(book.is_fxl(), "P0-1: prefixed opf:meta rendition:layout recognized");
        float pw = 0.0f, ph = 0.0f;
        check(book.get_fxl_page_size(pw, ph) && pw == 640.0f && ph == 960.0f,
              "P1: FXL viewport falls back to first chapter head when OPF has none");
        const std::string ch = book.get_string(book.get_spine()[0].href);
        check(ch.find("PREFIX-CHAPTER-MARKER") != std::string::npos,
              "P0-1: prefixed spine chapter text readable");
        book.clear();
        const BookFormatInfo fi = book.format_info();
        check(fi.format_name == "EPUB" && fi.features.empty() && fi.raw_info.empty(),
              "EPUB format_info empty-state after clear is safe");
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    // ---------------- EPUB 加密声明：字体混淆解密 / DRM 明确拒绝 ----------------
    // 回归三处旧缺陷：encryption.xml 驼峰元素名不匹配（小写精确比较）、
    // identifier 指针比较恒真（密钥候选恒空）、无 dc: 前缀时局部名失配。
    {
        const std::string dir = plat::temp_dir() + "sr_epub_enc";
        const std::string obfPath = make_encrypted_epub(dir, false);
        check(!obfPath.empty(), "EPUB-enc fixture generated");
        EPUBBook b;
        check(b.load(obfPath), "EPUB-enc: font-obfuscated book opens");
        check(b.get_spine().size() == 1, "EPUB-enc: spine parsed");
        const std::vector<uint8_t> font = b.get_binary("OEBPS/", "font.otf");
        check(font.size() == 1200 && font[0] == 'O' && font[1] == 'T' &&
              font[2] == 'T' && font[3] == 'O',
              "EPUB-enc: <identifier> without dc: prefix yields key and decrypts font");

        const std::string drmPath = make_encrypted_epub(dir, true);
        check(!drmPath.empty(), "EPUB-drm fixture generated");
        EPUBBook d;
        check(!d.load(drmPath), "EPUB-drm: content encryption rejected at load");
        check(d.get_error().find("加密") != std::string::npos,
              "EPUB-drm: actionable DRM message instead of garbled text");

        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    // ---------------- F5② FXL 相邻两 spine 完整双文档并排 + 离屏槽位像素 ----------------
    {
        // 中性槽位几何：n=4，封面单页偏移，与 F6 漫画 compute_spread 同口径。
        auto s0 = reading::compute_fxl_spread(4, 800.0f, 600.0f, 1024.0f / 768.0f,
                                              true, false, 0);
        check(s0.slots.size() == 1 && s0.slots[0].cover && s0.slots[0].page == 0,
              "FXL spread0 cover single slot");
        auto s1 = reading::compute_fxl_spread(4, 800.0f, 600.0f, 1024.0f / 768.0f,
                                              true, false, 1);
        check(s1.slots.size() == 2 && s1.slots[0].page == 1 && s1.slots[1].page == 2,
              "FXL spread1 pairs spine1,2");
        check(s1.slots[0].x < s1.slots[1].x, "FXL LTR primary slot on left");
        check(s1.slots[0].x + s1.slots[0].w <= s1.slots[1].x + 0.5f,
              "FXL two slots non-overlap");
        check(s1.slots[0].x >= 0.0f && s1.slots[1].x + s1.slots[1].w <= 800.0f &&
              s1.slots[0].y >= 0.0f && s1.slots[0].y + s1.slots[0].h <= 600.0f,
              "FXL slots within viewport");
        auto s2 = reading::compute_fxl_spread(4, 800.0f, 600.0f, 1024.0f / 768.0f,
                                              true, false, 2);
        // 与 F6 漫画一致：末页奇数时只返回单槽（不补空白槽），宿主循环跳过 page<0。
        check(s2.slots.size() == 1 && s2.slots[0].page == 3,
              "FXL last odd spine yields single slot (F6-consistent)");
        // RTL：先读位（较小页号）在右。
        auto r1 = reading::compute_fxl_spread(4, 800.0f, 600.0f, 1.333f, true, true, 1);
        check(r1.slots[0].page == 1 && r1.slots[1].page == 2 &&
              r1.slots[0].x > r1.slots[1].x, "FXL RTL primary slot on right");
        // 无封面偏移：直接 (0,1) 配对。
        auto p0 = reading::compute_fxl_spread(4, 800.0f, 600.0f, 1.333f, false, false, 0);
        check(p0.slots.size() == 2 && p0.slots[0].page == 0 && p0.slots[1].page == 1,
              "FXL no-cover offset pairs spine0,1");

        // 真实双 spine FXL EPUB：书层暴露两个 spine，且各自 HTML 文档不同。
        const std::string dir = plat::temp_dir() + "sr_e1_fxl2_epub";
        const std::string p = make_two_spine_fxl_epub(dir);
        check(!p.empty(), "FXL2 fixture generated");
        EPUBBook b2;
        check(b2.load(p), "FXL2 EPUBBook::load");
        check(b2.is_fxl(), "FXL2 recognized pre-paginated");
        auto& sp = b2.get_spine();
        check(sp.size() == 2, "FXL2 exposes 2 spines");
        if (sp.size() == 2) {
            const std::string h0 = b2.get_string(sp[0].href);
            const std::string h1 = b2.get_string(sp[1].href);
            check(h0.find("COVER-MARKER-ALPHA") != std::string::npos,
                  "FXL2 spine0 cover document html");
            check(h1.find("PAGE2-MARKER-BETA") != std::string::npos,
                  "FXL2 spine1 adjacent document html");
            check(h0 != h1, "FXL2 adjacent spine documents distinct");
        }

        // 离屏像素合成：两 spine 槽位分别填红/蓝，断言左右槽归属与槽间间隙留白。
        const int W = 800, H = 600;
        auto tgt = render::create_skia_target(W, H);
        check((bool)tgt, "FXL2 skia target created");
        if (tgt) {
            tgt->begin(W, H);
            tgt->clear_background(litehtml::web_color(255, 255, 255, 255));
            auto lay = reading::compute_fxl_spread(3, W, H, 1024.0f / 768.0f,
                                                   true, false, 1);  // spread1 = spine1,2
            check(lay.slots.size() == 2, "FXL2 pixel spread has 2 slots");
            if (lay.slots.size() == 2) {
                tgt->fill_rect(lay.slots[0].x, lay.slots[0].y, lay.slots[0].w, lay.slots[0].h,
                               litehtml::web_color(220, 40, 40, 255));
                tgt->fill_rect(lay.slots[1].x, lay.slots[1].y, lay.slots[1].w, lay.slots[1].h,
                               litehtml::web_color(40, 40, 220, 255));
            }
            tgt->end();
            const auto& px = tgt->rgba();
            auto sample = [&](float fx, float fy) -> std::array<int, 3> {
                int x = std::clamp(static_cast<int>(fx), 0, W - 1);
                int y = std::clamp(static_cast<int>(fy), 0, H - 1);
                size_t o = (static_cast<size_t>(y) * W + x) * 4;
                return {px[o], px[o + 1], px[o + 2]};
            };
            if (lay.slots.size() == 2) {
                auto c0 = sample(lay.slots[0].x + lay.slots[0].w * 0.5f,
                                 lay.slots[0].y + lay.slots[0].h * 0.5f);
                auto c1 = sample(lay.slots[1].x + lay.slots[1].w * 0.5f,
                                 lay.slots[1].y + lay.slots[1].h * 0.5f);
                check(c0[0] > 180 && c0[2] < 90, "FXL2 left slot painted red (spine A)");
                check(c1[2] > 180 && c1[0] < 90, "FXL2 right slot painted blue (spine B)");
                const float gx = (lay.slots[0].x + lay.slots[0].w + lay.slots[1].x) * 0.5f;
                auto gc = sample(gx, H * 0.5f);
                check(gc[0] > 240 && gc[1] > 240 && gc[2] > 240,
                      "FXL2 inter-slot gap stays background (no overlap)");
            }
        }

        // 封面 spread0 单槽：用方形页宽高比使槽位不铺满视口，角落实测为背景白。
        auto covTgt = render::create_skia_target(W, H);
        if (covTgt) {
            covTgt->begin(W, H);
            covTgt->clear_background(litehtml::web_color(255, 255, 255, 255));
            auto cov = reading::compute_fxl_spread(3, W, H, 1.0f, true, false, 0);
            check(cov.slots.size() == 1 && cov.slots[0].cover, "FXL2 cover spread single slot");
            if (cov.slots.size() == 1) {
                covTgt->fill_rect(cov.slots[0].x, cov.slots[0].y, cov.slots[0].w, cov.slots[0].h,
                                  litehtml::web_color(220, 40, 40, 255));
            }
            covTgt->end();
            const auto& cpx = covTgt->rgba();
            const size_t corner = (static_cast<size_t>(H - 3) * W + (W - 3)) * 4;
            check(cpx[corner] > 240 && cpx[corner + 1] > 240 && cpx[corner + 2] > 240,
                  "FXL2 cover single slot leaves opposite corner blank");
        }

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
        check(p.layout_mode == 0 && !p.two_page && !p.vertical && p.fxl_dual,
              "Prefs defaults (single, fxl_dual on)");
        check(!p.two_page_active() && !p.cover_offset_active(),
              "A1 derived off in default single mode");
        p.layout_mode = 1;   // Facing：双页配对，无封面偏移
        p.vertical = true;
        p.fxl_dual = false;
        p.save();

        reading::ReadingViewPrefs p2 = reading::ReadingViewPrefs::load();
        check(p2.layout_mode == 1 && p2.two_page_active() && !p2.cover_offset_active(),
              "Prefs settings.toml roundtrip (Facing derives two-page)");
        check(p2.two_page && p2.vertical && !p2.fxl_dual,
              "Legacy mirror keys double-written (two_page/vertical/fxl_dual)");

        // 损坏/缺键文件不崩溃，回落默认。
        plat::set_env("SR_SETTINGS_DIR", (dir + "_missing").c_str());
        reading::ReadingViewPrefs p3 = reading::ReadingViewPrefs::load();
        check(!p3.two_page_active() && p3.fxl_dual, "Prefs missing file falls back defaults");

        // Book/Comic 模式派生封面偏移（A3 内核语义）。
        p3.layout_mode = 2;
        check(p3.cover_offset_active(), "Book view derives cover offset");
        p3.layout_mode = 3;
        check(p3.cover_offset_active(), "Comic mode derives cover offset");
        p3.layout_mode = 1;
        check(!p3.cover_offset_active(), "Facing has no cover offset");

        // 旧 reading_view.ini 一次性迁移：无 [reading_view] 节时值并入 settings.toml
        // 并删除 ini；two_page=1 就近归并为书籍视图（图像/FXL 通道现状行为，§3.1）。
        const std::string mdir = dir + "_mig";
        std::filesystem::remove_all(mdir, ec);   // 复跑隔离：清掉上次遗留的 settings.toml/ini
        std::filesystem::create_directories(mdir, ec);
        plat::set_env("SR_SETTINGS_DIR", mdir.c_str());
        {
            FILE* f = plat::fopen_utf8((mdir + "/reading_view.ini").c_str(), "wb");
            if (f) {
                std::fputs("two_page=1\nvertical=1\nfxl_dual=0\n", f);
                std::fclose(f);
            }
        }
        reading::ReadingViewPrefs m1 = reading::ReadingViewPrefs::load();
        check(m1.layout_mode == 2 && m1.two_page && m1.vertical && !m1.fxl_dual,
              "Legacy ini migrated to book view + modifiers");
        check(!std::filesystem::exists(std::filesystem::path(mdir) / "reading_view.ini"),
              "Legacy ini removed after migration");
        check(std::filesystem::exists(std::filesystem::path(mdir) / "settings.toml"),
              "settings.toml created with [reading_view]");
        reading::ReadingViewPrefs m2 = reading::ReadingViewPrefs::load();
        check(m2.layout_mode == 2 && m2.two_page && m2.vertical && !m2.fxl_dual,
              "Migrated values reload from toml");

        // §3.1 漫画右开归并：ini two_page=1 + 同文件 [comic] rtl=1 → 漫画模式。
        const std::string cdir = dir + "_mig_comic";
        std::filesystem::remove_all(cdir, ec);
        std::filesystem::create_directories(cdir, ec);
        plat::set_env("SR_SETTINGS_DIR", cdir.c_str());
        {
            FILE* f = plat::fopen_utf8((cdir + "/reading_view.ini").c_str(), "wb");
            if (f) { std::fputs("two_page=1\n", f); std::fclose(f); }
            f = plat::fopen_utf8((cdir + "/settings.toml").c_str(), "wb");
            if (f) { std::fputs("[comic]\nrtl = 1\n", f); std::fclose(f); }
        }
        reading::ReadingViewPrefs m3 = reading::ReadingViewPrefs::load();
        check(m3.layout_mode == 3 && m3.two_page_active(),
              "Legacy two_page + comic rtl migrates to comic mode");
        {
            // 双写断言：迁移结果应回写 [reading_view] layout_mode=3 到同文件。
            std::ifstream f(cdir + "/settings.toml");
            std::string text((std::istreambuf_iterator<char>(f)),
                             std::istreambuf_iterator<char>());
            check(text.find("layout_mode") != std::string::npos,
                  "Comic migration double-writes layout_mode");
        }

        // 非法 layout_mode 值钳制 0..3。
        {
            FILE* f = plat::fopen_utf8((cdir + "/settings.toml").c_str(), "wb");
            if (f) { std::fputs("[reading_view]\nlayout_mode = 99\n", f); std::fclose(f); }
        }
        check(reading::ReadingViewPrefs::load().layout_mode == 3,
              "Out-of-range layout_mode clamps");
        std::filesystem::remove_all(cdir, ec);
    }

    // P1a：per-book 偏好分节隔离 + 缺节回落全局。
    {
        const std::string bdir = plat::temp_dir() + "sr_p1a_book_prefs_" +
            std::to_string(std::hash<std::string>{}(plat::temp_dir()));
        std::error_code ec;
        std::filesystem::remove_all(bdir, ec);
        std::filesystem::create_directories(bdir, ec);
        plat::set_env("SR_SETTINGS_DIR", bdir.c_str());

        // 先写一个全局默认（layout_mode=1, continuous=false）。
        reading::ReadingViewPrefs g;
        g.layout_mode = 1; g.continuous = false; g.sync_derived();
        g.save();   // 空键 → 全局 [reading_view]

        // 两本书各自存不同偏好。
        reading::ReadingViewPrefs a;
        a.layout_mode = 2; a.continuous = true; a.vertical = true; a.sync_derived();
        a.save("book_A");
        reading::ReadingViewPrefs b;
        b.layout_mode = 0; b.continuous = false; b.fxl_dual = false; b.sync_derived();
        b.save("book_B");

        const auto la = reading::ReadingViewPrefs::load("book_A");
        check(la.layout_mode == 2 && la.continuous && la.vertical,
              "P1a per-book A keeps its own prefs (no cross-talk)");
        const auto lb = reading::ReadingViewPrefs::load("book_B");
        check(lb.layout_mode == 0 && !lb.continuous && !lb.fxl_dual,
              "P1a per-book B keeps its own prefs (no cross-talk)");
        // 全局节未被 A/B 覆写。
        const auto lg = reading::ReadingViewPrefs::load();
        check(lg.layout_mode == 1 && !lg.continuous,
              "P1a global section untouched by per-book saves");
        // 未写过的书 C：缺节回落读全局默认。
        const auto lc = reading::ReadingViewPrefs::load("book_C");
        check(lc.layout_mode == 1 && !lc.continuous,
              "P1a unmodified book C falls back to global default");
        // 分节键稳定：同键再 load 结果一致。
        const auto la2 = reading::ReadingViewPrefs::load("book_A");
        check(la2.layout_mode == 2 && la2.continuous,
              "P1a per-book key is stable across loads");

        // B-1：旧版本按原始路径写的节，在身份键缺节时仍可读（升级兼容），
        // 且不会污染只按身份键的正常读取。
        reading::ReadingViewPrefs oldraw;
        oldraw.layout_mode = 3; oldraw.vertical = true; oldraw.sync_derived();
        oldraw.save("D:/books/legacy.epub");   // 模拟旧版原始路径键
        const auto lold = reading::ReadingViewPrefs::load(
            "d:/books/legacy.epub", "D:/books/legacy.epub");
        check(lold.layout_mode == 3 && lold.vertical,
              "B-1 legacy raw-path section is read as fallback");
        const auto lnold = reading::ReadingViewPrefs::load("d:/books/legacy.epub");
        check(lnold.layout_mode == 1 && !lnold.continuous,
              "B-1 identity-only load ignores legacy raw-path section");

        std::filesystem::remove_all(bdir, ec);
    }

    // P1：默认阅读模式仅作初始值来源——新装/缺键生效，显式 [reading_view] 不覆盖。
    {
        const std::string pdir = plat::temp_dir() + "sr_p1_default_reading_" +
            std::to_string(std::hash<std::string>{}(plat::temp_dir()));
        std::error_code ec;
        std::filesystem::remove_all(pdir, ec);
        std::filesystem::create_directories(pdir, ec);
        plat::set_env("SR_SETTINGS_DIR", pdir.c_str());

        // 新装：无 [reading_view]，仅 [general] default_* → 用作初始值。
        {
            FILE* f = plat::fopen_utf8((pdir + "/settings.toml").c_str(), "wb");
            if (f) { std::fputs("[general]\ndefault_layout_mode = 2\ndefault_continuous = 1\n", f);
                     std::fclose(f); }
        }
        const auto fresh = reading::ReadingViewPrefs::load();
        check(fresh.layout_mode == 2 && fresh.continuous && fresh.two_page_active() &&
              fresh.cover_offset_active(),
              "P1: [general] defaults initialize a fresh install");

        // 已有用户：显式 [reading_view] 值优先于默认值。
        {
            FILE* f = plat::fopen_utf8((pdir + "/settings.toml").c_str(), "wb");
            if (f) { std::fputs("[general]\ndefault_layout_mode = 3\ndefault_continuous = 1\n"
                                "[reading_view]\nlayout_mode = 0\ncontinuous = 0\n", f);
                     std::fclose(f); }
        }
        const auto existing = reading::ReadingViewPrefs::load();
        check(existing.layout_mode == 0 && !existing.continuous,
              "P1: explicit [reading_view] values are never overridden");

        // [reading_view] 节存在但缺 layout_mode/continuous 键 → 用默认值。
        {
            FILE* f = plat::fopen_utf8((pdir + "/settings.toml").c_str(), "wb");
            if (f) { std::fputs("[general]\ndefault_layout_mode = 1\ndefault_continuous = 1\n"
                                "[reading_view]\nfxl_dual = 0\n", f);
                     std::fclose(f); }
        }
        const auto partial = reading::ReadingViewPrefs::load();
        check(partial.layout_mode == 1 && partial.continuous && partial.two_page_active(),
              "P1: missing [reading_view] keys take defaults");

        std::filesystem::remove_all(pdir, ec);
    }

    // ---- C 批：DjVu 划选 zone 求交提取纯函数（sel::extract_zone_text）----
    {
        using sel::PageTextLine;
        using sel::PageTextWord;
        using sel::extract_zone_text;

        // 两行 zone（归一化左上原点）：整页选区 → y 序拼接，行间 \n。
        std::vector<PageTextLine> two;
        {
            PageTextLine l1; l1.x = 0.1f; l1.y = 0.10f; l1.w = 0.8f; l1.h = 0.04f;
            l1.text = utf8_of(0x7B2C) + utf8_of(0x4E00) + utf8_of(0x884C); // 第一行
            PageTextLine l2; l2.x = 0.1f; l2.y = 0.20f; l2.w = 0.8f; l2.h = 0.04f;
            l2.text = utf8_of(0x7B2C) + utf8_of(0x4E8C) + utf8_of(0x884C); // 第二行
            two.push_back(l1); two.push_back(l2);
        }
        check(extract_zone_text(two, 0.0f, 0.0f, 1.0f, 1.0f) ==
                  (utf8_of(0x7B2C) + utf8_of(0x4E00) + utf8_of(0x884C) + "\n" +
                   utf8_of(0x7B2C) + utf8_of(0x4E8C) + utf8_of(0x884C)),
              "DjVu zone: full-page select joins lines with \\n");
        check(extract_zone_text(two, 0.0f, 0.15f, 1.0f, 0.2f) ==
                  (utf8_of(0x7B2C) + utf8_of(0x4E8C) + utf8_of(0x884C)),
              "DjVu zone: selection on line 2 only picks line 2");
        check(extract_zone_text(two, 0.0f, 0.5f, 1.0f, 0.2f).empty(),
              "DjVu zone: selection off lines yields empty text");
        check(extract_zone_text(two, 0.5f, 0.1f, 0.0f, 0.2f).empty(),
              "DjVu zone: zero-width selection yields empty text");
        check(extract_zone_text({}, 0.0f, 0.0f, 1.0f, 1.0f).empty(),
              "DjVu zone: empty zone data yields empty text");

        // 乱序 zone 行：按 y 升序输出（阅读序）。
        {
            std::vector<PageTextLine> rev = two;
            std::reverse(rev.begin(), rev.end());
            check(extract_zone_text(rev, 0.0f, 0.0f, 1.0f, 1.0f) ==
                      (utf8_of(0x7B2C) + utf8_of(0x4E00) + utf8_of(0x884C) + "\n" +
                       utf8_of(0x7B2C) + utf8_of(0x4E8C) + utf8_of(0x884C)),
                  "DjVu zone: out-of-order lines sorted by y");
        }

        // 词级 x 区间取词：拉丁词间补空格。
        {
            PageTextLine l; l.x = 0.0f; l.y = 0.0f; l.w = 1.0f; l.h = 0.05f;
            PageTextWord w1; w1.x = 0.00f; w1.w = 0.30f; w1.h = 0.05f; w1.y = 0.0f;
            w1.text = "hello";
            PageTextWord w2; w2.x = 0.35f; w2.w = 0.30f; w2.h = 0.05f; w2.y = 0.0f;
            w2.text = "world";
            PageTextWord w3; w3.x = 0.75f; w3.w = 0.25f; w3.h = 0.05f; w3.y = 0.0f;
            w3.text = "end";
            l.text = "hello world end";
            l.words = {w1, w2, w3};
            check(extract_zone_text({l}, 0.0f, 0.0f, 0.5f, 0.05f) == "hello world",
                  "DjVu zone: word-level x-range crops words with spaces");
            check(extract_zone_text({l}, 0.0f, 0.0f, 1.0f, 0.05f) == "hello world end",
                  "DjVu zone: word-level full select keeps all words");
        }

        // CJK 词块：相邻词无拉丁词尾/词首时不补空格。
        {
            PageTextLine l; l.x = 0.0f; l.y = 0.0f; l.w = 1.0f; l.h = 0.05f;
            PageTextWord w1; w1.x = 0.0f; w1.w = 0.5f; w1.h = 0.05f; w1.y = 0.0f;
            w1.text = utf8_of(0x4E2D) + utf8_of(0x6587);   // 中文
            PageTextWord w2; w2.x = 0.5f; w2.w = 0.5f; w2.h = 0.05f; w2.y = 0.0f;
            w2.text = utf8_of(0x6D4B) + utf8_of(0x8BD5);   // 测试
            l.text = w1.text + w2.text;
            l.words = {w1, w2};
            // 词级取词口径：与选区相交的整个词块入文（同浏览器选区），
            // CJK 块间无拉丁词尾/词首不补空格。
            check(extract_zone_text({l}, 0.25f, 0.0f, 0.5f, 0.05f) ==
                      (utf8_of(0x4E2D) + utf8_of(0x6587) + utf8_of(0x6D4B) + utf8_of(0x8BD5)),
                  "DjVu zone: CJK word blocks join without space");
        }

        // 无词级数据：按 x 区间占行宽比例截取字符（UTF-8 边界安全）。
        {
            PageTextLine l; l.x = 0.0f; l.y = 0.0f; l.w = 1.0f; l.h = 0.05f;
            l.text = "0123456789";
            check(extract_zone_text({l}, 0.0f, 0.0f, 0.5f, 0.05f) == "01234",
                  "DjVu zone: proportional x-crop without word data");
            std::string cjk10;
            for (uint32_t i = 0; i < 10; ++i) cjk10 += utf8_of(0x4E00 + i);
            l.text = cjk10;
            std::string half;
            for (uint32_t i = 0; i < 5; ++i) half += utf8_of(0x4E00 + i);
            check(extract_zone_text({l}, 0.0f, 0.0f, 0.5f, 0.05f) == half,
                  "DjVu zone: proportional x-crop respects UTF-8 boundaries");
        }

        // C7：字宽累积 + 拉丁词边界对齐（无词级 zone 时不再切断单词）。
        {
            PageTextLine l; l.x = 0.0f; l.y = 0.0f; l.w = 1.0f; l.h = 0.05f;
            l.text = "hello world";
            // 选到 60% 行宽：不再把 world 切成 "hello wo"。
            check(extract_zone_text({l}, 0.0f, 0.0f, 0.6f, 0.05f) == "hello world",
                  "C7: Latin word not split at crop boundary");
            // 选到 40%：落在 hello 中间 → 对齐到词尾，仍是完整 hello。
            check(extract_zone_text({l}, 0.0f, 0.0f, 0.4f, 0.05f) == "hello",
                  "C7: crop aligns to Latin word end");
            // 从词中间起选：回退到词首，得到完整 world。
            check(extract_zone_text({l}, 0.55f, 0.0f, 0.45f, 0.05f) == "world",
                  "C7: crop aligns to Latin word start");
            // 字宽差异：CJK 全宽 + 拉丁窄，等宽假设会多取 'a'，新口径只取 '中'。
            l.text = utf8_of(0x4E2D) + "ab";
            check(extract_zone_text({l}, 0.0f, 0.0f, 0.5f, 0.05f) ==
                      utf8_of(0x4E2D),
                  "C7: width-aware crop (CJK vs Latin) beats equal-width assumption");
            // 四字节 UTF-8（emoji）边界安全。
            l.text = utf8_of(0x1F600) + utf8_of(0x4E2D);
            check(extract_zone_text({l}, 0.0f, 0.0f, 0.5f, 0.05f) == utf8_of(0x1F600),
                  "C7: 4-byte UTF-8 crop stays on character boundary");
        }

        // C1/C2：视图换算纯函数（offset 文档单位、先除 zoom、补 offset_y）。
        {
            sel::ViewMapping vm{ 2.0f, 30.0f, 200.0f, 15.0f };
            const sel::Point doc = sel::client_to_doc(160.0f, 410.0f, vm);
            check(std::fabs(doc.x - 50.0f) < 0.01f &&
                  std::fabs(doc.y - 390.0f) < 0.01f,
                  "C1: client_to_doc divides zoom then subtracts doc-unit offsets");
            const sel::Point scr = sel::doc_to_client(doc.x, doc.y, vm);
            check(std::fabs(scr.x - 160.0f) < 0.01f &&
                  std::fabs(scr.y - 410.0f) < 0.01f,
                  "C2: doc_to_client inverse maps highlight to same screen point");
            // zoom=1 时退化为 屏幕X-offset_x、屏幕Y+scroll_y-offset_y。
            const sel::Point doc1 = sel::client_to_doc(100.0f, 80.0f,
                                                       sel::ViewMapping{1.0f, 10.0f, 40.0f, 5.0f});
            check(std::fabs(doc1.x - 90.0f) < 0.01f && std::fabs(doc1.y - 115.0f) < 0.01f,
                  "C1/C2: zoom=1 degenerate mapping");
        }
    }

    // ---------------- 分页设计 B：Single 严格分页 + 连续页带（无头取证） ----------------
    {
        // B0：两轴正交——continuous 是 [reading_view] 独立布尔键，与四模式互不改写；
        //      新档默认 false=分页；缺键时 A2 从旧 [view] page_mode 派生。
        {
            // 独立于上一持久化测试块的 SR_SETTINGS_DIR（上一块结束时落在已删除目录）。
            const std::string bdir = plat::temp_dir() + "sr_b_paging_base_" +
                std::to_string(std::hash<std::string>{}(plat::temp_dir()));
            std::error_code bec;
            std::filesystem::remove_all(bdir, bec);
            std::filesystem::create_directories(bdir, bec);
            plat::set_env("SR_SETTINGS_DIR", bdir.c_str());
            reading::ReadingViewPrefs d;
            check(!d.continuous && d.paged(), "Paging axis default = Paged (new config)");
            d.layout_mode = 3; d.continuous = true; d.save();
            reading::ReadingViewPrefs q = reading::ReadingViewPrefs::load();
            check(q.layout_mode == 3 && q.continuous,
                  "Orthogonal roundtrip: Comic + Continuous");
            d.layout_mode = 0; d.continuous = false; d.save();
            q = reading::ReadingViewPrefs::load();
            check(q.layout_mode == 0 && q.paged(),
                  "Orthogonal roundtrip: Single + Paged");

            const std::string mdir = plat::temp_dir() + "sr_b_paging_mig_" +
                std::to_string(std::hash<std::string>{}(plat::temp_dir()));
            std::error_code ec;
            std::filesystem::remove_all(mdir, ec);
            std::filesystem::create_directories(mdir, ec);
            plat::set_env("SR_SETTINGS_DIR", mdir.c_str());
            {
                FILE* f = plat::fopen_utf8((mdir + "/settings.toml").c_str(), "wb");
                if (f) { std::fputs("[reading_view]\nlayout_mode = 1\n[view]\npage_mode = 0\n", f); std::fclose(f); }
            }
            check(reading::ReadingViewPrefs::load().continuous,
                  "A2 migration: missing continuous derives from page_mode=0 (continuous)");
            {
                FILE* f = plat::fopen_utf8((mdir + "/settings.toml").c_str(), "wb");
                if (f) { std::fputs("[reading_view]\nlayout_mode = 1\n[view]\npage_mode = 1\n", f); std::fclose(f); }
            }
            check(!reading::ReadingViewPrefs::load().continuous,
                  "A2 migration: page_mode=1 derives Paged");
            // 回归：连续轴不改变四模式的 spread 派生语义。
            reading::ReadingViewPrefs r;
            r.continuous = true;
            r.layout_mode = 1;
            check(r.two_page_active() && !r.cover_offset_active(),
                  "Regression: Facing derivation unchanged by Continuous");
            r.layout_mode = 2;
            check(r.two_page_active() && r.cover_offset_active(),
                  "Regression: Book derivation unchanged by Continuous");
            r.layout_mode = 3;
            check(r.cover_offset_active(),
                  "Regression: Comic derivation unchanged by Continuous");
            std::filesystem::remove_all(mdir, ec);
        }

        // B1：单页几何——contain 居中，页矩形严格落在视口内（相邻页不可能残留）。
        {
            const auto fit = reading::compute_single_page_view(400.0f, 600.0f, 800.0f, 600.0f);
            check(std::abs(fit.scale - 1.0f) < 1e-4f && std::abs(fit.w - 400.0f) < 0.01f,
                  "Single fit: tall page scaled to viewport height");
            check(std::abs(fit.x - 200.0f) < 0.01f && std::abs(fit.y) < 0.01f,
                  "Single fit: page horizontally centered");
            const auto letter = reading::compute_single_page_view(200.0f, 150.0f, 800.0f, 600.0f, 20.0f);
            check(letter.x >= 0.0f && letter.y >= 0.0f &&
                  letter.x + letter.w <= 800.0f && letter.y + letter.h <= 600.0f,
                  "Single fit: small page letterboxed inside viewport (SumatraPDF margin)");
            check(std::abs(letter.x - (800.0f - letter.w) * 0.5f) < 0.01f &&
                  std::abs(letter.y - (600.0f - letter.h) * 0.5f) < 0.01f,
                  "Single fit: small page centered both axes");
            check(letter.w <= 760.01f && letter.h <= 560.01f,
                  "Single fit: margin honored");
        }

        // B2：连续页带——页边界严格相接（无空隙断裂），y→页索引映射可逆。
        {
            const auto strip = reading::compute_continuous_strip({ 100.0f, 120.0f, 80.0f });
            check(strip.pages.size() == 3 && std::abs(strip.total_height - 300.0f) < 0.01f,
                  "Continuous strip: total height equals sum of pages");
            bool seamless = true;
            for (size_t i = 1; i < strip.pages.size(); ++i)
                if (std::abs(strip.pages[i].top -
                             (strip.pages[i - 1].top + strip.pages[i - 1].height)) > 1e-4f)
                    seamless = false;
            check(seamless, "Continuous strip: adjacent page tops touch (no gap)");
            check(reading::continuous_page_at(strip, 99.9f) == 0 &&
                  reading::continuous_page_at(strip, 100.0f) == 1 &&
                  reading::continuous_page_at(strip, 219.9f) == 1 &&
                  reading::continuous_page_at(strip, 220.0f) == 2,
                  "Continuous strip: y maps to correct page across boundaries");
            check(std::abs(reading::continuous_page_top(strip, 2) - 220.0f) < 0.01f,
                  "Continuous strip: page top lookup");
        }

        // B3：翻页键/点击翻页整页 ±1，钳到首尾不跳页。
        {
            check(pgmath::page_step(0, 1, 5) == 1 && pgmath::page_step(2, -1, 5) == 1,
                  "Paging: step moves exactly one page each direction");
            check(pgmath::page_step(4, 1, 5) == 4 && pgmath::page_step(0, -1, 5) == 0,
                  "Paging: clamped at last/first page");
            check(pgmath::page_step(2, 7, 5) == 3 && pgmath::page_step(2, -7, 5) == 1,
                  "Paging: direction-only (no multi-page jump on one key)");
        }

        // B4：单页像素取证——视口内只有当前页的墨迹，四周留白为背景。
        {
            const int W = 800, H = 600;
            auto target = render::create_skia_target(W, H);
            check(target != nullptr, "Single pixel: skia target created");
            if (target) {
                const auto fit = reading::compute_single_page_view(200.0f, 150.0f, W, H, 20.0f);
                target->begin(W, H);
                target->clear_background(litehtml::web_color(255, 255, 255, 255));
                target->fill_rect(fit.x, fit.y, fit.w, fit.h,
                                  litehtml::web_color(30, 30, 30, 255));
                target->end();
                const auto& px = target->rgba();
                check(px.size() == static_cast<size_t>(W) * H * 4,
                      "Single pixel: buffer size");
                // 页矩形边界为浮点：空白带用 floor/ceil 取安全边界，避免把页边缘
                // 抗锯齿像素误算进"相邻页区域"。
                const int x0 = static_cast<int>(std::ceil(fit.x)) + 2;
                const int y0 = static_cast<int>(std::ceil(fit.y)) + 2;
                const int x1 = static_cast<int>(std::floor(fit.x + fit.w)) - 2;
                const int y1 = static_cast<int>(std::floor(fit.y + fit.h)) - 2;
                const int leftEnd = static_cast<int>(std::floor(fit.x));
                const int topEnd = static_cast<int>(std::floor(fit.y));
                const int rightStart = static_cast<int>(std::ceil(fit.x + fit.w)) + 1;
                const int bottomStart = static_cast<int>(std::ceil(fit.y + fit.h)) + 1;
                check(count_dark(px, W, H, x0, y0, x1, y1) > 100,
                      "Single pixel: current page actually rasterized");
                check(count_dark(px, W, H, 0, 0, W, topEnd) == 0 &&
                      count_dark(px, W, H, 0, bottomStart, W, H) == 0,
                      "Single pixel: adjacent-page regions stay blank (no residual)");
                check(count_dark(px, W, H, 0, 0, leftEnd, H) == 0 &&
                      count_dark(px, W, H, rightStart, 0, W, H) == 0,
                      "Single pixel: side margins filled with background");
            }
        }

        // B5：连续像素取证——相邻两页同屏可见，页边界行无空白带。
        {
            const int W = 400, H = 240;
            const float scrollY = 80.0f;
            const auto strip = reading::compute_continuous_strip({ 100.0f, 100.0f, 100.0f });
            auto target = render::create_skia_target(W, H);
            check(target != nullptr, "Continuous pixel: skia target created");
            if (target) {
                target->begin(W, H);
                target->clear_background(litehtml::web_color(255, 255, 255, 255));
                const litehtml::web_color pages[3] = {
                    { 40, 40, 40, 255 }, { 100, 60, 60, 255 }, { 60, 100, 60, 255 }
                };
                for (size_t i = 0; i < strip.pages.size(); ++i) {
                    const float y = strip.pages[i].top - scrollY;
                    target->fill_rect(0.0f, y, static_cast<float>(W),
                                      strip.pages[i].height, pages[i]);
                }
                target->end();
                const auto& px = target->rgba();
                auto red = [&](int y) {
                    return px[(static_cast<size_t>(y) * W + W / 2) * 4];
                };
                check(count_dark(px, W, H, 0, 0, W, 19) > 0 &&
                      count_dark(px, W, H, 0, 21, W, 119) > 0,
                      "Continuous pixel: two adjacent pages visible in one viewport");
                check(red(19) != 255 && red(20) != 255 && red(119) != 255 && red(120) != 255,
                      "Continuous pixel: no blank band at either page boundary");
                check(reading::continuous_page_at(strip, scrollY + 20.0f) == 1 &&
                      reading::continuous_page_at(strip, scrollY + 120.0f) == 2,
                      "Continuous pixel: visible bands match page index mapping");
            }
        }
    }

    // A2：目录层级化——平铺 depth 序列 → 父子下标；跳跃钳制防孤儿。
    {
        const std::vector<int> depths{ 0, 1, 2, 1, 0 };
        const std::vector<int> parents = toctree::build_parents(depths);
        const std::vector<int> expected{ -1, 0, 1, 0, -1 };
        check(parents == expected, "A2 TOC: depth 0/1/2/1/0 builds parent chain");
    }
    {
        // 从 0 直接跳到 3：钳制到当前最深+1(=1)，不产生悬空父。
        const std::vector<int> parents = toctree::build_parents({ 0, 3, 1 });
        const std::vector<int> expected{ -1, 0, 0 };
        check(parents == expected, "A2 TOC: depth jump clamped to deepest+1");
    }
    {
        const std::vector<int> parents = toctree::build_parents({ 2, -1, 0 });
        const std::vector<int> expected{ -1, -1, -1 };
        check(parents == expected, "A2 TOC: leading deep and negative depth clamp to root");
    }

    // A2 增量：默认折叠态 / 当前章节路径展开 / 右键菜单状态查询。
    {
        const std::vector<int> parents = toctree::build_parents({ 0, 1, 2, 1, 0 });
        const std::vector<std::string> keys{ "a", "b", "c", "d", "e" };
        const std::unordered_set<std::string> none;
        const std::vector<char> allCollapsed =
            toctree::expansion_states(keys, none, -1, parents);
        check(allCollapsed == std::vector<char>(5, 0),
              "A2 TOC: no memory + no current chapter => all collapsed by default");

        const std::vector<char> currentPath =
            toctree::expansion_states(keys, none, 2, parents);
        check(currentPath == std::vector<char>({ 1, 1, 1, 0, 0 }),
              "A2 TOC: current chapter path auto-expanded to root");

        const std::unordered_set<std::string> saved{ "e" };
        const std::vector<char> remembered =
            toctree::expansion_states(keys, saved, -1, parents);
        check(remembered == std::vector<char>({ 0, 0, 0, 0, 1 }),
              "A2 TOC: saved expanded id restored");

        check(toctree::has_children(parents, 1) && !toctree::has_children(parents, 4),
              "A2 TOC: context-menu has-children state query");
        check(toctree::path_to_root(parents, 2) == std::vector<int>({ 0, 1, 2 }),
              "A2 TOC: path-to-root query for current chapter");
    }

    // ---------------- 跨章无缝连续：章带纯模型无头取证 ----------------
    {
        using reading::cont::ChapterBand;
        using reading::cont::band_scroll_step;
        using reading::cont::band_virtual_pos;
        using reading::cont::band_covers_viewport;
        const ChapterBand b{ 500.0f, 700.0f, 600.0f, 300.0f };

        auto s1 = band_scroll_step(b, 0.0f, 100.0f);
        check(!s1.promoted && s1.spine_delta == 0 && s1.scroll == 100.0f,
              "cont: intra-chapter scroll never promotes");
        auto s2 = band_scroll_step(b, 650.0f, 100.0f);
        check(s2.promoted && s2.spine_delta == 1 && s2.scroll == 50.0f,
              "cont: forward promotion carries overflow without loss (750→50)");
        auto s3 = band_scroll_step(b, 20.0f, -100.0f);
        check(s3.promoted && s3.spine_delta == -1 && s3.scroll == 420.0f,
              "cont: backward promotion lands near previous chapter bottom");

        const ChapterBand first{ 0.0f, 700.0f, 600.0f, 300.0f };
        auto e1 = band_scroll_step(first, 0.0f, -50.0f);
        check(!e1.promoted && e1.at_edge && e1.scroll == 0.0f,
              "cont: book start clamps (no blank above first chapter)");
        const ChapterBand last{ 500.0f, 700.0f, 0.0f, 300.0f };
        auto e2 = band_scroll_step(last, 300.0f, 200.0f);
        check(!e2.promoted && e2.at_edge && e2.scroll == 400.0f,
              "cont: book end clamps (no blank below last chapter)");

        // scroll 单调：晋升只平移章原点，虚拟位置严格等于 before + dy。
        float beforeH = 500.0f;
        const float v0 = band_virtual_pos(beforeH, 650.0f);
        auto st = band_scroll_step(b, 650.0f, 100.0f);
        beforeH += b.cur_h;
        const float v1 = band_virtual_pos(beforeH, st.scroll);
        check(std::fabs(v1 - (v0 + 100.0f)) < 0.01f,
              "cont: virtual scroll monotonic across promotion (no jump)");
        check(band_covers_viewport(b, st.scroll) && band_covers_viewport(b, 0.0f),
              "cont: viewport covered by band before and after promotion");

        float sc = 0.0f;
        bool covered = true;
        for (int i = 0; i < 12; ++i) {
            sc = band_scroll_step(b, sc, 80.0f).scroll;
            if (!band_covers_viewport(b, sc)) covered = false;
        }
        check(covered, "cont: viewport always covered across scroll sequence (no blank rows)");

        // 往返稳定：正向跨章后再反向跨回，回到同章同章内 scroll。
        auto fwd = band_scroll_step(b, 100.0f, 600.0f);
        check(fwd.promoted && fwd.spine_delta == 1 && fwd.scroll == 0.0f,
              "cont: roundtrip forward promotion (700→0)");
        const ChapterBand rotated{ 700.0f, 600.0f, 500.0f, 300.0f };
        auto back = band_scroll_step(rotated, fwd.scroll, -600.0f);
        check(back.promoted && back.spine_delta == -1 &&
              std::fabs(back.scroll - 100.0f) < 0.01f,
              "cont: roundtrip returns to original chapter-local scroll");

        // 短章回归（Dramatic Portrait 扉页章卡死）：next_h < vh 时钳制上限
        // 不得低于晋升阈值 cur_h，否则 scroll 停在 maxS < cur_h 永远无法晋升。
        const ChapterBand shortNext{ 500.0f, 512.757f, 303.256f, 638.0f };
        float ss = 0.0f;
        bool promotedShort = false;
        for (int i = 0; i < 40 && !promotedShort; ++i) {
            auto stepShort = band_scroll_step(shortNext, ss, 80.0f);
            if (stepShort.promoted) { promotedShort = true; break; }
            ss = stepShort.scroll;
        }
        check(promotedShort, "cont: short next chapter (next_h < vh) still promotes");
        // 钳制上限本身：有下一章时 maxS >= cur_h（可滚到晋升点）。
        auto clampProbe = band_scroll_step(shortNext, 400.0f, 10000.0f);
        check(clampProbe.promoted && clampProbe.spine_delta == 1,
              "cont: large dy past short chapter promotes instead of clamping");
    }

    // ---------------- 真机滚轮等价路径：Single+Continuous 页族书复现 ----------------
    // 真机 cont-04/05/06：436 页 DjVu（is_paged）+ Single+Continuous，滚轮逐档
    // 后仍 1/436 · 0%（CPU 55% 是相邻页预取，非滚动推进）。根因不在 band 模型，
    // 而在宿主 sync_vscroll 把 scroll_y 钳回章内 doc_h-vh：每次滚轮 dy 都被吃掉，
    // 晋升阈值（scroll>=doc_h）不可达。下列用例用同一 dy 序列跑 band_scroll_step
    // + 修复后的 band_max_scroll，并保留旧钳制作反例护栏。
    {
        using reading::cont::ChapterBand;
        using reading::cont::band_scroll_step;
        using reading::cont::band_max_scroll;
        using reading::cont::band_progress;
        using reading::cont::band_virtual_pos;
        using reading::cont::band_covers_viewport;

        const float pageH = 600.0f, vh = 300.0f;
        const ChapterBand band{ 0.0f, pageH, pageH, vh };
        const float dy = 80.0f;   // 一滚轮档换算到文档 px（缩放=1）

        // 钳制口径：分页/章内不变；连续页带含相邻下一页；末页退回章内。
        check(std::fabs(band_max_scroll(pageH, pageH, vh, false) - 300.0f) < 0.01f,
              "wheel-clamp: paged/chapter-local max unchanged (300)");
        check(std::fabs(band_max_scroll(pageH, pageH, vh, true) - 900.0f) < 0.01f,
              "wheel-clamp: continuous stack max includes next page (900)");
        check(std::fabs(band_max_scroll(pageH, 0.0f, vh, true) - 300.0f) < 0.01f,
              "wheel-clamp: last page degrades to chapter-local max");

        // 修复后：20 档滚轮 → 虚拟位置单调、视口覆盖、跨章晋升、进度同步。
        float scroll = 0.0f, beforeH = 0.0f, prevV = -1.0f, prevProgress = -1.0f;
        int spine = 0, promotions = 0;
        bool mono = true, covered = true, progressMono = true;
        for (int i = 0; i < 20; ++i) {
            const auto st = band_scroll_step(band, scroll, dy);
            if (st.promoted) {
                ++promotions;
                spine += st.spine_delta;
                beforeH += pageH;
            }
            scroll = st.scroll;
            scroll = std::clamp(scroll, 0.0f,
                                band_max_scroll(pageH, pageH, vh, true));
            const float v = band_virtual_pos(beforeH, scroll);
            if (!(v > prevV)) mono = false;
            prevV = v;
            if (!band_covers_viewport(band, scroll)) covered = false;
            const float p = band_progress(spine, scroll, pageH, vh, true, 436);
            if (!(p > prevProgress)) progressMono = false;
            prevProgress = p;
        }
        check(mono && covered && progressMono,
              "wheel: virtual position / coverage / progress monotonic across 20 notches");
        check(promotions >= 2 && spine >= 2,
              "wheel: cross-chapter promotion reached with fixed clamp");
        check(prevProgress > 1.0f / 436.0f,
              "wheel: progress moves beyond first page after promotion");

        // 反例护栏：旧章内钳制（doc_h-vh）下 45 档仍停第 1 页——真机复现。
        float oldScroll = 0.0f;
        int oldPromotions = 0;
        for (int i = 0; i < 45; ++i) {
            const auto st = band_scroll_step(band, oldScroll, dy);
            if (st.promoted) ++oldPromotions;
            oldScroll = std::clamp(st.scroll, 0.0f,
                                   band_max_scroll(pageH, pageH, vh, false));
        }
        check(oldPromotions == 0 && std::fabs(oldScroll - 300.0f) < 0.01f,
              "wheel-regression: old chapter-local clamp stalls at 300, never promotes");

        // 进度口径：跨晋升连续不跳变；末章用可滚跨度做分母可到 100%。
        check(std::fabs(band_progress(0, 0.0f, pageH, vh, true, 436)) < 1.0e-5f,
              "wheel-progress: start = 0%");
        const float pBefore = band_progress(0, 590.0f, pageH, vh, true, 436);
        const float pAfter = band_progress(1, 30.0f, pageH, vh, true, 436);
        check(pAfter > pBefore && pAfter < 2.0f / 436.0f,
              "wheel-progress: monotonic across promotion, no jump to next chapter");
        check(std::fabs(band_progress(435, 500.0f, pageH, vh, false, 436) - 1.0f) < 1.0e-5f,
              "wheel-progress: last page reaches 100%");
    }

    // ---------------- C5/C6：spread / RTL 槽位矩形反算（无头） ----------------
    {
        using reading::RectF;
        const std::vector<RectF> slots{ {0.0f, 0.0f, 400.0f, 600.0f},
                                        {410.0f, 0.0f, 400.0f, 600.0f} };
        // 跨两槽的选区：各自得到槽局部矩形。
        auto both = reading::map_rect_to_slots({100.0f, 100.0f, 500.0f, 200.0f}, slots);
        check(both.size() == 2 && both[0].slot == 0 && both[1].slot == 1,
              "C5: selection spanning two slots maps to both");
        check(std::fabs(both[0].x - 100.0f) < 0.01f && std::fabs(both[0].w - 300.0f) < 0.01f &&
              std::fabs(both[1].x - 0.0f) < 0.01f && std::fabs(both[1].w - 190.0f) < 0.01f,
              "C5: slot-local coordinates are inverse-mapped correctly");
        // 只命中第二槽（RTL 先读位在右时由调用方换 page，几何不变）。
        auto right = reading::map_rect_to_slots({500.0f, 100.0f, 100.0f, 200.0f}, slots);
        check(right.size() == 1 && right[0].slot == 1 && std::fabs(right[0].x - 90.0f) < 0.01f,
              "C6: right-slot-only selection maps locally (RTL geometry agnostic)");
        const auto none = reading::map_rect_to_slots({0.0f, 700.0f, 100.0f, 20.0f}, slots);
        check(none.empty(), "C5/C6: selection outside all slots yields no mapping");
    }

    // ---------------- S-3：滚动模式与单一上限出口（纯模型）----------------
    {
        using reading::cont::ScrollMode;
        // 非连续：章内口径（cur - vh）。
        check(reading::cont::scroll_limit(1000.0f, 0.0f, 400.0f, ScrollMode::None) == 600.0f,
              "S3: none mode limit = cur - vh");
        // 连续：跨段窗口（cur + next - vh）。
        check(reading::cont::scroll_limit(1000.0f, 500.0f, 400.0f, ScrollMode::ChapterStream) == 1100.0f,
              "S3: continuous limit = cur + next - vh");
        // 下一段比视口短时上限不得低于 cur_h（否则钳在晋升点之下 → 卡死）。
        check(reading::cont::scroll_limit(100.0f, 50.0f, 842.0f, ScrollMode::ChapterStream) == 100.0f,
              "S3: short next keeps limit >= cur_h");
        check(reading::cont::mode_text_band(ScrollMode::ChapterStream) &&
              reading::cont::mode_text_band(ScrollMode::FxlStack) &&
              !reading::cont::mode_text_band(ScrollMode::PagedStack) &&
              !reading::cont::mode_text_band(ScrollMode::None),
              "S3: text band = chapter stream + fxl only");
        // 旧入口与新出口口径一致（旧调用点行为不变）。
        check(std::fabs(reading::cont::band_max_scroll(1000.0f, 500.0f, 400.0f, true) - 1100.0f) < 0.01f &&
              std::fabs(reading::cont::band_max_scroll(1000.0f, 500.0f, 400.0f, false) - 600.0f) < 0.01f,
              "S3: legacy band_max_scroll keeps its semantics");
    }

    // ---------------- P3 跨页连续：行单元几何 ----------------
    {
        int pg[2] = {-1, -1};
        // 封面偏移：第 0 行仅封面；其后 (1,2)(3,4)…；越界行返回 0。
        check(reading::spread_row_pages(0, 5, true, pg) == 1 && pg[0] == 0 && pg[1] == -1,
              "P3 cover row0 is single");
        check(reading::spread_row_pages(1, 5, true, pg) == 2 && pg[0] == 1 && pg[1] == 2,
              "P3 cover row1 pairs (1,2)");
        check(reading::spread_row_pages(2, 5, true, pg) == 2 && pg[0] == 3 && pg[1] == 4,
              "P3 cover row2 pairs (3,4)");
        check(reading::spread_row_pages(3, 5, true, pg) == 0, "P3 row out of range");
        // 无封面偏移：(0,1)(2,3)(4,-1)。
        check(reading::spread_row_pages(0, 5, false, pg) == 2 && pg[0] == 0 && pg[1] == 1,
              "P3 plain row0 pairs (0,1)");
        check(reading::spread_row_pages(2, 5, false, pg) == 1 && pg[0] == 4 && pg[1] == -1,
              "P3 plain last odd row is single");
        // compute_spread 改用同一配对函数后口径不变。
        auto lay = reading::compute_spread(5, 800.0f, 600.0f, 0.7f, true, false, false, 1);
        check(lay.slots.size() == 2 && lay.slots[0].page == 1 && lay.slots[1].page == 2,
              "P3 compute_spread pairing unchanged");

        const int pages[2] = {1, 2};
        const float same[2] = {0.7f, 0.7f};
        const float slotW = (800.0f - 20.0f - 10.0f) * 0.5f;
        auto row = reading::compute_spread_row(800.0f, pages, same, 2, false);
        check(row.slot_count == 2, "P3 row slot count");
        check(std::fabs(row.slots[0].w - slotW) < 0.01f && std::fabs(row.slots[1].w - slotW) < 0.01f,
              "P3 fit-width fills slot width");
        check(std::fabs(row.slots[0].h - slotW / 0.7f) < 0.01f, "P3 slot height follows aspect");
        check(std::fabs(row.row_h - (slotW / 0.7f + 20.0f)) < 0.01f,
              "P3 row height = tallest slot + margins");
        check(row.slots[0].x < row.slots[1].x, "P3 LTR primary slot on the left");
        check(row.slots[0].x + row.slots[0].w <= row.slots[1].x + 0.01f, "P3 slots do not overlap");
        auto rowR = reading::compute_spread_row(800.0f, pages, same, 2, true);
        check(rowR.slots[0].x > rowR.slots[1].x, "P3 RTL primary slot on the right");

        const float mixed[2] = {0.7f, 1.4f};
        auto rowM = reading::compute_spread_row(800.0f, pages, mixed, 2, false);
        check(rowM.slots[0].h > rowM.slots[1].h, "P3 taller slot by aspect");
        check(std::fabs(rowM.row_h - (rowM.slots[0].h + 20.0f)) < 0.01f,
              "P3 row height takes the tallest slot");
        check(rowM.slots[1].y > rowM.slots[0].y, "P3 shorter slot vertically centred");

        const float unknown[2] = {0.0f, 0.7f};
        auto rowU = reading::compute_spread_row(800.0f, pages, unknown, 2, false);
        check(rowU.slots[0].h == 0.0f && rowU.slots[0].w == 0.0f,
              "P3 unknown aspect contributes nothing");
        check(std::fabs(rowU.row_h - (rowU.slots[1].h + 20.0f)) < 0.01f,
              "P3 unknown aspect excluded from row height");

        auto rowS = reading::compute_spread_row(800.0f, pages, same, 1, false);
        check(rowS.slot_count == 1 && rowS.slots[0].primary, "P3 single-slot row uses primary position");
    }

    {
        // 切片 4：双栏连续行单元纯映射。
        const float S = 600.0f;
        check(reading::flow_display_height(0.0f, S) == 0.0f, "P4 flow empty chapter has no height");
        check(reading::flow_display_height(1000.0f, S) == 600.0f, "P4 one row for H<=2S");
        check(reading::flow_display_height(1200.0f, S) == 600.0f, "P4 exact 2S is one row");
        check(reading::flow_display_height(1201.0f, S) == 1200.0f, "P4 ceil rows for H>2S");
        check(reading::flow_display_height(2000.0f, S) == 1200.0f, "P4 two rows for 10S/3");
        auto r0 = reading::flow_row_at(0.0f, S);
        check(r0.row == 0 && r0.f == 0.0f && r0.slice_first == 0.0f && r0.slice_second == S,
              "P4 row0 slices");
        auto mid = reading::flow_row_at(S * 0.5f, S);
        check(mid.row == 0 && std::fabs(mid.f - S * 0.5f) < 0.01f &&
                  std::fabs(mid.slice_second - S * 1.5f) < 0.01f,
              "P4 within-row offset shifts both slices");
        auto next = reading::flow_row_at(S, S);
        check(next.row == 1 && next.f == 0.0f && next.slice_first == 2.0f * S,
              "P4 row carry at f=S");
        check(std::fabs(reading::flow_row_at(S - 0.001f, S).slice_second - 2.0f * S) < 0.01f,
              "P4 second slice reaches next row start (no gap)");
    }

    if (g_fail != 0) {
        std::printf("[FAIL] test_reading_features: %d/%d check(s) failed\n", g_fail, g_checks);
        return 1;
    }
    std::printf("[PASS] test_reading_features: %d checks\n", g_checks);
    return 0;
}
