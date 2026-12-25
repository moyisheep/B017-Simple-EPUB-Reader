// Book/RarUnpack.cpp —— 自研 RAR 解包器（SimpleReader CBR 支持）
//
// 支持范围：
//   * store：RAR4 method 0x30 与 RAR5 method 0（直通拷贝）。
//   * RAR4（unpver 15/20/29）：LZSS + 动态哈夫曼（三套表格式分别实现）；
//     unpver 29 的 PPMd 变体 H 混合流（含参数块初始化、escape 协议、LZ-in-PPM）。
//   * RAR5（unpver 50）：LZSS + 哈夫曼（块结构 + 滤波器声明），滤波器支持
//     delta / x86-E8 / x86-E8E9 / ARM（BL 指令改写）。
//   * RAR3 的 VM 过滤器、RAR2 音频块：拒绝并报错（不在常规流内）。
//   * 加密条目：容器层识别后不进入解包；若解包器收到无法解析的流会返回 false。
//
// 算法核对来源（仅作参考，代码全部自行实现）：
//   * unrar 源码（unpack15/20/30/50.cpp、model.cpp、coder.hpp）
//   * libarchive archive_read_support_format_rar.c / archive_ppmd7.c（Apache-2.0）
// 边界策略：所有输入读取都经过 BitReader 的边界检查；解压输出严格不超过
// unpacked_size；窗口分配不超过声明的字典大小（RAR4 ≤ 4MB，RAR5 ≤ 64MB）；
// PPMd 子分配器 ≤ 256MB（与 unrar 上限一致）。

#include "RarUnpack.h"

#include <array>
#include <cstring>
#include <algorithm>

namespace rarx {

namespace {

// ======================================================================
// 位读取器：MSB 在前，与 RAR 的 BitInput 语义一致。
// 所有 peek/skip 都做边界检查，越界置 bad 并返回 0。
// ======================================================================
class BitReader {
public:
    void setup(const uint8_t* data, size_t size) {
        data_ = data;
        size_ = size;
        bit_ = 0;
        bad_ = false;
    }
    bool bad() const { return bad_; }
    size_t bit_pos() const { return bit_; }
    void set_bit_pos(size_t pos) { bit_ = pos; }
    size_t byte_pos() const { return bit_ >> 3; }
    // 输入已全部消耗（unrar UnpReadBuf30 返回 false 的等价判定）
    bool at_end() const { return bit_ >= size_ * 8; }

    // 预读 cnt 位（cnt <= 32），不消耗。
    // 末尾不足时以 0 填充（与 unrar/libarchive 一致：码位本身仍在缓冲内时
    // 解码不受影响，多余位只是填充）；真正越过末尾由 skip 置 bad。
    uint32_t peek(size_t cnt) {
        if (cnt == 0) return 0;
        if (bad_ || bit_ >= size_ * 8) { if (bit_ > size_ * 8) bad_ = true; return 0; }
        size_t byte = bit_ >> 3;
        unsigned off = (unsigned)(bit_ & 7);
        uint64_t acc = 0;
        for (unsigned k = 0; k < 6; k++) {          // 48 位窗口覆盖 cnt<=32
            size_t idx = byte + k;
            acc = (acc << 8) | (idx < size_ ? data_[idx] : 0);
        }
        unsigned shift = (unsigned)(48 - off - cnt);
        return (uint32_t)((acc >> shift) & mask32(cnt));
    }
    void skip(size_t cnt) {
        if (bad_) return;
        if (bit_ + cnt > size_ * 8) {
            bit_ = size_ * 8;
            bad_ = true;                            // 越过输入末尾 = 截断
            return;
        }
        bit_ += cnt;
    }
    // 读取 n 位并消耗（n <= 32）。
    uint32_t read_bits(size_t cnt) {
        uint32_t v = peek(cnt);
        skip(cnt);
        return v;
    }
    // 按字节对齐（跳过当前字节内的剩余位）。
    void align() {
        size_t rem = bit_ & 7;
        if (rem) skip(8 - rem);
    }
    // 读取一个字节（要求当前字节对齐；PPMd 流始终按整字节消费）。
    uint8_t read_u8() { return (uint8_t)read_bits(8); }
    // 对齐后读取一个字节。
    uint8_t read_u8_aligned() { align(); return read_u8(); }

private:
    static uint32_t mask32(size_t cnt) {
        return (cnt >= 32) ? 0xFFFFFFFFu : (uint32_t)((1u << cnt) - 1);
    }
    const uint8_t* data_ = nullptr;
    size_t size_ = 0;
    size_t bit_ = 0;
    bool bad_ = false;
};

// ======================================================================
// 规范哈夫曼解码表（RAR4 / RAR5 共用）。
// 由码长数组构建；解码时对 16 位窗口逐长度比较（与 unrar MakeDecodeTables
// 的 decode_len/decode_pos 方案等价，此处用左对齐起始码实现）。
// ======================================================================
class HuffTable {
public:
    // 用 lengths[0..n) 构建表；码长 0 表示该符号不参与。
    // 空表（全 0）合法：有效流不会查询它（unrar/libarchive 同样接受）；
    // 超额分配（Kraft 和 > 1）返回 false。
    // P3-b（审阅第 1 轮）：n 超出 syms_[512] 容量时拒绝，防未来调用方越界写。
    bool build(const uint8_t* lengths, int n) {
        if (n <= 0 || n > static_cast<int>(sizeof(syms_) / sizeof(syms_[0]))) return false;
        counts_.fill(0);
        n_syms_ = 0;
        for (int i = 0; i < n; i++) {
            unsigned len = lengths[i] & 15;
            counts_[len]++;
            if (len) n_syms_++;
        }
        counts_[0] = 0;
        // 左对齐起始码与起始下标
        uint32_t left = 0;   // 下一长度的起始码（左对齐 16 位）
        int idx = 0;
        for (int len = 1; len <= 15; len++) {
            start_code_[len] = left;
            start_idx_[len] = idx;
            left += (uint32_t)counts_[len] << (16 - len);
            idx += counts_[len];
        }
        if (left > (1u << 16)) return false;    // 超额分配，拒绝
        // 符号按（长度, 符号号）排序填入
        int offs[16];
        for (int len = 1; len <= 15; len++) offs[len] = start_idx_[len];
        for (int i = 0; i < n; i++) {
            unsigned len = lengths[i] & 15;
            if (len) syms_[(size_t)offs[len]++] = (uint16_t)i;
        }
        return true;
    }

    // 解码一个符号；失败返回 -1（不消耗已 peek 的位由调用方决定，这里
    // 只有整码成功才 skip）。
    int decode(BitReader& br) const {
        if (bad_state_) return -1;
        uint32_t f = br.peek(16);
        for (int len = 1; len <= 15; len++) {
            uint32_t cnt = counts_[len];
            if (!cnt) continue;
            uint32_t hi = start_code_[len] + (cnt << (16 - len));
            if (f < hi) {
                br.skip((size_t)len);
                return syms_[(size_t)(start_idx_[len] + ((f - start_code_[len]) >> (16 - len)))];
            }
        }
        return -1;
    }

private:
    std::array<uint16_t, 16> counts_{};
    std::array<uint32_t, 16> start_code_{};
    std::array<int, 16> start_idx_{};
    uint16_t syms_[512]{};
    int n_syms_ = 0;
    bool bad_state_ = false;   // 预留（当前 build 失败后不会再被使用）
};

// ======================================================================
// PPMd 变体 H（PPMdH）解码模型 + RAR 风格范围解码器。
// 算法与 unrar model.cpp / libarchive archive_ppmd7.c 一致：
//   * 12 字节上下文单元、6 字节状态、偏移引用（非指针）；
//   * 单元分配器（38 档尺寸 + 空闲链 + 黏合回收）；
//   * BIN_SCALE = 1<<14，概率更新用 GET_MEAN；
//   * RAR 范围解码器：Bottom = 0x8000，Low 参与阈值计算。
// ======================================================================
constexpr int PPMD_NUM_INDEXES = 38;
constexpr int PPMD_UNIT_SIZE = 12;
constexpr int PPMD_MAX_ORDER = 64;
constexpr int PPMD_PERIOD_BITS = 7;
constexpr int PPMD_INT_BITS = 7;
constexpr int PPMD_BIN_SCALE = 1 << (PPMD_INT_BITS + PPMD_PERIOD_BITS); // 1<<14
constexpr uint32_t PPMD_TOP_VALUE = 1u << 24;
constexpr uint32_t PPMD_BOTTOM = 1u << 15;
constexpr int PPMD_MAX_FREQ = 124;

const uint16_t kInitBinEsc[8] = {0x3CDD, 0x1F3F, 0x59BF, 0x48F3, 0x64A1, 0x5ABC, 0x6632, 0x6051};
const uint8_t kExpEscape[16] = {25, 14, 9, 7, 5, 5, 4, 4, 4, 3, 3, 3, 2, 2, 2, 2};

inline uint32_t ppmd_get_mean(uint32_t summ) {
    return (summ + (1u << (PPMD_PERIOD_BITS - 2))) >> PPMD_PERIOD_BITS;
}

struct PpmdSee {
    uint16_t summ = 0;
    uint8_t shift = 0;
    uint8_t count = 0;
    void update() {
        if (shift < PPMD_PERIOD_BITS && --count == 0) {
            summ = (uint16_t)(summ << 1);
            count = (uint8_t)(3 << shift++);
        }
    }
};

// 池内结构（偏移引用，布局与 unrar/7-Zip 一致）
struct PpmdCtx {           // 12 字节单元
    uint16_t num_stats;
    uint16_t summ_freq;
    uint32_t stats;        // 状态数组偏移（num_stats==1 时未用）
    uint32_t suffix;       // 后缀上下文偏移（0 = 无）
};
struct PpmdState {         // 6 字节，两个状态占一个单元
    uint8_t sym;
    uint8_t freq;
    uint16_t succ_lo;
    uint16_t succ_hi;
};
struct PpmdNode {          // 12 字节，仅空闲链黏合期使用
    uint16_t stamp;
    uint16_t nu;
    uint32_t next;
    uint32_t prev;
};

// RAR 风格范围解码器（字节流经共享 BitReader）
class PpmdRange {
public:
    void attach(BitReader* br) { br_ = br; }
    bool ok() const { return !br_->bad(); }

    bool init() {
        low_ = 0;
        bottom_ = 0;
        range_ = 0xFFFFFFFFu;
        code_ = 0;
        for (int i = 0; i < 4; i++) code_ = (code_ << 8) | next_byte();
        bool good = (code_ < 0xFFFFFFFFu);
        bottom_ = PPMD_BOTTOM;
        return good && !br_->bad();
    }
    uint32_t get_threshold(uint32_t total) {
        range_ /= total;
        return (code_ - low_) / range_;
    }
    void decode(uint32_t start, uint32_t size) {
        low_ += start * range_;
        range_ *= size;
        normalize();
    }
    uint32_t decode_bit(uint32_t size0) {
        uint32_t value = get_threshold(PPMD_BIN_SCALE);
        if (value < size0) { decode(0, size0); return 0; }
        decode(size0, PPMD_BIN_SCALE - size0);
        return 1;
    }

private:
    uint8_t next_byte() { return br_->read_u8_aligned(); }
    void normalize() {
        for (;;) {
            if ((low_ ^ (low_ + range_)) >= PPMD_TOP_VALUE) {
                if (range_ >= bottom_) break;
                range_ = (uint32_t)(-(int32_t)low_) & (bottom_ - 1);
            }
            code_ = (code_ << 8) | next_byte();
            range_ <<= 8;
            low_ <<= 8;
        }
    }
    BitReader* br_ = nullptr;
    uint32_t low_ = 0, code_ = 0, range_ = 0, bottom_ = 0;
};

class PpmdModel {
public:
    // —— 池内访问 ——
    PpmdCtx* ctx(uint32_t off) { return (PpmdCtx*)(pool_.data() + off); }
    PpmdState* stats_of(PpmdCtx* c) { return (PpmdState*)(pool_.data() + c->stats); }
    PpmdState* one_state(uint32_t ctx_off) { return (PpmdState*)(pool_.data() + ctx_off + 2); }
    PpmdNode* node(uint32_t off) { return (PpmdNode*)(pool_.data() + off); }
    PpmdState* state(uint32_t off) { return (PpmdState*)(pool_.data() + off); }

    static uint32_t succ_of(const PpmdState* s) {
        return (uint32_t)s->succ_lo | ((uint32_t)s->succ_hi << 16);
    }
    static void set_succ(PpmdState* s, uint32_t v) {
        s->succ_lo = (uint16_t)(v & 0xFFFF);
        s->succ_hi = (uint16_t)((v >> 16) & 0xFFFF);
    }
    static void swap_states(PpmdState* a, PpmdState* b) {
        PpmdState t = *a;
        *a = *b;
        *b = t;
    }

