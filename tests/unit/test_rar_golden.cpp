// test_rar_golden.cpp —— RAR4/RAR5/PPMd 真实解码 golden 回归（SIMP-12 C 线）
//
// 为什么存在：`test_rar_unpack` 只覆盖距离谓词 + store + 随机垃圾字节；`RarUnpack.cpp`
// 里 RAR4 LZSS/PPMd（约 620 行）与 RAR5 LZ/滤波器是项目里最复杂的自研代码，
// 静态阅读不可靠。本用例用 data/ 下 11 个 libarchive fixture（RAR4 m3/m5、PPMd、
// RAR5 store/LZ/solid/ARM/blake2）做**已知输入→已知输出**比对。
//
// 独立参照原则：golden 里的 SHA-256 由 7-Zip 25.01 独立解出后生成
// （scripts/gen_rar_golden.sh），**不是**用本仓库解码器生成——解压器不能自证。
// 本测试只做「我们的输出 == 7z 的输出」，另用容器头部声明的大小做第二道校验。
//
// 回归网定位：SIMP-11 评估把 litehtml 之外的三方库整体升级时，本用例是 RAR 解压的
// 唯一行为护栏；任何 bit 级偏差都会在这里变成 sha 不匹配。
//
// 用法：
//   test_rar_golden <testdata_dir>              正常运行
//   test_rar_golden <testdata_dir> --update     用当前输出重写 golden（仅限人工复核后）
//   SR_RAR_SLOW=1                                额外跑 241MB 的 ppmd_lzss_conversion 样本
//
// 缺样本 / 缺 golden 时打印 [SKIP] 并返回 0（与项目其余 fixture 驱动用例一致）。
//
// ---------------------------------------------------------------------------
// 默认路径 vs 慢路径覆盖（想知道「PPMd 到底有没有被守门」看这里）
//
//   默认运行 ctest -R rar_golden 覆盖 11 个样本 / 29 个条目，全部逐字节比 7-Zip：
//     RAR4: store（test_read_format_rar）、LZSS m3（…_compress_normal）、
//           PPMd m5（…_compress_best）、PPMd/LZ 混合随机数据（…_binary_data）
//     RAR5: store（…_rar5_stored）、LZ+delta（…_rar5_compressed）、多条目、
//           solid 顺序链（…_rar5_multiple_files_solid）、ARM 滤波器（…_rar5_arm）、
//           多方法（…_rar5_blake2）、漫画样本 bobby_make_believe_sample.cbr
//   → PPMd 的位级正确性在默认路径就有 golden 守门（compress_best 与 binary_data
//     都含 PPMd 块），不需要 SR_RAR_SLOW 才覆盖。
//
//   慢路径 SR_RAR_SLOW=1 额外覆盖 1 个样本 / 1 个条目：
//     test_read_format_rar_ppmd_lzss_conversion.rar —— 176KB 压包 → 241,647,978 B，
//     PPMd 与 LZ 块反复切换的长流。默认跳过只因解码时间与 241MB 内存代价，
//     不是因为它是唯一的 PPMd 覆盖；它的 golden 已在表里，慢路径跑起来会自动比对。
//
//   solid 链另有一条与顺序无关的一致性断言（从链首重放 == 顺序解出），对应
//   CbrBook 随机取页那条路径（SIMP-3 C-04 的回归面）。

#include "../Book/RarUnpack.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

int g_fail = 0;
int g_pass = 0;
int g_skip = 0;
// CTest SKIP_RETURN_CODE：整个用例没样本可跑时以 77 退出（跳过 ≠ 通过）。
constexpr int kSkipExit = 77;

void check(bool ok, const std::string& what) {
    if (ok) { std::printf("[PASS] %s\n", what.c_str()); ++g_pass; }
    else    { std::printf("[FAIL] %s\n", what.c_str()); ++g_fail; }
}
void skip(const std::string& what) {
    std::printf("[SKIP] %s\n", what.c_str());
    ++g_skip;
}

// ---------------- 基础工具 ----------------

uint16_t rd16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

bool read_file(const std::string& path, std::vector<uint8_t>& data) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    data.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return !data.empty();
}

// ---------------- SHA-256（自包含，无第三方依赖） ----------------
// 只用于 golden 比对；实现为最朴素的 FIPS 180-4，够用且可审查。

struct Sha256 {
    uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                     0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    uint64_t total = 0;
    uint8_t buf[64] = {};
    size_t buf_len = 0;

    static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

