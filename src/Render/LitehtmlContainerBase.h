// LitehtmlContainerBase.h —— litehtml 容器公共基类（架构债「容器基类抽取」首块）。
//
// 目前承载原生内联 SVG 的三钩子（解析/尺寸/绘制 + 位图缓存），供阅读容器、
// HtmlPanel、Headless 共用，避免三处重复。后续字体/图片/裁剪等公共实现可继续上移。
#pragma once

#include "LitehtmlClip.h"
#include "RenderInterfaces.h"
#include "SvgCache.h"
#include "TextBreak.h"
#include "litehtml/document_container.h"
#include "litehtml/utf8_strings.h"

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>

namespace render {

class LitehtmlContainerBase : public litehtml::document_container
{
public:
    litehtml::uint_ptr svg_load(const char* code) override
    {
        if (!code || !*code) return 0;
        return static_cast<litehtml::uint_ptr>(svg_cache_.load(code));
    }

    // 中文避头尾断行：litehtml 默认实现把收尾标点（，。」等）切成独立词元，
    // 断行器可以把它们放到行首。这里换成保持「可断点合法」的切分（详见 TextBreak.h）。
    void split_text(const char* text, const std::function<void(const char*)>& on_word,
                    const std::function<void(const char*)>& on_space) override
    {
        split_text_kinsoku(text, on_word, on_space);
    }

    // CSS text-transform：此前各容器均为空实现（属性解析后实际无效）。
    void transform_text(std::string& text, litehtml::text_transform tt) override
    {
        if (text.empty() || tt == litehtml::text_transform_none) return;
        const litehtml::utf8_to_utf32 conv(text);
        const char32_t* s = static_cast<const char32_t*>(conv);
        auto upper_cp = [](char32_t c) -> char32_t {
            if (c >= U'a' && c <= U'z') return c - 32;
            if ((c >= 0xE0 && c <= 0xF6) || (c >= 0xF8 && c <= 0xFE)) return c - 32;
            if (c >= 0x3B1 && c <= 0x3C9) return c == 0x3C2 ? 0x3A3 : c - 32;
            if (c >= 0x430 && c <= 0x44F) return c - 32;
            if (c == 0x451) return 0x401;
            if (c >= 0xFF41 && c <= 0xFF5A) return c - 32;
            return c;
        };
        auto lower_cp = [](char32_t c) -> char32_t {
            if (c >= U'A' && c <= U'Z') return c + 32;
            if ((c >= 0xC0 && c <= 0xD6) || (c >= 0xD8 && c <= 0xDE)) return c + 32;
            if (c >= 0x391 && c <= 0x3A9) return c + 32;
            if (c >= 0x410 && c <= 0x42F) return c + 32;
            if (c == 0x401) return 0x451;
            if (c >= 0xFF21 && c <= 0xFF3A) return c + 32;
            return c;
        };
        auto is_word_cp = [](char32_t c) {
            if (c < 0x80) return (c >= U'0' && c <= U'9') || (c >= U'A' && c <= U'Z') ||
                                 (c >= U'a' && c <= U'z');
            return (c >= 0xC0 && c <= 0x24F) || (c >= 0x370 && c <= 0x3FF) ||
                   (c >= 0x410 && c <= 0x44F) || (c >= 0x4E00 && c <= 0x9FFF) ||
                   (c >= 0xFF10 && c <= 0xFF5A);
        };
        std::u32string out;
        bool word_start = true;
        for (const char32_t* p = s; *p; ++p) {
            const char32_t c = *p;
            if (tt == litehtml::text_transform_uppercase) {
                out.push_back(upper_cp(c));
            } else if (tt == litehtml::text_transform_lowercase) {
                out.push_back(lower_cp(c));
            } else if (tt == litehtml::text_transform_capitalize) {
                if (word_start && is_word_cp(c)) {
                    out.push_back(upper_cp(c));
                    word_start = false;
                } else {
                    out.push_back(c);
                    if (!is_word_cp(c)) word_start = true;
                }
            } else {
                out.push_back(c);
            }
        }
        text = litehtml::utf32_to_utf8(out).c_str();
    }