    bool allocated() const { return !pool_.empty(); }

    bool alloc_bytes(uint32_t sz) {
        if (!pool_.empty() && size_ == sz) return true;
        if (sz < (uint32_t)PPMD_UNIT_SIZE) return false;
        std::vector<uint8_t>().swap(pool_);
        align_off_ = 4 - (sz & 3);
        pool_.assign((size_t)align_off_ + sz + PPMD_UNIT_SIZE, 0);
        size_ = sz;
        return true;
    }

    void init(int max_order) {
        max_order_ = max_order;
        restart_model();
        dummy_see_.shift = PPMD_PERIOD_BITS;
        dummy_see_.summ = 0;
        dummy_see_.count = 64;
        inited_ = true;
    }

    // 解码一个符号：0..255 = 字节；-1 = 模型损坏；-2 = 计数越界
    int decode_symbol(PpmdRange& rc);

    // 构建静态索引表（首次分配前调用一次）
    void construct_tables();

private:
    void restart_model();
    void glue_free_blocks();
    void insert_node(uint32_t off, unsigned indx) {
        *(uint32_t*)(pool_.data() + off) = free_list_[indx];
        free_list_[indx] = off;
    }
    uint32_t remove_node(unsigned indx) {
        uint32_t off = free_list_[indx];
        free_list_[indx] = *(uint32_t*)(pool_.data() + off);
        return off;
    }
    void split_block(uint32_t ptr, unsigned old_indx, unsigned new_indx);
    uint32_t alloc_units_rare(unsigned indx);
    uint32_t alloc_units(unsigned indx);
    uint32_t shrink_units(uint32_t old_off, unsigned old_nu, unsigned new_nu);
    void mem12cpy(uint32_t dst, uint32_t src, unsigned num);
    uint32_t create_successors(bool skip);
    void update_model();
    void rescale();
    PpmdSee* make_esc_freq(unsigned num_masked, uint32_t* esc_freq);
    void next_context();
    void update1();
    void update1_0();
    void update_bin();
    void update2();

