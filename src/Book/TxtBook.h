#ifndef TXT_BOOK_H
#define TXT_BOOK_H

#include "Book.h"
#include <memory>

// 纯文本阅读：
// - 编码检测：BOM（UTF-8/UTF-16LE/BE）→ UTF-8 严格校验 → ANSI(ACP) 回退，统一转 UTF-8
// - 按行包装为 <p> 段落
// - 章节识别：一遍扫行识别「第…章/节/回/卷/篇/集」「Chapter N」「序章/楔子/前言/后记」，
//   标题行的字节偏移即块切点（长章按 ≤128KB 折成续块），spine = "#cN" 即章节单元；
//   误判闸（条数 ≥5、编号单调）不通过时退回定长分块，行为与旧版一致
// - 目录：一章一条（卷 0 级 / 章 1 级）；未识别出章节时退回逐块「第 N 部分」
class TextBook : public Book {
public:
    TextBook();
    ~TextBook() override;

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
    std::vector<uint32_t> get_chapter_text_sizes() override;
    size_t get_total_words() override;
    bool defer_word_count() const override { return true; }
    BookFormatInfo format_info() const override;
    std::vector<OCFRef>& get_spine() override;
    OCFPackage& get_ocf_package() override;
    void clear() override;
    std::string resolve_path(std::string base_url, std::string href) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

#endif // TXT_BOOK_H
