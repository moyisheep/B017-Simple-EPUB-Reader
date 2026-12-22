// DjVu 解码器 · 第一部分：BZZ 块排序流、JB2 二值图像、MMR(G4)
// 行序约定见 DjVuCodec.h（内部自底向上，与 DjVu 参考实现一致）。
#include "DjvuCodec.h"
#include <chrono>
#include <atomic>
#include "DjvuZp.h"
#include <cstring>
#include <cstdlib>
#include <algorithm>
#include <deque>
#include <array>

namespace djc {

// ==================== 字节序工具（DjVu 块头为大端） ====================

static inline uint32_t rd_be16(const uint8_t* p) {
    return (uint32_t(p[0]) << 8) | p[1];
}
static inline uint32_t rd_be32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
           (uint32_t(p[2]) << 8) | p[3];
}

// 供越界行读取使用的零行（中点定位，两侧各留 64KB 余量）
static const uint8_t* zero_row_mid() {
    static const uint8_t z[256 * 1024] = { 0 };
    return z + 128 * 1024;
}

// DJVU_DEBUG 调试开关：缓存查询结果（原 getenv_s；std::getenv 两平台通用，
// 仅调试用途，长值 >6 字符时旧实现因 ERANGE 关闭、现恒开启——语义等价）
bool djv_debug_enabled() {
    static bool enabled = [] {
        const char* v = std::getenv("DJVU_DEBUG");
        return v && v[0] != '\0';
    }();
    return enabled;
}


// ==================== BZZ（块排序字节流） ====================



class BZZImpl {
public:
    BZZImpl(const uint8_t* data, size_t len) : zp_(data, len) {}

    // 解码全部数据块，上限 max_out 字节
    void run(size_t max_out) {
        for (;;) {
            if (!decode_block()) break;
            if (out_.size() > max_out) throw DjVuCodecError{ "BZZ: output too large" };
        }
    }
    const std::vector<uint8_t>& out() const { return out_; }

private:
    // 直通读取 bits 位
    int decode_raw(int bits) {
        int n = 1;
        const int m = 1 << bits;
        while (n < m) {
            int b = zp_.decoder_simple();
            n = (n << 1) | b;
        }
        return n - m;
    }
    // 二叉树读取 bits 位数值（ctx 指向 2^bits-1 个上下文，首元素位于 ctx[1]）
    int decode_binary(uint8_t* ctx, int bits) {
        int n = 1;
        int m = 1 << bits;
        ctx = ctx - 1;
        while (n < m) {
            int b = zp_.decoder(ctx[n]);
            n = (n << 1) | b;
        }
        return n - m;
    }
    bool decode_block() {
        // 块大小（24 位直通）；0 = 数据结束
        size_t size = size_t(decode_raw(24));
        if (!size) return false;
        if (size > DJVU_CODEC_MAX_BLOCK) throw DjVuCodecError{ "BZZ: block too large" };
        data_.resize(size);

        // 估计速度参数
        int fshift = 0;
        if (zp_.decoder_simple()) {
            fshift += 1;
            if (zp_.decoder_simple()) fshift += 1;
        }
        // 准备准 MTF 表
        uint8_t mtf[256];
        for (int i = 0; i < 256; ++i) mtf[i] = uint8_t(i);
        unsigned int freq[4] = { 0, 0, 0, 0 };
        int fadd = 4;
        if (djv_debug_enabled())
            fprintf(stderr, "BZZ block: size=%zu fshift=%d\n", size, fshift);
        // 逐字节解码
        int mtfno = 3;
        int markerpos = -1;
        for (size_t i = 0; i < size; ++i) {
            int ctxid = (2 < mtfno) ? 2 : mtfno;
            uint8_t* cx = ctx_;
            if (zp_.decoder(cx[ctxid])) { mtfno = 0; data_[i] = mtf[0]; }
            else if ((cx += 3), zp_.decoder(cx[ctxid])) { mtfno = 1; data_[i] = mtf[1]; }
            else if ((cx += 3), zp_.decoder(cx[0])) { mtfno = 2 + decode_binary(cx + 1, 1); data_[i] = mtf[mtfno]; }
            else if ((cx += 2), zp_.decoder(cx[0])) { mtfno = 4 + decode_binary(cx + 1, 2); data_[i] = mtf[mtfno]; }
            else if ((cx += 4), zp_.decoder(cx[0])) { mtfno = 8 + decode_binary(cx + 1, 3); data_[i] = mtf[mtfno]; }
            else if ((cx += 8), zp_.decoder(cx[0])) { mtfno = 16 + decode_binary(cx + 1, 4); data_[i] = mtf[mtfno]; }
            else if ((cx += 16), zp_.decoder(cx[0])) { mtfno = 32 + decode_binary(cx + 1, 5); data_[i] = mtf[mtfno]; }
            else if ((cx += 32), zp_.decoder(cx[0])) { mtfno = 64 + decode_binary(cx + 1, 6); data_[i] = mtf[mtfno]; }
            else if ((cx += 64), zp_.decoder(cx[0])) { mtfno = 128 + decode_binary(cx + 1, 7); data_[i] = mtf[mtfno]; }
            else { mtfno = 256; data_[i] = 0; markerpos = int(i); continue; }
            // 按经验频率旋转 MTF
            int k;
            fadd = fadd + (fadd >> fshift);
            if (fadd > 0x10000000) {
                fadd >>= 24;
                freq[0] >>= 24; freq[1] >>= 24; freq[2] >>= 24; freq[3] >>= 24;
            }
            unsigned int fc = unsigned(fadd);
            if (mtfno < 4) fc += freq[mtfno];
            for (k = mtfno; k >= 4; --k) mtf[k] = mtf[k - 1];
            for (; k > 0 && fc >= freq[k - 1]; --k) {
                mtf[k] = mtf[k - 1];
                freq[k] = freq[k - 1];
            }
            mtf[k] = data_[i];
            freq[k] = fc;
        }
        if (djv_debug_enabled()) {
            fprintf(stderr, "BZZ pre-BWT bytes:");
            for (size_t q = 0; q < size && q < 16; ++q)
                fprintf(stderr, " %02x", data_[q]);
            fprintf(stderr, " markerpos=%d\n", markerpos);
        }
        // 逆块排序（Burrows-Wheeler）
        if (markerpos < 1 || markerpos >= int(size))
            throw DjVuCodecError{ "BZZ: missing block marker" };
        std::vector<unsigned int> posn(size, 0);
        int count[256];
        memset(count, 0, sizeof(count));
        for (size_t i = 0; i < size; ++i) {
            if (int(i) == markerpos) continue;
            uint8_t c = data_[i];
            posn[i] = (uint32_t(c) << 24) | (uint32_t(count[c]) & 0xffffffu);
            count[c] += 1;
        }
        int last = 1;
        for (int i = 0; i < 256; ++i) {
            int tmp = count[i];
            count[i] = last;
            last += tmp;
        }
        size_t i2 = 0;
        int lastpos = int(size) - 1;
        while (lastpos > 0) {
            unsigned int n = posn[i2];
            uint8_t c = uint8_t(n >> 24);
            data_[size_t(--lastpos)] = c;
            i2 = size_t(count[c] + (n & 0xffffffu));
            if (i2 >= size) throw DjVuCodecError{ "BZZ: corrupt block" };
        }
        if (i2 != size_t(markerpos))
            throw DjVuCodecError{ "BZZ: corrupt block" };
        // data_[size-1] 为未写入的标记残留槽（与参考实现一致：每块输出 size-1 字节）
        out_.insert(out_.end(), data_.begin(), data_.end() - 1);
        return true;
    }