    // —— 变量（与 unrar/7-Zip PPMdH 一致）——
    std::vector<uint8_t> pool_;
    uint32_t align_off_ = 0;
    uint32_t size_ = 0;
    uint32_t text_ = 0, units_start_ = 0, lo_unit_ = 0, hi_unit_ = 0;
    uint32_t glue_count_ = 0;
    int order_fall_ = 0, init_esc_ = 0, prev_success_ = 0;
    int max_order_ = 0, hi_bits_flag_ = 0;
    int32_t run_length_ = 0, init_rl_ = 0;
    uint32_t min_ctx_ = 0, max_ctx_ = 0;
    uint32_t found_state_ = 0;
    uint8_t ns2bsindx_[256]{}, ns2indx_[256]{}, hb2flag_[256]{};
    PpmdSee dummy_see_;
    PpmdSee see_[25][16];
    uint16_t bin_summ_[128][64]{};
    uint8_t units2indx_[128]{}, indx2units_[PPMD_NUM_INDEXES]{};
    uint32_t free_list_[PPMD_NUM_INDEXES]{};
    bool inited_ = false;
};

void PpmdModel::construct_tables() {
    unsigned i, k, m;
    for (i = 0, k = 0; i < (unsigned)PPMD_NUM_INDEXES; i++) {
        unsigned step = (i >= 12 ? 4u : (i >> 2) + 1u);
        do { units2indx_[k++] = (uint8_t)i; } while (--step);
        indx2units_[i] = (uint8_t)k;
    }
    ns2bsindx_[0] = (uint8_t)(0 << 1);
    ns2bsindx_[1] = (uint8_t)(1 << 1);
    memset(ns2bsindx_ + 2, (int)(2 << 1), 9);
    memset(ns2bsindx_ + 11, (int)(3 << 1), 256 - 11);
    for (i = 0; i < 3; i++) ns2indx_[i] = (uint8_t)i;
    for (m = i, k = 1; i < 256; i++) {
        ns2indx_[i] = (uint8_t)m;
        if (--k == 0) k = (++m) - 2;
    }
    memset(hb2flag_, 0, 0x40);
    memset(hb2flag_ + 0x40, 8, 0x100 - 0x40);
}

void PpmdModel::restart_model() {
    memset(free_list_, 0, sizeof(free_list_));
    text_ = align_off_;
    hi_unit_ = text_ + size_;
    lo_unit_ = units_start_ = hi_unit_ - size_ / 8 / PPMD_UNIT_SIZE * 7 * PPMD_UNIT_SIZE;
    glue_count_ = 0;
    order_fall_ = max_order_;
    run_length_ = init_rl_ = -(int32_t)((max_order_ < 12) ? max_order_ : 12) - 1;
    prev_success_ = 0;
    min_ctx_ = max_ctx_ = (hi_unit_ -= PPMD_UNIT_SIZE);
    ctx(min_ctx_)->suffix = 0;
    ctx(min_ctx_)->num_stats = 256;
    ctx(min_ctx_)->summ_freq = 256 + 1;
    found_state_ = lo_unit_;
    lo_unit_ += (uint32_t)(256 / 2 * PPMD_UNIT_SIZE);
    ctx(min_ctx_)->stats = found_state_;
    for (unsigned i = 0; i < 256; i++) {
        PpmdState* s = state(found_state_) + i;
        s->sym = (uint8_t)i;
        s->freq = 1;
        set_succ(s, 0);
    }
    for (unsigned i = 0; i < 128; i++)
        for (unsigned k = 0; k < 8; k++) {
            uint16_t val = (uint16_t)(PPMD_BIN_SCALE - kInitBinEsc[k] / (i + 2));
            for (unsigned m = 0; m < 64; m += 8) bin_summ_[i][k + m] = val;
        }
    for (unsigned i = 0; i < 25; i++)
        for (unsigned k = 0; k < 16; k++) {
            PpmdSee* s = &see_[i][k];
            s->summ = (uint16_t)((5 * i + 10) << (s->shift = PPMD_PERIOD_BITS - 4));
            s->count = 4;
        }
}

void PpmdModel::split_block(uint32_t ptr, unsigned old_indx, unsigned new_indx) {
    unsigned i, nu = (unsigned)(indx2units_[old_indx] - indx2units_[new_indx]);
    ptr += (uint32_t)(indx2units_[new_indx] * PPMD_UNIT_SIZE);
    if (indx2units_[i = units2indx_[nu - 1]] != nu) {
        unsigned k = indx2units_[--i];
        insert_node(ptr + (uint32_t)(k * PPMD_UNIT_SIZE), nu - k - 1);
    }
    insert_node(ptr, i);
}

void PpmdModel::glue_free_blocks() {
    uint32_t head = align_off_ + size_;
    uint32_t n = head;
    unsigned i;
    glue_count_ = 255;
    // 建立空闲块双链
    for (i = 0; i < (unsigned)PPMD_NUM_INDEXES; i++) {
        uint16_t nu = indx2units_[i];
        uint32_t next = free_list_[i];
        free_list_[i] = 0;
        while (next != 0) {
            PpmdNode* nd = node(next);
            nd->next = n;
            n = node(n)->prev = next;
            next = *(const uint32_t*)nd;   // 空闲链 next 指针存于偏移 0
            nd->stamp = 0;
            nd->nu = nu;
        }
    }
    node(head)->stamp = 1;
    node(head)->next = n;
    node(n)->prev = head;
    if (lo_unit_ != hi_unit_) node(lo_unit_)->stamp = 1;
    // 黏合相邻空闲块
    while (n != head) {
        PpmdNode* nd = node(n);
        uint32_t nu = nd->nu;
        for (;;) {
            PpmdNode* node2 = node(n) + nu;
            nu += node2->nu;
            if (node2->stamp != 0 || nu >= 0x10000) break;
            node(node2->prev)->next = node2->next;
            node(node2->next)->prev = node2->prev;
            nd->nu = (uint16_t)nu;
        }
        n = nd->next;
    }
    // 重建各档空闲链
    for (n = node(head)->next; n != head;) {
        PpmdNode* nd = node(n);
        unsigned nu;
        uint32_t next = nd->next;
        for (nu = nd->nu; nu > 128; nu -= 128, nd += 128)
            insert_node((uint32_t)((uint8_t*)nd - pool_.data()), PPMD_NUM_INDEXES - 1);
        unsigned i2;
        if (indx2units_[i2 = units2indx_[nu - 1]] != nu) {
            unsigned k = indx2units_[--i2];
            insert_node((uint32_t)((uint8_t*)nd - pool_.data()) + (uint32_t)(k * PPMD_UNIT_SIZE), nu - k - 1);
        }
        insert_node((uint32_t)((uint8_t*)nd - pool_.data()), i2);
        n = next;
    }
}

uint32_t PpmdModel::alloc_units_rare(unsigned indx) {
    unsigned i;
    if (glue_count_ == 0) {
        glue_free_blocks();
        if (free_list_[indx] != 0) return remove_node(indx);
    }
    i = indx;
    do {
        if (++i == (unsigned)PPMD_NUM_INDEXES) {
            uint32_t num_bytes = (uint32_t)(indx2units_[indx] * PPMD_UNIT_SIZE);
            glue_count_--;
            return ((units_start_ - text_) > num_bytes) ? (units_start_ -= num_bytes) : 0;
        }
    } while (free_list_[i] == 0);
    uint32_t rv = remove_node(i);
    split_block(rv, i, indx);
    return rv;
}

uint32_t PpmdModel::alloc_units(unsigned indx) {
    if (free_list_[indx] != 0) return remove_node(indx);
    uint32_t num_bytes = (uint32_t)(indx2units_[indx] * PPMD_UNIT_SIZE);
    if (num_bytes <= hi_unit_ - lo_unit_) {
        uint32_t rv = lo_unit_;
        lo_unit_ += num_bytes;
        return rv;
    }
    return alloc_units_rare(indx);
}

void PpmdModel::mem12cpy(uint32_t dst, uint32_t src, unsigned num) {
    uint32_t* d = (uint32_t*)(pool_.data() + dst);
    const uint32_t* s = (const uint32_t*)(pool_.data() + src);
    do {
        d[0] = s[0]; d[1] = s[1]; d[2] = s[2];
        s += 3; d += 3;
    } while (--num);
}

uint32_t PpmdModel::shrink_units(uint32_t old_off, unsigned old_nu, unsigned new_nu) {
    unsigned i0 = units2indx_[old_nu - 1];
    unsigned i1 = units2indx_[new_nu - 1];
    if (i0 == i1) return old_off;
    if (free_list_[i1] != 0) {
        uint32_t ptr = remove_node(i1);
        mem12cpy(ptr, old_off, new_nu);
        insert_node(old_off, i0);
        return ptr;
    }
    split_block(old_off, i0, i1);
    return old_off;
}

uint32_t PpmdModel::create_successors(bool skip) {
    PpmdState up_state;
    uint32_t c = min_ctx_;
    uint32_t up_branch = succ_of(state(found_state_));
    PpmdState* ps[PPMD_MAX_ORDER];
    unsigned num_ps = 0;
    if (!skip) ps[num_ps++] = state(found_state_);
    while (ctx(c)->suffix) {
        PpmdState* s;
        c = ctx(c)->suffix;
        if (ctx(c)->num_stats != 1) {
            // 畸形流防护：符号必须在统计表范围内命中，否则终止（原无界扫描可越界）
            PpmdState* st0 = stats_of(ctx(c));
            PpmdState* stEnd = st0 + ctx(c)->num_stats;
            for (s = st0; s < stEnd && s->sym != state(found_state_)->sym; s++) {}
            if (s >= stEnd) return 0;
        } else {
            s = one_state(c);
        }
        uint32_t successor = succ_of(s);
        if (successor != up_branch) {
            c = successor;
            if (num_ps == 0) return c;
            break;
        }
        if (num_ps >= (unsigned)PPMD_MAX_ORDER) return 0;
        ps[num_ps++] = s;
    }
    up_state.sym = *(const uint8_t*)(pool_.data() + up_branch);
    set_succ(&up_state, up_branch + 1);
    if (ctx(c)->num_stats == 1) {
        up_state.freq = one_state(c)->freq;
    } else {
        uint32_t cf, s0;
        PpmdState* s;
        for (s = stats_of(ctx(c)); s->sym != up_state.sym; s++) {}
        cf = s->freq - 1;
        s0 = ctx(c)->summ_freq - ctx(c)->num_stats - cf;
        up_state.freq = (uint8_t)(1 + ((2 * cf <= s0) ? (5 * cf > s0) : ((2 * cf + 3 * s0 - 1) / (2 * s0))));
    }
    while (num_ps != 0) {
        uint32_t c1;
        if (hi_unit_ != lo_unit_) c1 = (hi_unit_ -= PPMD_UNIT_SIZE);
        else if (free_list_[0] != 0) c1 = remove_node(0);
        else {
            c1 = alloc_units_rare(0);
            if (c1 == 0) return 0;
        }
        ctx(c1)->num_stats = 1;
        *one_state(c1) = up_state;
        ctx(c1)->suffix = c;
        set_succ(ps[--num_ps], c1);
        c = c1;
    }
    return c;
}

void PpmdModel::update_model() {
    uint32_t f_successor = succ_of(state(found_state_));
    uint32_t successor, c;    if (state(found_state_)->freq < PPMD_MAX_FREQ / 4 && ctx(min_ctx_)->suffix != 0) {
        c = ctx(min_ctx_)->suffix;
        if (ctx(c)->num_stats == 1) {
            PpmdState* s = one_state(c);
            if (s->freq < 32) s->freq++;
        } else {
            PpmdState* s = stats_of(ctx(c));
            if (s->sym != state(found_state_)->sym) {
                do { s++; } while (s->sym != state(found_state_)->sym);
                if (s[0].freq >= s[-1].freq) {
                    swap_states(&s[0], &s[-1]);
                    s--;
                }
            }
            if (s->freq < PPMD_MAX_FREQ - 9) {
                s->freq += 2;
                ctx(c)->summ_freq = (uint16_t)(ctx(c)->summ_freq + 2);
            }
        }
    }
    if (order_fall_ == 0) {
        min_ctx_ = max_ctx_ = create_successors(true);
        if (min_ctx_ == 0) { restart_model(); return; }
        set_succ(state(found_state_), min_ctx_);
        return;
    }
    *(uint8_t*)(pool_.data() + text_) = state(found_state_)->sym;
    text_++;
    successor = text_;
    if (text_ >= units_start_) { restart_model(); return; }
    if (f_successor) {
        if (f_successor <= successor) {
            uint32_t cs = create_successors(false);
            if (cs == 0) { restart_model(); return; }
            f_successor = cs;
        }
        if (--order_fall_ == 0) {
            successor = f_successor;
            text_ -= (max_ctx_ != min_ctx_) ? 1u : 0u;
        }
    } else {
        set_succ(state(found_state_), successor);
        f_successor = min_ctx_;
    }
    unsigned ns;
    uint32_t s0 = ctx(min_ctx_)->summ_freq -
                  (unsigned)(ns = ctx(min_ctx_)->num_stats) -
                  (uint32_t)(state(found_state_)->freq - 1);
    for (c = max_ctx_; c != min_ctx_; c = ctx(c)->suffix) {
        unsigned ns1 = ctx(c)->num_stats;
        uint32_t cf, sf;
        if (ns1 != 1) {
            if ((ns1 & 1) == 0) {
                unsigned old_nu = ns1 >> 1;
                unsigned i = units2indx_[old_nu - 1];
                if (i != units2indx_[old_nu]) {
                    uint32_t ptr = alloc_units(i + 1);
                    if (ptr == 0) { restart_model(); return; }
                    uint32_t old_ptr = ctx(c)->stats;
                    mem12cpy(ptr, old_ptr, old_nu);
                    insert_node(old_ptr, i);
                    ctx(c)->stats = ptr;
                }
            }
            ctx(c)->summ_freq = (uint16_t)(ctx(c)->summ_freq + (2 * ns1 < ns ? 1u : 0u) +
                2u * (unsigned)((4 * ns1 <= ns) & (ctx(c)->summ_freq <= 8u * ns1)));
        } else {
            uint32_t ptr = alloc_units(0);
            if (ptr == 0) { restart_model(); return; }
            PpmdState* s = state(ptr);
            *s = *one_state(c);
            ctx(c)->stats = ptr;
            if (s->freq < PPMD_MAX_FREQ / 4 - 1) s->freq = (uint8_t)(s->freq << 1);
            else s->freq = (uint8_t)(PPMD_MAX_FREQ - 4);
            ctx(c)->summ_freq = (uint16_t)(s->freq + init_esc_ + (ns > 3 ? 1u : 0u));
        }
        cf = 2u * (uint32_t)state(found_state_)->freq * (uint32_t)(ctx(c)->summ_freq + 6);
        sf = s0 + ctx(c)->summ_freq;
        if (cf < 6 * sf) {
            cf = 1u + (cf > sf ? 1u : 0u) + (cf >= 4 * sf ? 1u : 0u);
            ctx(c)->summ_freq = (uint16_t)(ctx(c)->summ_freq + 3);
        } else {
            cf = 4u + (cf >= 9 * sf ? 1u : 0u) + (cf >= 12 * sf ? 1u : 0u) + (cf >= 15 * sf ? 1u : 0u);
            ctx(c)->summ_freq = (uint16_t)(ctx(c)->summ_freq + cf);
        }
        PpmdState* s = stats_of(ctx(c)) + ns1;
        set_succ(s, successor);
        s->sym = state(found_state_)->sym;
        s->freq = (uint8_t)cf;
        ctx(c)->num_stats = (uint16_t)(ns1 + 1);
    }
    max_ctx_ = min_ctx_ = f_successor;
}

void PpmdModel::rescale() {
    unsigned i, adder, sum_freq, esc_freq;
    PpmdState* stats = stats_of(ctx(min_ctx_));
    PpmdState* s = state(found_state_);
    {
        PpmdState tmp = *s;
        for (; s != stats; s--) s[0] = s[-1];
        *s = tmp;
    }
    esc_freq = ctx(min_ctx_)->summ_freq - s->freq;
    s->freq = (uint8_t)(s->freq + 4);
    adder = (order_fall_ != 0) ? 1u : 0u;
    s->freq = (uint8_t)((s->freq + adder) >> 1);
    sum_freq = s->freq;
    i = ctx(min_ctx_)->num_stats - 1;
    do {
        esc_freq -= (++s)->freq;
        s->freq = (uint8_t)((s->freq + adder) >> 1);
        sum_freq += s->freq;
        if (s[0].freq > s[-1].freq) {
            PpmdState* s1 = s;
            PpmdState tmp = *s1;
            do { s1[0] = s1[-1]; } while (--s1 != stats && tmp.freq > s1[-1].freq);
            *s1 = tmp;
        }
    } while (--i);
    if (s->freq == 0) {
        unsigned num_stats = ctx(min_ctx_)->num_stats;
        unsigned n0, n1;
        do { i++; } while ((--s)->freq == 0);
        esc_freq += i;
        ctx(min_ctx_)->num_stats = (uint16_t)(ctx(min_ctx_)->num_stats - i);
        if (ctx(min_ctx_)->num_stats == 1) {
            PpmdState tmp = *stats;
            do {
                tmp.freq = (uint8_t)(tmp.freq - (tmp.freq >> 1));
                esc_freq >>= 1;
            } while (esc_freq > 1);
            insert_node((uint32_t)((uint8_t*)stats - pool_.data()),
                        units2indx_[(((num_stats + 1) >> 1)) - 1]);
            found_state_ = min_ctx_ + 2;   // OneState 位于上下文 +2
            *(state(found_state_)) = tmp;
            return;
        }
        n0 = (num_stats + 1) >> 1;
        n1 = (ctx(min_ctx_)->num_stats + 1) >> 1;
        if (n0 != n1) ctx(min_ctx_)->stats = shrink_units(ctx(min_ctx_)->stats, n0, n1);
    }
    ctx(min_ctx_)->summ_freq = (uint16_t)(sum_freq + esc_freq - (esc_freq >> 1));
    found_state_ = ctx(min_ctx_)->stats;
}

PpmdSee* PpmdModel::make_esc_freq(unsigned num_masked, uint32_t* esc_freq) {
    PpmdSee* see_p;
    unsigned non_masked = ctx(min_ctx_)->num_stats - num_masked;
    if (ctx(min_ctx_)->num_stats != 256) {
        see_p = &see_[ns2indx_[non_masked - 1]]
            [(non_masked < (unsigned)ctx(ctx(min_ctx_)->suffix)->num_stats - (unsigned)ctx(min_ctx_)->num_stats ? 1u : 0u) +
             2u * (unsigned)(ctx(min_ctx_)->summ_freq < 11u * ctx(min_ctx_)->num_stats) +
             4u * (unsigned)(num_masked > non_masked) +
             (unsigned)hi_bits_flag_];
        unsigned r = see_p->summ >> see_p->shift;
        see_p->summ = (uint16_t)(see_p->summ - r);
        *esc_freq = r + (r == 0 ? 1u : 0u);
    } else {
        see_p = &dummy_see_;
        *esc_freq = 1;
    }
    return see_p;
}

void PpmdModel::next_context() {
    uint32_t c = succ_of(state(found_state_));
    if (order_fall_ == 0 && c > text_) min_ctx_ = max_ctx_ = c;
    else update_model();
}

void PpmdModel::update1() {
    PpmdState* s = state(found_state_);
    s->freq = (uint8_t)(s->freq + 4);
    ctx(min_ctx_)->summ_freq = (uint16_t)(ctx(min_ctx_)->summ_freq + 4);
    if (s[0].freq > s[-1].freq) {
        swap_states(&s[0], &s[-1]);
        found_state_ = (uint32_t)((uint8_t*)--s - pool_.data());
        if (s->freq > PPMD_MAX_FREQ) rescale();
    }
    next_context();
}

void PpmdModel::update1_0() {
    prev_success_ = (2 * state(found_state_)->freq > ctx(min_ctx_)->summ_freq) ? 1 : 0;
    run_length_ += prev_success_;
    ctx(min_ctx_)->summ_freq = (uint16_t)(ctx(min_ctx_)->summ_freq + 4);
    if ((state(found_state_)->freq += 4) > PPMD_MAX_FREQ) rescale();
    next_context();
}

void PpmdModel::update_bin() {
    PpmdState* s = state(found_state_);
    s->freq = (uint8_t)(s->freq + (s->freq < 128 ? 1 : 0));
    prev_success_ = 1;
    run_length_++;
    next_context();
}

void PpmdModel::update2() {
    ctx(min_ctx_)->summ_freq = (uint16_t)(ctx(min_ctx_)->summ_freq + 4);
    if ((state(found_state_)->freq += 4) > PPMD_MAX_FREQ) rescale();
    run_length_ = init_rl_;
    update_model();
}

int PpmdModel::decode_symbol(PpmdRange& rc) {
    uint64_t char_mask[256 / 8];   // 每符号 1 字节：0xFF=已屏蔽，0=可用
    uint8_t* mask = (uint8_t*)char_mask;
    if (ctx(min_ctx_)->num_stats != 1) {
        PpmdState* s = stats_of(ctx(min_ctx_));
        unsigned i;
        uint32_t count, hi_cnt;
        if ((count = rc.get_threshold(ctx(min_ctx_)->summ_freq)) < (hi_cnt = s->freq)) {
            uint8_t sym;
            rc.decode(0, s->freq);
            found_state_ = (uint32_t)((uint8_t*)s - pool_.data());
            sym = s->sym;
            update1_0();
            return sym;
        }
        prev_success_ = 0;
        i = ctx(min_ctx_)->num_stats - 1;
        do {
            if ((hi_cnt += (++s)->freq) > count) {
                uint8_t sym;
                rc.decode(hi_cnt - s->freq, s->freq);
                found_state_ = (uint32_t)((uint8_t*)s - pool_.data());
                sym = s->sym;
                update1();
                return sym;
            }
        } while (--i);
        if (count >= ctx(min_ctx_)->summ_freq) return -2;
        hi_bits_flag_ = hb2flag_[state(found_state_)->sym];
        rc.decode(hi_cnt, ctx(min_ctx_)->summ_freq - hi_cnt);
        memset(char_mask, 0xFF, sizeof(char_mask));
        mask[s->sym] = 0;
        i = ctx(min_ctx_)->num_stats - 1;
        do { mask[(--s)->sym] = 0; } while (--i);
    } else {
        // 二值上下文：BinSumm[Freq-1][列]
        uint16_t* prob = &bin_summ_[one_state(min_ctx_)->freq - 1][
            (unsigned)prev_success_ +
            ns2bsindx_[ctx(ctx(min_ctx_)->suffix)->num_stats - 1] +
            (unsigned)(hi_bits_flag_ = hb2flag_[state(found_state_)->sym]) +
            2u * hb2flag_[one_state(min_ctx_)->sym] +
            (unsigned)((run_length_ >> 26) & 0x20)];
        if (rc.decode_bit(*prob) == 0) {
            uint8_t sym;
            *prob = (uint16_t)(*prob + (1 << PPMD_INT_BITS) - ppmd_get_mean(*prob));
            found_state_ = min_ctx_ + 2;   // OneState 位于上下文 +2
            sym = state(found_state_)->sym;
            update_bin();
            return sym;
        }
        *prob = (uint16_t)(*prob - ppmd_get_mean(*prob));
        init_esc_ = kExpEscape[*prob >> 10];
        memset(char_mask, 0xFF, sizeof(char_mask));
        mask[one_state(min_ctx_)->sym] = 0;
        prev_success_ = 0;
    }
    for (;;) {
        PpmdState* ps[256];
        PpmdState* s;
        uint32_t freq_sum, count, hi_cnt;
        PpmdSee* see_p;
        unsigned i, num, num_masked = ctx(min_ctx_)->num_stats;
        do {
            order_fall_++;
            if (!ctx(min_ctx_)->suffix) return -1;
            min_ctx_ = ctx(min_ctx_)->suffix;
        } while (ctx(min_ctx_)->num_stats == num_masked);
        hi_cnt = 0;
        s = stats_of(ctx(min_ctx_));
        i = 0;
        num = ctx(min_ctx_)->num_stats - num_masked;
        do {
            int k = (int)(int8_t)mask[s->sym];
            hi_cnt += (s->freq & k);
            ps[i] = s++;
            i -= (unsigned)k;
        } while (i != num);
        see_p = make_esc_freq(num_masked, &freq_sum);
        freq_sum += hi_cnt;
        count = rc.get_threshold(freq_sum);
        if (count < hi_cnt) {
            uint8_t sym;
            PpmdState** pps = ps;
            for (hi_cnt = 0; (hi_cnt += (*pps)->freq) <= count; pps++) {}
            s = *pps;
            rc.decode(hi_cnt - s->freq, s->freq);
            see_p->update();
            found_state_ = (uint32_t)((uint8_t*)s - pool_.data());
            sym = s->sym;
            update2();
            return sym;
        }
        if (count >= freq_sum) return -2;
        rc.decode(hi_cnt, freq_sum - hi_cnt);
        see_p->summ = (uint16_t)(see_p->summ + freq_sum);
        do { mask[ps[--i]->sym] = 0; } while (i != 0);
    }
}

// ======================================================================
// RAR4 解包核心（unpver 15/20/29）
// ======================================================================
// ver29 长度/短距离常量表（28 项）
const uint32_t kLDecode[28] = {0,1,2,3,4,5,6,7,8,10,12,14,16,20,24,28,32,40,48,56,64,80,96,112,128,160,192,224};
const uint8_t kLBits[28] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5};
const uint32_t kSDDecode[8] = {0, 4, 8, 16, 32, 64, 128, 192};
const uint8_t kSDBits[8] = {2, 2, 3, 4, 5, 6, 6, 6};

struct Rar4Core {
    // —— 外部注入 ——
    BitReader* br = nullptr;
    PpmdModel* ppm = nullptr;
    PpmdRange* rc = nullptr;
    std::vector<uint8_t>* out = nullptr;
    std::string* err = nullptr;
    uint8_t* win = nullptr;
    size_t win_size = 0, win_mask = 0;
    uint64_t wpos = 0;           // 绝对窗口位置（solid 链连续）
    uint64_t unp_size = 0;
    int unpver = 20;

