#include "CHMBook.h"
#include "../Core/OpenStages.h"   // 开书分段计时：解包段打点
#include "TextUtil.h"
#include "OnDemand.h"
#include "WordCount.h"
#include <cstdint>
#include <cstring>
#include <cctype>
#include <cstdlib>
#include <cstdio>
#include <string>
#include <vector>
#include <unordered_map>
#include <map>
#include <algorithm>
#include <mutex>

// 解析失败定位输出：设置环境变量 CHM_DEBUG=1 启用
static bool chm_dbg_enabled() {
    static const bool on = [] {
        const char* v = std::getenv("CHM_DEBUG");   // 与原 GetEnvironmentVariableA 等价：置位且 ≤7 字符生效
        return v && v[0] != '\0' && std::strlen(v) < 8;
    }();
    return on;
}
static void dbg(const char* stage) {
    if (chm_dbg_enabled()) std::fprintf(stderr, "[CHM] fail at: %s\n", stage);
}

// ============================================================
// LZX 解压实现（依据 Microsoft LZX 公开规范独立实现，供 CHM 压缩段使用）
// ============================================================
namespace chmlzx {

    constexpr uint32_t kNumChars = 256;
    constexpr uint32_t kMinMatch = 2;
    constexpr uint32_t kNumPrimaryLengths = 7;
    constexpr uint32_t kNumSecondaryLengths = 249;
    constexpr uint32_t kPretreeElements = 20;
    constexpr uint32_t kAlignedElements = 8;
    constexpr uint32_t kBlocktypeVerbatim = 1;
    constexpr uint32_t kBlocktypeAligned = 2;
    constexpr uint32_t kBlocktypeUncompressed = 3;

    // 位置槽增量位与基准表（规范常量，共 50 槽）
    static const uint8_t kExtraBits[50] = {
        0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,
        11,11,12,12,13,13,14,14,15,15,16,16,17,17,18,18,19,19,20,20,
        21,21,22,22,23,23
    };
    static const uint32_t kPositionBase[50] = {
        0,1,2,3,4,6,8,12,16,24,32,48,64,96,128,192,256,384,512,768,
        1024,1536,2048,3072,4096,6144,8192,12288,16384,24576,32768,49152,
        65536,98304,131072,196608,262144,393216,524288,786432,1048576,1572864,
        2097152,3145728,4194304,6291456,8388608,12582912,16777216,25165824
    };

    // 规范哈夫曼解码表：一级表 nbits 位直接索引；更长码挂接二级索引。
    // 返回 false 表示码表非法。
    static bool make_decode_table(uint32_t nsyms, uint32_t nbits,
                                  const uint8_t* lengths, uint16_t* table) {
        uint32_t table_mask = 1u << nbits;
        uint32_t bit_mask = table_mask >> 1;
        uint32_t pos = 0;
        uint32_t bit_num = 1;
        uint32_t next_symbol = bit_mask;   // 二级结构从一级表末尾开始

        // 短码直接展开
        while (bit_num <= nbits) {
            for (uint32_t sym = 0; sym < nsyms; ++sym) {
                if (lengths[sym] == bit_num) {
                    uint32_t leaf = pos;
                    if ((pos += bit_mask) > table_mask) return false;
                    for (uint32_t fill = bit_mask; fill-- > 0;) table[leaf++] = static_cast<uint16_t>(sym);
                }
            }
            bit_mask >>= 1;
            ++bit_num;
        }

        // 长码：分配二级节点
        if (pos != table_mask) {
            for (uint32_t sym = pos; sym < table_mask; ++sym) table[sym] = 0;
            pos <<= 16;
            table_mask <<= 16;
            bit_mask = 1u << 15;
            while (bit_num <= 16) {
                for (uint32_t sym = 0; sym < nsyms; ++sym) {
                    if (lengths[sym] == bit_num) {
                        uint32_t leaf = pos >> 16;
                        for (uint32_t fill = 0; fill < bit_num - nbits; ++fill) {
                            if (table[leaf] == 0) {
                                table[next_symbol << 1] = 0;
                                table[(next_symbol << 1) + 1] = 0;
                                table[leaf] = static_cast<uint16_t>(next_symbol++);
                            }
                            leaf = static_cast<uint32_t>(table[leaf]) << 1;
                            if ((pos >> (15 - fill)) & 1) ++leaf;
                        }
                        table[leaf] = static_cast<uint16_t>(sym);
                        if ((pos += bit_mask) > table_mask) return false;
                    }
                }
                bit_mask >>= 1;
                ++bit_num;
            }
        }
        if (pos == table_mask) return true;
        // 全零码表视为合法（空树）
        for (uint32_t sym = 0; sym < nsyms; ++sym)
            if (lengths[sym]) return false;
        return true;
    }

    class LzxDecoder {
    public:
        bool init(uint32_t window_exp) {
            clear();
            if (window_exp < 15 || window_exp > 21) return false;
            window_.assign(size_t(1) << window_exp, 0);
            window_size_ = 1u << window_exp;
            if (window_exp == 20) posn_slots_ = 42;
            else if (window_exp == 21) posn_slots_ = 50;
            else posn_slots_ = window_exp << 1;
            main_elements_ = kNumChars + posn_slots_ * 8;
            reset();
            return true;
        }

        void clear() { window_.clear(); window_size_ = 0; }

        // 新压缩会话（LZXreset）
        void reset() {
            R0_ = R1_ = R2_ = 1;
            header_read_ = false;
            intel_started_ = false;
            intel_curpos_ = 0;
            frames_read_ = 0;
            window_posn_ = 0;
            block_type_ = 0;
            block_remaining_ = 0;
            block_length_ = 0;
            bitbuf_ = 0;
            bitsleft_ = 0;
            main_lens_.assign(main_lens_.size(), 0);
            len_lens_.assign(len_lens_.size(), 0);
        }

        // 解压一帧：输出恰好 out_len 字节（out_len = 帧长）
        bool decompress(const uint8_t* in, size_t in_len, uint8_t* out, size_t out_len) {
            if (!out_len || window_.empty()) return false;
            in_ = in; in_end_ = in + in_len;
            bitbuf_ = 0; bitsleft_ = 0;

            if (!header_read_) {
                uint32_t k = 0, i = 0, j = 0;
                read_bits(k, 1);
                if (k) { read_bits(i, 16); read_bits(j, 16); }
                intel_filesize_ = (i << 16) | j;
                header_read_ = true;
            }

            int togo = static_cast<int>(out_len);
            while (togo > 0) {
                if (block_remaining_ == 0) {
                    if (block_type_ == kBlocktypeUncompressed) {
                        if (block_length_ & 1) ++in_;   // 对齐到字边界
                        bitsleft_ = 0; bitbuf_ = 0;
                    }
                    read_bits(block_type_, 3);
                    uint32_t i = 0, j = 0;
                    read_bits(i, 16);
                    read_bits(j, 8);
                    block_remaining_ = block_length_ = (i << 8) | j;

                    if (block_type_ == kBlocktypeAligned) {
                        for (uint32_t t = 0; t < kAlignedElements; ++t) {
                            uint32_t v = 0; read_bits(v, 3);
                            aligned_lens_[t] = static_cast<uint8_t>(v);
                        }
                        if (!make_decode_table(kAlignedElements, 7, aligned_lens_.data(), aligned_table_.data()))
                            return false;
                        if (!read_verbatim_trees()) return false;
                    } else if (block_type_ == kBlocktypeVerbatim) {
                        if (!read_verbatim_trees()) return false;
                    } else if (block_type_ == kBlocktypeUncompressed) {
                        intel_started_ = true;
                        ensure_bits(16);
                        if (bitsleft_ > 16) in_ -= 2;   // 丢弃多缓冲的一个字
                        // 12 字节寄存器状态逐 4 字节读（in_..in_+11）：严格边界，
                        // 不再给 +2 悬空读余量（位流末字的 16 位余量仅适用于 ensure_bits）。
                        if (in_ + 12 > in_end_) return false;
                        R0_ = le32(in_); R1_ = le32(in_ + 4); R2_ = le32(in_ + 8);
                        in_ += 12;
                        bitsleft_ = 0; bitbuf_ = 0;
                    } else {
                        return false;
                    }
                }

                // 输入耗尽检查（参考实现允许末尾 16 位以内的悬空读取）
                if (in_ > in_end_ && (in_ > in_end_ + 2 || bitsleft_ < 16))
                    return false;

                while (block_remaining_ > 0 && togo > 0) {
                    int this_run = static_cast<int>(block_remaining_);
                    if (this_run > togo) this_run = togo;
                    togo -= this_run;
                    block_remaining_ -= static_cast<uint32_t>(this_run);

                    window_posn_ &= window_size_ - 1;
                    if (window_posn_ + static_cast<uint32_t>(this_run) > window_size_)
                        return false;

                    switch (block_type_) {
                    case kBlocktypeVerbatim:
                        if (!run_verbatim(this_run)) return false;
                        break;
                    case kBlocktypeAligned:
                        if (!run_aligned(this_run)) return false;
                        break;
                    case kBlocktypeUncompressed:
                        if (in_ + this_run > in_end_) return false;
                        std::memcpy(&window_[window_posn_], in_, static_cast<size_t>(this_run));
                        in_ += this_run;
                        window_posn_ += static_cast<uint32_t>(this_run);
                        break;
                    default:
                        return false;
                    }
                }
            }

            // 输出：窗口中刚写出的 out_len 字节。帧内 run 可跨过窗口末端回绕
            // （每个 run 前有 mask），帧结束时 window_posn_ 可能小于 out_len，
            // 直接相减会下溢成野指针；按回绕语义分两段拷贝（与 copy_match
            // 的环绕拷贝同法）。
            const size_t posn = window_posn_ & (window_size_ - 1);
            if (posn >= out_len) {
                std::memcpy(out, &window_[posn - out_len], out_len);
            } else {
                const size_t head = out_len - posn;   // 回绕前写在窗口尾部的部分
                std::memcpy(out, &window_[window_size_ - head], head);
                if (posn)
                    std::memcpy(out + head, &window_[0], posn);
            }

            // Intel E8/E9 相对地址变换
            if (frames_read_++ < 32768 && intel_filesize_ != 0) {
                if (out_len <= 10 || !intel_started_) {
                    intel_curpos_ += static_cast<uint32_t>(out_len);
                } else {
                    uint8_t* data = out;
                    uint8_t* data_end = out + out_len - 10;
                    int32_t curpos = static_cast<int32_t>(intel_curpos_);
                    const int32_t filesize = static_cast<int32_t>(intel_filesize_);
                    intel_curpos_ += static_cast<uint32_t>(out_len);
                    while (data < data_end) {
                        if (*data++ != 0xE8) { ++curpos; continue; }
                        int32_t abs_off = static_cast<int32_t>(
                            uint32_t(data[0]) | (uint32_t(data[1]) << 8) |
                            (uint32_t(data[2]) << 16) | (uint32_t(data[3]) << 24));
                        if (abs_off >= -curpos && abs_off < filesize) {
                            int32_t rel = (abs_off >= 0) ? abs_off - curpos
                                                         : abs_off + filesize;
                            data[0] = static_cast<uint8_t>(rel);
                            data[1] = static_cast<uint8_t>(rel >> 8);
                            data[2] = static_cast<uint8_t>(rel >> 16);
                            data[3] = static_cast<uint8_t>(rel >> 24);
                        }
                        data += 4;
                        curpos += 5;
                    }
                }
            }
            return true;
        }

