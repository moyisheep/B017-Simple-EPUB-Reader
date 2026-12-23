// ============================================================
// SdlFont.h —— SDL 渲染后端内部共享：字体记录 + 句柄注册表 +  shaping/回退辅助
// 仅 SdlMetrics.cpp / SdlBackend.cpp 使用。引入 FreeType/HarfBuzz/fontconfig。
// 字体句柄语义与 Skia 版 skia_detail 对齐：IMetrics 分配，IRenderTarget 透传解释。
// ============================================================
#pragma once

#include <cstdint>
#include <mutex>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SIZES_H
#include FT_ADVANCES_H
#include <hb.h>
#include <hb-ft.h>

#include "litehtml.h"
#include "../Platform/MemoryBudget.h"   // mem::CacheSnapshot（字形缓存统计）
#include "../Platform/FreeTypeFaceApi.h"   // D6：下层共用的字体原语接口

namespace render {
namespace sdl_detail {

// 一个 CSS 字体句柄的解析结果：base 字面 + 回退链 + 仿真粗斜 + 装饰/着重号。
struct SdlFontRec {
    FT_Face base = nullptr;              // 主字面（不拥有；由字体库持有）
    std::vector<FT_Face> css_chain;      // base 之后的命中族（逐码点回退）
    // CSS font-family 原文（如 "Georgia",serif）。系统回退时作为 fontconfig 族名 hint：
    // 只给 FC_CHARSET 时 fontconfig 会返回「覆盖该字符的系统默认字面」，与请求的族无关，
    // 于是汉字恒定落到同一个字面（衬线/无衬线设置对中文失效）。
    std::string css_family;
    float size = 16.0f;                  // px
    // 字距（CSS px，来自 letter-spacing；0 = normal）。绘制与测量都从这一份取。
    float letter_spacing = 0.0f;
    bool faux_bold = false;
    bool faux_italic = false;
    float ascent = 0.0f;
    float descent = 0.0f;                // 正号（基线以下的高度）
    float x_height = 0.0f;               // OS/2 sxHeight，缺失时为 0
    // text-decoration
    int decoration_line = 0;
    int decoration_style = 0;
    float decoration_thickness = 0.0f;
    litehtml::web_color decoration_color;
    // text-emphasis
    std::string emphasis_style;
    litehtml::web_color emphasis_color;
    int emphasis_position = 0;
    // 宽度缓存键前缀（base/字号/仿真粗斜/回退链身份）：register_font 时算一次，
    // text_width 每次只做「前缀 + 文本」一次分配，避免重复 std::to_string 拼接。
    std::string cache_prefix;

