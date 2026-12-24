// ============================================================
// RenderInterfaces.h —— 渲染抽象层接口（E6 / 迁移步骤 2-3）
//
// 设计要点（docs/render-split-plan.md + docs/cross-platform-plan.md）：
//   1. 度量与绘制分离：IMetrics 是布局正确性的唯一来源，屏幕渲染与离屏导出
//      必须共享同一实例，否则导出图与屏幕渲染不一致。
//   2. 接口允许使用 litehtml 数据类型（web_color/borders/position 等）——
//      litehtml 是布局引擎 ABI，不是平台依赖。
//   3. 实现按"搬移不改语义"原则填入后端；接口注释标注了旧实现来源。
//   4. 字体句柄（FontHandle）由 IMetrics 分配/解释，IRenderTarget 仅透传——
//      两层经容器回调转发串联。
// 路径/字符串口径：core 内部一律 UTF-8 窄串（const char* / std::string），
// 宽字符仅在 platform 后端内部出现，不暴露到本接口。
// ============================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include "litehtml.h"          // litehtml/include（CMake PUBLIC include，与 SimpleContainer.h 同风格）
#include "document_container.h"
#include "ImageScaler.h"       // ScaleContext：图片绘制的采样上下文（Auto 档位按上下文选择）
#include "box_shadow.h"
#include "mask.h"

namespace render {

// 文本度量缓存失效：清空进程级的「文本 → advance」宽度表。
// 为什么需要这个入口：该表的键只含（字面, 字号, 字距），行距/版心/标点挤压等
// 影响断行的状态都不在键里。任何改变断行口径的排版状态变化都必须经此清一次，
// 否则会拿上一口径的 advance 断行（症状：改了设置，行末还是老位置）。
// 上层只表达意图（「度量口径变了」），不直接操作 render 的内部缓存。
void invalidate_text_metrics();


// CSS 族名 → 内嵌字体文件路径列表（@font-face 别名索引；CSS 族名 ≠ 字体内部族名时
// 经此表按路径加载字面）。应用侧宿主开书时从 manifest / @font-face 收集后注入。
using FontAliasMap = std::unordered_map<std::string, std::vector<std::string>>;

// CSS 族名 → 内嵌字体字节列表（内存别名通道，优先于路径通道；避免为别名重复落盘）。
using FontBytes = std::shared_ptr<const std::vector<std::uint8_t>>;
using FontMemoryAliasMap = std::unordered_map<std::string, std::vector<FontBytes>>;

// CSS 族名 → @font-face src 中 local() 的系统族名列表（按声明顺序）。
// url() 源全部缺失时按此列表匹配系统已安装字体（须族名严格相等，避免后端对未知
// 族名返回通用回退字面而被误判为命中）。
using FontLocalAliasMap = std::unordered_map<std::string, std::vector<std::string>>;

// ------------------------------------------------------------
// IMetrics —— 字体度量（布局输入，唯一实现跨平台共享）
// 唯一实现：SkiaMetrics（render/skia_metrics.cpp，Skia 光栅，Windows/Linux 同源）
// 与旧方法的对应：AddPrivateFont→add_private_font_file、
// BuildFontCollection→build_font_collection、clear_font_cache→reset_font_cache。
// ------------------------------------------------------------
struct IMetrics
{
    virtual ~IMetrics() = default;

    // 创建字体并填充 metrics（SimpleContainer::create_font 全量搬移）。
    // 返回 0 = 无效句柄（litehtml 契约：调用方使用默认度量；D2 修复后仅在
    // 回退 CreateTextFormat 与回退字体 metrics 均失败时才返回 0）。
    virtual litehtml::uint_ptr create_font(const litehtml::font_description& descr,
                                           litehtml::font_metrics* fm) = 0;
    virtual void delete_font(litehtml::uint_ptr hFont) = 0;

    // 文本宽度（DIP，96 基准）。实现必须带缓存；缓存键不得包含句柄地址
    //（D9：键 = create_font 登记的 size/family + 字重/斜体 + text，地址无关）。
    virtual litehtml::pixel_t text_width(const char* text, litehtml::uint_ptr hFont) = 0;

