#ifndef PDF_BOOK_H
#define PDF_BOOK_H

#include "Book.h"
#include <memory>
#include <string>
#include <vector>

// PDF 书籍：pdfium（pdfium.dll）运行期动态加载封装。
// - LoadLibraryW + GetProcAddress 解析全部 FPDF_*（fpdfview / fpdf_bitmap /
//   fpdf_doc / fpdf_text / fpdf_dataavail），链接期零依赖（不引入 .lib）
// - 真流式：RandomAccessFile 句柄背衬，首选 FPDF_LoadCustomDocument 直挂
//   FPDF_FILEACCESS 回调按需 Seek/Read；缺失时回退 fpdf_dataavail 通道；
//   最旧 DLL 两者都缺才降级 FPDF_LoadMemDocument（整册读入，仅降级路径）
// - 页面渲染：FPDF_RenderPageBitmap → BGRA → 内置 PNG 编码（stored deflate，
//   无第三方代码），get_binary("#img=N") 返回第 N 页 PNG，get_string("#pN")
//   返回单页 HTML（与 CBZBook 的页面服务约定一致）
// - 书签目录：FPDFBookmark_GetFirstChild/GetNextSibling 递归展开，
//   层级 = 嵌套深度；直接产出 package.toc（OCFNavPoint，order=深度，
//   解析期归一化 spine/fragment），不保留格式私有副本
// - 页面文本：FPDFText_* 提取 UTF-8 纯文本（get_page_text / get_binary("#text=N")），
//   供上层搜索/划选；Book 基类没有对应虚方法，作为 PDFBook 扩展接口提供
// - pdfium.dll 缺失/必需导出不齐时 load 返回 false，last_error 说明原因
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