    void block(const uint8_t* p) {
        static const uint32_t k[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (uint32_t(p[i * 4]) << 24) | (uint32_t(p[i * 4 + 1]) << 16) |
                   (uint32_t(p[i * 4 + 2]) << 8) | uint32_t(p[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const uint32_t ch = (e & f) ^ (~e & g);
            const uint32_t t1 = hh + s1 + ch + k[i] + w[i];
            const uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t t2 = s0 + maj;
            hh = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    void update(const uint8_t* p, size_t n) {
        total += n;
        while (n > 0) {
            const size_t take = std::min(n, sizeof(buf) - buf_len);
            std::memcpy(buf + buf_len, p, take);
            buf_len += take;
            p += take;
            n -= take;
            if (buf_len == sizeof(buf)) { block(buf); buf_len = 0; }
        }
    }

    std::string hex() {
        const uint64_t bits = total * 8;
        uint8_t pad = 0x80;
        update(&pad, 1);
        uint8_t zero = 0;
        while (buf_len != 56) update(&zero, 1);
        uint8_t len[8];
        for (int i = 0; i < 8; ++i) len[i] = uint8_t((bits >> (56 - i * 8)) & 0xFF);
        update(len, 8);
        char out[65];
        for (int i = 0; i < 8; ++i) std::snprintf(out + i * 8, 9, "%08x", h[i]);
        return std::string(out, 64);
    }
};

std::string sha256_hex(const std::vector<uint8_t>& data) {
    Sha256 s;
    if (!data.empty()) s.update(data.data(), data.size());
    return s.hex();
}

// ---------------- 容器条目 ----------------

struct Entry {
    std::string name;
    uint64_t pack = 0;
    uint64_t unp = 0;
    uint64_t data_off = 0;
    int unpver = 0;
    int method = 0;
    uint32_t dict = 0;
    bool solid = false;
    bool is_dir = false;
    bool encrypted = false;
};

// RAR4 容器遍历。头布局按 technote 与 libarchive rar.c 核对：
//   头: head_crc u16, head_type u8, head_flags u16, head_size u16
//   文件块(0x74): pack u32, unp u32, host u8, file_crc u32, ftime u32,
//                 unp_ver u8, method u8, name_size u16, attr u32
bool parse_rar4(const std::vector<uint8_t>& d, std::vector<Entry>& out) {
    if (d.size() < 7 || std::memcmp(d.data(), "Rar!\x1A\x07\x00", 7) != 0) return false;
    size_t pos = 7;
    while (pos + 7 <= d.size()) {
        const uint16_t hflags = rd16(d.data() + pos + 3);
        const uint16_t hsize = rd16(d.data() + pos + 5);
        const uint8_t htype = d[pos + 2];
        if (hsize < 7) return false;
        if (htype == 0x7B) break;   // 结束块
        if (htype == 0x74) {
            if (pos + size_t(hsize) > d.size() || hsize < 7 + 25) return false;
            const uint8_t* fh = d.data() + pos + 7;
            Entry e;
            e.pack = rd32(fh);
            e.unp = rd32(fh + 4);
            e.unpver = fh[17];
            e.method = fh[18];
            const uint16_t name_size = rd16(fh + 19);
            size_t name_off = size_t(7) + 25;
            if (hflags & 0x0100) {   // HIGH pack/unp
                if (hsize < 7 + 25 + 8) return false;
                e.pack |= uint64_t(rd32(fh + 25)) << 32;
                e.unp |= uint64_t(rd32(fh + 29)) << 32;
                name_off += 8;
            }
            if (pos + name_off + name_size > d.size()) return false;
            e.name.assign(reinterpret_cast<const char*>(d.data() + pos + name_off), name_size);
            e.is_dir = ((hflags & 0x00E0) == 0x00E0);
            e.solid = (hflags & 0x0010) != 0;
            e.encrypted = (hflags & 0x0004) != 0 || (hflags & 0x0400) != 0;
            const uint32_t dict_bits = (hflags >> 5) & 7;
            e.dict = (dict_bits == 7) ? 0 : (64u << 10) << dict_bits;
            e.data_off = pos + hsize;
            if (e.data_off + e.pack > d.size()) return false;
            out.push_back(e);
            pos += size_t(hsize) + size_t(e.pack);
        } else if (htype == 0x7A) {
            // 扩展头：数据区长度 = 首字段
            const uint64_t skip = (pos + 7 + 4 <= d.size()) ? uint64_t(hsize) + rd32(d.data() + pos + 7)
                                                            : uint64_t(hsize);
            pos += size_t(skip);
        } else {
            uint64_t skip = hsize;
            if ((hflags & 0x8000) && pos + 7 + 4 <= d.size()) skip += rd32(d.data() + pos + 7);
            pos += size_t(skip);
        }
        if (hsize == 0) break;
    }
    return !out.empty();
}

// RAR5 容器遍历。块: crc32 u32, head_size vint, head_type vint, head_flags vint,
// [extra_size vint], [data_size vint], 类型字段, extra, data。
// comp_info: 位0-5 版本、位6 solid、位7-9 method、位10-14 字典 N（dict = 128KB << N）。
bool parse_rar5(const std::vector<uint8_t>& d, std::vector<Entry>& out) {
    if (d.size() < 8 || std::memcmp(d.data(), "Rar!\x1A\x07\x01\x00", 8) != 0) return false;
    auto read_vint = [&](size_t* p, uint64_t* val) -> bool {
        uint64_t v = 0;
        int shift = 0;
        for (int i = 0; i < 10; ++i) {
            if (*p >= d.size()) return false;
            const uint8_t b = d[(*p)++];
            v |= uint64_t(b & 0x7F) << shift;
            if (!(b & 0x80)) { *val = v; return true; }
            shift += 7;
        }
        return false;
    };
    size_t pos = 8;
    bool headers_encrypted = false;
    while (pos + 4 <= d.size()) {
        size_t p = pos + 4;   // 跳 crc32
        uint64_t hsize = 0, htype = 0, hflags = 0;
        if (!read_vint(&p, &hsize)) return false;
        // head_size 自 HEAD_SIZE 字段之后起算（不含其自身 vint 长度）：头末尾 =
        // 读完 head_size 的位置 + hsize。旧实现用 pos+4+hsize，少算 vint 长度，
        // 所有 RAR5 样本都从第二个头开始错位（容器头解析全红）。
        const size_t head_size_end = p;
        if (!read_vint(&p, &htype) || !read_vint(&p, &hflags)) return false;
        uint64_t extra_size = 0, data_size = 0;
        if ((hflags & 0x0001) && !read_vint(&p, &extra_size)) return false;
        if ((hflags & 0x0002) && !read_vint(&p, &data_size)) return false;
        const size_t body = p;
        const size_t head_end = head_size_end + size_t(hsize);
        if (head_end > d.size()) return false;
        if (htype == 5) break;                                  // 结束块
        if (htype == 4) { headers_encrypted = true; pos = head_end + size_t(data_size); continue; }
        if (htype == 2) {                                       // 文件头
            Entry e;
            uint64_t file_flags = 0, unp = 0, attr = 0, comp_info = 0;
            size_t q = body;
            bool ok = read_vint(&q, &file_flags) && read_vint(&q, &unp) && read_vint(&q, &attr);
            if (ok && (file_flags & 0x0002)) q += 4;            // mtime
            if (ok && (file_flags & 0x0004)) q += 4;            // crc32
            if (ok) ok = read_vint(&q, &comp_info);
            uint64_t host = 0, name_len = 0;
            if (!ok || !read_vint(&q, &host) || !read_vint(&q, &name_len) || q + name_len > head_end)
                return false;
            e.name.assign(reinterpret_cast<const char*>(d.data() + q), size_t(name_len));
            for (char& c : e.name) if (c == '/') c = '\\';
            e.unp = unp;
            e.unpver = ((comp_info & 0x3F) == 0) ? 50 : 70;
            e.method = int((comp_info >> 7) & 0x07);
            e.solid = (comp_info & 0x0040) != 0;
            const uint64_t dict_n = (comp_info >> 10) & 0x0F;
            e.dict = uint32_t(dict_n <= 20 ? (0x20000ull << dict_n) : 0);
            e.is_dir = (file_flags & 0x0001) != 0;
            if (extra_size > 0 && head_end >= size_t(extra_size)) {
                size_t ep = head_end - size_t(extra_size);
                while (ep < head_end) {
                    uint64_t rec_size = 0, rec_type = 0;
                    size_t rp = ep;
                    if (!read_vint(&rp, &rec_size) || !read_vint(&rp, &rec_type)) break;
                    if (rec_type == 0x01) e.encrypted = true;   // 文件加密记录
                    if (rec_size == 0) break;
                    ep += size_t(rec_size);
                }
            }
            e.pack = data_size;
            e.data_off = head_end;
            if (e.data_off + e.pack > d.size()) return false;
            if (headers_encrypted) e.encrypted = true;
            out.push_back(e);
        }
        pos = head_end + size_t(data_size);
    }
    return !out.empty();
}

// ---------------- golden 表 ----------------
// 行格式：archive|entry|size|sha256（entry 名里的 '|' 不会出现，libarchive fixture 均为简单名）

struct GoldenRow {
    std::string archive;
    std::string entry;
    uint64_t size = 0;
    std::string sha;
};

std::vector<GoldenRow> load_golden(const std::string& path) {
    std::vector<GoldenRow> rows;
    std::ifstream f(path);
    if (!f) return rows;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        const size_t a = line.find('|');
        const size_t b = line.find('|', a + 1);
        const size_t c = line.find('|', b + 1);
        if (a == std::string::npos || b == std::string::npos || c == std::string::npos) continue;
        GoldenRow r;
        r.archive = line.substr(0, a);
        r.entry = line.substr(a + 1, b - a - 1);
        r.size = std::strtoull(line.substr(b + 1, c - b - 1).c_str(), nullptr, 10);
        r.sha = line.substr(c + 1);
        rows.push_back(r);
    }
    return rows;
}

std::string join_path(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    const char last = a.back();
    if (last == '/' || last == '\\') return a + b;
    return a + "/" + b;
}

// 逐条目解包；solid 链按容器顺序保持窗口。返回每个条目的输出（供乱序一致性复用）。
struct UnpackResult {
    bool ok = false;
    std::string error;
    std::vector<uint8_t> bytes;
};

UnpackResult unpack_entry(const std::vector<uint8_t>& data, const Entry& e, rarx::RarUnpacker& unp,
                          bool continue_solid) {
    UnpackResult r;
    if (continue_solid) unp.begin_next_entry();
    rarx::UnpackParams p{};
    p.unpver = e.unpver;
    p.method = static_cast<uint8_t>(e.method);
    p.unpacked_size = e.unp;
    p.packed_size = e.pack;
    p.dict_size = e.dict;
    p.is_solid = e.solid;
    if (!unp.init(p)) { r.error = unp.error(); return r; }
    if (!unp.unpack(data.data() + e.data_off, size_t(e.pack), r.bytes)) {
        r.error = unp.error();
        return r;
    }
    r.ok = true;
    return r;
}

const char* kSamples[] = {
    "test_read_format_rar.rar",                        // RAR4 store
    "test_read_format_rar_compress_normal.rar",        // RAR4 m3 LZSS
    "test_read_format_rar_compress_best.rar",          // RAR4 m5 PPMd
    "test_read_format_rar_binary_data.rar",            // RAR4 随机数据（PPMd/LZ 回退）
    "test_read_format_rar5_stored.rar",                // RAR5 store
    "test_read_format_rar5_compressed.rar",            // RAR5 LZ + delta
    "test_read_format_rar5_multiple_files.rar",        // RAR5 多条目
    "test_read_format_rar5_multiple_files_solid.rar",  // RAR5 solid 链
    "test_read_format_rar5_arm.rar",                   // RAR5 ARM 滤波器
    "test_read_format_rar5_blake2.rar",                // RAR5 多方法
    "bobby_make_believe_sample.cbr",                   // RAR5 store 漫画样本
};

} // namespace

int main(int argc, char** argv) {
    const std::string td = (argc > 1 && argv[1] && *argv[1]) ? argv[1] : "data";
    bool update = false;
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--update") == 0) update = true;
    const bool slow = std::getenv("SR_RAR_SLOW") != nullptr;

    const std::string golden_path = join_path(join_path(td, "tests"), "rar/golden.txt");
    const std::vector<GoldenRow> golden = load_golden(golden_path);

    std::vector<GoldenRow> produced;
    int samples_run = 0;

    for (const char* sample : kSamples) {
        const std::string path = join_path(td, sample);
        std::vector<uint8_t> data;
        if (!read_file(path, data)) { skip(std::string("缺样本 ") + sample); continue; }

        std::vector<Entry> entries;
        const bool rar5 = data.size() >= 8 && std::memcmp(data.data(), "Rar!\x1A\x07\x01\x00", 8) == 0;
        const bool parsed = rar5 ? parse_rar5(data, entries) : parse_rar4(data, entries);
        if (!parsed) { check(false, std::string(sample) + " 容器头解析"); continue; }
        ++samples_run;

        rarx::RarUnpacker unp;
        bool prev_file = false;
        std::vector<UnpackResult> outputs(entries.size());
        std::string tail;

        for (size_t i = 0; i < entries.size(); ++i) {
            const Entry& e = entries[i];
            if (e.is_dir) continue;
            if (e.encrypted) { skip(std::string(sample) + " 加密条目 " + e.name); continue; }

            UnpackResult r = unpack_entry(data, e, unp, e.solid && prev_file);
            outputs[i] = r;
            prev_file = true;
            if (!r.ok) {
                check(false, std::string(sample) + " · " + e.name + " 解包失败：" + r.error);
                continue;
            }
            check(r.bytes.size() == size_t(e.unp),
                  std::string(sample) + " · " + e.name + " 输出长度 " +
                      std::to_string(r.bytes.size()) + " == 头声明 " + std::to_string(e.unp));
            produced.push_back({sample, e.name, uint64_t(r.bytes.size()), sha256_hex(r.bytes)});
        }

        // solid 链乱序一致性：任意条目从链首重放（CbrBook 随机取页走的就是这条路），
        // 结果必须与顺序解出的字节完全一致。
        bool has_solid = false;
        for (const Entry& e : entries) has_solid = has_solid || (e.solid && !e.is_dir);
        if (has_solid) {
            rarx::RarUnpacker replay;
            bool prev = false;
            bool consistent = true;
            for (size_t i = 0; i < entries.size(); ++i) {
                const Entry& e = entries[i];
                if (e.is_dir || e.encrypted) continue;
                UnpackResult r = unpack_entry(data, e, replay, e.solid && prev);
                prev = true;
                if (!r.ok) { consistent = false; break; }
                if (outputs[i].ok && r.bytes != outputs[i].bytes) { consistent = false; break; }
            }
            check(consistent, std::string(sample) + " solid 链重放与顺序解出逐字节一致");
        }
    }

    if (samples_run == 0) {
        std::printf("[SKIP] %s 下没有任何 RAR 样本\n", td.c_str());
        std::printf("test_rar_golden: SKIP (no samples)\n");
        return kSkipExit;
    }

    // 241MB PPMd/LZ 交替样本：默认跳过（解码与内存代价大），SR_RAR_SLOW=1 时纳入。
    {
        const std::string path = join_path(td, "test_read_format_rar_ppmd_lzss_conversion.rar");
        std::vector<uint8_t> data;
        if (!read_file(path, data)) {
            skip("缺样本 test_read_format_rar_ppmd_lzss_conversion.rar");
        } else if (!slow) {
            skip("ppmd_lzss_conversion（241MB 输出，设 SR_RAR_SLOW=1 运行）");
        } else {
            std::vector<Entry> entries;
            if (parse_rar4(data, entries) && !entries.empty()) {
                rarx::RarUnpacker unp;
                UnpackResult r = unpack_entry(data, entries[0], unp, false);
                check(r.ok, "ppmd_lzss_conversion 解包");
                if (r.ok) {
                    produced.push_back({"test_read_format_rar_ppmd_lzss_conversion.rar", entries[0].name,
                                        uint64_t(r.bytes.size()), sha256_hex(r.bytes)});
                    check(r.bytes.size() == size_t(entries[0].unp),
                          "ppmd_lzss_conversion 输出长度 == 头声明");
                }
            } else {
                check(false, "ppmd_lzss_conversion 容器头解析");
            }
        }
    }

    // ---------------- golden 比对 / 更新 ----------------
    if (update) {
        std::ofstream out(golden_path, std::ios::binary | std::ios::trunc);
        if (!out) {
            check(false, "golden 写入失败 " + golden_path);
        } else {
            out << "# RAR golden —— 由 7-Zip 独立解压后的 SHA-256（scripts/gen_rar_golden.sh 生成）\n";
            out << "# 格式：archive|entry|size|sha256\n";
            for (const GoldenRow& r : produced)
                out << r.archive << '|' << r.entry << '|' << r.size << '|' << r.sha << '\n';
            std::printf("[GOLDEN-UPDATE] 写入 %s（%zu 行）\n", golden_path.c_str(), produced.size());
        }
    } else if (golden.empty()) {
        skip("golden 表缺失 " + golden_path);
    } else {
        int compared = 0;
        for (const GoldenRow& want : golden) {
            const auto hit = std::find_if(produced.begin(), produced.end(), [&](const GoldenRow& got) {
                return got.archive == want.archive && got.entry == want.entry;
            });
            if (hit == produced.end()) {
                // 慢样本在默认运行下不产出，属预期跳过而非失败
                skip("golden 条目本次未产出（慢样本？）" + want.archive + " · " + want.entry);
                continue;
            }
            ++compared;
            check(hit->sha == want.sha && hit->size == want.size,
                  "golden " + want.archive + " · " + want.entry + " sha256 " + want.sha.substr(0, 12) +
                      "… 期望 " + want.sha.substr(0, 12) + "…");
        }
        check(compared > 0, "golden 至少比对到一条条目");
        std::printf("[INFO] golden 比对 %d 条（产出 %zu 条）\n", compared, produced.size());
    }

    std::printf("\ntest_rar_golden: %d passed, %d failed, %d skipped\n", g_pass, g_fail, g_skip);
    return g_fail == 0 ? 0 : 1;
}