    // 文本前缀宽度：text 的 [0, byte) 累积 advance（DIP）。字符级选区几何用。
    // byte 非 UTF-8 字符边界时向前落回最近的边界；越界按整串宽度返回。
    // 默认实现逐前缀调 text_width（正确但每个字符一次调用）；后端可覆盖为
    // 「整串解析一次字面回退 + 一次 glyph advance 展开」，与 draw_text 的
    // advance 口径严格一致，且不受 text_width 缓存键抖动影响。
    virtual litehtml::pixel_t text_advance_prefix(const char* text, litehtml::uint_ptr hFont,
                                                  std::size_t byte)
    {
        if (!text || byte == 0) return 0;
        const std::size_t n = std::strlen(text);
        if (byte >= n) return text_width(text, hFont);
        while (byte > 0 && (static_cast<unsigned char>(text[byte]) & 0xC0) == 0x80) --byte;
        if (byte == 0) return 0;
        const std::string prefix(text, byte);
        return text_width(prefix.c_str(), hFont);
    }

    // pt → px，统一 96 基准（14pt = 18.67px，不随屏幕 DPI 放大——M4 修复口径）
    virtual litehtml::pixel_t pt_to_px(float pt) const = 0;

    virtual litehtml::pixel_t    get_default_font_size() const = 0;
    virtual const char*          get_default_font_name() const = 0;

    // 书内字体：内存加载（EPUB 解压/解密产物不落盘——字体内存加载方案；
    // DWriteMetrics 走 IDWriteFactory3::CreateInMemoryFontFileReference）
    virtual bool add_private_font_memory(const std::uint8_t* data, std::size_t size) = 0;
    // 用户字体：文件路径加载（UTF-8 窄路径；与旧 AddPrivateFont 一致——
    // 只登记字体文件，集合在后续 build_font_collection 时统一重建）
    virtual bool add_private_font_file(const char* utf8_path) = 0;
    // 私有字体集合重建（旧 BuildFontCollection；添加字体文件后由调用方触发）。
    // 带默认实现：软件后端无集合概念（字体句柄即描述），无需重建。
    virtual bool build_font_collection() { return false; }
    // 使度量缓存失效（旧 clear_font_cache：layout 缓存 + 文本宽度缓存；
    // 不注销仍存活的字体句柄描述）。换书/加载书内字体后调用。
    virtual void reset_font_cache() = 0;

    // ---- 内嵌字体别名索引（@font-face：CSS 族名 → 字体文件路径列表）----
    // 默认空实现：不维护私有集合的后端忽略。换书时由宿主先 clear_private_fonts()
    // 再注入新书别名表。
    virtual void set_font_alias_map(const FontAliasMap* /*map*/) {}
    virtual void set_font_memory_alias_map(const FontMemoryAliasMap* /*map*/) {}
    virtual void set_font_local_alias_map(const FontLocalAliasMap* /*map*/) {}
    // 清空当前后端登记的私有字体与别名表（换书隔离；默认空实现）。
    virtual void clear_private_fonts() {}
};

// ------------------------------------------------------------
// IRenderTarget —— 绘制原语（窗口 / 离屏同构）
// 唯一实现：SkiaRenderTarget（render/skia_backend.cpp，Skia 光栅，无交换链）。
// 绘制回调变纯转发：实现自持渲染目标（Skia: SkSurface）。
// ------------------------------------------------------------
// CSS mask 单层图案源：url 图源由容器解码为 RGBA8 straight；渐变源经 source 交给后端解释。
struct MaskLayerPaint {
    litehtml::position border_box;                  // 蒙版绘制外边界（元素 border box）
    litehtml::position origin_box;                  // mask-size/position 解析后的绘制区
    litehtml::position clip_box;                    // mask-clip 绘制区
    bool no_clip = false;                           // mask-clip: no-clip
    litehtml::background_repeat repeat = litehtml::background_repeat_repeat;
    litehtml::mask_mode mode = litehtml::mask_mode_match_source;
    litehtml::mask_composite composite = litehtml::mask_composite_add;
    const std::uint8_t* rgba = nullptr;             // url 图源（容器解码缓存）
    int img_w = 0;
    int img_h = 0;
    std::size_t stride = 0;
    const litehtml::image* source = nullptr;        // 非 url 源（渐变等）
};

// 后端无关的解码位图帧 / 图片提供器（宿主落屏/截图/书内图解码共用）。
struct DecodedImage {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;   // RGBA8 straight，stride=width*4
};
using ImageProvider = std::function<std::vector<std::uint8_t>(const std::string& url)>;

struct IRenderTarget
{
    virtual ~IRenderTarget() = default;

