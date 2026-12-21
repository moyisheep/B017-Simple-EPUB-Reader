#ifndef HTML_BOOK_H
#define HTML_BOOK_H

#include "Book.h"
#include <memory>

// 本地 HTML/XHTML 直读：
// - 编码检测复用 TextUtil（BOM/UTF-8 校验/ANSI 回退）
// - 本地资源（图片等）按相对路径读取；拒绝绝对路径与 URL
// - <link rel=stylesheet> 收集进 manifest（容器据此内联本地 CSS）
// - 单 spine 项 "#doc"；标题取 <title>，回退文件名
class HtmlBook : public Book {
public:
    HtmlBook();
    ~HtmlBook() override;

    bool load(const bookio::Source& source) override;
    using Book::load;   // 兼容糖可见：load(path) 走基类非虚转发
    std::string get_error() override;
    LoadErrorKind load_error_kind() const override;
    std::vector<uint8_t> get_binary(std::string base_url, std::string url) override;
    std::string get_string(const std::string& path) override;
    std::string get_book_path() override;
    std::string get_current_dir() override;
    std::string get_chapter_name_by_id(int spine_id) override;
    std::string get_title() override;
    std::string get_author() override;
    std::string get_version() override;
    bool toc_heading_truncated() const override;
    std::size_t toc_heading_cap() const override;
    std::vector<uint32_t> get_chapter_text_sizes() override;
    size_t get_total_words() override;
    bool defer_word_count() const override { return true; }
    BookFormatInfo format_info() const override;
    const std::vector<OCFRef>& get_spine() const override;
    const OCFPackage& get_ocf_package() const override;
    void clear() override;
    std::string resolve_path(std::string base_url, std::string href) override;
    bool has_script() override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;

protected:
    // 供派生格式（Markdown 等）复用：直接从内存中的 UTF-8 HTML 构建。
    // 调用前需先 set_paths()。display_name 用作标题回退与清单项名。
    bool load_from_html(std::string html_utf8, const std::string& display_name);
    void set_paths(const std::string& path);
    // B6：供派生格式（Markdown 等）在自身 load() 失败点标注类别与文案。
    void set_error(std::string message, LoadErrorKind kind);
};

#endif // HTML_BOOK_H
