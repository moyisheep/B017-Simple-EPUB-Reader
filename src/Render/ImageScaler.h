#ifndef IMAGE_SCALER_H
#define IMAGE_SCALER_H

#include <cstddef>
#include <cstdint>

// ==================== 图像缩放漏斗（render 层唯一实现） ====================
//
// 全仓所有「位图缩放绘制」都应经这里：页位图（PDF/DjVu/CBZ）、EPUB/MOBI 内嵌图、
// 背景图、双页槽位、缩略图、overlay 标记。纯像素运算，不依赖 SDL / wx / litehtml，
// 可直接单测。
//
// 约定（与既有调用点一致，别改）：
//   * Surface::stride 是字节数；源端沿用「width == stride / 4」的既有约定，
//     width 传 0 时按 stride / 4 推断。
//   * dst_rect 必须是整数设备像素（调用方用 lround），这样 r ≈ 1 时退化为逐行拷贝，
//     1:1 页面不会因为多一次插值而变慢/变糊。
//   * 带 alpha 的源在求平均前先预乘 rgb（straight alpha 入口、straight alpha 出口），
//     否则半透明边缘出灰边。
//   * 采样点越界一律 clamp（不是 wrap）。
//
// 采样器选择属于「策略」，不属于「像素运算」：调用方先用 pick_sampler(ratio, context)
// 解析出具体采样器，再传给 blit_scaled；blit_scaled 不接受 Sampler::Auto。

namespace render {

enum class Sampler { Auto, Nearest, Bilinear, Box, Mipmap };

// 上下文决定 Auto 的阈值表：同一个 ratio 在「线稿」与「照片」下的最优解不同。
enum class ScaleContext {
    PageBitmap,     // PDF/DjVu/CBZ/CBR 页位图（字形/线稿，缩放最敏感）
    InlinePhoto,    // EPUB/MOBI 内嵌照片、插图
    InlineLineArt,  // 内嵌线条画/图标/公式图
    Background,     // 宿主背景图（大面积，成本敏感）
    SpreadSlot,     // 双页槽位（页位图的另一条几何来源）
    Thumbnail,      // 目录/封面缩略图（ratio 很小，质量优先）
    Marker,         // overlay 小图（几乎 1:1）
};

struct Surface {
    std::uint8_t* data = nullptr;
    int width = 0;                 // 0 表示按 stride / 4 推断
    int height = 0;
    std::size_t stride = 0;        // 字节
};

struct RectI {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
};

struct RectF {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
};

// 纯函数：ratio = 源宽 / 目标宽（>1 缩小，<1 放大）。ratio <= 0 或无效应返回 Nearest。
// sampler 的期望表见 handoffs/SIMP-14/image-scaler-general-plan.md §3，改动阈值必须改测试。
Sampler pick_sampler(float ratio, ScaleContext context);

// 把 sampler=Auto 的请求按上下文解析成具体采样器（Auto 以外的值原样返回）。
Sampler resolve_sampler(Sampler requested, float ratio, ScaleContext context);

// 夜间图片调暗：把采样得到的 RGB 按 gain/255 线性压暗（gain=255 = 原样，黑场恒为 0）。
// 线程内生效：调用方在进入本漏斗前设置、离开时用 DimScope 还原，避免跨线程串味。
// 只压暗 RGB、不动 alpha，也不额外拷一份位图——调暗发生在同一次采样遍历里。
void set_dim_gain(int gain);
int dim_gain();
struct DimScope {
    int prev;
    explicit DimScope(int gain) : prev(dim_gain()) { set_dim_gain(gain); }
    ~DimScope() { set_dim_gain(prev); }
    DimScope(const DimScope&) = delete;
    DimScope& operator=(const DimScope&) = delete;
};

// 唯一漏斗。返回 false 表示参数非法或目标区域为空（调用方沿用「跳过」语义）。
// src_rect 只允许「整图」或「整图内矩形」，不支持旋转/镜像。
bool blit_scaled(const Surface& dst, const RectI& dst_rect,
                 const Surface& src, const RectF& src_rect,
                 Sampler sampler, int opacity);

} // namespace render

#endif // IMAGE_SCALER_H
