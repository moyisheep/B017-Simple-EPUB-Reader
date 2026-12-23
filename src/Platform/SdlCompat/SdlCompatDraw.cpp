// SdlCompatDraw.cpp —— wxDC / wxGraphicsContext / 字体度量 / 图像与位图编解码。
#include "SdlCompatInternal.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include <atomic>

#include "SdlCompatSoft.h"
#include "../../Platform/FreeTypeFaceApi.h"   // D6：下层接口，不再引上层头
#include <fontconfig/fontconfig.h>

#if defined(__has_include)
#if __has_include(<stb_image_write.h>)
#define SR_COMPAT_HAS_STB_WRITE 1
#include <stb_image_write.h>
#endif
#endif

#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86)
#include <immintrin.h>
#define SR_HAS_X86_SIMD 1
#endif
#include <chrono>
#include <cstdlib>

namespace {

// FreeType 字面解析（经下层接口 Platform/FreeTypeFaceApi.h 复用字体库 / fontconfig / 字形缓存）。
struct TypefaceKey {
    std::wstring face;
    int weight = 400;
    bool italic = false;
    bool operator==(const TypefaceKey& o) const {
        return weight == o.weight && italic == o.italic && face == o.face;
    }
};
struct TypefaceKeyHash {
    size_t operator()(const TypefaceKey& k) const {
        size_t h = std::hash<std::wstring>()(k.face);
        h ^= static_cast<size_t>(k.weight) * 1315423911u;
        h ^= k.italic ? 0x9e3779b9u : 0;
        return h;
    }
};

FT_Face primary_typeface(const std::wstring& face, int weight, bool italic)
{
    // 本表跨线程访问（measure_text 自述会被多线程调用），无锁 insert 是 UB；
    // 键里带面代际：release_all()/面重建后缓存里的 FT_Face 已释放，必须整体作废。
    static std::mutex cache_mtx;
    static std::unordered_map<TypefaceKey, FT_Face, TypefaceKeyHash> cache;
    static std::uint64_t cache_gen = 0;
    const std::uint64_t gen = ftface::face_generation();
    TypefaceKey key{face, weight, italic};
    {
        std::lock_guard<std::mutex> lk(cache_mtx);
        if (cache_gen != gen) {
            cache.clear();
            cache_gen = gen;
        }
        auto it = cache.find(key);
        if (it != cache.end()) return it->second;
    }

    const bool bold = weight >= 600;
    std::string file; int idx = 0;
    FT_Face tf = nullptr;
    const std::string f8 = face.empty() ? std::string("sans-serif") : plat::wide_to_utf8(face);
    if (ftface::match_system_face(f8, bold, italic, file, idx)) tf = ftface::system_face(file, idx);
    if (!tf && ftface::match_system_face("sans-serif", bold, italic, file, idx))
        tf = ftface::system_face(file, idx);
    // 匹配失败**不进缓存**：字体后来装好/被登记必须能重试（负缓存会让整段文字永远不画）。
    // 锁外做匹配（fontconfig 很慢），同名并发插入无害——system_face 自己按 file+index 去重。
    if (!tf) return nullptr;
    std::lock_guard<std::mutex> lk(cache_mtx);
    if (cache_gen != gen) {
        cache.clear();
        cache_gen = gen;
    }
    return cache.emplace(key, tf).first->second;
}

FT_Face fallback_typeface(uint32_t cp, int /*weight*/, bool /*italic*/)
{
    return ftface::fallback_face_cp(cp);
}

inline float font_pixel_size(const wxFont& f)
{
    if (f.px_ > 0) return static_cast<float>(f.px_);
    return static_cast<float>(f.pt_ * 96.0 / 72.0);
}

inline SrRGBA to_rgba(const wxColour& c)
{
    return SrRGBA{c.Red(), c.Green(), c.Blue(), c.Alpha()};
}

// 遍历文本：按主字体/回退字体分段，调用 fn(typeface, utf8_run, utf8_len)
template <class Fn>
void for_each_run(const std::wstring& text, FT_Face primary, int weight, bool italic,
                     const Fn& fn)
{
    const size_t n = text.size();
    if (n == 0) return;
    auto face_for = [&](uint32_t cp) -> FT_Face {
        if (primary && (cp < 0x80 || ftface::char_index(primary, cp) != 0)) return primary;
        if (FT_Face fb = fallback_typeface(cp, weight, italic)) return fb;
        return primary;
    };
    size_t i = 0;
    while (i < n) {
        uint32_t cp = static_cast<uint32_t>(text[i]);
        size_t adv = 1;
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < n) {
            uint32_t lo = static_cast<uint32_t>(text[i + 1]);
            if (lo >= 0xDC00 && lo <= 0xDFFF) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); adv = 2; }
        }
        FT_Face use = face_for(cp);
        std::string run8 = plat::wide_to_utf8(text.c_str() + i, adv);
        i += adv;
        while (i < n) {
            uint32_t c2 = static_cast<uint32_t>(text[i]);
            size_t a2 = 1;
            if (c2 >= 0xD800 && c2 <= 0xDBFF && i + 1 < n) {
                uint32_t lo = static_cast<uint32_t>(text[i + 1]);
                if (lo >= 0xDC00 && lo <= 0xDFFF) { c2 = 0x10000 + ((c2 - 0xD800) << 10) + (lo - 0xDC00); a2 = 2; }
            }
            if (face_for(c2) != use) break;
            run8 += plat::wide_to_utf8(text.c_str() + i, a2);
            i += a2;
        }
        fn(use, run8.c_str(), run8.size());
    }
}

// 测试用：测量缓存的未命中次数（取走即清零）。证明「换代后必然重算」用得上。
std::atomic<long long> g_measure_misses{0};

