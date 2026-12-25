#ifndef DJVU_CODEC_H
#define DJVU_CODEC_H

// DjVu 图像解码器（自实现，无第三方 DjVu 库依赖）：
// - ZP    ：ZP-Coder 自适应算术解码器（JB2/IW44/BZZ 的底层熵编码）
// - BZZ   ：块排序字节流解码（FGbz 调色板、DIRM、NAVM 使用）
// - JB2   ：二值图像解码（Sjbz 页面掩码 / Djbz 共享形状字典）
// - MMR   ：CCITT G4 传真解码（Smmr 页面掩码）
// - IW44  ：小波解码（BG44/FG44/PM44/BM44 背景/前景层）
// - 合成  ：按 DjVu 多层模型合成页面 RGBA，并输出 PNG
//
// 行序约定：内部所有位图/像素缓冲均为"自底向上"（row 0 = 图像最底行），
// 与 DjVu 参考实现（GBitmap/GPixmap）一致；PNG 输出前统一翻转。
//
// 所有解码过程带边界与资源上限保护，畸形数据抛出 DjVuCodecError。

#include <cstdint>
#include <cstddef>
#include <vector>
#include <memory>
#include <stdexcept>
namespace djc {

// 解码失败（数据损坏 / 超限）

struct DjVuCodecError : std::runtime_error {
    explicit DjVuCodecError(const char* m) : std::runtime_error(m) {}
};

// DJVU_DEBUG 环境变量调试开关（定义于 DjVuCodec.cpp）
bool djv_debug_enabled();

// 解码次数计数（缓存命中判据用）：进程级单调递增，jb2/mask 各一个。
// 只被 jb2_decode_image（Sjbz 页面掩码）与 mmr_decode（Smmr 掩码）递增，
// 共享字典 jb2_decode_dict 不计入——它不是"这一页的掩码解码"。
struct DecodeCounts {
    unsigned long long jb2 = 0;
    unsigned long long mmr = 0;
};
DecodeCounts decode_counts();
void decode_counts_reset();

// 资源上限
constexpr size_t DJVU_CODEC_MAX_BLOCK = 4096ull * 1024;       // BZZ 单块上限（与参考 MAXBLOCK 一致）
constexpr size_t DJVU_CODEC_MAX_OUTPUT = 64ull * 1024 * 1024; // 解码输出总上限
constexpr int DJVU_CODEC_MAX_DIM = 32768;                     // 图像最大边长

// ---------------- 位图 ----------------
// 二值/灰度位图，带零值边框（JB2 上下文模板需要读越界像素）。
// 行序：row 0 = 底行（与参考实现 GBitmap 一致）；row(-border)..row(h+border-1) 可安全访问。
struct Bits {
    int w = 0, h = 0, border = 0;
    std::vector<uint8_t> px;   // (h+2*border) 行 × (w+2*border) 列

