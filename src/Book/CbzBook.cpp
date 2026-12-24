#include "CbzBook.h"
#include "../Core/OpenStages.h"   // 开书分段计时：解包段打点
#include "../Platform/CachePolicy.h"
#include "ArchiveGuard.h"          // 归档条目名闸（越界/绝对路径/UNC 拦截）
#include "ComicInfo.h"
#include "TextUtil.h"
#include "OnDemand.h"
#include <miniz/miniz.h>
#include <fstream>
#include <cstdio>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <mutex>

// ==================== 内部实现 ====================

namespace {

    // 单页图像解压上限（安全防线，保留）；容器整文件大小上限已按按需加载口径取消：
    // 任意大小 CBZ 都可打开，内存由有界 LRU 页缓存 + 累计解压闸门控制。
    constexpr size_t CBZ_MAX_ENTRY = 256ull * 1024 * 1024;      // 单页图像上限 256MB
    constexpr size_t CBZ_MAX_PAGES = 10000;
    constexpr size_t CBZ_PAGE_CACHE_ENTRIES = 64;

    // 扩展名只做快速筛选；真正的类型由魔数确认（bookutil::image_magic_ext）。
    // 页条目判定与 E/ 资源共用同一集合，见 TextUtil.h。
    bool is_image_name(const std::string& name) {
        return bookutil::is_image_entry_name(name);
    }

    // 魔数补扫上限：仅当扩展名一个都没命中时才跑，读条目整条解压嗅探头 32 字节
    // （miniz 无分段解压接口），因此对条目数和解压尺寸都设上限。
    constexpr size_t CBZ_SNIFF_MAX_ENTRIES = 512;
    constexpr size_t CBZ_SNIFF_MAX_SIZE = 4ull * 1024 * 1024;

    // 自然排序比较：数字段按数值比，其余按大小写不敏感字符比
    bool natural_less(const std::string& a, const std::string& b) {
        size_t i = 0, j = 0;
        while (i < a.size() && j < b.size()) {
            const unsigned char ca = static_cast<unsigned char>(
                std::tolower(static_cast<unsigned char>(a[i])));
            const unsigned char cb = static_cast<unsigned char>(
                std::tolower(static_cast<unsigned char>(b[j])));
            if (std::isdigit(ca) && std::isdigit(cb)) {
                // 数字段：取两段数字比数值（跳过前导零）
                size_t ia = i, ib = j;
                while (ia < a.size() && std::isdigit(static_cast<unsigned char>(a[ia]))) ++ia;
                while (ib < b.size() && std::isdigit(static_cast<unsigned char>(b[ib]))) ++ib;
                size_t za = i, zb = j;
                while (za < ia - 1 && a[za] == '0') ++za;
                while (zb < ib - 1 && b[zb] == '0') ++zb;
                const size_t la = ia - za, lb = ib - zb;
                if (la != lb) return la < lb;
                const int c = a.compare(za, la, b, zb, la);
                if (c != 0) return c < 0;
                i = ia; j = ib;
            } else {
                if (ca != cb) return ca < cb;
                ++i; ++j;
            }
        }
        return a.size() - i < b.size() - j;
    }

} // anonymous namespace

// ==================== Impl ====================

struct CBZBook::Impl {
    std::string book_path;
    std::string current_dir;
    std::string title;
    mz_zip_archive zip{};
    bool zip_open = false;
    std::FILE* zip_file = nullptr;   // init_cfile 通道的宽路径 FILE*；miniz 不代管，clear 时 fclose
    // init_mem 通道的缓冲区：miniz 只借指针，必须持有到 mz_zip_reader_end 之后。
    std::shared_ptr<std::vector<uint8_t>> zip_mem;
    std::vector<std::string> page_names;    // 页 → zip 条目名（自然排序）
    size_t unsafe_entries = 0;              // S3：被名字闸拒掉的条目数（0 = 没遇见畸形）
    size_t encrypted_entries = 0;           // SIMP-110：ZIP 条目加密位（无密码无法解压）
    OCFPackage package;
    std::vector<OCFRef> spine;
    // B6：最近一次 load 失败类别与可展示文案（成功后清空）。
    std::string error;
    LoadErrorKind error_kind = LoadErrorKind::None;
    // 并发契约（同 EPUBBook::m_zipMtx）：miniz 游标/句柄与缓存状态可变，
    // UI 线程章节查询与 worker 线程解压并发访问同一实例时全程持锁。
    mutable std::mutex mtx;
    // load() 成功置位；clear() 复位（未 load 实例 format_info 返回空）。
    bool loaded = false;
    // 超过 CBZ_MAX_PAGES 被裁掉的页数（0 = 未截断）
    size_t truncated_pages = 0;
    // ComicInfo.xml（可选）：漫画元数据与「书里声明的阅读方向」
    BookComicInfo comic_info;
    // 按需加载：解压页有界 LRU 缓存（字节预算 + 条目数），F5 跨条目累计闸门。
    mem::BoundedLruCache<std::string, std::shared_ptr<std::vector<uint8_t>>> page_cache{
        "cbz-page", mem::policy::kCbzPage, CBZ_PAGE_CACHE_ENTRIES};
    bookutil::ArchiveExtractGate gate;