float measure_text(const std::wstring& text, const wxFont& f)
{
    const float px = font_pixel_size(f);
    if (px <= 0.0f || text.empty()) return 0.0f;
    FT_Face primary = primary_typeface(f.face_, f.weight_, f.italic_);
    // 测量缓存：状态栏/目录 ellipsize 逐字缩减 + 每帧重复测量，软件测量下 O(n²)
    // 放大；按 (字面,字号,文本) 缓存后跨帧命中，退化为 O(n) 查表。
    // 字形加载已走线程字面（get_glyph 内部无线程争用），本表自身需要互斥。
    static std::mutex cache_mtx;
    static std::unordered_map<std::string, float> cache;
    // 键里的面身份用（序号, 代际），不用 FT_Face 指针：指针会在 release_all()/克隆池
    // 淘汰后被重新分配到同一地址，只按指针做键会命中已释放面的旧宽度。
    const ftface::FaceCacheKey fid = ftface::face_cache_key(primary);
    const std::string key = std::to_string(fid.serial) + ":" + std::to_string(fid.generation) +
                            "|" + std::to_string(px) + "|" + plat::wide_to_utf8(text);
    {
        std::lock_guard<std::mutex> lk(cache_mtx);
        auto it = cache.find(key);
        if (it != cache.end()) return it->second;
    }
    g_measure_misses.fetch_add(1, std::memory_order_relaxed);
    float total = 0.0f;
    for_each_run(text, primary, f.weight_, f.italic_,
                    [&](FT_Face tf, const char* data, size_t len) {
        // 字形 advance 求和（走字形缓存），避免每次测量都建 HarfBuzz font/buffer。
        if (!tf) return;
        ftface::set_face_size(tf, px);
        size_t i = 0;
        while (i < len) {
            unsigned char c = static_cast<unsigned char>(data[i]);
            uint32_t cp = c; size_t adv = 1;
            if (c < 0x80) { cp = c; adv = 1; }
            else if ((c & 0xE0) == 0xC0 && i+1 < len) { cp=((c&0x1Fu)<<6)|(data[i+1]&0x3Fu); adv=2; }
            else if ((c & 0xF0) == 0xE0 && i+2 < len) { cp=((c&0x0Fu)<<12)|((data[i+1]&0x3Fu)<<6)|(data[i+2]&0x3Fu); adv=3; }
            else if ((c & 0xF8) == 0xF0 && i+3 < len) { cp=((c&0x07u)<<18)|((data[i+1]&0x3Fu)<<12)|((data[i+2]&0x3Fu)<<6)|(data[i+3]&0x3Fu); adv=4; }
            FT_UInt gi = ftface::char_index(tf, cp);
            // 用字形缓存的 advance（与绘制同源，FT_Load_Glyph 后 advance.x/64，单位正确）；
            // FT_Get_Advance 在共享字面上返回值单位异常（×1024）致 ellipsize 过度截断。
            const ftface::GlyphBitmapPtr cg = ftface::get_glyph(tf, gi, px);
            if (cg) total += cg->advance_x;
            i += adv;
        }
    });
    // 分片淘汰：整表 clear() 会让下一帧的全部测量重新做一遍（状态栏/目录 ellipsize
    // 逐字测量叠加时是一次明显卡顿尖峰）；按迭代器删 1/4 容量，摊薄到多帧。
    {
        std::lock_guard<std::mutex> lk(cache_mtx);
        if (cache.size() > 8192) {
            auto ev_it = cache.begin();
            for (int ev = 0; ev < 2048 && ev_it != cache.end(); ++ev) ev_it = cache.erase(ev_it);
        }
        cache.emplace(key, total);
    }
    return total;
}

void draw_text(SrSoftCanvas* canvas, const std::wstring& text, float x, float yTop,
                  const wxFont& f, const wxColour& colour)
{
    if (!canvas || text.empty()) return;
    const float px = font_pixel_size(f);
    if (px <= 0.0f) return;
    FT_Face primary = primary_typeface(f.face_, f.weight_, f.italic_);
    if (!primary) return;
    const double ds = canvas->curScale();
    const float devpx = static_cast<float>(px * ds);
    // 行度量取自本线程字面（clone 与 canonical 的同号度量一致），不再全局持锁。
    float ascMetric = 0.0f;
    ftface::face_line_metrics(primary, devpx, &ascMetric, nullptr);
    const float ascent = ascMetric;
    const double baseline = canvas->mapY(yTop) + ascent;
    double penX = canvas->mapX(x);
    const SrRGBA col = to_rgba(colour);
    for_each_run(text, primary, f.weight_, f.italic_,
                    [&](FT_Face tf, const char* data, size_t len) {
        if (!tf) return;
        // 逐码点取字形位图（缓存），按设备像素落位。
        size_t i = 0;
        while (i < len) {
            unsigned char c = static_cast<unsigned char>(data[i]);
            uint32_t cp = c; size_t adv = 1;
            if (c < 0x80) { cp = c; adv = 1; }
            else if ((c & 0xE0) == 0xC0 && i+1 < len) { cp=((c&0x1Fu)<<6)|(data[i+1]&0x3Fu); adv=2; }
            else if ((c & 0xF0) == 0xE0 && i+2 < len) { cp=((c&0x0Fu)<<12)|((data[i+1]&0x3Fu)<<6)|(data[i+2]&0x3Fu); adv=3; }
            else if ((c & 0xF8) == 0xF0 && i+3 < len) { cp=((c&0x07u)<<18)|((data[i+1]&0x3Fu)<<12)|((data[i+2]&0x3Fu)<<6)|(data[i+3]&0x3Fu); adv=4; }
            FT_UInt gi = ftface::char_index(tf, cp);
            const ftface::GlyphBitmapPtr cg = ftface::get_glyph(tf, gi, devpx);
            if (cg && cg->valid) {
                canvas->blendCoverage(cg->bitmap.data(), cg->width, cg->rows, cg->pitch,
                    static_cast<int>(std::lround(penX)) + cg->bitmap_left,
                    static_cast<int>(std::lround(baseline)) - cg->bitmap_top, col);
            }
            if (cg) penX += cg->advance_x;
            i += adv;
        }
    });
}

// 侧排文字：与 draw_text 同一套字形缓存，但逐字按顺时针 90° 摸转后沿 +y 推进。
// (x, yTop) 是转后文字块的左上角：长度向下、厚度向右（厚度 = 行高）。
void draw_text_rot90(SrSoftCanvas* canvas, const std::wstring& text, float x, float yTop,
                      const wxFont& f, const wxColour& colour)
{
    if (!canvas || text.empty()) return;
    const float px = font_pixel_size(f);
    if (px <= 0.0f) return;
    FT_Face primary = primary_typeface(f.face_, f.weight_, f.italic_);
    if (!primary) return;
    const double ds = canvas->curScale();
    const float devpx = static_cast<float>(px * ds);
    float ascMetric = 0.0f;
    ftface::face_line_metrics(primary, devpx, &ascMetric, nullptr);
    const double originX = canvas->mapX(x) + ascMetric;
    double penY = canvas->mapY(yTop);
    const SrRGBA col = to_rgba(colour);
    for_each_run(text, primary, f.weight_, f.italic_,
                 [&](FT_Face tf, const char* data, size_t len) {
        if (!tf) return;
        size_t i = 0;
        while (i < len) {
            unsigned char c = static_cast<unsigned char>(data[i]);
            uint32_t cp = c; size_t adv = 1;
            if (c < 0x80) { cp = c; adv = 1; }
            else if ((c & 0xE0) == 0xC0 && i+1 < len) { cp=((c&0x1Fu)<<6)|(data[i+1]&0x3Fu); adv=2; }
            else if ((c & 0xF0) == 0xE0 && i+2 < len) { cp=((c&0x0Fu)<<12)|((data[i+1]&0x3Fu)<<6)|(data[i+2]&0x3Fu); adv=3; }
            else if ((c & 0xF8) == 0xF0 && i+3 < len) { cp=((c&0x07u)<<18)|((data[i+1]&0x3Fu)<<12)|((data[i+2]&0x3Fu)<<6)|(data[i+3]&0x3Fu); adv=4; }
            FT_UInt gi = ftface::char_index(tf, cp);
            const ftface::GlyphBitmapPtr cg = ftface::get_glyph(tf, gi, devpx);
            if (cg && cg->valid) {
                // 把横排的 (笔位+字形左边距, 基线-字形顶) 撞到旋转坐标：
                // x0 = originX + bitmap_top（每一行向左一像素），y0 = 笔位 + bitmap_left。
                canvas->blendCoverageRot90(cg->bitmap.data(), cg->width, cg->rows, cg->pitch,
                    static_cast<int>(std::lround(originX + cg->bitmap_top)),
                    static_cast<int>(std::lround(penY)) + cg->bitmap_left, col);
            }
            if (cg) penY += cg->advance_x;
            i += adv;
        }
    });
}