    private:
        static uint32_t le32(const uint8_t* p) {
            return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
                   (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
        }

        // ---------- 位流（16 位字、MSB 优先） ----------
        void ensure_bits(int n) {
            while (bitsleft_ < n) {
                uint32_t w = 0;
                if (in_ + 1 < in_end_) w = (uint32_t(in_[1]) << 8) | in_[0];
                else if (in_ < in_end_) w = in_[0];          // 末尾单字节：低位补零
                bitbuf_ |= w << (32 - 16 - bitsleft_);
                bitsleft_ += 16;
                in_ += 2;
            }
        }
        uint32_t peek_bits(int n) const { return bitbuf_ >> (32 - n); }
        void remove_bits(int n) { bitbuf_ <<= n; bitsleft_ -= n; }
        void read_bits(uint32_t& v, int n) {
            ensure_bits(n);
            v = peek_bits(n);
            remove_bits(n);
        }

        // ---------- 哈夫曼 ----------
        uint32_t read_huff_sym(const uint16_t* table, const uint8_t* lens,
                               int nbits, uint32_t nsyms) {
            ensure_bits(16);
            uint32_t i = table[peek_bits(nbits)];
            if (i >= nsyms) {
                uint32_t j = 1u << (32 - nbits);
                do {
                    j >>= 1;
                    i <<= 1;
                    i |= (bitbuf_ & j) ? 1 : 0;
                    if (!j) return 0xFFFFFFFFu;
                } while ((i = table[i]) >= nsyms);
            }
            remove_bits(static_cast<int>(lens[i]));
            return i;
        }

        // 用 pretree 增量读取一段码长
        bool read_lens(uint8_t* lens, uint32_t first, uint32_t last) {
            for (uint32_t x = 0; x < kPretreeElements; ++x) {
                uint32_t v = 0;
                read_bits(v, 4);
                pretree_lens_[x] = static_cast<uint8_t>(v);
            }
            if (!make_decode_table(kPretreeElements, 6, pretree_lens_.data(), pretree_table_.data()))
                return false;

            for (uint32_t x = first; x < last;) {
                uint32_t sym = read_huff_sym(pretree_table_.data(), pretree_lens_.data(), 6, kPretreeElements);
                if (sym == 0xFFFFFFFFu) return false;
                if (sym == 17) {
                    uint32_t v = 0; read_bits(v, 4);
                    uint32_t n = v + 4;
                    while (n--) { if (x >= last) return false; lens[x++] = 0; }
                } else if (sym == 18) {
                    uint32_t v = 0; read_bits(v, 5);
                    uint32_t n = v + 20;
                    while (n--) { if (x >= last) return false; lens[x++] = 0; }
                } else if (sym == 19) {
                    uint32_t v = 0; read_bits(v, 1);
                    uint32_t n = v + 4;
                    uint32_t z = read_huff_sym(pretree_table_.data(), pretree_lens_.data(), 6, kPretreeElements);
                    if (z == 0xFFFFFFFFu) return false;
                    int32_t nz = static_cast<int32_t>(lens[x]) - static_cast<int32_t>(z);
                    if (nz < 0) nz += 17;
                    while (n--) { if (x >= last) return false; lens[x++] = static_cast<uint8_t>(nz); }
                } else {
                    int32_t nz = static_cast<int32_t>(lens[x]) - static_cast<int32_t>(sym);
                    if (nz < 0) nz += 17;
                    lens[x++] = static_cast<uint8_t>(nz);
                }
            }
            return true;
        }

        bool read_verbatim_trees() {
            if (!read_lens(main_lens_.data(), 0, 256)) return false;
            if (!read_lens(main_lens_.data(), 256, main_elements_)) return false;
            if (!make_decode_table(main_elements_, 12, main_lens_.data(), main_table_.data()))
                return false;
            if (main_lens_[0xE8] != 0) intel_started_ = true;
            if (!read_lens(len_lens_.data(), 0, kNumSecondaryLengths)) return false;
            if (!make_decode_table(kNumSecondaryLengths, 12, len_lens_.data(), len_table_.data()))
                return false;
            return true;
        }

        // ---------- 块内容 ----------
        bool run_verbatim(int this_run) {
            while (this_run > 0) {
                uint32_t main_element = read_huff_sym(main_table_.data(), main_lens_.data(), 12, main_elements_);
                if (main_element == 0xFFFFFFFFu) return false;
                if (main_element < kNumChars) {
                    window_[window_posn_++] = static_cast<uint8_t>(main_element);
                    --this_run;
                    continue;
                }
                main_element -= kNumChars;
                uint32_t match_length = main_element & kNumPrimaryLengths;
                if (match_length == kNumPrimaryLengths) {
                    uint32_t footer = read_huff_sym(len_table_.data(), len_lens_.data(), 12, kNumSecondaryLengths);
                    if (footer == 0xFFFFFFFFu) return false;
                    match_length += footer;
                }
                match_length += kMinMatch;

                uint32_t match_offset = main_element >> 3;
                if (match_offset > 2) {
                    if (match_offset != 3) {
                        uint32_t extra = kExtraBits[match_offset];
                        uint32_t bits = 0;
                        read_bits(bits, static_cast<int>(extra));
                        match_offset = kPositionBase[match_offset] - 2 + bits;
                    } else {
                        match_offset = 1;
                    }
                    R2_ = R1_; R1_ = R0_; R0_ = match_offset;
                } else if (match_offset == 0) {
                    match_offset = R0_;
                } else if (match_offset == 1) {
                    match_offset = R1_;
                    R1_ = R0_; R0_ = match_offset;
                } else {
                    match_offset = R2_;
                    R2_ = R0_; R0_ = match_offset;
                }
                if (!copy_match(match_offset, match_length)) return false;
                this_run -= static_cast<int>(match_length);
            }
            return true;
        }

        bool run_aligned(int this_run) {
            while (this_run > 0) {
                uint32_t main_element = read_huff_sym(main_table_.data(), main_lens_.data(), 12, main_elements_);
                if (main_element == 0xFFFFFFFFu) return false;
                if (main_element < kNumChars) {
                    window_[window_posn_++] = static_cast<uint8_t>(main_element);
                    --this_run;
                    continue;
                }
                main_element -= kNumChars;
                uint32_t match_length = main_element & kNumPrimaryLengths;
                if (match_length == kNumPrimaryLengths) {
                    uint32_t footer = read_huff_sym(len_table_.data(), len_lens_.data(), 12, kNumSecondaryLengths);
                    if (footer == 0xFFFFFFFFu) return false;
                    match_length += footer;
                }
                match_length += kMinMatch;

                uint32_t match_offset = main_element >> 3;
                if (match_offset > 2) {
                    uint32_t extra = kExtraBits[match_offset];
                    match_offset = kPositionBase[match_offset] - 2;
                    if (extra > 3) {
                        uint32_t vbits = 0;
                        read_bits(vbits, static_cast<int>(extra) - 3);
                        match_offset += vbits << 3;
                        uint32_t abits = read_huff_sym(aligned_table_.data(), aligned_lens_.data(), 7, kAlignedElements);
                        if (abits == 0xFFFFFFFFu) return false;
                        match_offset += abits;
                    } else if (extra == 3) {
                        uint32_t abits = read_huff_sym(aligned_table_.data(), aligned_lens_.data(), 7, kAlignedElements);
                        if (abits == 0xFFFFFFFFu) return false;
                        match_offset += abits;
                    } else if (extra > 0) {
                        uint32_t vbits = 0;
                        read_bits(vbits, static_cast<int>(extra));
                        match_offset += vbits;
                    } else {
                        match_offset = 1;
                    }
                    R2_ = R1_; R1_ = R0_; R0_ = match_offset;
                } else if (match_offset == 0) {
                    match_offset = R0_;
                } else if (match_offset == 1) {
                    match_offset = R1_;
                    R1_ = R0_; R0_ = match_offset;
                } else {
                    match_offset = R2_;
                    R2_ = R0_; R0_ = match_offset;
                }
                if (!copy_match(match_offset, match_length)) return false;
                this_run -= static_cast<int>(match_length);
            }
            return true;
        }

        bool copy_match(uint32_t match_offset, uint32_t match_length) {
            if (match_offset == 0 || match_offset > window_size_) return false;
            uint8_t* rundest = &window_[window_posn_];
            uint8_t* runsrc = rundest - match_offset;
            window_posn_ += match_length;
            if (window_posn_ > window_size_) return false;
            // 环绕窗口的源拷贝
            while (runsrc < &window_[0] && match_length-- > 0) {
                *rundest++ = *(runsrc + window_size_);
                ++runsrc;
            }
            while (match_length-- > 0) *rundest++ = *runsrc++;
            return true;
        }

    private:
        std::vector<uint8_t> window_;
        uint32_t window_size_ = 0;
        uint32_t posn_slots_ = 0;
        uint32_t main_elements_ = 0;

        uint32_t R0_ = 1, R1_ = 1, R2_ = 1;
        bool header_read_ = false;
        bool intel_started_ = false;
        uint32_t intel_curpos_ = 0;
        uint32_t intel_filesize_ = 0;
        uint32_t frames_read_ = 0;
        uint32_t window_posn_ = 0;
        uint32_t block_type_ = 0;
        uint32_t block_remaining_ = 0;
        uint32_t block_length_ = 0;

        const uint8_t* in_ = nullptr;
        const uint8_t* in_end_ = nullptr;
        uint32_t bitbuf_ = 0;
        int bitsleft_ = 0;

        // 一级表 + 二级节点区（每符号最多两个节点，参考实现同型布局）
        std::vector<uint8_t> main_lens_ = std::vector<uint8_t>(kNumChars + 50 * 8 + 64, 0);
        std::vector<uint8_t> len_lens_ = std::vector<uint8_t>(kNumSecondaryLengths + 64, 0);
        std::vector<uint8_t> pretree_lens_ = std::vector<uint8_t>(kPretreeElements, 0);
        std::vector<uint8_t> aligned_lens_ = std::vector<uint8_t>(kAlignedElements, 0);
        std::vector<uint16_t> main_table_ = std::vector<uint16_t>((1u << 12) + (kNumChars + 50 * 8) * 2, 0);
        std::vector<uint16_t> len_table_ = std::vector<uint16_t>((1u << 12) + (kNumSecondaryLengths + 1) * 2, 0);
        std::vector<uint16_t> aligned_table_ = std::vector<uint16_t>((1u << 7) + kAlignedElements * 2, 0);
        std::vector<uint16_t> pretree_table_ = std::vector<uint16_t>((1u << 6) + kPretreeElements * 2, 0);
    };

} // namespace chmlzx

// ============================================================
// CHMBook 实现
// ============================================================

namespace {

