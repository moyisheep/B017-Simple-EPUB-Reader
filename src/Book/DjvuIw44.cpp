// DjVu 解码器 · 第二部分：IW44 小波解码、页面多层合成、PNG 编码、JPEG 辅助
// 行序约定见 DjVuCodec.h（内部自底向上，与 DjVu 参考实现一致）。
#include "DjvuCodec.h"
#include "DjvuZp.h"
#include <cstring>
#include <algorithm>
#include <deque>
#include <array>
#include <miniz/miniz.h>

// stb_image 仅用于 BGjp/FGjp（JPEG 背景/前景）。
// 本解决方案当前没有任何编译单元定义其实现，这里提供唯一定义以保证链接。
//#define STB_IMAGE_IMPLEMENTATION
//#define STBI_NO_STDIO
//#define STBI_ONLY_JPEG
#include <stb_image.h>

namespace djc {

// ==================== IW44 常量 ====================

namespace {

// 各子带的量化阈值
const int iw_quant[16] = {
    0x004000,
    0x008000, 0x008000, 0x010000,
    0x010000, 0x010000, 0x020000,
    0x020000, 0x020000, 0x040000,
    0x040000, 0x040000, 0x080000,
    0x040000, 0x040000, 0x080000
};
constexpr int iw_border = 3;
constexpr int iw_shift = 6;
constexpr int iw_round = (1 << (iw_shift - 1));
constexpr int IWCODEC_MAJOR_ = 1;
constexpr int IWCODEC_MINOR_ = 2;

// 各波段的桶范围（波段 0 = 低频，9 = 最高频）
const struct { int start; int size; } bandbuckets[10] = {
    { 0, 1 },
    { 1, 1 }, { 2, 1 }, { 3, 1 },
    { 4, 4 }, { 8, 4 }, { 12, 4 },
    { 16, 16 }, { 32, 16 }, { 48, 16 },
};

// 1024 个提升块系数的 zigzag 位置表
const int zigzagloc[1024] = {
   0,  16, 512, 528,   8,  24, 520, 536, 256, 272, 768, 784, 264, 280, 776, 792,
   4,  20, 516, 532,  12,  28, 524, 540, 260, 276, 772, 788, 268, 284, 780, 796,
 128, 144, 640, 656, 136, 152, 648, 664, 384, 400, 896, 912, 392, 408, 904, 920,
 132, 148, 644, 660, 140, 156, 652, 668, 388, 404, 900, 916, 396, 412, 908, 924,
   2,  18, 514, 530,  10,  26, 522, 538, 258, 274, 770, 786, 266, 282, 778, 794,
   6,  22, 518, 534,  14,  30, 526, 542, 262, 278, 774, 790, 270, 286, 782, 798,
 130, 146, 642, 658, 138, 154, 650, 666, 386, 402, 898, 914, 394, 410, 906, 922,
 134, 150, 646, 662, 142, 158, 654, 670, 390, 406, 902, 918, 398, 414, 910, 926,
  64,  80, 576, 592,  72,  88, 584, 600, 320, 336, 832, 848, 328, 344, 840, 856,
  68,  84, 580, 596,  76,  92, 588, 604, 324, 340, 836, 852, 332, 348, 844, 860,
 192, 208, 704, 720, 200, 216, 712, 728, 448, 464, 960, 976, 456, 472, 968, 984,
 196, 212, 708, 724, 204, 220, 716, 732, 452, 468, 964, 980, 460, 476, 972, 988,
  66,  82, 578, 594,  74,  90, 586, 602, 322, 338, 834, 850, 330, 346, 842, 858,
  70,  86, 582, 598,  78,  94, 590, 606, 326, 342, 838, 854, 334, 350, 846, 862,
 194, 210, 706, 722, 202, 218, 714, 730, 450, 466, 962, 978, 458, 474, 970, 986,
 198, 214, 710, 726, 206, 222, 718, 734, 454, 470, 966, 982, 462, 478, 974, 990,
   1,  17, 513, 529,   9,  25, 521, 537, 257, 273, 769, 785, 265, 281, 777, 793,
   5,  21, 517, 533,  13,  29, 525, 541, 261, 277, 773, 789, 269, 285, 781, 797,
 129, 145, 641, 657, 137, 153, 649, 665, 385, 401, 897, 913, 393, 409, 905, 921,
 133, 149, 645, 661, 141, 157, 653, 669, 389, 405, 901, 917, 397, 413, 909, 925,
   3,  19, 515, 531,  11,  27, 523, 539, 259, 275, 771, 787, 267, 283, 779, 795,
   7,  23, 519, 535,  15,  31, 527, 543, 263, 279, 775, 791, 271, 287, 783, 799,
 131, 147, 643, 659, 139, 155, 651, 667, 387, 403, 899, 915, 395, 411, 907, 923,
 135, 151, 647, 663, 143, 159, 655, 671, 391, 407, 903, 919, 399, 415, 911, 927,
  65,  81, 577, 593,  73,  89, 585, 601, 321, 337, 833, 849, 329, 345, 841, 857,
  69,  85, 581, 597,  77,  93, 589, 605, 325, 341, 837, 853, 333, 349, 845, 861,
 193, 209, 705, 721, 201, 217, 713, 729, 449, 465, 961, 977, 457, 473, 969, 985,
 197, 213, 709, 725, 205, 221, 717, 733, 453, 469, 965, 981, 461, 477, 973, 989,
  67,  83, 579, 595,  75,  91, 587, 603, 323, 339, 835, 851, 331, 347, 843, 859,
  71,  87, 583, 599,  79,  95, 591, 607, 327, 343, 839, 855, 335, 351, 847, 863,
 195, 211, 707, 723, 203, 219, 715, 731, 451, 467, 963, 979, 459, 475, 971, 987,
 199, 215, 711, 727, 207, 223, 719, 735, 455, 471, 967, 983, 463, 479, 975, 991,
  32,  48, 544, 560,  40,  56, 552, 568, 288, 304, 800, 816, 296, 312, 808, 824,
  36,  52, 548, 564,  44,  60, 556, 572, 292, 308, 804, 820, 300, 316, 812, 828,
 160, 176, 672, 688, 168, 184, 680, 696, 416, 432, 928, 944, 424, 440, 936, 952,
 164, 180, 676, 692, 172, 188, 684, 700, 420, 436, 932, 948, 428, 444, 940, 956,
  34,  50, 546, 562,  42,  58, 554, 570, 290, 306, 802, 818, 298, 314, 810, 826,
  38,  54, 550, 566,  46,  62, 558, 574, 294, 310, 806, 822, 302, 318, 814, 830,
 162, 178, 674, 690, 170, 186, 682, 698, 418, 434, 930, 946, 426, 442, 938, 954,
 166, 182, 678, 694, 174, 190, 686, 702, 422, 438, 934, 950, 430, 446, 942, 958,
  96, 112, 608, 624, 104, 120, 616, 632, 352, 368, 864, 880, 360, 376, 872, 888,
 100, 116, 612, 628, 108, 124, 620, 636, 356, 372, 868, 884, 364, 380, 876, 892,
 224, 240, 736, 752, 232, 248, 744, 760, 480, 496, 992,1008, 488, 504,1000,1016,
 228, 244, 740, 756, 236, 252, 748, 764, 484, 500, 996,1012, 492, 508,1004,1020,
  98, 114, 610, 626, 106, 122, 618, 634, 354, 370, 866, 882, 362, 378, 874, 890,
 102, 118, 614, 630, 110, 126, 622, 638, 358, 374, 870, 886, 366, 382, 878, 894,
 226, 242, 738, 754, 234, 250, 746, 762, 482, 498, 994,1010, 490, 506,1002,1018,
 230, 246, 742, 758, 238, 254, 750, 766, 486, 502, 998,1014, 494, 510,1006,1022,
  33,  49, 545, 561,  41,  57, 553, 569, 289, 305, 801, 817, 297, 313, 809, 825,
  37,  53, 549, 565,  45,  61, 557, 573, 293, 309, 805, 821, 301, 317, 813, 829,
 161, 177, 673, 689, 169, 185, 681, 697, 417, 433, 929, 945, 425, 441, 937, 953,
 165, 181, 677, 693, 173, 189, 685, 701, 421, 437, 933, 949, 429, 445, 941, 957,
  35,  51, 547, 563,  43,  59, 555, 571, 291, 307, 803, 819, 299, 315, 811, 827,
  39,  55, 551, 567,  47,  63, 559, 575, 295, 311, 807, 823, 303, 319, 815, 831,
 163, 179, 675, 691, 171, 187, 683, 699, 419, 435, 931, 947, 427, 443, 939, 955,
 167, 183, 679, 695, 175, 191, 687, 703, 423, 439, 935, 951, 431, 447, 943, 959,
  97, 113, 609, 625, 105, 121, 617, 633, 353, 369, 865, 881, 361, 377, 873, 889,
 101, 117, 613, 629, 109, 125, 621, 637, 357, 373, 869, 885, 365, 381, 877, 893,
 225, 241, 737, 753, 233, 249, 745, 761, 481, 497, 993,1009, 489, 505,1001,1017,
 229, 245, 741, 757, 237, 253, 749, 765, 485, 501, 997,1013, 493, 509,1005,1021,
  99, 115, 611, 627, 107, 123, 619, 635, 355, 371, 867, 883, 363, 379, 875, 891,
 103, 119, 615, 631, 111, 127, 623, 639, 359, 375, 871, 887, 367, 383, 879, 895,
 227, 243, 739, 755, 235, 251, 747, 763, 483, 499, 995,1011, 491, 507,1003,1019,
 231, 247, 743, 759, 239, 255, 751, 767, 487, 503, 999,1015, 495, 511,1007,1023,
};

// ==================== IW44 小波反变换 ====================

// 垂直滤波（1-提升 + 2-插值），逐对行处理
void filter_bv(short* p, int w, int h, int rowsize, int scale) {
    int y = 0;
    int s = scale * rowsize;
    int s3 = s + s + s;
    h = ((h - 1) / scale) + 1;
    while (y - 3 < h) {
        // 1-提升
        {
            short* q = p;
            short* e = q + w;
            if (y >= 3 && y + 3 < h) {
                while (q < e) {
                    int a = int(q[-s]) + int(q[s]);
                    int b = int(q[-s3]) + int(q[s3]);
                    *q -= short(((a << 3) + a - b + 16) >> 5);
                    q += scale;
                }
            } else if (y < h) {
                short* q1 = (y + 1 < h ? q + s : 0);
                short* q3 = (y + 3 < h ? q + s3 : 0);
                if (y >= 3) {
                    while (q < e) {
                        int a = int(q[-s]) + (q1 ? int(*q1) : 0);
                        int b = int(q[-s3]) + (q3 ? int(*q3) : 0);
                        *q -= short(((a << 3) + a - b + 16) >> 5);
                        q += scale;
                        if (q1) q1 += scale;
                        if (q3) q3 += scale;
                    }
                } else if (y >= 1) {
                    while (q < e) {
                        int a = int(q[-s]) + (q1 ? int(*q1) : 0);
                        int b = (q3 ? int(*q3) : 0);
                        *q -= short(((a << 3) + a - b + 16) >> 5);
                        q += scale;
                        if (q1) q1 += scale;
                        if (q3) q3 += scale;
                    }
                } else {
                    while (q < e) {
                        int a = (q1 ? int(*q1) : 0);
                        int b = (q3 ? int(*q3) : 0);
                        *q -= short(((a << 3) + a - b + 16) >> 5);
                        q += scale;
                        if (q1) q1 += scale;
                        if (q3) q3 += scale;
                    }
                }
            }
        }
        // 2-插值
        {
            short* q = p - s3;
            short* e = q + w;
            if (y >= 6 && y < h) {
                while (q < e) {
                    int a = int(q[-s]) + int(q[s]);
                    int b = int(q[-s3]) + int(q[s3]);
                    *q += short(((a << 3) + a - b + 8) >> 4);
                    q += scale;
                }
            } else if (y >= 3) {
                short* q1 = (y - 2 < h ? q + s : q - s);
                while (q < e) {
                    int a = int(q[-s]) + int(*q1);
                    *q += short((a + 1) >> 1);
                    q += scale;
                    q1 += scale;
                }
            }
        }
        y += 2;
        p += s + s;
    }
}

// 水平滤波（含左右边界特例）
void filter_bh(short* p, int w, int h, int rowsize, int scale) {
    int y = 0;
    int s = scale;
    int s3 = s + s + s;
    rowsize *= scale;
    while (y < h) {
        short* q = p;
        short* e = p + w;
        int a0 = 0, a1 = 0, a2 = 0, a3 = 0;
        int b0 = 0, b1 = 0, b2 = 0, b3 = 0;
        if (q < e) {
            // 特例：x=0
            if (q + s < e) a2 = q[s];
            if (q + s3 < e) a3 = q[s3];
            b2 = b3 = q[0] - short((((a1 + a2) << 3) + (a1 + a2) - a0 - a3 + 16) >> 5);
            q[0] = static_cast<short>(b3);
            q += s + s;
        }
        if (q < e) {
            // 特例：x=2
            a0 = a1; a1 = a2; a2 = a3;
            if (q + s3 < e) a3 = q[s3];
            b3 = q[0] - short((((a1 + a2) << 3) + (a1 + a2) - a0 - a3 + 16) >> 5);
            q[0] = static_cast<short>(b3);
            q += s + s;
        }
        if (q < e) {
            // 特例：x=4
            b1 = b2; b2 = b3;
            a0 = a1; a1 = a2; a2 = a3;
            if (q + s3 < e) a3 = q[s3];
            b3 = q[0] - short((((a1 + a2) << 3) + (a1 + a2) - a0 - a3 + 16) >> 5);
            q[0] = static_cast<short>(b3);
            q[-s3] = q[-s3] + short((b1 + b2 + 1) >> 1);
            q += s + s;
        }
        while (q + s3 < e) {
            // 通用情况
            a0 = a1; a1 = a2; a2 = a3;
            a3 = q[s3];
            b0 = b1; b1 = b2; b2 = b3;
            b3 = q[0] - short((((a1 + a2) << 3) + (a1 + a2) - a0 - a3 + 16) >> 5);
            q[0] = static_cast<short>(b3);
            q[-s3] = q[-s3] + short((((b1 + b2) << 3) + (b1 + b2) - b0 - b3 + 8) >> 4);
            q += s + s;
        }
        while (q < e) {
            // 特例：w-3 <= x < w
            a0 = a1; a1 = a2; a2 = a3;
            a3 = 0;
            b0 = b1; b1 = b2; b2 = b3;
            b3 = q[0] - short((((a1 + a2) << 3) + (a1 + a2) - a0 - a3 + 16) >> 5);
            q[0] = static_cast<short>(b3);
            q[-s3] = q[-s3] + short((((b1 + b2) << 3) + (b1 + b2) - b0 - b3 + 8) >> 4);
            q += s + s;
        }
        while (q - s3 < e) {
            // 特例：w <= x < w+3
            b0 = b1; b1 = b2; b2 = b3;
            if (q - s3 >= p)
                q[-s3] = q[-s3] + short((b1 + b2 + 1) >> 1);
            q += s + s;
        }
        y += scale;
        p += rowsize;
    }
}

void iw_backward(short* p, int w, int h, int rowsize, int begin, int end) {
    for (int scale = begin >> 1; scale >= end; scale >>= 1) {
        filter_bv(p, w, h, rowsize, scale);
        filter_bh(p, w, h, rowsize, scale);
    }
}

// YCbCr → RGB（Pigeon 变换）
void iw_ycc_to_rgb(uint8_t* p, int w, int h, int rowsize) {
    for (int i = 0; i < h; ++i, p += rowsize) {
        uint8_t* q = p;
        for (int j = 0; j < w; ++j, q += 3) {
            signed char y = (signed char)q[0];
            signed char b = (signed char)q[1];
            signed char r = (signed char)q[2];
            int t1 = b >> 2;
            int t2 = r + (r >> 1);
            int t3 = y + 128 - t1;
            int tr = y + 128 + t2;
            int tg = t3 - (t2 >> 1);
            int tb = t3 + (b << 1);
            q[0] = uint8_t(std::min(255, std::max(0, tr)));
            q[1] = uint8_t(std::min(255, std::max(0, tg)));
            q[2] = uint8_t(std::min(255, std::max(0, tb)));
        }
    }
}

} // namespace

// ==================== IW44 系数图与编解码器 ====================

struct IW44Decoder::Map {
    struct Block {
        short** pdata[4] = {};   // 4 组 × 16 个桶指针
    };
    struct PtrGroup {
        short* p[16];
    };