    void clear() {
        loaded = false;
        book_path.clear();
        current_dir.clear();
        title.clear();
        if (zip_open) { mz_zip_reader_end(&zip); zip_open = false; }
        if (zip_file) { std::fclose(zip_file); zip_file = nullptr; }   // init_cfile 通道：FILE* 归本类管理
        zip_mem.reset();   // init_mem 通道：缓冲区归本类持有
        zip = mz_zip_archive{};
        page_names.clear();
        encrypted_entries = 0;
        package = OCFPackage();
        spine.clear();
        error.clear();
        error_kind = LoadErrorKind::None;
        truncated_pages = 0;
        comic_info = BookComicInfo();
        page_cache.clear();
        gate.reset();
    }
};

CBZBook::CBZBook() : impl(std::make_unique<Impl>()) {}
CBZBook::~CBZBook() { clear(); }

// ==================== 加载 ====================

bool CBZBook::load(const bookio::Source& source) {
    if (!source.has_path() && !source.has_memory()) {
        impl->error_kind = LoadErrorKind::UnsupportedInMemory;
        return false;
    }
    const bool from_memory = source.has_memory();
    // 内存来源没有真实路径：用 name_hint 兜底（仅供标题/包路径展示，不参与 IO）。
    const std::string path8 = from_memory
        ? (source.name_hint().empty() ? std::string("memory.cbz") : source.name_hint())
        : source.path();
    std::lock_guard<std::mutex> lk(impl->mtx);
    impl->clear();
    if (path8.empty()) {
        impl->error = "文件路径为空";
        impl->error_kind = LoadErrorKind::NotFound;
        return false;
    }

    if (from_memory) {
        const auto& mem = source.memory_ref();
        if (!mem || mem->empty()) {
            impl->error = "内存来源为空（CBZ 需要 ZIP 容器）";
            impl->error_kind = LoadErrorKind::Corrupt;
            return false;
        }
        // 源缓冲只借不存在于本实例：拷一份持有到 mz_zip_reader_end 之后。
        impl->zip_mem = std::make_shared<std::vector<uint8_t>>(*mem);
        if (!mz_zip_reader_init_mem(&impl->zip, impl->zip_mem->data(),
                                    static_cast<mz_uint64>(impl->zip_mem->size()), 0)) {
            impl->zip_mem.reset();
            impl->error = "ZIP 容器解析失败（数据损坏或不是 CBZ）";
            impl->error_kind = LoadErrorKind::Corrupt;
            return false;
        }
        impl->zip_open = true;
        impl->current_dir = std::string();   // 内存来源无目录概念
    } else {
        std::ifstream probe(bookutil::os_path(path8), std::ios::binary | std::ios::ate);   // Win=宽路径 / POSIX=UTF-8 字节透传
        if (!probe) {
            impl->error = "无法打开 CBZ 文件（不存在或没有读取权限）：" + path8;
            impl->error_kind = LoadErrorKind::NotFound;
            return false;
        }
        probe.close();   // 仅做可读性探测；容器大小不再设上限（按需加载口径）

        // os_path/fopen_utf8 边界（audit：窄字符文件 API 按 ANSI 解释，中文路径打不开）。
        // vcpkg miniz 无 mz_zip_reader_init_file_w：fopen_utf8 + init_cfile 通道
        // （Win=_wfopen_s 宽路径，POSIX=fopen 字节透传），FILE* 归本类管理，clear 时 fclose。
        impl->zip_file = bookutil::fopen_utf8(path8, "rb");
        if (!impl->zip_file) {
            impl->error = "无法打开 CBZ 文件（不存在或没有读取权限）：" + path8;
            impl->error_kind = LoadErrorKind::NotFound;
            return false;
        }
        bookutil::fseek64(impl->zip_file, 0, SEEK_END);
        const long long zsz = bookutil::ftell64(impl->zip_file);
        bookutil::fseek64(impl->zip_file, 0, SEEK_SET);
        if (zsz <= 0 ||
            !mz_zip_reader_init_cfile(&impl->zip, impl->zip_file,
                static_cast<mz_uint64>(zsz), 0)) {
            std::fclose(impl->zip_file);
            impl->zip_file = nullptr;
            impl->error = "ZIP 容器解析失败（文件损坏或不是 CBZ）";
            impl->error_kind = LoadErrorKind::Corrupt;
            return false;
        }
        impl->zip_open = true;
        const size_t slash = path8.find_last_of("/\\");
        impl->current_dir = (slash != std::string::npos)
            ? path8.substr(0, slash + 1) : "./";
    }
    openstage::mark_unpacked();   // 解包段：ZIP 中央目录就绪，以下进入页表构建
    impl->book_path = path8;

    // 收集图像条目
    const unsigned n = mz_zip_reader_get_num_files(&impl->zip);
    // ZIP 加密标志扫描（general purpose bit 0）：miniz 无法解密，至少要在特性页如实上报。
    for (unsigned i = 0; i < n; ++i) {
        mz_zip_archive_file_stat st{};
        if (mz_zip_reader_file_stat(&impl->zip, i, &st) && st.m_is_encrypted)
            ++impl->encrypted_entries;
    }
    for (unsigned i = 0; i < n; ++i) {
        char name[512] = {};
        if (!mz_zip_reader_get_filename(&impl->zip, i, name, sizeof(name))) continue;
        std::string lname = bookutil::ascii_lower(name);
        if (lname.find("__macosx/") != std::string::npos) continue;
        if (!is_image_name(name)) continue;
        // S3：`../` 段 / 绝对路径 / 盘符 / UNC 的条目在打开阶段就拒绝，
        // 不许进页表（原因记进 bookutil 的拒绝槽）。guard off 只用于反向自证。
        if (bookutil::archive_entry_blocked(name)) ++impl->unsafe_entries;
        else impl->page_names.emplace_back(name);
    }
    // 扩展名一个都没命中：按魔数补扫（无扩展名/改名的扫描包）。
    // 只对尺寸受控的前 CBZ_SNIFF_MAX_ENTRIES 个条目嗅探，避免把大条目整条读入。
    if (impl->page_names.empty()) {
        for (unsigned i = 0; i < n && impl->page_names.size() < CBZ_SNIFF_MAX_ENTRIES; ++i) {
            char name[512] = {};
            if (!mz_zip_reader_get_filename(&impl->zip, i, name, sizeof(name))) continue;
            const std::string lname = bookutil::ascii_lower(name);
            if (lname.find("__macosx/") != std::string::npos) continue;
            if (!lname.empty() && lname.back() == '/') continue;   // 目录条目
            mz_zip_archive_file_stat st{};
            if (!mz_zip_reader_file_stat(&impl->zip, i, &st)) continue;
            if (st.m_uncomp_size == 0 || st.m_uncomp_size > CBZ_SNIFF_MAX_SIZE) continue;
            std::vector<uint8_t> head;
            size_t out_len = 0;
            void* data = mz_zip_reader_extract_to_heap(&impl->zip, i, &out_len, 0);
            if (!data) continue;
            if (out_len >= 32) head.assign(static_cast<uint8_t*>(data),
                                           static_cast<uint8_t*>(data) + 32);
            mz_free(data);
            if (head.empty() || !bookutil::image_magic_ext(head.data(), head.size()))
                continue;
            impl->page_names.emplace_back(name);
        }
    }
    // ComicInfo.xml：可选元数据（常见于根目录，也可能在子目录里）。只读 ≤1MB。
    for (unsigned i = 0; i < n; ++i) {
        char cname[512] = {};
        if (!mz_zip_reader_get_filename(&impl->zip, i, cname, sizeof(cname))) continue;
        const std::string lc = bookutil::ascii_lower(cname);
        if (lc.size() < 14) continue;
        if (lc.compare(lc.size() - 14, 14, "comicinfo.xml") != 0) continue;
        mz_zip_archive_file_stat st{};
        if (!mz_zip_reader_file_stat(&impl->zip, i, &st)) break;
        if (st.m_uncomp_size == 0 || st.m_uncomp_size > 1024 * 1024) break;
        size_t out_len = 0;
        void* data = mz_zip_reader_extract_to_heap(&impl->zip, i, &out_len, 0);
        if (!data) break;
        std::string xml(reinterpret_cast<const char*>(data), out_len);
        mz_free(data);
        bookutil::parse_comic_info(bookutil::comic_xml_to_utf8(xml), impl->comic_info);
        break;
    }
    std::sort(impl->page_names.begin(), impl->page_names.end(), natural_less);
    if (impl->page_names.size() > CBZ_MAX_PAGES) {
        // 超厚合集静默截断会表现为「少了后半本」：记下被裁页数，供「书籍特性」页显示。
        impl->truncated_pages = impl->page_names.size() - CBZ_MAX_PAGES;
        impl->page_names.resize(CBZ_MAX_PAGES);
    }
    if (impl->page_names.empty()) {
        impl->clear();
        impl->error = "ZIP 中没有可显示的图像页面（不是漫画压缩包或内容损坏）";
        impl->error_kind = LoadErrorKind::Corrupt;
        return false;
    }

    // 标题 = 文件名（去扩展名）
    std::string name = path8;
    const size_t ps = name.find_last_of("/\\");
    if (ps != std::string::npos) name = name.substr(ps + 1);
    const size_t dot = name.find_last_of('.');
    impl->title = (dot != std::string::npos) ? name.substr(0, dot) : name;

    // OCF/spine/toc（漫画：目录仅标题一项，页靠翻页键导航）
    impl->package.rootfile = path8;
    impl->package.opf_dir = impl->current_dir;
    impl->package.version = "CBZ";
    impl->package.meta["dc:title"] = impl->title;

    OCFItem main_item;
    main_item.id = "cbz_main";
    main_item.href = name;
    main_item.media_type = "application/vnd.comicbook+zip";
    impl->package.manifest.push_back(main_item);

    const size_t pages = impl->page_names.size();
    for (size_t i = 0; i < pages; ++i) {
        const std::string id = "p" + std::to_string(i + 1);
        OCFItem it;
        it.id = id;
        it.href = "#" + id;
        it.media_type = "image/*";
        impl->package.manifest.push_back(it);

        OCFRef ref;
        ref.idref = id;
        ref.href = "#" + id;
        ref.linear = "yes";
        impl->spine.push_back(ref);
        impl->package.spine.push_back(ref);
    }

    OCFNavPoint nav;
    nav.label = impl->title;
    nav.href = "#p1";
    nav.order = 0;
    impl->package.toc.push_back(nav);
    impl->package.toc_path = "#toc";
    booktoc::resolve_targets(impl->package.toc, impl->package.spine);
    impl->loaded = true;
    return true;
}