    // 容器整文件大小上限已按按需加载口径取消（原 CHM_MAX_FILE=512MB）：任意大小
    // CHM 均可打开；主题/资源经 read_entry 惰性解压，帧与主题缓存有界（见下）。
    constexpr uint64_t CHM_MAX_ENTRY = 128ull * 1024 * 1024;    // 单条目解压上限 128MB
    constexpr uint32_t CHM_MAX_ENTRIES = 200000;
    constexpr size_t CHM_CACHE_BYTES = 48ull * 1024 * 1024;     // 解压帧缓存上限
    constexpr size_t CHM_TOPIC_CACHE = 48ull * 1024 * 1024;     // 改写后主题缓存上限

    uint32_t rd32LE(const uint8_t* p) {
        return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
    }
    uint64_t rd64LE(const uint8_t* p) {
        uint64_t v = 0;
        for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
        return v;
    }
    uint32_t rd32BE(const uint8_t* p) {
        return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
    }


    // 取标签内属性值（大小写不敏感，支持双/单引号与无引号）；严格限定在当前
    // 标签范围内查找，属性缺失时不会抓到后续标签的值。
    std::string attr_value(const std::string& html, size_t at, const char* attr) {
        const size_t tag_end = html.find('>', at);
        if (tag_end == std::string::npos || tag_end <= at) return {};
        const std::string tag = html.substr(at, tag_end - at);
        const std::string low = bookutil::ascii_lower(tag);
        const std::string want = bookutil::ascii_lower(std::string(attr));
        if (want.empty()) return {};
        size_t p = 0;
        while ((p = low.find(want, p)) != std::string::npos) {
            const bool bounded = (p == 0) || !std::isalnum(static_cast<unsigned char>(low[p - 1]));
            size_t j = p + want.size();
            if (bounded && j < tag.size() && tag[j] == '=') {
                ++j;
                char quote = 0;
                while (j < tag.size() && (tag[j] == ' ' || tag[j] == '\t')) ++j;
                if (j < tag.size() && (tag[j] == '"' || tag[j] == '\'')) {
                    quote = tag[j];
                    ++j;
                }
                size_t e = j;
                if (quote) {
                    while (e < tag.size() && tag[e] != quote) ++e;
                } else {
                    while (e < tag.size() && tag[e] != ' ' && tag[e] != '>' && tag[e] != '\t') ++e;
                }
                return html.substr(at + j, e - j);
            }
            p += want.size();
        }
        return {};
    }

    // 扫 .hhk 的 <param> 序列，产出 (关键字, 目标 local) 对。
    // 关键字优先取 <param name="Keyword">，没有则用 <param name="Name"> 作显示文本
    // （很多 CHM 的索引条目只有 Name）。收齐 local 即落一条，状态随之清空。
    void scan_hhk_keywords(const std::string& html,
                           std::vector<std::pair<std::string, std::string>>& out) {
        const std::string lower = bookutil::ascii_lower(html);
        std::string cur_keyword;
        std::string cur_name;
        size_t pos = 0;
        while (out.size() < 20000) {
            const size_t next = lower.find("<param", pos);
            if (next == std::string::npos) break;
            const size_t tag_end = lower.find('>', next);
            if (tag_end == std::string::npos) break;
            pos = tag_end + 1;
            const std::string name_attr = bookutil::ascii_lower(
                bookutil::trim_str(attr_value(html, next, "name")));
            const std::string value_attr = bookutil::trim_str(attr_value(html, next, "value"));
            if (name_attr == "keyword") {
                cur_keyword = value_attr;
            } else if (name_attr == "name") {
                cur_name = value_attr;
            } else if (name_attr == "local") {
                const std::string display = cur_keyword.empty() ? cur_name : cur_keyword;
                if (!display.empty() && !value_attr.empty())
                    out.emplace_back(display, value_attr);
                cur_keyword.clear();
                cur_name.clear();
            }
        }
    }

    // 严格 UTF-8 校验（等价 Win32 CP_UTF8 + MB_ERR_INVALID_CHARS；空输入 = 失败）
    bool is_utf8_valid(const uint8_t* p, size_t n) {
        if (n == 0) return false;
        return !plat::utf8_to_utf16(reinterpret_cast<const char*>(p), n).empty();
    }

    // 指定代码页 → UTF-8（经 plat 层代码页解码；Windows 走系统转码 API，
    // Linux 走 iconv 名映射）；转码失败 = 原字节透传（原 fallback 语义）
    std::string ansi_to_utf8(const uint8_t* p, size_t n, int codepage) {
        return plat::codepage_to_utf8(codepage,
            reinterpret_cast<const char*>(p), n);
    }

    // CHM 不强制声明目录名的代码页：中文包多为 936，台版 Big5、日版 Shift-JIS
    // 也常见。按候选代码页逐个解码，取替换符（U+FFFD）最少的那个；同分保留
    // 靠前的（936 优先），因此对现有中文包行为不变（SIMP-15）。
    std::string decode_ansi_best(const std::string& raw) {
        static const int kCandidates[] = { 936, 950, 932, 949, 1252 };
        std::string best = ansi_to_utf8(reinterpret_cast<const uint8_t*>(raw.data()),
                                        raw.size(), kCandidates[0]);
        auto count_bad = [](const std::string& s) {
            size_t bad = 0;
            for (size_t i = 0; i + 2 < s.size(); ++i) {
                if (static_cast<unsigned char>(s[i]) == 0xEF &&
                    static_cast<unsigned char>(s[i + 1]) == 0xBF &&
                    static_cast<unsigned char>(s[i + 2]) == 0xBD)
                    ++bad;
            }
            return bad;
        };
        size_t best_bad = count_bad(best);
        for (size_t k = 1; k < sizeof(kCandidates) / sizeof(kCandidates[0]) && best_bad > 0; ++k) {
            std::string s = ansi_to_utf8(reinterpret_cast<const uint8_t*>(raw.data()),
                                         raw.size(), kCandidates[k]);
            const size_t bad = count_bad(s);
            if (bad < best_bad) {
                best_bad = bad;
                best = std::move(s);
            }
        }
        return best;
    }

    // 目录名 → 查找键：去 BOM、统一 '/'、去首部 "./"、小写
    std::string dir_key(const std::string& raw) {
        std::string s;
        s.reserve(raw.size());
        for (char ch : raw) {
            if (ch == '\\') s += '/';
            else if (ch >= 'A' && ch <= 'Z') s += static_cast<char>(ch - 'A' + 'a');
            else s += ch;
        }
        while (!s.empty() && (s[0] == '/' || s.compare(0, 2, "./") == 0))
            s.erase(0, s[0] == '/' ? 1 : 2);
        return s;
    }

    // URL 解码（%xx）；CHM 中 '+' 为字面字符
    std::string url_decode(const std::string& s) {
        std::string out;
        out.reserve(s.size());
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '%' && i + 2 < s.size() &&
                std::isxdigit(static_cast<unsigned char>(s[i + 1])) &&
                std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
                auto hex = [](char c) -> int {
                    if (c >= '0' && c <= '9') return c - '0';
                    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                    return -1;
                };
                out += static_cast<char>((hex(s[i + 1]) << 4) | hex(s[i + 2]));
                i += 2;
            } else {
                out += s[i];
            }
        }
        return out;
    }

    std::string parent_dir(const std::string& path) {
        const size_t slash = path.find_last_of('/');
        return (slash == std::string::npos) ? std::string() : path.substr(0, slash + 1);
    }

    // 相对路径合并 + "./.. 折叠"（返回小写规范键）
    std::string join_key(const std::string& base_dir, const std::string& rel) {
        std::string r = url_decode(rel);
        for (auto& c : r) if (c == '\\') c = '/';
        if (!r.empty() && r[0] == '/') r.erase(0, 1);
        std::string full = r.empty() ? base_dir : base_dir + r;

        std::vector<std::string> parts;
        size_t i = 0;
        while (i < full.size()) {
            size_t j = full.find('/', i);
            if (j == std::string::npos) j = full.size();
            std::string seg = full.substr(i, j - i);
            i = j + 1;
            if (seg.empty() || seg == ".") continue;
            if (seg == "..") {
                if (!parts.empty()) parts.pop_back();
                continue;
            }
            for (auto& c : seg) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            parts.push_back(std::move(seg));
        }
        std::string out;
        for (auto& p : parts) { if (!out.empty()) out += '/'; out += p; }
        return out;
    }

} // anonymous namespace

struct CHMBook::Impl {
    std::string book_path;
    std::string current_dir;
    std::string title;

    bookutil::RandomAccessFile file;          // 磁盘句柄背衬（按需 seek/read，不常驻整包）
    uint64_t file_size_ = 0;
    int itsf_version = 0;                      // ITSF 头部版本（2/3），parse_directory 填充
    uint64_t dir_off = 0, dir_len = 0, data_off = 0;
    uint32_t block_len = 0;                    // ITSP chunk 大小
    int32_t index_root = -1, index_head = -1;

    struct Entry {
        std::string name;                      // 原始名（转换编码后）
        std::string raw;                       // 原始字节（#SYSTEM 声明的代码页就绪后可重解码）
        std::string lower;                     // 查找键
        uint32_t space = 0;
        uint64_t start = 0, length = 0;
    };
    std::vector<Entry> entries;
    std::unordered_map<std::string, uint32_t> by_lower;