    int iw = 0, ih = 0, bw = 0, bh = 0, nb = 0;
    std::vector<Block> blocks;
    std::deque<std::array<short, 16>> arena16;   // 稳定地址的 16-short 桶
    std::deque<PtrGroup> arenap;

    Map(int w, int h) : iw(w), ih(h) {
        if (w <= 0 || h <= 0 || w > DJVU_CODEC_MAX_DIM || h > DJVU_CODEC_MAX_DIM ||
            size_t(w) * h > 34ull * 1024 * 1024)
            throw DjVuCodecError{ "IW44: bad image size" };
        bw = (w + 0x20 - 1) & ~0x1f;
        bh = (h + 0x20 - 1) & ~0x1f;
        nb = (bw * bh) / (32 * 32);
        blocks.resize(nb);
    }
    short* alloc16() {
        arena16.emplace_back();
        auto& a = arena16.back();
        for (auto& v : a) v = 0;
        return a.data();
    }
    short** allocp16() {
        arenap.emplace_back();
        auto& g = arenap.back();
        for (auto& v : g.p) v = nullptr;
        return g.p;
    }
    // 取（必要时分配）块内第 n 个桶
    static short* data(Block& blk, int n, Map& map) {
        if (!blk.pdata[n >> 4]) blk.pdata[n >> 4] = map.allocp16();
        if (!blk.pdata[n >> 4][n & 15]) blk.pdata[n >> 4][n & 15] = map.alloc16();
        return blk.pdata[n >> 4][n & 15];
    }
    static const short* cdata(const Block& blk, int n) {
        if (!blk.pdata[n >> 4]) return nullptr;
        return blk.pdata[n >> 4][n & 15];
    }
    // 桶 → zigzag 展开的 1024 系数
    static void write_liftblock(const Block& blk, short* coeff, int bmin, int bmax) {
        memset(coeff, 0, 1024 * sizeof(short));
        int n = bmin << 4;
        for (int n1 = bmin; n1 < bmax; ++n1) {
            const short* d = cdata(blk, n1);
            if (!d) { n += 16; continue; }
            for (int n2 = 0; n2 < 16; ++n2, ++n)
                coeff[zigzagloc[n]] = d[n2];
        }
    }
    // 全图重建（逐块展开 + 小波反变换 + 输出）
    void image(signed char* img8, int rowsize, int pixsep) const {
        std::vector<short> data16(size_t(bw) * bh, 0);
        short* p = data16.data();
        const Block* block = blocks.data();
        for (int i = 0; i < bh; i += 32) {
            for (int j = 0; j < bw; j += 32) {
                short liftblock[1024];
                write_liftblock(*block, liftblock, 0, 64);
                ++block;
                short* pp = p + j;
                const short* pl = liftblock;
                for (int ii = 0; ii < 32; ++ii, pp += bw, pl += 32)
                    memcpy(pp, pl, 32 * sizeof(short));
            }
            p += 32 * bw;
        }
        iw_backward(data16.data(), iw, ih, bw, 32, 1);
        p = data16.data();
        signed char* row = img8;
        for (int i = 0; i < ih; ++i) {
            signed char* pix = row;
            for (int j = 0; j < iw; ++j, pix += pixsep) {
                int x = (p[j] + iw_round) >> iw_shift;
                if (x < -128) x = -128;
                else if (x > 127) x = 127;
                *pix = (signed char)x;
            }
            row += rowsize;
            p += bw;
        }
    }