    bool fail = false;
    bool done = false;           // 正常结束（EOF 标记 / 输出满）

    // —— ver29 状态 ——
    uint8_t prevtab29[404]{};
    bool tab29_ok = false;
    HuffTable ld29, dd29, ldd29, rd29, bd29;
    uint32_t olddist[4]{0, 0, 0, 0};
    int olddistptr = 0;
    uint32_t lastlength = 0;
    uint32_t prevlowdist = 0;
    int lowdistrep = 0;
    int blocktype = 0;           // 0=LZ 1=PPM
    bool tables_read29 = false;
    int esc_char = 2;

    // —— ver20 状态 ——
    uint8_t prevtab20[374]{};
    bool tab20_ok = false;
    HuffTable ld20, dd20, rd20, bd20;
    bool tables_read20 = false;
    uint32_t lastdist20 = 0;

    // —— ver15 状态 ——
    uint32_t chset[257]{}, chset_b[257]{}, chset_c[257]{};
    uint8_t chset_a[257]{};
    uint8_t nto_pl[256]{}, nto_pl_b[256]{}, nto_pl_c[256]{};
    uint32_t avr_plc = 0, avr_ln1 = 0, avr_ln2 = 0, avr_ln3 = 0, avr_plc_b = 0;
    uint32_t max_dist3 = 0;
    int nhfb = 0, nlzb = 0;
    int flags_cnt = 0;
    uint32_t flag_buf = 0;
    int num_huf = 0, st_mode = 0, lcount = 0, buf60 = 0;

    void set_err(const char* msg) {
        if (!fail) {
            fail = true;
            if (err && err->empty()) *err = msg;
        }
    }

    // —— 输出 ——
    // 上限按本条目已输出字节数（out->size()）判断：solid 链中 wpos 是跨条目的
    // 绝对窗口位置，与「本条目」unp_size 比较会让后续条目一字节都不输出。
    bool emit_byte(uint8_t b) {
        if (out->size() >= unp_size) { done = true; return false; }
        win[wpos & win_mask] = b;
        out->push_back(b);
        wpos++;
        return true;
    }
    bool copy_string(uint64_t len, uint64_t dist) {
        for (uint64_t i = 0; i < len; i++) {
            if (out->size() >= unp_size) { done = true; return false; }
            uint8_t b = 0;
            if (dist != 0 && dist <= win_size &&
                !(wpos < win_size && dist > wpos))
                b = win[(wpos - dist) & win_mask];
            win[wpos & win_mask] = b;
            out->push_back(b);
            wpos++;
        }
        return true;
    }
    void push_olddist(uint64_t dist) {
        // ver20/15：循环数组（OldDistPtr 推进），与 unrar CopyString20 一致
        olddist[olddistptr & 3] = (uint32_t)dist;
        olddistptr = (olddistptr + 1) & 3;
    }
    void insert_olddist29(uint64_t dist) {
        // ver29：线性移位（unrar InsertOldDist），最新距离在 olddist[0]
        olddist[3] = olddist[2];
        olddist[2] = olddist[1];
        olddist[1] = olddist[0];
        olddist[0] = (uint32_t)dist;
    }

    // —— 非-solid 新条目：全部状态复位 ——
    void reset_fresh() {
        memset(prevtab29, 0, sizeof(prevtab29));
        tab29_ok = false;
        tables_read29 = false;
        blocktype = 0;
        esc_char = 2;
        olddist[0] = olddist[1] = olddist[2] = olddist[3] = 0;
        olddistptr = 0;
        lastlength = 0;
        prevlowdist = 0;
        lowdistrep = 0;
        memset(prevtab20, 0, sizeof(prevtab20));
        tab20_ok = false;
        tables_read20 = false;
        lastdist20 = 0;
        init_huff15();
        init_data15();
    }
    // —— solid 延续：仅复位条目级量 ——
    void reset_solid_cont() {
        // 表 / 窗口 / PPMd / olddist 保留（unrar 语义）
        flags_cnt = 0;
        flag_buf = 0;
        st_mode = 0;
        lcount = 0;
    }

    // ==================== ver29（RAR3）====================
    static const uint32_t kDDecode29[60];
    static const uint8_t kDBits29[60];

    bool read_tables29() {
        br->align();
        uint32_t bf = br->peek(16);
        if (br->bad()) { set_err("RAR3 数据截断"); return false; }
        if (bf & 0x8000) {
            // PPMd 块：与 unrar DecodeInit 一致，参数从本字节起按整字节读
            uint8_t flags = br->read_u8();
            if (br->bad()) { set_err("RAR3 数据截断"); return false; }
            // bit5=重置(含内存大小) bit6=escape 低5位=order-1
            bool reset = (flags & 0x20) != 0;
            bool has_esc = (flags & 0x40) != 0;
            int order_flags = flags & 0x1F;
            if (reset) {
                uint32_t mb = br->read_u8();
                if (br->bad()) { set_err("RAR3 数据截断"); return false; }
                uint64_t sa = ((uint64_t)mb + 1) << 20;
                if (sa > (256ull << 20)) { set_err("PPMd 子分配器尺寸超限"); return false; }
                if (!ppm->allocated()) ppm->construct_tables();
                if (!ppm->alloc_bytes((uint32_t)sa)) { set_err("PPMd 内存分配失败"); return false; }
                int maxorder = order_flags + 1;
                if (maxorder > 16) maxorder = 16 + (maxorder - 16) * 3;
                if (maxorder == 1) { set_err("PPMd 阶数非法"); return false; }
                ppm->init(maxorder);
                if (!rc->init()) { set_err("PPMd 范围解码器初始化失败"); return false; }
            } else {
                if (!ppm->allocated()) { set_err("PPMd 序列非法"); return false; }
                if (!rc->init()) { set_err("PPMd 范围解码器初始化失败"); return false; }
            }
            if (has_esc) {
                esc_char = br->read_u8();
                if (br->bad()) { set_err("RAR3 数据截断"); return false; }
            } else {
                esc_char = 2;
            }
            blocktype = 1;
            tables_read29 = true;
            return true;
        }
        blocktype = 0;
        prevlowdist = 0;
        lowdistrep = 0;
        bool keep = (bf & 0x4000) != 0;
        br->skip(2);   // 只消耗 PPMd 位与 keep 位，nibble 从同一字节内继续（unrar 语义）
        // 20 个 4bit 预码长（0xF 转义）
        uint8_t bitlen[20];
        memset(bitlen, 0, sizeof(bitlen));
        int i = 0;
        while (i < 20) {
            int v = (int)br->read_bits(4);
            if (br->bad()) { set_err("RAR3 数据截断"); return false; }
            if (v == 15) {
                int zc = (int)br->read_bits(4);
                if (br->bad()) { set_err("RAR3 数据截断"); return false; }
                if (zc == 0) bitlen[i++] = 15;
                else {
                    zc += 2;
                    // 对应 unrar for 循环（尾递增与 i-- 相互抵消）：
                    // 填 zc+2 个 0 后从下一个 nibble 继续
                    while (zc-- > 0 && i < 20) bitlen[i++] = 0;
                }
            } else bitlen[i++] = (uint8_t)v;
        }
        if (!bd29.build(bitlen, 20)) { set_err("RAR3 预码表非法"); return false; }
        uint8_t table[404];
        int i2 = 0;
        while (i2 < 404) {
            int num = bd29.decode(*br);
            if (br->bad() || num < 0) { set_err("RAR3 表数据截断"); return false; }
            if (num < 16) {
                table[i2] = (uint8_t)((num + (keep ? prevtab29[i2] : 0)) & 0xF);
                i2++;
            } else if (num < 18) {
                int n;
                if (num == 16) { n = (int)br->read_bits(3) + 3; }
                else { n = (int)br->read_bits(7) + 11; }
                if (br->bad()) { set_err("RAR3 表数据截断"); return false; }
                if (i2 == 0) { set_err("RAR3 表首位置禁止重复码"); return false; }
                while (n-- > 0 && i2 < 404) { table[i2] = table[i2 - 1]; i2++; }
            } else {
                int n;
                if (num == 18) { n = (int)br->read_bits(3) + 3; }
                else { n = (int)br->read_bits(7) + 11; }
                if (br->bad()) { set_err("RAR3 表数据截断"); return false; }
                while (n-- > 0 && i2 < 404) table[i2++] = 0;
            }
        }
        memcpy(prevtab29, table, sizeof(prevtab29));
        if (!ld29.build(table, 299) ||
            !dd29.build(table + 299, 60) ||
            !ldd29.build(table + 359, 17) ||
            !rd29.build(table + 376, 28)) {
            set_err("RAR3 哈夫曼表非法");
            return false;
        }
        tab29_ok = true;
        tables_read29 = true;
        return true;
    }

    // 返回值：0..255 符号；-1 模型/流损坏；-3 输入耗尽（优雅结束，对齐 unrar
    // UnpReadBuf30 返回 false → break，截断条目仍由 unpack() 的 out.size()==unp_size 兜底）。
    int ppm_decode_sym() {
        if (br->at_end() || br->bad()) return -3;
        int ch = ppm->decode_symbol(*rc);
        if (ch < 0) { set_err("PPMd 流损坏"); return -1; }
        if (br->bad()) return -3;
        return ch;
    }

