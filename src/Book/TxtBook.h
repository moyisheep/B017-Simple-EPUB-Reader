#ifndef TXT_BOOK_H
#define TXT_BOOK_H

#include "Book.h"
#include <memory>

// 纯文本阅读：
// - 编码检测：BOM（UTF-8/UTF-16LE/BE）→ UTF-8 严格校验 → ANSI(ACP) 回退，统一转 UTF-8
// - 按行包装为 <p> 段落；轻量章节探测（「第…章/节/回/卷/篇/集」「Chapter N」）
// - 大文件按段落边界分块（每块 ≤128KB），spine = "#cN"，避免单文档排版卡顿
// - 目录：章节标题（或"第 N 部分"），扁平层级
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
