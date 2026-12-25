#pragma once
#include <cstdint>
#include <map>
#include <unordered_map>
#include <string>
#include <utility>
#include <vector>
#include "PageTextTypes.h"   // sel::PageTextLine（页族书划选，纯 stdlib）
#include "LoadFailure.h"     // bookfail::LoadFailure（结构化失败记录，纯 stdlib）
#include "BookSource.h"      // bookio::Source（路径 / 内存两种输入来源）
#include "PlainText.h"       // booktext::from_html（取章纯文本的唯一口径）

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
    // B3：解析期归一化的目录目标。spine = href 命中的 spine 下标（-1=未命中，
    // 上层不入树）；fragment = '#' 后片段（filepos/kf8pos/#id/page=N 语义）。
    int spine = -1;
    std::string fragment;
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

namespace booktoc {
// B3：解析期把目录 href 归一化为 spine 下标 + 章内片段。各解析器在 TOC 与
// spine 均就绪后调用；匹配口径 = 精确 href → 去 '#' 前缀（与旧 App 侧一致）。
inline void resolve_targets(std::vector<OCFNavPoint>& toc,
                            const std::vector<OCFRef>& spine) {
    std::unordered_map<std::string, int> href2spine;
    href2spine.reserve(spine.size() * 2);
    for (int i = 0; i < static_cast<int>(spine.size()); ++i) {
        href2spine.emplace(spine[static_cast<size_t>(i)].href, i);
        const size_t hash = spine[static_cast<size_t>(i)].href.find('#');
        if (hash != std::string::npos)
            href2spine.emplace(spine[static_cast<size_t>(i)].href.substr(0, hash), i);
    }
    for (auto& np : toc) {
        const size_t hash = np.href.find('#');
        np.fragment = (hash == std::string::npos) ? std::string()
                                                  : np.href.substr(hash + 1);
        auto hit = href2spine.find(np.href);
        if (hit == href2spine.end() && hash != std::string::npos)
            hit = href2spine.find(np.href.substr(0, hash));
        np.spine = (hit == href2spine.end()) ? -1 : hit->second;
    }
}
} // namespace booktoc

// -------------- 书籍格式/版本/特性数据源 --------------
// 纯数据，不含任何展示文案；UI 层负责本地化。各派生类从 load() 已解析出的
// 成员字段拼装，format_info() 不重新打开文件、不重新解析。
struct BookFormatInfo {
    std::string format_name;                       // "MOBI"/"EPUB"/"DjVu"/"PDF"/…（ASCII 稳定标识）
    std::string format_version;                    // "v7"/"v3"/"1.7"；无版本为空串
    std::vector<std::string> features;             // 真实能力标识，取自 bookfmt::k*
    std::map<std::string, std::string> raw_info;   // 解析器原始键值（EXTH 类型/OPF version 等）
};

namespace bookfmt {
    // 特性键（ASCII 稳定标识，非展示文案）。只列阅读器/格式真实具备的能力，
    // 由各解析器依据已解析字段判定，禁止按格式名臆造。
    inline constexpr const char* kEncryption     = "encryption";      // DRM / 内容加密
    inline constexpr const char* kTextLayer      = "text_layer";      // 可提取文本层
    inline constexpr const char* kTextZones      = "text_zones";      // 文本带坐标 zone（可划选）
    inline constexpr const char* kScript         = "script";          // 内嵌/可执行 JS
    inline constexpr const char* kOutline        = "outline";         // 章节大纲（真实标题）
    inline constexpr const char* kTocHierarchy   = "toc_hierarchy";   // 多级目录
    inline constexpr const char* kPaged          = "paged";           // 页面族（按页翻）
    inline constexpr const char* kReflow         = "reflow";          // 流式重排适配
    inline constexpr const char* kFixedLayout    = "fixed_layout";    // 固定版式（FXL）
    inline constexpr const char* kProgressive    = "progressive";     // 渐进解码（IW44 分片）
    inline constexpr const char* kCover          = "cover";           // 有封面（显式标记）
    inline constexpr const char* kMetadata       = "metadata";        // 元数据（标题/作者等）
    inline constexpr const char* kCss            = "css";             // 内嵌/引用 CSS
    inline constexpr const char* kFont           = "font";            // 内嵌字体
    inline constexpr const char* kImageOnly      = "image_only";      // 纯图像序列
    inline constexpr const char* kCompression    = "compression";     // 容器/内容压缩
    inline constexpr const char* kEncodingDetect = "encoding_detect"; // 编码自动探测
    inline constexpr const char* kRtl            = "rtl";             // 右开阅读方向
    inline constexpr const char* kGfm            = "gfm";             // GFM Markdown 方言
}