    // 压缩段
    bool compressed_ok = false;
    uint64_t content_abs = 0;
    uint64_t content_len = 0;
    uint64_t frame_len = 0;
    uint32_t reset_blkcount = 1;
    std::vector<uint64_t> block_offsets;
    chmlzx::LzxDecoder lzx;
    int last_block = -1;
    std::map<uint32_t, std::vector<uint8_t>> block_cache;
    size_t cache_bytes = 0;

    // 页面
    std::vector<uint32_t> topic_entry;         // spine 序 → entries 下标
    std::vector<std::string> topic_labels;     // hhc 提供的标题（可空）
    std::unordered_map<std::string, uint32_t> topic_by_key; // lower(path) → spine 序
    std::map<size_t, std::string> html_cache;  // 已改写主题 HTML
    size_t html_cache_bytes = 0;
    // SIMP-15：.hhk 关键字索引（#STRINGS/#TOPICS/#KL），解析期一次成型。
    std::vector<BookIndexEntry> keyword_index;
    // 字数惰性统计（首次 get_total_words 计算后缓存）
    size_t total_words = 0;
    bool words_computed = false;

    OCFPackage package;
    std::vector<OCFRef> spine;
    // 并发契约（同 EPUBBook::m_zipMtx）：LZX 状态机/帧缓存/主题 HTML 缓存可变，
    // UI/worker 并发访问同一实例时全程持锁；load 内部回调公共 get_string，故用递归锁。
    mutable std::recursive_mutex mtx;

    // ---------- 基础 ----------
    bool fetch(uint64_t off, uint64_t len, uint8_t* out) const {
        if (!file.range_ok(off, len)) return false;
        return file.read_at(off, out, static_cast<size_t>(len));
    }

    // load() 成功置位；clear_state() 复位（未 load 实例 format_info 返回空）。
    bool loaded = false;

    void clear_state() {
        loaded = false;
        book_path.clear();
        current_dir.clear();
        title.clear();
        file.close();
        file_size_ = 0;
        itsf_version = 0;
        dir_off = dir_len = data_off = 0;
        block_len = 0;
        index_root = index_head = -1;
        entries.clear();
        by_lower.clear();
        compressed_ok = false;
        content_abs = content_len = frame_len = 0;
        reset_blkcount = 1;
        block_offsets.clear();
        lzx.clear();
        last_block = -1;
        block_cache.clear();
        cache_bytes = 0;
        topic_entry.clear();
        topic_labels.clear();
        topic_by_key.clear();
        html_cache.clear();
        html_cache_bytes = 0;
        keyword_index.clear();
        total_words = 0;
        words_computed = false;
        package = OCFPackage();
        spine.clear();
    }

    // ---------- 目录解析 ----------
    bool parse_directory() {
        // ITSF 头部：小头部按需读入（≤0x60 字节）
        std::vector<uint8_t> itsf = file.read_vec(0, 0x60);
        if (itsf.size() < 0x60 || std::memcmp(itsf.data(), "ITSF", 4) != 0) { dbg("magic"); return false; }
        const uint32_t version = rd32LE(&itsf[4]);
        const uint32_t hdr_len = rd32LE(&itsf[8]);
        if (version != 2 && version != 3) { dbg("version"); return false; }
        itsf_version = static_cast<int>(version);
        if (hdr_len < (version == 3 ? 0x60u : 0x58u)) { dbg("hdr_len"); return false; }
        dir_off = rd64LE(&itsf[0x48]);
        dir_len = rd64LE(&itsf[0x50]);
        if (version == 3) data_off = rd64LE(&itsf[0x58]);
        else data_off = dir_off + dir_len;
        if (dir_off >= file_size_ || dir_len > file_size_ - dir_off) { dbg("dir_range"); return false; }

        // ITSP
        if (dir_len < 0x54) { dbg("itsp"); return false; }
        std::vector<uint8_t> itspv = file.read_vec(dir_off, 0x54);
        if (itspv.size() < 0x54 || std::memcmp(itspv.data(), "ITSP", 4) != 0) { dbg("itsp"); return false; }
        const uint8_t* itsp = itspv.data();
        if (rd32LE(itsp + 4) != 1 || rd32LE(itsp + 8) != 0x54) { dbg("itsp_fields"); return false; }
        block_len = rd32LE(itsp + 0x10);
        index_root = static_cast<int32_t>(rd32LE(itsp + 0x1C));
        index_head = static_cast<int32_t>(rd32LE(itsp + 0x20));
        const uint32_t num_blocks = rd32LE(itsp + 0x28);
        (void)num_blocks;   // 实测可为 0xFFFFFFFF，不作校验；chunk 范围由 dir_len 推导
        if (block_len < 0x1000 || block_len > 0x4000) { dbg("block_len"); return false; }
        if (block_len > dir_len) { dbg("blk_vs_dir"); return false; }
        dir_off += 0x54;                       // chunk 从 ITSP 头之后开始
        dir_len -= 0x54;
        if (index_head < 0 && index_root >= 0) index_head = 0;

        // PMGL 链遍历
        int32_t cur = index_head;
        uint32_t guard = 0;
        std::vector<bool> seen(static_cast<size_t>(dir_len / block_len) + 2, false);
        std::vector<uint8_t> chunkv;
        while (cur >= 0 && guard++ < 1000000) {
            const uint64_t chunk_abs = dir_off + static_cast<uint64_t>(cur) * block_len;
            if (chunk_abs + block_len > file_size_) break;
            const size_t ci = static_cast<size_t>(cur);
            if (ci < seen.size()) {
                if (seen[ci]) break;
                seen[ci] = true;
            }
            chunkv = file.read_vec(chunk_abs, block_len);
            if (chunkv.size() != block_len) break;
            const uint8_t* chunk = chunkv.data();
            if (std::memcmp(chunk, "PMGL", 4) != 0) break;

            const uint32_t free_space = rd32LE(chunk + 4);
            uint32_t end = (free_space <= block_len && free_space >= 0x10)
                ? block_len - free_space : block_len;
            if (end > block_len) end = block_len;

            // PMGL 条目：cword(名长) + 名 + cword(space) + cword(start) + cword(length)
            // cword = 7 位大端组，字节 ≥0x80 表示后续还有组，首个 <0x80 字节结束
            uint32_t pos = 0x14;
            auto read_cword = [&](uint64_t& val) -> bool {
                uint64_t accum = 0;
                int count = 0;
                while (pos < end) {
                    const uint8_t b = chunk[pos++];
                    if (b >= 0x80) {
                        accum = (accum << 7) + (b & 0x7F);
                        if (++count > 9) return false;
                    } else {
                        val = (accum << 7) + b;
                        return true;
                    }
                }
                return false;
            };

            while (pos < end) {
                uint64_t name_len = 0, space = 0, start = 0, length = 0;
                if (!read_cword(name_len)) break;
                if (name_len == 0 || name_len > 1024 || pos + name_len > end) break;
                Entry e;
                e.raw.assign(reinterpret_cast<const char*>(chunk + pos),
                             static_cast<size_t>(name_len));
                e.name = e.raw;
                pos += static_cast<uint32_t>(name_len);
                if (!read_cword(space) || !read_cword(start) || !read_cword(length)) break;
                if (space > 2 || start > 0x7FFFFFFFFFULL || length > CHM_MAX_ENTRY) break;
                e.space = static_cast<uint32_t>(space);
                e.start = start;
                e.length = length;
                if (!is_utf8_valid(reinterpret_cast<const uint8_t*>(e.name.data()), e.name.size()))
                    e.name = ansi_to_utf8(reinterpret_cast<const uint8_t*>(e.name.data()),
                                          static_cast<uint32_t>(e.name.size()), 936);
                entries.push_back(std::move(e));
                if (entries.size() > CHM_MAX_ENTRIES) return false;
            }
            const int32_t next = static_cast<int32_t>(rd32LE(chunk + 0x10));
            if (next == cur) break;
            cur = next;
        }

        // 目录名解码（合法 UTF-8 原样，否则按候选代码页择优）
        {
            std::vector<Entry> kept;
            kept.reserve(entries.size());
            for (auto& e : entries) {
                decode_entry_name(e);
                if (!e.lower.empty()) kept.push_back(std::move(e));
            }
            entries.swap(kept);
        }

        // 索引表
        by_lower.reserve(entries.size() * 2);
        for (uint32_t i = 0; i < entries.size(); ++i)
            by_lower.emplace(entries[i].lower, i);
        if (entries.empty()) dbg("no_entries");
        if (chm_dbg_enabled()) {
            std::fprintf(stderr, "[CHM] entries=%zu\n", entries.size());
            size_t shown = 0;
            for (const auto& e : entries) {
                if (shown++ >= 25) break;
                std::fprintf(stderr, "  [%s] space=%u start=%llu len=%llu\n",
                             e.name.c_str(), e.space,
                             (unsigned long long)e.start, (unsigned long long)e.length);
            }
        }
        return !entries.empty();
    }

    // 目录名解码：合法 UTF-8 原样，否则按代码页择优
    void decode_entry_name(Entry& e) {
        e.name = e.raw;
        if (!is_utf8_valid(reinterpret_cast<const uint8_t*>(e.raw.data()), e.raw.size()))
            e.name = decode_ansi_best(e.raw);
        e.lower = dir_key(e.name);
    }

    const Entry* find_entry(const std::string& key) const {
        auto it = by_lower.find(key);
        return (it == by_lower.end()) ? nullptr : &entries[it->second];
    }