    ZPDecoder zp_;
    uint8_t ctx_[300] = {};
    std::vector<uint8_t> data_;
    std::vector<uint8_t> out_;
};



std::vector<uint8_t> bzz_decode(const uint8_t* data, size_t len) {
    BZZImpl impl(data, len);
    impl.run(DJVU_CODEC_MAX_OUTPUT);
    return impl.out();
}

// ==================== JB2 二值图像解码器 ====================

// 计算形状包围盒（行索引自底向上；与参考实现 LibRect 一致）
static JB2LibRect jb2_compute_bbox(const Bits& bm) {
    JB2LibRect r{ 0, 0, 0, 0 };
    const int w = bm.w, h = bm.h;
    const int s = w + 2 * bm.border;
    const uint8_t* base = bm.px.data();
    const int b = bm.border;
    // right：从最右列向左找第一个含墨列
    for (r.right = w - 1; r.right >= 0; --r.right) {
        const uint8_t* p = base + size_t(b) * s + size_t(b) + r.right;
        const uint8_t* pe = p + size_t(s) * h;
        for (; p < pe && !*p; p += s) continue;
        if (p < pe) break;
    }
    // top：从最高行索引向下找（行索引大 = 视觉靠上）
    for (r.top = h - 1; r.top >= 0; --r.top) {
        const uint8_t* p = base + size_t(r.top + b) * s + size_t(b);
        const uint8_t* pe = p + w;
        for (; p < pe && !*p; ++p) continue;
        if (p < pe) break;
    }
    for (r.left = 0; r.left <= r.right; ++r.left) {
        const uint8_t* p = base + size_t(b) * s + size_t(b) + r.left;
        const uint8_t* pe = p + size_t(s) * h;
        for (; p < pe && !*p; p += s) continue;
        if (p < pe) break;
    }
    for (r.bottom = 0; r.bottom <= r.top; ++r.bottom) {
        const uint8_t* p = base + size_t(r.bottom + b) * s + size_t(b);
        const uint8_t* pe = p + w;
        for (; p < pe && !*p; ++p) continue;
        if (p < pe) break;
    }
    if (r.right < 0 || r.left > r.right || r.top < 0 || r.bottom > r.top) {
        // 空形状：与参考实现 compute_bounding_box 一致的退化值
        r = JB2LibRect{ -1, 0, -1, 0 };
    }
    return r;
}

class JB2Decoder {
public:
    JB2Decoder(const uint8_t* data, size_t len)
        : zp_(data, len) {
        bitcells_.push_back(0);     // 0 号为哑元
        leftcell_.push_back(0);
        rightcell_.push_back(0);
        cur_ncell_ = 1;
    }

    // 解码 Djbz 字典
    void decode_dict(JB2Content& dict) {
        dict_mode_ = true;
        decode_stream(dict, nullptr);
    }
    // 解码 Sjbz 页面（shared_dict：继承的共享字典）
    void decode_image(JB2Content& img, const JB2Content* shared_dict, bool old_bug) {
        dict_mode_ = false;
        old_bug_ = old_bug;
        decode_stream(img, shared_dict);
    }

private:
    // ---- 数值编码的二叉树单元 ----
    static constexpr int MAXCELLS = 1 << 22;
    int new_cell() {
        if (cur_ncell_ >= MAXCELLS) throw DjVuCodecError{ "JB2: numcoder overflow" };
        bitcells_.push_back(0);
        leftcell_.push_back(0);
        rightcell_.push_back(0);
        return cur_ncell_++;
    }
    void reset_numcoder() {
        dist_comment_byte_ = 0;  dist_comment_length_ = 0;
        dist_record_type_ = 0;   dist_match_index_ = 0;
        abs_loc_x_ = 0; abs_loc_y_ = 0; abs_size_x_ = 0; abs_size_y_ = 0;
        image_size_dist_ = 0; inherited_shape_count_dist_ = 0;
        rel_loc_x_current_ = 0; rel_loc_x_last_ = 0;
        rel_loc_y_current_ = 0; rel_loc_y_last_ = 0;
        rel_size_x_ = 0; rel_size_y_ = 0;
        bitcells_.assign(1, 0);
        leftcell_.assign(1, 0);
        rightcell_.assign(1, 0);
        cur_ncell_ = 1;
    }

    // 解码一个数值（区间 [low,high] 的树形编码）。
    // 树跨调用持久：pctx 保存根单元索引，行走沿 leftcell_/rightcell_ 子槽推进，
    // 已适应的单元状态被后续调用复用（与参考实现 CodeNum 语义一致）。
    // 注意：new_cell() 的 push_back 可能扩容向量，任何写回都必须重新派生引用。
    int code_num(int low, int high, int& pctx) {
        bool negative = false;
        int cutoff = 0;
        // 当前槽：which==0 → 上下文根（pctx 本身）；1 → leftcell_[idx]；2 → rightcell_[idx]
        int which = 0, idx = 0;
        for (int phase = 1, range = -1; range != 1;) {
            int node;
            if (which == 0) {
                if (!pctx) pctx = new_cell();
                node = pctx;
            } else {
                int& v = (which == 1) ? leftcell_[idx] : rightcell_[idx];
                if (!v) {
                    int c = new_cell();
                    if (which == 1) leftcell_[idx] = c; else rightcell_[idx] = c;
                }
                node = (which == 1) ? leftcell_[idx] : rightcell_[idx];
            }
            bool decision;
            if (low >= cutoff) decision = true;
            else if (high < cutoff) decision = false;
            else decision = zp_.decoder(bitcells_[node]) != 0;
            which = decision ? 2 : 1;
            idx = node;
            switch (phase) {
            case 1:
                negative = !decision;
                if (negative) {
                    int temp = -low - 1;
                    low = -high - 1;
                    high = temp;
                }
                phase = 2; cutoff = 1;
                break;
            case 2:
                if (!decision) {
                    phase = 3;
                    range = (cutoff + 1) / 2;
                    if (range == 1) cutoff = 0;
                    else cutoff -= range / 2;
                } else {
                    cutoff += cutoff + 1;
                }
                break;
            case 3:
                range /= 2;
                if (range != 1) {
                    if (!decision) cutoff -= range / 2;
                    else cutoff += range / 2;
                } else if (!decision) {
                    cutoff -= 1;
                }
                break;
            }
        }
        return negative ? (-cutoff - 1) : cutoff;
    }
    int get_diff(int /*diff*/, int& rel_loc) {
        return code_num(BIGNEGATIVE_, BIGPOSITIVE_, rel_loc);
    }
    void code_eventual_lossless_refinement() {
        refinementp_ = zp_.decoder(dist_refinement_flag_) != 0;
    }
    void fill_short_list(int v) {
        short_list_[0] = short_list_[1] = short_list_[2] = v;
        short_list_pos_ = 0;
    }
    int update_short_list(int v) {
        if (++short_list_pos_ == 3) short_list_pos_ = 0;
        int* s = short_list_;
        s[short_list_pos_] = v;
        return (s[0] >= s[1])
            ? ((s[0] > s[2]) ? ((s[1] >= s[2]) ? s[1] : s[2]) : s[0])
            : ((s[0] < s[2]) ? ((s[1] >= s[2]) ? s[2] : s[1]) : s[0]);
    }

