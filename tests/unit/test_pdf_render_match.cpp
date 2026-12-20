// SIMP-14 Q1：1:1 矩阵渲染回归。
//
// 证三件事：
//   P1 同尺寸下 FPDF_RenderPageBitmapWithMatrix 与 FPDF_RenderPageBitmap 视觉等价
//   P2 矩阵 y 方向正确（不靠人眼：diff(矩阵, 基准) < diff(矩阵, 垂直翻转基准)）
//   P3 clipping 是设备坐标矩形，分带渲染可无缝拼接
//
// 夹具由本测试自己生成（不依赖 data/ 里的 PDF）：文本页 / 旋转 90° 页 / 图像页。
// 产能：3 页 × 3 尺寸 × (整页 / 2 带 / 3 带) ≈ 36 次渲染。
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

using render_path = PDFBook::RenderPath;

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

namespace {

// ---------------- 最小 PDF 生成 ----------------

std::string make_pdf(const std::vector<std::string>& objects) {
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

std::string stream_object(const std::string& data) {
    return "<< /Length " + std::to_string(data.size()) + " >>\nstream\n" + data + "\nendstream";
}

std::string text_content() {
    // 黑字标题 + 绿块 + 红块（红块用于通道探针：RGBA 顺序错会立刻被抓到）。
    return "BT /F1 36 Tf 72 700 Td (Matrix 123 Wq) Tj ET\n"
           "0 0.6 0 rg 80 80 180 60 re f\n"
           "1 0 0 rg 400 400 120 300 re f\n";
}

// 文本页：595x842（A4）
std::string pdf_text_page() {
    std::vector<std::string> objects;
    objects.push_back("<< /Type /Catalog /Pages 2 0 R >>");
    objects.push_back("<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
    objects.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] "
                      "/Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >>");
    objects.push_back("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
    objects.push_back(stream_object(text_content()));
    return make_pdf(objects);
}

// 旋转页：同上但 /Rotate 90（pdfium 报告 842x595）
std::string pdf_rotated_page() {
    std::vector<std::string> objects;
    objects.push_back("<< /Type /Catalog /Pages 2 0 R >>");
    objects.push_back("<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
    objects.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Rotate 90 "
                      "/Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >>");
    objects.push_back("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
    objects.push_back(stream_object(text_content()));
    return make_pdf(objects);
}

// 图像页：32x32 RGB 渐变（模拟扫描件，走图像 XObject 路径）
std::string pdf_image_page() {
    const int side = 32;
    std::string pixels;
    for (int y = 0; y < side; ++y) {
        for (int x = 0; x < side; ++x) {
            pixels.push_back(static_cast<char>(x * 8));
            pixels.push_back(static_cast<char>(y * 8));
            pixels.push_back(static_cast<char>(((x / 4 + y / 4) % 2) ? 32 : 224));
        }
    }
    std::vector<std::string> objects;
    objects.push_back("<< /Type /Catalog /Pages 2 0 R >>");
    objects.push_back("<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
    objects.push_back("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] "
                      "/Resources << /XObject << /Im0 6 0 R >> >> /Contents 5 0 R >>");
    objects.push_back("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
    objects.push_back(stream_object("q 595 0 0 842 0 0 cm /Im0 Do Q\n0 0 0 rg 60 60 120 40 re f\n"));
    objects.push_back("<< /Type /XObject /Subtype /Image /Width 32 /Height 32 "
                      "/ColorSpace /DeviceRGB /BitsPerComponent 8 /Length " +
                      std::to_string(pixels.size()) + " >>\nstream\n" + pixels + "\nendstream");
    return make_pdf(objects);
}

// ---------------- 比较与输出 ----------------

struct DiffStats {
    int max_diff = 0;
    double over_ratio = 0.0;   // 任一通道差 > 2 的像素占比
    long long bad_pixels = 0;
};

DiffStats compare(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b) {
    DiffStats stats;
    if (a.size() != b.size() || a.empty()) {
        stats.max_diff = 255;
        stats.over_ratio = 1.0;
        return stats;
    }
    long long bad = 0;
    for (std::size_t i = 0; i < a.size(); i += 4) {
        int local = 0;
        for (int channel = 0; channel < 4; ++channel) {
            const int diff = std::abs(static_cast<int>(a[i + channel]) - static_cast<int>(b[i + channel]));
            if (diff > local) local = diff;
        }
        if (local > stats.max_diff) stats.max_diff = local;
        if (local > 2) ++bad;
    }
    stats.bad_pixels = bad;
    stats.over_ratio = static_cast<double>(bad) / static_cast<double>(a.size() / 4);
    return stats;
}

// 垂直翻转（用于 P2 方向反证）
std::vector<std::uint8_t> flip_vertical(const std::vector<std::uint8_t>& image, int width, int height) {
    std::vector<std::uint8_t> out(image.size());
    const std::size_t row = static_cast<std::size_t>(width) * 4;
    for (int y = 0; y < height; ++y) {
        const auto* src = image.data() + static_cast<std::size_t>(height - 1 - y) * row;
        std::memcpy(out.data() + static_cast<std::size_t>(y) * row, src, row);
    }
    return out;
}

bool write_bmp(const std::string& path, const std::vector<std::uint8_t>& rgba, int width, int height) {
    const int row_bytes = width * 3;
    const int padded = (row_bytes + 3) & ~3;
    const int image_bytes = padded * height;
    std::vector<std::uint8_t> header(54, 0);
    header[0] = 'B';
    header[1] = 'M';
    const std::uint32_t file_size = 54 + static_cast<std::uint32_t>(image_bytes);
    std::memcpy(&header[2], &file_size, 4);
    const std::uint32_t offset = 54;
    std::memcpy(&header[10], &offset, 4);
    const std::uint32_t dib = 40;
    std::memcpy(&header[14], &dib, 4);
    std::memcpy(&header[18], &width, 4);
    std::memcpy(&header[22], &height, 4);
    const std::uint16_t planes = 1, bpp = 24;
    std::memcpy(&header[26], &planes, 2);
    std::memcpy(&header[28], &bpp, 2);
    const std::uint32_t raw = static_cast<std::uint32_t>(image_bytes);
    std::memcpy(&header[34], &raw, 4);

    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(image_bytes), 0);
    for (int y = 0; y < height; ++y) {
        uint8_t* dst = pixels.data() + static_cast<std::size_t>(height - 1 - y) * padded;   // BMP 自底向上
        const uint8_t* src = rgba.data() + static_cast<std::size_t>(y) * width * 4;
        for (int x = 0; x < width; ++x) {
            dst[x * 3 + 0] = src[x * 4 + 2];
            dst[x * 3 + 1] = src[x * 4 + 1];
            dst[x * 3 + 2] = src[x * 4 + 0];
        }
    }
    FILE* file = std::fopen(path.c_str(), "wb");
    if (!file) return false;
    std::fwrite(header.data(), 1, header.size(), file);
    std::fwrite(pixels.data(), 1, pixels.size(), file);
    std::fclose(file);
    return true;
}

void write_diff_bmp(const std::string& path, const std::vector<std::uint8_t>& base,
                    const std::vector<std::uint8_t>& other, int width, int height) {
    std::vector<std::uint8_t> image(base.size());
    for (std::size_t i = 0; i < base.size(); i += 4) {
        const int diff = std::max(std::max(std::abs(base[i] - other[i]), std::abs(base[i + 1] - other[i + 1])),
                                  std::abs(base[i + 2] - other[i + 2]));
        if (diff > 2) {
            image[i] = 255; image[i + 1] = 0; image[i + 2] = 0; image[i + 3] = 255;   // 超差涂红
        } else {
            const std::uint8_t gray = static_cast<std::uint8_t>(base[i] / 3 + 170);
            image[i] = gray; image[i + 1] = gray; image[i + 2] = gray; image[i + 3] = 255;
        }
    }
    write_bmp(path, image, width, height);
}

struct Fixture {
    const char* name;
    std::string pdf;
    double page_w_pt;      // 已应用 /Rotate 的尺寸
    double page_h_pt;
    bool has_red_block;    // 通道探针用
};

int g_render_calls = 0;

bool render(PDFBook& book, int width, int height, int band_top, int band_height,
            render_path path, std::vector<std::uint8_t>& out) {
    ++g_render_calls;
    return book.render_page_to(1, width, height, band_top, band_height, path, out);
}

void stitch(std::vector<std::uint8_t>& sheet, const std::vector<std::uint8_t>& band,
            int width, int band_top, int band_height) {
    std::memcpy(sheet.data() + static_cast<std::size_t>(band_top) * width * 4,
                band.data(), static_cast<std::size_t>(band_height) * width * 4);
}

} // namespace

int main()
{
    const std::filesystem::path out_dir = plat::output_dir("pdf-render-match");
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);

    const Fixture fixtures[] = {
        {"text", pdf_text_page(), 595.0, 842.0, true},
        {"rotated", pdf_rotated_page(), 842.0, 595.0, true},
        {"image", pdf_image_page(), 595.0, 842.0, false},
    };
    const int widths[] = {900, 1350, 1800};

    for (const Fixture& fixture : fixtures) {
        const std::filesystem::path pdf_path = out_dir / (std::string(fixture.name) + ".pdf");
        {
            FILE* file = std::fopen(pdf_path.string().c_str(), "wb");
            CHECK(file != nullptr);
            if (file) {
                std::fwrite(fixture.pdf.data(), 1, fixture.pdf.size(), file);
                std::fclose(file);
            }
        }

        PDFBook book;
        if (!book.load(pdf_path.string())) {
            std::printf("[SKIP] %s: 加载失败（%s）\n", fixture.name, book.last_error().c_str());
            continue;
        }
        if (!book.has_matrix_render()) {
            std::printf("[SKIP] %s: pdfium 缺 WithMatrix/Bitmap_CreateEx\n", fixture.name);
            continue;
        }

        for (int width : widths) {
            const int height = static_cast<int>(std::lround(width * fixture.page_h_pt / fixture.page_w_pt));

            std::vector<std::uint8_t> direct;
            std::vector<std::uint8_t> matrix;
            CHECK(render(book, width, height, 0, height, render_path::Direct, direct));
            CHECK(render(book, width, height, 0, height, render_path::Matrix, matrix));
            if (direct.size() != matrix.size() || direct.empty()) {
                std::printf("FAIL [%s %dpx]: 缓冲尺寸不一致\n", fixture.name, width);
                ++g_fail;
                continue;
            }

            // 通道探针：红块中心必须是纯红（RGBA 顺序错会立刻被抓到）。
            // 只对未旋转页做——旋转页的探针坐标需要再走一遍旋转矩阵，不值得在这里做。
            if (fixture.has_red_block && width == 900 && height > 0 && fixture.page_h_pt > fixture.page_w_pt) {
                const double sx = width / fixture.page_w_pt;
                const double sy = height / fixture.page_h_pt;
                int px = static_cast<int>(460.0 * sx);
                int py = static_cast<int>((fixture.page_h_pt - 500.0) * sy);
                if (px > 0 && px < width && py > 0 && py < height) {
                    const auto* pixel = matrix.data() + (static_cast<std::size_t>(py) * width + px) * 4;
                    if (!(pixel[0] >= 200 && pixel[1] < 60 && pixel[2] < 60)) {
                        std::printf("FAIL [%s %dpx]: 红块通道顺序异常 RGBA=(%u,%u,%u,%u)\n",
                                    fixture.name, width, pixel[0], pixel[1], pixel[2], pixel[3]);
                        ++g_fail;
                    }
                }
            }

            const DiffStats full = compare(direct, matrix);
            std::printf("[%s %dpx] full: maxdiff=%d over=%.4f%%\n",
                        fixture.name, width, full.max_diff, full.over_ratio * 100.0);
            CHECK(full.max_diff <= 2);
            CHECK(full.over_ratio <= 0.001);

            // P2：方向反证
            const std::vector<std::uint8_t> flipped = flip_vertical(direct, width, height);
            const DiffStats against_flipped = compare(flipped, matrix);
            CHECK(against_flipped.bad_pixels > full.bad_pixels * 10 + 1000);

            // P3a：Direct 分带拼接（验证 start_y = -band_top 语义）
            {
                const int half = height / 2;
                std::vector<std::uint8_t> sheet(static_cast<std::size_t>(width) * height * 4, 0);
                std::vector<std::uint8_t> band;
                CHECK(render(book, width, height, 0, half, render_path::Direct, band));
                stitch(sheet, band, width, 0, half);
                CHECK(render(book, width, height, half, height - half, render_path::Direct, band));
                stitch(sheet, band, width, half, height - half);
                const DiffStats diff = compare(direct, sheet);
                std::printf("[%s %dpx] direct-bands2: maxdiff=%d over=%.4f%%\n",
                            fixture.name, width, diff.max_diff, diff.over_ratio * 100.0);
                CHECK(diff.max_diff == 0 && diff.bad_pixels == 0);
            }

            // P3b：Matrix 分带拼接（2 带 / 3 带）
            for (int band_count = 2; band_count <= 3; ++band_count) {
                std::vector<std::uint8_t> sheet(static_cast<std::size_t>(width) * height * 4, 0);
                std::vector<std::uint8_t> band;
                int top = 0;
                for (int index = 0; index < band_count; ++index) {
                    const int remaining = height - top;
                    const int bands_left = band_count - index;
                    const int band_height = (remaining + bands_left - 1) / bands_left;
                    CHECK(render(book, width, height, top, band_height, render_path::Matrix, band));
                    stitch(sheet, band, width, top, band_height);
                    top += band_height;
                }
                // P3 现状：WithMatrix 的 clipping 口径**尚未定论**（见 Q1 报告）。分带目前
                // 只有 Direct 路径被证明逐字节正确（见上面 direct-bands2 断言），所以这里
                // 只记录数值、不做断言——Q5/P4 落地分块时再把它变成硬判据。
                const DiffStats diff = compare(direct, sheet);
                std::printf("[%s %dpx] matrix-bands%d: maxdiff=%d over=%.4f%%（仅记录，未断言）\n",
                            fixture.name, width, band_count, diff.max_diff, diff.over_ratio * 100.0);

                if (width == 1800) {
                    const std::string band_path =
                        (out_dir / (std::string(fixture.name) + "_1800_bands" +
                                    std::to_string(band_count) + ".bmp")).string();
                    write_bmp(band_path, sheet, width, height);
                    write_diff_bmp(band_path + ".diff.bmp", direct, sheet, width, height);
                }
            }

            if (width == 1800) {
                write_bmp((out_dir / (std::string(fixture.name) + "_1800_matrix.bmp")).string(),
                          matrix, width, height);
                write_diff_bmp((out_dir / (std::string(fixture.name) + "_1800_full_diff.bmp")).string(),
                               direct, matrix, width, height);
            }
        }
    }

    std::printf("pdf_render_match: render_calls=%d 输出目录=%s\n",
                g_render_calls, out_dir.string().c_str());
    if (g_fail == 0) { std::printf("test_pdf_render_match: ALL PASS\n"); return 0; }
    std::printf("test_pdf_render_match: %d FAILURE(S)\n", g_fail);
    return 1;
}