    // ---------- 压缩段初始化 ----------
    void init_compression() {
        compressed_ok = false;
        const Entry* rt = find_entry(
            "::dataspace/storage/mscompressed/transform/"
            "{7fc28940-9d31-11d0-9b27-00a0c91e9c7c}/instancedata/resettable");
        const Entry* ctl = find_entry("::dataspace/storage/mscompressed/controldata");
        const Entry* cn = find_entry("::dataspace/storage/mscompressed/content");
        if (!rt || !ctl || !cn || rt->space != 0 || ctl->space != 0 || cn->space != 0) {
            dbg("pseudo_files");
            if (chm_dbg_enabled()) {
                for (const auto& e : entries)
                    if (e.lower.compare(0, 2, "::") == 0)
                        std::fprintf(stderr, "  pseudo: [%s] space=%u\n", e.name.c_str(), e.space);
            }
            return;
        }

        // ResetTable
        std::vector<uint8_t> buf;
        // 头部布局到 0x20 处的 8 字节 blk_len 结束，至少需 0x28 字节
        if (!read_section0(rt->start, rt->length, buf) || buf.size() < 0x28) { dbg("resettable_read"); return; }
        if (rd32LE(&buf[0]) != 2) { dbg("resettable_ver"); return; }
        const uint32_t block_count = rd32LE(&buf[4]);
        const uint32_t table_offset = rd32LE(&buf[0x0C]);
        const uint64_t uncompressed_len = rd64LE(&buf[0x10]);
        const uint64_t compressed_len = rd64LE(&buf[0x18]);
        const uint64_t blk_len = rd64LE(&buf[0x20]);
        if (block_count == 0 || block_count > 2000000) { dbg("block_count"); return; }
        if (blk_len < 0x1000 || blk_len > 0x20000) { dbg("blk_len"); return; }
        if (table_offset > buf.size() ||
            uint64_t(buf.size() - table_offset) < uint64_t(block_count) * 8) { dbg("rt_table"); return; }
        if (uncompressed_len != uint64_t(block_count) * blk_len) {
            // 最后一帧可能不满，仍要求 ≥
            if (uncompressed_len < uint64_t(block_count - 1) * blk_len) return;
        }

        // ControlData
        std::vector<uint8_t> ctl_buf;
        if (!read_section0(ctl->start, ctl->length, ctl_buf) || ctl_buf.size() < 0x18) { dbg("ctl_read"); return; }
        if (std::memcmp(&ctl_buf[4], "LZXC", 4) != 0) { dbg("ctl_magic"); return; }
        const uint32_t ctl_version = rd32LE(&ctl_buf[8]);
        uint64_t reset_interval = rd32LE(&ctl_buf[0xC]);
        uint64_t window_size = rd32LE(&ctl_buf[0x10]);
        uint64_t windows_per_reset = rd32LE(&ctl_buf[0x14]);
        if (ctl_version == 2) {
            reset_interval *= 0x8000;
            window_size *= 0x8000;
        }
        if (window_size == 0 || reset_interval == 0) { dbg("ctl_zero"); return; }
        if (window_size < 0x8000 || window_size > 0x200000) { dbg("window"); return; }
        if (reset_interval % (window_size / 2) != 0) { dbg("reset_mod"); return; }
        if (windows_per_reset == 0 || windows_per_reset > 16) windows_per_reset = 1;
        reset_blkcount = static_cast<uint32_t>(
            reset_interval / (window_size / 2) * windows_per_reset);
        if (reset_blkcount == 0) reset_blkcount = 1;
        if (reset_blkcount > 256) reset_blkcount = 256;

        // 窗口指数
        uint32_t wexp = 0;
        for (uint64_t w = window_size; w > 1; w >>= 1) ++wexp;
        if ((uint64_t(1) << wexp) != window_size) {
            dbg("window_pow2");
            if (chm_dbg_enabled())
                std::fprintf(stderr, "  window=%llu reset=%llu ver=%u ctl[0..23]=%02X %02X %02X %02X %02X %02X %02X %02X\n",
                             (unsigned long long)window_size, (unsigned long long)reset_interval,
                             rd32LE(&ctl_buf[8]),
                             ctl_buf[0], ctl_buf[1], ctl_buf[2], ctl_buf[3],
                             ctl_buf[4], ctl_buf[5], ctl_buf[6], ctl_buf[7]);
            return;
        }

        // LZX 帧长必须整除窗口大小：不整除时帧输出会跨窗口末端回绕，
        // 帧拷贝起点会下溢（audit P0-1），直接拒绝。
        if (window_size % blk_len != 0) { dbg("blk_len_mod"); return; }

        content_abs = data_off + cn->start;
        content_len = cn->length;
        frame_len = blk_len;
        if (content_abs > file_size_ || content_len > file_size_ - content_abs) {
            dbg("content_range");
            if (chm_dbg_enabled())
                std::fprintf(stderr, "  data_off=%llu cn.start=%llu cn.len=%llu filesize=%llu\n",
                             (unsigned long long)data_off, (unsigned long long)cn->start,
                             (unsigned long long)cn->length, (unsigned long long)file_size_);
            return;
        }

        block_offsets.reserve(block_count);
        for (uint32_t i = 0; i < block_count; ++i) {
            block_offsets.push_back(rd64LE(&buf[table_offset + i * 8]));
            if (block_offsets.back() > compressed_len) { dbg("block_off"); return; }
        }

        if (!lzx.init(wexp)) return;
        compressed_ok = true;
        if (chm_dbg_enabled())
            std::fprintf(stderr, "[CHM] lzx: blocks=%zu frame=%llu reset_blk=%u wexp=%u\n",
                         block_offsets.size(), (unsigned long long)frame_len,
                         reset_blkcount, wexp);
    }

    // section 0（未压缩段）原始读取：偏移相对 data_offset
    bool read_section0(uint64_t start, uint64_t length, std::vector<uint8_t>& out) const {
        if (length > CHM_MAX_ENTRY) return false;
        const uint64_t abs = data_off + start;
        if (length == 0) { out.clear(); return true; }
        if (!file.range_ok(abs, length)) return false;
        out = file.read_vec(abs, length);
        return out.size() == length;
    }

    // ---------- 压缩段读取 ----------
    bool get_frame(uint32_t n, const std::vector<uint8_t>*& out) {
        auto it = block_cache.find(n);
        if (it != block_cache.end()) { out = &it->second; return true; }

        if (!compressed_ok || n >= block_offsets.size()) return false;

        const bool continue_seq = (last_block >= 0 &&
            n == static_cast<uint32_t>(last_block + 1) &&
            n % reset_blkcount != 0);
        uint32_t from = n;
        if (!continue_seq) {
            from = n - (n % reset_blkcount);
            lzx.reset();
            last_block = -1;
        }
        for (uint32_t i = from; i <= n; ++i) {
            auto ins = block_cache.emplace(i, std::vector<uint8_t>());
            std::vector<uint8_t>& dst = ins.first->second;
            dst.resize(static_cast<size_t>(frame_len));
            const uint64_t cstart = block_offsets[i];
            const uint64_t cend = (i + 1 < block_offsets.size())
                ? block_offsets[i + 1] : content_len;
            if (cend < cstart || cend - cstart > frame_len + 6144) return false;
            const uint64_t abs_off = content_abs + cstart;
            if (!file.range_ok(abs_off, cend - cstart))
                return false;
            // LZX 参考实现允许块末尾 16 位以内的悬空读（in_end_+2）；
            // 压缩块可能紧贴 CHM 文件结尾，这里补 2 字节 pad 防真实越界
            std::vector<uint8_t> padded = file.read_vec(abs_off, cend - cstart);
            const size_t srcLen = padded.size();
            if (srcLen < 2) return false;
            padded.push_back(0);
            padded.push_back(0);
            const uint8_t* src = padded.data();
            if (!lzx.decompress(src,
                                srcLen,
                                dst.data(), dst.size()))
                return false;
            last_block = static_cast<int>(i);
            cache_bytes += dst.size();
            out = &ins.first->second;
            // 只有最后一帧才可能是请求帧；中间帧缓存供后续顺序读取复用
            if (i == n) break;
        }

        // 缓存淘汰：优先丢弃索引最小的帧（保留当前请求帧，避免悬空指针）
        while (cache_bytes > CHM_CACHE_BYTES && !block_cache.empty() &&
               block_cache.begin()->first < n) {
            auto victim = block_cache.begin();
            cache_bytes -= victim->second.size();
            block_cache.erase(victim);
        }
        return true;
    }

    bool read_stream(uint64_t start, uint64_t length, std::vector<uint8_t>& out) {
        if (!compressed_ok || length > CHM_MAX_ENTRY) return false;
        if (start + length > block_offsets.size() * frame_len &&
            start + length > content_len) return false;
        out.clear();
        out.reserve(static_cast<size_t>(length));
        uint64_t pos = start;
        while (pos < start + length) {
            const uint32_t n = static_cast<uint32_t>(pos / frame_len);
            const uint64_t off_in_frame = pos % frame_len;
            const std::vector<uint8_t>* frame = nullptr;
            if (!get_frame(n, frame)) return false;
            uint64_t take = frame_len - off_in_frame;
            if (take > start + length - pos) take = start + length - pos;
            out.insert(out.end(),
                       frame->begin() + static_cast<ptrdiff_t>(off_in_frame),
                       frame->begin() + static_cast<ptrdiff_t>(off_in_frame + take));
            pos += take;
        }
        return true;
    }

    // ---------- 条目读取（含压缩段 tag 字节剥离） ----------
    bool read_entry(size_t idx, std::vector<uint8_t>& out) {
        const Entry& e = entries[idx];
        if (e.length > CHM_MAX_ENTRY) return false;
        if (e.space == 0) {
            if (!read_section0(e.start, e.length, out)) return false;
        } else if (e.space == 1) {
            if (!read_stream(e.start, e.length, out)) return false;
            if (!out.empty()) {
                if (out[0] == 0x01) {
                    out.erase(out.begin());
                } else if (out[0] == 0x02 && out.size() >= 5) {
                    // tag + 4 字节长度前缀
                    out.erase(out.begin(), out.begin() + 5);
                } else if (out[0] <= 0x03) {
                    out.erase(out.begin());
                }
            }
        } else {
            return false;   // 未知 section
        }
        return true;
    }