float text_height(const wxFont& f)
{
    const float px = font_pixel_size(f);
    if (px <= 0.0f) return 0.0f;
    FT_Face tf = primary_typeface(f.face_, f.weight_, f.italic_);
    if (!tf) return px * 1.2f;
    float asc = 0.0f, desc = 0.0f;
    if (!ftface::face_line_metrics(tf, px, &asc, &desc)) return px * 1.2f;
    return asc - desc;
}

struct FontMetricsInfo {
    float ascent = 0;
    float descent = 0;
    float height = 0;
};

bool write_png_rgba(const wxString& name, const unsigned char* rgba, int w, int h)
{
    if (!rgba || w <= 0 || h <= 0) return false;
#if defined(SR_COMPAT_HAS_STB_WRITE)
    return stbi_write_png(name.utf8_str().data(), w, h, 4, rgba, w * 4) != 0;
#else
    (void)name; (void)rgba; (void)w; (void)h;
    return false;
#endif
}

} // namespace

// ---------------------------------------------------------------------------
// wxGraphicsPath
// ---------------------------------------------------------------------------
struct wxGraphicsPath::Data {
    std::vector<std::pair<double, double>> pts;
    bool closed = false;
};

wxGraphicsPath::wxGraphicsPath() {}
void wxGraphicsPath::MoveToPoint(double x, double y)
{
    if (!d_) d_ = std::make_shared<Data>();
    d_->pts.emplace_back(x, y);
}
void wxGraphicsPath::AddLineToPoint(double x, double y)
{
    if (!d_) d_ = std::make_shared<Data>();
    d_->pts.emplace_back(x, y);
}
void wxGraphicsPath::CloseSubpath()
{
    if (d_) d_->closed = true;
}

// ---------------------------------------------------------------------------
// wxDC 内部数据
// ---------------------------------------------------------------------------
struct wxDC::Data {
    SrSoftCanvas* canvas = nullptr;      // 借用（paint ctx）或 surface 的画布
    std::unique_ptr<SrSoftCanvas> surface;  // 自有离屏画布
    double scale = 1.0;
    wxWindow* deferredWin = nullptr; // 需要在首次绘制时离屏渲染的窗口
    int clipDepth = 0;
    wxPen pen;
    wxBrush brush;
    wxFont font;
    wxColour textFg;
    wxColour textBg;
    wxBrush background;
    bool hasCanvas() const { return canvas != nullptr; }
};

static SrSoftCanvas* dc_ensure_canvas(wxDC& dc);

void render_deferred_window(wxDC::Data* d);

wxDC::wxDC() : d_(new Data())
{
    d_->pen = wxPen(wxColour(0, 0, 0), 1, wxPENSTYLE_SOLID);
    d_->brush = wxBrush(wxColour(0, 0, 0), wxBRUSHSTYLE_SOLID);
    d_->font = wxSystemSettings::GetFont(wxSYS_DEFAULT_GUI_FONT);
    d_->textFg = wxColour(0, 0, 0);
    d_->textBg = wxColour(255, 255, 255);
    d_->background = wxBrush(wxColour(255, 255, 255), wxBRUSHSTYLE_SOLID);
}

wxDC::~wxDC()
{
    if (d_) {
        if (d_->canvas) {
            while (d_->clipDepth > 0) {
                d_->canvas->restore();
                --d_->clipDepth;
            }
        }
        delete d_;
        d_ = nullptr;
    }
}

static void dc_restore_clips(wxDC::Data* d)
{
    if (!d || !d->canvas) return;
    while (d->clipDepth > 0) {
        d->canvas->restore();
        --d->clipDepth;
    }
}

static SrSoftCanvas* dc_ensure_canvas(wxDC& dc)
{
    if (!dc.d_) return nullptr;
    if (dc.d_->canvas) return dc.d_->canvas;
    if (dc.d_->deferredWin) render_deferred_window(dc.d_);
    return dc.d_->canvas;
}

void wxDC::SetPen(const wxPen& pen) { if (d_) d_->pen = pen; }
void wxDC::SetBrush(const wxBrush& brush) { if (d_) d_->brush = brush; }
void wxDC::SetFont(const wxFont& font) { if (d_) d_->font = font; }
void wxDC::SetTextForeground(const wxColour& c) { if (d_) d_->textFg = c; }
void wxDC::SetTextBackground(const wxColour& c) { if (d_) d_->textBg = c; }
void wxDC::SetBackground(const wxBrush& b) { if (d_) d_->background = b; }
void wxDC::SetBackgroundMode(int) {}
const wxPen& wxDC::GetPen() const { return d_->pen; }
const wxBrush& wxDC::GetBrush() const { return d_->brush; }
const wxFont& wxDC::GetFont() const { return d_->font; }
const wxColour& wxDC::GetTextForeground() const { return d_->textFg; }
const wxColour& wxDC::GetTextBackground() const { return d_->textBg; }

void wxDC::Clear()
{
    SrSoftCanvas* c = dc_ensure_canvas(*this);
    if (!c || !d_) return;
    if (d_->background.IsTransparent()) return;
    c->drawPaint(to_rgba(d_->background.GetColour()));
}

void wxDC::DrawRectangle(int x, int y, int w, int h)
{
    SrSoftCanvas* c = dc_ensure_canvas(*this);
    if (!c) return;
    if (!d_->brush.IsTransparent())
        c->fillRect(x, y, w, h, to_rgba(d_->brush.GetColour()));
    if (!d_->pen.IsTransparent())
        c->strokeRect(x, y, w, h, std::max(1, d_->pen.GetWidth()), to_rgba(d_->pen.GetColour()));
}