    // 多分辨率重建（DjVuLibre IW44Image::Map::image(fast=1) 口径）：
    // 小波反变换提前在 scale=subsample 结束，再按 subsample 网格采样。
    // sub 必须为 2 的幂（1/2/4/8…）；输出为紧凑 row-major（pixsep=1）。
    void image_scaled(signed char* out, int& ow, int& oh, int sub) const {
        if (sub < 1) sub = 1;
        // sub 规整到 2 的幂，最大 32（5 级分解上限）
        int s = 1;
        while (s * 2 <= sub && s < 32) s <<= 1;
        sub = s;
        std::vector<short> data16(size_t(bw) * bh, 0);
        short* p = data16.data();
        const Block* block = blocks.data();
        for (int i = 0; i < bh; i += 32) {
            for (int j = 0; j < bw; j += 32) {
                short liftblock[1024];
                write_liftblock(*block, liftblock, 0, 64);
                ++block;
                short* pp = p + j;
                const short* pl = liftblock;
                for (int ii = 0; ii < 32; ++ii, pp += bw, pl += 32)
                    memcpy(pp, pl, 32 * sizeof(short));
            }
            p += 32 * bw;
        }
        if (sub <= 1) {
            iw_backward(data16.data(), iw, ih, bw, 32, 1);
            ow = iw; oh = ih;
            p = data16.data();
            for (int i = 0; i < ih; ++i) {
                signed char* row = out + size_t(i) * iw;
                for (int j = 0; j < iw; ++j) {
                    int x = (p[j] + iw_round) >> iw_shift;
                    if (x < -128) x = -128; else if (x > 127) x = 127;
                    row[j] = (signed char)x;
                }
                p += bw;
            }
            return;
        }
        iw_backward(data16.data(), iw, ih, bw, 32, sub);
        ow = (iw + sub - 1) / sub;
        oh = (ih + sub - 1) / sub;
        for (int i = 0; i < oh; ++i) {
            const short* rowp = data16.data() + size_t(i) * sub * bw;
            signed char* row = out + size_t(i) * ow;
            for (int j = 0; j < ow; ++j) {
                int x = (rowp[size_t(j) * sub] + iw_round) >> iw_shift;
                if (x < -128) x = -128; else if (x > 127) x = 127;
                row[j] = (signed char)x;
            }
        }
    }
};

struct IW44Decoder::Codec {
    static constexpr char ZERO = 1, ACTIVE = 2, NEW = 4, UNK = 8;