// SIMP-15：格式自带的关键字索引条目（CHM 的 .hhk「索引」页）。
// keyword = 出版方写的条目文本；spine = 命中的主题下标；anchor = 主题内锚点（可空）。
// 独立于 OCFNavPoint：索引不是目录，UI 需要单独一栏呈现，且允许无层级。
struct BookIndexEntry {
    std::string keyword;
    int spine = -1;
    std::string anchor;
};

// SIMP-15：ComicInfo.xml（Anansi 漫画元数据约定，CBZ/CBR 内的可选文件）。
// 阅读方向的认定口径：manga_hint = 1 表示书里声明「右→左」（YesAndRightToLeft），
// -1 表示「左→右」，0 = 未声明/未知（由用户设置或全局默认决定）。
// 元数据只是「书的属性」，优先级由 App 决定：用户显式设置 > 本书元数据 > 全局默认。
struct BookComicInfo {
    bool present = false;
    std::string series;
    std::string title;
    std::string number;
    std::string volume;
    int page_count = 0;
    int manga_hint = 0;
};

// 纯内容访问结果：章节 HTML 与相对资源基址的原子配对。
// 旧接口 get_string + get_current_dir 依赖“最后一次取章”的隐式状态，跨章预取
// 并行时会串基址；新链路一律走 get_content，不再回读隐式当前目录。
struct ChapterContent {
    std::string html;
    std::string base_dir;
};

// B6：打开失败类别。解析器在 load() 失败点标注，宿主据此选本地化文案与排障提示；
// None = 无细分（宿主通用文案 + get_error() 细节）。
enum class LoadErrorKind : int {
    None = 0,
    NotFound,     // 文件不存在或无读取权限
    Unsupported,  // 容器/编码等格式能力不支持
    Corrupt,      // 容器/结构损坏、解析失败
    Encrypted,    // DRM/内容加密，无法解密
    Io,           // 读取 IO/运行环境失败
    // 该解析器只支持路径来源（需要真实文件句柄），被要求从内存解析。
    // 必须追加在末尾：open_event.result 存的是 10 + kind，中间插值会让历史记录整体漂移。
    UnsupportedInMemory
};

class Book
{
public:
    // 线程契约（B2）：load() 完成后，只读访问（get_content/get_string/get_binary/
    // get_chapter_name_by_id/get_spine 等）可从多个线程并发调用；load()/clear()
    // 必须独占，不得与任何只读访问重叠（宿主先停后台任务再换书/清理）。
    // 基类必须提供虚析构函数，保证通过 Book* 删除派生类对象时行为正确
    virtual ~Book() = default;

    // 唯一虚入口：输入来源可以是路径，也可以是内存缓冲（模糊测试/安全回归不落盘）。
    // Source 按值拥有缓冲，生命周期由它自己保证，见 BookSource.h。
    virtual bool load(const bookio::Source& source) = 0;

    // 兼容糖（非虚，不是第二套公共面）：既有约 200 处 load(path) 调用点/探针/测试一行不改。
    // path 为 UTF-8 窄串；平台原生路径转换在 OS 文件 API 边界完成（TextUtil.h os_path）。
    bool load(const std::string& utf8_path) {
        return load(bookio::Source::from_path(utf8_path));
    }

    // 最近一次 load() 失败的细粒度原因（UTF-8；空串 = 无细节，壳层回退通用文案）。
    virtual std::string get_error() { return ""; }
    // B6：最近一次 load() 失败类别（load 成功后应为 None）。
    virtual LoadErrorKind load_error_kind() const { return LoadErrorKind::None; }

    // 结构化失败信息（stage / 稳定码 / 涉及文件 / 技术细节）。未标注的解析器为空，
    // 壳层据 load_error_kind() 走 bookfail::default_code() 兜底；load 成功后为空。
    const bookfail::LoadFailure& load_failure() const { return m_failure; }
    virtual std::vector<uint8_t> get_binary(std::string base_url, std::string url) = 0;

    // 可选：不解码图像字节即可给出的固有尺寸提示（如 DjVu 的 #page=N）。
    // 布局阶段 get_image_size() 优先用它，避免为了读尺寸同步解压整页。
    virtual bool image_size_hint(const std::string& /*url*/, int& /*w*/, int& /*h*/) const
    {
        return false;
    }