void wxDC::DrawRoundedRectangle(int x, int y, int w, int h, double radius)
{
    SrSoftCanvas* c = dc_ensure_canvas(*this);
    if (!c) return;
    if (!d_->brush.IsTransparent())
        c->fillRRect(x, y, w, h, radius, to_rgba(d_->brush.GetColour()));
    if (!d_->pen.IsTransparent())
        c->strokeRRect(x, y, w, h, radius, std::max(1, d_->pen.GetWidth()), to_rgba(d_->pen.GetColour()));
}

void wxDC::DrawLine(int x1, int y1, int x2, int y2)
{
    SrSoftCanvas* c = dc_ensure_canvas(*this);
    if (!c || d_->pen.IsTransparent()) return;
    c->line(x1, y1, x2, y2, std::max(1, d_->pen.GetWidth()), to_rgba(d_->pen.GetColour()));
}

void wxDC::DrawCircle(int x, int y, int radius)
{
    SrSoftCanvas* c = dc_ensure_canvas(*this);
    if (!c) return;
    if (!d_->brush.IsTransparent())
        c->fillCircle(x, y, radius, to_rgba(d_->brush.GetColour()));
    if (!d_->pen.IsTransparent())
        c->strokeCircle(x, y, radius, std::max(1, d_->pen.GetWidth()), to_rgba(d_->pen.GetColour()));
}

void wxDC::DrawEllipse(int x, int y, int w, int h)
{
    SrSoftCanvas* c = dc_ensure_canvas(*this);
    if (!c) return;
    if (!d_->brush.IsTransparent())
        c->fillOval(x, y, w, h, to_rgba(d_->brush.GetColour()));
    if (!d_->pen.IsTransparent())
        c->strokeOval(x, y, w, h, std::max(1, d_->pen.GetWidth()), to_rgba(d_->pen.GetColour()));
}

void wxDC::DrawPolygon(int n, const wxPoint* pts, int fillStyle)
{
    if (!pts || n <= 0) return;
    DrawPolygon(static_cast<size_t>(n), pts, 0, 0, fillStyle);
}

void wxDC::DrawPolygon(size_t n, const wxPoint* pts, int xoffset, int yoffset, int fillStyle)
{
    SrSoftCanvas* c = dc_ensure_canvas(*this);
    if (!c || !pts || n == 0) return;
    (void)fillStyle;   // 软件扫描线按 even-odd；UI 多边形均为简单凸形，结果一致。
    std::vector<double> xs(n), ys(n);
    for (size_t i = 0; i < n; ++i) { xs[i] = pts[i].x + xoffset; ys[i] = pts[i].y + yoffset; }
    if (!d_->brush.IsTransparent())
        c->fillPolygon(xs.data(), ys.data(), static_cast<int>(n), to_rgba(d_->brush.GetColour()));
    if (!d_->pen.IsTransparent())
        c->strokePolygon(xs.data(), ys.data(), static_cast<int>(n), std::max(1, d_->pen.GetWidth()),
                         to_rgba(d_->pen.GetColour()));
}

void wxDC::DrawText(const wxString& text, int x, int y)
{
    SrSoftCanvas* c = dc_ensure_canvas(*this);
    if (!c) return;
    draw_text(c, text.wstr(), static_cast<float>(x), static_cast<float>(y),
                 d_->font, d_->textFg);
}

void wxDC::DrawTextRot90(const wxString& text, int x, int y)
{
    SrSoftCanvas* c = dc_ensure_canvas(*this);
    if (!c) return;
    draw_text_rot90(c, text.wstr(), static_cast<float>(x), static_cast<float>(y),
                    d_->font, d_->textFg);
}

void wxDC::DrawBitmap(const wxBitmap& bmp, int x, int y, bool useMask)
{
    (void)useMask;
    const bool dbTrace = std::getenv("SR_PAINT_TRACE") != nullptr;
    const auto dbT0 = std::chrono::steady_clock::now();
    SrSoftCanvas* c = dc_ensure_canvas(*this);
    if (!c || !bmp.IsOk()) return;
    const int w = bmp.GetWidth(), h = bmp.GetHeight();
    const unsigned char* data = bmp.pixel_data();
    if (!data) return;
    // wx 语义：带 scale 的窗口 DC 上位图逻辑尺寸=像素/scale，设备目标恰为像素 1:1。
    // 落点必须经画布变换（合成画布带父窗偏移），否则位图会画到画布左上角而非本窗口原点。
    const double s = d_->scale > 0 ? d_->scale : 1.0;
    const int physX = static_cast<int>(std::lround(c->mapX(x)));
    const int physY = static_cast<int>(std::lround(c->mapY(y)));
    if (bmp.GetDepth() == 32) {
        c->blitDevice(data, w, h, physX, physY, false);
    } else {
        // 24 位 RGB→RGBA（alpha=255）：SSSE3 展开 + 静态复用缓冲，设备坐标 1:1 直拷。
        const size_t n = static_cast<size_t>(w) * h;
        const size_t need = n * 4;
        // 每线程独立复用缓冲：原实现是函数内 static（跨线程共享），离屏线程与 UI 线程
        // 同时 blit 会互相踩同一块缓冲。thread_local 零竞争，线程退出时由析构释放。
        struct RgbaScratch {
            unsigned char* data = nullptr;
            size_t cap = 0;
            ~RgbaScratch() { delete[] data; }
            unsigned char* get(size_t bytes) {
                if (bytes > cap) {
                    delete[] data;
                    data = new unsigned char[bytes];
                    cap = bytes;
                }
                return data;
            }
        };
        static thread_local RgbaScratch scratch;
        unsigned char* dst = scratch.get(need);
        size_t i = 0;
#if SR_HAS_X86_SIMD
        const __m128i sh = _mm_setr_epi8(0,1,2,-128, 3,4,5,-128, 6,7,8,-128, 9,10,11,-128);
        const __m128i alpha = _mm_set1_epi32(static_cast<int>(0xFF000000u));
        for (; i + 6 <= n; i += 4) {
            const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i * 3));
            __m128i o = _mm_shuffle_epi8(v, sh);
            o = _mm_or_si128(o, alpha);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i * 4), o);
        }
#endif
        for (; i < n; ++i) {
            dst[i * 4 + 0] = data[i * 3 + 0];
            dst[i * 4 + 1] = data[i * 3 + 1];
            dst[i * 4 + 2] = data[i * 3 + 2];
            dst[i * 4 + 3] = 255;
        }
        c->blitDevice(dst, w, h, physX, physY, true);
    }
    if (dbTrace) {
        const auto dbT2 = std::chrono::steady_clock::now();
        auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
        std::fprintf(stderr, "[db] %dx%d blit=%.1f scale=%.2f depth=%d\n",
                     w, h, ms(dbT0, dbT2), s, bmp.GetDepth());
        std::fflush(stderr);
    }
}

void wxDC::SetClippingRegion(int x, int y, int w, int h)
{
    SrSoftCanvas* c = dc_ensure_canvas(*this);
    if (!c) return;
    c->save();
    c->clipRect(x, y, w, h);
    ++d_->clipDepth;
}