    litehtml::size svg_size(litehtml::uint_ptr id) override
    {
        litehtml::size sz{0, 0};
        int w = 0, h = 0;
        if (svg_cache_.size(static_cast<std::uint64_t>(id), w, h)) {
            sz.width = static_cast<litehtml::pixel_t>(w);
            sz.height = static_cast<litehtml::pixel_t>(h);
        }
        // 诊断（SR_SVG_TRACE=1）：尺寸来源。0×0 说明 intrinsic 尺寸没拿到，
        // 替换元素会被排成 0 宽高，draw 里 pos.width>0 不成立 → 零墨迹。
        static bool traced_size = false;
        if (!traced_size && std::getenv("SR_SVG_TRACE")) {
            traced_size = true;
            std::fprintf(stderr, "[svg] svg_size id=%llu -> %dx%d\n",
                         static_cast<unsigned long long>(id), w, h);
        }
        return sz;
    }

    void svg_draw(litehtml::uint_ptr, litehtml::uint_ptr id, const litehtml::position& pos,
                  const litehtml::web_color& color, const litehtml::svg_paint& /*fill*/,
                  const litehtml::clipping* clip) override
    {
        IRenderTarget* rt = svg_target();
        if (!rt) return;
        ScopedClip clip_scope(rt, clip);
        const SvgCache::Raster* r = svg_cache_.render(
            static_cast<std::uint64_t>(id),
            static_cast<int>(pos.width), static_cast<int>(pos.height), color.to_string());
        if (!r) return;
        const float ox = static_cast<float>(pos.x) + (static_cast<float>(pos.width) - r->width) * 0.5f;
        const float oy = static_cast<float>(pos.y) + (static_cast<float>(pos.height) - r->height) * 0.5f;
        rt->draw_image_rgba(ox, oy, static_cast<float>(r->width), static_cast<float>(r->height),
                            r->rgba.data(), static_cast<std::size_t>(r->width) * 4u,
                            static_cast<int>(r->height));
    }

protected:
    // 图片 id 表：上游 97a0c1ba 起 load_image() 返回 uint_ptr id，get_image_size()/draw_image()
    // 收 id 而不是 (src, baseurl)。键与既有图片缓存同源（"base|src"），锁内取值保证跨线程安全。
    litehtml::uint_ptr register_image(const std::string& key)
    {
        std::lock_guard<std::mutex> lk(image_mutex_);
        auto it = image_ids_.find(key);
        if (it != image_ids_.end()) return it->second;
        const litehtml::uint_ptr id = image_next_id_++;
        image_ids_.emplace(key, id);
        image_urls_.emplace(id, key);
        return id;
    }

    std::string image_key(litehtml::uint_ptr id) const
    {
        std::lock_guard<std::mutex> lk(image_mutex_);
        auto it = image_urls_.find(id);
        return it == image_urls_.end() ? std::string() : it->second;
    }

    // 图片键：与各容器既有的 "base|src" 缓存键一致。
    static std::string make_image_key(const std::string& src, const std::string& baseurl)
    {
        return (baseurl.empty() ? std::string() : baseurl) + "|" + src;
    }

    static std::string key_src(const std::string& key)
    {
        const std::size_t bar = key.find('|');
        return bar == std::string::npos ? key : key.substr(bar + 1);
    }

    static std::string key_base(const std::string& key)
    {
        const std::size_t bar = key.find('|');
        return bar == std::string::npos ? std::string() : key.substr(0, bar);
    }

    virtual IRenderTarget* svg_target() = 0;

    SvgCache svg_cache_;

    mutable std::mutex                                   image_mutex_;
    std::unordered_map<std::string, litehtml::uint_ptr>  image_ids_;
    std::unordered_map<litehtml::uint_ptr, std::string>  image_urls_;
    litehtml::uint_ptr                                   image_next_id_ = 1;
};

} // namespace render