    // 可选：直接给出像素面（RGBA8 straight，行 0 = 顶行），不经过「编码成字节再解回」。
    // 页族格式解码后本就只有像素，走 get_binary 再多付一次编解码税（实测 PNG 编码约占
    // 单页渲染一半）。target_long_side <= 0 表示用格式自身的默认尺寸；>0 时按显示尺寸
    // 解码（放大才需要更清的版本，缩小视口不必白解 2400px）。
    // 返回 false = 本格式不提供像素面，上层回落 get_binary + 通用解码。
    virtual bool page_rgba(const std::string& /*url*/, int /*target_long_side*/,
                           std::vector<uint8_t>& /*rgba*/, int& /*w*/, int& /*h*/)
    {
        return false;
    }

    virtual std::string get_string(const std::string& path) = 0;

    // 纯内容访问：一次返回章节 HTML 与其资源基址。默认实现兼容旧解析器
    //（取章后立即读当前目录），格式可覆盖为无共享状态实现。
    virtual ChapterContent get_content(const std::string& path) {
        ChapterContent c;
        c.html = get_string(path);
        c.base_dir = get_current_dir();
        return c;
    }

    // 仅解析某章节的资源基址（不取正文、不改隐式当前目录）。
    virtual std::string content_base(const std::string& path) {
        (void)path;
        return get_current_dir();
    }

    virtual std::string get_book_path() = 0;
    virtual std::string get_current_dir() = 0;
    virtual std::string get_chapter_name_by_id(int spine_id) = 0;

    // 目录被「标题收集上限」截断时为 true：上层要显示「仅显示前 N 条」，
    // 不能静默少条目（2000 上限曾让 8.9 万个标题的书只显示前 2000 条）。
    virtual bool toc_heading_truncated() const { return false; }

    // 实际生效的标题收集上限（0 = 未截断/不适用）。提示文案要用真数字，
    // 不能写死一个与实现漂移的常量。
    virtual std::size_t toc_heading_cap() const { return 0; }

    virtual std::string get_title() = 0;
    virtual std::string get_author() = 0;
    virtual std::string get_version() = 0;

    // 格式/版本/特性数据源：从已解析字段拼装，不重开文件、不重解析。
    // 默认空实现，派生类逐一覆写；UI 状态栏 "format" 项与「书籍特性」页共用此接口。
    virtual BookFormatInfo format_info() const { return {}; }

    // SIMP-30 §1：只读视图。spine 与包结构由 load() 一次性装配，装配完成后任何
    // 调用方都不得改写（旧接口返回可变引用，等于把内部结构交给上层任意改）。
    // 要改分块/目录语义，走各解析器自己的命令入口（如 TextBook 的重新扫描），
    // 不要就地改 spine 元素。返回引用在 load() 之后稳定到 clear()/析构，
    // 并发只读安全（见上方线程契约）。
    virtual const std::vector<OCFRef>& get_spine() const = 0;
    virtual const OCFPackage& get_ocf_package() const = 0;

    // SIMP-30 §2：分块/章节识别口径版本。语义是"spine 编号与章内偏移是按哪一套
    // 口径记的"：解析器改分块、改章节识别、改 spine 装法时必须 +1（口径与迁移
    // 规则见 Book/BookPosition.h）。0 保留给"无版本信息的旧记录"，实现一律 >= 1。
    virtual uint32_t structure_version() const { return 1; }

    // ---------- SIMP-30 §3：统一文本通道 + 搜索能力语义 ----------
    // 取章纯文本的唯一入口（全书搜索 / 字数 / 位置迁移共用）；spine 越界返回空。
    // 默认实现 = 取章 HTML 后按 Book 层统一口径抽文本（booktext::from_html）。
    // 各格式可覆盖为更便宜的路径（不构造渲染用 HTML），但输出必须与默认实现
    // 逐字节一致——test_book_plain_text 直接锁这条等价性。
    virtual std::string get_plain_text(int spine) {
        const auto& refs = get_spine();
        if (spine < 0 || spine >= static_cast<int>(refs.size())) return {};
        return booktext::from_html(get_string(refs[static_cast<size_t>(spine)].href));
    }