    Map& map;
    int curband = 0;
    int curbit = 1;
    int quant_hi[10];
    int quant_lo[16];
    char coeffstate[256];
    char bucketstate[16];
    uint8_t ctxStart[32] = {};
    uint8_t ctxBucket[10][8] = {};
    uint8_t ctxMant = 0;
    uint8_t ctxRoot = 0;

    explicit Codec(Map& m) : map(m) {
        int j;
        int i = 0;
        const int* q = iw_quant;
        for (j = 0; i < 4; ++j) quant_lo[i++] = *q++;
        for (j = 0; j < 4; ++j) quant_lo[i++] = *q;
        q += 1;
        for (j = 0; j < 4; ++j) quant_lo[i++] = *q;
        q += 1;
        for (j = 0; j < 4; ++j) quant_lo[i++] = *q;
        q += 1;
        quant_hi[0] = 0;
        for (j = 1; j < 10; ++j) quant_hi[j] = *q++;
        memset(coeffstate, 0, sizeof(coeffstate));
        memset(bucketstate, 0, sizeof(bucketstate));
    }

    // 该切片是否可跳过（并填充 ZERO 状态）
    int is_null_slice(int bit, int band) {
        (void)bit;
        if (band == 0) {
            int is_null = 1;
            for (int i = 0; i < 16; ++i) {
                int threshold = quant_lo[i];
                coeffstate[i] = ZERO;
                if (threshold > 0 && threshold < 0x8000) {
                    coeffstate[i] = UNK;
                    is_null = 0;
                }
            }
            return is_null;
        }
        int threshold = quant_hi[band];
        return !(threshold > 0 && threshold < 0x8000);
    }

    int code_slice(ZPDecoder& zp) {
        if (curbit < 0) return 0;
        if (!is_null_slice(curbit, curband)) {
            for (int blockno = 0; blockno < map.nb; ++blockno) {
                int fbucket = bandbuckets[curband].start;
                int nbucket = bandbuckets[curband].size;
                decode_buckets(zp, curband, map.blocks[blockno],
                               fbucket, nbucket);
            }
        }
        return finish_code_slice();
    }

    int finish_code_slice() {
        quant_hi[curband] = quant_hi[curband] >> 1;
        if (curband == 0)
            for (int i = 0; i < 16; ++i)
                quant_lo[i] = quant_lo[i] >> 1;
        if (++curband >= 10) {
            curband = 0;
            curbit += 1;
            if (quant_hi[9] == 0) {
                curbit = -1;
                return 0;
            }
        }
        return 1;
    }

    int decode_prepare(int fbucket, int nbucket, Map::Block& blk) {
        int bbstate = 0;
        char* cstate = coeffstate;
        if (fbucket) {
            for (int buckno = 0; buckno < nbucket; ++buckno, cstate += 16) {
                int bstatetmp = 0;
                const short* pcoeff = Map::cdata(blk, fbucket + buckno);
                if (!pcoeff) {
                    bstatetmp = UNK;
                } else {
                    for (int i = 0; i < 16; ++i) {
                        int cstatetmp = UNK;
                        if (pcoeff[i]) cstatetmp = ACTIVE;
                        cstate[i] = (char)cstatetmp;
                        bstatetmp |= cstatetmp;
                    }
                }
                bucketstate[buckno] = (char)bstatetmp;
                bbstate |= bstatetmp;
            }
        } else {
            // 波段 0：沿用上一切片的系数状态
            const short* pcoeff = Map::cdata(blk, 0);
            if (!pcoeff) {
                bbstate = UNK;
            } else {
                for (int i = 0; i < 16; ++i) {
                    int cstatetmp = cstate[i];
                    if (cstatetmp != ZERO) {
                        cstatetmp = UNK;
                        if (pcoeff[i]) cstatetmp = ACTIVE;
                    }
                    cstate[i] = (char)cstatetmp;
                    bbstate |= cstatetmp;
                }
            }
            bucketstate[0] = (char)bbstate;
        }
        return bbstate;
    }

