#include "PDFMetadata.h"

#include <tinyxml2.h>

#include <cstdint>

#include "PDFResolver.h"
#include "PDFXref.h"

namespace pdfdoc {

namespace {

void append_utf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

std::string decode_utf16be(const std::string& s, std::size_t start) {
    std::string out;
    std::size_t i = start;
    while (i + 1 < s.size()) {
        const uint32_t u = (static_cast<uint8_t>(s[i]) << 8) | static_cast<uint8_t>(s[i + 1]);
        i += 2;
        if (u >= 0xD800 && u <= 0xDBFF && i + 1 < s.size()) {
            const uint32_t lo = (static_cast<uint8_t>(s[i]) << 8) | static_cast<uint8_t>(s[i + 1]);
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                i += 2;
                append_utf8(out, 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00));
                continue;
            }
        }
        if (u != 0) append_utf8(out, u);
    }
    return out;
}

const tinyxml2::XMLElement* find_named(const tinyxml2::XMLElement* el, const char* name) {
    if (!el) return nullptr;
    if (el->Name() && std::string(el->Name()) == name) return el;
    for (const tinyxml2::XMLElement* c = el->FirstChildElement(); c; c = c->NextSiblingElement()) {
        if (const tinyxml2::XMLElement* hit = find_named(c, name)) return hit;
    }
    return nullptr;
}

// 按"局部名"匹配（忽略命名空间前缀）：<li> 常写作 <rdf:li>。
const tinyxml2::XMLElement* find_local(const tinyxml2::XMLElement* el, const char* local) {
    if (!el) return nullptr;
    if (el->Name()) {
        const std::string n = el->Name();
        const std::size_t c = n.rfind(':');
        if (n == local || (c != std::string::npos && n.substr(c + 1) == local)) return el;
    }
    for (const tinyxml2::XMLElement* c = el->FirstChildElement(); c; c = c->NextSiblingElement()) {
        if (const tinyxml2::XMLElement* hit = find_local(c, local)) return hit;
    }
    return nullptr;
}

std::string xmp_text(const tinyxml2::XMLElement* root, const char* container) {
    const tinyxml2::XMLElement* el = find_named(root, container);
    if (!el) return {};
    const tinyxml2::XMLElement* li = find_local(el, "li");
    if (!li && el->GetText()) return el->GetText();
    return li && li->GetText() ? std::string(li->GetText()) : std::string();
}

}  // namespace

std::string pdf_decode_string_bytes(const std::string& s) {
    if (s.size() >= 2 && static_cast<uint8_t>(s[0]) == 0xFE && static_cast<uint8_t>(s[1]) == 0xFF) {
        return decode_utf16be(s, 2);
    }
    if (s.size() >= 3 && static_cast<uint8_t>(s[0]) == 0xEF && static_cast<uint8_t>(s[1]) == 0xBB &&
        static_cast<uint8_t>(s[2]) == 0xBF) {
        return s.substr(3);
    }
    // PDFDocEncoding 近似：<0x80 ASCII 原样，其余按 Latin-1 转 UTF-8。
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (c < 0x80) out.push_back(static_cast<char>(c));
        else append_utf8(out, c);
    }
    return out;
}

std::string pdf_decode_text_string(const PDFValue& v) {
    if (!v.is_string()) return {};
    return pdf_decode_string_bytes(v.s);
}

void pdf_read_metadata(PDFResolver& resolver, const PDFXref& xref, const PDFValue* catalog,
                       PDFMetadata& out) {
    out = PDFMetadata{};
    if (const PDFValue* info_ref = xref.trailer("Info"); info_ref) {
        auto info = resolver.deref(info_ref);
        if (info && info->is_dict()) {
            auto get = [&](const char* key) -> std::string {
                const PDFValue* v = info->find(key);
                return v ? pdf_decode_text_string(*v) : std::string();
            };
            out.title = get("Title");
            out.author = get("Author");
            out.subject = get("Subject");
            out.creator = get("Creator");
            out.producer = get("Producer");
        }
    }
    if (catalog && catalog->is_dict()) {
        if (const PDFValue* meta = catalog->find("Metadata"); meta) {
            auto m = resolver.deref(meta);
            if (m && m->is_stream()) {
                std::vector<uint8_t> bytes;
                std::string stopped, err;
                if (resolver.decode_stream(*m, bytes, &stopped, &err) && stopped.empty()) {
                    std::string xml(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                    // XMP 的 <?xpacket ...?> 处理指令会干扰解析器：先剥掉
                    for (;;) {
                        const std::size_t b = xml.find("<?xpacket");
                        if (b == std::string::npos) break;
                        const std::size_t e = xml.find("?>", b);
                        if (e == std::string::npos) break;
                        xml.erase(b, e + 2 - b);
                    }
                    tinyxml2::XMLDocument doc;
                    if (doc.Parse(xml.c_str(), xml.size()) == tinyxml2::XML_SUCCESS) {
                        out.has_xmp = true;
                        if (out.title.empty()) out.title = xmp_text(doc.RootElement(), "dc:title");
                        if (out.author.empty()) out.author = xmp_text(doc.RootElement(), "dc:creator");
                    }
                }
            }
        }
    }
}

}  // namespace pdfdoc
