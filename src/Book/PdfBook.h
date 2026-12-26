#ifndef PDF_BOOK_H
#define PDF_BOOK_H

#include "Book.h"
#include "PDFDocument.h"
#include <memory>
#include <string>
#include <vector>

// PDF 书籍：自研解析库 pdfdoc（src/Book/PDFDocument.h）的宿主适配层（M4–M6）。
// - 文件访问走 pdfdoc::PDFSource：路径来源按需 fseek/read（不整册读入），
//   内存来源直接引用调用方缓冲
// - 页面渲染：PDFDocument::render_band → RGBA8；get_binary("#img=N") 返回第 N 页 PNG，
//   get_string("#pN") 返回单页 HTML（与 CBZBook 的页面服务约定一致）
// - 书签目录：PDFDocument::outline → package.toc（OCFNavPoint，order=深度），
//   解析期归一化 spine/fragment
// - 页面文本：PDFDocument::page_text / page_text_lines（get_page_text /
//   get_binary("#text=N") / get_page_text_lines zone）
// - 加密 PDF：非空口令返回 LoadErrorKind::Encrypted（口令 UI 后置）
class PDFBook : public Book {
public:
    PDFBook();
    ~PDFBook() override;

    bool load(const bookio::Source& source) override;
    using Book::load;   // 兼容糖可见：load(path) 走基类非虚转发
    std::string get_error() override;   // load 失败细因（透传 last_error）
    LoadErrorKind load_error_kind() const override;   // B6：失败类别
    std::vector<uint8_t> get_binary(std::string base_url, std::string url) override;
    std::string get_string(const std::string& path) override;
    std::string get_book_path() override;
    std::string get_current_dir() override;
    std::string get_chapter_name_by_id(int spine_id) override;
    std::string get_title() override;
    std::string get_author() override;
    std::string get_version() override;
    BookFormatInfo format_info() const override;
    const std::vector<OCFRef>& get_spine() const override;
    const OCFPackage& get_ocf_package() const override;
    void clear() override;
    std::string resolve_path(std::string base_url, std::string href) override;
    bool is_paged() const override { return true; }

    // ---- PDFBook 扩展接口（Book 基类无对应方法） ----
    int get_page_count() const;                          // 页数
    // 页面链接（/Annots 里 /Subtype /Link）：1 基页号，矩形为页面坐标（pt，未旋转）。
    std::vector<pdfdoc::PDFLink> get_page_links(int page_1based) const;
    std::string get_page_text(int page_1based);          // 页文本（UTF-8，1 基页号）
    std::string get_plain_text(int spine) override;      // SIMP-110：全文搜索统一文本通道
    bool supports_text_search() const override;          // 实际有文本层才可搜
    bool get_page_bgra(int page_1based, int* width, int* height,
                       std::vector<uint8_t>& out_bgra);  // BGRA 位图（诊断/上层自绘）
    // 页文本行（归一化 [0,1] 左上原点），供划选；pdfdoc 后端提供，pdfium 后端返回 false。
    bool get_page_text_lines(int page_index,
                             std::vector<sel::PageTextLine>& out) const override;

    // ---- Q1（SIMP-14）：按目标设备像素渲染整页或一条带 ----
    // 输出 RGBA8 straight（stride = width * 4），宽高与 band 均为设备像素。
    // Direct = FPDF_RenderPageBitmap（整数偏移）；Matrix = FPDF_RenderPageBitmapWithMatrix
    // （页坐标 y 向上 ⇒ FS_MATRIX 的 d 必须为负；clipping 为设备坐标矩形）。
    enum class RenderPath { Direct, Matrix };
    bool render_page_to(int page_1based, int width, int height, int band_top, int band_height,
                        RenderPath path, std::vector<uint8_t>& out_rgba);
    // 像素面直出（SIMP-14）：按目标长边直接栅格化，省掉「编码成 PNG 再 stb 解回」。
    bool page_rgba(const std::string& url, int target_long_side,
                   std::vector<uint8_t>& rgba, int& w, int& h) override;
    // 布局取固有尺寸：只问页面的点尺寸并套同一口径，不做任何栅格化。
    bool image_size_hint(const std::string& url, int& w, int& h) const override;
    bool has_matrix_render() const;                      // WithMatrix + Bitmap_CreateEx 可用
    const std::string& last_error() const;               // load 失败原因（UTF-8）

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

#endif // PDF_BOOK_H
