#ifndef DJVU_BOOK_H
#define DJVU_BOOK_H

#include <string>
#include <vector>
#include <map>
#include <memory>
#include <cstdint>
#include "Book.h"
#include "DjvuCodec.h"

// DjVu 阅读器支持：
// - 完整解析 IFF 容器（AT&T / FORM:DJVM / FORM:DJVU / FORM:DJVI，含 INCL 共享组件引用）
// - 提取 TXTa/TXTz 文本层（UTF-8，TXTz 经 zlib 解压）
// - 提取 METa/METz 元数据与 ANTa/ANTz 注释
// - 图像解码（自实现，见 DjVuCodec）：
//     · Sjbz/Djbz（JB2 二值层与共享形状字典）
//     · BG44/FG44（IW44 小波背景/前景，含渐进精化分块）
//     · FGbz（BZZ 调色板前景）、Smmr（G4 传真掩码）、BGjp/FGjp（JPEG）
//     · 页面按 DjVu 多层模型合成 RGBA 后输出 PNG
// - 扫描页显示真实图像；解码失败的页回退到占位图/文本层
class DjVuBook : public Book {
public:
    DjVuBook();
    virtual ~DjVuBook();

    bool load(const bookio::Source& source) override;
    using Book::load;   // 兼容糖可见：load(path) 走基类非虚转发
    virtual std::vector<uint8_t> get_binary(std::string base_url, std::string url) override;
    bool image_size_hint(const std::string& url, int& w, int& h) const override;
    // 像素面直通：合成后直接返回 RGBA，省掉 PNG 编码/解码往返。
    bool page_rgba(const std::string& url, int target_long_side,
                   std::vector<uint8_t>& rgba, int& w, int& h) override;
    virtual std::string get_string(const std::string& path) override;
    virtual std::string get_book_path() override;
    virtual std::string get_current_dir() override;
    virtual std::string get_chapter_name_by_id(int spine_id) override;
    virtual std::string get_title() override;
    virtual std::string get_author() override;
    virtual std::string get_version() override;
    virtual std::string get_error() override;
    LoadErrorKind load_error_kind() const override;   // B6：失败类别
    BookFormatInfo format_info() const override;

    // 全文查找（ASCII 大小写不敏感；from_page 为 0 基起始页）。
    // 命中返回 true：page_out 为 1 基页码，span_idx_out 为该页文字层 span 序号
    // （与 HTML 覆盖层 span 的 id "dj<pageno>i<idx>" 对应，供锚点滚动定位）。
    bool find_text(const std::string& query, int from_page,
                   int& page_out, int& span_idx_out) const;

    // C 批划选接入：按页取 TXT zone 文本行（归一化 [0,1] 左上原点矩形 + 文本）。
    // 无 zone 数据（has_text_zones=false）或页码越界返回 false。
    bool get_page_text_lines(int page_index,
                             std::vector<sel::PageTextLine>& out) const override;

    // 字数：首查时逐页解析文本层计数（无文本层的纯扫描页计 0），结果缓存。
    size_t get_total_words() override;
    bool defer_word_count() const override { return true; }

    // 是否存在 NAVM 文档大纲（false = 目录为逐页索引回退，供目录面板插说明行）。
    bool has_outline() const;
    // 页旋转（INFO flags 低 3 位：0/1/2/3 → 0/90/180/270 度），供渲染与诊断。
    int page_rotation(int page_index) const;
    virtual const std::vector<OCFRef>& get_spine() const override;
    virtual const OCFPackage& get_ocf_package() const override;
    virtual bool has_script() override;
    virtual bool has_font() override;
    virtual bool has_css() override;
    bool is_paged() const override { return true; }   // DjVu：页面族
    bool is_image_paged() const override { return true; }
    bool toc_is_page_index() const override { return !has_outline(); }
    virtual void clear() override;
    virtual std::string resolve_path(std::string base_url, std::string href) override;

private:
    struct Internal;
    std::unique_ptr<Internal> impl;
    std::string m_last_error;
    LoadErrorKind m_last_error_kind = LoadErrorKind::None;   // B6：失败类别

    // IFF 容器解析（全部带边界检查）
    bool parse_buffer();
    bool walk_form(uint64_t off, uint64_t size, const std::string& form_type, int depth);
    bool parse_page_form(uint64_t off, uint64_t size, int depth);
    void parse_info_chunk(uint64_t off, uint32_t size);
    // 文本层惰性解码：load 只记 TXT 块位置，首次消费（渲染/划选/查找）时解压。
    void parse_text_chunk(size_t page_index, uint64_t off, uint32_t size, bool compressed);
    void ensure_page_text(size_t page_index) const;
    void parse_annotation_chunk(uint64_t off, uint32_t size, bool compressed);
    void parse_metadata_chunk(uint64_t off, uint32_t size, bool compressed);
    void apply_dirm_ids();
    void parse_navm();
    void decode_component_dict(const struct DjVuComponent& comp,
                               djc::JB2Content& dict) const;

    // 工具
    uint16_t read_be16(uint64_t off) const;
    uint32_t read_be32(uint64_t off) const;
    bool in_bounds(uint64_t off, uint64_t len) const;
    // 按偏移整段取回（按需随机读；不保留整文件常驻缓冲）。
    std::vector<uint8_t> read_range(uint64_t off, uint64_t len) const;
    std::string read_str(uint64_t off, uint32_t len) const;
    void extract_metadata(const std::string& sexpr);
    void build_package();

    // 页面渲染
    std::string render_page_html(size_t page_index) const;
    // iw44_slices >= 0 时只解前 N 片 IW44 渐进层（低清先行），<0 解全部（补全）。
    std::vector<uint8_t> render_page_png(size_t page_index, int iw44_slices = -1) const;
    // 同上，但输出 RGBA 像素面（page_rgba 用；省掉 PNG 编码）。
    // target_long_side > 0 时按显示尺寸合成（只缩不放），<=0 用 DJVU_PNG_MAX_DIM 兜底。
    std::vector<uint8_t> render_page_rgba(size_t page_index, int target_long_side,
                                         int iw44_slices, int& out_w, int& out_h) const;
    std::vector<uint8_t> render_placeholder_bmp(size_t page_index) const;
    std::shared_ptr<djc::JB2Content> resolve_shared_dict(size_t page_index) const;
    void cache_page_image(size_t page_index, std::vector<uint8_t> data) const;
    static std::string escape_html(const std::string& in);
    static std::string utf8_preview(const std::string& text, size_t max_chars);
};

#endif // DJVU_BOOK_H
