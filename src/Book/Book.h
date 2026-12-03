#pragma once
#include <cstdint>
#include <unordered_map>
#include <string>
#include <vector>
#include "../Core/SelectionModel.h"   // sel::PageTextLine（C 批页族书划选接入，纯 stdlib）

// -------------- 新增数据结构 --------------
struct OCFItem {
    std::string id, href, media_type, properties;
};
struct OCFRef {
    std::string idref, href, linear = "yes";
};
struct OCFNavPoint {
    std::string label, href;
    int order = 0;
};
struct OCFPackage {
    std::string rootfile;                // OPF 绝对路径
    std::string opf_dir;                 // 目录，带 '/'
    std::string version;
    std::string progression;             // spine@page-progression-direction（"rtl"/"ltr"/""）
    std::vector<OCFItem>   manifest;
    std::vector<OCFRef>    spine;
    std::vector<OCFNavPoint> toc;
    std::unordered_map<std::string, std::string> meta;
    std::string toc_path;
};


class Book
{
public:
    // 基类必须提供虚析构函数，保证通过 Book* 删除派生类对象时行为正确
    virtual ~Book() = default;

    // path 为 UTF-8 窄串；平台原生路径转换在 OS 文件 API 边界完成（TextUtil.h os_path）。
    // 实现内部以 UTF-8 窄串保存（与 zip 内部名/OCF/SQLite 同域）。
    virtual bool load(const std::string& utf8_path) = 0;

    // 最近一次 load() 失败的细粒度原因（UTF-8；空串 = 无细节，壳层回退通用文案）。
    virtual std::string get_error() { return ""; }
    virtual std::vector<uint8_t> get_binary(std::string base_url, std::string url) = 0;



    virtual std::string get_string(const std::string& path) = 0;


    virtual std::string get_book_path() = 0;
    virtual std::string get_current_dir() = 0;
    virtual std::string get_chapter_name_by_id(int spine_id) = 0;

    virtual std::string get_title() = 0;
    virtual std::string get_author() = 0;
    virtual std::string get_version() = 0;

    virtual std::vector<OCFRef>& get_spine() = 0;
    virtual OCFPackage& get_ocf_package() = 0;



    virtual void clear() = 0;
    virtual std::string resolve_path(std::string base_url, std::string href) = 0;

    virtual size_t get_total_words() { return 0; }

    virtual bool has_script() { return false; }
    virtual bool has_font() { return false; }
    virtual bool has_css() { return false; }

    // 分页族格式（DjVu/CBZ/PDF…）：页面可作为独立单元翻页
    virtual bool is_paged() const { return false; }

    // EPUB3 spine 声明为右开（page-progression-direction="rtl"）：翻页方向反转
    virtual bool is_rtl_spine() const { return false; }

    // F3 封面提取：返回封面图原始字节（PNG/JPEG 等，交上层按魔数解码）；
    // 无封面或提取失败返回空。默认不支持，格式类按各自惯例覆写。
    virtual std::vector<uint8_t> get_cover() { return {}; }

    // F6 FXL：rendition:layout=pre-paginated（固定版式电子书），渲染按章节
    // viewport meta 定尺寸、窗口自适应缩放。默认否。
    virtual bool is_fxl() const { return false; }

    // F5 FXL：固定版式原始页面尺寸（CSS px，来自 OPF/viewport meta）。
    // 返回 true 且 w/h>0 表示可用；默认不支持（只增 API，既有派生类无需改动）。
    virtual bool get_fxl_page_size(float& width_px, float& height_px) const {
        width_px = 0.0f; height_px = 0.0f; return false;
    }

    // C 批划选接入：按页取归一化文本行（矩形 [0,1] 左上原点 + 文本，DjVu TXT zone）。
    // 返回 false = 该页无 zone 文本数据（划选保持既有空行为）；其余格式默认不支持。
    virtual bool get_page_text_lines(int page_index,
                                     std::vector<sel::PageTextLine>& out) const {
        return false;
    }
};