    void decode_buckets(ZPDecoder& zp, int band, Map::Block& blk,
                        int fbucket, int nbucket) {
        int bbstate = decode_prepare(fbucket, nbucket, blk);
        // 根位
        if ((nbucket < 16) || (bbstate & ACTIVE)) {
            bbstate |= NEW;
        } else if (bbstate & UNK) {
            if (zp.decoder(ctxRoot)) bbstate |= NEW;
        }
        // 桶位
        if (bbstate & NEW) {
            for (int buckno = 0; buckno < nbucket; ++buckno) {
                if (bucketstate[buckno] & UNK) {
                    int ctx = 0;
                    if (band > 0) {
                        int k = (fbucket + buckno) << 2;
                        const short* b = Map::cdata(blk, k >> 4);
                        if (b) {
                            k = k & 0xf;
                            if (b[k]) ctx += 1;
                            if (b[k + 1]) ctx += 1;
                            if (b[k + 2]) ctx += 1;
                            if (ctx < 3 && b[k + 3]) ctx += 1;
                        }
                    }
                    if (bbstate & ACTIVE) ctx |= 4;
                    if (zp.decoder(ctxBucket[band][ctx]))
                        bucketstate[buckno] |= NEW;
                }
            }
        }
        // 新激活系数（含符号）
        if (bbstate & NEW) {
            int thres = quant_hi[band];
            char* cstate = coeffstate;
            for (int buckno = 0; buckno < nbucket; ++buckno, cstate += 16) {
                if (bucketstate[buckno] & NEW) {
                    int i;
                    short* pcoeff = const_cast<short*>(Map::cdata(blk, fbucket + buckno));
                    if (!pcoeff) {
                        pcoeff = Map::data(blk, fbucket + buckno, map);
                        if (fbucket == 0) {
                            for (i = 0; i < 16; ++i)
                                if (cstate[i] != ZERO) cstate[i] = UNK;
                        } else {
                            for (i = 0; i < 16; ++i) cstate[i] = UNK;
                        }
                    }
                    int gotcha = 0;
                    const int maxgotcha = 7;
                    for (i = 0; i < 16; ++i)
                        if (cstate[i] & UNK) gotcha += 1;
                    for (i = 0; i < 16; ++i) {
                        if (cstate[i] & UNK) {
                            if (band == 0) thres = quant_lo[i];
                            int ctx = (gotcha >= maxgotcha) ? maxgotcha : gotcha;
                            if (bucketstate[buckno] & ACTIVE) ctx |= 8;
                            if (zp.decoder(ctxStart[ctx])) {
                                cstate[i] |= NEW;
                                int halfthres = thres >> 1;
                                int coeff = thres + halfthres - (halfthres >> 2);
                                if (zp.iwdecoder())
                                    pcoeff[i] = short(-coeff);
                                else
                                    pcoeff[i] = short(coeff);
                            }
                            if (cstate[i] & NEW)
                                gotcha = 0;
                            else if (gotcha > 0)
                                gotcha -= 1;
                        }
                    }
                }
            }
        }
        // 尾数精化
        if (bbstate & ACTIVE) {
            int thres = quant_hi[band];
            char* cstate = coeffstate;
            for (int buckno = 0; buckno < nbucket; ++buckno, cstate += 16) {
                if (bucketstate[buckno] & ACTIVE) {
                    short* pcoeff = const_cast<short*>(Map::cdata(blk, fbucket + buckno));
                    for (int i = 0; i < 16; ++i) {
                        if (cstate[i] & ACTIVE) {
                            int coeff = pcoeff[i];
                            if (coeff < 0) coeff = -coeff;
                            if (band == 0) thres = quant_lo[i];
                            if (coeff <= 3 * thres) {
                                coeff = coeff + (thres >> 2);
                                if (zp.decoder(ctxMant))
                                    coeff = coeff + (thres >> 1);
                                else
                                    coeff = coeff - thres + (thres >> 1);
                            } else {
                                if (zp.iwdecoder())
                                    coeff = coeff + (thres >> 1);
                                else
                                    coeff = coeff - thres + (thres >> 1);
                            }
                            if (pcoeff[i] > 0)
                                pcoeff[i] = short(coeff);
                            else
                                pcoeff[i] = short(-coeff);
                        }
                    }
                }
            }
        }
    }
};

// ==================== IW44Decoder 实现 ====================

IW44Decoder::IW44Decoder(bool color) : color_(color) {}

IW44Decoder::~IW44Decoder() {
    delete ymap_;
    delete cbmap_;
    delete crmap_;
    delete ycodec_;
    delete cbcodec_;
    delete crcodec_;
}

static inline uint32_t iw_be(const uint8_t* p, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; ++i) v = (v << 8) | p[i];
    return v;
}

void IW44Decoder::decode_chunk(const uint8_t* d, size_t n, int max_slices) {
    size_t pos = 0;
    if (n < 2) throw DjVuCodecError{ "IW44: chunk too small" };
    unsigned serial = d[pos++];
    unsigned slices = d[pos++];
    if (serial != unsigned(cserial_))
        throw DjVuCodecError{ "IW44: wrong serial" };
    int nslices = cslice_ + int(slices);
    // 渐进预览：只解前若干片，render() 会从已解的低频系数重建结构正确的低清图。
    if (max_slices >= 0 && nslices > max_slices) nslices = max_slices;
    if (cserial_ == 0) {
        if (n < pos + 6) throw DjVuCodecError{ "IW44: truncated header" };
        unsigned major = d[pos++];
        unsigned minor = d[pos++];
        if ((major & 0x7f) != IWCODEC_MAJOR_)
            throw DjVuCodecError{ "IW44: incompatible codec version" };
        if (minor > IWCODEC_MINOR_)
            throw DjVuCodecError{ "IW44: newer codec version" };
        unsigned xhi = d[pos++], xlo = d[pos++];
        unsigned yhi = d[pos++], ylo = d[pos++];
        unsigned crcbdelay_raw = 0;
        if (minor >= 2) {
            if (n < pos + 1) throw DjVuCodecError{ "IW44: truncated header" };
            crcbdelay_raw = d[pos++];
        }
        int w = int((xhi << 8) | xlo);
        int h = int((yhi << 8) | ylo);
        crcb_delay_ = 0;
        crcb_half_ = 0;
        if (minor >= 2) crcb_delay_ = int(crcbdelay_raw & 0x7f);
        if (minor >= 2) crcb_half_ = (crcbdelay_raw & 0x80) ? 0 : 1;
        bool gray = (major & 0x80) != 0;
        if (gray) crcb_delay_ = -1;
        if (!color_ && !gray)
            throw DjVuCodecError{ "IW44: color data in gray codec" };
        ymap_ = new Map(w, h);
        ycodec_ = new Codec(*ymap_);
        if (color_ && crcb_delay_ >= 0) {
            cbmap_ = new Map(w, h);
            crmap_ = new Map(w, h);
            cbcodec_ = new Codec(*cbmap_);
            crcodec_ = new Codec(*crmap_);
        }
    }
    if (!ymap_ || !ycodec_) throw DjVuCodecError{ "IW44: no image" };
    ZPDecoder zp(d + pos, n - pos);
    int flag = 1;
    while (flag && cslice_ < nslices) {
        flag = ycodec_->code_slice(zp);
        if (crcodec_ && cbcodec_ && crcb_delay_ <= cslice_) {
            flag |= cbcodec_->code_slice(zp);
            flag |= crcodec_->code_slice(zp);
        }
        cslice_ += 1;
    }
    cserial_ += 1;
}