std::string CBZBook::get_error() {
    std::lock_guard<std::mutex> lk(impl->mtx);
    return impl->error;
}

LoadErrorKind CBZBook::load_error_kind() const {
    std::lock_guard<std::mutex> lk(impl->mtx);
    return impl->error_kind;
}

// ==================== 页面取图 ====================

std::vector<uint8_t> CBZBook::get_binary(std::string base_url, std::string url) {
    std::lock_guard<std::mutex> lk(impl->mtx);
    (void)base_url;
    // "#img=N" → 第 N 页原始图像字节
    if (url.compare(0, 5, "#img=") != 0) return {};
    const std::string num = url.substr(5);
    if (num.empty() || num.find_first_not_of("0123456789") != std::string::npos) return {};
    // Win32 long 为 32 位：atol 对超长数字溢出为 UB，改 strtol + errno/范围校验，
    // 越界仍走原有 return {} 分支。
    errno = 0;
    char* endp = nullptr;
    const long n = std::strtol(num.c_str(), &endp, 10);
    if (errno == ERANGE || endp == num.c_str() || *endp != '\0') return {};
    const long idx = n - 1;
    if (idx < 0 || idx >= static_cast<long>(impl->page_names.size())) return {};

    // 有界 LRU 命中：零解压返回副本（shared_ptr 延长数据生命周期）
    const std::string cache_key = std::to_string(idx);
    std::shared_ptr<std::vector<uint8_t>> cached;
    if (impl->page_cache.get(cache_key, cached) && cached) return *cached;

    const int fi = mz_zip_reader_locate_file(&impl->zip,
        impl->page_names[idx].c_str(), nullptr, 0);
    if (fi < 0) return {};
    // 解压前按中央目录声明的未压缩大小预检：miniz 会先按该值分配整块堆内存再解压，
    // 若等解压完再判 CBZ_MAX_ENTRY，畸形声明（数 GB）已在拒绝前把进程压垮。
    mz_zip_archive_file_stat st{};
    if (!mz_zip_reader_file_stat(&impl->zip, fi, &st)) return {};
    if (st.m_uncomp_size == 0) return {};
    if (st.m_uncomp_size > CBZ_MAX_ENTRY) {
        if (!bookutil::archive_guard_off()) bookutil::note_oversized_entry();
        return {};
    }
    // F5 跨条目累计闸门：跳闸后拒绝后续页解压（不影响已打开的书与缓存命中）。
    if (!impl->gate.allow(static_cast<uint64_t>(st.m_comp_size),
                          static_cast<uint64_t>(st.m_uncomp_size))) {
        if (!bookutil::archive_guard_off()) bookutil::note_ratio_bomb();
        return {};
    }

    size_t out_len = 0;
    void* data = mz_zip_reader_extract_to_heap(&impl->zip, fi, &out_len, 0);
    if (!data || out_len == 0 || out_len > CBZ_MAX_ENTRY ||
        out_len != static_cast<size_t>(st.m_uncomp_size)) {
        if (data) mz_free(data);
        return {};
    }
    impl->gate.commit(static_cast<uint64_t>(st.m_comp_size),
                      static_cast<uint64_t>(out_len));

    auto sp = std::make_shared<std::vector<uint8_t>>(
        static_cast<uint8_t*>(data), static_cast<uint8_t*>(data) + out_len);
    mz_free(data);
    // 入有界 LRU（单页超预算则不入库，本次仍直接返回）
    impl->page_cache.put(cache_key, sp, out_len);
    return *sp;
}