void wxDC::DestroyClippingRegion()
{
    dc_restore_clips(d_);
}

wxSize wxDC::GetTextExtent(const wxString& text) const
{
    int w = 0, h = 0;
    GetTextExtent(text, &w, &h);
    return wxSize(w, h);
}

void wxDC::GetTextExtent(const wxString& text, int* w, int* h) const
{
    const float mw = measure_text(text.wstr(), d_->font);
    const float mh = text_height(d_->font);
    if (w) *w = static_cast<int>(std::ceil(mw));
    if (h) *h = static_cast<int>(std::ceil(mh));
}

int wxDC::GetCharHeight() const
{
    return std::max(1, static_cast<int>(std::ceil(text_height(d_->font))));
}

int wxDC::GetCharWidth() const
{
    return std::max(1, static_cast<int>(std::ceil(measure_text(L"0", d_->font))));
}

bool wxDC::Blit(int xdest, int ydest, int w, int h, wxDC* source, int xsrc, int ysrc)
{
    if (!source || !source->d_) return false;
    SrSoftCanvas* dc = dc_ensure_canvas(*this);
    SrSoftCanvas* sc = dc_ensure_canvas(*source);
    if (!dc || !sc || w <= 0 || h <= 0) return false;
    const double sscale = source->d_->scale > 0 ? source->d_->scale : 1.0;
    const int srcWDev = static_cast<int>(std::lround(w * sscale));
    const int srcHDev = static_cast<int>(std::lround(h * sscale));
    const int srcXDev = static_cast<int>(std::lround(xsrc * sscale));
    const int srcYDev = static_cast<int>(std::lround(ysrc * sscale));
    if (srcWDev <= 0 || srcHDev <= 0) return false;
    // 从源画布物理缓冲拷出子区，再按目标 scale 设备直拷。
    std::vector<unsigned char> buf(static_cast<size_t>(srcWDev) * srcHDev * 4, 0);
    const int sw = sc->width(), sh = sc->height();
    for (int j = 0; j < srcHDev; ++j) {
        const int sy = srcYDev + j;
        if (sy < 0 || sy >= sh) continue;
        const int x0 = std::max(0, srcXDev), x1 = std::min(sw, srcXDev + srcWDev);
        if (x0 >= x1) continue;
        std::memcpy(buf.data() + static_cast<size_t>(j) * srcWDev * 4 + (x0 - srcXDev) * 4,
                    sc->pixels() + (static_cast<size_t>(sy) * sw + x0) * 4,
                    static_cast<size_t>(x1 - x0) * 4);
    }
    dc->blitDevice(buf.data(), srcWDev, srcHDev,
                   static_cast<int>(std::lround(dc->mapX(xdest))),
                   static_cast<int>(std::lround(dc->mapY(ydest))), false);
    return true;
}

// ---------------------------------------------------------------------------
// wxWindowDC / wxClientDC / wxPaintDC
// ---------------------------------------------------------------------------
wxWindowDC::wxWindowDC(wxWindow* window) : wxDC()
{
    if (!window) return;
    SrPaintCtx* ctx = plat::current_paint_ctx();
    if (ctx && ctx->canvas && ctx->window == window) {
        d_->canvas = ctx->canvas;
        d_->scale = ctx->scale > 0 ? ctx->scale : 1.0;
    } else {
        d_->deferredWin = window;
        d_->scale = window->GetContentScaleFactor();
        if (d_->scale <= 0) d_->scale = 1.0;
    }
}

void render_deferred_window(wxDC::Data* d)
{
    if (!d || !d->deferredWin) return;
    wxWindow* win = d->deferredWin;
    wxSize sz = win->GetClientSize();
    int w = std::max(1, sz.x), h = std::max(1, sz.y);
    double scale = d->scale > 0 ? d->scale : 1.0;
    int pw = std::max(1, static_cast<int>(std::ceil(w * scale)));
    int ph = std::max(1, static_cast<int>(std::ceil(h * scale)));
    auto surf = std::make_unique<SrSoftCanvas>(pw, ph);
    SrSoftCanvas* canvas = surf.get();
    canvas->save();
    canvas->scale(scale);
    plat::render_tree_to_canvas(win, canvas, scale, w, h);
    canvas->restore();
    d->surface = std::move(surf);
    d->canvas = canvas;
    d->deferredWin = nullptr;
    d->scale = scale;
}

// ---------------------------------------------------------------------------
// wxMemoryDC / wxAutoBufferedPaintDC
// ---------------------------------------------------------------------------
namespace {
void memory_sync(wxDC::Data* d, wxBitmap* bound);
void memory_bind(wxDC::Data* d, wxBitmap* bound, const wxBitmap& bmp);
}

// 额外状态挂到全局映射：为简化，wxMemoryDC 在派生类中通过 d_ 字段管理 bitmap。
// bound bitmap 以 shared_ptr 拷贝保存在 Data 之外：用静态小结构保存。
struct SrMemState {
    wxDC::Data* d = nullptr;
    wxBitmap bound;
};
static std::unordered_map<wxDC::Data*, SrMemState> g_mem_states;

wxMemoryDC::wxMemoryDC() : wxDC()
{
    g_mem_states[d_];
    g_mem_states[d_].d = d_;
}

wxMemoryDC::wxMemoryDC(wxBitmap& bmp) : wxDC()
{
    g_mem_states[d_];
    g_mem_states[d_].d = d_;
    SelectObject(bmp);
}

wxMemoryDC::wxMemoryDC(wxWindow* window) : wxDC()
{
    m_auto_window = window;
    g_mem_states[d_];
    g_mem_states[d_].d = d_;
    wxSize sz = window ? window->GetClientSize() : wxSize(1, 1);
    int w = std::max(1, sz.x), h = std::max(1, sz.y);
    double scale = window ? window->GetContentScaleFactor() : 1.0;
    if (scale <= 0) scale = 1.0;
    int pw = std::max(1, static_cast<int>(std::ceil(w * scale)));
    int ph = std::max(1, static_cast<int>(std::ceil(h * scale)));
    d_->surface = std::make_unique<SrSoftCanvas>(pw, ph);
    d_->scale = scale;
    if (d_->surface) {
        d_->canvas = d_->surface.get();
        d_->canvas->save();
        d_->canvas->scale(scale);
    }
}

wxMemoryDC::~wxMemoryDC()
{
    if (!d_) return;
    auto it = g_mem_states.find(d_);
    if (it != g_mem_states.end()) {
        if (it->second.bound.IsOk()) memory_sync(d_, &it->second.bound);
        g_mem_states.erase(it);
    }
}