    // 本书能否做全文搜索。false 的语义是「这本书没有可搜索的文本层」（例如纯
    // 图像页族），不是「搜了但没命中」；宿主据此给明确文案而不是空结果列表。
    // 能力矩阵（SIMP-15 BookCapabilities.has_text_layer）落地后，这里退化为它的
    // 薄封装，不要留两套「有没有文本」的判定。
    virtual bool supports_text_search() const { return true; }



    virtual void clear() = 0;
    virtual std::string resolve_path(std::string base_url, std::string href) = 0;

    virtual size_t get_total_words() { return 0; }

    // 各章纯文本字节数估算（与 html_to_plain 输出同域，供 BookMetrics 估高）。
    // 只读容器索引/压缩元数据，不解压正文；返回空或尺寸不符 = 不提供廉价估算。
    virtual std::vector<uint32_t> get_chapter_text_sizes() { return {}; }

    // 字数统计是否昂贵（需全章解压/解析）。true 时宿主在首屏后再后台补算。
    virtual bool defer_word_count() const { return false; }

    virtual bool has_script() { return false; }
    virtual bool has_font() { return false; }
    virtual bool has_css() { return false; }

    // 分页族格式（DjVu/CBZ/PDF…）：页面可作为独立单元翻页
    virtual bool is_paged() const { return false; }

    // 能力查询（B5）：页面内容为整页位图的页族（DjVu/CBZ/CBR），
    // 宿主可安全预取相邻页图像；PDF 等惰性渲染页族不在此列。
    virtual bool is_image_paged() const { return false; }

    // TOC 是否为逐页索引回退（DjVu 无 NAVM/OUTL 大纲时）：UI 据此插入说明行。
    virtual bool toc_is_page_index() const { return false; }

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
    virtual bool get_page_text_lines(int /*page_index*/,
                                     std::vector<sel::PageTextLine>& /*out*/) const {
        return false;
    }

    // ---------- SIMP-15：格式自带索引（与图像/内容查询无关，独立区块） ----------
    // CHM 的 .hhk 关键字索引：出版方已经建好的条目表。默认空（其余格式无此结构）。
    // 返回的是解析期结果，不重开文件、不重解析；元素顺序已按关键字排序去重。
    virtual const std::vector<BookIndexEntry>& get_topic_index() const {
        static const std::vector<BookIndexEntry> empty_index;
        return empty_index;
    }

    // 漫画元数据（ComicInfo.xml）：仅 CBZ/CBR 覆盖，其余格式返回空（present=false）。
    virtual const BookComicInfo& get_comic_info() const {
        static const BookComicInfo empty_info;
        return empty_info;
    }

protected:
    // 在解析器已写好 error 文案与 kind 之后调用：快照成结构化记录。
    // 只在「load() 失败点」用，一行一处，不改变任何控制流；
    // 未标注的失败点保持空记录，壳层据 kind 走 default_code()/default_stage() 兜底。
    void record_failure(bookfail::LoadErrorStage stage, const char* code,
                        std::string detail = {}, std::string file = {})
    {
        m_failure.stage   = stage;
        m_failure.code    = code ? code : "";
        m_failure.detail  = std::move(detail);
        m_failure.file    = file.empty() ? get_book_path() : std::move(file);
        m_failure.message = get_error();
        m_failure.kind    = static_cast<int>(load_error_kind());
    }

    // 便捷式：记录并返回 false，新失败点可写成 `return fail_at(...)`。
    bool fail_at(bookfail::LoadErrorStage stage, const char* code,
                 std::string detail = {}, std::string file = {})
    {
        record_failure(stage, code, std::move(detail), std::move(file));
        return false;
    }

private:
    bookfail::LoadFailure m_failure;   // 仅当最近一次 load() 返回 false 时有意义
};

// 高频只读路径（状态栏逐帧刷新）的 format_info 缓存：按 Book 实例指针失效，
// 同一本书只调用一次 Book::format_info()。Book 在 load() 完成后只读、换书换实例，
// 因此不需要额外的代次字段。
struct BookFormatInfoCache {
    const Book* book = nullptr;
    BookFormatInfo info;

    const BookFormatInfo& get(const Book& b) {
        if (book != &b) {
            info = b.format_info();
            book = &b;
        }
        return info;
    }
    // P2-b（审阅第 2 轮）：指针身份缓存——堆会复用地址，换书前必须显式失效，
    // 否则新 Book 落在旧地址时会显示上一本的格式信息。
    void invalidate() { book = nullptr; }
};