    // ---------- .hhk 关键字索引（SIMP-15） ----------
    // .hhk 与 .hhc 同构（Sitemap/OBJECT/param），索引页条目多一个
    // <param name="Keyword">，<param name="Local"> 指向主题。
    // 解析拆成自由函数（scan_hhk_keywords）以便单测：没有 .hhk 的 CHM 本来
    // 就没有「索引」页，返回空表即可；任何解析异常都只影响索引，不影响正文。
    void build_keyword_index() {
        keyword_index.clear();
        // 取路径最短的 .hhk（与 .hhc 同口径）
        const Entry* hhk = nullptr;
        for (const auto& e : entries) {
            const std::string& l = e.lower;
            if (l.size() > 4 && l.compare(l.size() - 4, 4, ".hhk") == 0) {
                if (!hhk || l.size() < hhk->lower.size()) hhk = &e;
            }
        }
        if (!hhk) return;
        std::vector<uint8_t> raw;
        if (!read_entry(static_cast<size_t>(hhk - entries.data()), raw)) return;
        std::string hhk_html(reinterpret_cast<const char*>(raw.data()), raw.size());
        if (!is_utf8_valid(raw.data(), raw.size())) hhk_html = decode_ansi_best(hhk_html);
        if (hhk_html.empty()) return;
        const std::string hhk_dir = parent_dir(hhk->lower);

        std::vector<std::pair<std::string, std::string>> pairs;
        scan_hhk_keywords(hhk_html, pairs);
        keyword_index.reserve(std::min<size_t>(pairs.size(), 8000));
        for (const auto& kv : pairs) {
            if (keyword_index.size() >= 8000) break;
            std::string path = kv.second;
            std::string anchor;
            const size_t h = path.find('#');
            if (h != std::string::npos) {
                anchor = path.substr(h + 1);
                path = path.substr(0, h);
            }
            const size_t qm = path.find('?');
            if (qm != std::string::npos) path = path.substr(0, qm);
            const auto hit = topic_by_key.find(join_key(hhk_dir, path));
            if (hit == topic_by_key.end()) continue;
            BookIndexEntry en;
            en.keyword = bookutil::utf8_clip(kv.first, 120);
            en.spine = static_cast<int>(hit->second);
            en.anchor = anchor;
            keyword_index.push_back(std::move(en));
        }
        std::sort(keyword_index.begin(), keyword_index.end(),
                  [](const BookIndexEntry& a, const BookIndexEntry& b) {
                      if (a.keyword != b.keyword) return a.keyword < b.keyword;
                      if (a.spine != b.spine) return a.spine < b.spine;
                      return a.anchor < b.anchor;
                  });
        keyword_index.erase(std::unique(keyword_index.begin(), keyword_index.end(),
                                        [](const BookIndexEntry& a, const BookIndexEntry& b) {
                                            return a.keyword == b.keyword &&
                                                   a.spine == b.spine &&
                                                   a.anchor == b.anchor;
                                        }),
                            keyword_index.end());
    }

    // ---------- 主题 HTML 处理 ----------

    // 识别 meta charset；必要时把 HTML 重编码为 UTF-8
    std::string html_to_utf8(const std::vector<uint8_t>& raw) {
        std::string raw_str(reinterpret_cast<const char*>(raw.data()), raw.size());
        std::string lower = bookutil::ascii_lower(raw_str);
        int cp = 0;   // 0 = CP_ACP（Windows 数值即 0；Linux 端 plat::codepage_to_utf8 映射 ACP 等价路径）
        size_t cs = lower.find("charset=");
        while (cs != std::string::npos && cp == 0) {
            size_t vs = cs + 8;
            while (vs < raw_str.size() && (raw_str[vs] == ' ' || raw_str[vs] == '"' || raw_str[vs] == '\''))
                ++vs;
            size_t ve = vs;
            while (ve < raw_str.size() && lower[ve] >= 'a' && lower[ve] <= 'z' &&
                   (ve - vs) < 16)
                ++ve;
            std::string enc = lower.substr(vs, ve - vs);
            if (enc == "gb2312" || enc == "gbk" || enc == "gb18030" || enc == "cp936") cp = 936;
            else if (enc == "big5" || enc == "cp950") cp = 950;
            else if (enc == "shift-jis" || enc == "shift_jis" || enc == "sjis" || enc == "cp932") cp = 932;
            else if (enc == "euc-kr" || enc == "cp949") cp = 949;
            else if (enc == "windows-1251" || enc == "cp1251") cp = 1251;
            else if (enc == "windows-1252" || enc == "cp1252" || enc == "iso-8859-1" || enc == "latin1") cp = 1252;
            else if (enc == "utf-8") {
                if (is_utf8_valid(reinterpret_cast<const uint8_t*>(raw_str.data()), raw_str.size()))
                    return raw_str;
                return ansi_to_utf8(raw.data(), raw.size(), 0 /* CP_ACP */);
            }
            cs = lower.find("charset=", ve);
        }
        if (cp == 0) {
            if (is_utf8_valid(raw.data(), raw.size())) return raw_str;
            cp = 0;   // CP_ACP：保持 0，由 plat 层解释
        }
        // 替换 charset 声明为 utf-8，避免渲染器误判
        std::string out = ansi_to_utf8(raw.data(), raw.size(), cp);
        std::string out_lower = bookutil::ascii_lower(out);
        std::string result;
        size_t i = 0;
        bool replaced = false;
        while (i < out.size()) {
            size_t p = out_lower.find("charset=", i);
            if (p == std::string::npos || replaced) { result += out.substr(i); break; }
            result += out.substr(i, p - i);
            result += "charset=utf-8";
            replaced = true;
            size_t vs = p + 8;
            while (vs < out.size() && (out[vs] == ' ' || out[vs] == '"' || out[vs] == '\'')) ++vs;
            size_t ve = vs;
            while (ve < out.size() &&
                   ((out_lower[ve] >= 'a' && out_lower[ve] <= 'z') ||
                    (out_lower[ve] >= '0' && out_lower[ve] <= '9') || out_lower[ve] == '-'))
                ++ve;
            if (vs == ve) ve = vs;   // 异常时不再吞字符
            i = ve;
        }
        return result;
    }

    // 单个 URL 属性值改写：主题 → content_N.html；资源 → res_N.ext
    std::string rewrite_url(const std::string& topic_key, const std::string& val,
                            bool& replaced, bool keep_anchor) {
        replaced = false;
        std::string s = bookutil::trim_str(val);
        if (s.size() < 1) return val;
        std::string low = bookutil::ascii_lower(s);
        if (low[0] == '#' || low.compare(0, 7, "http://") == 0 ||
            low.compare(0, 8, "https://") == 0 || low.compare(0, 7, "mailto:") == 0 ||
            low.compare(0, 10, "javascript:") == 0 || low.compare(0, 6, "ms-its:") == 0 ||
            low.compare(0, 7, "mhtml:") == 0 || low.compare(0, 3, "mk:") == 0 ||
            low.compare(0, 5, "file:") == 0)
            return val;

        // 分离锚点/查询
        std::string anchor;
        std::string path = s;
        size_t h = path.find('#');
        if (h != std::string::npos) { anchor = path.substr(h); path = path.substr(0, h); }
        size_t q = path.find('?');
        if (q != std::string::npos) path = path.substr(0, q);
        if (path.empty()) return val;

        const std::string key = join_key(parent_dir(topic_key), path);
        const Entry* ent = find_entry(key);
        if (!ent) return val;

        // 是否为主题页
        auto tit = topic_by_key.find(key);
        if (tit != topic_by_key.end()) {
            replaced = true;
            std::string out = "content_" + std::to_string(tit->second + 1) + ".html";
            if (keep_anchor && !anchor.empty()) out += anchor;
            return out;
        }
        // 资源
        replaced = true;
        std::string ext;
        const size_t dot = ent->name.find_last_of('.');
        if (dot != std::string::npos) ext = ent->name.substr(dot);
        return "res_" + std::to_string(idx_of(ent)) + ext;
    }

    uint32_t idx_of(const Entry* e) const {
        return static_cast<uint32_t>(e - entries.data());
    }

    // 属性值改写主扫描（src / href / background）
    std::string rewrite_html(const std::string& html, const std::string& topic_key) {
        std::string lower = bookutil::ascii_lower(html);
        std::string out;
        out.reserve(html.size() + 64);
        size_t i = 0;
        const size_t n = html.size();
        while (i < n) {
            // 找下一个属性名出现位置
            size_t best = std::string::npos;
            const char* attr = nullptr;
            size_t attr_len = 0;
            auto scan = [&](const char* name) {
                size_t p = lower.find(name, i);
                if (p == std::string::npos) return;
                // 必须是属性名（前为非字母且后跟 '=' 或空白+ '='）
                if (p > 0 && (std::isalpha(static_cast<unsigned char>(lower[p - 1]))))
                    p = lower.find(name, p + 1);
                if (p == std::string::npos) return;
                size_t eq = p + std::strlen(name);
                while (eq < n && (lower[eq] == ' ' || lower[eq] == '\t' || lower[eq] == '\r' || lower[eq] == '\n')) ++eq;
                if (eq >= n || lower[eq] != '=') return;
                if (best == std::string::npos || p < best) { best = p; attr = name; attr_len = std::strlen(name); }
            };
            scan("src");
            scan("href");
            scan("background");
            if (best == std::string::npos) { out.append(html, i, n - i); break; }

            out.append(html, i, best - i);
            size_t eq = best + attr_len;
            while (eq < n && (lower[eq] == ' ' || lower[eq] == '\t' || lower[eq] == '\r' || lower[eq] == '\n')) ++eq;
            size_t vs = eq + 1;
            char quote = '\0';
            if (vs < n && (html[vs] == '"' || html[vs] == '\'')) { quote = html[vs]; ++vs; }
            size_t ve = vs;
            while (ve < n) {
                if (quote ? html[ve] == quote
                          : (html[ve] == '>' || html[ve] == ' ' || html[ve] == '\t' || html[ve] == '\n' || html[ve] == '\r'))
                    break;
                ++ve;
            }
            out.append(html, best, vs - best);   // 属性名 + '=' + 引号
            bool replaced = false;
            std::string newval = rewrite_url(topic_key, html.substr(vs, ve - vs),
                                             replaced, true);
            out += newval;
            if (quote) {
                if (ve < n) ++ve;
                out += quote;
            }
            i = ve;
        }
        return out;
    }

    // ---------- hhc / hhk 解析（local 相对 hhc 所在目录） ----------
    void build_topics_from_hhc(const std::string& hhc_html, const std::string& hhc_dir) {
        std::string lower = bookutil::ascii_lower(hhc_html);
        std::string cur_label;
        size_t pos = 0;
        auto find_attr_value = [&](size_t at, const char* attr) -> std::string {
            // 在 <param ...> 标签内查找 attr="value"
            size_t p = lower.find(attr, at);
            if (p == std::string::npos) return {};
            size_t eq = p + std::strlen(attr);
            while (eq < lower.size() && (lower[eq] == ' ' || lower[eq] == '\t')) ++eq;
            if (eq >= lower.size() || lower[eq] != '=') return {};
            size_t vs = eq + 1;
            char quote = '\0';
            if (vs < lower.size() && (hhc_html[vs] == '"' || hhc_html[vs] == '\'')) { quote = hhc_html[vs]; ++vs; }
            size_t ve = vs;
            while (ve < lower.size()) {
                if (quote ? hhc_html[ve] == quote
                          : (hhc_html[ve] == '>' || hhc_html[ve] == ' ' || hhc_html[ve] == '\t'))
                    break;
                ++ve;
            }
            return hhc_html.substr(vs, ve - vs);
        };
        while (true) {
            size_t param = lower.find("<param", pos);
            if (param == std::string::npos) break;
            size_t tag_end = lower.find('>', param);
            if (tag_end == std::string::npos) break;
            std::string name_v = bookutil::ascii_lower(bookutil::trim_str(find_attr_value(param, "name")));
            std::string value_v = find_attr_value(param, "value");
            if (name_v == "name") {
                cur_label = bookutil::trim_str(value_v);
            } else if (name_v == "local") {
                std::string local = bookutil::trim_str(value_v);
                std::string low = bookutil::ascii_lower(local);
                if (!local.empty() && low.compare(0, 7, "http") != 0 &&
                    low.compare(0, 10, "javascript:") != 0) {
                    std::string anchor;
                    std::string path = local;
                    size_t h = path.find('#');
                    if (h != std::string::npos) { anchor = path.substr(h); path = path.substr(0, h); }
                    const std::string key = join_key(hhc_dir, path);
                    const Entry* ent = find_entry(key);
                    if (ent) {
                        auto tit = topic_by_key.find(key);
                        if (tit == topic_by_key.end()) {
                            topic_entry.push_back(idx_of(ent));
                            topic_by_key.emplace(key, static_cast<uint32_t>(topic_entry.size() - 1));
                            topic_labels.push_back(cur_label);
                        } else if (topic_labels[tit->second].empty()) {
                            topic_labels[tit->second] = cur_label;
                        }
                    }
                }
                cur_label.clear();
            }
            pos = tag_end + 1;
        }
    }

