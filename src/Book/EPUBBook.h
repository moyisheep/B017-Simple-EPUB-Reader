#pragma once
#include <string>
#include <vector>
#include <map>
#include <memory>
#include <list>
#include <unordered_map>
#include <unordered_set>
#include <regex>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <array>




#include <miniz/miniz.h>
#include <tinyxml2.h>
#include <blake3.h>
#include <cstdio>

#include "Book.h"
#include "OnDemand.h"
#include "../Platform/CachePolicy.h"

// P0-1（docs/epub-load-diagnosis-2026-12-03.md）：tinyxml2 不展开命名空间前缀，
// 带 opf:/ncx: 前缀的 EPUB 元素须按局部名回退匹配。供解析与单测直接调用。
namespace epubfix {
std::string xml_local_name(const char* qualified_name);
}

struct FontKey {
    std::string family;
    int          weight;
    bool         italic;
    int          size;          // px
    bool operator==(const FontKey& o) const noexcept {
        return weight == o.weight && italic == o.italic && size == o.size &&
               family == o.family;
    }
};
namespace std {
    template<>
    struct hash<FontKey> {
        size_t operator()(const FontKey& k) const noexcept {
            std::string txt;
            txt += k.family;
            txt += std::to_string(k.weight);
            txt += std::to_string(k.italic);
            txt += std::to_string(k.size);
            return std::hash<std::string>{}(txt);
        }
    };
}


// ---------- EPUB 零解压 ----------
class EPUBBook: public Book 
{
public:



    // -------------- EPUBBook 内部新增成员 --------------

    bool load(const bookio::Source& source) override;
    using Book::load;   // 兼容糖可见：load(path) 走基类非虚转发
    std::vector<uint8_t> get_binary(std::string base_url, std::string url) override;
    std::vector<uint8_t> get_cover() override;   // F3：封面图原始字节



    std::string get_string(const std::string& path) override;
    // 基址直接取章节路径父目录（纯函数），不再依赖 m_current_html_path。
    ChapterContent get_content(const std::string& path) override;
    std::string content_base(const std::string& path) override;


    std::string get_book_path() override;
    std::string get_current_dir() override;
    std::string get_error() override { return m_error; }
    LoadErrorKind load_error_kind() const override { return m_errorKind; }
    std::string get_chapter_name_by_id(int spine_id) override;

    std::string get_title() override;
    std::string get_author() override;
    std::string get_version() override;
    BookFormatInfo format_info() const override;

    const std::vector<OCFRef>& get_spine() const override;
    const OCFPackage& get_ocf_package() const override;

    size_t get_total_words() override;
    std::vector<uint32_t> get_chapter_text_sizes() override;
    bool defer_word_count() const override { return true; }
 
    bool has_script() override;
    bool has_font() override;
    bool has_css() override;


   // bool is_toc_item(int spine_id);

    bool is_rtl_spine() const override
    {
        return m_ocf_pkg.progression == "rtl";
    }

    // F6 FXL：包级 rendition:layout=pre-paginated（spine 级 refinement 不在最小实现范围）
    bool is_fxl() const override
    {
        auto it = m_ocf_pkg.meta.find("rendition:layout");
        return it != m_ocf_pkg.meta.end() && it->second == "pre-paginated";
    }

    // F5 FXL：原始版面尺寸（CSS px），来自 OPF <meta name="viewport"
    // content="width=W, height=H">；未声明时返回 false（宿主回退自适应缩放）。
    bool get_fxl_page_size(float& width_px, float& height_px) const override
    {
        if (m_fxlW > 0.0f && m_fxlH > 0.0f) {
            width_px = m_fxlW;
            height_px = m_fxlH;
            return true;
        }
        width_px = 0.0f;
        height_px = 0.0f;
        return false;
    }

    void clear() override;



    std::string resolve_path(std::string base_url, std::string href) override;