    bool decode29() {
        for (;;) {
            // 输入耗尽 = 本条目数据结束（unrar：UnpReadBuf30 返回 false → break）。
            // 不能以 out->size()==unp_size 作为循环退出条件：RAR3 solid 流在每个
            // 条目尾部还有「256 块尾符号 + 1/2 位模式」必须消费（ReadEndOfBlock
            // 由此维护 TablesRead3 供下一条目使用），提前退出会丢失该状态。
            if (br->at_end() || br->bad()) { done = true; return true; }
            if (blocktype == 1) {
                int ch = ppm_decode_sym();
                if (ch == -3) { done = true; return true; }   // 输入耗尽 = 条目结束
                if (fail) return false;
                if (ch == esc_char) {
                    int next = ppm_decode_sym();
                    if (next == -3) { done = true; return true; }
                    if (fail) return false;
                    if (next == 0) { if (!read_tables29()) return false; continue; }
                    if (next == 2) { done = true; return true; }        // 条目结束
                    if (next == 3) { set_err("RAR3 VM 过滤器不支持"); return false; }
                    if (next == 4) {                                     // LZ-in-PPM
                        uint64_t dist = 0;
                        int len = 0;
                        for (int k = 0; k < 4; k++) {
                            int b = ppm_decode_sym();
                            if (b == -3) { done = true; return true; }
                            if (fail) return false;
                            if (k == 3) len = b;
                            else dist = (dist << 8) | (uint64_t)b;
                        }
                        copy_string((uint64_t)len + 32, dist + 2);
                        if (fail) return false;
                        continue;
                    }
                    if (next == 5) {                                     // RLE
                        int len = ppm_decode_sym();
                        if (len == -3) { done = true; return true; }
                        if (fail) return false;
                        copy_string((uint64_t)len + 4, 1);
                        if (fail) return false;
                        continue;
                    }
                    // next==1（或其它）：escape 字节本身
                    emit_byte((uint8_t)esc_char);
                    if (fail) return false;
                    continue;
                }
                emit_byte((uint8_t)ch);
                if (fail) return false;
                continue;
            }
            int sym = ld29.decode(*br);
            if (br->bad()) { done = true; return true; }   // 输入耗尽 = 条目结束
            if (sym < 0) { set_err("RAR3 哈夫曼解码越界"); return false; }
            if (sym < 256) {
                emit_byte((uint8_t)sym);
                if (fail) return false;
                continue;
            }
            if (sym == 256) {
                // 块尾（unrar ReadEndOfBlock）：
                //   "1"  = 无新文件，本块尾部换新表（读满 1 bit）
                //   "00" = 新文件开始，下一条目沿用现有表
                //   "01" = 新文件开始，下一条目开头带新表（读满 2 bit）
                uint32_t b = br->read_bits(1);
                if (br->bad()) { done = true; return true; }   // 输入耗尽 = 条目结束
                bool new_file = false, new_table = false;
                if (b) {
                    new_table = true;
                } else {
                    new_file = true;
                    uint32_t b2 = br->read_bits(1);
                    if (br->bad()) { done = true; return true; }   // 输入耗尽 = 条目结束
                    new_table = b2 != 0;
                }
                // unrar: TablesRead3=!NewTable——solid 延续时下一条目按此决定是否重读表
                tables_read29 = !new_table;
                if (new_file) {
                    done = true;   // 新文件 → 本条目结束
                    return true;
                }
                if (!read_tables29()) return false;
                continue;
            }
            if (sym == 257) { set_err("RAR3 VM 过滤器不支持"); return false; }
            if (sym == 258) {
                if (lastlength != 0) {
                    copy_string(lastlength, olddist[0]);
                    if (fail) return false;
                }
                continue;
            }
            if (sym < 263) {
                int idx = sym - 259;
                uint64_t dist = olddist[idx];
                for (int k = idx; k > 0; k--) olddist[k] = olddist[k - 1];
                olddist[0] = (uint32_t)dist;
                int ls = rd29.decode(*br);
                if (br->bad()) { done = true; return true; }   // 输入耗尽 = 条目结束
                if (ls < 0) { set_err("RAR3 哈夫曼解码越界"); return false; }
                uint64_t len = kLDecode[ls] + 2;
                unsigned bits = kLBits[ls];
                if (bits) { len += br->read_bits(bits); if (br->bad()) { done = true; return true; } }
                lastlength = (uint32_t)len;
                copy_string(len, dist);
                if (fail) return false;
                continue;
            }
            if (sym < 271) {
                // 263..270：短距离（unrar/libarchive：271 已在长匹配分支处理）
                int slot = sym - 263;
                if (slot >= 8) { set_err("RAR3 符号越界"); return false; }
                uint64_t dist = kSDDecode[slot] + 1;
                unsigned bits = kSDBits[slot];
                if (bits) { dist += br->read_bits(bits); if (br->bad()) { done = true; return true; } }
                insert_olddist29(dist);
                lastlength = 2;
                copy_string(2, dist);
                if (fail) return false;
                continue;
            }
            // 271..298：长匹配
            int slot = sym - 271;
            if (slot >= 28) { set_err("RAR3 符号越界"); return false; }
            uint64_t len = kLDecode[slot] + 3;
            unsigned bits = kLBits[slot];
            if (bits) { len += br->read_bits(bits); if (br->bad()) { done = true; return true; } }
            int ds = dd29.decode(*br);
            if (br->bad()) { done = true; return true; }   // 输入耗尽 = 条目结束
            if (ds < 0 || ds >= 60) { set_err("RAR3 距离符号越界"); return false; }
            uint64_t dist = kDDecode29[ds] + 1;
            bits = kDBits29[ds];
            if (bits) {
                if (ds > 9) {
                    if (bits > 4) {
                        dist += (uint64_t)br->read_bits(bits - 4) << 4;
                        if (br->bad()) { done = true; return true; }   // 输入耗尽 = 条目结束
                    }
                    if (lowdistrep > 0) {
                        lowdistrep--;
                        dist += prevlowdist;
                    } else {
                        int ld = ldd29.decode(*br);
                        if (br->bad()) { done = true; return true; }   // 输入耗尽 = 条目结束
                        if (ld < 0 || ld > 16) { set_err("RAR3 低位距离越界"); return false; }
                        if (ld == 16) {
                            lowdistrep = 15;
                            dist += prevlowdist;
                        } else {
                            dist += (uint64_t)ld;
                            prevlowdist = (uint32_t)ld;
                        }
                    }
                } else {
                    dist += br->read_bits(bits);
                    if (br->bad()) { done = true; return true; }   // 输入耗尽 = 条目结束
                }
            }
            if (dist >= 0x2000) {
                len++;
                if (dist >= 0x40000) len++;
            }
            insert_olddist29(dist);
            lastlength = (uint32_t)len;
            copy_string(len, dist);
            if (fail) return false;
        }
    }

    // ==================== ver20（RAR 2.x）====================
    static const uint32_t kDDecode20[48];
    static const uint8_t kDBits20[48];

    bool read_tables20() {
        // 注意：ver20 的表块不按字节对齐（连续位流），与 unrar 一致
        uint32_t bf = br->peek(16);
        if (br->bad()) { set_err("RAR2 数据截断"); return false; }
        if (bf & 0x8000) { set_err("RAR2 音频压缩不支持"); return false; }
        bool keep = (bf & 0x4000) != 0;
        br->skip(2);
        uint8_t bitlen[19];
        for (int i = 0; i < 19; i++) {
            bitlen[i] = (uint8_t)br->read_bits(4);
            if (br->bad()) { set_err("RAR2 数据截断"); return false; }
        }
        if (!bd20.build(bitlen, 19)) { set_err("RAR2 预码表非法"); return false; }
        uint8_t table[374];
        int i2 = 0;
        while (i2 < 374) {
            int num = bd20.decode(*br);
            if (br->bad() || num < 0) { set_err("RAR2 表数据截断"); return false; }
            if (num < 16) {
                table[i2] = (uint8_t)((num + (keep ? prevtab20[i2] : 0)) & 0xF);
                i2++;
            } else if (num == 16) {
                int n = (int)br->read_bits(2) + 3;
                if (br->bad()) { set_err("RAR2 表数据截断"); return false; }
                if (i2 == 0) { set_err("RAR2 表首位置禁止重复码"); return false; }
                while (n-- > 0 && i2 < 374) { table[i2] = table[i2 - 1]; i2++; }
            } else if (num == 17) {
                int n = (int)br->read_bits(3) + 3;
                if (br->bad()) { set_err("RAR2 表数据截断"); return false; }
                while (n-- > 0 && i2 < 374) table[i2++] = 0;
            } else {
                int n = (int)br->read_bits(7) + 11;
                if (br->bad()) { set_err("RAR2 表数据截断"); return false; }
                while (n-- > 0 && i2 < 374) table[i2++] = 0;
            }
        }
        memcpy(prevtab20, table, sizeof(prevtab20));
        if (!ld20.build(table, 298) ||
            !dd20.build(table + 298, 48) ||
            !rd20.build(table + 346, 28)) {
            set_err("RAR2 哈夫曼表非法");
            return false;
        }
        tab20_ok = true;
        tables_read20 = true;
        return true;
    }

    bool copy_string20(uint64_t len, uint64_t dist) {
        lastdist20 = (uint32_t)dist;
        push_olddist(dist);
        lastlength = (uint32_t)len;
        copy_string(len, dist);
        return !fail;
    }

    bool decode20() {
        for (;;) {
            if (out->size() >= unp_size) { done = true; return true; }
            int num = ld20.decode(*br);
            if (br->bad()) { set_err("RAR2 数据截断"); return false; }
            if (num < 0) { set_err("RAR2 哈夫曼解码越界"); return false; }
            if (num < 256) {
                emit_byte((uint8_t)num);
                if (fail) return false;
                continue;
            }
            if (num > 269) {
                int slot = num - 270;
                if (slot >= 28) { set_err("RAR2 符号越界"); return false; }
                uint64_t len = kLDecode[slot] + 3;
                unsigned bits = kLBits[slot];
                if (bits) { len += br->read_bits(bits); if (br->bad()) { set_err("RAR2 数据截断"); return false; } }
                int ds = dd20.decode(*br);
                if (br->bad()) { set_err("RAR2 数据截断"); return false; }
                if (ds < 0 || ds >= 48) { set_err("RAR2 距离符号越界"); return false; }
                uint64_t dist = kDDecode20[ds] + 1;
                bits = kDBits20[ds];
                if (bits) { dist += br->read_bits(bits); if (br->bad()) { set_err("RAR2 数据截断"); return false; } }
                if (dist >= 0x2000) {
                    len++;
                    if (dist >= 0x40000) len++;
                }
                copy_string20(len, dist);
                if (fail) return false;
                continue;
            }
            if (num == 269) {
                if (!read_tables20()) return false;
                continue;
            }
            if (num == 256) {
                copy_string20(lastlength, lastdist20);
                if (fail) return false;
                continue;
            }
            if (num < 261) {
                int back = num - 256;
                uint64_t dist = olddist[(olddistptr - back) & 3];
                int ls = rd20.decode(*br);
                if (br->bad()) { set_err("RAR2 数据截断"); return false; }
                if (ls < 0) { set_err("RAR2 哈夫曼解码越界"); return false; }
                uint64_t len = kLDecode[ls] + 2;
                unsigned bits = kLBits[ls];
                if (bits) { len += br->read_bits(bits); if (br->bad()) { set_err("RAR2 数据截断"); return false; } }
                if (dist >= 0x101) {
                    len++;
                    if (dist >= 0x2000) {
                        len++;
                        if (dist >= 0x40000) len++;
                    }
                }
                copy_string20(len, dist);
                if (fail) return false;
                continue;
            }
            // 261..268：短距离
            int slot = num - 261;
            uint64_t dist = kSDDecode[slot] + 1;
            unsigned bits = kSDBits[slot];
            if (bits) { dist += br->read_bits(bits); if (br->bad()) { set_err("RAR2 数据截断"); return false; } }
            copy_string20(2, dist);
            if (fail) return false;
        }
    }

    // ==================== ver15（RAR 1.5）====================
    static const uint32_t kDecL1[11], kPosL1[13];
    static const uint32_t kDecL2[10], kPosL2[13];
    static const uint32_t kDecHf0[9], kPosHf0[13];
    static const uint32_t kDecHf1[8], kPosHf1[13];
    static const uint32_t kDecHf2[8], kPosHf2[13];
    static const uint32_t kDecHf3[7], kPosHf3[13];
    static const uint32_t kDecHf4[6], kPosHf4[13];

