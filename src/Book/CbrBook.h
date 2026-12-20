#ifndef CBR_BOOK_H
#define CBR_BOOK_H

#include "Book.h"
#include <memory>

// CBR 漫画书：RAR 容器内的图像序列（jpg/png/gif/bmp/webp）。
// - 解析 RAR4（Rar!\x1a\x07\x00）与 RAR5（Rar!\x1a\x07\x01\x00）两种容器头
// - store 条目直接读取；压缩条目交 rarx::RarUnpacker 解压
// - solid 条目按"连续段"顺序解压并缓存（LRU），保证窗口状态正确
// - 页面 = 图像条目自然排序，spine = "#p1..#pN"，get_binary("#img=N") 返回原始图像字节
// - 加密条目/不支持版本：对应页返回空并记录原因
class CBRBook : public Book {
public:
    CBRBook();
    ~CBRBook() override;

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

#endif // CBR_BOOK_H
