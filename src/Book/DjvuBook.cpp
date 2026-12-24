#include "DjvuBook.h"
#include "../Core/OpenStages.h"   // 开书分段计时：解包段打点
#include "../Platform/CachePolicy.h"
#include "OnDemand.h"
#include "WordCount.h"
#include "TextUtil.h"
#include <fstream>
#include <sstream>
#include <iostream>
#include <cstdlib>
#include <stdexcept>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cctype>
#include <mutex>
#include <chrono>

// ==================== 内部数据结构 ====================

// 共享组件（FORM:DJVI，通常为 Djbz 形状字典）——需与 DJVUBook.h 中的前向声明一致
struct DjVuComponent {
    std::string id, name;
    int type = 0;                 // DIRM 类型：0 include / 1 page / 2 thumbs / 3 shared anno
    uint64_t form_off = 0;        // FORM 头绝对偏移
    uint64_t data_off = 0;        // FORM 数据区偏移
    uint64_t data_size = 0;       // FORM 数据区大小
    mutable std::shared_ptr<djc::JB2Content> dict;
    mutable bool tried = false;
};

namespace {

    // 注：不再设整文件大小上限（旧 256MB 阈值会拒绝大体积扫描版 DjVu）。
    // 页面图像在 get_binary("#page=N") 时惰性解码，解码产物经 IMG_CACHE_* LRU
    // 有界缓存（见 cache_touch），内存受控；文件字节仅作 IFF 随机访问 backing store。
    constexpr size_t DJVU_MAX_INFLATE = 64ull * 1024 * 1024;     // 解压上限 64MB
    constexpr int DJVU_MAX_DEPTH = 8;                            // IFF 嵌套深度上限
    constexpr size_t DJVU_MAX_PAGES = 20000;                     // 页数上限
    constexpr int DJVU_RENDER_MAX_DIM = 16384;                   // 渲染最大边长
    constexpr uint64_t DJVU_RENDER_MAX_PIXELS = 40ull * 1024 * 1024;
    // 输出 PNG 上限：300dpi A4 扫描页 2480×3508 缩到 89% 附近，版心全宽显示时
    // 有效显示密度接近原生扫描（旧 1600 上限是"模糊"主因）。解码时间随之增加
    // 约 2 倍，由相邻页预取（HostContract paged_prefetch_neighbors）掩盖。
    constexpr int DJVU_PNG_MAX_DIM = 2400;                       // 输出 PNG 最大边长

    // 页面图像缓存（LRU）：6→16 页，覆盖连续翻页与 ±1 预取的可复用窗口。
    // 权衡：快速 PNG 级别下单页约 0.1–3MB，16 页典型 20–50MB；
    // 字节上限见 mem::policy::kDjvuImage（关闭预算时 256MB 兜底超大页）。
    constexpr size_t IMG_CACHE_MAX_COUNT = 16;

    // 诊断：DJVU_DEBUG_PAGE=N 时只打印第 N 页（1 基）块清单；缺省打印前 3 页。
    static bool djv_dbg_page(size_t page_no) {
        const char* v = std::getenv("DJVU_DEBUG_PAGE");
        if (!v || !*v) return page_no <= 3;
        return page_no == static_cast<size_t>(std::atoi(v));
    }

    struct ChunkRef {
        uint64_t off = 0;
        uint32_t len = 0;
    };

    // S2 第一步：分层缓存条目。
    // 掩码层与输出尺寸无关（JB2 是形状库 + 全局 blit 表，MMR 是全分辨率掩码；
    // FGbz 调色板按 blit 序号索引），所以一页只解一次；缩放/采样由合成阶段做。
    struct DjVuMaskLayers {
        std::shared_ptr<djc::JB2Content> jb2;
        std::vector<uint8_t> mmr;        // 原生分辨率，0/1
        int mmr_w = 0, mmr_h = 0;
        std::vector<uint8_t> palette;    // FGbz 调色板（3 字节 × N）
        std::vector<int> colordata;      // 与 jb2->blits 对齐的调色板索引
    };
    // 背景/前景 RGB 与 IW44 重建尺寸相关：按 (页, 宽, 高, 预览位) 缓存。
    struct DjVuColorLayers {
        std::vector<uint8_t> bg;
        int bg_w = 0, bg_h = 0;
        std::vector<uint8_t> fg;
        int fg_w = 0, fg_h = 0;
        int w = 0, h = 0;
    };
    // Byte accounting for the layer caches (LRU eviction is byte based).
    inline std::size_t mask_layer_bytes(const DjVuMaskLayers& m) {
        std::size_t n = m.mmr.size() + m.palette.size() + m.colordata.size() * sizeof(int);
        if (m.jb2) {
            for (const auto& sp : m.jb2->shapes)
                if (sp) n += sp->px.size() + sizeof(*sp);
            n += m.jb2->blits.capacity() * sizeof(djc::JB2Blit);
        }
        return n;
    }
    inline std::size_t color_layer_bytes(const DjVuColorLayers& c) {
        return c.bg.size() + c.fg.size() + sizeof(DjVuColorLayers);
    }

    // TXT 区域树的文字单元（左上原点页面坐标，用于分层渲染与后续划选）
    struct DjVuTextWord {
        int x = 0, y = 0, w = 0, h = 0;
        std::string text;
    };
    struct DjVuTextLine {
        int x = 0, y = 0, w = 0, h = 0;
        std::string text;
        std::vector<DjVuTextWord> words;   // 有词级区域时填充
    };

    struct DjVuPage {
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t dpi = 300;
        int version_byte = 18;        // INFO 版本（<=18 时 JB2 启用旧版兼容）
        uint8_t info_flags = 0;       // INFO flags（原样）
        int orientation = 0;          // 0/1/2/3 → ROTATE 0/270/180/90（DjVuLibre 口径）
        std::string id, name;         // DIRM 文件 id/name（NAVM 书签 URL 映射用）
        std::string text;             // 提取出的 UTF-8 文本
        bool has_image = false;       // 是否含图像层
        bool has_text_layer = false;
        // TXT 区域树（词/行坐标）
        bool has_text_zones = false;
        std::vector<DjVuTextLine> lines;
        int text_zone_w = 0, text_zone_h = 0;   // 区域根尺寸（坐标基准，可能与 INFO 尺寸不同）
        // 图像相关块（文件内偏移，按出现顺序）
        std::vector<ChunkRef> sjbz, djbz, smmr;
        std::vector<ChunkRef> bg44, fg44, bgjp, fgjp, fgbz;
        std::vector<std::string> incl_ids;   // INCL 共享组件引用
        struct TextChunkRef { uint64_t off = 0; uint32_t size = 0; bool compressed = false; };
        std::vector<TextChunkRef> text_chunks;   // 惰性文本块位置（解码后清空）
        // 本页 FORM:DJVU 的数据区（含全部块），解码时整段读进局部缓冲：
        // chunk 偏移都落在此范围内，指针生命周期 = 一次解码。
        uint64_t form_off = 0;
        uint64_t form_size = 0;

        bool has_image_chunks() const {
            return !sjbz.empty() || !smmr.empty() || !bg44.empty() ||
                   !fg44.empty() || !bgjp.empty() || !fgjp.empty() ||
                   !fgbz.empty() || !djbz.empty();
        }
    };

    // ---- TXT 区域树解析（镜像 DjVuTXT::Zone::decode：相对坐标 + 0x8000 偏移） ----
    struct TxtZoneGeom { int x = 0, y = 0, w = 0, h = 0, tstart = 0, tlen = 0; };

    static bool txt_rd16(const uint8_t* d, size_t n, size_t& p, int& v) {
        if (p + 2 > n) return false;
        v = ((d[p] << 8) | d[p + 1]) - 0x8000;
        p += 2;
        return true;
    }
    static bool txt_rd24(const uint8_t* d, size_t n, size_t& p, int& v) {
        if (p + 3 > n) return false;
        v = (d[p] << 16) | (d[p + 1] << 8) | d[p + 2];
        p += 3;
        return true;
    }
    // 清理区域文本：行/段分隔符（LF=0x0A、US=0x1F）与制表符折叠为空格
    static std::string txt_clean(std::string s) {
        std::string out;
        out.reserve(s.size());
        for (char c : s) {
            if (c == '\012' || c == '\037' || c == '\t' || c == '\r') {
                if (!out.empty() && out.back() != ' ') out += ' ';
            } else {
                out += c;
            }
        }
        while (!out.empty() && out.back() == ' ') out.pop_back();
        return out;
    }

    // 解码单个区域（含子区域递归）。geom_out 返回本区域绝对几何。
    // ztype: PAGE=1 COLUMN=2 REGION=3 PARAGRAPH=4 LINE=5 WORD=6 CHARACTER=7
    static bool txt_parse_zone(const uint8_t* d, size_t n, size_t& p,
                               const TxtZoneGeom* parent, const TxtZoneGeom* prev,
                               int depth, const std::string& text,
                               std::vector<DjVuTextLine>& out, int words_line,
                               int& budget, TxtZoneGeom& geom_out) {
        if (depth > 8 || budget <= 0 || p >= n) return false;
        int ztype = d[p++];
        if (ztype < 1 || ztype > 7) return false;
        TxtZoneGeom z;
        if (!txt_rd16(d, n, p, z.x) || !txt_rd16(d, n, p, z.y) ||
            !txt_rd16(d, n, p, z.w) || !txt_rd16(d, n, p, z.h) ||
            !txt_rd16(d, n, p, z.tstart) || !txt_rd24(d, n, p, z.tlen))
            return false;
        int nchild = 0;
        if (!txt_rd24(d, n, p, nchild)) return false;
        // 相对坐标 → 页面坐标（与参考实现一致）
        if (prev) {
            if (ztype == 1 || ztype == 4 || ztype == 5) {   // PAGE/PARAGRAPH/LINE
                z.x += prev->x;
                z.y = prev->y - (z.y + z.h);
            } else {                                        // COLUMN/WORD/CHARACTER
                z.x += prev->x + prev->w;
                z.y += prev->y;
            }
            z.tstart += prev->tstart + prev->tlen;
        } else if (parent) {
            z.x += parent->x;
            z.y = parent->y + parent->h - (z.y + z.h);
            z.tstart += parent->tstart;
        }
        if (z.w <= 0 || z.h <= 0 || z.tstart < 0 || z.tlen < 0 ||
            z.tstart > (int)text.size() || z.tstart + z.tlen > (int)text.size())
            return false;
        --budget;

        // 行下标而非 std::vector<DjVuTextWord>*：out 后续 emplace_back 会重分配，
        // 指向 out.back().words 的指针立即悬垂（畸形「LINE 内嵌 LINE」时真会写坏堆）。
        int target_line = words_line;
        if (ztype == 5) {   // LINE：追加行，后续直接子区域（WORD）进本行
            if (words_line >= 0) return false;   // LINE 不得嵌套
            if (out.size() >= 20000) return false;
            out.emplace_back();
            DjVuTextLine& line = out.back();
            line.x = z.x; line.y = z.y; line.w = z.w; line.h = z.h;
            line.text = txt_clean(text.substr((size_t)z.tstart, (size_t)z.tlen));
            target_line = static_cast<int>(out.size()) - 1;
        } else if (words_line >= 0 && ztype == 6) {  // WORD
            std::vector<DjVuTextWord>& words = out[static_cast<size_t>(words_line)].words;
            if (words.size() < 60000) {
                DjVuTextWord wd;
                wd.x = z.x; wd.y = z.y; wd.w = z.w; wd.h = z.h;
                wd.text = txt_clean(text.substr((size_t)z.tstart, (size_t)z.tlen));
                words.push_back(std::move(wd));
            }
        }

        TxtZoneGeom child_prev{};
        bool has_prev = false;
        for (int i = 0; i < nchild; ++i) {
            TxtZoneGeom child_geom;
            if (!txt_parse_zone(d, n, p, &z, has_prev ? &child_prev : nullptr,
                                depth + 1, text, out, target_line, budget, child_geom))
                return false;
            child_prev = child_geom;
            has_prev = true;
        }
        geom_out = z;
        return true;
    }