    // ---- 宽度原语（CSS px）----
    // 口径（唯一，测量与绘制共用）：逐码点经 CSS 回退链取字面 → 取该字形在本字号下的
    // advance（与绘制同一来源：FT_Load_Glyph 后的 advance.x/64）→ **float 全程累加、途中不取整**。
    // 不做「逐字取整再累加」：那样整行宽会按字数累积 ±0.5px 级漂移，行末与绘制位置系统性错开。
    // 需要整数像素的调用方用 advance_css_px（ceil：宁多留 1px 也不裁字，与 wxDC::GetTextExtent 一致）。
    // 结果按 (字体记录, 文本) 缓存在原语内部，调用点不要再套一层缓存。
    float advance_css(std::uint32_t cp) const;
    float advance_css(const char* text, std::size_t n) const;
    int advance_css_px(std::uint32_t cp) const;
    int advance_css_px(const char* text, std::size_t n) const;
};

// 句柄注册表（进程级）。句柄 = 自增 id，避免裸指针地址复用导致的缓存键抖动。
litehtml::uint_ptr register_font(SdlFontRec rec);
// 共享所有权返回：调用方在绘制/测量期间持有记录，`delete_font` 只把记录从注册表
// 摘除，最后一个引用释放时才真正销毁 —— 在途绘制不会因并发 delete_font 而悬垂
// （旧裸指针语义下，另一线程销毁文档即可让进行中的绘制踩 UAF）。
std::shared_ptr<const SdlFontRec> lookup_font(litehtml::uint_ptr h);
void unregister_font(litehtml::uint_ptr h);

// 私有字面（书内 @font-face）：字节 + FT_Face + 族名。表按 SdlMetrics 实例持有
// （见 SdlMetrics::Impl::private_fonts）：换章/换书的 clear 只影响该实例，不再有
// 多个预排版 worker 互相清空全局字体表导致当前章节回退系统字体的竞态。
struct PrivateFont {
    std::shared_ptr<const std::vector<std::uint8_t>> bytes;
    FT_Face face = nullptr;
    std::string family;
};

// 字体源身份：把 canonical FT_Face 映射回「它从哪来」，供按线程克隆等价字面。
// memory 源持有字节的 shared_ptr：克隆面只新增 FT_Face 结构（2~6KB），不复制字体
// 字节（FT_New_Memory_Face 只引用数据），因此内嵌字体多的书不会随线程数翻倍。
struct FaceSource {
    enum class Kind { system, memory };
    Kind kind = Kind::system;
    std::string file;                                        // system：文件路径（UTF-8）
    int index = 0;                                           // system：face index
    std::shared_ptr<const std::vector<std::uint8_t>> bytes;  // memory：唯一字节
    // 字面身份序号（登记时分配，进程内单调递增）。FT_Face **指针**会在
    // release_all()/克隆池淘汰后被重新分配到同一地址，指针相等不等于同一个面；
    // 字形缓存等按面索引的缓存必须用这个序号（+面代际）作身份。
    std::uint64_t serial = 0;
};

// 字体库：持有 FT_Library、fontconfig 配置与字面缓存。
// 进程级单例，只负责「字面活多久」：所有内存字面由 mem_face_cache 唯一持有、
// 系统字面由 sys_faces 唯一持有，进程退出统一释放一次（私有字体表只借用 FT_Face）。
struct FontLibrary {
    FT_Library ft = nullptr;
    // 系统字面缓存：(file path, face index) -> FT_Face（fontconfig 匹配结果）。
    std::unordered_map<std::string, FT_Face> sys_faces;
    // FT_New_Memory_Face 不拷贝字体数据，字面存活期间数据必须有效。进程级保活所有
    // 内存字体的字节，杜绝别名/私有字面引用已释放数据的 use-after-free。
    std::vector<std::shared_ptr<const std::vector<std::uint8_t>>> font_data;
    // 内存字面按内容哈希去重：同书字体每章重复登记（每章新字节拷贝，指针去重失效），
    // 复用同一 FT_Face，杜绝 font_data 随章数线性累积（加载内存异常高根因）。
    std::unordered_map<std::uint64_t, FT_Face> mem_face_cache;

    FontLibrary();
    ~FontLibrary();
    // 释放全部字面（进程退出；测试可显式调用）。幂等：每个 FT_Face 只 FT_Done_Face 一次。
    void release_all();
    // fontconfig 按族名+风格匹配，返回文件路径与 face index；未命中返回 false。
    bool match_system(const std::string& family, bool bold, bool italic,
                      std::string& file, int& face_index);
    // 取/建系统字面（按 file+index 缓存）。
    FT_Face system_face(const std::string& file, int face_index);
    // 从内存建字面（私有字体/别名）。
    FT_Face memory_face(const std::shared_ptr<const std::vector<std::uint8_t>>& bytes);
    // 逐码点回退：在 base+chain 中找覆盖 cp 的字面；都没有则 fontconfig 覆盖匹配，
    // 匹配时带上 rec.css_family 与（CJK 码点）lang=zh 作 hint，命中结果仍须覆盖 cp。
    FT_Face covering_face(const SdlFontRec& rec, std::uint32_t cp);