    void init_huff15() {
        for (int i = 0; i < 256; i++) {
            chset[i] = chset_b[i] = (uint32_t)(i << 8);
            chset_a[i] = (uint8_t)i;
            chset_c[i] = (uint32_t)(((~i + 1) & 0xff) << 8);
        }
        memset(nto_pl, 0, sizeof(nto_pl));
        memset(nto_pl_b, 0, sizeof(nto_pl_b));
        memset(nto_pl_c, 0, sizeof(nto_pl_c));
        corr_huff(chset_b, nto_pl_b);
    }
    void init_data15() {
        avr_plc_b = avr_ln1 = avr_ln2 = avr_ln3 = 0;
        num_huf = buf60 = 0;
        avr_plc = 0x3500;
        max_dist3 = 0x2001;
        nhfb = nlzb = 0x80;
        flags_cnt = 0;
        flag_buf = 0;
        st_mode = 0;
        lcount = 0;
    }
    void corr_huff(uint32_t* char_set, uint8_t* num_to_place) {
        for (int i = 7; i >= 0; i--)
            for (int j = 0; j < 32; j++, char_set++)
                *char_set = (*char_set & ~0xffu) | (uint32_t)i;
        memset(num_to_place, 0, 256);
        for (int i = 6; i >= 0; i--) num_to_place[i] = (uint8_t)((7 - i) * 32);
    }
    // 自适应解码：消费 start_pos 位；dec_tab 须以 0xffff 结尾
    uint32_t decode_num15(uint32_t num, int start_pos, const uint32_t* dec_tab, const uint32_t* pos_tab) {
        int i;
        num &= 0xfff0u;
        for (i = 0; dec_tab[i] <= num; i++) start_pos++;
        br->skip((size_t)start_pos);
        if (br->bad()) { set_err("RAR1.5 数据截断"); return 0; }
        return ((num - (i ? dec_tab[i - 1] : 0)) >> (16 - start_pos)) + pos_tab[start_pos];
    }
    void get_flags_buf() {
        uint32_t flags_place = decode_num15(br->peek(16), 5, kDecHf2, kPosHf2);
        if (fail) return;
        if (flags_place >= 257) return;
        uint32_t flags, new_place;
        for (;;) {
            flags = chset_c[flags_place];
            flag_buf = flags >> 8;
            new_place = nto_pl_c[flags++ & 0xff]++;
            if ((flags & 0xff) != 0) break;
            corr_huff(chset_c, nto_pl_c);
        }
        chset_c[flags_place] = chset_c[new_place];
        chset_c[new_place] = (uint16_t)flags;
    }
    void copy_string15(uint64_t dist, uint64_t len) {
        copy_string(len, dist);
    }
    void short_lz15() {
        static const uint32_t short_len1[16] = {1,3,4,4,5,6,7,8,8,4,4,5,6,6,4,0};
        static const uint32_t short_xor1[16] = {0,0xa0,0xd0,0xe0,0xf0,0xf8,0xfc,0xfe,0xff,0xc0,0x80,0x90,0x98,0x9c,0xb0,0};
        static const uint32_t short_len2[16] = {2,3,3,3,4,4,5,6,6,4,4,5,6,6,4,0};
        static const uint32_t short_xor2[16] = {0,0x40,0x60,0xa0,0xd0,0xe0,0xf0,0xf8,0xfc,0xc0,0x80,0x90,0x98,0x9c,0xb0,0};
        uint64_t length, save_length, distance;
        int distance_place;
        num_huf = 0;
        uint32_t bit_field = br->peek(16);
        if (lcount == 2) {
            br->skip(1);
            if (br->bad()) { set_err("RAR1.5 数据截断"); return; }
            if (bit_field >= 0x8000) {
                copy_string15(lastdist20, lastlength);
                return;
            }
            bit_field <<= 1;
            lcount = 0;
        }
        bit_field >>= 8;
        auto get_short_len1 = [&](uint64_t pos) { return pos == 1 ? (uint32_t)(buf60 + 3) : short_len1[pos]; };
        auto get_short_len2 = [&](uint64_t pos) { return pos == 3 ? (uint32_t)(buf60 + 3) : short_len2[pos]; };
        if (avr_ln1 < 37) {
            for (length = 0;; length++)
                if (((bit_field ^ short_xor1[length]) & (~(0xffu >> get_short_len1(length)))) == 0) break;
            br->skip((size_t)get_short_len1(length));
        } else {
            for (length = 0;; length++)
                if (((bit_field ^ short_xor2[length]) & (~(0xffu >> get_short_len2(length)))) == 0) break;
            br->skip((size_t)get_short_len2(length));
        }
        if (br->bad()) { set_err("RAR1.5 数据截断"); return; }
        if (length >= 9) {
            if (length == 9) {
                lcount++;
                copy_string15(lastdist20, lastlength);
                return;
            }
            if (length == 14) {
                lcount = 0;
                length = decode_num15(br->peek(16), 3, kDecL2, kPosL2) + 5;
                if (fail) return;
                distance = ((br->peek(16) >> 1) | 0x8000u);
                br->skip(15);
                if (br->bad()) { set_err("RAR1.5 数据截断"); return; }
                lastlength = (uint32_t)length;
                lastdist20 = (uint32_t)distance;
                copy_string15(distance, length);
                return;
            }
            lcount = 0;
            save_length = length;
            distance = olddist[(olddistptr - (int)(length - 9)) & 3];
            length = decode_num15(br->peek(16), 2, kDecL1, kPosL1) + 2;
            if (fail) return;
            if (length == 0x101 && save_length == 10) {
                buf60 ^= 1;
                return;
            }
            if (distance > 256) length++;
            if (distance >= max_dist3) length++;
            push_olddist(distance);
            lastlength = (uint32_t)length;
            lastdist20 = (uint32_t)distance;
            copy_string15(distance, length);
            return;
        }
        lcount = 0;
        avr_ln1 += (uint32_t)length;
        avr_ln1 -= avr_ln1 >> 4;
        distance_place = (int)(decode_num15(br->peek(16), 5, kDecHf2, kPosHf2) & 0xff);
        if (fail) return;
        distance = chset_a[distance_place];
        if (--distance_place != -1) {
            uint32_t last_distance2 = chset_a[distance_place];
            chset_a[distance_place + 1] = (uint8_t)last_distance2;
            chset_a[distance_place] = (uint8_t)distance;
        }
        length += 2;
        push_olddist(++distance);
        lastlength = (uint32_t)length;
        lastdist20 = (uint32_t)distance;
        copy_string15(distance, length);
    }
    void long_lz15() {
        uint64_t length, distance;
        int distance_place, new_distance_place;
        uint32_t old_avr2, old_avr3;
        num_huf = 0;
        nlzb += 16;
        if (nlzb > 0xff) {
            nlzb = 0x90;
            nhfb >>= 1;
        }
        old_avr2 = avr_ln2;
        uint32_t bit_field = br->peek(16);
        if (avr_ln2 >= 122) length = decode_num15(bit_field, 3, kDecL2, kPosL2);
        else if (avr_ln2 >= 64) length = decode_num15(bit_field, 2, kDecL1, kPosL1);
        else if (bit_field < 0x100) {
            length = bit_field;
            br->skip(16);
        } else {
            for (length = 0; ((bit_field << length) & 0x8000u) == 0; length++) {}
            br->skip((size_t)length + 1);
        }
        if (fail) return;
        avr_ln2 += (uint32_t)length;
        avr_ln2 -= avr_ln2 >> 5;
        bit_field = br->peek(16);
        if (avr_plc_b > 0x28ff) distance_place = (int)decode_num15(bit_field, 5, kDecHf2, kPosHf2);
        else if (avr_plc_b > 0x6ff) distance_place = (int)decode_num15(bit_field, 5, kDecHf1, kPosHf1);
        else distance_place = (int)decode_num15(bit_field, 4, kDecHf0, kPosHf0);
        if (fail) return;
        avr_plc_b += (uint32_t)distance_place;
        avr_plc_b -= avr_plc_b >> 8;
        for (;;) {
            distance = chset_b[distance_place & 0xff];
            new_distance_place = (int)nto_pl_b[distance++ & 0xff]++;
            if (!(distance & 0xff)) corr_huff(chset_b, nto_pl_b);
            else break;
        }
        chset_b[distance_place & 0xff] = chset_b[new_distance_place];
        chset_b[new_distance_place] = (uint16_t)distance;
        distance = ((distance & 0xff00u) | (br->peek(16) >> 8)) >> 1;
        br->skip(7);
        if (br->bad()) { set_err("RAR1.5 数据截断"); return; }
        old_avr3 = avr_ln3;
        if (length != 1 && length != 4) {
            if (length == 0 && distance <= max_dist3) {
                avr_ln3++;
                avr_ln3 -= avr_ln3 >> 8;
            } else if (avr_ln3 > 0) avr_ln3--;
        }
        length += 3;
        if (distance >= max_dist3) length++;
        if (distance <= 256) length += 8;
        if (old_avr3 > 0xb0 || (avr_plc >= 0x2a00 && old_avr2 < 0x40)) max_dist3 = 0x7f00;
        else max_dist3 = 0x2001;
        push_olddist(distance);
        lastlength = (uint32_t)length;
        lastdist20 = (uint32_t)distance;
        copy_string15(distance, length);
    }
    void huff_decode15() {
        uint32_t cur, new_place;
        uint64_t length, distance;
        int byte_place;
        uint32_t bit_field = br->peek(16);
        if (avr_plc > 0x75ff) byte_place = (int)decode_num15(bit_field, 8, kDecHf4, kPosHf4);
        else if (avr_plc > 0x5dff) byte_place = (int)decode_num15(bit_field, 6, kDecHf3, kPosHf3);
        else if (avr_plc > 0x35ff) byte_place = (int)decode_num15(bit_field, 5, kDecHf2, kPosHf2);
        else if (avr_plc > 0x0dff) byte_place = (int)decode_num15(bit_field, 5, kDecHf1, kPosHf1);
        else byte_place = (int)decode_num15(bit_field, 4, kDecHf0, kPosHf0);
        if (fail) return;
        byte_place &= 0xff;
        if (st_mode) {
            if (byte_place == 0 && bit_field > 0xfff) byte_place = 0x100;
            if (--byte_place == -1) {
                bit_field = br->peek(16);
                br->skip(1);
                if (br->bad()) { set_err("RAR1.5 数据截断"); return; }
                if (bit_field & 0x8000) {
                    num_huf = st_mode = 0;
                    return;
                }
                length = (bit_field & 0x4000) ? 4 : 3;
                br->skip(1);
                distance = decode_num15(br->peek(16), 5, kDecHf2, kPosHf2);
                if (fail) return;
                distance = (distance << 5) | (br->peek(16) >> 11);
                br->skip(5);
                if (br->bad()) { set_err("RAR1.5 数据截断"); return; }
                copy_string15(distance, length);
                return;
            }
        } else if (num_huf++ >= 16 && flags_cnt == 0) st_mode = 1;
        avr_plc += (uint32_t)byte_place;
        avr_plc -= avr_plc >> 8;
        nhfb += 16;
        if (nhfb > 0xff) {
            nhfb = 0x90;
            nlzb >>= 1;
        }
        if (!emit_byte((uint8_t)(chset[byte_place] >> 8))) return;
        for (;;) {
            cur = chset[byte_place];
            new_place = nto_pl[cur++ & 0xff]++;
            if ((cur & 0xff) > 0xa1) corr_huff(chset, nto_pl);
            else break;
        }
        chset[byte_place] = chset[new_place];
        chset[new_place] = (uint16_t)cur;
    }
    bool decode15() {
        // 与 unrar Unpack15 逐句对应；输出按 unp_size 截停
        if (out->size() >= unp_size) { done = true; return true; }
        // --DestUnpSize 后的初始 flags
        get_flags_buf();
        if (fail) return false;
        flags_cnt = 8;
        for (;;) {
            if (out->size() >= unp_size) { done = true; return true; }
            if (st_mode) {
                huff_decode15();
                if (fail) return false;
                continue;
            }
            if (--flags_cnt < 0) {
                get_flags_buf();
                flags_cnt = 7;
                if (fail) return false;
            }
            if (flag_buf & 0x80) {
                flag_buf <<= 1;
                if (nlzb > nhfb) long_lz15();
                else huff_decode15();
            } else {
                flag_buf <<= 1;
                if (--flags_cnt < 0) {
                    get_flags_buf();
                    flags_cnt = 7;
                    if (fail) return false;
                }
                if (flag_buf & 0x80) {
                    flag_buf <<= 1;
                    if (nlzb > nhfb) huff_decode15();
                    else long_lz15();
                } else {
                    flag_buf <<= 1;
                    short_lz15();
                }
            }
            if (fail) return false;
        }
    }
};

// ver20 距离表：{4×0位,2×1位,...} 与 unrar unpack20.cpp 一致
const uint32_t Rar4Core::kDDecode20[48] = {
    0,1,2,3,4,6,8,12,16,24,32,48,64,96,128,192,256,384,512,768,1024,1536,2048,3072,
    4096,6144,8192,12288,16384,24576,32768,49152,65536,98304,131072,196608,262144,
    327680,393216,458752,524288,589824,655360,720896,786432,851968,917504,983040 };
const uint8_t Rar4Core::kDBits20[48] = {
    0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13,14,14,
    15,15,16,16,16,16,16,16,16,16,16,16,16,16,16,16 };

const uint32_t Rar4Core::kDecL1[11] = {0x8000,0xa000,0xc000,0xd000,0xe000,0xea00,0xee00,0xf000,0xf200,0xf200,0xffff};
const uint32_t Rar4Core::kPosL1[13] = {0,0,0,2,3,5,7,11,16,20,24,32,32};
const uint32_t Rar4Core::kDecL2[10] = {0xa000,0xc000,0xd000,0xe000,0xea00,0xee00,0xf000,0xf200,0xf240,0xffff};
const uint32_t Rar4Core::kPosL2[13] = {0,0,0,0,5,7,9,13,18,22,26,34,36};
const uint32_t Rar4Core::kDecHf0[9] = {0x8000,0xc000,0xe000,0xf200,0xf200,0xf200,0xf200,0xf200,0xffff};
const uint32_t Rar4Core::kPosHf0[13] = {0,0,0,0,0,8,16,24,33,33,33,33,33};
const uint32_t Rar4Core::kDecHf1[8] = {0x2000,0xc000,0xe000,0xf000,0xf200,0xf200,0xf7e0,0xffff};
const uint32_t Rar4Core::kPosHf1[13] = {0,0,0,0,0,0,4,44,60,76,80,80,127};
const uint32_t Rar4Core::kDecHf2[8] = {0x1000,0x2400,0x8000,0xc000,0xfa00,0xffff,0xffff,0xffff};
const uint32_t Rar4Core::kPosHf2[13] = {0,0,0,0,0,0,2,7,53,117,233,0,0};
const uint32_t Rar4Core::kDecHf3[7] = {0x800,0x2400,0xee00,0xfe80,0xffff,0xffff,0xffff};
const uint32_t Rar4Core::kPosHf3[13] = {0,0,0,0,0,0,0,2,16,218,251,0,0};
const uint32_t Rar4Core::kDecHf4[6] = {0xff00,0xffff,0xffff,0xffff,0xffff,0xffff};
const uint32_t Rar4Core::kPosHf4[13] = {0,0,0,0,0,0,0,0,0,255,0,0,0};

// ver29 距离表：位长计数 {4,2×15,14,0,12} 展开，与 unrar unpack30.cpp 一致
const uint32_t Rar4Core::kDDecode29[60] = {
    0,1,2,3,4,6,8,12,16,24,32,48,64,96,128,192,256,384,512,768,1024,1536,2048,3072,
    4096,6144,8192,12288,16384,24576,32768,49152,65536,98304,131072,196608,262144,
    327680,393216,458752,524288,589824,655360,720896,786432,851968,917504,983040,
    1048576,1310720,1572864,1835008,2097152,2359296,2621440,2883584,3145728,
    3407872,3670016,3932160 };
const uint8_t Rar4Core::kDBits29[60] = {
    0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13,14,14,
    15,15,16,16,16,16,16,16,16,16,16,16,16,16,16,16,18,18,18,18,18,18,18,18,18,18,18,18 };

// ======================================================================
// RAR5 解包核心（unpver 50）
// ======================================================================
constexpr uint32_t RAR5_HUFF_NC = 306;
constexpr uint32_t RAR5_HUFF_DC = 64;
constexpr uint32_t RAR5_HUFF_LDC = 16;
constexpr uint32_t RAR5_HUFF_RC = 44;
constexpr uint32_t RAR5_HUFF_BC = 20;
constexpr uint32_t RAR5_TABLE_SIZE = RAR5_HUFF_NC + RAR5_HUFF_DC + RAR5_HUFF_RC + RAR5_HUFF_LDC;

constexpr int RAR5_FILTER_DELTA = 0;
constexpr int RAR5_FILTER_E8 = 1;
constexpr int RAR5_FILTER_E8E9 = 2;
constexpr int RAR5_FILTER_ARM = 3;

struct Rar5Filter {
    int type = 0;
    uint64_t start = 0;      // 条目内绝对输出位置
    uint64_t length = 0;
    int channels = 1;
};

struct Rar5Core {
    BitReader* br = nullptr;
    std::vector<uint8_t>* out = nullptr;
    std::string* err = nullptr;
    uint8_t* win = nullptr;
    size_t win_size = 0, win_mask = 0;
    uint64_t wpos = 0;            // 绝对窗口位置（solid 链连续）
    uint64_t entry_written = 0;   // 本条目已输出字节数
    uint64_t unp_size = 0;