    EPUBBook() noexcept {}
    ~EPUBBook();
private:
    OCFPackage m_ocf_pkg;                     // 解析结果
    float m_fxlW = 0.0f;                      // F5 FXL 原始版面宽（CSS px，OPF viewport）
    float m_fxlH = 0.0f;                      // F5 FXL 原始版面高（CSS px）
    std::string m_current_book_path = "";
    std::string m_current_html_path = "";
    std::string m_error;                    // 最近一次 load 失败的细粒度原因
    LoadErrorKind m_errorKind = LoadErrorKind::None;  // B6：失败类别（UI 文案分派）
    // SIMP-15：包外引用（../ 越出包根）计数。只统计，不失败；format_info 暴露给
    // 「书籍特性」页，App 在 SR_TRACE=open 下打一行提示。
    mutable size_t m_escaped_refs = 0;
    size_t m_spine_dangling = 0;            // spine 中 idref 未命中 manifest 的条目数（不入 spine）
    size_t m_manifest_unsafe = 0;           // S3：清单里指向包外（../、绝对、盘符、UNC）被拒的条目数
    mz_zip_archive zip = {};
    std::FILE* m_zip_file = nullptr;   // init_cfile 通道的宽路径 FILE*；miniz 不代管，clear/析构时 fclose
    // 内存来源背衬：init_mem 通道下 miniz 不复制缓冲，这份 shared_ptr 必须活到 reader_end。
    std::shared_ptr<const std::vector<std::uint8_t>> m_zip_mem;
    // zip 句柄互斥：miniz 内部定位/解压状态可变，UI 线程（章节名查询）与 worker
    // 线程（正文解压）并发访问同一实例时会数据竞争；read_zip/load/clear 全程持锁。
    std::mutex m_zipMtx;

    // 资源缓存：mem::BoundedLruCache（字节预算随全局内存预算缩放；shared_ptr
    // 避免命中时整份拷贝，也保证命中后即使被淘汰引用仍有效）
    mem::BoundedLruCache<std::string, std::shared_ptr<std::vector<uint8_t>>> m_cache{
        "epub-entry", mem::policy::kEpubEntry, 8192};

    size_t m_total_words = 0;                 // 全书字数（按需惰性计算，首次 get_total_words 时统计）
    bool m_words_computed = false;            // 字数是否已完成惰性统计（load 热路径不再逐章解压）

    // F5：跨条目累计解压闸门（仅在 read_zip_locked 解压路径生效，不参与 load 开书判定）
    bookutil::ArchiveExtractGate m_gate;

    // EPUB3 混淆字体解密（F1）：META-INF/encryption.xml 声明的加密条目
    // URI -> 算法（IDPF 2008 / Adobe RC）；候选密钥取 dc:identifier(unique-identifier)
    // （ASCII 直用 + 去 urn:uuid:/连字符 + hex 解码三种形态，解密时按字体魔数自选）
    std::map<std::string, std::string> m_encrypted;
    std::vector<std::string> m_obf_keys;
    // 内容级加密（非字体混淆算法，如 xmlenc aes128-ctr）→ 无法解密，load 直接
    // 给出 DRM 文案；旧实现只在 spine/container 损坏时才提示，标准 DRM 书
    // （OPF 明文、仅正文密文）会解析成功但每章渲染为乱码。
    bool m_content_encrypted = false;
    void parse_encryption();

    // 章节名查询缓存（href -> 最近的目录标签）
    // P2-a（审阅第 1 轮）：Book.h 线程契约允许 get_chapter_name_by_id 并发调用，
    // 这里必须同步——不能复用 m_zipMtx（get_string_locked 已持锁会重入死锁）。
    mutable std::mutex m_nameMtx;
    mutable std::unordered_map<std::string, std::string> m_chapter_name_cache;
    mutable bool m_chapter_cache_built = false;
    void build_chapter_name_cache() const;


private:
    std::shared_ptr<const std::vector<uint8_t>> read_zip(std::string file_name);
    // 「调用方已持 m_zipMtx」的内部版本：load 全程持锁时避免重入死锁
    std::shared_ptr<const std::vector<uint8_t>> read_zip_locked(const std::string& file_name);
    std::string get_string_locked(const std::string& path);

    static std::string url_decode(const std::string& in);

    bool is_xhtml(const std::string& file_path);


    void parse_ocf(void);                       // 主解析入口
    void parse_opf(void);   // 解析 OPF
    void parse_fxl_viewport_fallback();          // P1：OPF 无 viewport 时从首章 head 回退
    void parse_toc(void);                        // 解析 TOC

    static std::string extract_text(const tinyxml2::XMLElement* a);
    // 递归解析 EPUB3-Nav <ol>
    void parse_nav_list(tinyxml2::XMLElement* ol, int level,
        const std::string& opf_dir,
        std::vector<OCFNavPoint>& out);


    // 递归解析 NCX <navPoint>
    void parse_ncx_points(tinyxml2::XMLElement* navPoint, int level,
        const std::string& opf_dir,
        std::vector<OCFNavPoint>& out);


};