    // 5x7 点阵数字（用于占位图页码）
    const uint8_t kDigitFont[10][7] = {
        {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, // 0
        {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, // 1
        {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}, // 2
        {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E}, // 3
        {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, // 4
        {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, // 5
        {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, // 6
        {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, // 7
        {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, // 8
        {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}  // 9
    };

    // 从 (metadata ...) S 表达式中提取键值
    void sexpr_collect(const std::string& s, std::map<std::string, std::string>& kv) {
        size_t i = 0, n = s.size();
        while (i < n) {
            if (s[i] != '(') { ++i; continue; }
            ++i;
            // 键名（允许字母数字与 - _ :）
            size_t ks = i;
            while (i < n && (std::isalnum(static_cast<unsigned char>(s[i])) ||
                s[i] == '-' || s[i] == '_' || s[i] == ':')) ++i;
            if (i == ks) continue;
            std::string key = s.substr(ks, i - ks);
            // 跳过空白
            while (i < n && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
            if (i >= n) break;
            std::string value;
            if (s[i] == '"') {
                ++i;
                while (i < n && s[i] != '"') {
                    if (s[i] == '\\' && i + 1 < n) {
                        ++i;
                        switch (s[i]) {
                        case 'n': value += '\n'; break;
                        case 't': value += '\t'; break;
                        default: value += s[i];
                        }
                    }
                    else {
                        value += s[i];
                    }
                    ++i;
                }
                if (i < n) ++i;
            }
            else if (s[i] == '(') {
                continue;   // 嵌套结构，跳过
            }
            else {
                size_t vs = i;
                while (i < n && !std::isspace(static_cast<unsigned char>(s[i])) &&
                    s[i] != ')' && s[i] != '(') ++i;
                value = s.substr(vs, i - vs);
            }
            if (!key.empty() && !value.empty() && kv.find(key) == kv.end()) {
                kv[key] = value;
            }
        }
    }

} // anonymous namespace

struct DjVuBook::Internal {
    std::string book_path;
    std::string current_dir;
    OCFPackage package;
    std::vector<OCFRef> spine;
    std::string title;
    std::string author;
    std::string publisher;
    std::string date;
    std::string language;
    std::string version = "DJVU/2.0";

    // 仅按偏移随机读，不把整文件读进内存：峰值内存与书的大小解耦。
    bookutil::RandomAccessFile file;
    uint64_t file_size = 0;
    std::vector<DjVuPage> pages;
    std::vector<DjVuComponent> components;   // 共享组件（FORM:DJVI）
    std::vector<uint8_t> dirm_raw;           // DIRM 原始数据（如有）
    std::string dirm_default_id;             // 唯一共享组件时的 id
    // DIRM 页文件名（小写 id/name）→ 1 基页码；NAVM URL 形如 "#0001.djvu"
    // 或 "#cover.djvu" 时用于映射到页。
    std::map<std::string, int> page_name_to_no;

    // NAVM 文档书签（旧式大纲块）
    struct NavBookmark {
        std::string title, url;
        int count = 0, depth = 0, page = 0;
    };
    std::vector<uint8_t> navm_raw;           // NAVM 原始数据（如有）
    std::vector<NavBookmark> nav_entries;    // 解析后的书签（树前序序）

    // 页面图像缓存（PNG 或占位 BMP）
    struct PageImageEntry {
        std::vector<uint8_t> data;
        bool png = false;
        bool progressive = false;   // true = IW44 前 N 片预览，重取同页时补全
    };
    // 页面图像缓存：字节预算 + LRU（上限随全局内存预算缩放）
    mem::BoundedLruCache<int, std::shared_ptr<PageImageEntry>> img_cache{
        "djvu-image", mem::policy::kDjvuImage, IMG_CACHE_MAX_COUNT};
    // S2 第一步：分层缓存（自身上界，不参与总额度；条目淘汰只让下次重解一页）。
    // 掩码按页（与尺寸无关），颜色按 (页, 宽, 高, 预览位)。
    mutable mem::BoundedLruCache<int, std::shared_ptr<DjVuMaskLayers>> mask_layers{
        "djvu-mask", mem::policy::kDjvuLayers, 8};
    mutable mem::BoundedLruCache<long long, std::shared_ptr<DjVuColorLayers>> color_layers{
        "djvu-color", mem::policy::kDjvuLayers, 16};
    // 字数惰性统计（首次 get_total_words 计算后缓存）
    size_t total_words = 0;
    bool words_computed = false;

    // 并发契约（同 EPUBBook::m_zipMtx）：页缓存与解码组件状态可变，
    // UI/worker 并发访问同一实例时全程持锁；load 复用 clear()，故用递归锁。
    mutable std::recursive_mutex mtx;
    // load() 成功置位；clear() 复位（未 load 实例 format_info 返回空）。
    bool loaded = false;
    // 文档元数据块里确有非空字段（title 回退文件名不算元数据）。
    bool has_metadata = false;

    void clear() {
        loaded = false;
        has_metadata = false;
        book_path.clear();
        current_dir.clear();
        package = OCFPackage();
        spine.clear();
        title.clear();
        author.clear();
        publisher.clear();
        date.clear();
        language.clear();
        version = "DJVU/2.0";
        file.close();
        file_size = 0;
        pages.clear();
        components.clear();
        dirm_raw.clear();
        dirm_default_id.clear();
        page_name_to_no.clear();
        navm_raw.clear();
        nav_entries.clear();
        img_cache.clear();
        total_words = 0;
        words_computed = false;
    }

    // 入页缓存并返回其句柄：即便刚插入就被跨缓存预算淘汰，调用方也拿得到内容。
    std::shared_ptr<PageImageEntry> cache_touch(int idx, std::vector<uint8_t> data, bool png,
                                                bool progressive = false) {
        auto entry = std::make_shared<PageImageEntry>();
        entry->data = std::move(data);
        entry->png = png;
        entry->progressive = progressive;
        const std::size_t bytes = entry->data.size() + sizeof(PageImageEntry);
        img_cache.put(idx, entry, bytes);
        return entry;
    }
};

DjVuBook::DjVuBook() : impl(std::make_unique<Internal>()) {}

DjVuBook::~DjVuBook() = default;

// ==================== 安全读取工具 ====================

bool DjVuBook::in_bounds(uint64_t off, uint64_t len) const {
    return impl->file.range_ok(off, len);
}

// 按偏移取回一段到局部缓冲（越界/短读返回空）。整段读的用途：
// ① 一次解码内被多次引用的块（页 FORM、组件 FORM）；② 需要连续字节的 BZZ 解压入口。
std::vector<uint8_t> DjVuBook::read_range(uint64_t off, uint64_t len) const {
    return impl->file.read_vec(off, len);
}

uint16_t DjVuBook::read_be16(uint64_t off) const {
    uint8_t b[2] = { 0, 0 };
    if (!impl->file.read_at(off, b, sizeof(b))) return 0;
    return static_cast<uint16_t>((b[0] << 8) | b[1]);
}

uint32_t DjVuBook::read_be32(uint64_t off) const {
    uint8_t b[4] = { 0, 0, 0, 0 };
    if (!impl->file.read_at(off, b, sizeof(b))) return 0;
    return (uint32_t(b[0]) << 24) | (uint32_t(b[1]) << 16) |
        (uint32_t(b[2]) << 8) | uint32_t(b[3]);
}

std::string DjVuBook::read_str(uint64_t off, uint32_t len) const {
    if (len == 0 || !in_bounds(off, len)) return "";
    std::string out(len, '\0');
    if (!impl->file.read_at(off, &out[0], len)) return "";
    return out;
}

// 注：DjVu 的 z 结尾块（TXTz/ANTz/METz/NAVM 及 DIRM 尾部）均为 BZZ 压缩，
// 统一由 djc::bzz_decode 解压（见各 parse 函数）。

// ==================== 加载 ====================

bool DjVuBook::load(const bookio::Source& source) {
    if (!source.has_path()) {
        m_last_error = "DjVu 只支持路径来源";
        m_last_error_kind = LoadErrorKind::UnsupportedInMemory;
        return false;
    }
    const std::string& book_path = source.path();
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    clear();
    m_last_error.clear();
    m_last_error_kind = LoadErrorKind::None;
    if (book_path.empty()) return false;
    const std::string path8 = book_path;   // 入参即 UTF-8，内部统一 UTF-8 保存

    impl->book_path = path8;
    size_t last_slash = path8.find_last_of("/\\");
    impl->current_dir = (last_slash != std::string::npos)
        ? path8.substr(0, last_slash + 1) : "./";

    // 只打开文件句柄做随机读：IFF 索引在 load 期定位，图像/文本块在解码时按偏移取。
    // 进程驻留内存与书的大小解耦（DjVu 扫描书常见 14–37 MB，旧实现整本常驻）。
    // Win=宽路径 / POSIX=UTF-8 字节透传（窄构造按 ANSI 解释）。
    // RandomAccessFile 入参即 UTF-8（内部走 plat::fopen_utf8），与 path8 口径一致。
    if (!impl->file.open(path8)) {
        m_last_error = "无法打开文件（路径或权限问题）";
        m_last_error_kind = LoadErrorKind::NotFound;
        return false;
    }
    impl->file_size = impl->file.size();
    if (impl->file_size < 16) {
        impl->file.close();
        impl->file_size = 0;
        m_last_error = "文件过小或尺寸异常，不是有效的 DjVu";
        m_last_error_kind = LoadErrorKind::Corrupt;
        return false;
    }

    openstage::mark_unpacked();   // 解包段：文件句柄就绪（按需随机读），以下进入 IFF 索引解析
    if (!parse_buffer() || impl->pages.empty()) {
        impl->file.close();
        impl->file_size = 0;
        m_last_error = "不是有效的 DjVu 文件（IFF 头解析失败或没有页面）";
        m_last_error_kind = LoadErrorKind::Corrupt;
        return false;
    }
    apply_dirm_ids();
    build_package();
    impl->loaded = true;
    return true;
}

bool DjVuBook::parse_buffer() {
    uint64_t off = 0;
    // 可选的 AT&T 前缀
    if (read_str(0, 4) == "AT&T") {
        off = 4;
    }
    if (read_str(off, 4) != "FORM") return false;
    uint32_t form_size = read_be32(off + 4);
    std::string form_type = read_str(off + 8, 4);
    if (form_type != "DJVM" && form_type != "DJVU") return false;

    // FORM 声明大小覆盖的数据区（不含 form_type 自身 4 字节）
    uint64_t data_off = off + 12;
    uint64_t data_size = (form_size >= 4) ? form_size - 4 : 0;
    if (!in_bounds(data_off, data_size)) {
        // 声明大小超出文件：按实际可用范围解析（容错）
        if (data_off > impl->file_size) return false;
        data_size = impl->file_size - data_off;
    }

    impl->version = (form_type == "DJVM") ? "DJVM/2.0" : "DJVU/2.0";

    if (form_type == "DJVU") {
        return parse_page_form(data_off, data_size, 0);
    }
    return walk_form(data_off, data_size, form_type, 0);
}

// 遍历 DJVM 顶层：FORM:DJVU → 页面；FORM:DJVI → 共享组件；DIRM → 文档目录
bool DjVuBook::walk_form(uint64_t off, uint64_t size, const std::string& /*form_type*/, int depth) {
    if (depth > DJVU_MAX_DEPTH) return false;
    uint64_t end = off + size;
    uint64_t pos = off;

    while (pos + 8 <= end) {
        std::string id = read_str(pos, 4);
        uint32_t chunk_size = read_be32(pos + 4);
        uint64_t data_off = pos + 8;
        if (data_off + chunk_size > end) break;   // 截断块，停止

        if (id == "FORM") {
            if (chunk_size >= 4) {
                std::string sub_type = read_str(data_off, 4);
                uint64_t sub_off = data_off + 4;
                uint64_t sub_size = chunk_size - 4;
                if (sub_type == "DJVU") {
                    if (impl->pages.size() >= DJVU_MAX_PAGES) return false;
                    parse_page_form(sub_off, sub_size, depth + 1);
                }
                else if (sub_type == "DJVI") {
                    // 共享组件（通常含 Djbz 形状字典）
                    DjVuComponent comp;
                    comp.form_off = pos;
                    comp.data_off = sub_off;
                    comp.data_size = sub_size;
                    impl->components.push_back(std::move(comp));
                }
                // 其他 FORM（如 THUM 缩略图）忽略
            }
        }
        else if (id == "METa") {
            parse_metadata_chunk(data_off, chunk_size, false);
        }
        else if (id == "METz") {
            parse_metadata_chunk(data_off, chunk_size, true);
        }
        else if (id == "DIRM") {
            if (in_bounds(data_off, chunk_size)) {
                impl->dirm_raw = read_range(data_off, chunk_size);
            }
        }
        else if (id == "NAVM") {
            if (in_bounds(data_off, chunk_size)) {
                impl->navm_raw = read_range(data_off, chunk_size);
            }
        }
        // INFO/NAVM 等顶层块在页面/文档层面另行处理
        pos = data_off + chunk_size;
        if (chunk_size & 1) ++pos;   // IFF 偶数对齐
    }
    return true;
}

// 解析单页 FORM:DJVU
bool DjVuBook::parse_page_form(uint64_t off, uint64_t size, int depth) {
    if (depth > DJVU_MAX_DEPTH) return false;
    impl->pages.emplace_back();
    DjVuPage& page = impl->pages.back();
    page.form_off = off;
    page.form_size = size;

    uint64_t end = off + size;
    uint64_t pos = off;
    while (pos + 8 <= end) {
        std::string id = read_str(pos, 4);
        uint32_t chunk_size = read_be32(pos + 4);
        uint64_t data_off = pos + 8;
        if (data_off + chunk_size > end) break;
        if (djc::djv_debug_enabled() && djv_dbg_page(impl->pages.size()))
            fprintf(stderr, "  p%zu chunk '%s' len=%u\n",
                    impl->pages.size(), id.c_str(), chunk_size);

        if (id == "INFO") {
            parse_info_chunk(data_off, chunk_size);
        }
        else if (id == "TXTa") {
            if (djc::djv_debug_enabled() && djv_dbg_page(impl->pages.size()))
                fprintf(stderr, "  page#%zu TXTa len=%u\n", impl->pages.size(), chunk_size);
            page.text_chunks.push_back({ data_off, chunk_size, false });
            page.has_text_layer = true;
        }
        else if (id == "TXTz") {
            if (djc::djv_debug_enabled() && djv_dbg_page(impl->pages.size()))
                fprintf(stderr, "  page#%zu TXTz len=%u @%llu\n", impl->pages.size(),
                        chunk_size, (unsigned long long)data_off);
            page.text_chunks.push_back({ data_off, chunk_size, true });
            page.has_text_layer = true;
        }
        else if (id == "ANTa") {
            parse_annotation_chunk(data_off, chunk_size, false);
        }
        else if (id == "ANTz") {
            parse_annotation_chunk(data_off, chunk_size, true);
        }
        else if (id == "Sjbz") {
            page.has_image = true;
            page.sjbz.push_back({ data_off, chunk_size });
        }
        else if (id == "Smmr") {
            page.has_image = true;
            page.smmr.push_back({ data_off, chunk_size });
        }
        else if (id == "Djbz") {
            page.has_image = true;
            page.djbz.push_back({ data_off, chunk_size });
        }
        else if (id == "BG44" || id == "BG2K") {
            page.has_image = true;
            page.bg44.push_back({ data_off, chunk_size });
        }
        else if (id == "FG44" || id == "FG2K") {
            page.has_image = true;
            page.fg44.push_back({ data_off, chunk_size });
        }
        else if (id == "BGjp") {
            page.has_image = true;
            page.bgjp.push_back({ data_off, chunk_size });
        }
        else if (id == "FGjp") {
            page.has_image = true;
            page.fgjp.push_back({ data_off, chunk_size });
        }
        else if (id == "FGbz") {
            page.has_image = true;
            page.fgbz.push_back({ data_off, chunk_size });
        }
        else if (id == "INCL") {
            std::string ref = read_str(data_off, chunk_size);
            // 去除结尾 NUL 与空白
            while (!ref.empty() && (ref.back() == '\0' || ref.back() == ' ')) ref.pop_back();
            if (!ref.empty()) page.incl_ids.push_back(ref);
        }
        else if (id == "FORM") {
            // 页内嵌套 FORM（少见），忽略内容
        }
        // 其他块（TH44 等）忽略

        pos = data_off + chunk_size;
        if (chunk_size & 1) ++pos;
    }

    // 无尺寸信息时给默认值，避免渲染除零
    if (page.width == 0) page.width = 850;
    if (page.height == 0) page.height = 1100;
    if (page.dpi == 0) page.dpi = 300;
    return true;
}

void DjVuBook::parse_info_chunk(uint64_t off, uint32_t size) {
    if (size < 8 || impl->pages.empty()) return;
    DjVuPage& page = impl->pages.back();
    // DjVuLibre DjVuInfo::decode 布局：
    //   width u16 @0, height u16 @2, version u8 @4（可选扩展 u8 @5）,
    //   dpi u16 @6（0xFFFF 表示缺省）, gamma u8 @8, flags u8 @9。
    // 旧实现从 @4 读 dpi、@6 读 version、@7 读 flags，整体错位（rotation 实为 dpi 高位）。
    if (!in_bounds(off, (std::min)(size, 10u))) return;
    uint8_t b[10] = { 0 };
    if (!impl->file.read_at(off, b, (std::min)(size, 10u))) return;
    page.width = read_be16(off);
    page.height = read_be16(off + 2);
    page.dpi = 300;
    page.version_byte = b[4];
    if (size >= 6 && b[5] != 0xFF) page.version_byte = (b[5] << 8) | b[4];
    if (size >= 8 && b[7] != 0xFF) {
        const uint32_t dpi = (uint32_t(b[7]) << 8) | b[6];
        if (dpi >= 25 && dpi <= 6000) page.dpi = dpi;
    }
    uint8_t flags = 0;
    if (size >= 10) flags = b[9];
    // orientation：flags 低 3 位按 DjVuLibre 映射（6→1, 2→2, 5→3，其余 0）。
    const uint8_t bits = flags & 0x7;
    page.info_flags = flags;
    page.orientation = (bits == 6) ? 1 : (bits == 2) ? 2 : (bits == 5) ? 3 : 0;
}

// DIRM：文档目录（bundled 文档记录各组件的 id/name/类型/偏移）
// 依据 DIRM 为共享组件分配 id/name
// 匹配策略：bundled 文档按 FORM 偏移精确匹配；余者按顺序对齐；无 DIRM 时跳过。
void DjVuBook::apply_dirm_ids() {
    const std::vector<uint8_t>& raw = impl->dirm_raw;
    if (raw.size() < 3) return;
    try {
        size_t pos = 0;
        unsigned ver = raw[pos++];
        bool bundled = (ver & 0x80) != 0;
        ver &= 0x7f;
        if (ver > 1) return;   // 未知目录版本
        unsigned files = (unsigned(raw[pos]) << 8) | raw[pos + 1];
        pos += 2;
        std::vector<uint32_t> offs(files, 0);
        if (bundled) {
            for (unsigned i = 0; i < files; ++i) {
                if (pos + 4 > raw.size()) throw djc::DjVuCodecError{ "bad DIRM offsets" };
                offs[i] = (uint32_t(raw[pos]) << 24) | (uint32_t(raw[pos + 1]) << 16) |
                          (uint32_t(raw[pos + 2]) << 8) | raw[pos + 3];
                pos += 4;
                if (ver == 0) {
                    // 旧版 DIRM 每个 offset 后跟 3 字节内联 size24；用公共有界推进
                    // 保证 pos 不越过 raw.size()（否则下面的 size_t 减法会下溢成
                    // 接近 SIZE_MAX 的长度交给 bzz_decode，造成越界读）。
                    if (!bookutil::checked_advance(pos, 3, raw.size()))
                        throw djc::DjVuCodecError{ "bad DIRM inline sizes" };
                }
            }
        }
        // 余下内容经 BZZ：sizes（ver>0）、flags、名称块
        if (pos > raw.size()) throw djc::DjVuCodecError{ "bad DIRM BZZ offset" };
        std::vector<uint8_t> dec = djc::bzz_decode(raw.data() + pos, raw.size() - pos);
        size_t dp = 0;
        std::vector<unsigned> sizes(files, 0);
        std::vector<unsigned> flags(files, 0);
        if (ver > 0) {
            for (unsigned i = 0; i < files; ++i) {
                if (dp + 3 > dec.size()) throw djc::DjVuCodecError{ "bad DIRM sizes" };
                sizes[i] = (unsigned(dec[dp]) << 16) | (unsigned(dec[dp+1]) << 8) | dec[dp+2];
                dp += 3;
            }
        }
        for (unsigned i = 0; i < files; ++i) {
            if (dp + 1 > dec.size()) throw djc::DjVuCodecError{ "bad DIRM flags" };
            flags[i] = dec[dp++];
        }
        if (ver == 0) {
            for (unsigned i = 0; i < files; ++i) {
                unsigned f0 = flags[i];
                unsigned f1 = (f0 & 0x1) ? 1u : 0u;   // IS_PAGE_0 → PAGE
                if (f0 & 0x2) f1 |= 0x80;             // HAS_NAME_0
                if (f0 & 0x4) f1 |= 0x40;             // HAS_TITLE_0
                flags[i] = f1;
            }
        }
        // 名称块：\0 分隔的 id[/name[/title]]
        std::vector<std::string> ids(files), names(files);
        auto read_cstr = [&](std::string& dst) {
            size_t e = dp;
            while (e < dec.size() && dec[e] != 0) ++e;
            dst.assign(reinterpret_cast<const char*>(dec.data()) + dp, e - dp);
            dp = e < dec.size() ? e + 1 : dec.size();
        };
        for (unsigned i = 0; i < files; ++i) {
            read_cstr(ids[i]);
            if (flags[i] & 0x80) read_cstr(names[i]);
            else names[i] = ids[i];
            if (flags[i] & 0x40) {   // title：读取后丢弃
                std::string t;
                read_cstr(t);
            }
        }
        // 类型 0(INCLUDE)/3(SHARED_ANNO) 视为共享组件条目
        std::vector<size_t> entry_of_component;   // 与 components 对齐
        entry_of_component.assign(impl->components.size(), SIZE_MAX);
        std::vector<bool> entry_used;
        std::vector<size_t> entries;              // 共享组件类条目索引
        for (unsigned i = 0; i < files; ++i) {
            unsigned type = flags[i] & 0x3f;
            if (type == 0 || type == 3) entries.push_back(i);
        }
        if (djc::djv_debug_enabled()) {
            fprintf(stderr, "DIRM: files=%zu components=%zu entries=%zu\n",
                    (size_t)files, impl->components.size(), entries.size());
            for (unsigned i = 0; i < files && i < 12; ++i)
                fprintf(stderr, "  entry[%u]: flags=0x%02x off=%u id='%s'\n",
                        i, flags[i], offs[i], ids[i].c_str());
            for (size_t ci = 0; ci < impl->components.size() && ci < 5; ++ci)
                fprintf(stderr, "  comp[%zu]: form_off=%llu\n",
                        ci, (unsigned long long)impl->components[ci].form_off);
        }
        entry_used.assign(entries.size(), false);
        // 1) 偏移精确匹配
        if (bundled) {
            for (size_t ci = 0; ci < impl->components.size(); ++ci) {
                for (size_t ei = 0; ei < entries.size(); ++ei) {
                    if (entry_used[ei]) continue;
                    if (offs[entries[ei]] != 0 &&
                        offs[entries[ei]] == impl->components[ci].form_off) {
                        entry_of_component[ci] = entries[ei];
                        entry_used[ei] = true;
                        break;
                    }
                }
            }
        }
        // 2) 顺序对齐剩余项
        size_t ei = 0;
        for (size_t ci = 0; ci < impl->components.size(); ++ci) {
            if (entry_of_component[ci] != SIZE_MAX) continue;
            while (ei < entries.size() && entry_used[ei]) ++ei;
            if (ei >= entries.size()) break;
            entry_of_component[ci] = entries[ei];
            entry_used[ei] = true;
        }
        for (size_t ci = 0; ci < impl->components.size(); ++ci) {
            if (entry_of_component[ci] == SIZE_MAX) continue;
            unsigned e = unsigned(entry_of_component[ci]);   // 直接是文件索引
            impl->components[ci].id = ids[e];
            impl->components[ci].name = names[e];
            impl->components[ci].type = int(flags[e] & 0x3f);
        }

        // 页条目（type=PAGE=1）按文件顺序对应 pages[]（INCLUDE/THUMBS 不占页序）。
        // NAVM 的 URL 常引用原始文件名（如 "#0001.djvu"、"#cover.djvu"），
        // 用 id/name → 页码映射还原书签目标。
        {
            auto lower = [](std::string s) {
                for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
                return s;
            };
            size_t page_no = 0;
            for (unsigned i = 0; i < files && page_no < impl->pages.size(); ++i) {
                if ((flags[i] & 0x3f) != 1) continue;
                DjVuPage& pg = impl->pages[page_no];
                pg.id = ids[i];
                pg.name = names[i];
                ++page_no;
                if (!pg.name.empty()) impl->page_name_to_no[lower(pg.name)] = int(page_no);
                if (!pg.id.empty()) impl->page_name_to_no[lower(pg.id)] = int(page_no);
            }
        }
    } catch (...) {
        fprintf(stderr, "DIRM parse error\n");
    }
    //if (getenv("DJVU_DEBUG")) {
    //    fprintf(stderr, "components: %zu\n", impl->components.size());
    //    for (auto& c : impl->components)
    //        fprintf(stderr, "  comp id=%s name=%s form_off=%llu\n",
    //                c.id.c_str(), c.name.c_str(), (unsigned long long)c.form_off);
    //}
}

// ==================== NAVM 文档书签 ====================

// NAVM：BZZ 压缩的书签树（参考 DjVmNav::decode）。
// 每个书签：子节点数(低字节+高字节共 2 字节)、标题长度(2 字节)+标题、URL 长度(3 字节)+URL；
// 全部书签以树前序形式平铺，count 描述层级。URL 形如 "#N"（页码，1 基）。
void DjVuBook::parse_navm() {
    const std::vector<uint8_t>& raw = impl->navm_raw;
    if (raw.size() < 2 || !impl->nav_entries.empty()) return;
    try {
        std::vector<uint8_t> dec = djc::bzz_decode(raw.data(), raw.size());
        if (djc::djv_debug_enabled())
            fprintf(stderr, "[NAVM] raw=%zu dec=%zu\n", raw.size(), dec.size());
        size_t p = 0;
        auto rd8 = [&](int& v) {
            if (p >= dec.size()) return false;
            v = dec[p++];
            return true;
        };
        auto rd16 = [&](int& v) {
            if (p + 2 > dec.size()) return false;
            v = (dec[p] << 8) | dec[p + 1];
            p += 2;
            return true;
        };
        auto rd24 = [&](int& v) {
            if (p + 3 > dec.size()) return false;
            v = (dec[p] << 16) | (dec[p + 1] << 8) | dec[p + 2];
            p += 3;
            return true;
        };
        auto rdstr = [&](int len, std::string& s) {
            if (len < 0 || p + (size_t)len > dec.size()) return false;
            s.assign(reinterpret_cast<const char*>(dec.data()) + p, (size_t)len);
            p += (size_t)len;
            return true;
        };
        auto lower = [](std::string s) {
            for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
            return s;
        };
        auto ends_ci = [](const std::string& s, const char* suf) {
            const size_t n = std::strlen(suf);
            if (s.size() < n) return false;
            for (size_t i = 0; i < n; ++i) {
                char a = s[s.size() - n + i], b = suf[i];
                if (std::tolower(static_cast<unsigned char>(a)) !=
                    std::tolower(static_cast<unsigned char>(b))) return false;
            }
            return true;
        };
        auto resolve_page = [&](const std::string& url) -> int {
            size_t h = url.rfind('#');
            std::string ref = (h == std::string::npos) ? url : url.substr(h + 1);
            if (ref.compare(0, 5, "page=") == 0) ref = ref.substr(5);
            std::string stem = ref;
            if (ends_ci(stem, ".djvu")) stem.resize(stem.size() - 5);
            else if (ends_ci(stem, ".djv")) stem.resize(stem.size() - 4);
            if (!stem.empty() && stem.find_first_not_of("0123456789") == std::string::npos)
                return std::atoi(stem.c_str());
            auto it = impl->page_name_to_no.find(lower(ref));
            if (it == impl->page_name_to_no.end())
                it = impl->page_name_to_no.find(lower(stem));
            return it == impl->page_name_to_no.end() ? 0 : it->second;
        };
        int n = 0;
        if (!rd16(n) || n <= 0 || n > 100000) {
            if (djc::djv_debug_enabled())
                fprintf(stderr, "[NAVM] bad count n=%d at p=%zu\n", n, p);
            return;
        }
        std::vector<int> quota;          // 每层剩余配额（顶层为 n）
        quota.push_back(n);
        for (int i = 0; i < n; ++i) {
            while (!quota.empty() && quota.back() == 0) {
                // 子层配额归零说明该子树已读完；父层配额在读取子层节点时
                // 已逐项扣减，此处不能再扣，否则会提前清空父层配额并误判层级。
                quota.pop_back();
            }
            if (quota.empty()) break;    // 配额耗尽（数据不一致，截断）
            Internal::NavBookmark bm;
            bm.depth = (int)quota.size() - 1;
            int lo = 0, hi = 0, tl = 0, ul = 0;
            if (!rd8(lo) || !rd8(hi) || !rd16(tl) || !rdstr(tl, bm.title) ||
                !rd24(ul) || !rdstr(ul, bm.url))
                break;
            bm.count = (hi << 8) + lo;
            if (djc::djv_debug_enabled() && impl->nav_entries.size() < 8)
                fprintf(stderr, "[NAVM] bm#%zu depth=%d count=%d title='%s' url='%s'\n",
                        impl->nav_entries.size(), bm.depth, bm.count,
                        bm.title.c_str(), bm.url.c_str());
            quota.back() -= 1;
            quota.push_back(bm.count);   // 子层配额
            // URL 形态：#N（经典）、#0001.djvu / #cover.djvu（djvused 导出名）、
            // file.djvu#12、page=12。解析失败（如无 DIRM 的弱命名）则丢弃该条目。
            bm.page = resolve_page(bm.url);
            if (bm.page > 0 && bm.page <= (int)impl->pages.size())
                impl->nav_entries.push_back(std::move(bm));
        }
        if (djc::djv_debug_enabled())
            fprintf(stderr, "[NAVM] kept=%zu pages=%zu\n",
                    impl->nav_entries.size(), impl->pages.size());
    } catch (...) {
        fprintf(stderr, "NAVM parse error\n");
    }
}

// ==================== 文本/注释/元数据 ====================

// TXTa/TXTz：uint32 文本长度 + UTF-8 文本 + 二进制结构（忽略结构部分）
void DjVuBook::parse_text_chunk(size_t page_index, uint64_t off, uint32_t size, bool compressed) {
    if (page_index >= impl->pages.size()) return;

    std::vector<uint8_t> buf;
    const uint8_t* data = nullptr;
    size_t data_len = 0;

    if (compressed) {
        // DjVu 规范：z 结尾块用 BZZ 压缩（非 zlib）
        std::vector<uint8_t> raw = read_range(off, size);
        if (raw.empty()) return;
        try {
            buf = djc::bzz_decode(raw.data(), raw.size());
        } catch (const std::exception&) {
            return;
        }
        data = buf.data();
        data_len = buf.size();
    }
    else {
        if (!in_bounds(off, size)) return;
        buf = read_range(off, size);
        if (buf.empty()) return;
        data = buf.data();
        data_len = buf.size();
    }

    if (data_len < 3) return;
    // TXT 帧定：3 字节大端文本长度（与参考 DjVuTXT::decode 一致）
    uint32_t text_len = (uint32_t(data[0]) << 16) | (uint32_t(data[1]) << 8) |
        uint32_t(data[2]);
    if (text_len == 0 || uint64_t(3) + text_len > data_len) return;

    std::string text(reinterpret_cast<const char*>(data + 3), text_len);
    // 文本层以 \n 分隔行、\t 分隔词；规范化为可读文本
    std::string cleaned;
    cleaned.reserve(text.size());
    for (char c : text) {
        if (c == '\t') cleaned += ' ';
        else if (c == '\r') continue;
        else cleaned += c;
    }
    DjVuPage& page = impl->pages[page_index];
    if (!page.text.empty()) page.text += "\n";
    page.text += cleaned;
    page.has_text_layer = true;

    // ---- TXT 区域树（词/行坐标，分层渲染与后续划选的基础） ----
    if (!page.has_text_zones) {
        size_t zpos = size_t(3) + text_len;
        if (zpos < data_len && data[zpos] == 1 /*Zone::version*/) {
            ++zpos;
            std::vector<DjVuTextLine> lines;
            int budget = 50000;
            size_t p = zpos;
            TxtZoneGeom root_geom{};
            bool ok = txt_parse_zone(data, data_len, p, nullptr, nullptr, 0,
                                     text, lines, -1, budget, root_geom);
            if (djc::djv_debug_enabled())
                fprintf(stderr, "  TXTz zones: page#%zu text_len=%u ok=%s lines=%zu root=\n            %dx%d @(%d,%d) firstline=(%d,%d,%d,%d)\n",
                        page_index + 1, text_len, ok ? "y" : "n", lines.size(),
                        root_geom.w, root_geom.h, root_geom.x, root_geom.y,
                        lines.empty() ? 0 : lines[0].x, lines.empty() ? 0 : lines[0].y,
                        lines.empty() ? 0 : lines[0].w, lines.empty() ? 0 : lines[0].h);
            if (ok && !lines.empty()) {
                page.lines = std::move(lines);
                page.has_text_zones = true;
                page.text_zone_w = root_geom.w;    // 百分比基准 = 区域根尺寸
                page.text_zone_h = root_geom.h;
            }
        } else if (djc::djv_debug_enabled()) {
            fprintf(stderr, "  TXTz zones: page#%zu text_len=%u no-version-byte (zpos=%zu/%zu)\n",
                    impl->pages.size(), text_len, zpos, data_len);
        }
    }
}

// 惰性文本层：首次消费某页文本（渲染/划选/查找）时解压该页 TXT 块。
// 调用方需持 impl->mtx（get_string/get_page_text_lines/find_text 均持锁）。
void DjVuBook::ensure_page_text(size_t page_index) const {
    if (page_index >= impl->pages.size()) return;
    DjVuPage& page = impl->pages[page_index];
    if (page.text_chunks.empty()) return;
    auto chunks = std::move(page.text_chunks);
    page.text_chunks.clear();
    for (const auto& c : chunks)
        const_cast<DjVuBook*>(this)->parse_text_chunk(page_index, c.off, c.size, c.compressed);
}

void DjVuBook::parse_annotation_chunk(uint64_t off, uint32_t size, bool compressed) {
    std::vector<uint8_t> buf;
    const uint8_t* data = nullptr;
    size_t data_len = 0;
    if (compressed) {
        std::vector<uint8_t> raw = read_range(off, size);
        if (raw.empty()) return;
        try {
            buf = djc::bzz_decode(raw.data(), raw.size());
        } catch (const std::exception&) {
            return;
        }
        data = buf.data();
        data_len = buf.size();
    }
    else {
        if (!in_bounds(off, size)) return;
        buf = read_range(off, size);
        if (buf.empty()) return;
        data = buf.data();
        data_len = buf.size();
    }
    std::string ant(reinterpret_cast<const char*>(data), data_len);
    // 注释中可能内嵌 (metadata ...)
    extract_metadata(ant);
}

void DjVuBook::parse_metadata_chunk(uint64_t off, uint32_t size, bool compressed) {
    std::vector<uint8_t> buf;
    const uint8_t* data = nullptr;
    size_t data_len = 0;
    if (compressed) {
        std::vector<uint8_t> raw = read_range(off, size);
        if (raw.empty()) return;
        try {
            buf = djc::bzz_decode(raw.data(), raw.size());
        } catch (const std::exception&) {
            return;
        }
        data = buf.data();
        data_len = buf.size();
    }
    else {
        if (!in_bounds(off, size)) return;
        buf = read_range(off, size);
        if (buf.empty()) return;
        data = buf.data();
        data_len = buf.size();
    }
    std::string meta(reinterpret_cast<const char*>(data), data_len);
    extract_metadata(meta);
}

void DjVuBook::extract_metadata(const std::string& sexpr) {
    std::map<std::string, std::string> kv;
    sexpr_collect(sexpr, kv);
    auto pick = [&](const char* key, std::string& dst) {
        auto it = kv.find(key);
        if (it != kv.end() && dst.empty()) dst = it->second;
    };
    pick("title", impl->title);
    pick("author", impl->author);
    pick("publisher", impl->publisher);
    pick("date", impl->date);
    pick("language", impl->language);
    // 部分文件使用 dublin core 风格键名
    pick("dc:title", impl->title);
    pick("dc:creator", impl->author);
    if (!impl->title.empty() || !impl->author.empty() || !impl->publisher.empty() ||
        !impl->date.empty() || !impl->language.empty())
        impl->has_metadata = true;
}

// ==================== 共享字典解析 ====================

std::shared_ptr<djc::JB2Content> DjVuBook::resolve_shared_dict(size_t page_index) const {
    const DjVuPage& page = impl->pages[page_index];
    // 1) 页面内 Djbz 优先
    if (!page.djbz.empty()) {
        try {
            auto dict = std::make_shared<djc::JB2Content>();
            const ChunkRef& c = page.djbz[0];
            if (in_bounds(c.off, c.len)) {
                std::vector<uint8_t> raw = read_range(c.off, c.len);
                if (raw.empty()) return nullptr;
                djc::jb2_decode_dict(raw.data(), raw.size(), *dict);
                return dict;
            }
        } catch (...) {
            return nullptr;
        }
        return nullptr;
    }
    // 2) INCL 引用的共享组件
    //if (getenv("DJVU_DEBUG")) {
    //    fprintf(stderr, "page %zu incl refs: %zu, comps: %zu\n",
    //            page_index + 1, page.incl_ids.size(), impl->components.size());
    //    for (auto& ref : page.incl_ids)
    //        fprintf(stderr, "  ref=%s\n", ref.c_str());
    //}
    for (const std::string& ref : page.incl_ids) {
        for (auto& comp : impl->components) {
            if (djc::djv_debug_enabled())
                fprintf(stderr, "  incl ref='%s' vs comp id='%s' name='%s'\n",
                        ref.c_str(), comp.id.c_str(), comp.name.c_str());
            if (comp.id != ref && comp.name != ref) continue;
            if (!comp.tried) {
                comp.tried = true;
                try {
                    auto dict = std::make_shared<djc::JB2Content>();
                    decode_component_dict(comp, *dict);
                    comp.dict = dict;
                } catch (...) {
                    comp.dict.reset();
                }
            }
            return comp.dict;
        }
    }
    // 3) 容错：全文档仅一个组件且页面确实引用了它
    if (impl->components.size() == 1) {
        auto& comp = impl->components[0];
        if (!comp.tried) {
            comp.tried = true;
            try {
                auto dict = std::make_shared<djc::JB2Content>();
                decode_component_dict(comp, *dict);
                comp.dict = dict;
            } catch (...) {
                comp.dict.reset();
            }
        }
        return comp.dict;
    }
    return nullptr;
}

// 遍历组件 FORM 数据区，解码其中的 Djbz
void DjVuBook::decode_component_dict(const DjVuComponent& comp,
                                     djc::JB2Content& dict) const {
    // 组件 FORM 整段读一次：字典块通常紧随其它块，逐块 seek 不如整段读，
    // 且解码要的是连续字节（局部缓冲生命周期 = 本次解码）。
    if (!(comp.data_size > 0 && comp.data_size <= DJVU_MAX_INFLATE)) {
        throw djc::DjVuCodecError{ "component size out of range" };
    }
    std::vector<uint8_t> form = read_range(comp.data_off, comp.data_size);
    if (form.size() != comp.data_size) throw djc::DjVuCodecError{ "component read failed" };
    uint64_t end = form.size();
    uint64_t pos = 0;
    while (pos + 8 <= end) {
        std::string id(reinterpret_cast<const char*>(form.data() + pos), 4);
        uint32_t chunk_size = (uint32_t(form[pos + 4]) << 24) | (uint32_t(form[pos + 5]) << 16) |
                              (uint32_t(form[pos + 6]) << 8) | uint32_t(form[pos + 7]);
        uint64_t data_off = pos + 8;
        if (data_off + chunk_size > end) break;
        if (id == "Djbz") {
            djc::jb2_decode_dict(form.data() + data_off, chunk_size, dict);
            return;
        }
        pos = data_off + chunk_size;
        if (chunk_size & 1) ++pos;
    }
    throw djc::DjVuCodecError{ "component has no Djbz" };
}

// ==================== OCF 包构建 ====================

std::string DjVuBook::utf8_preview(const std::string& text, size_t max_chars) {
    // 按 UTF-8 字符边界截取，避免截断多字节字符
    size_t chars = 0, bytes = 0;
    while (bytes < text.size() && chars < max_chars) {
        unsigned char c = static_cast<unsigned char>(text[bytes]);
        size_t len = 1;
        if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        if (bytes + len > text.size()) break;
        bytes += len;
        ++chars;
    }
    std::string out = text.substr(0, bytes);
    // 压缩空白
    std::string compact;
    bool sp = false;
    for (char c : out) {
        if (c == '\n' || c == '\r' || c == '\t' || c == ' ') {
            if (!sp && !compact.empty()) { compact += ' '; sp = true; }
        }
        else { compact += c; sp = false; }
    }
    if (!compact.empty() && compact.back() == ' ') compact.pop_back();
    if (chars >= max_chars) compact += "â¦";   // U+2026，不要三个 ASCII 点
    return compact;
}

void DjVuBook::build_package() {
    impl->package = OCFPackage();
    impl->spine.clear();

    // 标题回退：文件名
    if (impl->title.empty()) {
        std::string name = impl->book_path;
        size_t slash = name.find_last_of("/\\");
        if (slash != std::string::npos) name = name.substr(slash + 1);
        size_t dot = name.find_last_of('.');
        if (dot != std::string::npos) name = name.substr(0, dot);
        impl->title = name;
    }

    impl->package.version = impl->version;
    impl->package.rootfile = impl->book_path;
    impl->package.opf_dir = impl->current_dir;

    OCFItem main_item;
    main_item.id = "djvu_main";
    size_t slash = impl->book_path.find_last_of("/\\");
    main_item.href = (slash != std::string::npos)
        ? impl->book_path.substr(slash + 1) : impl->book_path;
    main_item.media_type = "image/vnd.djvu";
    impl->package.manifest.push_back(main_item);

    impl->package.meta["dc:title"] = impl->title;
    impl->package.meta["dc:creator"] = impl->author;
    impl->package.meta["dc:publisher"] = impl->publisher;
    impl->package.meta["dc:date"] = impl->date;
    impl->package.meta["dc:language"] = impl->language;

    for (size_t i = 0; i < impl->pages.size(); ++i) {
        std::string id = "page_" + std::to_string(i + 1);
        std::string href = "#page=" + std::to_string(i + 1);

        OCFItem page_item;
        page_item.id = id;
        page_item.href = href;
        page_item.media_type = "image/vnd.djvu";
        impl->package.manifest.push_back(page_item);

        OCFRef ref;
        ref.idref = id;
        ref.href = href;
        ref.linear = "yes";
        impl->spine.push_back(ref);
        impl->package.spine.push_back(ref);

    }

    // 目录：优先 NAVM 文档大纲（真实标题与层级），否则按页生成扁平目录
    parse_navm();
    if (!impl->nav_entries.empty()) {
        for (const auto& bm : impl->nav_entries) {
            OCFNavPoint nav;
            nav.label = bookutil::normalize_toc_label(bm.title);
            nav.href = "#page=" + std::to_string(bm.page);
            nav.order = bm.depth;
            impl->package.toc.push_back(nav);
        }
    } else {
        // 逐页索引回退。文本层惰性解码：仅小文档解出首段做标题预览，
        // 大部头直接 "Page N"——否则 load 要解压全部 TXTz（千页级 ~1s）。
        const bool want_preview = impl->pages.size() <= 64;
        for (size_t i = 0; i < impl->pages.size(); ++i) {
            if (want_preview) ensure_page_text(i);
            OCFNavPoint nav;
            nav.label = "Page " + std::to_string(i + 1);
            if (!impl->pages[i].text.empty()) {
                std::string preview = utf8_preview(impl->pages[i].text, 50);
                if (!preview.empty()) nav.label = preview;
            }
            nav.href = "#page=" + std::to_string(i + 1);
            nav.order = 0;
            impl->package.toc.push_back(nav);
        }
    }
    impl->package.toc_path = "#toc";
    // B3：NAVM 大纲/逐页回退均在 spine 就绪后构建。
    booktoc::resolve_targets(impl->package.toc, impl->package.spine);
}

// ==================== 页面渲染 ====================

std::string DjVuBook::escape_html(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (char c : in) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out += c;
        }
    }
    return out;
}

std::string DjVuBook::render_page_html(size_t page_index) const {
    ensure_page_text(page_index);
    const DjVuPage& page = impl->pages[page_index];
    std::ostringstream html;
    // 图像页 body 不设 max-width/margin：版心由宿主给页族书全宽（pagedSingleFull），
    // img max-width:100% 满幅显示（旧 48em 限宽把扫描页压到 768px，观感小而糊）。
    // 纯文本页走 .djvu-textpage 内层限宽保持行可读性。
    html << "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
         << "<style>body{margin:0;}"
         << ".djvu-textpage{max-width:48em;margin:0 auto;}"
         << ".djvu-note{color:#999;font-size:0.85em;margin-top:0.8em;}"
         << "img.djvu-page{max-width:100%;height:auto;display:block;}"
         << "img.djvu-placeholder{max-width:100%;height:auto;display:block;border:1px solid #ddd;}"
         << ".djvu-page-wrap{position:relative;}"
         << ".djvu-text span{position:absolute;color:transparent;}"
         << "</style></head><body>";

    if (page.has_image_chunks()) {
        // 扫描页：分层渲染 —— 图像层（视觉）+ 透明文字层（TXT 区域定位，供后续划选/复制）
        html << "<div class=\"djvu-page-wrap\">";
        html << "<img class=\"djvu-page\" src=\"#page=" << (page_index + 1)
             << "\" alt=\"DjVu page " << (page_index + 1) << "\">";
        if (page.has_text_zones && !page.lines.empty()) {
            // 百分比基准：区域根尺寸（TXT 坐标空间），回退 INFO 尺寸
            const double W = page.text_zone_w > 0 ? page.text_zone_w : page.width;
            const double H = page.text_zone_h > 0 ? page.text_zone_h : page.height;
            // TXT 区域为左下原点（y 向上），HTML 为左上原点：top = (H - (y+h)) / H
            auto pct_x = [&](double v) {
                double r = v * 100.0 / W;
                if (r < 0) r = 0;
                if (r > 100) r = 100;
                return r;
            };
            auto pct_y = [&](double y, double hh) {
                double r = (H - y - hh) * 100.0 / H;
                if (r < 0) r = 0;
                if (r > 100) r = 100;
                return r;
            };
            // 高度是相对包含块高度的百分比，不能和 left/width 共用 x 轴基准。
            auto pct_h = [&](double hh) {
                double r = hh * 100.0 / H;
                if (r < 0) r = 0;
                if (r > 100) r = 100;
                return r;
            };
            char buf[192];
            unsigned span_idx = 0;
            html << "<div class=\"djvu-text\">";
            for (const auto& line : page.lines) {
                if (!line.words.empty()) {
                    for (const auto& wd : line.words) {
                        if (wd.text.empty()) continue;
                        snprintf(buf, sizeof(buf),
                                 "<span id=\"dj%ui%u\" style=\"left:%.2f%%;top:%.2f%%;width:%.2f%%;height:%.2f%%;\">",
                                 (unsigned)(page_index + 1), span_idx++,
                                 pct_x(wd.x), pct_y(wd.y, wd.h), pct_x(wd.w), pct_h(wd.h));
                        html << buf << escape_html(wd.text) << "</span>";
                    }
                } else if (!line.text.empty()) {
                    snprintf(buf, sizeof(buf),
                             "<span id=\"dj%ui%u\" style=\"left:%.2f%%;top:%.2f%%;width:%.2f%%;height:%.2f%%;\">",
                             (unsigned)(page_index + 1), span_idx++,
                             pct_x(line.x), pct_y(line.y, line.h), pct_x(line.w), pct_h(line.h));
                    html << buf << escape_html(line.text) << "</span>";
                }
            }
            html << "</div>";
        } else if (!page.text.empty()) {
            html << "<div class=\"djvu-note\">此页含可提取文本层"
                    "（已用于目录与书签预览）。</div>";
        }
        html << "</div>";
    }
    else if (!page.text.empty()) {
        // 纯文本页：按空行分段，行内换行保留；内层 48em 限宽保行可读性。
        html << "<div class=\"djvu-textpage\">";
        std::istringstream ss(page.text);
        std::string line, para;
        auto flush_para = [&]() {
            if (!para.empty()) {
                html << "<p>" << escape_html(para) << "</p>";
                para.clear();
            }
        };
        while (std::getline(ss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            size_t b = line.find_first_not_of(" \t");
            size_t e = line.find_last_not_of(" \t");
            if (b == std::string::npos) {
                flush_para();
            }
            else {
                if (!para.empty()) para += "\n";
                para += line.substr(b, e - b + 1);
            }
        }
        flush_para();
        html << "</div>";
    }
    else {
        html << "<img class=\"djvu-placeholder\" src=\"#page=" << (page_index + 1)
             << "\" alt=\"DjVu page " << (page_index + 1) << "\">";
        html << "<div class=\"djvu-note\">此页不含可解码的图像数据。</div>";
    }
    html << "</body></html>";
    return html.str();
}

// 解码并合成页面 → PNG 字节（行序与缩放由 DjVuCodec 处理）
std::vector<uint8_t> DjVuBook::render_page_png(size_t page_index, int iw44_slices) const {
    int w = 0, h = 0;
    std::vector<uint8_t> rgba = render_page_rgba(page_index, -1, iw44_slices, w, h);
    return djc::rgba_to_png(rgba, w, h, DJVU_PNG_MAX_DIM);
}

// 解码并合成页面 → RGBA 像素面（page_rgba 直通路径；合成之后不再编码）
std::vector<uint8_t> DjVuBook::render_page_rgba(size_t page_index, int target_long_side,
                                                int iw44_slices, int& out_w, int& out_h) const {
    const auto t_start = std::chrono::steady_clock::now();
    const DjVuPage& page = impl->pages[page_index];
    int w = int(page.width), h = int(page.height);
    out_w = 0;
    out_h = 0;
    if (w <= 0 || h <= 0 || w > DJVU_RENDER_MAX_DIM || h > DJVU_RENDER_MAX_DIM ||
        uint64_t(w) * h > DJVU_RENDER_MAX_PIXELS)
        throw djc::DjVuCodecError{ "page size out of range" };
    // 直接按输出尺寸合成：最终 PNG 限制在 DJVU_PNG_MAX_DIM 内。
    // 避免“大尺寸合成→再缩到 1600px”的中间内存与时间开销
    //（背景/前景/JB2 掩码均已支持按比例采样与形状缩放）
    // 渐进预览（iw44_slices>=0）走半分辨率：PNG 编码按像素数线性下降，
    // 首显瓶颈在编码而非解码；补全时仍按全分辨率输出。
    constexpr int kPreviewMax = 1200;
    int kOutMax = (iw44_slices >= 0) ? kPreviewMax : DJVU_PNG_MAX_DIM;
    // 调用方给了显示尺寸就按它解（只缩不放：目标大于原生尺寸时仍按原生）。
    if (target_long_side > 0) kOutMax = (std::min)(kOutMax, target_long_side);
    if (w > kOutMax || h > kOutMax) {
        const double s = (std::min)(double(kOutMax) / w, double(kOutMax) / h);
        w = (std::max)(1, int(double(w) * s));
        h = (std::max)(1, int(double(h) * s));
    }

    // ---- S2 第一步：分层缓存 ----
    // 掩码层（JB2 形状/blit、MMR 全分辨率掩码、FGbz 调色板）与输出尺寸无关 → 按页缓存；
    // 背景/前景 RGB 与重建尺寸相关 → 按 (页, 宽, 高, 是否预览) 缓存。
    // 命中时连本页 FORM 都不再读取（省掉一次读盘 + inflate）。
    std::vector<uint8_t> page_buf;   // 惰性：只有真要解码时才读
    auto ensure_form = [&]() {
        if (!page_buf.empty()) return;
        if (!(page.form_size > 0 && page.form_size <= DJVU_MAX_INFLATE))
            throw djc::DjVuCodecError{ "page form size out of range" };
        page_buf = read_range(page.form_off, page.form_size);
        if (page_buf.size() != page.form_size)
            throw djc::DjVuCodecError{ "page read failed" };
    };
    auto chunk = [&](const ChunkRef& c) -> std::pair<const uint8_t*, size_t> {
        if (c.off < page.form_off || c.len > page.form_size ||
            c.off - page.form_off > page.form_size - c.len)
            throw djc::DjVuCodecError{ "chunk out of range" };
        return { page_buf.data() + (c.off - page.form_off), c.len };
    };

    std::shared_ptr<DjVuMaskLayers> mask;
    bool mask_hit = impl->mask_layers.get(static_cast<int>(page_index), mask) && mask;
    if (!mask_hit) {
        ensure_form();
        mask = std::make_shared<DjVuMaskLayers>();
        // ---- 共享字典 + JB2 二值层 ----
        if (!page.sjbz.empty()) {
            auto [p, n] = chunk(page.sjbz[0]);
            std::shared_ptr<djc::JB2Content> shared = resolve_shared_dict(page_index);
            mask->jb2 = std::make_shared<djc::JB2Content>();
            djc::jb2_decode_image(p, n, *mask->jb2, shared.get(), page.version_byte <= 18);
        }
        // ---- Smmr（G4）掩码：按原生尺寸缓存，降采样留到合成前 ----
        if (!page.smmr.empty()) {
            auto [p, n] = chunk(page.smmr[0]);
            djc::mmr_decode(p, n, mask->mmr_w, mask->mmr_h, mask->mmr);
        }
        // ---- FGbz（调色板前景）：按 blit 序号索引，与输出尺寸无关 ----
        if (!page.fgbz.empty() && mask->jb2) {
            auto [p, n] = chunk(page.fgbz[0]);
            if (n >= 3 && (p[0] & 0x7f) == 0) {
                unsigned pal_n = (unsigned(p[1]) << 8) | p[2];
                size_t pal_off = 3;
                if (pal_n > 0 && size_t(3) * pal_n + pal_off <= n) {
                    mask->palette.assign(p + pal_off, p + pal_off + size_t(3) * pal_n);
                    if (p[0] & 0x80) {
                        size_t ds_off = pal_off + size_t(3) * pal_n;
                        if (ds_off + 3 <= n) {
                            uint64_t datasize = (uint64_t(p[ds_off]) << 16) |
                                (uint64_t(p[ds_off+1]) << 8) | p[ds_off+2];
                            if (datasize > 0 && datasize <= mask->jb2->blits.size() &&
                                datasize * 2 <= djc::DJVU_CODEC_MAX_OUTPUT) {
                                std::vector<uint8_t> zz = djc::bzz_decode(
                                    p + ds_off + 3, n - ds_off - 3);
                                if (zz.size() >= datasize * 2) {
                                    mask->colordata.resize(datasize);
                                    for (uint64_t i = 0; i < datasize; ++i) {
                                        mask->colordata[i] =
                                            int((zz[i*2] << 8) | zz[i*2+1]);
                                        if (mask->colordata[i] >= int(pal_n))
                                            mask->colordata[i] = -1;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        impl->mask_layers.put(static_cast<int>(page_index), mask, mask_layer_bytes(*mask));
    }

    const auto t_jb2 = std::chrono::steady_clock::now();
    djc::PageLayers layers;
    layers.width = w;
    layers.height = h;
    layers.jb2 = mask->jb2.get();
    // MMR 掩码与目标尺寸不同时盒式最大值降采样（保留细笔画）
    std::vector<uint8_t> mmr_scaled;
    if (!mask->mmr.empty() && mask->mmr_w > 0 && mask->mmr_h > 0) {
        if (mask->mmr_w == w && mask->mmr_h == h) {
            layers.mmr_mask = &mask->mmr;
        } else {
            const int mw = mask->mmr_w, mh = mask->mmr_h;
            mmr_scaled.assign(size_t(w) * h, 0);
            for (int y = 0; y < h; ++y) {
                int sy0 = (int)((int64_t)y * mh / h);
                int sy1 = (int)((int64_t)(y + 1) * mh / h);
                if (sy1 <= sy0) sy1 = sy0 + 1;
                if (sy1 > mh) sy1 = mh;
                for (int x = 0; x < w; ++x) {
                    int sx0 = (int)((int64_t)x * mw / w);
                    int sx1 = (int)((int64_t)(x + 1) * mw / w);
                    if (sx1 <= sx0) sx1 = sx0 + 1;
                    if (sx1 > mw) sx1 = mw;
                    uint8_t v = 0;
                    for (int sy = sy0; sy < sy1 && !v; ++sy)
                        for (int sx = sx0; sx < sx1 && !v; ++sx)
                            if (mask->mmr[size_t(sy) * mw + sx]) v = 1;
                    mmr_scaled[size_t(y) * w + x] = v;
                }
            }
            layers.mmr_mask = &mmr_scaled;
        }
    }
    layers.palette = mask->palette;
    layers.colordata = mask->colordata;
    const auto t_mask = std::chrono::steady_clock::now();

    // ---- 背景 / 前景（RGB）：与重建尺寸相关，按 (页, 宽, 高, 预览位) 缓存 ----
    const long long color_key = (static_cast<long long>(page_index) << 41) |
                                (static_cast<long long>(iw44_slices >= 0 ? 1 : 0) << 40) |
                                (static_cast<long long>(w) << 20) | static_cast<long long>(h);
    std::shared_ptr<DjVuColorLayers> color;
    bool color_hit = impl->color_layers.get(color_key, color) && color;
    if (!color_hit || color->w != w || color->h != h) {
        ensure_form();
        color = std::make_shared<DjVuColorLayers>();
        color->w = w;
        color->h = h;
        // 高 DPI 扫描页：小波只需重建到 ≥ 输出尺寸的最低分辨率（DjVuLibre 多分辨率口径），
        // 例如 2400×3500 源图 → 800×1200 显示可 1/2 重建，IDWT/合成成本降数倍。
        auto pick_sub = [&](int sw, int sh) {
            int best = 1;
            for (int s = 2; s <= 8; s <<= 1)
                if (sw / s >= w && sh / s >= h) best = s;
            return best;
        };
        if (!page.bg44.empty()) {
            djc::IW44Decoder dec(true);
            for (const ChunkRef& c : page.bg44) {
                auto [p, n] = chunk(c);
                dec.decode_chunk(p, n, iw44_slices);
            }
            int sw = 0, sh = 0;
            dec.source_size(sw, sh);
            dec.render(color->bg, color->bg_w, color->bg_h, pick_sub(sw, sh));
            // 背景分辨率可低于页面（IW44 降采样存储），compose_page 会按比例采样
            if (color->bg_w <= 0 || color->bg_h <= 0) color->bg.clear();
        } else if (!page.bgjp.empty()) {
            auto [p, n] = chunk(page.bgjp[0]);
            color->bg = djc::jpeg_decode_rgb(p, n, color->bg_w, color->bg_h);
            if (color->bg_w <= 0 || color->bg_h <= 0) color->bg.clear();
        }
        if (!page.fg44.empty()) {
            djc::IW44Decoder dec(true);
            for (const ChunkRef& c : page.fg44) {
                auto [p, n] = chunk(c);
                dec.decode_chunk(p, n, iw44_slices);
            }
            int sw = 0, sh = 0;
            dec.source_size(sw, sh);
            dec.render(color->fg, color->fg_w, color->fg_h, pick_sub(sw, sh));
            // 前景分辨率可与页面不同，compose_page 会按比例采样
            if (color->fg_w <= 0 || color->fg_h <= 0) {
                color->fg.clear();
            }
        } else if (!page.fgjp.empty()) {
            auto [p, n] = chunk(page.fgjp[0]);
            color->fg = djc::jpeg_decode_rgb(p, n, color->fg_w, color->fg_h);
            if (color->fg_w <= 0 || color->fg_h <= 0) {
                color->fg.clear();
            }
        }
        impl->color_layers.put(color_key, color, color_layer_bytes(*color));
    }
    const auto t_bg = std::chrono::steady_clock::now();
    layers.bg = color->bg;
    layers.bg_w = color->bg_w;
    layers.bg_h = color->bg_h;
    layers.fg = color->fg;
    layers.fg_w = color->fg_w;
    layers.fg_h = color->fg_h;
    const auto t_fg = std::chrono::steady_clock::now();
    std::vector<uint8_t> rgba = djc::compose_page(layers);
    const auto t_compose = std::chrono::steady_clock::now();
    out_w = w;
    out_h = h;
    if (djc::djv_debug_enabled() && djv_dbg_page(page_index + 1)) {
        auto dur = [](std::chrono::steady_clock::time_point a,
                      std::chrono::steady_clock::time_point b) {
            return std::chrono::duration<double, std::milli>(b - a).count();
        };
        std::fprintf(stderr,
            "[DJVU] page %zu render %dx%d tgt=%d jb2=%d mmr=%d bg=%dx%d fg=%dx%d rgba=%zu "
            "ms jb2=%.1f mask=%.1f bg=%.1f fg=%.1f compose=%.1f total=%.1f mhit=%d chit=%d\n",
            page_index + 1, w, h, target_long_side, layers.jb2 ? 1 : 0,
            layers.mmr_mask ? 1 : 0,
            layers.bg_w, layers.bg_h, layers.fg_w, layers.fg_h, rgba.size(),
            dur(t_start, t_jb2), dur(t_jb2, t_mask), dur(t_mask, t_bg), dur(t_bg, t_fg),
            dur(t_fg, t_compose), dur(t_start, t_compose),
            mask_hit ? 1 : 0, color_hit ? 1 : 0);
    }
    return rgba;

}

// 生成占位 BMP（24 位，含页码点阵），尺寸按页面比例缩放
std::vector<uint8_t> DjVuBook::render_placeholder_bmp(size_t page_index) const {
    const DjVuPage& page = impl->pages[page_index];
    uint32_t w = page.width, h = page.height;
    if (w == 0 || h == 0) { w = 850; h = 1100; }
    // 限制占位图尺寸
    const uint32_t MAX_DIM = 1200;
    if (w > MAX_DIM || h > MAX_DIM) {
        double scale = (std::min)(double(MAX_DIM) / w, double(MAX_DIM) / h);
        w = (std::max)(1u, uint32_t(w * scale));
        h = (std::max)(1u, uint32_t(h * scale));
    }
    w = (std::max)(w, 64u);
    h = (std::max)(h, 64u);

    const uint32_t row_bytes = (w * 3 + 3) & ~3u;
    const uint32_t pixel_size = row_bytes * h;
    const uint32_t file_size = 14 + 40 + pixel_size;

    std::vector<uint8_t> bmp(file_size, 0);
    // BITMAPFILEHEADER
    bmp[0] = 'B'; bmp[1] = 'M';
    auto put32 = [&](size_t off, uint32_t v) {
        bmp[off] = uint8_t(v); bmp[off + 1] = uint8_t(v >> 8);
        bmp[off + 2] = uint8_t(v >> 16); bmp[off + 3] = uint8_t(v >> 24);
    };
    put32(2, file_size);
    put32(10, 14 + 40);
    // BITMAPINFOHEADER
    put32(14, 40);
    put32(18, w);
    put32(22, h);
    bmp[26] = 1;              // planes
    bmp[28] = 24;             // bpp
    put32(34, pixel_size);

    uint8_t* pixels = bmp.data() + 14 + 40;
    // 浅色背景 + 边框
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t* row = pixels + size_t(y) * row_bytes;
        for (uint32_t x = 0; x < w; ++x) {
            bool border = (x < 2 || y < 2 || x + 2 >= w || y + 2 >= h);
            uint8_t v = border ? 0xCC : 0xF5;
            row[x * 3] = v; row[x * 3 + 1] = v; row[x * 3 + 2] = v;
        }
    }

    // 页码点阵（放大绘制，居中）
    std::string num = std::to_string(page_index + 1);
    uint32_t scale = (std::max)(2u, (std::min)(w, h) / 40);
    uint32_t glyph_w = 5 * scale, glyph_h = 7 * scale, gap = scale;
    uint32_t total_w = uint32_t(num.size()) * glyph_w + uint32_t(num.size() - 1) * gap;
    if (total_w < w - 8 && glyph_h < h - 8) {
        uint32_t x0 = (w - total_w) / 2;
        uint32_t y0 = (h - glyph_h) / 2;
        for (size_t d = 0; d < num.size(); ++d) {
            int digit = num[d] - '0';
            if (digit < 0 || digit > 9) continue;
            for (uint32_t gy = 0; gy < 7; ++gy) {
                for (uint32_t gx = 0; gx < 5; ++gx) {
                    if (kDigitFont[digit][gy] & (1 << (4 - gx))) {
                        for (uint32_t sy = 0; sy < scale; ++sy) {
                            for (uint32_t sx = 0; sx < scale; ++sx) {
                                uint32_t px = x0 + uint32_t(d) * (glyph_w + gap) + gx * scale + sx;
                                uint32_t py = y0 + gy * scale + sy;
                                // BMP 自底向上
                                uint8_t* row = pixels + size_t(h - 1 - py) * row_bytes;
                                row[px * 3] = 0x66; row[px * 3 + 1] = 0x66; row[px * 3 + 2] = 0x66;
                            }
                        }
                    }
                }
            }
        }
    }
    return bmp;
}

// ==================== Book 接口 ====================

bool DjVuBook::image_size_hint(const std::string& url, int& w, int& h) const
{
    if (!impl) return false;
    std::string u = url;
    const size_t q = u.find('?');
    if (q != std::string::npos) u.resize(q);
    if (u.compare(0, 6, "#page=") != 0) return false;
    const std::string num = u.substr(6);
    if (num.empty() || num.size() > 9) return false;
    long long page_num = 0;
    for (char c : num) {
        if (c < '0' || c > '9') return false;
        page_num = page_num * 10 + (c - '0');
    }
    page_num -= 1;
    if (page_num < 0 || page_num >= static_cast<long long>(impl->pages.size())) return false;
    const DjVuPage& page = impl->pages[static_cast<size_t>(page_num)];
    if (page.width == 0 || page.height == 0) return false;
    w = static_cast<int>(page.width);
    h = static_cast<int>(page.height);
    return true;
}

// 像素面直通：与 get_binary 同一页索引解析，但合成后直接返回 RGBA（不经 PNG 编码/解码）。
// 无图像块的空白页按原比例输出白底。
bool DjVuBook::page_rgba(const std::string& url, int target_long_side,
                         std::vector<uint8_t>& rgba, int& w, int& h) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    rgba.clear();
    w = 0;
    h = 0;
    if (!impl->loaded) return false;
    if (url.compare(0, 6, "#page=") != 0) return false;
    const std::string num = url.substr(6);
    if (num.empty() || num.size() > 9) return false;
    long long page_num = 0;
    for (char c : num) {
        if (c < '0' || c > '9') return false;
        page_num = page_num * 10 + (c - '0');
    }
    page_num -= 1;
    if (page_num < 0 || page_num >= static_cast<long long>(impl->pages.size())) return false;
    const size_t idx = static_cast<size_t>(page_num);
    const DjVuPage& page = impl->pages[idx];

    if (page.has_image_chunks()) {
        try {
            rgba = render_page_rgba(idx, target_long_side, -1, w, h);
        } catch (const std::exception& e) {
            fprintf(stderr, "DjVu: page %zu decode failed: %s\n", idx + 1, e.what());
            rgba.clear();
        } catch (...) {
            fprintf(stderr, "DjVu: page %zu decode failed (unknown)\n", idx + 1);
            rgba.clear();
        }
        if (!rgba.empty() && w > 0 && h > 0) return true;
        rgba.clear();
        return false;
    }
    // 无图像块的空白页：白底（与 get_binary 的 kBlankMax 同口径），比例按 INFO 尺寸。
    if (page.width == 0 || page.height == 0) return false;
    int bw = int(page.width), bh = int(page.height);
    constexpr int kBlankMax = 1200;
    int cap = kBlankMax;
    if (target_long_side > 0) cap = (std::min)(cap, target_long_side);
    if (bw > cap || bh > cap) {
        const double s = (std::min)(double(cap) / bw, double(cap) / bh);
        bw = (std::max)(1, int(double(bw) * s));
        bh = (std::max)(1, int(double(bh) * s));
    }
    rgba.assign(static_cast<size_t>(bw) * bh * 4u, 255);
    w = bw;
    h = bh;
    return true;
}

std::vector<uint8_t> DjVuBook::get_binary(std::string base_url, std::string url) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    (void)base_url;
    // 去除查询参数
    size_t q = url.find('?');
    if (q != std::string::npos) url = url.substr(0, q);

    if (url.compare(0, 6, "#page=") == 0) {
        std::string num = url.substr(6);
        if (num.empty() || num.size() > 9) return {};
        long long page_num = 0;
        for (char c : num) {
            if (c < '0' || c > '9') return {};
            page_num = page_num * 10 + (c - '0');
        }
        page_num -= 1;
        if (page_num < 0 || page_num >= static_cast<long long>(impl->pages.size())) {
            return {};
        }
        int idx = static_cast<int>(page_num);

        // 缓存命中（get() 内部已刷新 LRU 顺序）。
        // 渐进页重复请求：直接复用已缓存的预览图。
        // 这里曾同步解全片补全；但预览图 (≤1200px) 已覆盖默认视口，
        // 而补全会把翻页/重绘拖到数百毫秒~数秒（并阻塞在书锁上）。
        // 保持预览、快速出图；不要再在 UI 绘制路径里同步重解整页。
        std::shared_ptr<Internal::PageImageEntry> hit;
        if (impl->img_cache.get(idx, hit) && hit) return hit->data;

        // 解码整页图像；任何失败回退为占位图
        std::vector<uint8_t> result;
        bool is_png = false;
        const DjVuPage& page = impl->pages[idx];
        if (page.has_image_chunks()) {
            try {
                // 直接全量解码（IW44 全部片）：首帧即完整彩色原图，不做「先低清
                // 预览、稍后补全」的两段式（异步补全会先闪灰图再变彩，体验差）。
                // 单页解码耗时由相邻页后台预取掩盖，翻页命中缓存零等待。
                result = render_page_png(static_cast<size_t>(idx), -1);
                is_png = true;
            } catch (const std::exception& e) {
                fprintf(stderr, "DjVu: page %d decode failed: %s\n", idx + 1, e.what());
                result.clear();
            } catch (...) {
                fprintf(stderr, "DjVu: page %d decode failed (unknown)\n", idx + 1);
                result.clear();
            }
        }
        if (result.empty()) {
            if (djc::djv_debug_enabled() && djv_dbg_page(static_cast<size_t>(idx) + 1)) {
                std::fprintf(stderr,
                    "[DJVU] page %d fallback: size=%ux%u chunks sjbz=%zu smmr=%zu bg44=%zu fg44=%zu "
                    "bgjp=%zu fgjp=%zu fgbz=%zu\n",
                    idx + 1, page.width, page.height, page.sjbz.size(), page.smmr.size(),
                    page.bg44.size(), page.fg44.size(), page.bgjp.size(), page.fgjp.size(),
                    page.fgbz.size());
            }
            // 无任何图像块、也无文本层：这是扫描书里的“空白页”（DjVuLibre 同样输出
            // 空白画布）。按小尺寸白底 PNG 输出，不用占位花纹误导为解码失败。
            if (!page.has_image_chunks() && !page.has_text_layer &&
                page.width > 0 && page.height > 0) {
                uint32_t bw = page.width, bh = page.height;
                constexpr uint32_t kBlankMax = 1200;
                if (bw > kBlankMax || bh > kBlankMax) {
                    const double s = (std::min)(double(kBlankMax) / bw, double(kBlankMax) / bh);
                    bw = (std::max)(1u, uint32_t(bw * s));
                    bh = (std::max)(1u, uint32_t(bh * s));
                }
                std::vector<uint8_t> white(static_cast<size_t>(bw) * bh * 4u, 255);
                result = djc::rgba_to_png(white, static_cast<int>(bw), static_cast<int>(bh),
                                          DJVU_PNG_MAX_DIM);
                is_png = !result.empty();
            }
        }
        if (result.empty()) {
            result = render_placeholder_bmp(static_cast<size_t>(idx));
            is_png = false;
        }
        auto entry = impl->cache_touch(idx, std::move(result), is_png);
        return entry ? entry->data : std::vector<uint8_t>();
    }
    // DjVu 为自包含格式，不读取外部文件（避免任意路径读取）
    return {};
}

std::string DjVuBook::get_string(const std::string& path) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (path.compare(0, 6, "#page=") == 0) {
        std::string num = path.substr(6);
        if (num.empty() || num.size() > 9) return "";
        long long page_num = 0;
        for (char c : num) {
            if (c < '0' || c > '9') return "";
            page_num = page_num * 10 + (c - '0');
        }
        page_num -= 1;
        if (page_num < 0 || page_num >= static_cast<long long>(impl->pages.size())) {
            return "";
        }
        return render_page_html(static_cast<size_t>(page_num));
    }
    return "";
}

std::string DjVuBook::get_book_path() {
    return impl->book_path;
}

std::string DjVuBook::get_current_dir() {
    return impl->current_dir;
}

std::string DjVuBook::get_chapter_name_by_id(int spine_id) {
    // NAVM 大纲模式下目录条目与 spine 不再一一对应，按页码 href 匹配
    if (spine_id >= 0) {
        const std::string want = "#page=" + std::to_string(spine_id + 1);
        for (const auto& np : impl->package.toc)
            if (np.href == want) return np.label;
    }
    return "";
}

// 全文查找：展平各页文字层 span 文本（与 render_page_html 的 span 顺序一致），
// ASCII 大小写不敏感匹配；两段式扫描（from_page→末尾、开头→from_page）实现环绕查找
bool DjVuBook::find_text(const std::string& query, int from_page,
                         int& page_out, int& span_idx_out) const {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (query.empty()) return false;
    auto lower = [](std::string s) {
        for (auto& c : s)
            if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
        return s;
    };
    const std::string q = lower(query);
    const int total = (int)impl->pages.size();
    if (from_page < 0 || from_page >= total) from_page = 0;

    for (int pass = 0; pass < 2; ++pass) {
        const int begin = (pass == 0) ? from_page : 0;
        const int stop = (pass == 0) ? total : from_page;
        for (int pi = begin; pi < stop; ++pi) {
            ensure_page_text(static_cast<size_t>(pi));
            const DjVuPage& page = impl->pages[pi];
            if (!page.has_text_zones) continue;
            std::string concat;
            std::vector<std::pair<size_t, size_t>> span_pos;   // [start,len) 于 concat
            for (const auto& line : page.lines) {
                if (!line.words.empty()) {
                    for (const auto& wd : line.words) {
                        if (wd.text.empty()) continue;
                        span_pos.emplace_back(concat.size(), wd.text.size());
                        concat += wd.text;
                        concat += ' ';
                    }
                } else if (!line.text.empty()) {
                    span_pos.emplace_back(concat.size(), line.text.size());
                    concat += line.text;
                    concat += ' ';
                }
            }
            const std::string hay = lower(concat);
            const size_t hit = hay.find(q);
            if (hit == std::string::npos) continue;
            for (size_t si = 0; si < span_pos.size(); ++si) {
                const size_t s = span_pos[si].first;
                if (hit >= s && hit <= s + span_pos[si].second) {
                    page_out = pi + 1;                 // 1 基页码
                    span_idx_out = (int)si;
                    return true;
                }
            }
        }
    }
    return false;
}

std::string DjVuBook::get_title() {
    return impl->title;
}

std::string DjVuBook::get_author() {
    return impl->author;
}

std::string DjVuBook::get_version() {
    return impl->version;
}

std::string DjVuBook::get_error() {
    return m_last_error;
}

LoadErrorKind DjVuBook::load_error_kind() const {
    return m_last_error_kind;
}

BookFormatInfo DjVuBook::format_info() const {
    if (!impl) return {};
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (!impl->loaded) return {};
    BookFormatInfo info;
    info.format_name = "DjVu";
    // impl->version 由 parse_buffer 的 FORM 类型设定（"DJVU/2.0" / "DJVM/2.0"）。
    const std::string& v = impl->version;
    const size_t slash = v.find('/');
    if (slash != std::string::npos && slash + 1 < v.size())
        info.format_version = "v" + v.substr(slash + 1);

    info.features.push_back(bookfmt::kPaged);
    info.features.push_back(bookfmt::kCompression);
    size_t text_pages = 0, zone_pages = 0, image_pages = 0;
    bool progressive = false;
    for (const auto& p : impl->pages) {
        if (p.has_text_layer) ++text_pages;
        if (p.has_text_zones) ++zone_pages;
        if (p.has_image || p.has_image_chunks()) ++image_pages;
        if (!p.bg44.empty() || !p.fg44.empty()) progressive = true;
    }
    if (text_pages) info.features.push_back(bookfmt::kTextLayer);
    if (zone_pages) info.features.push_back(bookfmt::kTextZones);
    if (progressive) info.features.push_back(bookfmt::kProgressive);
    if (!impl->nav_entries.empty()) info.features.push_back(bookfmt::kOutline);
    if (!impl->package.toc.empty()) {
        bool deep = false;
        for (const auto& n : impl->package.toc) if (n.order > 0) { deep = true; break; }
        if (deep) info.features.push_back(bookfmt::kTocHierarchy);
    }
    if (impl->has_metadata)
        info.features.push_back(bookfmt::kMetadata);
    size_t rotated_pages = 0;
    for (const auto& p : impl->pages)
        if (p.orientation != 0) ++rotated_pages;

    info.raw_info["iff_version"] = impl->version;
    info.raw_info["page_count"] = std::to_string(impl->pages.size());
    info.raw_info["text_layer_pages"] = std::to_string(text_pages);
    info.raw_info["text_zone_pages"] = std::to_string(zone_pages);
    info.raw_info["image_pages"] = std::to_string(image_pages);
    info.raw_info["outline_entries"] = std::to_string(impl->nav_entries.size());
    info.raw_info["shared_components"] = std::to_string(impl->components.size());
    if (!impl->pages.empty())
        info.raw_info["first_page_info_version"] = std::to_string(impl->pages.front().version_byte);
    // INFO flags 声明了页旋转的页数。渲染端未应用旋转（见 SIMP-110：该 API 无生产调用者，
    // 接入需同时变换版面尺寸与 TXT zone 坐标，且无旋转夹具可验方向）；此处只暴露事实。
    info.raw_info["rotated_pages"] = std::to_string(rotated_pages);
    return info;
}

const std::vector<OCFRef>& DjVuBook::get_spine() const {
    return impl->spine;
}

const OCFPackage& DjVuBook::get_ocf_package() const {
    return impl->package;
}

bool DjVuBook::has_script() {
    return false;
}

bool DjVuBook::has_font() {
    // Djbz 是 JB2 形状字典而非字体
    return false;
}

bool DjVuBook::has_css() {
    return false;
}

// C 批划选接入：当前页 TXT zone 行 → 归一化 [0,1] 左上原点矩形。
// TXT zone 坐标为左下原点（y 向上），基准 text_zone_w/h（zone 根尺寸，
// 回退 INFO 尺寸）——与 render_page_html 的百分比换算同口径。
bool DjVuBook::get_page_text_lines(int page_index,
                                   std::vector<sel::PageTextLine>& out) const {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    out.clear();
    if (page_index < 0 || page_index >= static_cast<int>(impl->pages.size()))
        return false;
    ensure_page_text(static_cast<size_t>(page_index));
    const DjVuPage& page = impl->pages[static_cast<size_t>(page_index)];
    if (!page.has_text_zones || page.lines.empty()) return false;
    const double W = page.text_zone_w > 0 ? page.text_zone_w : page.width;
    const double H = page.text_zone_h > 0 ? page.text_zone_h : page.height;
    if (W <= 0 || H <= 0) return false;
    for (const auto& line : page.lines) {
        if (line.text.empty()) continue;
        sel::PageTextLine l;
        l.x = static_cast<float>(line.x / W);
        l.y = static_cast<float>((H - line.y - line.h) / H);
        l.w = static_cast<float>(line.w / W);
        l.h = static_cast<float>(line.h / H);
        l.text = line.text;
        for (const auto& wd : line.words) {
            if (wd.text.empty()) continue;
            sel::PageTextWord w;
            w.x = static_cast<float>(wd.x / W);
            w.y = static_cast<float>((H - wd.y - wd.h) / H);
            w.w = static_cast<float>(wd.w / W);
            w.h = static_cast<float>(wd.h / H);
            w.text = wd.text;
            l.words.push_back(std::move(w));
        }
        out.push_back(std::move(l));
    }
    return !out.empty();
}

size_t DjVuBook::get_total_words() {
    size_t page_count = 0;
    {
        std::lock_guard<std::recursive_mutex> lk(impl->mtx);
        if (impl->words_computed) return impl->total_words;
        page_count = impl->pages.size();
    }
    size_t total = 0;
    std::vector<sel::PageTextLine> lines;
    for (size_t p = 0; p < page_count; ++p) {
        if (!get_page_text_lines(static_cast<int>(p), lines)) continue;
        for (const auto& ln : lines) {
            if (!ln.words.empty()) {
                total += ln.words.size();
            } else {
                total += bookword::count_text(ln.text);
            }
        }
    }
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (!impl->words_computed) {
        impl->total_words = total;
        impl->words_computed = true;
    }
    return impl->total_words;
}

bool DjVuBook::has_outline() const {
    return !impl->nav_entries.empty();
}

void DjVuBook::clear() {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    impl->clear();
}

std::string DjVuBook::resolve_path(std::string base_url, std::string href) {
    if (href.empty()) return base_url;
    if (href[0] == '#') return base_url + href;
    if (href.find("://") != std::string::npos) return href;

    if (href[0] == '/') {
        std::string base_dir = impl->current_dir;
        if (!base_dir.empty() && base_dir.back() != '/') base_dir += '/';
        return base_dir + href.substr(1);
    }

    std::string base_dir = base_url;
    size_t last_slash = base_dir.find_last_of('/');
    if (last_slash != std::string::npos) {
        base_dir = base_dir.substr(0, last_slash + 1);
    }
    else if (!base_dir.empty()) {
        base_dir = impl->current_dir;
    }
    return base_dir + href;
}