std::string CBZBook::get_string(const std::string& path) {
    std::lock_guard<std::mutex> lk(impl->mtx);
    // "#pN" → 单页 HTML（图像适宽）
    if (path.compare(0, 2, "#p") != 0) return {};
    const std::string num = path.substr(2);
    if (num.empty() || num.find_first_not_of("0123456789") != std::string::npos) return {};
    const long idx = std::atol(num.c_str());
    if (idx < 1 || idx > static_cast<long>(impl->page_names.size())) return {};

    std::string html =
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
        "body{margin:0;}img.comic{max-width:100%;height:auto;display:block;"
        "margin:0 auto;}</style></head><body><img class=\"comic\" src=\"#img=";
    html += std::to_string(idx);
    html += "\" alt=\"page ";
    html += std::to_string(idx);
    html += "\"></body></html>";
    return html;
}

std::string CBZBook::get_book_path() { return impl->book_path; }
std::string CBZBook::get_current_dir() { return impl->current_dir; }
std::string CBZBook::get_title() { return impl->title; }
std::string CBZBook::get_author() { return {}; }
std::string CBZBook::get_version() { return "CBZ"; }

std::string CBZBook::get_chapter_name_by_id(int spine_id) {
    if (spine_id == 0) return impl->title;
    return "";
}