    // ---- 帧生命周期 ----
    virtual bool begin(int width_px, int height_px) = 0;      // BeginDraw + SetDpi（C-6 每帧）+ 变换保存 + 文本 AA
    // clear=false：帧首不清零（调用方随即整幅 clear_background，省一次全缓冲写）。
    // 默认退回 begin(w,h) 的旧语义，未实现的后端行为不变。
    virtual bool begin(int width_px, int height_px, bool clear) {
        (void)clear;
        return begin(width_px, height_px);
    }
    virtual void end() = 0;                                   // EndDraw（D2D：D2DERR_RECREATE_TARGET 登记，设备丢失帧跳过 Present）
    virtual void present() = 0;                               // 窗口后端：交换链 Present(1,0)；离屏：无操作

    // ---- 变换（present() 的 Scale(zoom) 主体，原 SimpleContainer.cpp:386-393）----
    virtual void set_transform_scale(float sx, float sy, float origin_x, float origin_y) = 0;
    // 光栅（DPI）缩放通道：与 zoom 变换相乘，独立于基础缩放。物理缓冲 = 逻辑尺寸 ×
    // raster scale；文字由 Skia/软件后端在物理分辨率矢量栅格化，避免位图拉伸糊化。
    // 默认空实现（无头/软件兜底后端可忽略）。
    virtual void set_raster_scale(float sx, float sy) { (void)sx; (void)sy; }
    // 当前绘制倍率（CSS px → 设备像素，即 transform × raster）。容器据此把「图片在屏幕上
    // 实际占多长」换算成解码目标尺寸；无变换的后端保持 1（不做按需缩放）。
    virtual float paint_scale() const { return 1.0f; }
    // 汉字 ↔ 拉丁字母/数字之间的额外间隙（CSS px，0 = 关）。只影响绘制笔位，不进入
    // 版式测量：开启后换行结果与关闭时一致。默认空实现（无头后端可忽略）。
    virtual void set_cjk_latin_spacing(float css_px) { (void)css_px; }
    virtual void reset_transform() = 0;                       // 恢复 begin() 保存的矩阵

    // ---- DPI / 尺寸 ----
    virtual void set_dpi(float dpi_x, float dpi_y) = 0;       // 原容器 m_dpi_x/y（init_dpi/构造后同步）
    virtual void get_desktop_dpi(float& dpi_x, float& dpi_y) = 0;  // init_dpi 兜底（原 GetDesktopDpi）
    virtual void resize(int width_px, int height_px) = 0;     // 原容器 resize 的设备链部分
                                                              //（D2D：ResizeBuffers+重绑目标位图+SetDpi；软件：重建像素缓冲）

    // ---- 背景/矩形 ----
    // clear_background：整屏背景填充（原 present() 的 FillRectangle(rc, backgroundBrush)——
    // D2D 按 doc 坐标全视口矩形；软件按整幅像素缓冲，视觉覆盖一致）
    virtual void clear_background(const litehtml::web_color& color) = 0;
    // 独立清屏（原 SimpleContainer::clear_background()：BeginDraw+Clear+EndDraw，非帧内调用）
    virtual void clear_now(const litehtml::web_color& color) = 0;
    virtual void fill_rect(float x, float y, float w, float h, const litehtml::web_color& color) = 0;