    bool fail = false;
    bool tables_ok = false;
    int dist_cache[4]{0, 0, 0, 0};
    int last_len = 0;
    std::vector<Rar5Filter> filters;
    uint64_t last_filter_end = 0;   // 已声明的最后一个滤波器区间终点（绝对）
    HuffTable ld, dd, ldd, rd, bd;

    void set_err(const char* msg) {
        if (!fail) {
            fail = true;
            if (err && err->empty()) *err = msg;
        }
    }
    void reset_fresh() {
        tables_ok = false;
        dist_cache[0] = dist_cache[1] = dist_cache[2] = dist_cache[3] = 0;
        last_len = 0;
        filters.clear();
        last_filter_end = 0;
    }
    void reset_solid_cont() {
        // 窗口 / dist_cache / last_len 保留；滤波器按条目清理
        filters.clear();
        last_filter_end = 0;
    }

    bool window_write(uint8_t b) {
        if (entry_written >= unp_size) { set_err("RAR5 输出超出声明大小"); return false; }
        win[wpos & win_mask] = b;
        out->push_back(b);
        wpos++;
        entry_written++;
        return true;
    }
    bool copy_string(uint64_t len, uint64_t dist) {
        // F4：除距离非 0/不超窗口外，还须 dist<=wpos；否则首记录（新流起点
        // wpos<dist）下标经 & win_mask 回绕读到陈旧窗口高位数据，应干净拒绝。
        if (!rarx::rar5_copy_distance_valid(wpos, dist, (uint64_t)win_size)) {
            set_err("RAR5 距离非法（越界或回绕）");
            return false;
        }
        if (entry_written > unp_size || len > unp_size - entry_written) {
            set_err("RAR5 输出超出声明大小");
            return false;
        }
        for (uint64_t i = 0; i < len; i++) {
            uint8_t b = win[(wpos + i - dist) & win_mask];
            win[(wpos + i) & win_mask] = b;
            out->push_back(b);
        }
        wpos += len;
        entry_written += len;
        return true;
    }
    void dist_push(int value) {
        dist_cache[3] = dist_cache[2];
        dist_cache[2] = dist_cache[1];
        dist_cache[1] = dist_cache[0];
        dist_cache[0] = value;
    }
    int dist_touch(int idx) {
        int dist = dist_cache[idx];
        for (int i = idx; i > 0; i--) dist_cache[i] = dist_cache[i - 1];
        dist_cache[0] = dist;
        return dist;
    }

    bool decode_code_length(uint16_t code, uint64_t* len) {
        int lbits;
        uint64_t length = 2;
        if (code < 8) {
            lbits = 0;
            length += code;
        } else {
            lbits = code / 4 - 1;
            length += (uint64_t)(4 | (code & 3)) << lbits;
        }
        if (lbits > 0) {
            length += br->read_bits((size_t)lbits);
            if (br->bad()) { set_err("RAR5 数据截断"); return false; }
        }
        *len = length;
        return true;
    }

    bool parse_tables() {
        uint8_t bit_length[RAR5_HUFF_BC];
        memset(bit_length, 0, sizeof(bit_length));
        int w = 0;
        while (w < (int)RAR5_HUFF_BC) {
            int value = (int)br->read_bits(4);
            if (br->bad()) { set_err("RAR5 表数据截断"); return false; }
            if (value == 15) {
                value = (int)br->read_bits(4);
                if (br->bad()) { set_err("RAR5 表数据截断"); return false; }
                if (value == 0) bit_length[w++] = 15;
                else {
                    for (int k = 0; k < value + 2 && w < (int)RAR5_HUFF_BC; k++) bit_length[w++] = 0;
                }
            } else bit_length[w++] = (uint8_t)value;
        }
        if (!bd.build(bit_length, (int)RAR5_HUFF_BC)) { set_err("RAR5 预码表非法"); return false; }
        uint8_t table[RAR5_TABLE_SIZE];
        int i = 0;
        while (i < (int)RAR5_TABLE_SIZE) {
            int num = bd.decode(*br);
            if (br->bad() || num < 0) { set_err("RAR5 表数据截断"); return false; }
            if (num < 16) table[i++] = (uint8_t)num;
            else if (num < 18) {
                int n;
                if (num == 16) n = (int)br->read_bits(3) + 3;
                else n = (int)br->read_bits(7) + 11;
                if (br->bad()) { set_err("RAR5 表数据截断"); return false; }
                if (i == 0) { set_err("RAR5 表首位置禁止重复码"); return false; }
                while (n-- > 0 && i < (int)RAR5_TABLE_SIZE) { table[i] = table[i - 1]; i++; }
            } else {
                int n;
                if (num == 18) n = (int)br->read_bits(3) + 3;
                else n = (int)br->read_bits(7) + 11;
                if (br->bad()) { set_err("RAR5 表数据截断"); return false; }
                while (n-- > 0 && i < (int)RAR5_TABLE_SIZE) table[i++] = 0;
            }
        }
        int idx = 0;
        if (!ld.build(table + idx, (int)RAR5_HUFF_NC)) { set_err("RAR5 哈夫曼表非法"); return false; }
        idx += (int)RAR5_HUFF_NC;
        if (!dd.build(table + idx, (int)RAR5_HUFF_DC)) { set_err("RAR5 哈夫曼表非法"); return false; }
        idx += (int)RAR5_HUFF_DC;
        if (!ldd.build(table + idx, (int)RAR5_HUFF_LDC)) { set_err("RAR5 哈夫曼表非法"); return false; }
        idx += (int)RAR5_HUFF_LDC;
        if (!rd.build(table + idx, (int)RAR5_HUFF_RC)) { set_err("RAR5 哈夫曼表非法"); return false; }
        tables_ok = true;
        return true;
    }

    bool parse_filter() {
        auto read_data = [this](uint32_t* v) -> bool {
            int bytes = (int)br->read_bits(2) + 1;
            if (br->bad()) { set_err("RAR5 滤波器数据截断"); return false; }
            uint32_t data = 0;
            for (int i = 0; i < bytes; i++) {
                data += (uint32_t)(br->read_bits(8) & 0xFF) << (i * 8);
                if (br->bad()) { set_err("RAR5 滤波器数据截断"); return false; }
            }
            *v = data;
            return true;
        };
        uint32_t block_start = 0, block_length = 0;
        if (!read_data(&block_start)) return false;
        if (!read_data(&block_length)) return false;
        int type = (int)(br->peek(16) >> 13);
        br->skip(3);
        if (br->bad()) { set_err("RAR5 滤波器数据截断"); return false; }
        if (block_length < 4 || block_length > 0x400000u ||
            ((uint64_t)block_length > ((uint64_t)win_size >> 1))) {
            set_err("RAR5 滤波器参数非法");
            return false;
        }
        uint64_t abs_start = entry_written + block_start;    // 条目内绝对位置
        if (last_filter_end != 0 && abs_start < last_filter_end) {
            set_err("RAR5 滤波器区间重叠");
            return false;
        }
        Rar5Filter f;
        f.type = type;
        f.start = abs_start;
        f.length = block_length;
        if (type == RAR5_FILTER_DELTA) {
            f.channels = (int)br->read_bits(5) + 1;
            if (br->bad()) { set_err("RAR5 滤波器数据截断"); return false; }
        }
        last_filter_end = abs_start + block_length;
        filters.push_back(f);
        return true;
    }

