#include "SvgCache.h"

#include "SdlFont.h"
#include "../Platform/Platform.h"

#include <lunasvg.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <system_error>
#include <vector>

namespace render {

SvgCache::~SvgCache() = default;

void delete_svg_document(lunasvg::Document* doc) { delete doc; }

void argb_premul_to_rgba(const std::uint8_t* src, std::size_t pixels, std::uint8_t* dst)
{
    for (std::size_t i = 0; i < pixels; ++i)
    {
        const unsigned a = src[i * 4u + 3u];
        std::uint8_t* d = dst + i * 4u;
        if (a == 0u)
        {
            d[0] = d[1] = d[2] = d[3] = 0;
            continue;
        }
        d[0] = static_cast<std::uint8_t>(std::min(255u, src[i * 4u + 2u] * 255u / a));
        d[1] = static_cast<std::uint8_t>(std::min(255u, src[i * 4u + 1u] * 255u / a));
        d[2] = static_cast<std::uint8_t>(std::min(255u, src[i * 4u + 0u] * 255u / a));
        d[3] = static_cast<std::uint8_t>(a);
    }
}

namespace {

std::string lower_ascii(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string raster_key(std::uint64_t id, int w, int h, const std::string& color)
{
    return std::to_string(id) + "|" + std::to_string(w) + "x" + std::to_string(h) + "|" + color;
}

// 把 litehtml 的 web_color::to_string() 结果规范成 lunasvg 认得的 CSS 颜色。
// 关键：litehtml 输出的是**不带 # 的十六进制**（如 "A33327FF" / "A33327"），
// 直接塞进 stroke="…" 是非法颜色 → 该图元不画，整张图变成空图（尺寸正常、
// alpha 全 0，这正是错误页标记「零墨迹」的根因）。这里补 # 并丢掉 alpha：
// 主题色都是不透明的，#RRGGBB 足够，且避免 8 位十六进制的兼容性差异。
std::string color_hex(const std::string& css)
{
    if (css.empty()) return "black";
    const bool all_hex = css.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
    if (all_hex) {
        if (css.size() == 8) return "#" + css.substr(0, 6);   // RRGGBBAA → #RRGGBB
        if (css.size() == 6) return "#" + css;                // RRGGBB   → #RRGGBB
    }
    if (css.front() == '#') return css;
    // 具名色 / rgb() / 其它合法形式原样透传；认不出的退回黑色，至少能画出图形轮廓。
    const bool named = css.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") == std::string::npos;
    if (named || css.rfind("rgb", 0) == 0) return css;
    return "black";
}

// ---- SVG 内 <text> 的字体面（P1）----

std::once_flag g_font_once;
std::size_t g_font_faces = 0;
bool g_fonts_ready = false;

// plutovg 的 font_face 只保存数据指针、不复制字节，所以字体数据必须与进程同寿。
// 同一份字节可以被多个族名共享（每个 face 只是一个 stbtt info + 字形缓存）。
std::vector<std::vector<std::uint8_t>> g_font_keep;

std::string font_dir_or_default(const std::string& given)
{
    std::string dir = given;
    if (dir.empty())
    {
        if (const char* env = std::getenv("SIMPLEADER_FONT_DIR"); env && *env) dir = env;
    }
    if (dir.empty()) dir = plat::exe_dir() + "fonts/";
    if (!dir.empty() && dir.back() != '/' && dir.back() != '\\') dir.push_back('/');
    return dir;
}

bool read_font(const std::string& path, std::vector<std::uint8_t>& out)
{
    std::error_code ec;
    if (!std::filesystem::exists(plat::fs_path_from_utf8(path), ec)) return false;
    std::ifstream f(plat::fs_path_from_utf8(path), std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return !out.empty();
}

void add_faces(const std::vector<std::uint8_t>& bytes,
               const char* const* families, std::size_t count, bool bold, bool italic)
{
    for (std::size_t i = 0; i < count; ++i)
    {
        if (lunasvg_add_font_face_from_data(families[i], bold, italic,
                                            bytes.data(), bytes.size(), nullptr, nullptr))
            ++g_font_faces;
    }
}

// 数学族名：与 MathElement / SdlMetrics 的族名一致，走自带 STIX。
const char* const kMathFamilies[] = {"STIXGeneral", "STIX Two Math"};
// 中文族名：SVG 里常见写法（中英混排都能画，实测 CJK 面覆盖拉丁）。
const char* const kCjkFamilies[] = {"Microsoft YaHei", "微软雅黑", "SimSun", "宋体",
                                    "SimHei", "黑体", "Noto Sans CJK SC",
                                    "Source Han Sans SC", "PingFang SC"};
// 通用/回退族名：先挂 STIX，再挂 CJK（同族名后注册者胜，实测），
// 这样「不写 font-family」「serif」「Arial」这类都能出字且中英混排不缺字。
const char* const kGenericFamilies[] = {"Times New Roman", "Arial", "Helvetica",
                                        "serif", "sans-serif"};

} // namespace

std::size_t init_fonts(const std::string& font_dir)
{
    static const std::string first_dir = font_dir;
    std::call_once(g_font_once, [] {
        const std::string dir = font_dir_or_default(first_dir);

        static const struct { const char* file; bool bold; bool italic; } kStix[] = {
            {"STIXGeneral-Regular.otf", false, false},
            {"STIXGeneral-Italic.otf", false, true},
            {"STIXGeneral-Bold.otf", true, false},
            {"STIXGeneral-BoldItalic.otf", true, true},
        };
        constexpr std::size_t kStixCount = sizeof(kStix) / sizeof(kStix[0]);

        g_font_keep.reserve(kStixCount + 1);
        for (const auto& spec : kStix)
        {
            std::vector<std::uint8_t> bytes;
            if (!read_font(dir + spec.file, bytes)) continue;
            g_font_keep.push_back(std::move(bytes));
            const std::vector<std::uint8_t>& kept = g_font_keep.back();
            add_faces(kept, kMathFamilies, sizeof(kMathFamilies) / sizeof(kMathFamilies[0]),
                      spec.bold, spec.italic);
            add_faces(kept, kGenericFamilies, sizeof(kGenericFamilies) / sizeof(kGenericFamilies[0]),
                      spec.bold, spec.italic);
        }

        // CJK：<exe>/fonts/ 里没有自带 CJK 面，问 fontconfig 要一个真实文件路径。
        // 只取 index 0（ttc 的第一个面），lunasvg 的公开接口不支持 ttc 索引。
        std::vector<std::uint8_t> cjk_bytes;
        for (const char* family : {"Microsoft YaHei", "SimSun", "Noto Sans CJK SC", "Source Han Sans SC"})
        {
            std::string file;
            int index = 0;
            if (!sdl_detail::font_library().match_system(family, false, false, file, index)) continue;
            if (read_font(file, cjk_bytes)) break;
        }
        if (!cjk_bytes.empty())
        {
            g_font_keep.push_back(std::move(cjk_bytes));
            const std::vector<std::uint8_t>& kept = g_font_keep.back();
            // 四个字重位全注册：plutovg 按 (bold, italic) 选最近的 face，
            // 只注册 regular 会让粗体 CJK 落到 STIX（无 CJK 字形 → 空白）。
            for (int b = 0; b < 2; ++b)
                for (int i = 0; i < 2; ++i)
                {
                    add_faces(kept, kCjkFamilies, sizeof(kCjkFamilies) / sizeof(kCjkFamilies[0]),
                              b != 0, i != 0);
                    add_faces(kept, kGenericFamilies, sizeof(kGenericFamilies) / sizeof(kGenericFamilies[0]),
                              b != 0, i != 0);
                }
        }

        g_fonts_ready = g_font_faces > 0;
        // 静默降级是这类问题的温床：一个面都没注册上时，书内 SVG 的文字会回到
        // 「空白且无任何提示」。打一条一次性警告（进程内只此一条），不影响其余渲染。
        if (!g_fonts_ready)
            std::fprintf(stderr, "[svg] font face unavailable: %s\n", dir.c_str());
    });
    return g_font_faces;
}

bool fonts_ready()
{
    init_fonts();
    return g_fonts_ready;
}

std::string normalize_svg_namespace(const std::string& markup)
{
    if (markup.find("svg:") == std::string::npos) return markup;
    std::string out;
    out.reserve(markup.size());
    for (std::size_t i = 0; i < markup.size();)
    {
        if (markup[i] == '<')
        {
            out.push_back(markup[i++]);
            if (i < markup.size() && markup[i] == '/') out.push_back(markup[i++]);
            // 只剥标签名首位的 "svg:"：`<svg:svg>`/`</svg:image>` 会命中，
            // 属性值里的 "svg:"（如 xmlns 声明）不在这个位置，不受影响。
            if (markup.compare(i, 4, "svg:") == 0 && i + 4 < markup.size() &&
                std::isalpha(static_cast<unsigned char>(markup[i + 4])))
            {
                i += 4;
            }
            continue;
        }
        out.push_back(markup[i++]);
    }
    return out;
}

std::uint64_t SvgCache::load(const std::string& code)
{
    if (!g_fonts_ready) init_fonts();
    if (code.empty() || code.size() > 8u * 1024u * 1024u) return 0;
    const std::string normalized = normalize_svg_namespace(code);
    auto doc = lunasvg::Document::loadFromData(normalized.data(), normalized.size());
    if (!doc) return 0;

    Entry e;
    e.code = normalized;
    e.iw = doc->width();
    e.ih = doc->height();
    if (!(e.iw > 0.0f) || !(e.ih > 0.0f))
    {
        // 无 intrinsic 尺寸：按 CSS 默认替换尺寸 300x150
        e.iw = 300.0f;
        e.ih = 150.0f;
    }
    e.doc.reset(doc.release());

    const std::uint64_t id = next_id_++;
    doc_bytes_ += e.code.size();
    docs_.emplace(id, std::move(e));
    doc_order_.push_back(id);
    // 文档本身有界：内联 SVG 大量出现时不无限驻留（光栅缓存另有字节预算）。
    constexpr std::size_t kMaxDocs = 1024;
    while (docs_.size() > kMaxDocs && !doc_order_.empty())
    {
        const std::uint64_t old = doc_order_.front();
        doc_order_.pop_front();
        auto oit = docs_.find(old);
        if (oit == docs_.end()) continue;
        doc_bytes_ -= std::min(doc_bytes_, oit->second.code.size());
        docs_.erase(oit);
        // 同步丢弃该文档的已栅格结果，避免悬空引用（id 不再被绘制）。
        const std::string prefix = std::to_string(old) + "|";
        for (auto rit = rasters_.begin(); rit != rasters_.end();)
        {
            if (rit->first.compare(0, prefix.size(), prefix) == 0)
            {
                bytes_ -= std::min(bytes_, rit->second.bytes());
                rit = rasters_.erase(rit);
            }
            else
            {
                ++rit;
            }
        }
    }
    return id;
}

bool SvgCache::size(std::uint64_t id, int& w, int& h) const
{
    auto it = docs_.find(id);
    if (it == docs_.end()) return false;
    w = static_cast<int>(it->second.iw + 0.5f);
    h = static_cast<int>(it->second.ih + 0.5f);
    if (w <= 0 || h <= 0) return false;
    return true;
}

const SvgCache::Raster* SvgCache::render(std::uint64_t id, int box_w, int box_h,
                                         const std::string& css_color)
{
    auto it = docs_.find(id);
    if (it == docs_.end() || box_w <= 0 || box_h <= 0) return nullptr;

    const std::string color = color_hex(css_color);
    const float sx = static_cast<float>(box_w) / it->second.iw;
    const float sy = static_cast<float>(box_h) / it->second.ih;
    const float scale = std::min(sx, sy);
    int w = static_cast<int>(it->second.iw * scale + 0.5f);
    int h = static_cast<int>(it->second.ih * scale + 0.5f);
    if (w <= 0 || h <= 0) return nullptr;
    // 上限：单张位图 ≤ 32MP，避免超大 SVG 拖垮内存
    const long long px = static_cast<long long>(w) * h;
    if (px > 32ll * 1024 * 1024) return nullptr;

    const std::string key = raster_key(id, w, h, color);
    auto rit = rasters_.find(key);
    if (rit != rasters_.end()) return &rit->second;

    const std::string code = replace_current_color(it->second.code, color);
    auto doc = lunasvg::Document::loadFromData(code.data(), code.size());
    if (!doc) return nullptr;
    auto bmp = doc->renderToBitmap(w, h);
    if (!bmp.valid() || bmp.width() <= 0 || bmp.height() <= 0) return nullptr;

    Raster r;
    r.width = static_cast<int>(bmp.width());
    r.height = static_cast<int>(bmp.height());
    r.color = color;
    const std::size_t n = static_cast<std::size_t>(r.width) * r.height;
    // lunasvg 输出 ARGB32 预乘（小端字节序 B,G,R,A）；IRenderTarget::draw_image_rgba
    // 需要直通 RGBA，这里逐像素反预乘并换通道，避免颜色偏蓝、半透明发暗。
    const std::uint8_t* src = bmp.data();
    r.rgba.resize(n * 4u);
    argb_premul_to_rgba(src, n, r.rgba.data());

    bytes_ += r.bytes();
    order_.push_back(key);
    rasters_.emplace(key, std::move(r));
    evict();
    return &rasters_.find(key)->second;
}

void SvgCache::clear()
{
    docs_.clear();
    doc_order_.clear();
    doc_bytes_ = 0;
    rasters_.clear();
    order_.clear();
    bytes_ = 0;
}

void SvgCache::evict()
{
    while (bytes_ > budget_ && !order_.empty())
    {
        auto it = rasters_.find(order_.front());
        if (it != rasters_.end())
        {
            bytes_ -= it->second.bytes();
            rasters_.erase(it);
        }
        order_.pop_front();
    }
}

std::string SvgCache::replace_current_color(const std::string& code, const std::string& color)
{
    // 大小写不敏感的整词替换 currentColor；只在有该关键字时才复制。
    if (code.find("currentColor") == std::string::npos &&
        lower_ascii(code).find("currentcolor") == std::string::npos)
        return code;

    std::string out;
    out.reserve(code.size() + 32);
    std::size_t i = 0;
    while (i < code.size())
    {
        if (i + 12 <= code.size())
        {
            std::string word = code.substr(i, 12);
            if (lower_ascii(word) == "currentcolor")
            {
                out += color;
                i += 12;
                continue;
            }
        }
        out.push_back(code[i]);
        ++i;
    }
    return out;
}

} // namespace render