    void init(int rows, int cols, int aborder) {
        // P3-e（审阅第 3 轮）：守卫必须按真实分配量（含 border）算，否则
        // ensure_border(need) 传大 border 时可触发 GB 级分配（need≈16k 时）。
        const size_t alloc_bytes =
            static_cast<size_t>(rows + 2 * static_cast<size_t>(aborder)) *
            static_cast<size_t>(cols + 2 * static_cast<size_t>(aborder));
        if (rows < 0 || cols < 0 || aborder < 0 ||
            rows > DJVU_CODEC_MAX_DIM || cols > DJVU_CODEC_MAX_DIM ||
            aborder > DJVU_CODEC_MAX_DIM ||
            alloc_bytes > 64ull * 1024 * 1024)
            throw DjVuCodecError{ "djvu: bitmap size out of range" };
        w = cols; h = rows; border = aborder;
        px.assign(size_t(h + 2 * border) * size_t(w + 2 * border), 0);
    }
    // 扩大边框（保留内容，新区域零填充；语义同 GBitmap::minborder）
    void ensure_border(int minimum) {
        if (minimum <= border) return;
        Bits nbits;
        nbits.init(h, w, minimum);
        int ob = border, nb = minimum;
        for (int r = -ob; r < h + ob; ++r) {
            const uint8_t* srcrow = px.data() + size_t(r + ob) * size_t(w + 2 * ob) + ob;
            uint8_t* dstrow = nbits.px.data() + size_t(r + nb) * size_t(w + 2 * nb) + nb;
            for (int c = -ob; c < w + ob; ++c) dstrow[c] = srcrow[c];
        }
        border = nb;
        px = std::move(nbits.px);
    }
    // r 允许越界至 [-border, h+border)，越界列由边框零值承担；
    // 行越界超出边框时回退到零行（防御畸形交叉编码坐标）。
    uint8_t* row(int r) {
        if (r < -border || r >= h + border) return zerorow_mid();
        return px.data() + size_t(r + border) * size_t(w + 2 * border) + border;
    }
    const uint8_t* row(int r) const {
        if (r < -border || r >= h + border) return zerorow_mid();
        return px.data() + size_t(r + border) * size_t(w + 2 * border) + border;
    }
    // P3-f（审阅第 3 轮）：列索引可到 DJVU_CODEC_MAX_DIM(32768)，256 字节的兜底
    // 会被 [col+2] 越过。用与 DjvuCodec.cpp:zero_row_mid() 同规格的中置大缓冲。
    static uint8_t* zerorow_mid() {
        static uint8_t z[256 * 1024] = { 0 };
        return z + 128 * 1024;
    }
    static uint8_t* zerorow() { return zerorow_mid(); }
};

// ---------------- JB2 数据结构 ----------------
struct JB2Blit {
    int left = 0, bottom = 0;
    unsigned shapeno = 0;
};
// 形状包围盒（行索引自底向上：bottom 为最低含墨行索引，top 为最高）
struct JB2LibRect {
    int top = 0, left = 0, right = 0, bottom = 0;
};
// 解码产物（Djbz 字典或 Sjbz 页面共用）
struct JB2Content {
    std::vector<std::shared_ptr<Bits>> shapes;  // 含继承字典展开后的全部形状
    std::vector<JB2LibRect> boxes;              // 每个形状的包围盒（与 shapes 对齐）
    int width = 0, height = 0;                  // 仅页面有效（字典为 0）
    std::vector<JB2Blit> blits;
    size_t shape_count() const { return shapes.size(); }
};

// ---------------- 解码器入口 ----------------

// 解码 Djbz 共享形状字典
void jb2_decode_dict(const uint8_t* data, size_t len, JB2Content& dict);

// 解码 Sjbz 页面二值层。shared_dict 可为空；old_bug 对应 INFO 版本 <=18。
void jb2_decode_image(const uint8_t* data, size_t len, JB2Content& img,
                      const JB2Content* shared_dict, bool old_bug);

// 解码 Smmr（G4）页面掩码：输出 mask（w*h，0/1，行0=底行）
void mmr_decode(const uint8_t* data, size_t len,
                int& w, int& h, std::vector<uint8_t>& mask);

// 解码 BZZ 块排序流（如 FGbz 的 colordata）。返回解压后的完整字节。
std::vector<uint8_t> bzz_decode(const uint8_t* data, size_t len);

// 解码 JPEG（BGjp/FGjp）：返回 RGB 3字节/像素，行0=底行（已翻转）
std::vector<uint8_t> jpeg_decode_rgb(const uint8_t* data, size_t len,
                                     int& w, int& h);

// ---------------- IW44 小波 ----------------
class IW44Decoder {
public:
    // color=true: IWPixmap(YCbCr 三分量)；false: IWBitmap(灰度)
    explicit IW44Decoder(bool color);
    ~IW44Decoder();
    IW44Decoder(const IW44Decoder&) = delete;
    IW44Decoder& operator=(const IW44Decoder&) = delete;

    // 顺序调用（首个 chunk 建立图像，后续为渐进精化）。
    // max_slices >= 0 时，累计解码片数不超过该值——用于先出低清预览，
    // 余片在补全时由全新解码器一次解完（避免持有 ZP 跨调用状态）。
    void decode_chunk(const uint8_t* data, size_t len, int max_slices = -1);

    // 重建整幅：rgb 为 3 字节/像素，行0=底行；灰度时三通道相同。
    // subsample>1 时按 DjVuLibre 多分辨率口径只重建到 1/subsample 分辨率
    //（小波反变换提前结束 + 隔点采样），w/h 返回实际输出尺寸。
    // 色度平面尺寸小于亮度（crcb_half）时按最近邻上采样对齐。
    void render(std::vector<uint8_t>& rgb, int& w, int& h, int subsample = 1) const;
    // 原始（full）平面尺寸；未解码时返回 0。
    void source_size(int& w, int& h) const;

    bool valid() const { return ymap_ != nullptr; }
private:
    struct Map;
    struct Codec;
    bool color_ = true;
    Map* ymap_ = nullptr;
    Map* cbmap_ = nullptr;
    Map* crmap_ = nullptr;
    Codec* ycodec_ = nullptr;
    Codec* cbcodec_ = nullptr;
    Codec* crcodec_ = nullptr;
    int cslice_ = 0, cserial_ = 0;
    int crcb_delay_ = 10, crcb_half_ = 0;
};

// ---------------- 页面合成 ----------------

// 页面图层输入（所有像素缓冲行0=底行）
struct PageLayers {
    int width = 0, height = 0;
    // 背景（BG44/BGjp），RGB 3字节/像素；空 = 无背景
    std::vector<uint8_t> bg; int bg_w = 0, bg_h = 0;
    // 前景（FG44/FGjp），RGB 3字节/像素；与 mask 配合做三层合成
    std::vector<uint8_t> fg; int fg_w = 0, fg_h = 0;
    // 调色板前景（FGbz 二层模型）：palette 3字节×N，colordata 与 blits 对齐
    std::vector<uint8_t> palette;
    std::vector<int> colordata;
    // 二值层：jb2 与 mmr_mask 二选一
    const JB2Content* jb2 = nullptr;
    const std::vector<uint8_t>* mmr_mask = nullptr; // w*h
    bool has_mask = false;
};

// 合成页面：返回 RGBA（4字节/像素，行0=顶行，可直接送 PNG 编码）
std::vector<uint8_t> compose_page(const PageLayers& layers);

// RGBA → PNG。超过 max_dim 的边按整数倍盒式降采样。
std::vector<uint8_t> rgba_to_png(const std::vector<uint8_t>& rgba,
                                 int w, int h, int max_dim);

} // namespace djc

#endif // DJVU_CODEC_H