namespace {
void memory_sync(wxDC::Data* d, wxBitmap* bound)
{
    if (!d || !d->surface || !bound) return;
    const int w = bound->GetWidth(), h = bound->GetHeight();
    if (w <= 0 || h <= 0) return;
    unsigned char* dst = bound->pixel_data();
    if (!dst) return;
    // 软件画布为 straight alpha，直接拷贝（免 premul→straight 反算）。
    SrSoftCanvas* s = d->surface.get();
    const int sw = s->width(), sh = s->height();
    const int cw = std::min(w, sw), ch = std::min(h, sh);
    if (bound->GetDepth() == 32) {
        for (int y = 0; y < ch; ++y)
            std::memcpy(dst + static_cast<size_t>(y) * w * 4,
                        s->pixels() + static_cast<size_t>(y) * sw * 4,
                        static_cast<size_t>(cw) * 4);
    } else {
        for (int y = 0; y < ch; ++y) {
            for (int x = 0; x < cw; ++x) {
                const std::uint8_t* p = s->pixels() + (static_cast<size_t>(y) * sw + x) * 4;
                const size_t o = (static_cast<size_t>(y) * w + x) * 3;
                dst[o + 0] = p[0]; dst[o + 1] = p[1]; dst[o + 2] = p[2];
            }
        }
    }
}

void memory_bind(wxDC::Data* d, wxBitmap* bound, const wxBitmap& bmp)
{
    if (!d) return;
    if (d->canvas && d->clipDepth > 0) {
        while (d->clipDepth > 0) {
            d->canvas->restore();
            --d->clipDepth;
        }
    }
    d->canvas = nullptr;
    d->surface.reset();
    d->scale = 1.0;
    if (bound) *bound = bmp;
    if (!bmp.IsOk()) return;
    const int w = bmp.GetWidth(), h = bmp.GetHeight();
    if (w <= 0 || h <= 0) return;
    auto surf = std::make_unique<SrSoftCanvas>(w, h);
    const unsigned char* src = bmp.pixel_data();
    if (src) {
        std::uint8_t* rgba = surf->pixels();
        const size_t n = static_cast<size_t>(w) * h;
        if (bmp.GetDepth() == 32) {
            std::memcpy(rgba, src, n * 4);
        } else {
            for (size_t i = 0; i < n; ++i) {
                rgba[i * 4 + 0] = src[i * 3 + 0];
                rgba[i * 4 + 1] = src[i * 3 + 1];
                rgba[i * 4 + 2] = src[i * 3 + 2];
                rgba[i * 4 + 3] = 255;
            }
        }
    }
    d->canvas = surf.get();
    d->surface = std::move(surf);
}

} // namespace

void wxMemoryDC::SelectObject(wxBitmap& bmp)
{
    auto it = g_mem_states.find(d_);
    if (it == g_mem_states.end()) {
        g_mem_states[d_].d = d_;
        it = g_mem_states.find(d_);
    }
    SrMemState& st = it->second;
    if (st.bound.IsOk()) memory_sync(d_, &st.bound);
    if (!st.bound.IsOk() && d_->surface) {
        // 自动缓冲 DC（无宿主位图）：释放表面
        if (d_->canvas && d_->clipDepth > 0) {
            while (d_->clipDepth > 0) { d_->canvas->restore(); --d_->clipDepth; }
        }
        d_->surface.reset();
        d_->canvas = nullptr;
    }
    memory_bind(d_, &st.bound, bmp);
}

void wxMemoryDC::SetContentScale(double scale)
{
    if (!d_ || !(scale > 0.0)) return;
    d_->scale = scale;
    if (d_->canvas) d_->canvas->scale(scale);
}

wxAutoBufferedPaintDC::wxAutoBufferedPaintDC(wxWindow* window) : wxMemoryDC(window) {}

wxAutoBufferedPaintDC::~wxAutoBufferedPaintDC()
{
    if (!d_ || !d_->surface) return;
    const bool tr = std::getenv("SR_PAINT_TRACE") != nullptr;
    const auto t0 = std::chrono::steady_clock::now();
    if (d_->canvas && d_->clipDepth > 0) {
        while (d_->clipDepth > 0) { d_->canvas->restore(); --d_->clipDepth; }
    }
    SrPaintCtx* ctx = plat::current_paint_ctx();
    if (ctx && ctx->canvas && m_auto_window) {
        // 窗口自绘内容恒不透明且整幅覆盖客户区：设备坐标 1:1 直拷（opaque memcpy）。
        SrSoftCanvas* surf = d_->surface.get();
        ctx->canvas->blitDevice(surf->pixels(), surf->width(), surf->height(),
            static_cast<int>(std::lround(ctx->canvas->mapX(0))),
            static_cast<int>(std::lround(ctx->canvas->mapY(0))), true);
        if (tr) {
            const auto t1 = std::chrono::steady_clock::now();
            const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
            std::fprintf(stderr, "[abdc] blit=%.1f %dx%d\n", ms, surf->width(), surf->height());
            std::fflush(stderr);
        }
    }
    d_->canvas = nullptr;
    d_->surface.reset();
    g_mem_states.erase(d_);
}

// wxDC / wxMemoryDC 析构时清理状态表
namespace {
struct SrMemCleanup {
    ~SrMemCleanup() {}
};
} // namespace

wxScreenDC::wxScreenDC() : wxDC() {}
wxScreenDC::~wxScreenDC() {}
wxPrinterDC::wxPrinterDC() : wxDC() {}
wxPrinterDC::~wxPrinterDC() {}

// ---------------------------------------------------------------------------
// wxGraphicsContext
// ---------------------------------------------------------------------------
struct wxGraphicsContext::Impl {
    SrSoftCanvas* canvas = nullptr;
    double scale = 1.0;
    wxPen pen;
    wxBrush brush;
};

wxGraphicsContext::wxGraphicsContext() : impl_(new Impl()) {}
wxGraphicsContext::~wxGraphicsContext()
{
    delete impl_;
    impl_ = nullptr;
}

static wxGraphicsContext* create_gc(wxDC& dc)
{
    SrSoftCanvas* c = dc_ensure_canvas(dc);
    if (!c) return nullptr;
    wxGraphicsContext* gc = new wxGraphicsContext();
    gc->impl_->canvas = c;
    gc->impl_->scale = dc.d_ ? dc.d_->scale : 1.0;
    gc->impl_->pen = dc.d_ ? dc.d_->pen : wxPen(wxColour(0, 0, 0), 1);
    gc->impl_->brush = dc.d_ ? dc.d_->brush : wxBrush(wxColour(0, 0, 0));
    return gc;
}

wxGraphicsContext* wxGraphicsContext::Create(const wxMemoryDC& dc)
{
    return create_gc(const_cast<wxMemoryDC&>(dc));
}
wxGraphicsContext* wxGraphicsContext::Create(const wxWindowDC& dc)
{
    return create_gc(const_cast<wxWindowDC&>(dc));
}
wxGraphicsContext* wxGraphicsContext::Create(const wxPrinterDC& dc)
{
    return create_gc(const_cast<wxPrinterDC&>(dc));
}

