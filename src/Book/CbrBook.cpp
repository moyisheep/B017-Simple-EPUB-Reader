#include "CbrBook.h"
#include "../Core/OpenStages.h"   // 开书分段计时：解包段打点
#include "ComicInfo.h"
#include "RarUnpack.h"
#include "TextUtil.h"
#include "OnDemand.h"
#include <cstdlib>
#include <cerrno>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <mutex>

// ==================== RAR 容器解析与 CBR 页面调度 ====================
//
// RAR4（Rar!\x1a\x07\x00）块结构：
//   head_crc u16le | head_type u8 | head_flags u16le | head_size u16le | [数据]
//   文件块 type=0x74：pack_size u32, unp_size u32, host_os u8, file_crc u32,
//   ftime u32, unp_ver u8, method u8, name_size u16, attr u32,
//   [flags&0x0100: 高32位 pack/unp], [name], [flags&0x0400: salt 8B]
// RAR5（Rar!\x1a\x07\x01\x00）块结构：
//   crc32 u32le | head_size vint | head_type vint | head_flags vint
//   [flags&1: extra_size vint] [flags&2: data_size vint] | 主体
//   文件块 type=3：file_flags vint, unp_size vint, attr vint,
//   [file_flags&2: mtime u32] [file_flags&4: crc u32] [file_flags&8: comp_info u32]
//   [file_flags&0x10: host u8] name_len vint + name | extra 区 TLV
//   comp_info: bit0-5 版本(0=unp50), bit6 solid, bit7-9 method(0=store), bit10-16 字典码

namespace {

    // 调试输出开关（环境变量 CBR_DEBUG=1）
    static bool cbr_dbg_enabled() {
        static const bool on = [] {
            const char* v = std::getenv("CBR_DEBUG");   // 与原 GetEnvironmentVariableA 等价：置位且 ≤7 字符生效
            return v && v[0] != '\0' && std::strlen(v) < 8;
        }();
        return on;
    }

    // 容器整文件大小上限已按按需加载口径取消（原 CBR_MAX_FILE=2GB）：任意大小
    // CBR 均可打开；页解压走 decode_entry + 有界 page_cache（CBR_PAGE_CACHE）惰性缓存，
    // 单条目解压上限 CBR_MAX_ENTRY 作为安全防线保留。
    constexpr uint64_t CBR_MAX_ENTRY = 512ull * 1024 * 1024;        // 单条目解压上限 512MB
    constexpr size_t CBR_MAX_PAGES = 10000;
    constexpr size_t CBR_PAGE_CACHE = 256ull * 1024 * 1024;         // 解压页缓存上限

    // ---- vint（LEB128：低 7 位为值组，最高位=继续） ----
    bool read_vint(const uint8_t* d, uint64_t size, uint64_t& pos, uint64_t& val) {
        val = 0;
        int shift = 0;
        for (int i = 0; i < 10; ++i) {
            if (pos >= size) return false;
            const uint8_t b = d[pos++];
            val |= static_cast<uint64_t>(b & 0x7F) << shift;
            if ((b & 0x80) == 0) return true;
            shift += 7;
            if (shift > 63) return false;
        }
        return false;
    }

    // 图像条目判定：与 CBZ/EPUB 共用同一集合（TextUtil.h），避免同一本书
    // 换个容器扩展名后页数不同；类型最终由解码端按魔数确认。
    bool is_image_name(const std::string& name) {
        return bookutil::is_image_entry_name(name);
    }