    // ---- 位图上下文模板 ----
    static int get_direct_context(const uint8_t* up2, const uint8_t* up1,
                                  const uint8_t* up0, int col) {
        return ((up2[col - 1] << 9) | (up2[col] << 8) | (up2[col + 1] << 7) |
                (up1[col - 2] << 6) | (up1[col - 1] << 5) | (up1[col] << 4) |
                (up1[col + 1] << 3) | (up1[col + 2] << 2) |
                (up0[col - 2] << 1) | (up0[col - 1] << 0));
    }
    static int shift_direct_context(int context, int next,
                                    const uint8_t* up2, const uint8_t* up1,
                                    const uint8_t* /*up0*/, int col) {
        return (((context << 1) & 0x37a) |
                (up1[col + 2] << 2) | (up2[col + 1] << 7) | (next << 0));
    }
    static int get_cross_context(const uint8_t* up1, const uint8_t* up0,
                                 const uint8_t* xup1, const uint8_t* xup0,
                                 const uint8_t* xdn1, int col) {
        return ((up1[col - 1] << 10) | (up1[col] << 9) | (up1[col + 1] << 8) |
                (up0[col - 1] << 7) | (xup1[col] << 6) |
                (xup0[col - 1] << 5) | (xup0[col] << 4) | (xup0[col + 1] << 3) |
                (xdn1[col - 1] << 2) | (xdn1[col] << 1) | (xdn1[col + 1] << 0));
    }
    static int shift_cross_context(int context, int n,
                                   const uint8_t* up1, const uint8_t* /*up0*/,
                                   const uint8_t* xup1, const uint8_t* xup0,
                                   const uint8_t* xdn1, int col) {
        return (((context << 1) & 0x636) |
                (up1[col + 1] << 8) | (xup1[col] << 6) |
                (xup0[col + 1] << 3) | (xdn1[col + 1] << 0) | (n << 7));
    }