void IW44Decoder::render(std::vector<uint8_t>& rgb, int& w, int& h, int subsample) const {
    if (!ymap_) throw DjVuCodecError{ "IW44: nothing decoded" };
    if (djv_debug_enabled()) {
        std::fprintf(stderr, "[IW44] render y=%dx%d cb=%dx%d cr=%dx%d half=%d delay=%d sub=%d\n",
                     ymap_->iw, ymap_->ih,
                     cbmap_ ? cbmap_->iw : 0, cbmap_ ? cbmap_->ih : 0,
                     crmap_ ? crmap_->iw : 0, crmap_ ? crmap_->ih : 0,
                     crcb_half_, crcb_delay_, subsample);
    }
    int sub = subsample < 1 ? 1 : subsample;
    int s = 1;
    while (s * 2 <= sub && s < 32) s <<= 1;
    sub = s;
    const int yw = ymap_->iw, yh = ymap_->ih;
    const bool color = cbmap_ && crmap_ && crcb_delay_ >= 0;
    const bool chroma_same = color && cbmap_->iw == yw && cbmap_->ih == yh;
    // 单分辨率 + 全尺寸色度：走旧的交错写出快路径（少一遍缓冲/拷贝）。
    if (sub == 1 && (!color || chroma_same)) {
        w = yw;
        h = yh;
        rgb.assign(size_t(w) * h * 3, 0);
        signed char* ptr = (signed char*)rgb.data();
        const int rowsize = w * 3;
        ymap_->image(ptr, rowsize, 3);
        if (color) {
            cbmap_->image(ptr + 1, rowsize, 3);
            crmap_->image(ptr + 2, rowsize, 3);
            iw_ycc_to_rgb(rgb.data(), w, h, rowsize);
        } else {
            for (size_t i = 0; i < rgb.size(); i += 3) {
                int v = 127 - int(((signed char*)rgb.data())[i]);
                if (v < 0) v = 0;
                if (v > 255) v = 255;
                rgb[i] = rgb[i + 1] = rgb[i + 2] = uint8_t(v);
            }
        }
        return;
    }
    w = (yw + sub - 1) / sub;
    h = (yh + sub - 1) / sub;
    std::vector<signed char> ybuf(size_t(w) * h);
    ymap_->image_scaled(ybuf.data(), w, h, sub);

    if (color) {
        int cw = 0, ch = 0;
        std::vector<signed char> cbbuf, crbuf;
        cbmap_->image_scaled((cbbuf.resize(size_t((cbmap_->iw + sub - 1) / sub) *
                                           ((cbmap_->ih + sub - 1) / sub)),
                              cbbuf.data()), cw, ch, sub);
        crmap_->image_scaled((crbuf.resize(size_t((crmap_->iw + sub - 1) / sub) *
                                           ((crmap_->ih + sub - 1) / sub)),
                              crbuf.data()), cw, ch, sub);
        rgb.assign(size_t(w) * h * 3, 0);
        for (int i = 0; i < h; ++i) {
            const int cy = ch > 0 ? (std::min)(ch - 1, int(int64_t(i) * ch / h)) : 0;
            for (int j = 0; j < w; ++j) {
                const int cx = cw > 0 ? (std::min)(cw - 1, int(int64_t(j) * cw / w)) : 0;
                const int yv = ybuf[size_t(i) * w + j];
                const int b = cw > 0 ? int(cbbuf[size_t(cy) * cw + cx]) : 0;
                const int r = cw > 0 ? int(crbuf[size_t(cy) * cw + cx]) : 0;
                const int t1 = b >> 2;
                const int t2 = r + (r >> 1);
                const int t3 = yv + 128 - t1;
                uint8_t* q = rgb.data() + (size_t(i) * w + j) * 3;
                q[0] = uint8_t(std::min(255, std::max(0, yv + 128 + t2)));
                q[1] = uint8_t(std::min(255, std::max(0, t3 - (t2 >> 1))));
                q[2] = uint8_t(std::min(255, std::max(0, t3 + (b << 1))));
            }
        }
    } else {
        // 灰度：v = 127 - y
        rgb.assign(size_t(w) * h * 3, 0);
        for (size_t i = 0; i < size_t(w) * h; ++i) {
            int v = 127 - int(ybuf[i]);
            if (v < 0) v = 0;
            if (v > 255) v = 255;
            uint8_t* q = rgb.data() + i * 3;
            q[0] = q[1] = q[2] = uint8_t(v);
        }
    }
}

void IW44Decoder::source_size(int& w, int& h) const {
    if (!ymap_) { w = h = 0; return; }
    w = ymap_->iw;
    h = ymap_->ih;
}

// ==================== 页面多层合成 ====================