    // 自然排序（数字段按数值比较），同 CBZ
    bool natural_less(const std::string& a, const std::string& b) {
        size_t i = 0, j = 0;
        while (i < a.size() && j < b.size()) {
            const unsigned char ca = static_cast<unsigned char>(
                std::tolower(static_cast<unsigned char>(a[i])));
            const unsigned char cb = static_cast<unsigned char>(
                std::tolower(static_cast<unsigned char>(b[j])));
            if (std::isdigit(ca) && std::isdigit(cb)) {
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

struct CBRBook::Impl {
    struct Entry {
        std::string name;              // 显示名（已转 UTF-8）
        uint64_t pack_off = 0;         // 压缩数据绝对偏移
        uint64_t pack_size = 0;
        uint64_t unp_size = 0;
        uint8_t method = 0;            // RAR4: 0x30..0x35；RAR5: 0..5
        int unpver = 0;                // 15/20/29/50（store 为 0）
        bool is_dir = false;
        bool solid = false;
        bool encrypted = false;
        uint32_t dict_size = 0;
    };

    std::string book_path;
    std::string current_dir;
    std::string title;
    bookutil::RandomAccessFile file;   // 磁盘句柄背衬（按需 seek/read，不常驻整包）
    uint64_t file_size_ = 0;
    mutable std::vector<uint8_t> scratch_;   // 头块临时取数缓冲（解析全程持锁）
    bool is_rar5 = false;
    std::vector<Entry> entries;
    std::vector<uint32_t> page_idx;    // 页序 → entries 下标
    std::string last_error;            // 页级解压失败原因（加密/损坏条目等）
    // B6：最近一次 load 失败类别与可展示文案（成功后清空）。
    std::string error;
    LoadErrorKind error_kind = LoadErrorKind::None;

    // 已解压页缓存（LRU）
    std::map<size_t, std::vector<uint8_t>> page_cache;
    size_t cache_bytes = 0;

    // solid 链检查点：保留当前链的 RarUnpacker 窗口状态与"已解到第几条"，
    // 顺序翻页时只解新增条目（旧实现每页从链首重解，O(n²)）。
    struct RunState {
        std::unique_ptr<rarx::RarUnpacker> unpacker;
        size_t run_start = 0;      // 链首 entries 下标
        size_t next_k = 0;         // 下一条待解压的 entries 下标
        uint64_t unpack_calls = 0; // 诊断：累计 unpack 调用次数
        bookutil::ArchiveExtractGate gate{1ull << 30, 200};
        bool active = false;
    } run;
    // entries 下标 → 页号（-1 = 非图像条目，或未被选为页）
    std::vector<int> entry_page;
    // RAR 条目名 ACP → UTF-8（plat 层：Win=CP_ACP；Linux=locale 字符集 → Latin-1 兜底）
    std::string ansi_to_utf8(const std::string& s) const {
        if (s.empty()) return s;
        return plat::acp_to_utf8(s.data(), s.size());
    }

    OCFPackage package;
    std::vector<OCFRef> spine;
    // 并发契约（同 EPUBBook::m_zipMtx）：解压链状态与 LRU 缓存可变，
    // UI/worker 并发访问同一实例时全程持锁。
    mutable std::mutex mtx;
    // load() 成功置位；clear_state() 复位（未 load 实例 format_info 返回空）。
    bool loaded = false;
    // 超过 CBR_MAX_PAGES 被截断时置位（页数未知，只报「已截断」）
    bool page_truncated = false;
    // ComicInfo.xml（可选）：漫画元数据与「书里声明的阅读方向」
    BookComicInfo comic_info;

    void clear_state() {
        loaded = false;
        book_path.clear();
        current_dir.clear();
        title.clear();
        file.close();
        file_size_ = 0;
        scratch_.clear();
        scratch_.shrink_to_fit();
        is_rar5 = false;
        entries.clear();
        page_idx.clear();
        last_error.clear();
        error.clear();
        error_kind = LoadErrorKind::None;
        page_truncated = false;
        comic_info = BookComicInfo();
        page_cache.clear();
        cache_bytes = 0;
        run.unpacker.reset();
        run.active = false;
        run.next_k = 0;
        run.run_start = 0;
        run.unpack_calls = 0;
        run.gate.reset();
        entry_page.clear();
        package = OCFPackage();
        spine.clear();
    }

    // 按偏移取一段到头块临时缓冲；返回指针在下次 fetch 前有效（解析全程持锁）。
    bool fetch(uint64_t off, uint64_t len, const uint8_t*& p) const {
        if (!file.range_ok(off, len)) { p = nullptr; return false; }
        scratch_.resize(static_cast<size_t>(len));
        if (!file.read_at(off, scratch_.data(), static_cast<size_t>(len))) {
            p = nullptr; return false;
        }
        p = scratch_.data();
        return true;
    }

    // ---------- RAR4 ----------
    bool parse_rar4() {
        uint64_t pos = 7;
        while (pos + 7 <= file_size_) {
            const uint8_t* bh = nullptr;
            if (!fetch(pos, 7, bh)) break;
            const uint16_t crc = static_cast<uint16_t>(bh[0] | (bh[1] << 8));
            (void)crc;
            const uint8_t type = bh[2];
            const uint16_t flags = static_cast<uint16_t>(bh[3] | (bh[4] << 8));
            const uint16_t head_size = static_cast<uint16_t>(bh[5] | (bh[6] << 8));
            if (head_size < 7) break;

            if (type == 0x7B) break;               // END 块

            const uint64_t next = pos + head_size;

            uint64_t data_skip = 0;                // 头后压缩数据区大小
            if (type == 0x74) {                    // 文件头
                const uint8_t* fh = nullptr;
                if (!fetch(pos + 7, head_size - 7, fh)) break;
                const uint64_t avail = head_size - 7;
                if (avail < 25) break;
                auto u32 = [&](uint64_t at) {
                    return static_cast<uint32_t>(fh[at]) | (uint32_t(fh[at+1]) << 8) |
                           (uint32_t(fh[at+2]) << 16) | (uint32_t(fh[at+3]) << 24);
                };
                // 布局（unrar FILE_HEAD/SIZEOF_FILEHEAD3=7+25，紧接 7 字节块头）：
                // pack(4) unp(4) host(1) crc(4) ftime(4) ver(1) method(1)
                // name_size(2) attr(4) → 共 25 字节，其后才是可选段与文件名
                uint64_t hpack = u32(0);
                uint64_t hunp = u32(4);
                const uint8_t ver = fh[17];
                const uint8_t method = fh[18];
                const uint16_t name_size = static_cast<uint16_t>(fh[19] | (fh[20] << 8));
                const uint32_t attr = u32(21);
                uint64_t p = 25;                   // 名字起点：25 字节固定段之后

                if (flags & 0x0100) {              // 大文件：高 32 位
                    if (p + 8 > avail) break;
                    hpack |= static_cast<uint64_t>(u32(25)) << 32;
                    hunp |= static_cast<uint64_t>(u32(29)) << 32;
                    p = 33;
                }
                if (name_size == 0 || p + name_size > avail) break;
                const std::string raw_name(reinterpret_cast<const char*>(fh + p), name_size);
                p += name_size;
                const bool has_salt = (flags & 0x0400) != 0;
                if (has_salt) p += 8;              // salt（加密文件）
                (void)p;

                Entry e;
                // RAR4 文件名为本地代码页（中文系统 GBK），转 UTF-8
                e.name = ansi_to_utf8(raw_name);
                e.pack_off = next;                 // 数据紧跟头部
                e.pack_size = hpack;
                e.unp_size = hunp;
                e.method = method;
                e.unpver = ver;
                e.is_dir = (attr & 0x10) != 0;     // Win 目录位
                e.solid = (flags & 0x0010) != 0;   // RAR4：标在“续接条目”上
                e.encrypted = has_salt || (flags & 0x0004) != 0;
                // 窗口尺寸：flags bit5-7（unrar WinSize=0x10000<<bits，0xe0=目录）
                const uint8_t dictbits = static_cast<uint8_t>((flags >> 5) & 0x07);
                e.dict_size = static_cast<uint32_t>(dictbits < 7 ? 0x10000ull << dictbits : 0);
                if (!e.is_dir && e.pack_size > 0 &&
                    e.pack_size <= file_size_ - e.pack_off) {
                    entries.push_back(std::move(e));
                    if (entries.size() > CBR_MAX_PAGES * 4) break;
                }
                data_skip = hpack;                 // unrar: NextBlockPos+=PackSize
            }
            else if (type == 0x7A && head_size >= 11) {   // 服务头同布局（unrar 同分支加 PackSize）
                const uint8_t* sh = nullptr;
                if (!fetch(pos + 7, head_size - 7, sh)) break;
                data_skip = static_cast<uint64_t>(sh[0]) | (uint64_t(sh[1]) << 8) |
                            (uint64_t(sh[2]) << 16) | (uint64_t(sh[3]) << 24);
            }

            // 下一块 = 本头 + 数据区（数据区不计入 head_size；回绕由 while 条件拦截）
            pos = next + data_skip;
            if (pos < next) break;                 // uint64 回绕防御
        }
        return !entries.empty();
    }

    // ---------- RAR5 ----------
    // 规范（rarlab technote）：head_size 从 type 字段起算到头末尾（不含 crc32 与数据区）；
    // 文件块 type=2；file_flags 0x0001 目录 / 0x0002 mtime / 0x0004 crc32；
    // comp_info 恒存在（vint）：bit0-5 版本，bit6 solid，bit7-9 方法（0=store），
    // bit10-14 字典 N（字典 = 0x20000 << N，即 128KB<<N）；对照 unrar/libarchive 的
    // GET_VALUE 解码：method=(ci>>7)&7，dict=0x20000<<((ci>>10)&0xF)。
    // host OS 恒存在；加密记录 extra type=0x01。
    bool parse_rar5() {
        uint64_t pos = 8;
        bool archive_solid = false;
        while (pos + 5 <= file_size_) {
            // 每个头块先取一个窗口（头块通常很小）；头长度解码后若超出窗口再按头末尾补读。
            std::vector<uint8_t> hdr;
            const uint64_t win = std::min<uint64_t>(file_size_ - pos, 65536);
            hdr = file.read_vec(pos, win);
            if (hdr.size() < 5) break;
            uint64_t lp = 4;                          // 跳过 crc32（局部偏移）
            uint64_t head_size = 0, head_type = 0, head_flags = 0, extra_size = 0, data_size = 0;
            if (!read_vint(hdr.data(), hdr.size(), lp, head_size)) break;
            if (head_size < 3 || lp > hdr.size()) break;
            uint64_t head_end_local = lp + head_size;   // 头末尾（含 extra 区，局部偏移）
            if (head_end_local > hdr.size()) {
                // 头跨出初始窗口：按头末尾整体补读
                hdr = file.read_vec(pos, head_end_local);
                if (hdr.size() != head_end_local) break;
            }
            const uint64_t head_end = pos + head_end_local;
            if (head_end > file_size_) break;
            if (!read_vint(hdr.data(), head_end_local, lp, head_type)) break;
            if (!read_vint(hdr.data(), head_end_local, lp, head_flags)) break;
            if (head_flags & 0x0001) { if (!read_vint(hdr.data(), head_end_local, lp, extra_size)) break; }
            if (head_flags & 0x0002) { if (!read_vint(hdr.data(), head_end_local, lp, data_size)) break; }

            if (head_type == 1) {              // 主头：solid 标志
                uint64_t arch_flags = 0;
                if (read_vint(hdr.data(), head_end_local, lp, arch_flags) && (arch_flags & 0x0004))
                    archive_solid = true;
            }
            else if (head_type == 2) {         // 文件头
                // extra_size 由文件提供：先校验它落在头内，否则 head_end - extra_size
                // 下溢成巨大值，后续 read_vint 的 limit 失效（QA P0-1）。
                if (extra_size > head_size || extra_size > head_end_local - lp) break;
                const uint64_t body_end = head_end_local - extra_size;   // 主体结束（extra 前）
                if (body_end < lp || body_end > hdr.size()) break;
                uint64_t q = lp;
                uint64_t ff = 0, unp_size = 0, attr = 0, comp_info = 0, host = 0;
                if (!read_vint(hdr.data(), body_end, q, ff)) break;
                if (!read_vint(hdr.data(), body_end, q, unp_size)) break;
                if (!read_vint(hdr.data(), body_end, q, attr)) break;
                (void)attr;
                if (ff & 0x0002) { if (q > body_end || body_end - q < 4) break; q += 4; }   // mtime
                if (ff & 0x0004) { if (q > body_end || body_end - q < 4) break; q += 4; }   // crc32
                if (!read_vint(hdr.data(), body_end, q, comp_info)) break;   // 恒存在
                if (!read_vint(hdr.data(), body_end, q, host)) break;        // host OS（忽略值）
                (void)host;
                uint64_t name_len = 0;
                if (!read_vint(hdr.data(), body_end, q, name_len)) break;
                // 无溢出比较：q <= body_end 已由 read_vint 保证
                if (name_len == 0 || q > body_end || name_len > body_end - q) break;

                Entry e;
                e.name.assign(reinterpret_cast<const char*>(hdr.data() + q),
                              static_cast<size_t>(name_len));   // RAR5 名为 UTF-8
                e.unp_size = unp_size;
                e.pack_off = head_end;             // 数据区紧随头块
                e.pack_size = data_size;
                e.method = static_cast<uint8_t>((comp_info >> 7) & 0x07);
                const uint64_t ver = comp_info & 0x3F;
                e.unpver = (ver == 0) ? 50 : (ver == 1 ? 70 : -1);
                e.solid = archive_solid || (comp_info & 0x40) != 0;
                e.is_dir = (ff & 0x0001) != 0;
                const uint64_t dict_n = (comp_info >> 10) & 0x0F;
                e.dict_size = (dict_n <= 20) ? static_cast<uint32_t>(0x20000ull << dict_n) : 0;

                // extra 区：加密记录（type 0x01）
                if (extra_size > 0 && extra_size <= head_size) {
                    const uint64_t es = head_end_local - extra_size;
                    uint64_t ep = es;
                    while (ep + 2 <= head_end_local) {
                        uint64_t t = 0, sz = 0;
                        if (!read_vint(hdr.data(), head_end_local, ep, t)) break;
                        if (!read_vint(hdr.data(), head_end_local, ep, sz)) break;
                        if (t == 0x01) e.encrypted = true;   // file encryption record
                        if (sz > head_end_local - ep) break;
                        ep += sz;
                    }
                }
                if (!e.is_dir && e.pack_size > 0 &&
                    e.pack_size <= file_size_ - e.pack_off) {
                    entries.push_back(std::move(e));
                    if (entries.size() > CBR_MAX_PAGES * 4) break;
                }
            }

            // 数据区必须落在文件内（防 head_end + data_size 回绕后死循环）
            if (data_size > file_size_ - head_end) break;
            pos = head_end + data_size;        // 下一块（数据区不计入 head_size）
            if (head_type == 5) break;         // END 块
        }
        return !entries.empty();
    }

    // 插入页缓存（有界，按页号近似 LRU 淘汰）；protect 页本次不被淘汰。
    void cache_insert(size_t page, std::vector<uint8_t>&& raw, size_t protect) {
        if (raw.empty() || raw.size() >= CBR_PAGE_CACHE) return;   // 超大页不入库
        auto it = page_cache.find(page);
        if (it != page_cache.end()) {
            cache_bytes -= it->second.size();
            it->second = std::move(raw);
        } else {
            it = page_cache.emplace(page, std::move(raw)).first;
        }
        cache_bytes += it->second.size();
        while (cache_bytes > CBR_PAGE_CACHE && page_cache.size() > 1) {
            auto victim = page_cache.begin();
            if (victim->first == protect) ++victim;
            if (victim == page_cache.end()) break;
            cache_bytes -= victim->second.size();
            page_cache.erase(victim);
        }
    }

    // ---------- 条目解压（含 solid 顺序链推进） ----------
    std::vector<uint8_t> decode_entry(size_t idx) {
        std::vector<uint8_t> out;
        if (idx >= entries.size()) return out;
        const Entry& e = entries[idx];
        if (e.encrypted) { last_error = "encrypted"; return out; }

        const bool store = (is_rar5 && e.method == 0) || (!is_rar5 && e.method == 0x30);
        if (store) {
            if (e.pack_size > CBR_MAX_ENTRY) { last_error = "too_large"; return out; }
            out = file.read_vec(e.pack_off, e.pack_size);
            if (out.empty()) { last_error = "range"; out.clear(); }
            return out;
        }

        if (e.unp_size > CBR_MAX_ENTRY) { last_error = "too_large"; return out; }

        // solid 链：RAR4/RAR5 的 solid 标志都标在“续接条目”上（= 依赖前一条），
        // 从 idx 向前回退：当前条目带 solid 位说明它续接 run_start-1，须把前一条
        // 纳入链（RAR4 首条 fresh 不带位，RAR5 每条都带位，语义一致）。
        // 旧实现回看 entries[run_start-1].solid，会把第 2 条当作 fresh 起点（差一）。
        size_t run_start = idx;
        while (run_start > 0 && entries[run_start].solid) --run_start;

        // solid 链检查点：同一链、目标在已解位置之后 → 从 run.next_k 续解（窗口
        // 状态保留）；换链/回退/上次失败则重建解包器从链首开始。旧实现每次都从
        // 链首重解并在中间条目丢弃产物，顺序读 N 页 = O(N²) 次解压。
        if (!run.active || run.run_start != run_start || run.next_k > idx) {
            run.unpacker = std::make_unique<rarx::RarUnpacker>();
            run.run_start = run_start;
            run.next_k = run_start;
            // solid 链跨条目累计闸门：中间条目也计入解压放大（单页 512MB 上限之外
            // 再防长链累计输出/压缩比失控）；链内正常页远低于 1GiB/200:1。
            run.gate.reset();
            run.unpack_calls = 0;
            run.active = true;
        }
        if (!run.unpacker) { last_error = "init"; return out; }
        const uint64_t calls_before = run.unpack_calls;   // 诊断：本次 decode 的解压次数

        for (size_t k = run.next_k; k <= idx; ++k) {
            const Entry& ek = entries[k];
            if (ek.encrypted) { run.active = false; last_error = "encrypted"; return out; }
            if (ek.unp_size > CBR_MAX_ENTRY) { run.active = false; last_error = "too_large"; return out; }
            if (!run.gate.allow(ek.pack_size, ek.unp_size)) {
                run.active = false;
                last_error = "extract_limit"; return out;
            }
            std::vector<uint8_t> packed = file.read_vec(ek.pack_off, ek.pack_size);
            const uint8_t* sk = packed.empty() ? nullptr : packed.data();
            if (!sk) { run.active = false; last_error = "range"; return out; }
            if (k > run.run_start) run.unpacker->begin_next_entry();   // 保留窗口状态

            // 逐条目按各自真实 unpacked_size init（用法与 data/rartest.cpp 一致）：
            // 此前整条 solid 链只在循环外 init 一次并沿用目标页尺寸，中间条目按错误
            // 尺寸截停/校验而失败；solid 延续时 init() 保留窗口/表状态，仅复位条目级
            // 状态（r4 标志缓冲/r5 滤波器）并把输出上限与校验基准换成 ek.unp_size。
            rarx::UnpackParams params{};
            params.unpver = ek.unpver;
            params.method = ek.method;
            params.unpacked_size = ek.unp_size;
            params.packed_size = ek.pack_size;
            // solid 链沿用链首（锚点）的窗口尺寸（unrar：Solid 块所有文件共用窗口）
            params.dict_size = (k == run.run_start) ? ek.dict_size : entries[run.run_start].dict_size;
            params.is_solid = ek.solid;
            if (!run.unpacker->init(params)) {
                last_error = run.unpacker->error().empty() ? "init" : run.unpacker->error();
                if (cbr_dbg_enabled())
                    std::fprintf(stderr, "[CBR] init fail v%d m%u k=%zu: %s\n",
                                 ek.unpver, ek.method, k, last_error.c_str());
                run.active = false;
                return out;
            }

            std::vector<uint8_t> sink;
            std::vector<uint8_t>* dst = (k == idx) ? &out : &sink;
            ++run.unpack_calls;
            if (!run.unpacker->unpack(sk, static_cast<size_t>(ek.pack_size), *dst) ||
                dst->size() != static_cast<size_t>(ek.unp_size)) {
                last_error = run.unpacker->error().empty() ? "unpack" : run.unpacker->error();
                if (cbr_dbg_enabled())
                    std::fprintf(stderr, "[CBR] unpack fail v%d m%u pack=%llu unp=%llu got=%zu: %s\n",
                                 ek.unpver, ek.method, (unsigned long long)ek.pack_size,
                                 (unsigned long long)ek.unp_size, dst->size(), last_error.c_str());
                run.active = false;
                return {};
            }
            run.gate.commit(ek.pack_size, ek.unp_size);
            run.next_k = k + 1;
            // 中间 solid 条目：解压产物若有对应页则入有界 LRU（回退翻页免重解），
            // 否则丢弃。缓存预算见 CBR_PAGE_CACHE（256MB）。
            if (k != idx) {
                const int pg = (k < entry_page.size()) ? entry_page[k] : -1;
                if (pg >= 0) cache_insert(static_cast<size_t>(pg), std::move(sink),
                                          static_cast<size_t>(pg));
            }
        }
        if (cbr_dbg_enabled())
            std::fprintf(stderr,
                         "[CBR] decode entry=%zu run=%zu+%zu unpack_calls=%llu (run total %llu)\n",
                         idx, run.run_start, run.next_k - run.run_start,
                         (unsigned long long)(run.unpack_calls - calls_before),
                         (unsigned long long)run.unpack_calls);
        return out;
    }

    // ---------- 页读取（带 LRU 缓存） ----------
    std::vector<uint8_t> get_page(size_t page) {
        auto it = page_cache.find(page);
        if (it != page_cache.end()) return it->second;
        if (page >= page_idx.size()) return {};

        std::vector<uint8_t> raw = decode_entry(page_idx[page]);
        if (raw.empty()) return {};

        // 单页已达/超过整页缓存上限：入库即被逐出、返回空（旧行为），故不缓存直接返回；
        // 下次访问重新解压（畸形超大页不占缓存、也不返回空白）。
        if (raw.size() >= CBR_PAGE_CACHE) return raw;

        // 淘汰最久未用（按页号最小近似）：但绝不淘汰本次刚插入的页——否则往回跳到
        // 更小页号且缓存已满时，会把请求页自己逐出，随后 find 落空返回空白页。
        cache_insert(page, std::move(raw), page);
        it = page_cache.find(page);
        if (it == page_cache.end()) return {};
        return it->second;
    }
};

CBRBook::CBRBook() : impl(std::make_unique<Impl>()) {}
CBRBook::~CBRBook() = default;

// ==================== 加载 ====================

bool CBRBook::load(const std::string& path) {
    std::lock_guard<std::mutex> lk(impl->mtx);
    impl->clear_state();
    if (path.empty()) {
        impl->error = "文件路径为空";
        impl->error_kind = LoadErrorKind::NotFound;
        return false;
    }
    const std::string path8 = path;   // 入参即 UTF-8，内部统一 UTF-8 保存

    if (!impl->file.open(path8)) {
        impl->error = "无法打开 CBR 文件（不存在或没有读取权限）：" + path8;
        impl->error_kind = LoadErrorKind::NotFound;
        return false;
    }
    impl->file_size_ = impl->file.size();
    if (impl->file_size_ < 16) {   // 容器大小上限已取消（按需加载口径）
        impl->file.close();
        impl->error = "文件过小，不是有效的 RAR 容器";
        impl->error_kind = LoadErrorKind::Corrupt;
        return false;
    }

    uint8_t magic[7];
    if (!impl->file.read_at(0, magic, 7)) {
        impl->file.close();
        impl->error = "无法读取 RAR 容器头（文件读取失败）";
        impl->error_kind = LoadErrorKind::Io;
        return false;
    }
    if (std::memcmp(magic, "Rar!\x1a\x07\x01", 7) == 0) {
        impl->is_rar5 = true;
        if (!impl->parse_rar5()) {
            impl->file.close();
            impl->error = "RAR5 容器结构解析失败（文件损坏或非标准压缩包）";
            impl->error_kind = LoadErrorKind::Corrupt;
            return false;
        }
    } else if (std::memcmp(magic, "Rar!\x1a\x07\x00", 7) == 0) {
        impl->is_rar5 = false;
        if (!impl->parse_rar4()) {
            impl->file.close();
            impl->error = "RAR4 容器结构解析失败（文件损坏或非标准压缩包）";
            impl->error_kind = LoadErrorKind::Corrupt;
            return false;
        }
    } else {
        impl->file.close();
        impl->error = "不是受支持的 RAR 容器（仅支持 RAR4/RAR5）";
        impl->error_kind = LoadErrorKind::Corrupt;
        return false;
    }

    openstage::mark_unpacked();   // 解包段：RAR 索引解析完成，以下进入页表构建
    // 收集图像页
    for (uint32_t i = 0; i < impl->entries.size(); ++i) {
        const std::string lower = bookutil::ascii_lower(impl->entries[i].name);
        if (lower.find("__macosx/") != std::string::npos) continue;
        if (!is_image_name(lower)) continue;
        impl->page_idx.push_back(i);
        if (impl->page_idx.size() >= CBR_MAX_PAGES) break;
    }
    if (impl->page_idx.size() >= CBR_MAX_PAGES) impl->page_truncated = true;
    // ComicInfo.xml：可选元数据；条目可能是 store 也可能是压缩/solid 链，
    // 走与取页相同的 decode_entry（≤1MB 才读，失败静默忽略）。
    for (uint32_t i = 0; i < impl->entries.size(); ++i) {
        std::string lc = bookutil::ascii_lower(impl->entries[i].name);
        if (lc.size() < 14 || lc.compare(lc.size() - 14, 14, "comicinfo.xml") != 0) continue;
        // solid/加密条目跳过：读它会把解包链状态推到中途，影响后续取页的检查点。
        if (impl->entries[i].solid || impl->entries[i].encrypted) break;
        std::vector<uint8_t> raw = impl->decode_entry(static_cast<size_t>(i));
        if (raw.empty() || raw.size() > 1024 * 1024) break;
        const std::string xml(reinterpret_cast<const char*>(raw.data()), raw.size());
        bookutil::parse_comic_info(bookutil::comic_xml_to_utf8(xml), impl->comic_info);
        break;
    }
    std::sort(impl->page_idx.begin(), impl->page_idx.end(),
              [this](uint32_t a, uint32_t b) {
                  return natural_less(impl->entries[a].name, impl->entries[b].name);
              });
    if (impl->page_idx.empty()) {
        impl->error = "RAR 中没有可显示的图像页面（不是漫画压缩包或内容损坏）";
        impl->error_kind = LoadErrorKind::Corrupt;
        return false;
    }
    // solid 链检查点回填中间页缓存用：entries 下标 → 页号
    impl->entry_page.assign(impl->entries.size(), -1);
    for (size_t p = 0; p < impl->page_idx.size(); ++p)
        impl->entry_page[impl->page_idx[p]] = static_cast<int>(p);

    impl->book_path = path8;
    const size_t slash = path8.find_last_of("/\\");
    impl->current_dir = (slash != std::string::npos)
        ? path8.substr(0, slash + 1) : "./";

    std::string name = path8;
    const size_t ps = name.find_last_of("/\\");
    if (ps != std::string::npos) name = name.substr(ps + 1);
    const size_t dot = name.find_last_of('.');
    impl->title = (dot != std::string::npos) ? name.substr(0, dot) : name;

    // OCF/spine/toc（同 CBZ 模式）
    impl->package.rootfile = path8;
    impl->package.opf_dir = impl->current_dir;
    impl->package.version = impl->is_rar5 ? "RAR5" : "RAR4";
    impl->package.meta["dc:title"] = impl->title;

    OCFItem main_item;
    main_item.id = "cbr_main";
    main_item.href = name;
    main_item.media_type = "application/vnd.comicbook-rar";
    impl->package.manifest.push_back(std::move(main_item));

    for (size_t i = 0; i < impl->page_idx.size(); ++i) {
        const std::string id = "p" + std::to_string(i + 1);
        OCFItem it;
        it.id = id;
        it.href = "#" + id;
        it.media_type = "image/*";
        impl->package.manifest.push_back(std::move(it));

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
    impl->package.toc.push_back(std::move(nav));
    impl->package.toc_path = "#toc";
    booktoc::resolve_targets(impl->package.toc, impl->package.spine);
    impl->loaded = true;
    return true;
}

std::string CBRBook::get_error() {
    std::lock_guard<std::mutex> lk(impl->mtx);
    return impl->error;
}

LoadErrorKind CBRBook::load_error_kind() const {
    std::lock_guard<std::mutex> lk(impl->mtx);
    return impl->error_kind;
}

// ==================== 页面取图 ====================

std::vector<uint8_t> CBRBook::get_binary(std::string base_url, std::string url) {
    std::lock_guard<std::mutex> lk(impl->mtx);
    (void)base_url;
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
    if (idx < 0 || idx >= static_cast<long>(impl->page_idx.size())) return {};
    return impl->get_page(static_cast<size_t>(idx));
}

std::string CBRBook::get_string(const std::string& path) {
    std::lock_guard<std::mutex> lk(impl->mtx);
    if (path.compare(0, 2, "#p") != 0) return {};
    const std::string num = path.substr(2);
    if (num.empty() || num.find_first_not_of("0123456789") != std::string::npos) return {};
    const long idx = std::atol(num.c_str());
    if (idx < 1 || idx > static_cast<long>(impl->page_idx.size())) return {};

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

std::string CBRBook::get_book_path() { return impl->book_path; }
std::string CBRBook::get_current_dir() { return impl->current_dir; }
std::string CBRBook::get_title() { return impl->title; }
std::string CBRBook::get_author() { return {}; }
std::string CBRBook::get_version() { return impl->is_rar5 ? "RAR5" : "RAR4"; }

std::string CBRBook::get_chapter_name_by_id(int spine_id) {
    if (spine_id == 0) return impl->title;
    return "";
}

BookFormatInfo CBRBook::format_info() const {
    if (!impl) return {};
    std::lock_guard<std::mutex> lk(impl->mtx);
    if (!impl->loaded) return {};
    BookFormatInfo info;
    info.format_name = "CBR";
    info.format_version = impl->is_rar5 ? "v5" : "v4";
    info.features.push_back(bookfmt::kPaged);
    info.features.push_back(bookfmt::kImageOnly);
    info.features.push_back(bookfmt::kCompression);
    size_t encrypted = 0, solid = 0;
    for (const auto& e : impl->entries) {
        if (e.encrypted) ++encrypted;
        if (e.solid) ++solid;
    }
    if (encrypted) info.features.push_back(bookfmt::kEncryption);
    if (!impl->title.empty()) info.features.push_back(bookfmt::kMetadata);

    info.raw_info["rar_version"] = impl->is_rar5 ? "RAR5" : "RAR4";
    info.raw_info["page_count"] = std::to_string(impl->page_idx.size());
    if (impl->page_truncated) info.raw_info["pages_truncated"] = "1";
    if (impl->comic_info.present) {
        info.raw_info["comicinfo"] = "1";
        if (!impl->comic_info.series.empty()) info.raw_info["series"] = impl->comic_info.series;
        if (!impl->comic_info.volume.empty()) info.raw_info["volume"] = impl->comic_info.volume;
        if (!impl->comic_info.number.empty()) info.raw_info["number"] = impl->comic_info.number;
        if (impl->comic_info.manga_hint != 0)
            info.raw_info["manga"] = impl->comic_info.manga_hint > 0 ? "rtl" : "ltr";
    }
    info.raw_info["archive_entries"] = std::to_string(impl->entries.size());
    info.raw_info["encrypted_entries"] = std::to_string(encrypted);
    info.raw_info["solid_entries"] = std::to_string(solid);
    if (!impl->title.empty()) info.raw_info["title"] = impl->title;
    return info;
}

const BookComicInfo& CBRBook::get_comic_info() const { return impl->comic_info; }

const std::vector<OCFRef>& CBRBook::get_spine() const { return impl->spine; }
const OCFPackage& CBRBook::get_ocf_package() const { return impl->package; }

void CBRBook::clear() { std::lock_guard<std::mutex> lk(impl->mtx); impl->clear_state(); }

std::string CBRBook::resolve_path(std::string base_url, std::string href) {
    (void)href;
    return base_url;   // 自包含，无外部资源
}
