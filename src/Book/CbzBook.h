#ifndef CBZ_BOOK_H
#define CBZ_BOOK_H

#include "Book.h"
#include <memory>

// CBZ 漫画书：zip 容器内的图像序列（jpg/png/bmp/gif）。
// - 自然排序（数字感知，1/2/10 顺序正确），跳过 __MACOSX 与隐藏文件
// - 页面懒解压：get_binary("#img=N") 按需返回原始图像字节
// - spine = "#p1..#pN"，get_string("#pN") 返回单页 HTML（图像 + 适宽样式）
class CBZBook : public Book {
public:
    CBZBook();
    ~CBZBook() override;

    bool load(const std::string& utf8_path) override;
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
    BookFormatInfo format_info() const override;
    const std::vector<OCFRef>& get_spine() const override;
    const OCFPackage& get_ocf_package() const override;
    void clear() override;
    std::string resolve_path(std::string base_url, std::string href) override;
    bool is_paged() const override { return true; }
    bool is_image_paged() const override { return true; }
    // SIMP-15：ComicInfo.xml 元数据（无该文件时 present=false）
    const BookComicInfo& get_comic_info() const override;
    // SIMP-30 §3：整本都是图像页，没有可搜索的文本层。
    bool supports_text_search() const override { return false; }
    const char* text_search_blocked_reason() const override { return "image_only"; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

#endif // CBZ_BOOK_H
