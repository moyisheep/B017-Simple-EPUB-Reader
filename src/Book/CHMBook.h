#ifndef CHM_BOOK_H
#define CHM_BOOK_H

#include "Book.h"
#include <memory>

// CHM 电子书：Microsoft Compiled HTML Help（ITSF 容器）。
// - 解析 ITSF/ITSP 目录（PMGL/PMGI），支持 v2/v3 与 UTF-8/ANSI 目录名
// - MSCompressed 压缩段：按 ResetTable 定位帧，自研 LZX 解码器逐帧解压（帧缓存）
// - 目录：优先解析 .hhc 站点地图（Name/Local 参数），失败时按路径排序全部主题页
// - spine = "content_N.html"；get_binary 服务内部资源（图像/CSS/JS 等，改写为 "res_N.ext"）
// - 主题 HTML 统一转 UTF-8 并改写内部链接；CHM 为自包含格式，不读取磁盘外部文件
class CHMBook : public Book {
public:
    CHMBook();
    ~CHMBook() override;

    bool load(const bookio::Source& source) override;
    using Book::load;   // 兼容糖可见：load(path) 走基类非虚转发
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
    bool has_css() override { return true; }
    // 字数：首查时逐主题取正文（复用主题缓存）去标签计数，结果缓存。
    size_t get_total_words() override;
    bool defer_word_count() const override { return true; }
    // B6：load 失败细节与类别（容器损坏/首主题不可解码）。
    std::string get_error() override { return m_error; }
    LoadErrorKind load_error_kind() const override { return m_errorKind; }
    // SIMP-15：.hhk 关键字索引（若无索引表返回空表）
    const std::vector<BookIndexEntry>& get_topic_index() const override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    std::string m_error;
    LoadErrorKind m_errorKind = LoadErrorKind::None;
};

#endif // CHM_BOOK_H
