#include "SvgCache.h"

#include <lunasvg.h>
#include <algorithm>
#include <cctype>
#include <cstring>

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

std::string color_hex(const std::string& css)
{
    if (css.empty()) return "black";
    return css;
}

} // namespace

std::uint64_t SvgCache::load(const std::string& code)
{
    if (code.empty() || code.size() > 8u * 1024u * 1024u) return 0;
    auto doc = lunasvg::Document::loadFromData(code.data(), code.size());
    if (!doc) return 0;

    Entry e;
    e.code = code;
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