    void build_topics_fallback() {
        std::vector<uint32_t> cand;
        for (uint32_t i = 0; i < entries.size(); ++i) {
            const std::string& l = entries[i].lower;
            if (l.size() < 4) continue;
            if (l[0] == '$' || l[0] == '#' || l.compare(0, 2, "::") == 0) continue;
            bool ok = false;
            for (const char* ext : { ".htm", ".html", ".xhtml" })
                if (l.size() > strlen(ext) && l.compare(l.size() - strlen(ext), strlen(ext), ext) == 0) ok = true;
            if (ok) cand.push_back(i);
        }
        std::sort(cand.begin(), cand.end(), [this](uint32_t a, uint32_t b) {
            return entries[a].lower < entries[b].lower;
        });
        for (uint32_t i : cand) {
            const std::string key = entries[i].lower;
            if (topic_by_key.count(key)) continue;
            topic_entry.push_back(i);
            topic_by_key.emplace(key, static_cast<uint32_t>(topic_entry.size() - 1));
            topic_labels.emplace_back();
        }
    }

    void build_toc_from_hhc(const std::string& hhc_html, const std::string& hhc_dir) {
        // P4 目录层级：跟踪 <ul> 嵌套深度，nav.order = 层级深度（TocPanel 按 order*16 缩进）
        std::string lower = bookutil::ascii_lower(hhc_html);
        std::string cur_label;
        size_t pos = 0;
        int depth = 0;
        int li_depth = 0;
        auto find_attr_value = [&](size_t at, const char* attr) -> std::string {
            size_t p = lower.find(attr, at);
            if (p == std::string::npos) return {};
            size_t eq = p + std::strlen(attr);
            while (eq < lower.size() && (lower[eq] == ' ' || lower[eq] == '\t')) ++eq;
            if (eq >= lower.size() || lower[eq] != '=') return {};
            size_t vs = eq + 1;
            char quote = '\0';
            if (vs < lower.size() && (hhc_html[vs] == '"' || hhc_html[vs] == '\'')) { quote = hhc_html[vs]; ++vs; }
            size_t ve = vs;
            while (ve < lower.size()) {
                if (quote ? hhc_html[ve] == quote
                          : (hhc_html[ve] == '>' || hhc_html[ve] == ' ' || hhc_html[ve] == '\t'))
                    break;
                ++ve;
            }
            return hhc_html.substr(vs, ve - vs);
        };
        while (true) {
            // 找最近的 param/ul//ul/li 标签，维护 <ul> 嵌套深度
            size_t next = std::string::npos;
            int which = 0;   // 1=param 2=<ul 3=</ul 4=<li
            auto scan = [&](const char* s, int kind) {
                size_t p = lower.find(s, pos);
                if (p != std::string::npos && (next == std::string::npos || p < next)) { next = p; which = kind; }
            };
            scan("<param", 1);
            scan("<ul", 2);
            scan("</ul", 3);
            scan("<li", 4);
            if (next == std::string::npos) break;
            size_t tag_end = lower.find('>', next);
            if (tag_end == std::string::npos) break;
            if (which == 2) {
                ++depth;
            } else if (which == 3) {
                if (depth > 0) --depth;
            } else if (which == 4) {
                li_depth = depth;   // 该 li 下的条目属于当前 <ul> 层级
            } else {
                std::string name_v = bookutil::ascii_lower(bookutil::trim_str(find_attr_value(next, "name")));
                std::string value_v = find_attr_value(next, "value");
                if (name_v == "name") {
                    cur_label = bookutil::trim_str(value_v);
                } else if (name_v == "local") {
                    std::string local = bookutil::trim_str(value_v);
                    std::string anchor;
                    std::string path = local;
                    size_t h = path.find('#');
                    if (h != std::string::npos) { anchor = path.substr(h); path = path.substr(0, h); }
                    const std::string key = join_key(hhc_dir, path);
                    auto tit = topic_by_key.find(key);
                    if (tit != topic_by_key.end() && package.spine.size() > tit->second) {
                        OCFNavPoint nav;
                        nav.label = cur_label.empty()
                            ? entries[topic_entry[tit->second]].name : cur_label;
                        nav.href = "content_" + std::to_string(tit->second + 1) + ".html" + anchor;
                        nav.order = li_depth;
                        package.toc.push_back(std::move(nav));
                    }
                    cur_label.clear();
                }
            }
            pos = tag_end + 1;
        }
        // B3：spine 已就绪（load 中先建 manifest/spine 后调本函数）。
        booktoc::resolve_targets(package.toc, package.spine);
    }
    std::string extract_title_text(const std::string& html) {
        std::string lower = bookutil::ascii_lower(html);
        size_t a = lower.find("<title");
        if (a == std::string::npos) return {};
        size_t gt = lower.find('>', a);
        size_t b = lower.find("</title", gt);
        if (gt == std::string::npos || b == std::string::npos) return {};
        return bookutil::trim_str(html.substr(gt + 1, b - gt - 1));
    }
};

CHMBook::CHMBook() : impl(std::make_unique<Impl>()) {}
CHMBook::~CHMBook() = default;

// ==================== 加载 ====================

bool CHMBook::load(const std::string& path) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    impl->clear_state();
    m_error.clear();
    m_errorKind = LoadErrorKind::None;
    if (path.empty()) return false;
    const std::string path8 = path;   // 入参即 UTF-8，内部统一 UTF-8 保存
    // 路径必须在任何早期失败之前落到 impl：record_failure 的 file 为空时回退到
    // get_book_path()，赋值晚于最早失败点会让错误页显示空文件名（只在早期失败路径可见）。
    impl->book_path = path8;
    {
        const size_t slash = path8.find_last_of("/\\");
        impl->current_dir = (slash != std::string::npos)
            ? path8.substr(0, slash + 1) : "./";
    }

    if (!impl->file.open(path8)) {
        m_error = "无法打开 CHM 文件（路径、权限或占用）：" + path8;
        m_errorKind = LoadErrorKind::NotFound;
        // 文件不可达：与 bookfail::default_code(NotFound) 同一个码，避免同一件事
        // 在「解析器标注」与「兜底码」两处出现两个编号。
        record_failure(bookfail::LoadErrorStage::Probe, "FS-01", "无法打开文件", path8);
        return false;
    }
    impl->file_size_ = impl->file.size();
    if (impl->file_size_ < 0x60) {   // 容器大小上限已取消（按需加载口径）
        impl->file.close();
        m_error = "文件过小，不是有效的 CHM 容器";
        m_errorKind = LoadErrorKind::Corrupt;
        record_failure(bookfail::LoadErrorStage::Probe, "CHM-01",
                       "size=" + std::to_string(impl->file_size_) + " (< 0x60)");
        return false;
    }

    if (!impl->parse_directory()) {
        impl->file.close();
        m_error = "CHM 目录结构解析失败（文件损坏或不是 CHM）";
        m_errorKind = LoadErrorKind::Corrupt;
        record_failure(bookfail::LoadErrorStage::Container, "CHM-01",
                       "ITSF/ITSP 目录头解析失败");
        return false;
    }
    impl->init_compression();
    openstage::mark_unpacked();   // 解包段：ITSF/ITSP 目录 + 压缩表就绪，以下进入 HHC 主题解析

    // 主题页
    std::string hhc_html;
    const Impl::Entry* hhc = nullptr;
    for (const auto& e : impl->entries) {
        const std::string& l = e.lower;
        if (l.size() > 4 && l.compare(l.size() - 4, 4, ".hhc") == 0) {
            if (!hhc || l.size() < hhc->lower.size()) hhc = &e;   // 取路径最短的
        }
    }
    if (hhc) {
        std::vector<uint8_t> raw;
        if (impl->read_entry(static_cast<size_t>(hhc - impl->entries.data()), raw)) {
            hhc_html.assign(reinterpret_cast<const char*>(raw.data()), raw.size());
            if (!is_utf8_valid(raw.data(), raw.size()))
                hhc_html = decode_ansi_best(
                    std::string(reinterpret_cast<const char*>(raw.data()), raw.size()));
        }
    }

    const std::string hhc_dir = hhc ? parent_dir(hhc->lower) : std::string();
    impl->build_topics_from_hhc(hhc_html, hhc_dir);
    if (impl->topic_entry.empty()) impl->build_topics_fallback();
    if (impl->topic_entry.empty()) {
        impl->clear_state();
        m_error = "CHM 中没有可显示的 HTML 页面（目录/数据损坏）";
        m_errorKind = LoadErrorKind::Corrupt;
        record_failure(bookfail::LoadErrorStage::Manifest, "CHM-01",
                       "topic 表为空（HHC 与回退扫描均未命中）");
        return false;
    }

    // OCF
    std::string name = path8;
    const size_t ps = name.find_last_of("/\\");
    if (ps != std::string::npos) name = name.substr(ps + 1);
    const size_t dot = name.find_last_of('.');
    if (dot != std::string::npos) name = name.substr(0, dot);

    impl->package.rootfile = path8;
    impl->package.opf_dir = impl->current_dir;
    impl->package.version = "CHM";
    impl->package.meta["title"] = name;
    impl->package.toc_path = "toc.hhc";

    // manifest：主题 + 资源
    for (size_t k = 0; k < impl->topic_entry.size(); ++k) {
        const std::string id = "content_" + std::to_string(k + 1);
        OCFItem item;
        item.id = id;
        item.href = id + ".html";
        item.media_type = "text/html";
        impl->package.manifest.push_back(std::move(item));

        OCFRef ref;
        ref.idref = id;
        ref.href = id + ".html";
        ref.linear = "yes";
        impl->spine.push_back(ref);
        impl->package.spine.push_back(ref);
    }
    for (uint32_t i = 0; i < impl->entries.size(); ++i) {
        const Impl::Entry& e = impl->entries[i];
        if (e.space > 1) continue;
        const std::string& l = e.lower;
        if (l.compare(0, 2, "::") == 0 || l[0] == '$' || l[0] == '#') continue;
        if (impl->topic_by_key.count(l)) continue;
        std::string ext;
        const size_t d = e.name.find_last_of('.');
        if (d != std::string::npos) ext = e.name.substr(d);
        OCFItem item;
        item.id = "res_" + std::to_string(i);
        item.href = "res_" + std::to_string(i) + ext;
        item.media_type = "application/octet-stream";
        impl->package.manifest.push_back(std::move(item));
    }

    // 标题：hhc → 首主题 <title> → 文件名
    {
        std::vector<uint8_t> raw;
        if (impl->read_entry(impl->topic_entry[0], raw)) {
            std::string html(reinterpret_cast<const char*>(raw.data()), raw.size());
            std::string t = impl->extract_title_text(html);
            if (!t.empty()) impl->title = t;
        }
    }
    if (impl->title.empty()) impl->title = name;

    // 首主题必须可解码（截断/损坏的 CHM 直接拒开，而不是打开一本空书）
    if (get_string(impl->spine[0].href).empty()) {
        impl->clear_state();
        m_error = "CHM 首主题解码失败（内容截断或压缩数据损坏）";
        m_errorKind = LoadErrorKind::Corrupt;
        record_failure(bookfail::LoadErrorStage::Resource, "CHM-01",
                       "首个 topic 解压/解码为空");
        return false;
    }

    // 目录
    impl->build_toc_from_hhc(hhc_html, hhc_dir);
    // .hhk 关键字索引（可选：解析失败不影响打开）
    impl->build_keyword_index();
    impl->loaded = true;
    return true;
}