    // ---- 字面来源登记 + 线程局部 face 池（字体服务重构 S2）----
    // canonical face → 来源。建面（system_face/memory_face/数学字面）时登记。
    std::unordered_map<FT_Face, FaceSource> sources;
    // 所有线程克隆面：release_all() 统一 FT_Done_Face（唯一所有权，避免重复释放）。
    std::vector<FT_Face> thread_faces;
    void register_source(FT_Face face, FaceSource src);
    // 取/建「当前线程专用」的等价字面；无来源登记时退回 canonical（仍正确，只是共享）。
    FT_Face thread_face_locked(FT_Face canonical);
};

// 当前线程用于绘制/测量的等价字面（内部按来源克隆并按每线程上限 LRU 复用）。
// canonical 为 nullptr 时返回 nullptr。线程安全；返回的 face 只能在本线程使用。
FT_Face thread_face(FT_Face canonical);
// 每线程 face 池上限（默认 8；0 表示不缓存，每次现建现毁）。写进提交说明的策略值。
void set_thread_face_pool_limit(std::size_t n);
// 诊断/测试：当前线程池内 face 数、进程级线程 face 总数。
std::size_t thread_face_pool_size();
std::size_t thread_face_total_count();
// 清空并释放全部线程克隆面（release_all 内部调用；测试也可显式调用）。
void clear_thread_faces();
FontLibrary& font_library();

// 文本分段：按码点覆盖把 [begin,end) 切成若干 (字面, 区间)。供宽度/绘制共用。
struct FontSegment {
    FT_Face face = nullptr;
    std::size_t begin = 0;
    std::size_t end = 0;
};
std::vector<FontSegment> plan_segments(const SdlFontRec& rec, const char* text,
                                       std::size_t n);

// 设置 FT_Face 像素尺寸（含仿真粗斜前的基础尺寸）。
void set_face_size(FT_Face face, float px);

// ---- 线程安全字面原语（S3）----
// 每个原语内部取「本线程独占的等价字面」：克隆面可用时全程无锁，只有字面没有来源
// 可克隆（退回共享 canonical）时才退回全局 ft_mutex，语义与旧实现一致。
// 因此调用方不需要、也不应该在整个绘制/测量过程外再持 ft_mutex()。
FT_UInt char_index(FT_Face face, std::uint32_t cp);
// 取字号 px 下的行度量（1/64 像素换算为 px，ascender 正、descender 负）。
bool face_line_metrics(FT_Face face, float px, float* ascender, float* descender);
// 取字形 ink 度量（1/64 像素换算为 px）：高度与基线上方 bearing。
bool glyph_ink_metrics(FT_Face face, FT_UInt glyph, float px, float* height,
                       float* bearing_y);
// 取字形 ink 包围盒（px，相对笔位原点：x=0、基线 y=0；y 向下为正）。
// 竖排要把「句读墨迹」放到字框右上，必须知道四边而不只是高与 bearing。
bool glyph_ink_box(FT_Face face, FT_UInt glyph, float px, float* left, float* top,
                   float* right, float* bottom);

// HarfBuzz shaping：返回字形 advance 总宽（px）。faux_bold/italic 由调用方处理。
// 仅作对照基准，不得用于布局决策（布局口径见 linear_advance_css）。
float shape_width(FT_Face face, const char* text, std::size_t n, float px);

// 单个字形的**步进**（CSS px）：基础 advance + 字距 + 可选的「字形对」间隙。
// 这是全仓唯一一处把三类增量相加的地方 —— 测量（advance_css，pair_gap=0）与绘制
// （draw_text，pair_gap=中西文间隙）都调它，禁止在别处再写第二段加法。
// 字距按 CSS 语义算进每个字符自己的推进量（含行内首字符与末字符）；
// prev_cp == 0 只让「字形对间隙」不加（它不是首个字形之前的缝）。
float glyph_step_css(FT_Face face, FT_UInt glyph, float css_px, float letter_spacing_css,
                     std::uint32_t prev_cp, std::uint32_t cp, float pair_gap_css);

// 中西文间隙（CSS px，0 = 关）。**进程级单值，测量与绘制共用**：它进 advance_sum_css，
// 因此会改变版式宽与断行；改值即改版式（ReadingState 的效果位是 Measure|Relayout）。
void set_cjk_latin_gap_px(float px);
float cjk_latin_gap_px();

// 夜间图片调暗增益（0..255，255 = 原样）：进程级单值，绘制时每次取一次。
// 只作用于图片合成（draw_image 路径），文字字形栅格化与矢量装饰不受影响。
void set_image_dim_gain(int gain);
int image_dim_gain();

// 唯一的逐字形步进口径：CSS px 下**未 hinting** 的线性 advance。
// 测量的盒宽与绘制的笔位都必须乘这一份数（绘制侧再乘光栅缩放），否则在
// css×dsf 非整数时两侧会按 1/字号系统性错开，表现为行末累积偏移与选区错位。
float linear_advance_css(FT_Face face, FT_UInt glyph, float css_px);

// 清空 hb_font 缓存（FontLibrary::release_all 在销毁 FT_Face 之前调用）。
void clear_hb_font_cache();
// 系统字体是否可用（拉丁 + 常用汉字都要有覆盖）。字体全不可用时 App 层走降级页。
bool has_usable_font();

// 清空宽度原语缓存（release_all 释放字面之前调用，避免缓存留存已销毁字面的宽度）。
void clear_width_cache();

// 字形位图缓存：避免同一 (字面,字形,字号) 重复 FT_Load_Glyph 栅格化。
// D6：位图结构与下层共用一份定义（Platform/FreeTypeFaceApi.h），避免两处漂移。
using CachedGlyph = ftface::GlyphBitmap;
// 位图所有权交给缓存，调用方拿 shared_ptr：淘汰（LRU 满/换书）时手上的这份仍然
// 有效，不会像裸指针那样悬垂（CREW：缓存不得返回容器内指针）。
using CachedGlyphPtr = ftface::GlyphBitmapPtr;
CachedGlyphPtr get_glyph(FT_Face face, FT_UInt glyph, float px);

// SIMP-50：首帧字形预取。排版测量每次都会走 advance_sum_css（步进 = 基础 advance
// + 字距），与绘制是同一份字形序列；在测量时把「按绘制字号栅格化过的位图」放进
// 同一张字形缓存，首帧绘制就只剩混合。字号 = CSS 字号 × 最近一次绘制用的设备倍率
// （note_draw_scale 记录；没有绘制过时倍率为 0 ⇒ 不预取，不会污染缓存键）。
// SR_TEXT_PREFETCH=0 关闭（反臂用），默认开。
// 字号必须与绘制**逐位相同**（字形缓存键 = 面身份 + 字形 + int(px*64+0.5) + 加载标志）：
// 绘制期 px = 字号 × zoom × 光栅倍率，排版期只有宿主知道这两个因子，所以由宿主在
// 下发布局任务前用 set_doc_scale() 明确告知；没有告知（=0）时**不预取**，避免
// 排一次版白栅格化一整章。第一版预取拿的是「最近一次目标/绘制」的倍率，实测
// 预取做了 600–1100 次而绘制侧 miss 仍是 843 ⇒ 两者字号不一致；K 诊断行
// （pre_px / draw_px）给出这两个字号的直接物证。
void set_doc_scale(float zoom_x_dsf);
void note_draw_scale(float ky);
void note_draw_px(float px);
void prefetch_glyph(FT_Face face, FT_UInt glyph, float css_px);
bool glyph_prefetch_on();
// 清空字形位图缓存（release_all 释放字面之前必须调用；测试也用它验证重取一致性）。
void clear_glyph_cache();

// 字形缓存命中/未命中的累计计数（取走即清零；每帧诊断用）。
struct GlyphCacheStats { long long lookups = 0; long long misses = 0; };
GlyphCacheStats take_glyph_cache_stats();

// 字形栅格化（FT_Load_Glyph + 位图拷贝）耗时与次数累计（取走即清零）。
// 用途：把「某一帧的 paint 花在哪」拆到「栅格化」和「其余绘制」两段，
// 首绘长帧归因必须先看这一项——非零才说明真的是首绘栅格化。
struct GlyphRasterStats { double ms = 0.0; long long count = 0; };
GlyphRasterStats take_glyph_raster_stats();

// ---- SIMP-50：首帧 text 段分段计时（SR_TEXT_PROF=1，只读取证，默认零开销）----
// 只统计「绘制线程在 draw_text 内部」发生的调用（thread_local 作用域），排版 worker
// 的同类调用不计入，否则分段和无法与 text_ms 对上。
struct TextPathStats {
    long long cover_n = 0;          // covering_face 调用次数
    double cover_ms = 0.0;          // covering_face 总耗时
    double cover_lock_ms = 0.0;     // 其中 g_ft_mtx 等待
    long long cover_fc = 0;         // 落到 fontconfig 匹配的次数（缓存未命中）
    long long lease_n = 0;          // thread_face 取锁次数
    double lease_lock_ms = 0.0;     // 其中 g_ft_mtx 等待
    long long glyph_n = 0;          // get_glyph 调用次数
    long long glyph_hit = 0;
    long long glyph_miss = 0;
    long long raster_n = 0;
    double raster_ms = 0.0;
    double raster_set_ms = 0.0;     // 其中 FT_Set_Char_Size
    double raster_load_ms = 0.0;    // 其中 FT_Load_Glyph(+render)
    double raster_copy_ms = 0.0;    // 其中位图拷贝
    long long pre_raster_n = 0;     // draw_text 之外（预排版预取）的栅格化
    double pre_raster_ms = 0.0;
    float pre_px = 0.0f;            // 第一次预取用的字号（诊断：必须等于 draw_px）
    float draw_px = 0.0f;           // 第一次绘制用的字号
    float doc_scale = 0.0f;         // 宿主下发/最近一次绘制得到的设备倍率
};
TextPathStats take_text_path_stats();
bool text_path_prof_on();
// draw_text 入口拿一个作用域，之后的 SdlFont 内部调用才会计入 TextPathStats。
struct TextDrawScope {
    bool prev;
    TextDrawScope();
    ~TextDrawScope();
};


// 已登记的字面数（canonical 面个数）。用于验证「字面去重是否真的少建了面」：
// 内嵌字体去重前后这个数应当基本不变或变小，变大说明去重把本同一个面拆成了两个。
std::size_t face_registry_count();

// 字形缓存的占用/上界/淘汰次数快照。单一来源是缓存自身（BoundedLruCache），
// 测试与 SR_MEM_TRACE 都读这一份，不另立计数。
// 注意：本缓存 budgeted=false（不进总预算），因此 free 函数 mem 的
// MemoryBudget::snapshot() 里**不会**出现 sdl-glyph，要查它只看这个入口。
mem::CacheSnapshot glyph_cache_snapshot();
// 「一次绘制要重做多少文本整形工作」的累计计数（取走即清零，仅供取证；默认零开销）。
// 背景：plan_segments（UTF-8 解码 + 逐码点字面解析 + 分段）与 covering_face
// （每次先取 g_ft_mutex 做 charmap 查询）都在每次 draw_text 里重跑一遍，
// 没有按文本缓存——这里把它计数化，供「渲染浪费」审计量化。
struct ShapeCallStats {
    long long shape_calls = 0;       // plan_segments 调用次数
    long long shape_codepoints = 0;  // 分段时遍历的码点数
    long long cover_lookups = 0;     // covering_face 调用次数（含缓存命中）
    long long cover_fc_matches = 0;  // 真正落到 fontconfig 匹配的次数
    long long draw_text_calls = 0;   // SdlRenderTarget::draw_text 调用次数
};
ShapeCallStats take_shape_call_stats();
void note_draw_text_call();

// 数学字面（STIX General，随 exe_dir/fonts 部署）；FreeType 加载，四样式缓存。
FT_Face math_face(bool bold, bool italic);
bool math_font_available();

// 按码点的系统回退字面（fontconfig charset 匹配，进程级缓存）；兼容层 UI 文本用。
FT_Face fallback_face_cp(std::uint32_t cp);

// FreeType 全局递归锁：S3 之后只覆盖「结构性」操作（建面、登记来源、池/缓存表、
// registry 清理），字形加载与度量已改走线程字面、不再需要调用方持锁。
std::recursive_mutex& ft_mutex();

} // namespace sdl_detail
} // namespace render
