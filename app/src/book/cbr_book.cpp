#include "cbr_book.h"
#include "rar_unpack.h"
#include "text_util.h"
#include <cstdlib>
#include <fstream>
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

    // 图像条目判定
    bool is_image_name(const std::string& name) {
        const size_t dot = name.find_last_of('.');
        if (dot == std::string::npos) return false;
        std::string ext = bookutil::ascii_lower(name.substr(dot));
        return ext == ".jpg" || ext == ".jpeg" || ext == ".png" ||
               ext == ".bmp" || ext == ".gif" || ext == ".webp";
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
    std::vector<uint8_t> data;         // 整个文件
    bool is_rar5 = false;
    std::vector<Entry> entries;
    std::vector<uint32_t> page_idx;    // 页序 → entries 下标
    std::string last_error;

    // 已解压页缓存（LRU）
    std::map<size_t, std::vector<uint8_t>> page_cache;
    size_t cache_bytes = 0;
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

    void clear_state() {
        book_path.clear();
        current_dir.clear();
        title.clear();
        data.clear();
        data.shrink_to_fit();
        is_rar5 = false;
        entries.clear();
        page_idx.clear();
        last_error.clear();
        page_cache.clear();
        cache_bytes = 0;
        package = OCFPackage();
        spine.clear();
    }

    bool fetch(uint64_t off, uint64_t len, const uint8_t*& p) const {
        if (off > data.size() || len > data.size() - off) return false;
        p = data.data() + off;
        return true;
    }

    // ---------- RAR4 ----------
    bool parse_rar4() {
        uint64_t pos = 7;
        while (pos + 7 <= data.size()) {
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
                    e.pack_size <= data.size() - e.pack_off) {
                    entries.push_back(std::move(e));
                    if (entries.size() > CBR_MAX_PAGES * 4) break;
                }
                data_skip = hpack;                 // unrar: NextBlockPos+=PackSize
            }
            else if (type == 0x7A && head_size >= 11) {   // 服务头同布局（unrar 同分支加 PackSize）
                data_skip = static_cast<uint64_t>(bh[7]) | (uint64_t(bh[8]) << 8) |
                            (uint64_t(bh[9]) << 16) | (uint64_t(bh[10]) << 24);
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
        while (pos + 5 <= data.size()) {
            const uint64_t blk_start = pos;
            uint64_t p = pos + 4;                      // 跳过 crc32
            uint64_t head_size = 0, head_type = 0, head_flags = 0, extra_size = 0, data_size = 0;
            if (!read_vint(data.data(), data.size(), p, head_size)) break;
            if (head_size < 3 || p > data.size()) break;
            const uint64_t head_end = p + head_size;   // 头末尾（含 extra 区）
            if (head_end > data.size()) break;
            if (!read_vint(data.data(), head_end, p, head_type)) break;
            if (!read_vint(data.data(), head_end, p, head_flags)) break;
            if (head_flags & 0x0001) { if (!read_vint(data.data(), head_end, p, extra_size)) break; }
            if (head_flags & 0x0002) { if (!read_vint(data.data(), head_end, p, data_size)) break; }

            if (head_type == 1) {              // 主头：solid 标志
                uint64_t arch_flags = 0;
                if (read_vint(data.data(), head_end, p, arch_flags) && (arch_flags & 0x0004))
                    archive_solid = true;
            }
            else if (head_type == 2) {         // 文件头
                // extra_size 由文件提供：先校验它落在头内，否则 head_end - extra_size
                // 下溢成巨大值，后续 read_vint 的 limit 失效（QA P0-1）。
                if (extra_size > head_size || extra_size > head_end - p) break;
                const uint64_t body_end = head_end - extra_size;   // 主体结束（extra 前）
                if (body_end < p || body_end > data.size()) break;
                uint64_t q = p;
                uint64_t ff = 0, unp_size = 0, attr = 0, comp_info = 0, host = 0;
                if (!read_vint(data.data(), body_end, q, ff)) break;
                if (!read_vint(data.data(), body_end, q, unp_size)) break;
                if (!read_vint(data.data(), body_end, q, attr)) break;
                (void)attr;
                if (ff & 0x0002) { if (q > body_end || body_end - q < 4) break; q += 4; }   // mtime
                if (ff & 0x0004) { if (q > body_end || body_end - q < 4) break; q += 4; }   // crc32
                if (!read_vint(data.data(), body_end, q, comp_info)) break;   // 恒存在
                if (!read_vint(data.data(), body_end, q, host)) break;        // host OS（忽略值）
                (void)host;
                uint64_t name_len = 0;
                if (!read_vint(data.data(), body_end, q, name_len)) break;
                // 无溢出比较：q <= body_end 已由 read_vint 保证
                if (name_len == 0 || q > body_end || name_len > body_end - q) break;

                Entry e;
                e.name.assign(reinterpret_cast<const char*>(data.data() + q),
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
                    const uint64_t es = head_end - extra_size;
                    uint64_t ep = es;
                    while (ep + 2 <= head_end) {
                        uint64_t t = 0, sz = 0;
                        if (!read_vint(data.data(), head_end, ep, t)) break;
                        if (!read_vint(data.data(), head_end, ep, sz)) break;
                        if (t == 0x01) e.encrypted = true;   // file encryption record
                        if (sz > head_end - ep) break;
                        ep += sz;
                    }
                }
                if (!e.is_dir && e.pack_size > 0 &&
                    e.pack_size <= data.size() - e.pack_off) {
                    entries.push_back(std::move(e));
                    if (entries.size() > CBR_MAX_PAGES * 4) break;
                }
            }

            // 数据区必须落在文件内（防 head_end + data_size 回绕后死循环）
            if (data_size > data.size() - head_end) break;
            pos = head_end + data_size;        // 下一块（数据区不计入 head_size）
            if (head_type == 5) break;         // END 块
        }
        return !entries.empty();
    }

    // ---------- 条目解压（含 solid 顺序链推进） ----------
    std::vector<uint8_t> decode_entry(size_t idx) {
        std::vector<uint8_t> out;
        if (idx >= entries.size()) return out;
        const Entry& e = entries[idx];
        if (e.encrypted) { last_error = "encrypted"; return out; }

        const uint8_t* src = nullptr;
        if (!fetch(e.pack_off, e.pack_size, src)) { last_error = "range"; return out; }

        const bool store = (is_rar5 && e.method == 0) || (!is_rar5 && e.method == 0x30);
        if (store) {
            if (e.pack_size > CBR_MAX_ENTRY) { last_error = "too_large"; return out; }
            out.assign(src, src + static_cast<size_t>(e.pack_size));
            return out;
        }

        if (e.unp_size > CBR_MAX_ENTRY) { last_error = "too_large"; return out; }

        // solid 链：RAR4/RAR5 的 solid 标志都标在“续接条目”上（= 依赖前一条），
        // 从 idx 向前回退：当前条目带 solid 位说明它续接 run_start-1，须把前一条
        // 纳入链（RAR4 首条 fresh 不带位，RAR5 每条都带位，语义一致）。
        // 旧实现回看 entries[run_start-1].solid，会把第 2 条当作 fresh 起点（差一）。
        size_t run_start = idx;
        while (run_start > 0 && entries[run_start].solid) --run_start;

        rarx::RarUnpacker unpack;

        for (size_t k = run_start; k <= idx; ++k) {
            const Entry& ek = entries[k];
            if (ek.encrypted) { last_error = "encrypted"; return out; }
            if (ek.unp_size > CBR_MAX_ENTRY) { last_error = "too_large"; return out; }
            const uint8_t* sk = nullptr;
            if (!fetch(ek.pack_off, ek.pack_size, sk)) { last_error = "range"; return out; }
            if (k > run_start) unpack.begin_next_entry();   // solid 链：保留窗口状态

            // 逐条目按各自真实 unpacked_size init（用法与 testdata/rartest.cpp 一致）：
            // 此前整条 solid 链只在循环外 init 一次并沿用目标页尺寸，中间条目按错误
            // 尺寸截停/校验而失败；solid 延续时 init() 保留窗口/表状态，仅复位条目级
            // 状态（r4 标志缓冲/r5 滤波器）并把输出上限与校验基准换成 ek.unp_size。
            rarx::UnpackParams params{};
            params.unpver = ek.unpver;
            params.method = ek.method;
            params.unpacked_size = ek.unp_size;
            params.packed_size = ek.pack_size;
            // solid 链沿用链首（锚点）的窗口尺寸（unrar：Solid 块所有文件共用窗口）
            params.dict_size = (k == run_start) ? ek.dict_size : entries[run_start].dict_size;
            params.is_solid = ek.solid;
            if (!unpack.init(params)) {
                last_error = unpack.error().empty() ? "init" : unpack.error();
                if (cbr_dbg_enabled())
                    std::fprintf(stderr, "[CBR] init fail v%d m%u k=%zu: %s\n",
                                 ek.unpver, ek.method, k, last_error.c_str());
                return out;
            }

            if (k == idx) {
                if (!unpack.unpack(sk, static_cast<size_t>(ek.pack_size), out) ||
                    out.size() != static_cast<size_t>(ek.unp_size)) {
                    last_error = unpack.error().empty() ? "unpack" : unpack.error();
                    if (cbr_dbg_enabled())
                        std::fprintf(stderr, "[CBR] unpack fail v%d m%u pack=%llu unp=%llu got=%zu: %s\n",
                                     ek.unpver, ek.method, (unsigned long long)ek.pack_size,
                                     (unsigned long long)ek.unp_size, out.size(), last_error.c_str());
                    return {};
                }
            } else {
                // 中间 solid 条目：解压后丢弃（避免递归缓存）
                std::vector<uint8_t> sink;
                if (!unpack.unpack(sk, static_cast<size_t>(ek.pack_size), sink)) {
                    last_error = unpack.error().empty() ? "unpack_mid" : unpack.error();
                    return {};
                }
            }
        }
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

        cache_bytes += raw.size();
        page_cache.emplace(page, std::move(raw));
        while (cache_bytes > CBR_PAGE_CACHE && !page_cache.empty()) {
            auto victim = page_cache.begin();
            // 不淘汰当前请求页附近内容：简单按页号淘汰最旧
            cache_bytes -= victim->second.size();
            page_cache.erase(victim);
        }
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
    if (path.empty()) return false;
    const std::string path8 = path;   // 入参即 UTF-8，内部统一 UTF-8 保存

    std::ifstream f(bookutil::os_path(path8), std::ios::binary | std::ios::ate);   // Win=宽路径 / POSIX=UTF-8 字节透传
    if (!f) return false;
    const std::streamoff fsz = f.tellg();
    if (fsz <= 0) return false;   // 容器大小上限已取消（按需加载口径）
    f.seekg(0, std::ios::beg);
    impl->data.resize(static_cast<size_t>(fsz));
    f.read(reinterpret_cast<char*>(impl->data.data()), fsz);
    if (!f || impl->data.size() < 16) return false;

    if (std::memcmp(impl->data.data(), "Rar!\x1a\x07\x01", 7) == 0) {
        impl->is_rar5 = true;
        if (!impl->parse_rar5()) return false;
    } else if (std::memcmp(impl->data.data(), "Rar!\x1a\x07\x00", 7) == 0) {
        impl->is_rar5 = false;
        if (!impl->parse_rar4()) return false;
    } else {
        return false;
    }

    // 收集图像页
    for (uint32_t i = 0; i < impl->entries.size(); ++i) {
        const std::string lower = bookutil::ascii_lower(impl->entries[i].name);
        if (lower.find("__macosx/") != std::string::npos) continue;
        if (!is_image_name(lower)) continue;
        impl->page_idx.push_back(i);
        if (impl->page_idx.size() >= CBR_MAX_PAGES) break;
    }
    std::sort(impl->page_idx.begin(), impl->page_idx.end(),
              [this](uint32_t a, uint32_t b) {
                  return natural_less(impl->entries[a].name, impl->entries[b].name);
              });
    if (impl->page_idx.empty()) return false;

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
    return true;
}

// ==================== 页面取图 ====================

std::vector<uint8_t> CBRBook::get_binary(std::string base_url, std::string url) {
    std::lock_guard<std::mutex> lk(impl->mtx);
    (void)base_url;
    if (url.compare(0, 5, "#img=") != 0) return {};
    const std::string num = url.substr(5);
    if (num.empty() || num.find_first_not_of("0123456789") != std::string::npos) return {};
    const long idx = std::atol(num.c_str()) - 1;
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

std::vector<OCFRef>& CBRBook::get_spine() { return impl->spine; }
OCFPackage& CBRBook::get_ocf_package() { return impl->package; }

void CBRBook::clear() { std::lock_guard<std::mutex> lk(impl->mtx); impl->clear_state(); }

std::string CBRBook::resolve_path(std::string base_url, std::string href) {
    (void)href;
    return base_url;   // 自包含，无外部资源
}
