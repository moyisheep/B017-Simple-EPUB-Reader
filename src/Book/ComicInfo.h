#ifndef BOOK_COMIC_INFO_H
#define BOOK_COMIC_INFO_H

// ComicInfo.xml 解析（Anansi 漫画元数据约定，CBZ/CBR 内的可选文件）。
//
// 只读我们真正会用到的字段：Manga（阅读方向）、Series/Volume/Number（系列与卷号）、
// Title、PageCount。解析用标签级扫描而不是引入 XML 解析器：ComicInfo.xml 是固定
// 结构的扁平文档，字段量少，值里也不含嵌套标签；对畸形/缺字段一律宽松处理
// （解析失败 = 没有元数据，绝不影响开书）。
//
// 头文件不依赖 wx/平台层，可被 Book 各格式与测试直接包含。

#include "Book.h"
#include "TextUtil.h"
#include "../Platform/Platform.h"

#include <cctype>
#include <cstdlib>
#include <string>

namespace bookutil {

// 轻量 UTF-8 结构校验（只看序列形态，不做码点合法性审查）：ComicInfo.xml 绝大多数
// 是 UTF-8，少数旧工具按本地代码页写出，此时按 ACP 兜底转码。
inline bool comic_xml_is_utf8(const std::string& s) {
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        size_t n = 1;
        if (c < 0x80) n = 1;
        else if ((c & 0xE0) == 0xC0) n = 2;
        else if ((c & 0xF0) == 0xE0) n = 3;
        else if ((c & 0xF8) == 0xF0) n = 4;
        else return false;
        if (i + n > s.size()) return false;
        for (size_t k = 1; k < n; ++k)
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
        i += n;
    }
    return true;
}

inline std::string comic_xml_to_utf8(const std::string& raw) {
    if (comic_xml_is_utf8(raw)) return raw;
    return plat::acp_to_utf8(raw.data(), raw.size());
}

// 取 <tag>…</tag> 的文本（去首尾空白，处理 CDATA 之外的常见转义）。
inline std::string comic_xml_tag(const std::string& xml, const std::string& tag) {
    const std::string open = "<" + tag;
    size_t p = xml.find(open);
    if (p == std::string::npos) return {};
    // 跳过带属性的开标签（<Manga ...>）到 '>'
    const size_t gt = xml.find('>', p);
    if (gt == std::string::npos) return {};
    const std::string close = "</" + tag + ">";
    const size_t e = xml.find(close, gt + 1);
    if (e == std::string::npos) return {};
    std::string v = xml.substr(gt + 1, e - gt - 1);
    // 去 CDATA 包装
    const size_t cdata = v.find("<![CDATA[");
    if (cdata != std::string::npos) {
        const size_t cend = v.find("]]>", cdata);
        v = v.substr(cdata + 9, (cend == std::string::npos) ? std::string::npos
                                                            : cend - cdata - 9);
    }
    return bookutil::trim_str(v);
}

// 解析 ComicInfo.xml 文本（UTF-8）。返回 false 表示没有可用字段。
inline bool parse_comic_info(const std::string& xml_utf8, BookComicInfo& out) {
    if (xml_utf8.empty()) return false;
    // 标签大小写按约定固定；容错时同时试首字母大写与小写
    auto tag = [&](const char* name) {
        std::string v = comic_xml_tag(xml_utf8, name);
        if (!v.empty()) return v;
        std::string lower(name);
        for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return comic_xml_tag(xml_utf8, lower);
    };
    BookComicInfo info;
    info.series = tag("Series");
    info.title = tag("Title");
    info.number = tag("Number");
    info.volume = tag("Volume");
    const std::string pages = tag("PageCount");
    if (!pages.empty()) info.page_count = std::atoi(pages.c_str());
    const std::string manga = tag("Manga");
    if (manga == "YesAndRightToLeft") info.manga_hint = 1;
    else if (manga == "YesAndLeftToRight") info.manga_hint = -1;
    // YesAndRightToLeft.Country 之类不常见写法：前缀匹配兜底
    else if (manga.rfind("YesAndRightToLeft", 0) == 0) info.manga_hint = 1;
    else if (manga.rfind("YesAndLeftToRight", 0) == 0) info.manga_hint = -1;
    info.present = !info.series.empty() || !info.title.empty() || !info.number.empty() ||
                   !info.volume.empty() || info.page_count > 0 || info.manga_hint != 0;
    if (!info.present) return false;
    out = std::move(info);
    return true;
}

}  // namespace bookutil

#endif  // BOOK_COMIC_INFO_H