// ==================== Book 接口 ====================

std::string CHMBook::get_string(const std::string& path) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    // 接受 content_N.html 或内部路径
    uint32_t topic_idx = 0xFFFFFFFFu;
    std::string key = dir_key(path);
    size_t h = key.find('#');
    if (h != std::string::npos) key = key.substr(0, h);
    if (key.compare(0, 8, "content_") == 0) {
        const std::string num = key.substr(8, key.find('.', 8) - 8);
        if (!num.empty() && num.find_first_not_of("0123456789") == std::string::npos) {
            const uint32_t v = static_cast<uint32_t>(std::strtoul(num.c_str(), nullptr, 10));
            if (v >= 1 && v <= impl->topic_entry.size()) topic_idx = v - 1;
        }
    }
    if (topic_idx == 0xFFFFFFFFu) {
        auto it = impl->topic_by_key.find(key);
        if (it != impl->topic_by_key.end()) topic_idx = it->second;
    }
    if (topic_idx == 0xFFFFFFFFu) return {};

    // 缓存命中
    auto cit = impl->html_cache.find(topic_idx);
    if (cit != impl->html_cache.end()) return cit->second;

    std::vector<uint8_t> raw;
    if (!impl->read_entry(impl->topic_entry[topic_idx], raw)) return {};
    std::string html = impl->html_to_utf8(raw);
    if (html.empty()) return {};
    html = impl->rewrite_html(html, impl->entries[impl->topic_entry[topic_idx]].lower);

    // 覆盖已有条目时先扣掉旧值，否则字节计数只增不减
    auto prev = impl->html_cache.find(topic_idx);
    if (prev != impl->html_cache.end()) impl->html_cache_bytes -= prev->second.size();
    impl->html_cache[topic_idx] = html;
    impl->html_cache_bytes += html.size();
    while (impl->html_cache_bytes > CHM_TOPIC_CACHE && !impl->html_cache.empty()) {
        auto victim = impl->html_cache.begin();
        // 淘汰必须同步扣减字节数：漏减会让 while 把整张缓存清空，且计数永远停在
        // 超限，此后每次取主题都 miss（重复 LZX 解压 + 编码转换 + rewrite_html）。
        impl->html_cache_bytes -= victim->second.size();
        impl->html_cache.erase(victim);
    }
    return html;
}

std::vector<uint8_t> CHMBook::get_binary(std::string base_url, std::string url) {
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    (void)base_url;
    size_t h = url.find('#');
    if (h != std::string::npos) url = url.substr(0, h);
    size_t q = url.find('?');
    if (q != std::string::npos) url = url.substr(0, q);
    if (url.empty()) return {};

    // res_N.ext
    std::string key;
    if (url.compare(0, 4, "res_") == 0) {
        const std::string num = url.substr(4, url.find('.', 4) - 4);
        if (num.empty() || num.find_first_not_of("0123456789") != std::string::npos) return {};
        const uint32_t v = static_cast<uint32_t>(std::strtoul(num.c_str(), nullptr, 10));
        if (v >= impl->entries.size()) return {};
        std::vector<uint8_t> out;
        if (!impl->read_entry(v, out)) return {};
        return out;
    }

    // 内部路径（相对资源引用兜底）
    key = join_key("", url);
    const Impl::Entry* ent = impl->find_entry(key);
    if (!ent || ent->space > 1) return {};
    std::vector<uint8_t> out;
    if (!impl->read_entry(static_cast<size_t>(ent - impl->entries.data()), out)) return {};
    return out;
}

std::string CHMBook::get_book_path() { return impl->book_path; }
std::string CHMBook::get_current_dir() { return impl->current_dir; }
std::string CHMBook::get_title() { return impl->title; }
std::string CHMBook::get_author() { return {}; }
std::string CHMBook::get_version() { return "CHM"; }

size_t CHMBook::get_total_words() {
    std::vector<std::string> hrefs;
    {
        std::lock_guard<std::recursive_mutex> lk(impl->mtx);
        if (impl->words_computed) return impl->total_words;
        hrefs.reserve(impl->spine.size());
        for (const auto& r : impl->spine) hrefs.push_back(r.href);
    }
    // 逐主题取正文（命中主题缓存则零解压）后去标签计数。
    size_t total = 0;
    for (const auto& href : hrefs) {
        const std::string html = get_string(href);
        if (html.empty()) continue;
        total += bookword::count_html(html);
    }
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (!impl->words_computed) {
        impl->total_words = total;
        impl->words_computed = true;
    }
    return impl->total_words;
}

std::string CHMBook::get_chapter_name_by_id(int spine_id) {
    if (spine_id < 0 || static_cast<size_t>(spine_id) >= impl->topic_labels.size())
        return {};
    if (!impl->topic_labels[spine_id].empty()) return impl->topic_labels[spine_id];
    const std::string& name = impl->entries[impl->topic_entry[spine_id]].name;
    const size_t slash = name.find_last_of('/');
    return (slash == std::string::npos) ? name : name.substr(slash + 1);
}

BookFormatInfo CHMBook::format_info() const {
    if (!impl) return {};
    std::lock_guard<std::recursive_mutex> lk(impl->mtx);
    if (!impl->loaded) return {};
    BookFormatInfo info;
    info.format_name = "CHM";
    if (impl->itsf_version > 0)
        info.format_version = "v" + std::to_string(impl->itsf_version);
    info.features.push_back(bookfmt::kTextLayer);
    info.features.push_back(bookfmt::kReflow);
    info.features.push_back(bookfmt::kCompression);   // MSCompressed/LZX 段
    if (!impl->package.toc.empty()) {
        info.features.push_back(bookfmt::kOutline);
        bool deep = false;
        for (const auto& n : impl->package.toc) if (n.order > 0) { deep = true; break; }
        if (deep) info.features.push_back(bookfmt::kTocHierarchy);
    }
    if (!impl->title.empty()) info.features.push_back(bookfmt::kMetadata);

    info.raw_info["itsf_version"] = std::to_string(impl->itsf_version);
    info.raw_info["topic_count"] = std::to_string(impl->spine.size());
    info.raw_info["toc_count"] = std::to_string(impl->package.toc.size());
    info.raw_info["index_count"] = std::to_string(impl->keyword_index.size());
    info.raw_info["entry_count"] = std::to_string(impl->entries.size());
    info.raw_info["compressed"] = impl->compressed_ok ? "1" : "0";
    if (!impl->title.empty()) info.raw_info["title"] = impl->title;
    return info;
}

const std::vector<BookIndexEntry>& CHMBook::get_topic_index() const { return impl->keyword_index; }

const std::vector<OCFRef>& CHMBook::get_spine() const { return impl->spine; }
const OCFPackage& CHMBook::get_ocf_package() const { return impl->package; }

void CHMBook::clear() { std::lock_guard<std::recursive_mutex> lk(impl->mtx); impl->clear_state(); }

std::string CHMBook::resolve_path(std::string base_url, std::string href) {
    (void)base_url;
    if (href.empty()) return {};
    std::string low = bookutil::ascii_lower(href);
    if (low.compare(0, 7, "http://") == 0 || low.compare(0, 8, "https://") == 0 ||
        low.compare(0, 7, "mailto:") == 0 || low.compare(0, 10, "javascript:") == 0)
        return href;   // 外部链接原样返回

    std::string anchor;
    std::string path = href;
    size_t h = path.find('#');
    if (h != std::string::npos) { anchor = path.substr(h); path = path.substr(0, h); }
    size_t q = path.find('?');
    if (q != std::string::npos) path = path.substr(0, q);

    // 已是 spine href（content_N.html[#anchor]）
    std::string plow = bookutil::ascii_lower(path);
    if (plow.compare(0, 8, "content_") == 0) return href;

    const std::string key = join_key("", path);
    if (impl->topic_by_key.count(key)) return "content_" +
        std::to_string(impl->topic_by_key[key] + 1) + ".html" + anchor;
    const Impl::Entry* ent = impl->find_entry(key);
    if (ent) {
        std::string ext;
        const size_t d = ent->name.find_last_of('.');
        if (d != std::string::npos) ext = ent->name.substr(d);
        return "res_" + std::to_string(static_cast<size_t>(ent - impl->entries.data())) + ext;
    }
    return {};
}