void wxGraphicsContext::Flush() {}
void wxGraphicsContext::SetPen(const wxPen& pen) { if (impl_) impl_->pen = pen; }
void wxGraphicsContext::SetBrush(const wxBrush& brush) { if (impl_) impl_->brush = brush; }

void wxGraphicsContext::DrawRectangle(double x, double y, double w, double h)
{
    if (!impl_ || !impl_->canvas) return;
    if (!impl_->brush.IsTransparent())
        impl_->canvas->fillRect(x, y, w, h, to_rgba(impl_->brush.GetColour()));
    if (!impl_->pen.IsTransparent())
        impl_->canvas->strokeRect(x, y, w, h, std::max(1, impl_->pen.GetWidth()), to_rgba(impl_->pen.GetColour()));
}

void wxGraphicsContext::DrawRoundedRectangle(double x, double y, double w, double h, double radius)
{
    if (!impl_ || !impl_->canvas) return;
    if (!impl_->brush.IsTransparent())
        impl_->canvas->fillRRect(x, y, w, h, radius, to_rgba(impl_->brush.GetColour()));
    if (!impl_->pen.IsTransparent())
        impl_->canvas->strokeRRect(x, y, w, h, radius, std::max(1, impl_->pen.GetWidth()), to_rgba(impl_->pen.GetColour()));
}

void wxGraphicsContext::DrawEllipse(double x, double y, double w, double h)
{
    if (!impl_ || !impl_->canvas) return;
    if (!impl_->brush.IsTransparent())
        impl_->canvas->fillOval(x, y, w, h, to_rgba(impl_->brush.GetColour()));
    if (!impl_->pen.IsTransparent())
        impl_->canvas->strokeOval(x, y, w, h, std::max(1, impl_->pen.GetWidth()), to_rgba(impl_->pen.GetColour()));
}

void wxGraphicsContext::DrawLine(double x1, double y1, double x2, double y2)
{
    if (!impl_ || !impl_->canvas || impl_->pen.IsTransparent()) return;
    impl_->canvas->line(x1, y1, x2, y2, std::max(1, impl_->pen.GetWidth()), to_rgba(impl_->pen.GetColour()));
}

wxGraphicsPath wxGraphicsContext::CreatePath()
{
    return wxGraphicsPath();
}

void wxGraphicsContext::StrokePath(const wxGraphicsPath& path)
{
    if (!impl_ || !impl_->canvas || !path.d_ || impl_->pen.IsTransparent()) return;
    const auto& pts = path.d_->pts;
    if (pts.size() < 2) return;
    std::vector<double> xs(pts.size()), ys(pts.size());
    for (size_t i = 0; i < pts.size(); ++i) { xs[i] = pts[i].first; ys[i] = pts[i].second; }
    impl_->canvas->strokePolygon(xs.data(), ys.data(), static_cast<int>(pts.size()),
                                 std::max(1, impl_->pen.GetWidth()), to_rgba(impl_->pen.GetColour()));
}

void wxGraphicsContext::FillPath(const wxGraphicsPath& path)
{
    if (!impl_ || !impl_->canvas || !path.d_ || impl_->brush.IsTransparent()) return;
    const auto& pts = path.d_->pts;
    if (pts.size() < 3) return;
    std::vector<double> xs(pts.size()), ys(pts.size());
    for (size_t i = 0; i < pts.size(); ++i) { xs[i] = pts[i].first; ys[i] = pts[i].second; }
    impl_->canvas->fillPolygon(xs.data(), ys.data(), static_cast<int>(pts.size()),
                               to_rgba(impl_->brush.GetColour()));
}

// ---------------------------------------------------------------------------
// 图像 / 位图
// ---------------------------------------------------------------------------
void wxImage::InitAlpha()
{
    if (!ok_) return;
    hasAlpha_ = true;
    alpha_.assign(static_cast<size_t>(w_) * static_cast<size_t>(h_), 255);
}

wxImage wxImage::Scale(int w, int h, int quality) const
{
    (void)quality;
    if (!ok_) return wxImage();
    if (w <= 0) w = 1;
    if (h <= 0) h = 1;
    if (w == w_ && h == h_) return *this;
    wxImage out(w, h, false);
    if (!out.ok_) return out;
    if (hasAlpha_ && !alpha_.empty()) out.InitAlpha();
    const float sx = static_cast<float>(w_) / static_cast<float>(w);
    const float sy = static_cast<float>(h_) / static_cast<float>(h);
    for (int y = 0; y < h; ++y) {
        float fy = (y + 0.5f) * sy - 0.5f;
        if (fy < 0) fy = 0;
        int y0 = static_cast<int>(std::floor(fy));
        int y1 = std::min(y0 + 1, h_ - 1);
        if (y0 >= h_) y0 = h_ - 1;
        float ty = fy - y0;
        if (ty < 0) ty = 0;
        for (int x = 0; x < w; ++x) {
            float fx = (x + 0.5f) * sx - 0.5f;
            if (fx < 0) fx = 0;
            int x0 = static_cast<int>(std::floor(fx));
            int x1 = std::min(x0 + 1, w_ - 1);
            if (x0 >= w_) x0 = w_ - 1;
            float tx = fx - x0;
            if (tx < 0) tx = 0;
            for (int c = 0; c < 3; ++c) {
                const int i00 = (y0 * w_ + x0) * 3 + c;
                const int i10 = (y0 * w_ + x1) * 3 + c;
                const int i01 = (y1 * w_ + x0) * 3 + c;
                const int i11 = (y1 * w_ + x1) * 3 + c;
                const float top = rgb_[i00] * (1 - tx) + rgb_[i10] * tx;
                const float bot = rgb_[i01] * (1 - tx) + rgb_[i11] * tx;
                out.rgb_[(y * w + x) * 3 + c] = static_cast<unsigned char>(
                    std::clamp(top * (1 - ty) + bot * ty + 0.5f, 0.0f, 255.0f));
            }
            if (out.hasAlpha_) {
                const int a00 = y0 * w_ + x0, a10 = y0 * w_ + x1;
                const int a01 = y1 * w_ + x0, a11 = y1 * w_ + x1;
                const float top = alpha_[a00] * (1 - tx) + alpha_[a10] * tx;
                const float bot = alpha_[a01] * (1 - tx) + alpha_[a11] * tx;
                out.alpha_[y * w + x] = static_cast<unsigned char>(
                    std::clamp(top * (1 - ty) + bot * ty + 0.5f, 0.0f, 255.0f));
            }
        }
    }
    return out;
}