BookFormatInfo CBZBook::format_info() const {
    if (!impl) return {};
    std::lock_guard<std::mutex> lk(impl->mtx);
    if (!impl->loaded) return {};
    BookFormatInfo info;
    info.format_name = "CBZ";
    // ZIP 容器本身无格式版本；raw_info 保留容器类型与页数。
    info.features.push_back(bookfmt::kPaged);
    info.features.push_back(bookfmt::kImageOnly);
    info.features.push_back(bookfmt::kCompression);
    if (impl->encrypted_entries > 0) info.features.push_back(bookfmt::kEncryption);
    // title 是文件名回退，不是元数据；有 ComicInfo.xml 才算真元数据。
    if (impl->comic_info.present) info.features.push_back(bookfmt::kMetadata);
    info.raw_info["container"] = "ZIP";
    info.raw_info["page_count"] = std::to_string(impl->page_names.size());
    if (impl->encrypted_entries > 0)
        info.raw_info["encrypted_entries"] = std::to_string(impl->encrypted_entries);
    if (impl->truncated_pages > 0)
        info.raw_info["pages_truncated"] = std::to_string(impl->truncated_pages);
    if (impl->comic_info.present) {
        info.raw_info["comicinfo"] = "1";
        if (!impl->comic_info.series.empty()) info.raw_info["series"] = impl->comic_info.series;
        if (!impl->comic_info.volume.empty()) info.raw_info["volume"] = impl->comic_info.volume;
        if (!impl->comic_info.number.empty()) info.raw_info["number"] = impl->comic_info.number;
        if (impl->comic_info.manga_hint != 0)
            info.raw_info["manga"] = impl->comic_info.manga_hint > 0 ? "rtl" : "ltr";
    }
    if (!impl->title.empty()) info.raw_info["title"] = impl->title;
    return info;
}

const BookComicInfo& CBZBook::get_comic_info() const { return impl->comic_info; }

const std::vector<OCFRef>& CBZBook::get_spine() const { return impl->spine; }
const OCFPackage& CBZBook::get_ocf_package() const { return impl->package; }

void CBZBook::clear() { std::lock_guard<std::mutex> lk(impl->mtx); impl->clear(); }

std::string CBZBook::resolve_path(std::string base_url, std::string href) {
    (void)href;
    return base_url;   // 自包含，无外部资源
}
