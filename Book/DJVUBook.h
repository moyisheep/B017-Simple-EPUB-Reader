#ifndef DJVU_BOOK_H
#define DJVU_BOOK_H

#include <string>
#include <vector>
#include <map>
#include <memory>
#include <cstdint>
#include "Book.h"

// DjVu 阅读器支持：
// - 完整解析 IFF 容器（AT&T / FORM:DJVM / FORM:DJVU / FORM:DJVI，含 INCL 共享组件引用）
// - 提取 TXTa/TXTz 文本层（UTF-8，TXTz 经 zlib 解压）
// - 提取 METa/METz 元数据与 ANTa/ANTz 注释
// - 页面以文本优先方式渲染；无文本层的扫描页生成占位图
// 说明：JB2/IW44 图像解码不在本模块范围内，扫描页显示占位图与提示。
class DjVuBook : public Book {
public:
    DjVuBook();
    virtual ~DjVuBook();

    virtual bool load(const std::string& epub_path) override;
    virtual std::vector<uint8_t> get_binary(std::string base_url, std::string url) override;
    virtual std::string get_string(const std::string& path) override;
    virtual std::string get_book_path() override;
    virtual std::string get_current_dir() override;
    virtual std::string get_chapter_name_by_id(int spine_id) override;
    virtual std::string get_title() override;
    virtual std::string get_author() override;
    virtual std::string get_version() override;
    virtual std::vector<OCFRef>& get_spine() override;
    virtual OCFPackage& get_ocf_package() override;
    virtual bool has_script() override;
    virtual bool has_font() override;
    virtual bool has_css() override;
    virtual void clear() override;
    virtual std::string resolve_path(std::string base_url, std::string href) override;

private:
    struct Internal;
    std::unique_ptr<Internal> impl;

    // IFF 容器解析（全部带边界检查）
    bool parse_buffer();
    bool walk_form(uint64_t off, uint64_t size, const std::string& form_type, int depth);
    bool parse_page_form(uint64_t off, uint64_t size, int depth);
    void parse_info_chunk(uint64_t off, uint32_t size);
    void parse_text_chunk(uint64_t off, uint32_t size, bool compressed);
    void parse_annotation_chunk(uint64_t off, uint32_t size, bool compressed);
    void parse_metadata_chunk(uint64_t off, uint32_t size, bool compressed);

    // 工具
    uint16_t read_be16(uint64_t off) const;
    uint32_t read_be32(uint64_t off) const;
    bool in_bounds(uint64_t off, uint64_t len) const;
    std::string read_str(uint64_t off, uint32_t len) const;
    bool inflate_data(const uint8_t* src, size_t src_len, std::vector<uint8_t>& out) const;
    void extract_metadata(const std::string& sexpr);
    void build_package();

    // 页面渲染
    std::string render_page_html(size_t page_index) const;
    std::vector<uint8_t> render_placeholder_bmp(size_t page_index) const;
    static std::string escape_html(const std::string& in);
    static std::string utf8_preview(const std::string& text, size_t max_chars);
};

#endif // DJVU_BOOK_H
