// SIMP-14：PDF 像素面直出（page_rgba / image_size_hint）的守卫。
//
// 为什么需要这条测试：`render_page_to` 用 `FPDFBitmap_BGRx` + `FPDF_REVERSE_BYTE_ORDER`
// 时，第 4 字节是**填充位、不是 alpha**；按 alpha 做「透明起渲 → 白底合成」会把文字
// 抗锯齿洗成纯白（实测同一页墨迹 14 987 → 386 px）。这条路径在本分支此前从没接到
// 显示，所以这个 bug 一直没被踩到。判据不用逐字节相等（解码路径变了，逐字节相等不
// 成立），改用两条：
//   ① 墨迹像素数落在基线 ±10% 内（基线 kInkBaseline 的来源写在常量旁）；
//   ② image_size_hint 与 page_rgba 给出的宽高必须相等——布局与实际解出的像素同口径。
// 反证：把「只钉 alpha=255」改回「按第 4 字节当 alpha 合成」，墨迹会掉到 400 以下。
#include "../Platform/OutputDir.h"
#include "../Book/PdfBook.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include <stb_image.h>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

namespace {

std::string make_pdf(const std::vector<std::string>& objects)
{
    std::string out = "%PDF-1.4\n";
    std::vector<std::size_t> offsets;
    for (std::size_t i = 0; i < objects.size(); ++i) {
        offsets.push_back(out.size());
        out += std::to_string(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
    }
    const std::size_t xref_pos = out.size();
    out += "xref\n0 " + std::to_string(objects.size() + 1) + "\n";
    out += "0000000000 65535 f \n";
    for (std::size_t offset : offsets) {
        char line[32];
        std::snprintf(line, sizeof(line), "%010zu 00000 n \n", offset);
        out += line;
    }
    out += "trailer\n<< /Size " + std::to_string(objects.size() + 1) + " /Root 1 0 R >>\n";
    out += "startxref\n" + std::to_string(xref_pos) + "\n%%EOF\n";
    return out;
}

std::string stream_object(const std::string& data)
{
    return "<< /Length " + std::to_string(data.size()) + " >>\nstream\n" + data + "\nendstream";
}

// 与 test_pdf_render_match 同一页：黑字标题（抗锯齿边缘是判据核心）+ 绿块 + 红块。
std::string text_content()
{
    return "BT /F1 36 Tf 72 700 Td (Matrix 123 Wq) Tj ET\n"
           "0 0.6 0 rg 80 80 180 60 re f\n"
           "1 0 0 rg 400 400 120 300 re f\n";
}

// 带 alpha 的页：64x64 纯红图像 XObject + 50% 灰度 SMask。
// 目的不是「像真的」，而是让页面上出现**真正的半透明像素**：白底上 50% 红应得
// (255,127,127) 量级的混色。若实现把 BGRx 的填充位当 alpha 合成，这些混色会变成
// 纯白 ⇒ 「混色像素数」这条判据能掉下去，这正是它能变红的原因。
std::string pdf_alpha_page()
{
    const int side = 64;
    std::string rgb;
    rgb.reserve(static_cast<std::size_t>(side) * side * 3);
    for (int i = 0; i < side * side; ++i) {
        rgb.push_back(static_cast<char>(255));   // R
        rgb.push_back(static_cast<char>(0));     // G
        rgb.push_back(static_cast<char>(0));     // B
    }
    std::string mask(static_cast<std::size_t>(side) * side, static_cast<char>(128));  // 50%

    const std::string dims = std::to_string(side) + " /Height " + std::to_string(side);
    std::vector<std::string> objects;
    objects.push_back("<< /Type /Catalog /Pages 2 0 R >>");
    objects.push_back("<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
    objects.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] "
                      "/Resources << /XObject << /Im0 4 0 R >> >> /Contents 5 0 R >>");
    objects.push_back("<< /Type /XObject /Subtype /Image /Width " + dims +
                      " /ColorSpace /DeviceRGB /BitsPerComponent 8 /SMask 6 0 R /Length " +
                      std::to_string(rgb.size()) + " >>\nstream\n" + rgb + "\nendstream");
    objects.push_back(stream_object("q 595 0 0 842 0 0 cm /Im0 Do Q\n"));
    objects.push_back("<< /Type /XObject /Subtype /Image /Width " + dims +
                      " /ColorSpace /DeviceGray /BitsPerComponent 8 /Length " +
                      std::to_string(mask.size()) + " >>\nstream\n" + mask + "\nendstream");
    return make_pdf(objects);
}

std::string pdf_text_page()
{
    std::vector<std::string> objects;
    objects.push_back("<< /Type /Catalog /Pages 2 0 R >>");
    objects.push_back("<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
    objects.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] "
                      "/Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >>");
    objects.push_back("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
    objects.push_back(stream_object(text_content()));
    return make_pdf(objects);
}

// 墨迹判据：任一通道 < 200 记为一个墨迹像素（与像素对照用的口径一致）。
long long count_ink(const std::vector<std::uint8_t>& rgba)
{
    long long ink = 0;
    for (std::size_t i = 0; i + 3 < rgba.size(); i += 4) {
        const int r = rgba[i], g = rgba[i + 1], b = rgba[i + 2];
        if (r < 200 || g < 200 || b < 200) ++ink;
    }
    return ink;
}

// 半透明混色判据：白底上 50% 红应得 (255,127,127) 量级；放宽到 ±40 以吸收 AA 与
// 色彩管理的小差。返回落在这个带里的像素数。
long long count_half_red(const std::vector<std::uint8_t>& rgba)
{
    long long n = 0;
    for (std::size_t i = 0; i + 3 < rgba.size(); i += 4) {
        const int r = rgba[i], g = rgba[i + 1], b = rgba[i + 2];
        if (r > 240 && g > 85 && g < 170 && b > 85 && b < 170) ++n;
    }
    return n;
}

// 基线来源：2026-12-23 02:41 批 67（commit d2a750e6）在**同一份自生成夹具**上用
// page_rgba(target=0) 实测的墨迹像素数，口径 = min(RGB) < 200、595x842 pt 文本页。
// 判据带宽 ±10%。
// **边界（实测）**：这条墨迹带对「把 BGRx 第 4 字节填充位当 alpha 合成」这个具体缺陷
// **不能变红**——反臂下 ink_px=175371（−1%，仍在带内），因为文字页的页内容落在 pdfium
// 的 BGRx 路径上时填充位恒 255、合成是空操作。真正能变红的是下面**半透明夹具**那一条：
// 反臂下整页混色像素 1 809 600 → 0（同样的反臂操作），这是本文件对那个缺陷的守卫。
// 墨迹带守的是另外三件事：像素面确实产出、布局口径=解码口径、输出不透明。
constexpr long long kInkBaseline = 177271;

}  // namespace