    // ---- 位图解码 ----
    double t_direct_ = 0, t_cross_ = 0;
    size_t n_direct_ = 0, n_cross_ = 0, px_direct_ = 0, px_cross_ = 0;
    void code_bitmap_directly(Bits& bm) {
        const auto t0 = std::chrono::steady_clock::now();
        struct Guard {
            double& acc; size_t& n; size_t& px; std::chrono::steady_clock::time_point t0;
            int w, h;
            ~Guard() {
                acc += std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - t0).count();
                ++n; px += size_t(w) * h;
            }
        } guard{ t_direct_, n_direct_, px_direct_, t0, bm.w, bm.h };
        bm.ensure_border(3);
        int dy = bm.h - 1;
        uint8_t* up2 = bm.row(dy + 2);
        uint8_t* up1 = bm.row(dy + 1);
        uint8_t* up0 = bm.row(dy);
        while (dy >= 0) {
            int context = get_direct_context(up2, up1, up0, 0);
            for (int dx = 0; dx < bm.w;) {
                int n = zp_.decoder(bitdist_[context]);
                up0[dx++] = uint8_t(n);
                context = shift_direct_context(context, n, up2, up1, up0, dx);
            }
            dy -= 1;
            up2 = up1;
            up1 = up0;
            up0 = bm.row(dy);
        }
    }
    void code_bitmap_by_cross_coding(Bits& bm, Bits& cbm, int libno) {
        const auto t0 = std::chrono::steady_clock::now();
        struct Guard {
            double& acc; size_t& n; size_t& px; std::chrono::steady_clock::time_point t0;
            int w, h;
            ~Guard() {
                acc += std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - t0).count();
                ++n; px += size_t(w) * h;
            }
        } guard{ t_cross_, n_cross_, px_cross_, t0, bm.w, bm.h };
        const int cw = cbm.w;
        const int dw = bm.w, dh = bm.h;
        const JB2LibRect& l = libinfo_[libno];
        const int xd2c = (dw / 2 - dw + 1) - ((l.right - l.left + 1) / 2 - l.right);
        const int yd2c = (dh / 2 - dh + 1) - ((l.top - l.bottom + 1) / 2 - l.top);
        // 保证参考图边框足够（水平方向与参考实现一致，纵向做防御性扩展）
        int need = 2;
        if (2 - xd2c > need) need = 2 - xd2c;
        if (2 + dw + xd2c - cw > need) need = 2 + dw + xd2c - cw;
        int ch = cbm.h;
        if (dh + yd2c - ch + 2 > need) need = dh + yd2c - ch + 2;
        if (2 - yd2c > need) need = 2 - yd2c;
        cbm.ensure_border(need);
        bm.ensure_border(2);
        int dy = dh - 1;
        int cy = dy + yd2c;
        uint8_t* up1 = bm.row(dy + 1);
        uint8_t* up0 = bm.row(dy);
        auto crow = [&](int r) -> const uint8_t* {
            if (r < -cbm.border || r >= ch + cbm.border) return zero_row_mid();
            return cbm.row(r);
        };
        const uint8_t* xup1 = crow(cy + 1) + xd2c;
        const uint8_t* xup0 = crow(cy) + xd2c;
        const uint8_t* xdn1 = crow(cy - 1) + xd2c;
        while (dy >= 0) {
            int context = get_cross_context(up1, up0, xup1, xup0, xdn1, 0);
            for (int dx = 0; dx < dw;) {
                int n = zp_.decoder(cbitdist_[context]);
                up0[dx++] = uint8_t(n);
                context = shift_cross_context(context, n, up1, up0,
                                              xup1, xup0, xdn1, dx);
            }
            up1 = up0;
            up0 = bm.row(--dy);
            xup1 = xup0;
            xup0 = xdn1;
            xdn1 = crow(--cy - 1) + xd2c;
        }
    }

    // ---- 形状/库管理 ----
    int add_shape(std::shared_ptr<Bits> bits, JB2Content& out) {
        if (out.shapes.size() >= 1u << 20) throw DjVuCodecError{ "JB2: too many shapes" };
        out.shapes.push_back(std::move(bits));
        out.boxes.push_back(jb2_compute_bbox(*out.shapes.back()));
        return int(out.shapes.size()) - 1;
    }
    void add_library(int shapeno, JB2Content& out) {
        int libno = int(lib2shape_.size());
        lib2shape_.push_back(shapeno);
        if (int(shape2lib_.size()) <= shapeno) shape2lib_.resize(shapeno + 1, -1);
        shape2lib_[shapeno] = libno;
        libinfo_.push_back(out.boxes[shapeno]);
    }
    void init_library(JB2Content& out) {
        int nshape = int(out.shapes.size());
        lib2shape_.resize(nshape);
        shape2lib_.resize(nshape);
        libinfo_.resize(nshape);
        for (int i = 0; i < nshape; ++i) {
            lib2shape_[i] = i;
            shape2lib_[i] = i;
            libinfo_[i] = out.boxes[i];
        }
    }
    int code_match_index(JB2Content& /*out*/) {
        int hi = int(lib2shape_.size()) - 1;
        int match = code_num(0, hi, dist_match_index_);
        if (match < 0 || match >= int(lib2shape_.size()))
            throw DjVuCodecError{ "JB2: bad match index" };
        return match;
    }

    // ---- 位置编码 ----
    void code_relative_location(JB2Blit& jblt, int rows, int columns) {
        if (!gotstartrecordp_) throw DjVuCodecError{ "JB2: missing start record" };
        int left = jblt.left + 1;
        int bottom = jblt.bottom + 1;
        int right = left + columns - 1;
        int top = bottom + rows - 1;
        int new_row = zp_.decoder(offset_type_dist_);
        if (new_row) {
            // 新的一行
            int x_diff = get_diff(left - last_row_left_, rel_loc_x_last_);
            int y_diff = get_diff(top - last_row_bottom_, rel_loc_y_last_);
            left = last_row_left_ + x_diff;
            top = last_row_bottom_ + y_diff;
            right = left + columns - 1;
            bottom = top - rows + 1;
            last_left_ = last_row_left_ = left;
            last_right_ = right;
            last_bottom_ = last_row_bottom_ = bottom;
            fill_short_list(bottom);
        } else {
            // 同一行
            int x_diff = get_diff(left - last_right_, rel_loc_x_current_);
            int y_diff = get_diff(bottom - last_bottom_, rel_loc_y_current_);
            left = last_right_ + x_diff;
            bottom = last_bottom_ + y_diff;
            right = left + columns - 1;
            top = bottom + rows - 1;
            last_left_ = left;
            last_right_ = right;
            last_bottom_ = update_short_list(bottom);
        }
        jblt.bottom = bottom - 1;
        jblt.left = left - 1;
    }
    void code_absolute_location(JB2Blit& jblt, int rows, int columns) {
        if (!gotstartrecordp_) throw DjVuCodecError{ "JB2: missing start record" };
        (void)columns;
        int left = code_num(1, image_columns_, abs_loc_x_);
        int top = code_num(1, image_rows_, abs_loc_y_);
        jblt.bottom = top - rows + 1 - 1;
        jblt.left = left - 1;
    }
    void code_absolute_mark_size(Bits& bm, int border) {
        int xsize = code_num(0, BIGPOSITIVE_, abs_size_x_);
        int ysize = code_num(0, BIGPOSITIVE_, abs_size_y_);
        bm.init(ysize, xsize, border);
    }
    void code_relative_mark_size(Bits& bm, int cw, int ch, int border) {
        int xdiff = code_num(BIGNEGATIVE_, BIGPOSITIVE_, rel_size_x_);
        int ydiff = code_num(BIGNEGATIVE_, BIGPOSITIVE_, rel_size_y_);
        bm.init(ch + ydiff, cw + xdiff, border);
    }

    // ---- 主解码流程 ----
    void decode_stream(JB2Content& out, const JB2Content* shared_dict) {
        gotstartrecordp_ = 0;
        refinementp_ = false;
        int rectype;
        int recidx = 0;
        do {
            rectype = code_num(START_OF_DATA_, END_OF_DATA_, dist_record_type_);
            if (djv_debug_enabled())
                fprintf(stderr, "JB2 rec[%d]: type=%d zp_pos=%zu ncell=%d\n",
                        recidx++, rectype, zp_.pos_, cur_ncell_);
            code_record(rectype, out, shared_dict);
        } while (rectype != END_OF_DATA_);
        if (djv_debug_enabled())
            fprintf(stderr,
                "[JB2] direct=%.1fms/%zu shapes/%zu px cross=%.1fms/%zu shapes/%zu px "
                "shapes=%zu blits=%zu\n",
                t_direct_, n_direct_, px_direct_, t_cross_, n_cross_, px_cross_,
                out.shapes.size(), out.blits.size());
        if (!gotstartrecordp_) throw DjVuCodecError{ "JB2: missing start record" };
    }

    void code_record(int rectype, JB2Content& out, const JB2Content* shared_dict) {
        std::shared_ptr<Bits> bm;
        JB2Blit blit{};
        int shapeno = -1;

        switch (rectype) {
        case START_OF_DATA_: {
            if (dict_mode_) {
                int w = code_num(0, BIGPOSITIVE_, image_size_dist_);
                int h = code_num(0, BIGPOSITIVE_, image_size_dist_);
                if (w || h) throw DjVuCodecError{ "JB2: dict with size" };
                last_left_ = 1;
                last_row_left_ = 0;
                last_row_bottom_ = 0;
                last_right_ = 0;
                fill_short_list(last_row_bottom_);
                gotstartrecordp_ = 1;
            } else {
                image_columns_ = code_num(0, BIGPOSITIVE_, image_size_dist_);
                image_rows_ = code_num(0, BIGPOSITIVE_, image_size_dist_);
                //if (getenv("DJVU_DEBUG"))
                //    fprintf(stderr, "  JB2 page size=%dx%d\n", image_columns_, image_rows_);
                if (image_columns_ <= 0 || image_rows_ <= 0 ||
                    image_columns_ > DJVU_CODEC_MAX_DIM || image_rows_ > DJVU_CODEC_MAX_DIM)
                    throw DjVuCodecError{ "JB2: bad page size" };
                out.width = image_columns_;
                out.height = image_rows_;
                last_left_ = 1 + image_columns_;
                last_row_left_ = 0;
                last_row_bottom_ = image_rows_;
                last_right_ = 0;
                fill_short_list(last_row_bottom_);
                gotstartrecordp_ = 1;
            }
            code_eventual_lossless_refinement();
            init_library(out);
            break;
        }
        case NEW_MARK_: {                          // 1：新符号（入字典库 + 绘制）
            if (dict_mode_) throw DjVuCodecError{ "JB2: bad dict record" };
            bm = std::make_shared<Bits>();
            code_absolute_mark_size(*bm, 4);
            code_bitmap_directly(*bm);
            code_relative_location(blit, bm->h, bm->w);
            shapeno = add_shape(bm, out);
            add_library(shapeno, out);
            blit.shapeno = unsigned(shapeno);
            out.blits.push_back(blit);
            break;
        }
        case NEW_MARK_LIBRARY_ONLY_: {             // 2：新符号（仅入字典库）
            bm = std::make_shared<Bits>();
            code_absolute_mark_size(*bm, 4);
            code_bitmap_directly(*bm);
            shapeno = add_shape(bm, out);
            add_library(shapeno, out);
            break;
        }
        case NEW_MARK_IMAGE_ONLY_: {               // 3：新符号（仅绘制）
            if (dict_mode_) throw DjVuCodecError{ "JB2: bad dict record" };
            bm = std::make_shared<Bits>();
            code_absolute_mark_size(*bm, 3);
            code_bitmap_directly(*bm);
            code_relative_location(blit, bm->h, bm->w);
            shapeno = add_shape(bm, out);
            blit.shapeno = unsigned(shapeno);
            out.blits.push_back(blit);
            break;
        }
        case MATCHED_REFINE_: {                    // 4：匹配精化（入库 + 绘制）
            if (dict_mode_) throw DjVuCodecError{ "JB2: bad dict record" };
            bm = std::make_shared<Bits>();
            int match = code_match_index(out);
            int parent = lib2shape_[match];
            code_relative_mark_size(*bm,
                libinfo_[match].right - libinfo_[match].left + 1,
                libinfo_[match].top - libinfo_[match].bottom + 1, 4);
            code_bitmap_by_cross_coding(*bm, *out.shapes[parent], match);
            code_relative_location(blit, bm->h, bm->w);
            shapeno = add_shape(bm, out);
            add_library(shapeno, out);
            blit.shapeno = unsigned(shapeno);
            out.blits.push_back(blit);
            break;
        }
        case MATCHED_REFINE_LIBRARY_ONLY_: {       // 5：匹配精化（仅入库）
            // 说明：DjVuLibre 参考实现对字典模式的该记录只解尺寸；但实测语料
            // （didjvu 生成）存在后续形状引用其位图的链，完全跳过会丢字。
            // 保留交叉编码以保证渲染正确；共享字典按组件缓存，成本只在首次页面。
            bm = std::make_shared<Bits>();
            int match = code_match_index(out);
            int parent = lib2shape_[match];
            code_relative_mark_size(*bm,
                libinfo_[match].right - libinfo_[match].left + 1,
                libinfo_[match].top - libinfo_[match].bottom + 1, 4);
            if (dict_mode_) {
                code_bitmap_by_cross_coding(*bm, *out.shapes[parent], match);
            }
            shapeno = add_shape(bm, out);
            add_library(shapeno, out);
            break;
        }
        case MATCHED_REFINE_IMAGE_ONLY_: {         // 6：匹配精化（仅绘制）
            if (dict_mode_) throw DjVuCodecError{ "JB2: bad dict record" };
            bm = std::make_shared<Bits>();
            int match = code_match_index(out);
            int parent = lib2shape_[match];
            code_relative_mark_size(*bm,
                libinfo_[match].right - libinfo_[match].left + 1,
                libinfo_[match].top - libinfo_[match].bottom + 1, 4);
            code_bitmap_by_cross_coding(*bm, *out.shapes[parent], match);
            code_relative_location(blit, bm->h, bm->w);
            shapeno = add_shape(bm, out);
            blit.shapeno = unsigned(shapeno);
            out.blits.push_back(blit);
            break;
        }
        case MATCHED_COPY_: {                      // 7：复制已有符号
            if (dict_mode_) throw DjVuCodecError{ "JB2: bad dict record" };
            int match = code_match_index(out);
            int temp = lib2shape_[match];
            blit.shapeno = unsigned(temp);
            const JB2LibRect& l = libinfo_[match];
            const auto& sbits = out.shapes[temp];
            blit.left += l.left;
            blit.bottom += l.bottom;
            if (old_bug_) {
                code_relative_location(blit, sbits->h, sbits->w);
            } else {
                code_relative_location(blit,
                    l.top - l.bottom + 1, l.right - l.left + 1);
            }
            blit.left -= l.left;
            blit.bottom -= l.bottom;
            out.blits.push_back(blit);
            break;
        }
        case NON_MARK_DATA_: {                     // 8：直接区域（不入库）
            if (dict_mode_) throw DjVuCodecError{ "JB2: bad dict record" };
            bm = std::make_shared<Bits>();
            code_absolute_mark_size(*bm, 3);
            code_bitmap_directly(*bm);
            code_absolute_location(blit, bm->h, bm->w);
            shapeno = add_shape(bm, out);
            blit.shapeno = unsigned(shapeno);
            out.blits.push_back(blit);
            break;
        }
        case REQUIRED_DICT_OR_RESET_: {            // 9：需求共享字典 / 复位上下文
            if (!gotstartrecordp_) {
                int size = code_num(0, BIGPOSITIVE_, inherited_shape_count_dist_);
                if (djv_debug_enabled())
                    fprintf(stderr, "  JB2 required dict=%d, have=%zu\n",
                            size, shared_dict ? shared_dict->shape_count() : (size_t)0);
                if (size > 0) {
                    //if (getenv("DJVU_DEBUG"))
                    //    fprintf(stderr, "  JB2 required dict=%d, have=%zu\n",
                    //            size, shared_dict ? shared_dict->shape_count() : 0);
                    if (!shared_dict || int(shared_dict->shape_count()) != size)
                        throw DjVuCodecError{ "JB2: shared dict missing or size mismatch" };
                    // 展开继承形状
                    for (size_t i = 0; i < shared_dict->shapes.size(); ++i) {
                        out.shapes.push_back(shared_dict->shapes[i]);
                        out.boxes.push_back(shared_dict->boxes[i]);
                    }
                }
            } else {
                reset_numcoder();
            }
            break;
        }
        case PRESERVED_COMMENT_: {                 // 10：注释（解码后丢弃）
            int length = code_num(0, BIGPOSITIVE_, dist_comment_length_);
            if (length < 0 || length > DJVU_CODEC_MAX_OUTPUT)
                throw DjVuCodecError{ "JB2: bad comment length" };
            for (int i = 0; i < length; ++i)
                code_num(0, 255, dist_comment_byte_);
            break;
        }
        case END_OF_DATA_:                         // 11：结束
            break;
        default:
            throw DjVuCodecError{ "JB2: unknown record type" };
        }
    }

    enum {
        START_OF_DATA_ = 0, NEW_MARK_ = 1, NEW_MARK_LIBRARY_ONLY_ = 2,
        NEW_MARK_IMAGE_ONLY_ = 3, MATCHED_REFINE_ = 4,
        MATCHED_REFINE_LIBRARY_ONLY_ = 5, MATCHED_REFINE_IMAGE_ONLY_ = 6,
        MATCHED_COPY_ = 7, NON_MARK_DATA_ = 8, REQUIRED_DICT_OR_RESET_ = 9,
        PRESERVED_COMMENT_ = 10, END_OF_DATA_ = 11
    };
    static constexpr int BIGPOSITIVE_ = 262142;
    static constexpr int BIGNEGATIVE_ = -262143;

    ZPDecoder zp_;
    bool dict_mode_ = false;
    bool old_bug_ = false;
    // 数值编码二叉树
    std::vector<uint8_t> bitcells_;
    std::vector<int> leftcell_, rightcell_;
    int cur_ncell_ = 1;
    // 数值上下文
    int dist_comment_byte_ = 0, dist_comment_length_ = 0;
    int dist_record_type_ = 0, dist_match_index_ = 0;
    uint8_t dist_refinement_flag_ = 0;
    int abs_loc_x_ = 0, abs_loc_y_ = 0, abs_size_x_ = 0, abs_size_y_ = 0;
    int image_size_dist_ = 0, inherited_shape_count_dist_ = 0;
    uint8_t offset_type_dist_ = 0;
    int rel_loc_x_current_ = 0, rel_loc_x_last_ = 0;
    int rel_loc_y_current_ = 0, rel_loc_y_last_ = 0;
    int rel_size_x_ = 0, rel_size_y_ = 0;
    // 库
    std::vector<int> shape2lib_, lib2shape_;
    std::vector<JB2LibRect> libinfo_;
    // 状态
    bool refinementp_ = false;
    int gotstartrecordp_ = 0;
    int last_bottom_ = 0, last_left_ = 0, last_right_ = 0;
    int last_row_bottom_ = 0, last_row_left_ = 0;
    int image_columns_ = 0, image_rows_ = 0;
    int short_list_[3] = { 0, 0, 0 };
    int short_list_pos_ = 0;
    // 位图上下文
    uint8_t bitdist_[1024] = {};
    uint8_t cbitdist_[2048] = {};
};