namespace {

// 最近邻取像素（3 字节 RGB 缓冲，行 0 = 底；按输出尺寸比例映射）
inline void fetch_rgb2(const std::vector<uint8_t>& pm, int pw, int ph,
                       int x, int ybot, int out_w, int out_h, uint8_t out[3]) {
    int fx = int(int64_t(x) * pw / out_w);
    int fy = int(int64_t(ybot) * ph / out_h);
    if (fx < 0) fx = 0; if (fx >= pw) fx = pw - 1;
    if (fy < 0) fy = 0; if (fy >= ph) fy = ph - 1;
    const uint8_t* src = &pm[(size_t(fy) * pw + fx) * 3];
    out[0] = src[0]; out[1] = src[1]; out[2] = src[2];
}

// 盒式最大值缩放二值位图（缩小时保留细笔画，放大时为最近邻）
static Bits scale_bits(const Bits& src, int dw, int dh) {
    Bits dst;
    dst.init(dh, dw, 0);
    for (int dy = 0; dy < dh; ++dy) {
        int sy0 = (int)((int64_t)dy * src.h / dh);
        int sy1 = (int)((int64_t)(dy + 1) * src.h / dh);
        if (sy1 <= sy0) sy1 = sy0 + 1;
        if (sy1 > src.h) sy1 = src.h;
        for (int dx = 0; dx < dw; ++dx) {
            int sx0 = (int)((int64_t)dx * src.w / dw);
            int sx1 = (int)((int64_t)(dx + 1) * src.w / dw);
            if (sx1 <= sx0) sx1 = sx0 + 1;
            if (sx1 > src.w) sx1 = src.w;
            uint8_t v = 0;
            for (int sy = sy0; sy < sy1 && !v; ++sy) {
                const uint8_t* srow = src.row(sy);
                for (int sx = sx0; sx < sx1 && !v; ++sx)
                    if (srow[sx]) v = 1;
            }
            dst.row(dy)[dx] = v;
        }
    }
    return dst;
}

} // namespace

std::vector<uint8_t> compose_page(const PageLayers& layers) {
    const int w = layers.width;
    const int h = layers.height;
    if (w <= 0 || h <= 0 || w > DJVU_CODEC_MAX_DIM || h > DJVU_CODEC_MAX_DIM ||
        size_t(w) * h > DJVU_CODEC_MAX_OUTPUT / 4)
        throw DjVuCodecError{ "compose: bad page size" };

    // ---- JB2 内容视图：原生尺寸与目标不一致时按比例缩放形状与位置 ----
    // （高分辨率页降采样渲染时保持掩码/调色索引对齐，避免大尺寸中间缓冲）
    const JB2Content* jb_active = layers.jb2;
    JB2Content jb_scaled;
    if (layers.jb2 && !layers.jb2->blits.empty() &&
        layers.jb2->width > 0 && layers.jb2->height > 0 &&
        (layers.jb2->width != w || layers.jb2->height != h)) {
        try {
            jb_scaled.shapes = layers.jb2->shapes;   // shared_ptr 拷贝，仅替换需缩放者
            jb_scaled.boxes = layers.jb2->boxes;
            jb_scaled.width = w;
            jb_scaled.height = h;
            // 仅缩放 blit 实际引用的形状：共享字典可能有数万形状，整表缩放会
            // 把一次页面合成拖到数百 ms（实测 Modern Compiler 205ms → 个位数）。
            std::vector<char> used(layers.jb2->shapes.size(), 0);
            for (const JB2Blit& bl : layers.jb2->blits)
                if (bl.shapeno < used.size()) used[bl.shapeno] = 1;
            for (size_t i = 0; i < layers.jb2->shapes.size(); ++i) {
                if (!used[i] || !layers.jb2->shapes[i]) continue;
                const Bits& sb = *layers.jb2->shapes[i];
                if (sb.w <= 0 || sb.h <= 0) continue;
                int dw = std::max(1, (int)((int64_t)sb.w * w / layers.jb2->width));
                int dh = std::max(1, (int)((int64_t)sb.h * h / layers.jb2->height));
                if (dw != sb.w || dh != sb.h)
                    jb_scaled.shapes[i] = std::make_shared<Bits>(scale_bits(sb, dw, dh));
            }
            jb_scaled.blits.reserve(layers.jb2->blits.size());
            for (const JB2Blit& bl : layers.jb2->blits) {
                JB2Blit b2 = bl;
                b2.left = (int)((int64_t)bl.left * w / layers.jb2->width);
                b2.bottom = (int)((int64_t)bl.bottom * h / layers.jb2->height);
                jb_scaled.blits.push_back(b2);
            }
            jb_active = &jb_scaled;
        } catch (...) {
            jb_active = layers.jb2;
        }
    }

    // 构建二值掩码（行 0 = 底）
    std::vector<uint8_t> mask;
    bool has_mask = false;
    if (jb_active && !jb_active->blits.empty() &&
        jb_active->width == w && jb_active->height == h) {
        mask.assign(size_t(w) * h, 0);
        const JB2Content& jb = *jb_active;
        for (const JB2Blit& bl : jb.blits) {
            if (bl.shapeno >= jb.shapes.size()) continue;
            const Bits& sb = *jb.shapes[bl.shapeno];
            if (sb.w <= 0 || sb.h <= 0) continue;
            for (int sr = 0; sr < sb.h; ++sr) {
                int dy = bl.bottom + sr;
                if (dy < 0 || dy >= h) continue;
                const uint8_t* srow = sb.row(sr);
                uint8_t* drow = mask.data() + size_t(dy) * w;
                int x0 = std::max(0, -bl.left);
                int x1 = std::min(sb.w, w - bl.left);
                for (int sc = x0; sc < x1; ++sc)
                    if (srow[sc]) drow[bl.left + sc] += 1;
            }
        }
        has_mask = true;
    } else if (layers.mmr_mask && !layers.mmr_mask->empty()) {
        mask = *layers.mmr_mask;
        has_mask = true;
    }

    const bool two_layer = has_mask && !layers.palette.empty() &&
                           layers.jb2 && !layers.jb2->blits.empty() &&
                           layers.colordata.size() == layers.jb2->blits.size();
    const bool three_layer = has_mask && !layers.fg.empty();

    // 每像素调色板索引（二层模型，后绘制者覆盖）
    std::vector<int> colidx;
    if (two_layer) {
        colidx.assign(size_t(w) * h, -1);
        const JB2Content& jb = *jb_active;
        for (size_t bi = 0; bi < jb.blits.size(); ++bi) {
            const JB2Blit& bl = jb.blits[bi];
            int ci = layers.colordata[bi];
            if (bl.shapeno >= jb.shapes.size()) continue;
            const Bits& sb = *jb.shapes[bl.shapeno];
            for (int sr = 0; sr < sb.h; ++sr) {
                int dy = bl.bottom + sr;
                if (dy < 0 || dy >= h) continue;
                const uint8_t* srow = sb.row(sr);
                int* crow = colidx.data() + size_t(dy) * w;
                int x0 = std::max(0, -bl.left);
                int x1 = std::min(sb.w, w - bl.left);
                for (int sc = x0; sc < x1; ++sc)
                    if (srow[sc]) crow[bl.left + sc] = ci;
            }
        }
    }

    // 输出 RGBA（行 0 = 顶）
    // 预计算 x→源列映射与行指针：最近邻缩放不再逐像素做 64 位除法。
    std::vector<int> bg_xmap, fg_xmap;
    if (!layers.bg.empty() && layers.bg_w > 0) {
        bg_xmap.resize(static_cast<size_t>(w));
        for (int x = 0; x < w; ++x) {
            int fx = int(int64_t(x) * layers.bg_w / w);
            bg_xmap[static_cast<size_t>(x)] = std::clamp(fx, 0, layers.bg_w - 1);
        }
    }
    if (!layers.fg.empty() && layers.fg_w > 0) {
        fg_xmap.resize(static_cast<size_t>(w));
        for (int x = 0; x < w; ++x) {
            int fx = int(int64_t(x) * layers.fg_w / w);
            fg_xmap[static_cast<size_t>(x)] = std::clamp(fx, 0, layers.fg_w - 1);
        }
    }
    std::vector<uint8_t> out(size_t(w) * h * 4, 0);
    for (int ytop = 0; ytop < h; ++ytop) {
        int ybot = h - 1 - ytop;
        uint8_t* dst = out.data() + size_t(ytop) * w * 4;
        const uint8_t* maskrow = has_mask ? mask.data() + size_t(ybot) * w : nullptr;
        const int* crow = two_layer ? colidx.data() + size_t(ybot) * w : nullptr;
        const uint8_t* bgrow = nullptr;
        if (!layers.bg.empty() && layers.bg_h > 0) {
            const int fy = std::clamp(int(int64_t(ybot) * layers.bg_h / h), 0, layers.bg_h - 1);
            bgrow = layers.bg.data() + size_t(fy) * layers.bg_w * 3;
        }
        const uint8_t* fgrow = nullptr;
        if (!layers.fg.empty() && layers.fg_h > 0) {
            const int fy = std::clamp(int(int64_t(ybot) * layers.fg_h / h), 0, layers.fg_h - 1);
            fgrow = layers.fg.data() + size_t(fy) * layers.fg_w * 3;
        }
        for (int x = 0; x < w; ++x) {
            uint8_t r, g, b;
            const bool ink = maskrow && maskrow[x] != 0;
            if (ink && two_layer) {
                const int ci = crow[x];
                if (ci >= 0 && size_t(ci) * 3 + 2 < layers.palette.size()) {
                    r = layers.palette[size_t(ci) * 3];
                    g = layers.palette[size_t(ci) * 3 + 1];
                    b = layers.palette[size_t(ci) * 3 + 2];
                } else {
                    r = g = b = 0;   // 无色墨迹 → 黑
                }
            } else if (ink && three_layer && fgrow) {
                const uint8_t* p = fgrow + size_t(fg_xmap[size_t(x)]) * 3;
                r = p[0]; g = p[1]; b = p[2];
            } else if (ink) {
                r = g = b = 0;       // 仅掩码 → 黑墨
            } else if (bgrow) {
                const uint8_t* p = bgrow + size_t(bg_xmap[size_t(x)]) * 3;
                r = p[0]; g = p[1]; b = p[2];
            } else {
                r = g = b = 255;     // 白底
            }
            dst[x * 4] = r;
            dst[x * 4 + 1] = g;
            dst[x * 4 + 2] = b;
            dst[x * 4 + 3] = 255;
        }
    }
    return out;
}