    bool decode_block(uint64_t block_start_bit,
                      uint64_t block_size, unsigned bit_size) {
        if (block_size == 0) return true;   // 仅承载标志的空块
        for (;;) {
            // 块内位偏移（相对块数据起点）
            uint64_t off = br->bit_pos() - block_start_bit;
            uint64_t byte_off = off >> 3;
            unsigned bit_off = (unsigned)(off & 7);
            if (byte_off > block_size - 1 ||
                (byte_off == block_size - 1 && bit_off >= bit_size))
                return true;   // 本块结束
            int num = ld.decode(*br);
            if (br->bad()) { set_err("RAR5 数据截断"); return false; }
            if (num < 0) { set_err("RAR5 哈夫曼解码越界"); return false; }
            if (num < 256) {
                if (!window_write((uint8_t)num)) return false;
                continue;
            }
            if (num >= 262) {
                uint64_t len;
                if (!decode_code_length((uint16_t)(num - 262), &len)) return false;
                int dist_slot = dd.decode(*br);
                if (br->bad()) { set_err("RAR5 数据截断"); return false; }
                if (dist_slot < 0) { set_err("RAR5 哈夫曼解码越界"); return false; }
                uint64_t dist = 1;
                int dbits;
                if (dist_slot < 4) {
                    dbits = 0;
                    dist += (uint64_t)dist_slot;
                } else {
                    dbits = dist_slot / 2 - 1;
                    dist += (uint64_t)(2 | (dist_slot & 1)) << dbits;
                }
                if (dbits > 0) {
                    if (dbits >= 4) {
                        if (dbits > 4) {
                            uint32_t add = br->peek(32);
                            if (br->bad()) { set_err("RAR5 数据截断"); return false; }
                            br->skip((size_t)(dbits - 4));
                            dist += (uint64_t)(add >> (36 - dbits)) << 4;
                        }
                        int low_dist = ldd.decode(*br);
                        if (br->bad()) { set_err("RAR5 数据截断"); return false; }
                        if (low_dist < 0) { set_err("RAR5 哈夫曼解码越界"); return false; }
                        dist += (uint64_t)low_dist;
                    } else {
                        dist += br->read_bits((size_t)dbits);
                        if (br->bad()) { set_err("RAR5 数据截断"); return false; }
                    }
                }
                if (dist > 0x100) {
                    len++;
                    if (dist > 0x2000) {
                        len++;
                        if (dist > 0x40000) len++;
                    }
                }
                if (dist > (uint64_t)0x7FFFFFFF) { set_err("RAR5 距离非法"); return false; }
                dist_push((int)dist);
                last_len = (int)len;
                if (!copy_string(len, dist)) return false;
                continue;
            }
            if (num == 256) {
                if (!parse_filter()) return false;
                continue;
            }
            if (num == 257) {
                if (last_len != 0) {
                    if (!copy_string((uint64_t)last_len, (uint64_t)dist_cache[0])) return false;
                }
                continue;
            }
            // 258..261：重复距离
            int idx = num - 258;
            if (idx > 3) { set_err("RAR5 符号越界"); return false; }
            int dist = dist_touch(idx);
            int len_slot = rd.decode(*br);
            if (br->bad()) { set_err("RAR5 数据截断"); return false; }
            if (len_slot < 0) { set_err("RAR5 哈夫曼解码越界"); return false; }
            uint64_t len;
            if (!decode_code_length((uint16_t)len_slot, &len)) return false;
            last_len = (int)len;
            if (!copy_string(len, (uint64_t)dist)) return false;
        }
    }

    // RAR5 压缩数据：逐块解析（块头 2 字节 + 块大小字节 + 数据）
    bool unpack50() {
        bool is_last = false;
        while (!is_last) {
            br->align();
            uint8_t flags = br->read_u8();
            uint8_t cksum = br->read_u8();
            if (br->bad()) { set_err("RAR5 数据截断"); return false; }
            unsigned bc_field = (unsigned)(flags >> 3) & 3;
            if (bc_field == 3) { set_err("RAR5 块头尺寸字段非法"); return false; }
            unsigned byte_count = bc_field + 1;
            unsigned bit_size = (unsigned)(flags & 7) + 1;
            uint64_t block_size = 0;
            for (unsigned i = 0; i < byte_count; i++)
                block_size |= (uint64_t)(br->read_bits(8) & 0xFF) << (i * 8);
            if (br->bad()) { set_err("RAR5 数据截断"); return false; }
            uint8_t calc = (uint8_t)(0x5A ^ flags ^ (uint8_t)block_size ^
                                     (uint8_t)(block_size >> 8) ^ (uint8_t)(block_size >> 16));
            if (calc != cksum) {
                set_err("RAR5 块校验失败（可能已加密，加密不支持）");
                return false;
            }
            is_last = (flags & 0x40) != 0;
            bool table_present = (flags & 0x80) != 0;
            uint64_t block_start_bit = br->bit_pos();   // 已字节对齐
            if (table_present) {
                if (!parse_tables()) return false;
            } else if (!tables_ok) {
                set_err("RAR5 首块缺少哈夫曼表");
                return false;
            }
            if (block_size != 0 && !decode_block(block_start_bit, block_size, bit_size))
                return false;
            // 跳到块尾（下一块头从块数据末尾的下一字节开始）
            br->set_bit_pos(block_start_bit + block_size * 8);
        }
        return true;
    }
};

// ======================================================================
// RarUnpacker::Impl
// ======================================================================
} // namespace

struct RarUnpacker::Impl {
    UnpackParams params{};
    bool inited = false;
    bool solid_cont = false;     // begin_next_entry() 置位
    std::string err;

    std::vector<uint8_t> window;
    size_t win_size = 0, win_mask = 0;
    uint64_t wpos = 0;           // 绝对窗口位置（solid 连续）
    uint64_t entry_base = 0;     // 本条目在 solid 链中的起始输出位置

    BitReader br;
    PpmdModel ppm;
    PpmdRange rc;
    Rar4Core r4;
    Rar5Core r5;
};

RarUnpacker::RarUnpacker() : impl_(new Impl()) {}
RarUnpacker::~RarUnpacker() { delete impl_; }

void RarUnpacker::begin_next_entry() { impl_->solid_cont = true; }

const std::string& RarUnpacker::error() const { return impl_->err; }

bool RarUnpacker::init(const UnpackParams& p) {
    Impl& m = *impl_;
    m.err.clear();
    m.inited = false;

    int v = p.unpver;
    uint8_t meth = p.method;
    bool store = (meth == 0x30 && (v == 0 || (v >= 15 && v <= 29))) ||
                 (v == 50 && meth == 0);
    if (!store) {
        if (v == 15 || v == 20 || v == 29) {
            if (meth < 0x31 || meth > 0x35) {
                m.err = "RAR4 压缩方式非法（需 0x30..0x35）";
                return false;
            }
        } else if (v == 50) {
            if (meth > 5) {
                m.err = "RAR5 压缩方式非法（需 0..5）";
                return false;
            }
        } else {
            m.err = "不支持的解包算法版本";
            return false;
        }
    }
    if (p.unpacked_size > (2ull << 30)) {
        m.err = "解压后大小超限（>2GB 不支持）";
        return false;
    }
    if (p.packed_size > (2ull << 30)) {
        m.err = "压缩数据大小超限";
        return false;
    }

    bool fresh = !p.is_solid || !m.solid_cont;
    if (!store) {
        // 窗口（字典）尺寸校验与分配
        uint64_t dict = p.dict_size;
        if (v == 50) {
            if (dict < (1ull << 17)) dict = (1ull << 17);
            if (dict > (64ull << 20)) { m.err = "RAR5 字典超过 64MB，不支持"; return false; }
        } else {
            if (dict < (1ull << 16)) dict = (1ull << 16);
            if (dict > (4ull << 20)) { m.err = "RAR4 字典超过 4MB，不支持"; return false; }
        }
        // 字典必须是 2 的幂（容器保证；防御性向上取整）
        uint64_t ws = 1;
        while (ws < dict) ws <<= 1;
        if (p.is_solid && !fresh && m.win_size != 0 && ws != m.win_size) {
            m.err = "solid 链字典大小发生变化";
            return false;
        }
        if (fresh || ws != m.win_size) {
            m.window.assign((size_t)ws, 0);
            m.win_size = (size_t)ws;
            m.win_mask = (size_t)(ws - 1);
            m.wpos = 0;
        }
    }

    m.params = p;
    m.inited = true;

    // —— 条目级状态准备 ——
    if (fresh) {
        m.entry_base = 0;
        m.r4.reset_fresh();
        m.r5.reset_fresh();
        // PPMd 模型随之失效（Rar4Core 无需显式处理，读取方会重建）
    } else {
        m.entry_base = m.wpos;
        m.r4.reset_solid_cont();
        m.r5.reset_solid_cont();
    }
    return true;
}

bool RarUnpacker::unpack(const uint8_t* in, size_t in_size, std::vector<uint8_t>& out) {
    Impl& m = *impl_;
    if (!m.inited) {
        m.err = "尚未调用 init()";
        return false;
    }
    m.err.clear();
    out.clear();
    if (m.params.unpacked_size > 0)
        out.reserve((size_t)std::min<uint64_t>(m.params.unpacked_size, (2ull << 30)));

    bool store = (m.params.method == 0x30 && m.params.unpver != 50) ||
                 (m.params.unpver == 50 && m.params.method == 0);
    if (store) {
        if (in_size != (size_t)m.params.unpacked_size) {
            m.err = "store 条目大小与声明不符";
            return false;
        }
        out.assign(in, in + in_size);
        return true;
    }
    if (m.params.unpacked_size == 0) return true;   // 空条目
    if (in == nullptr && in_size != 0) {
        m.err = "输入指针为空";
        return false;
    }

    m.solid_cont = false;   // 标志已消费
    int v = m.params.unpver;
    bool ok = false;
    if (v <= 29) {
        // —— RAR4 ——
        m.br.setup(in, in_size);
        m.r4.br = &m.br;
        m.r4.ppm = &m.ppm;
        m.r4.rc = &m.rc;
        m.rc.attach(&m.br);
        m.r4.out = &out;
        m.r4.err = &m.err;
        m.r4.win = m.window.data();
        m.r4.win_size = m.win_size;
        m.r4.win_mask = m.win_mask;
        m.r4.wpos = m.wpos;
        m.r4.unp_size = m.params.unpacked_size;
        m.r4.unpver = v;
        m.r4.fail = false;
        m.r4.done = false;
        if (v == 15) ok = m.r4.decode15();
        else if (v == 20) {
            if (!m.r4.tables_read20 && !m.r4.read_tables20()) return false;
            ok = m.r4.decode20();
        } else {
            if (!m.r4.tables_read29 && !m.r4.read_tables29()) return false;
            ok = m.r4.decode29();
        }
        m.wpos = m.r4.wpos;
        if (m.r4.fail) return false;
    } else {
        // —— RAR5 ——
        m.br.setup(in, in_size);
        m.r5.br = &m.br;
        m.r5.out = &out;
        m.r5.err = &m.err;
        m.r5.win = m.window.data();
        m.r5.win_size = m.win_size;
        m.r5.win_mask = m.win_mask;
        m.r5.wpos = m.wpos;
        m.r5.entry_written = 0;
        m.r5.unp_size = m.params.unpacked_size;
        m.r5.fail = false;
        ok = m.r5.unpack50();
        m.wpos = m.r5.wpos;
        if (m.r5.fail) return false;
        // 应用滤波器（按声明顺序；区间互不重叠，长度不变）
        for (const Rar5Filter& f : m.r5.filters) {
            if (f.start + f.length > out.size()) {
                m.err = "RAR5 滤波器区间越界";
                return false;
            }
            uint8_t* data = out.data() + (size_t)f.start;
            switch (f.type) {
                case RAR5_FILTER_DELTA: {
                    std::vector<uint8_t> tmp((size_t)f.length);
                    size_t src = 0;
                    for (int ch = 0; ch < f.channels; ch++) {
                        uint8_t prev = 0;
                        for (uint64_t dst = (uint64_t)ch; dst < f.length; dst += (uint64_t)f.channels) {
                            prev = (uint8_t)(prev - data[src]);
                            tmp[(size_t)dst] = prev;
                            src++;
                        }
                    }
                    memcpy(data, tmp.data(), (size_t)f.length);
                    break;
                }
                case RAR5_FILTER_E8:
                case RAR5_FILTER_E8E9: {
                    bool e9 = (f.type == RAR5_FILTER_E8E9);
                    const uint64_t file_size = 0x1000000;
                    uint64_t cur = 0;
                    while (cur + 4 < f.length) {
                        uint8_t b = data[cur];
                        cur++;
                        if (b == 0xE8 || (e9 && b == 0xE9)) {
                            uint32_t offset = (uint32_t)((f.start + cur) % file_size);
                            uint32_t addr;
                            memcpy(&addr, data + cur, 4);   // LE
                            if (addr & 0x80000000u) {
                                if (((uint32_t)(addr + offset) & 0x80000000u) == 0) {
                                    uint32_t patched = (uint32_t)(addr + 0x1000000u);
                                    memcpy(data + cur, &patched, 4);
                                }
                            } else {
                                if ((uint32_t)(addr - 0x1000000u) & 0x80000000u) {
                                    uint32_t patched = (uint32_t)(addr - offset);
                                    memcpy(data + cur, &patched, 4);
                                }
                            }
                            cur += 4;
                        }
                    }
                    break;
                }
                case RAR5_FILTER_ARM: {
                    for (uint64_t i = 0; i + 3 < f.length; i += 4) {
                        if (data[i + 3] == 0xEB) {
                            uint32_t off24;
                            memcpy(&off24, data + i, 4);   // LE
                            off24 &= 0x00FFFFFFu;
                            off24 -= (uint32_t)((f.start + i) / 4);
                            off24 &= 0x00FFFFFFu;
                            data[i] = (uint8_t)off24;
                            data[i + 1] = (uint8_t)(off24 >> 8);
                            data[i + 2] = (uint8_t)(off24 >> 16);
                        }
                    }
                    break;
                }
                default:
                    m.err = "RAR5 滤波器类型不支持";
                    return false;
            }
        }
    }
    if (!ok) return false;
    // 输出必须恰好等于声明大小（store 已单独处理）
    if (out.size() != (size_t)m.params.unpacked_size) {
        m.err = "解压输出大小与声明不符";
        return false;
    }
    return true;
}

} // namespace rarx