void jb2_decode_dict(const uint8_t* data, size_t len, JB2Content& dict) {
    JB2Decoder dec(data, len);
    dec.decode_dict(dict);
}

namespace {
std::atomic<unsigned long long> g_jb2_decode_count{ 0 };
std::atomic<unsigned long long> g_mmr_decode_count{ 0 };
}  // namespace

DecodeCounts decode_counts() {
    DecodeCounts c;
    c.jb2 = g_jb2_decode_count.load(std::memory_order_relaxed);
    c.mmr = g_mmr_decode_count.load(std::memory_order_relaxed);
    return c;
}
void decode_counts_reset() {
    g_jb2_decode_count.store(0, std::memory_order_relaxed);
    g_mmr_decode_count.store(0, std::memory_order_relaxed);
}

void jb2_decode_image(const uint8_t* data, size_t len, JB2Content& img,
                      const JB2Content* shared_dict, bool old_bug) {
    g_jb2_decode_count.fetch_add(1, std::memory_order_relaxed);
    JB2Decoder dec(data, len);
    dec.decode_image(img, shared_dict, old_bug);
}

// ==================== MMR（CCITT G4）解码器 ====================

namespace {

struct VLCode {
    unsigned short code;
    short codelen;
    short value;
};

enum MMRMode { P = 0, H = 1, V0 = 2, VR1 = 3, VR2 = 4, VR3 = 5,
               VL1 = 6, VL2 = 7, VL3 = 8 };

const VLCode kMRCodes[] = {
    { 0x08, 4, P },    { 0x10, 3, H },    { 0x40, 1, V0 },
    { 0x30, 3, VR1 },  { 0x06, 6, VR2 },  { 0x03, 7, VR3 },
    { 0x20, 3, VL1 },  { 0x04, 6, VL2 },  { 0x02, 7, VL3 },
    { 0x00, 0, -1 }
};

const VLCode kWCodes[] = {
    { 0x06a0, 8, 0 },  { 0x0380, 6, 1 },  { 0x0e00, 4, 2 },
    { 0x1000, 4, 3 },  { 0x1600, 4, 4 },  { 0x1800, 4, 5 },
    { 0x1c00, 4, 6 },  { 0x1e00, 4, 7 },  { 0x1300, 5, 8 },
    { 0x1400, 5, 9 },  { 0x0700, 5, 10 }, { 0x0800, 5, 11 },
    { 0x0400, 6, 12 }, { 0x0180, 6, 13 }, { 0x1a00, 6, 14 },
    { 0x1a80, 6, 15 }, { 0x1500, 6, 16 }, { 0x1580, 6, 17 },
    { 0x09c0, 7, 18 }, { 0x0300, 7, 19 }, { 0x0200, 7, 20 },
    { 0x05c0, 7, 21 }, { 0x00c0, 7, 22 }, { 0x0100, 7, 23 },
    { 0x0a00, 7, 24 }, { 0x0ac0, 7, 25 }, { 0x04c0, 7, 26 },
    { 0x0900, 7, 27 }, { 0x0600, 7, 28 }, { 0x0040, 8, 29 },
    { 0x0060, 8, 30 }, { 0x0340, 8, 31 }, { 0x0360, 8, 32 },
    { 0x0240, 8, 33 }, { 0x0260, 8, 34 }, { 0x0280, 8, 35 },
    { 0x02a0, 8, 36 }, { 0x02c0, 8, 37 }, { 0x02e0, 8, 38 },
    { 0x0500, 8, 39 }, { 0x0520, 8, 40 }, { 0x0540, 8, 41 },
    { 0x0560, 8, 42 }, { 0x0580, 8, 43 }, { 0x05a0, 8, 44 },
    { 0x0080, 8, 45 }, { 0x00a0, 8, 46 }, { 0x0140, 8, 47 },
    { 0x0160, 8, 48 }, { 0x0a40, 8, 49 }, { 0x0a60, 8, 50 },
    { 0x0a80, 8, 51 }, { 0x0aa0, 8, 52 }, { 0x0480, 8, 53 },
    { 0x04a0, 8, 54 }, { 0x0b00, 8, 55 }, { 0x0b20, 8, 56 },
    { 0x0b40, 8, 57 }, { 0x0b60, 8, 58 }, { 0x0940, 8, 59 },
    { 0x0960, 8, 60 }, { 0x0640, 8, 61 }, { 0x0660, 8, 62 },
    { 0x0680, 8, 63 }, { 0x1b00, 5, 64 }, { 0x1200, 5, 128 },
    { 0x0b80, 6, 192 },{ 0x0dc0, 7, 256 },{ 0x06c0, 8, 320 },
    { 0x06e0, 8, 384 },{ 0x0c80, 8, 448 },{ 0x0ca0, 8, 512 },
    { 0x0d00, 8, 576 },{ 0x0ce0, 8, 640 },{ 0x0cc0, 9, 704 },
    { 0x0cd0, 9, 768 },{ 0x0d20, 9, 832 },{ 0x0d30, 9, 896 },
    { 0x0d40, 9, 960 },{ 0x0d50, 9, 1024},{ 0x0d60, 9, 1088 },
    { 0x0d70, 9, 1152},{ 0x0d80, 9, 1216},{ 0x0d90, 9, 1280 },
    { 0x0da0, 9, 1344},{ 0x0db0, 9, 1408},{ 0x0980, 9, 1472 },
    { 0x0990, 9, 1536},{ 0x09a0, 9, 1600},{ 0x0c00, 6, 1664 },
    { 0x09b0, 9, 1728},{ 0x0020, 11, 1792},{ 0x0030, 11, 1856 },
    { 0x0034, 11, 1920},{ 0x0024, 12, 1984},{ 0x0026, 12, 2048 },
    { 0x0028, 12, 2112},{ 0x002a, 12, 2176},{ 0x002c, 12, 2240 },
    { 0x002e, 12, 2304},{ 0x0038, 12, 2368},{ 0x003a, 12, 2432 },
    { 0x003c, 12, 2496},{ 0x003e, 12, 2560},{ 0x0000, 0, -1 }
};

const VLCode kBCodes[] = {
    { 0x01b8, 10, 0 }, { 0x0800, 3, 1 },  { 0x1800, 2, 2 },
    { 0x1000, 2, 3 },  { 0x0c00, 3, 4 },  { 0x0600, 4, 5 },
    { 0x0400, 4, 6 },  { 0x0300, 5, 7 },  { 0x0280, 6, 8 },
    { 0x0200, 6, 9 },  { 0x0100, 7, 10 }, { 0x0140, 7, 11 },
    { 0x01c0, 7, 12 }, { 0x0080, 8, 13 }, { 0x00e0, 8, 14 },
    { 0x0180, 9, 15 }, { 0x00b8, 10, 16 },{ 0x00c0, 10, 17 },
    { 0x0040, 10, 18 },{ 0x019c, 11, 19 },{ 0x01a0, 11, 20 },
    { 0x01b0, 11, 21 },{ 0x00dc, 11, 22 },{ 0x00a0, 11, 23 },
    { 0x005c, 11, 24 },{ 0x0060, 11, 25 },{ 0x0194, 12, 26 },
    { 0x0196, 12, 27 },{ 0x0198, 12, 28 },{ 0x019a, 12, 29 },
    { 0x00d0, 12, 30 },{ 0x00d2, 12, 31 },{ 0x00d4, 12, 32 },
    { 0x00d6, 12, 33 },{ 0x01a4, 12, 34 },{ 0x01a6, 12, 35 },
    { 0x01a8, 12, 36 },{ 0x01aa, 12, 37 },{ 0x01ac, 12, 38 },
    { 0x01ae, 12, 39 },{ 0x00d8, 12, 40 },{ 0x00da, 12, 41 },
    { 0x01b4, 12, 42 },{ 0x01b6, 12, 43 },{ 0x00a8, 12, 44 },
    { 0x00aa, 12, 45 },{ 0x00ac, 12, 46 },{ 0x00ae, 12, 47 },
    { 0x00c8, 12, 48 },{ 0x00ca, 12, 49 },{ 0x00a4, 12, 50 },
    { 0x00a6, 12, 51 },{ 0x0048, 12, 52 },{ 0x006e, 12, 53 },
    { 0x0070, 12, 54 },{ 0x004e, 12, 55 },{ 0x0050, 12, 56 },
    { 0x00b0, 12, 57 },{ 0x00b2, 12, 58 },{ 0x0056, 12, 59 },
    { 0x0058, 12, 60 },{ 0x00b4, 12, 61 },{ 0x00cc, 12, 62 },
    { 0x00ce, 12, 63 }, { 0x0078, 10, 64 },{ 0x0190, 12, 128 },
    { 0x0192, 12, 192 },{ 0x00b6, 12, 256 },{ 0x0066, 12, 320 },
    { 0x0068, 12, 384 },{ 0x006a, 12, 448 },{ 0x006c, 13, 512 },
    { 0x006d, 13, 576 },{ 0x004a, 13, 640 },{ 0x004b, 13, 704 },
    { 0x004c, 13, 768 },{ 0x004d, 13, 832 },{ 0x0072, 13, 896 },
    { 0x0073, 13, 960 },{ 0x0074, 13, 1024},{ 0x0075, 13, 1088 },
    { 0x0076, 13, 1152},{ 0x0077, 13, 1216},{ 0x0052, 13, 1280 },
    { 0x0053, 13, 1344},{ 0x0054, 13, 1408},{ 0x0055, 13, 1472 },
    { 0x005a, 13, 1536},{ 0x005b, 13, 1600},{ 0x0064, 13, 1664 },
    { 0x0065, 13, 1728},{ 0x0020, 11, 1792},{ 0x0030, 11, 1856 },
    { 0x0034, 11, 1920},{ 0x0024, 12, 1984},{ 0x0026, 12, 2048 },
    { 0x0028, 12, 2112},{ 0x002a, 12, 2176},{ 0x002c, 12, 2240 },
    { 0x002e, 12, 2304},{ 0x0038, 12, 2368},{ 0x003a, 12, 2432 },
    { 0x003c, 12, 2496},{ 0x003e, 12, 2560},{ 0x0000, 0, -1 }
};

// 变长码位流（支持 MMR 条带）
class VLSource {
public:
    VLSource(const uint8_t* data, size_t len, bool striped)
        : data_(data), len_(len) {
        if (striped) {
            if (len_ < 4) throw DjVuCodecError{ "MMR: bad stripe header" };
            readmax_ = int(rd_be32(data_));
            data_ += 4; len_ -= 4;
        } else {
            readmax_ = -1;
        }
        lowbits_ = 32;
        preload();
    }
    unsigned int peek() const { return codeword_; }
    void shift(int n) {
        codeword_ <<= n;
        lowbits_ += n;
        if (lowbits_ >= 16) preload();
    }
    void preload() { preload_impl(); }
    void nextstripe() {
        // 跳过当前条带剩余字节
        if (readmax_ > 0) {
            size_t skip = size_t(readmax_) < len_ ? size_t(readmax_) : len_;
            data_ += skip;
            len_ -= skip;
            readmax_ = 0;
        }
        bufpos_ = bufmax_ = 0;
        memset(buffer_, 0, sizeof(buffer_));
        if (len_ < 4) throw DjVuCodecError{ "MMR: truncated stripes" };
        readmax_ = int(rd_be32(data_));
        data_ += 4; len_ -= 4;
        codeword_ = 0;
        lowbits_ = 32;
        preload();
    }
private:
    int read_some(uint8_t* p, int want) {
        if (readmax_ >= 0 && want > readmax_) want = readmax_;
        if (want > int(len_)) want = int(len_);
        if (want <= 0) return 0;
        memcpy(p, data_, size_t(want));
        data_ += want;
        len_ -= size_t(want);
        if (readmax_ >= 0) readmax_ -= want;
        return want;
    }
    void preload_impl() {
        while (lowbits_ >= 8) {
            if (bufpos_ >= bufmax_) {
                bufpos_ = bufmax_ = 0;
                int want = int(sizeof(buffer_));
                if (readmax_ >= 0 && readmax_ < want) want = readmax_;
                bufmax_ = read_some(buffer_, want);
                if (bufmax_ <= 0) return;
            }
            lowbits_ -= 8;
            codeword_ |= uint32_t(buffer_[bufpos_++]) << lowbits_;
        }
    }
    const uint8_t* data_;
    size_t len_;
    uint8_t buffer_[64];
    unsigned int codeword_ = 0;
    int lowbits_ = 32;
    int bufpos_ = 0, bufmax_ = 0;
    int readmax_ = -1;
};

// 查表式变长码
class VLTable {
public:
    VLTable(const VLCode* codes, int nbits) : code_(codes) {
        int ncodes = 0;
        while (code_[ncodes].codelen) ++ncodes;
        codewordshift_ = 32 - nbits;
        index_.assign(size_t(1) << nbits, uint8_t(ncodes));
        for (int i = 0; i < ncodes; ++i) {
            int c = code_[i].code;
            int b = code_[i].codelen;
            int n = c + (1 << (nbits - b));
            while (--n >= c) index_[n] = uint8_t(i);
        }
    }
    int decode(VLSource& src) const {
        const VLCode& c = code_[index_[src.peek() >> codewordshift_]];
        if (c.codelen <= 0) return -1;
        src.shift(c.codelen);
        return c.value;
    }
private:
    const VLCode* code_;
    std::vector<uint8_t> index_;
    int codewordshift_ = 0;
};

class MMRDecoder {
public:
    MMRDecoder(const uint8_t* data, size_t len, int width, int height, bool striped)
        : width_(width), height_(height),
          mrtable_(kMRCodes, 7), btable_(kBCodes, 13), wtable_(kWCodes, 13),
          src_(data, len, striped) {
        rowsperstrip_ = striped ? -1 : height_;   // 由外部读取
        lineruns_.assign(width_ + 4, 0);
        prevruns_.assign(width_ + 4, 0);
        lineruns_[0] = uint16_t(width_);
        prevruns_[0] = uint16_t(width_);
    }
    void set_rowsperstrip(int v) { rowsperstrip_ = v; }