// ==================== RGBA → PNG ====================

std::vector<uint8_t> rgba_to_png(const std::vector<uint8_t>& rgba,
                                 int w, int h, int max_dim) {
    int dw = w, dh = h;
    int k = 1;
    if (max_dim > 0) {
        while (((w + k - 1) / k > max_dim || (h + k - 1) / k > max_dim) && k < 16)
            ++k;
    }
    dw = (w + k - 1) / k;
    dh = (h + k - 1) / k;
    std::vector<uint8_t> buf;
    if (k > 1) {
        // 整数倍盒式降采样（边缘钳位）
        buf.resize(size_t(dw) * dh * 4);
        for (int dy = 0; dy < dh; ++dy) {
            for (int dx = 0; dx < dw; ++dx) {
                unsigned sr = 0, sg = 0, sb = 0;
                int n = 0;
                int y0 = dy * k, x0 = dx * k;
                int y1 = std::min(y0 + k, h), x1 = std::min(x0 + k, w);
                for (int y = y0; y < y1; ++y) {
                    const uint8_t* srow = rgba.data() + size_t(y) * w * 4;
                    for (int x = x0; x < x1; ++x) {
                        sr += srow[x * 4];
                        sg += srow[x * 4 + 1];
                        sb += srow[x * 4 + 2];
                        ++n;
                    }
                }
                uint8_t* d = buf.data() + (size_t(dy) * dw + dx) * 4;
                d[0] = uint8_t(sr / n);
                d[1] = uint8_t(sg / n);
                d[2] = uint8_t(sb / n);
                d[3] = 255;
            }
        }
    } else {
        buf = rgba;
    }

    // 压缩级别 1（1 次字典探测）：PNG 无损，质量不变；实测 1350×2025 页编码
    // 由约 490ms 降至约 140ms，是页面出图的最大单项收益。级别 0（纯 Huffman）
    // 反而因输出膨胀拖慢整链，故取 1。
    size_t png_len = 0;
    void* png_data = tdefl_write_image_to_png_file_in_memory_ex(
        buf.data(), dw, dh, 4, &png_len, 1, 0);
    if (!png_data) throw DjVuCodecError{ "PNG encode failed" };
    std::vector<uint8_t> outv((uint8_t*)png_data, (uint8_t*)png_data + png_len);
    mz_free(png_data);
    return outv;
}

// ==================== JPEG（BGjp/FGjp） ====================

std::vector<uint8_t> jpeg_decode_rgb(const uint8_t* data, size_t len,
                                     int& w, int& h) {
    int comp = 0;
    stbi_uc* pix = stbi_load_from_memory(data, int(len), &w, &h, &comp, 3);
    if (!pix) throw DjVuCodecError{ "JPEG decode failed" };
    // stb 输出为顶行在前的 RGB，翻转为内部约定的底行在前
    std::vector<uint8_t> out(size_t(w) * h * 3);
    for (int y = 0; y < h; ++y) {
        const uint8_t* src = pix + size_t(y) * w * 3;
        uint8_t* dst = out.data() + size_t(h - 1 - y) * w * 3;
        memcpy(dst, src, size_t(w) * 3);
    }
    stbi_image_free(pix);
    return out;
}

} // namespace djc