    // ---- 文本（原 SimpleContainer::draw_text 绘制主体；hFont 由 IMetrics 分配/解释，
    //      D2D 实现经构造注入的 IMetrics 取共享 layout 缓存）----
    virtual void draw_text(litehtml::uint_ptr hFont, const char* text,
                           const litehtml::web_color& color,
                           const litehtml::position& pos) = 0;
    // 竖排单字形（三回退）：form=0 直立原字形 / 1 OpenType vert/vrt2 替换字形
    // （gid 由布局期字体探测给出）/ 2 Unicode 竖排表现形 / 3 旋转 90°。
    // 默认实现退回 draw_text（无头占位后端无视觉要求）。
    virtual void draw_text_vertical(litehtml::uint_ptr hFont, std::uint32_t cp,
                                    std::uint32_t gid, int form,
                                    const litehtml::web_color& color,
                                    const litehtml::position& pos) {
        (void)gid;
        (void)form;
        char buf[8];
        int n = 0;
        if (cp < 0x80) { buf[n++] = static_cast<char>(cp); }
        else if (cp < 0x800) {
            buf[n++] = static_cast<char>(0xC0 | (cp >> 6));
            buf[n++] = static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            buf[n++] = static_cast<char>(0xE0 | (cp >> 12));
            buf[n++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            buf[n++] = static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            buf[n++] = static_cast<char>(0xF0 | (cp >> 18));
            buf[n++] = static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            buf[n++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            buf[n++] = static_cast<char>(0x80 | (cp & 0x3F));
        }
        buf[n] = 0;
        draw_text(hFont, buf, color, pos);
    }

    // ---- 图片（容器负责解码/缓存（m_img_cache），把 RGBA 帧交给后端绘制）----
    // key：容器图片缓存键（URL）。D2D 实现据此缓存 GPU 位图；软件实现现状 no-op
    //（batch7 缺口 #1，Skia 批次输入）。
    // ctx：采样上下文（页位图/照片/线稿/背景/缩略图）。后端按「源像素/目标设备像素」的
    // 比值 + 上下文选采样器（render::pick_sampler），不在阈值上做特例。
    virtual void draw_image(const litehtml::background_layer& layer, const std::string& key,
                            const std::uint8_t* rgba, std::size_t stride,
                            int img_w_px, int img_h_px,
                            render::ScaleContext ctx = render::ScaleContext::InlinePhoto,
                            render::Sampler sampler = render::Sampler::Auto) = 0;
    // 基础原语：无缓存、无 cover-fit，直接拉伸绘制到 (x,y,w,h)（HeadlessRenderer/导出通道用）。
    // 源网格 = stride/4 × src_h；目标盒只决定落点，不得反推源尺寸（CSS 放大时会越界读）。
    virtual void draw_image_rgba(float x, float y, float w, float h,
                                 const std::uint8_t* rgba, std::size_t stride,
                                 int src_h,
                                 render::ScaleContext ctx = render::ScaleContext::InlinePhoto,
                                 render::Sampler sampler = render::Sampler::Auto) = 0;

    // ---- 矢量装饰（litehtml 类型参数保持）----
    virtual void draw_solid_fill(const litehtml::background_layer& layer,
                                 const litehtml::web_color& color) = 0;
    virtual void draw_borders(const litehtml::borders& bdrs,
                              const litehtml::position& draw_pos, bool root) = 0;
    virtual void draw_list_marker(const litehtml::list_marker& marker) = 0;
    virtual void draw_linear_gradient(const litehtml::background_layer::linear_gradient& g,
                                      const litehtml::background_layer& layer) = 0;
    virtual void draw_radial_gradient(const litehtml::background_layer::radial_gradient& g,
                                      const litehtml::background_layer& layer) = 0;
    virtual void draw_conic_gradient(const litehtml::background_layer::conic_gradient& g,
                                     const litehtml::background_layer& layer) = 0;

    // ---- 裁剪栈（原 SimpleContainer::set_clip/del_clip 本体）----
    virtual void push_clip(const litehtml::position& pos,
                           const litehtml::border_radiuses& radius) = 0;
    virtual void pop_clip() = 0;

    // ---- CSS opacity 合成层（litehtml push/pop 成对，可嵌套）----
    // 两者之间的所有绘制进入隔离层，pop 时按 opacity 合成到下层；嵌套乘法叠加。
    virtual void push_opacity(float opacity) = 0;
    virtual void pop_opacity() = 0;

    // ---- CSS mask 合成层 ----
    // 层序为最上层 → 最下层；底层 composite 忽略（与 litehtml 契约一致）。
    virtual void push_mask(const std::vector<MaskLayerPaint>& layers) = 0;
    virtual void pop_mask() = 0;

    // ---- box-shadow ----
    // outset：只画圆角盒外（盒内被抠除）；inset：只画盒内。blur/spread/偏移按像素。
    virtual void draw_box_shadow(const litehtml::position& box,
                                 const litehtml::border_radiuses& radius,
                                 const litehtml::shadow_paint& shadow) = 0;

    // ---- 换书清理（原 SimpleContainer::clear() 的位图/画刷/裁剪栈清理行）----
    virtual void clear_device_caches() = 0;

    // ---- 截图（设备读取部分；落盘 PNG，路径为 UTF-8 窄串）----
    virtual bool snapshot_png(const std::string& utf8_path) = 0;

    // ---- 表面/导出（后端无关；宿主落屏、帧去重、截图、书内图提供）----
    // RGBA8 straight 像素缓冲（惰性同步）；pixel_sync_count 供 host 帧未变跳过。
    virtual const std::vector<std::uint8_t>& rgba() = 0;
    virtual std::uint64_t pixel_sync_count() const = 0;
    virtual bool save_png(const std::string& path) const = 0;
    virtual bool save_ppm(const std::string& path) const = 0;
    virtual int width() const = 0;
    virtual int height() const = 0;
    virtual void set_image_provider(ImageProvider provider) = 0;
    virtual const DecodedImage* get_image(const std::string& url) = 0;
    virtual void clear_image_cache() = 0;
};

// ---- SR_PAINT_STATS 诊断：doc 绘制段文本/图片耗时累计（后端无关）----
struct DrawProfile
{
    double text_ms = 0.0;
    double text_pre_ms = 0.0;
    double text_blit_ms = 0.0;
    double image_ms = 0.0;
    double image_prep_ms = 0.0;
    double image_scale_ms = 0.0;
    double image_scale_surf_ms = 0.0;
    double image_scale_draw_ms = 0.0;
    double image_scale_snap_ms = 0.0;
    double image_scale_put_ms = 0.0;
    double image_blit_ms = 0.0;
    long long text_calls = 0;
    long long image_calls = 0;
    // 字形绘制诊断（SR_TEXT_STATS）：混合耗时与像素构成，决定要不要治文字光栅。
    double glyph_blend_ms = 0.0;   // 字形位图混合（逐行逐列像素循环）累计
    long long glyph_draws = 0;     // 本帧实际混合的字形个数
    long long glyph_distinct = 0;  // 本帧不同 (字面,字形,字号) 数 = 去重后的字形个数
    long long glyph_solid_px = 0;  // alpha==255 直写像素（字形实心部分）
    long long glyph_alpha_px = 0;  // 0<alpha<255 混合像素（抗锯齿边缘）
    long long glyph_hits = 0;      // 字形缓存命中
    long long glyph_misses = 0;    // 字形缓存未命中（真栅格化次数）
    char last_image_key[96] = {0};
    int last_image_src_w = 0, last_image_src_h = 0;
    int last_image_dst_w = 0, last_image_dst_h = 0;
    int last_image_prescaled = 0;
};
DrawProfile take_draw_profile();

// ---- 后端中性工厂 + 运行时选择 ----
// 编译期默认 SDL；运行时 env SR_BACKEND 可覆盖。返回抽象面，宿主不依赖具体后端。
std::unique_ptr<IMetrics> create_metrics();
std::unique_ptr<IRenderTarget> create_target(int width_px, int height_px);
bool backend_is_sdl();

// ---- 字体度量查询 ----
// 宿主侧几何换算用（列表标记对位等）。font 为 IMetrics::create_font 返回的句柄；
// 未知/已注销句柄返回 false。单位 CSS px（未乘光栅缩放）。
struct FontMetrics {
    float size = 0.0f;
    float ascent = 0.0f;
    float descent = 0.0f;    // 正号
    float x_height = 0.0f;   // 0 = 字面缺 OS/2 sxHeight
};
bool query_font_metrics(litehtml::uint_ptr font, FontMetrics& out);

} // namespace render