    // 解出下一扫描行的游程（交替起始于白色）。返回 false 表示数据结束。
    bool scanruns(const uint16_t*& start, const uint16_t*& end) {
        if (lineno_ >= height_) return false;
        if (striplineno_ == rowsperstrip_) {
            striplineno_ = 0;
            lineruns_[0] = prevruns_[0] = uint16_t(width_);
            src_.nextstripe();
        }
        // 交换后：prevruns_ = 上一行（参考），lineruns_ = 当前行（待写）
        lineruns_.swap(prevruns_);
        uint16_t* pr = prevruns_.data();
        uint16_t* xr = lineruns_.data();
        const uint16_t* pr_end = pr + width_ + 2;
        // 写入上界：缓冲共 width_+4 格，末尾保留 2 格给行尾终止符
        const uint16_t* const xr_end = lineruns_.data() + width_ + 2;
        start = xr;
        bool a0color = false;
        int a0 = 0, rle = 0;
        int b1 = *pr++;
        int last_a0 = a0, stall = 0;   // a0 进度防御：连续不前进即判码流损坏
        for (; a0 < width_;) {
            int c = mrtable_.decode(src_);
            switch (c) {
            case P: {                       // 通过模式
                if (pr + 1 >= pr_end) throw DjVuCodecError{ "MMR: corrupt" };
                b1 += *pr++;
                rle += b1 - a0;
                a0 = b1;
                b1 += *pr++;
                break;
            }
            case H: {                       // 水平模式
                const VLTable& t1 = a0color ? btable_ : wtable_;
                int inc;
                do { inc = t1.decode(src_); if (inc < 0) throw DjVuCodecError{ "MMR: bad code" }; a0 += inc; rle += inc; } while (inc >= 64);
                if (xr >= xr_end) throw DjVuCodecError{ "MMR: corrupt" };   // 写满即终止解码
                *xr++ = uint16_t(rle); rle = 0;
                const VLTable& t2 = !a0color ? btable_ : wtable_;
                do { inc = t2.decode(src_); if (inc < 0) throw DjVuCodecError{ "MMR: bad code" }; a0 += inc; rle += inc; } while (inc >= 64);
                if (xr >= xr_end) throw DjVuCodecError{ "MMR: corrupt" };   // 写满即终止解码
                *xr++ = uint16_t(rle); rle = 0;
                break;
            }
            case V0: case VR3: case VR2: case VR1:
            case VL3: case VL2: case VL1: {  // 垂直模式
                int inc;
                // pr 双向越界检查：V0/VR 前向读一格，VL 后向读一格
                if (c >= VL1) { if (pr <= prevruns_.data()) throw DjVuCodecError{ "MMR: corrupt" }; }
                else          { if (pr >= pr_end) throw DjVuCodecError{ "MMR: corrupt" }; }
                switch (c) {
                case V0:  inc = b1;      b1 += *pr++;   break;
                case VR3: inc = b1 + 3;  b1 += *pr++;   break;
                case VR2: inc = b1 + 2;  b1 += *pr++;   break;
                case VR1: inc = b1 + 1;  b1 += *pr++;   break;
                case VL3: inc = b1 - 3;  b1 -= *--pr;   break;
                case VL2: inc = b1 - 2;  b1 -= *--pr;   break;
                default:  inc = b1 - 1;  b1 -= *--pr;   break;
                }
                if (xr >= xr_end) throw DjVuCodecError{ "MMR: corrupt" };   // 写满即终止解码
                *xr++ = uint16_t(inc + rle - a0);
                a0 = inc;
                rle = 0;
                a0color = !a0color;
                break;
            }
            default: {                       // EOFB / 非压缩模式 / 非法
                src_.preload();
                unsigned int m = src_.peek();
                if ((m & 0xffffff00u) == 0x00100100u) {
                    // EOFB：剩余行视为空白
                    lineno_ = height_;
                    return false;
                }
                if ((m & 0xffc00000u) == 0x03c00000u) {
                    // 非压缩模式（RFC1314 扩展）
                    src_.shift(10);
                    while ((m = (src_.peek() & 0xfc000000u)) != 0) {
                        if (m == 0x04000000u) {       // 000001 扩展填充
                            src_.shift(6);
                            if (a0color) {
                                if (xr >= xr_end) throw DjVuCodecError{ "MMR: corrupt" };   // 写满即终止解码
                                *xr++ = uint16_t(rle); rle = 0; a0color = !a0color;
                            }
                            rle += 5;
                            a0 += 5;
                        } else {                       // 000010..111111
                            src_.shift(1);
                            if (a0color == !(m & 0x80000000u)) {
                                if (xr >= xr_end) throw DjVuCodecError{ "MMR: corrupt" };   // 写满即终止解码
                                *xr++ = uint16_t(rle); rle = 0; a0color = !a0color;
                            }
                            rle += 1;
                            a0 += 1;
                        }
                        if (a0 > width_) throw DjVuCodecError{ "MMR: corrupt" };
                    }
                    m = src_.peek() & 0xff000000u;
                    src_.shift(8);
                    if ((m & 0xfe000000u) != 0x02000000u)
                        throw DjVuCodecError{ "MMR: bad uncompressed exit" };
                    if (rle) {
                        if (xr >= xr_end) throw DjVuCodecError{ "MMR: corrupt" };   // 写满即终止解码
                        *xr++ = uint16_t(rle); rle = 0; a0color = !a0color;
                    }
                    if (a0color == !(m & 0x01000000u)) {
                        if (xr >= xr_end) throw DjVuCodecError{ "MMR: corrupt" };   // 写满即终止解码
                        *xr++ = uint16_t(rle); rle = 0; a0color = !a0color;
                    }
                    break;
                }
                throw DjVuCodecError{ "MMR: unknown code" };
            }
            }
            // 推进参考游程
            for (; b1 <= a0 && b1 < width_ && pr + 1 < pr_end; pr += 2) {
                b1 += pr[0] + pr[1];
            }
            // 防御：a0 本轮未前进（含后跳）。零长游程攻击会在此空转并写穿缓冲，
            // 连续超限判码流损坏并终止解码；a0 ≥ width_ 由循环条件自然退出。
            if (a0 > last_a0) { last_a0 = a0; stall = 0; }
            else if (++stall >= 4) throw DjVuCodecError{ "MMR: corrupt" };
        }
        // 末尾 P 后必须跟 V0（规范要求，实际文件偶有例外）
        if (rle > 0) {
            if (mrtable_.decode(src_) != V0)
                throw DjVuCodecError{ "MMR: missing final V0" };
        }
        if (rle > 0) {
            if (xr >= xr_end) throw DjVuCodecError{ "MMR: corrupt" };   // 写满即终止解码
            *xr++ = uint16_t(rle);
        }
        // 容忍 Kofax 之类的越界行
        if (a0 > width_) {
            while (a0 > width_ && xr > start) {
                a0 -= *--xr;
            }
            if (a0 < width_) {
                if (xr >= xr_end) throw DjVuCodecError{ "MMR: corrupt" };   // 写满即终止解码
                *xr++ = uint16_t(width_ - a0);
            }
        }
        end = xr;
        xr[0] = 0;
        xr[1] = 0;
        lineno_ += 1;
        striplineno_ += 1;
        return true;
    }

private:
    int width_, height_;
    int lineno_ = 0, striplineno_ = 0, rowsperstrip_ = 0;
    std::vector<uint16_t> lineruns_, prevruns_;
    VLTable mrtable_, btable_, wtable_;
    VLSource src_;
};

} // namespace