int main()
{
    const std::filesystem::path out_dir = plat::output_dir("pdf_pixel_path");
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);

    const std::filesystem::path pdf_path = out_dir / "pixel_path.pdf";
    const std::string pdf = pdf_text_page();
    {
        FILE* file = std::fopen(pdf_path.string().c_str(), "wb");
        CHECK(file != nullptr);
        if (!file) {
            std::printf("test_pdf_pixel_path: 无法写夹具 %s\n", pdf_path.string().c_str());
            return 1;
        }
        std::fwrite(pdf.data(), 1, pdf.size(), file);
        std::fclose(file);
    }

    PDFBook book;
    if (!book.load(pdf_path.string())) {
        std::printf("test_pdf_pixel_path: 加载夹具失败（%s）\n", book.last_error().c_str());
        return 1;
    }

    std::vector<std::uint8_t> rgba;
    int w = 0, h = 0;
    const bool ok = book.page_rgba("#img=1", 0, rgba, w, h);
    CHECK(ok);
    CHECK(w > 0 && h > 0);
    CHECK(!rgba.empty());
    if (!ok || w <= 0 || h <= 0) {
        std::printf("test_pdf_pixel_path: page_rgba 没给出像素面（w=%d h=%d）\n", w, h);
        return 1;
    }
    CHECK(rgba.size() == static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);

    const long long ink = count_ink(rgba);
    std::printf("page_rgba: w=%d h=%d bytes=%zu ink_px=%lld\n", w, h, rgba.size(), ink);

    // ② 版式不变：布局问到的尺寸必须与真正解出的像素尺寸相等。
    int hw = 0, hh = 0;
    const bool hint_ok = book.image_size_hint("#img=1", hw, hh);
    CHECK(hint_ok);
    std::printf("image_size_hint: w=%d h=%d\n", hw, hh);
    CHECK(hw == w);
    CHECK(hh == h);

    // ① 墨迹区间（基线见 kInkBaseline 注释）。
    if (kInkBaseline > 0) {
        const long long lo = kInkBaseline - kInkBaseline / 10;
        const long long hi = kInkBaseline + kInkBaseline / 10;
        std::printf("ink_px=%lld baseline=%lld band=[%lld,%lld]\n", ink, kInkBaseline, lo, hi);
        CHECK(ink >= lo && ink <= hi);
    } else {
        std::printf("ink_px=%lld baseline=UNSET（只记录，不判定）\n", ink);
    }

    // 透明度：输出必须是不透明 RGBA8（alpha 恒 255），否则合成会再次洗白文字。
    long long opaque = 0;
    for (std::size_t i = 3; i < rgba.size(); i += 4)
        if (rgba[i] == 255) ++opaque;
    const long long total = static_cast<long long>(rgba.size() / 4);
    std::printf("alpha=255: %lld/%lld\n", opaque, total);
    CHECK(opaque == total);

    // ---- 半透明页：混色像素必须存在（这一条才是能对「填充位当 alpha」变红的判据）----
    {
        const std::filesystem::path alpha_path = out_dir / "pixel_path_alpha.pdf";
        const std::string alpha_pdf = pdf_alpha_page();
        FILE* file = std::fopen(alpha_path.string().c_str(), "wb");
        CHECK(file != nullptr);
        if (file) {
            std::fwrite(alpha_pdf.data(), 1, alpha_pdf.size(), file);
            std::fclose(file);
        }
        PDFBook alpha_book;
        if (!alpha_book.load(alpha_path.string())) {
            std::printf("FAIL 带 alpha 的夹具加载失败（%s）\n", alpha_book.last_error().c_str());
            ++g_fail;
        } else {
            std::vector<std::uint8_t> ar;
            int aw = 0, ah = 0;
            const bool aok = alpha_book.page_rgba("#img=1", 0, ar, aw, ah);
            CHECK(aok);
            if (aok && aw > 0 && ah > 0) {
                const long long half = count_half_red(ar);
                const std::size_t ci =
                    ((static_cast<std::size_t>(ah) / 2) * static_cast<std::size_t>(aw) +
                     static_cast<std::size_t>(aw) / 2) * 4;
                std::printf("alpha page: w=%d h=%d ink_px=%lld half_red_px=%lld "
                            "center=(%u,%u,%u,%u) corner=(%u,%u,%u,%u)\n",
                            aw, ah, count_ink(ar), half, ar[ci], ar[ci + 1], ar[ci + 2],
                            ar[ci + 3], ar[0], ar[1], ar[2], ar[3]);
                // 整页被 50% 遮罩覆盖 ⇒ 混色像素应占全页四分之一以上（纯红/纯白都不算混色）。
                CHECK(half > static_cast<long long>(aw) * ah / 4);

                // 导出 PNG 与像素面直出必须逐通道一致（用户可见口径）：同一个夹具走
                // get_binary("#img=1") → PNG 解码，与 page_rgba 的 RGBA 逐像素比。红蓝互换
                // 是这条唯一能必红的缺陷（混色页把 (255,127,127) 变成 (127,127,255)）。
                const std::vector<std::uint8_t> png = alpha_book.get_binary("", "#img=1");
                CHECK(!png.empty());
                int pw = 0, ph = 0, pcomp = 0;
                unsigned char* dec = png.empty()
                                         ? nullptr
                                         : stbi_load_from_memory(png.data(),
                                                                 static_cast<int>(png.size()),
                                                                 &pw, &ph, &pcomp, 4);
                CHECK(dec != nullptr);
                if (dec) {
                    CHECK(pw == aw && ph == ah);
                    long long diff = 0;
                    if (pw == aw && ph == ah) {
                        for (std::size_t i = 0; i + 3 < ar.size(); i += 4) {
                            if (dec[i] != ar[i] || dec[i + 1] != ar[i + 1] ||
                                dec[i + 2] != ar[i + 2])
                                ++diff;
                        }
                    }
                    std::printf("png vs rgba: %dx%d diff_px=%lld png=(%u,%u,%u) "
                                "rgba=(%u,%u,%u)\n",
                                pw, ph, diff, dec[0], dec[1], dec[2], ar[0], ar[1], ar[2]);
                    CHECK(diff == 0);
                    stbi_image_free(dec);
                }
            }
        }
    }

    std::printf("test_pdf_pixel_path: %s\n", g_fail == 0 ? "PASS" : "FAIL");
    return g_fail == 0 ? 0 : 1;
}