bool wxImage::SaveFile(const wxString& name, int type) const
{
    (void)type;
    if (!ok_ || rgb_.empty()) return false;
    const size_t n = static_cast<size_t>(w_) * static_cast<size_t>(h_);
    std::vector<unsigned char> rgba(n * 4);
    const bool useAlpha = hasAlpha_ && alpha_.size() == n;
    for (size_t i = 0; i < n; ++i) {
        rgba[i * 4 + 0] = rgb_[i * 3 + 0];
        rgba[i * 4 + 1] = rgb_[i * 3 + 1];
        rgba[i * 4 + 2] = rgb_[i * 3 + 2];
        rgba[i * 4 + 3] = useAlpha ? alpha_[i] : 255;
    }
    return write_png_rgba(name, rgba.data(), w_, h_);
}

wxBitmap::wxBitmap(int w, int h, int depth)
    : w_(w), h_(h), depth_(depth == 32 ? 32 : 24), ok_(w > 0 && h > 0)
{
    if (ok_) {
        const size_t bytes = static_cast<size_t>(w) * static_cast<size_t>(h) *
                             static_cast<size_t>(depth_ == 32 ? 4 : 3);
        data_ = std::make_shared<std::vector<unsigned char>>(bytes, 0);
    }
}

wxBitmap::wxBitmap(const wxImage& img)
    : w_(img.GetWidth()), h_(img.GetHeight()),
      depth_(img.HasAlpha() ? 32 : 24), ok_(img.IsOk() && img.GetData() != nullptr)
{
    if (!ok_) { w_ = h_ = 0; return; }
    const size_t n = static_cast<size_t>(w_) * static_cast<size_t>(h_);
    if (depth_ == 32) {
        data_ = std::make_shared<std::vector<unsigned char>>(n * 4, 0);
        const unsigned char* rgb = img.GetData();
        const unsigned char* a = img.GetAlpha();
        for (size_t i = 0; i < n; ++i) {
            (*data_)[i * 4 + 0] = rgb[i * 3 + 0];
            (*data_)[i * 4 + 1] = rgb[i * 3 + 1];
            (*data_)[i * 4 + 2] = rgb[i * 3 + 2];
            (*data_)[i * 4 + 3] = a ? a[i] : 255;
        }
    } else {
        data_ = std::make_shared<std::vector<unsigned char>>(
            img.GetData(), img.GetData() + n * 3);
    }
}

wxImage wxBitmap::ConvertToImage() const
{
    if (!ok_ || !data_) return wxImage();
    wxImage img(w_, h_, false);
    if (!img.IsOk()) return img;
    const size_t n = static_cast<size_t>(w_) * static_cast<size_t>(h_);
    unsigned char* rgb = img.GetData();
    if (depth_ == 32) {
        img.InitAlpha();
        unsigned char* a = img.GetAlpha();
        for (size_t i = 0; i < n; ++i) {
            rgb[i * 3 + 0] = (*data_)[i * 4 + 0];
            rgb[i * 3 + 1] = (*data_)[i * 4 + 1];
            rgb[i * 3 + 2] = (*data_)[i * 4 + 2];
            if (a) a[i] = (*data_)[i * 4 + 3];
        }
    } else if (!data_->empty()) {
        std::memcpy(rgb, data_->data(), n * 3);
    }
    return img;
}

bool wxBitmap::SaveFile(const wxString& name, int type) const
{
    (void)type;
    if (!ok_ || !data_) return false;
    const size_t n = static_cast<size_t>(w_) * static_cast<size_t>(h_);
    std::vector<unsigned char> rgba(n * 4);
    if (depth_ == 32) {
        std::memcpy(rgba.data(), data_->data(), n * 4);
    } else {
        for (size_t i = 0; i < n; ++i) {
            rgba[i * 4 + 0] = (*data_)[i * 3 + 0];
            rgba[i * 4 + 1] = (*data_)[i * 3 + 1];
            rgba[i * 4 + 2] = (*data_)[i * 3 + 2];
            rgba[i * 4 + 3] = 255;
        }
    }
    return write_png_rgba(name, rgba.data(), w_, h_);
}

wxNativePixelData::wxNativePixelData(wxBitmap& bmp)
{
    if (bmp.IsOk() && bmp.GetDepth() == 24 && bmp.pixel_data()) {
        bmp_ = &bmp;
        w_ = bmp.GetWidth();
        h_ = bmp.GetHeight();
        stride_ = w_ * 3;
        data_ = bmp.pixel_data();
    }
}

// ---------------------------------------------------------------------------
// 字体枚举 / 系统设置 / Ellipsize
// ---------------------------------------------------------------------------
wxArrayString wxFontEnumerator::GetFacenames()
{
    wxArrayString out;
    FcConfig* cfg = FcInitLoadConfigAndFonts();
    if (!cfg) return out;
    FcPattern* pat = FcPatternCreate();
    FcObjectSet* os = FcObjectSetBuild(FC_FAMILY, nullptr);
    FcFontSet* fs = FcFontList(cfg, pat, os);
    if (fs) {
        std::vector<std::string> seen;
        for (int i = 0; i < fs->nfont; ++i) {
            FcChar8* fam = nullptr;
            if (FcPatternGetString(fs->fonts[i], FC_FAMILY, 0, &fam) == FcResultMatch && fam) {
                std::string s(reinterpret_cast<const char*>(fam));
                if (std::find(seen.begin(), seen.end(), s) == seen.end()) {
                    seen.push_back(s);
                    out.push_back(wxString::FromUTF8(s.c_str()));
                }
            }
        }
        FcFontSetDestroy(fs);
    }
    FcObjectSetDestroy(os);
    FcPatternDestroy(pat);
    FcConfigDestroy(cfg);
    return out;
}

wxFont wxSystemSettings::GetFont(int index)
{
    (void)index;
    // 系统默认界面字体：此前返回族名空的 DEFAULT，fontconfig 会落到 sans-serif
    // （DejaVu 一类），中文观感与系统界面差很远。实现见 SdlCompatCore.cpp。
    return plat::system_ui_font();
}

int wxSystemSettings::GetMetric(int index)
{
    if (index == wxSYS_VSCROLL_X) return 17;
    return 0;
}

wxString wxControlBase::Ellipsize(const wxString& label, const wxDC& dc, int mode, int maxWidth)
{
    (void)mode;
    if (maxWidth <= 0) return wxEmptyString;
    if (dc.GetTextExtent(label).x <= maxWidth) return label;
    const wxString ell(wxUniChar(0x2026));
    const std::wstring& s = label.wstr();
    size_t lo = 0, hi = s.size();
    wxString best;
    while (lo <= hi) {
        const size_t mid = (lo + hi) / 2;
        wxString cand(s.substr(0, mid) + ell.wstr());
        if (dc.GetTextExtent(cand).x <= maxWidth) {
            best = cand;
            lo = mid + 1;
        } else {
            if (mid == 0) break;
            hi = mid - 1;
        }
    }
    return best;
}

// ---- plat 导出（测试用钩子）----

long long plat::take_measure_cache_misses() { return g_measure_misses.exchange(0); }