void mmr_decode(const uint8_t* data, size_t len,
                int& w, int& h, std::vector<uint8_t>& mask) {
    g_mmr_decode_count.fetch_add(1, std::memory_order_relaxed);
    if (len < 8) throw DjVuCodecError{ "MMR: chunk too small" };
    uint32_t magic = rd_be32(data);
    if ((magic & 0xfffffffcu) != 0x4d4d5200u)
        throw DjVuCodecError{ "MMR: bad header" };
    int invert = int(magic & 1);
    bool striped = (magic & 2) != 0;
    w = int(rd_be16(data + 4));
    h = int(rd_be16(data + 6));
    if (w <= 0 || h <= 0 || w > DJVU_CODEC_MAX_DIM || h > DJVU_CODEC_MAX_DIM ||
        size_t(w) * h > DJVU_CODEC_MAX_OUTPUT)
        throw DjVuCodecError{ "MMR: bad dimensions" };
    size_t pos = 8;
    int rowsperstrip = h;
    if (striped) {
        if (len < pos + 2) throw DjVuCodecError{ "MMR: truncated header" };
        rowsperstrip = int(rd_be16(data + pos));
        pos += 2;
    }
    MMRDecoder dec(data + pos, len - pos, w, h, striped);
    if (striped) dec.set_rowsperstrip(rowsperstrip);

    mask.assign(size_t(w) * h, 0);
    for (int line = 0; line < h; ++line) {
        const uint16_t* rstart = nullptr;
        const uint16_t* rend = nullptr;
        if (!dec.scanruns(rstart, rend)) break;   // EOFB：其余行为空白
        // 游程交替起始于白；行序：第 line 行（页顶起）写入底行缓冲的 h-1-line
        uint8_t* dst = mask.data() + size_t(h - 1 - line) * size_t(w);
        const uint16_t* s = rstart;
        bool color = invert != 0;
        int x = 0;
        while (x < w && s < rend) {
            int run = *s++;
            int xendp = x + run;
            if (color) {
                int x1 = x < 0 ? 0 : x;
                int x2 = xendp > w ? w : xendp;
                for (int xx = x1; xx < x2; ++xx) dst[xx] = 1;
            }
            x = xendp;
            color = !color;
        }
    }
}

} // namespace djc
