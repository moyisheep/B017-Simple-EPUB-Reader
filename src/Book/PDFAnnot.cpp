#include "PDFAnnot.h"

#include <algorithm>
#include <functional>
#include <utility>

#include "PDFPages.h"
#include "PDFResolver.h"

namespace pdfdoc {

namespace {

bool read_rect(PDFResolver& resolver, const PDFValue* v, double& x0, double& y0, double& x1,
               double& y1) {
    if (!v) return false;
    std::shared_ptr<const PDFValue> a = resolver.deref(v);
    if (!a || !a->is_array() || a->arr.size() < 4) return false;
    for (int k = 0; k < 4; ++k) {
        if (!a->arr[static_cast<std::size_t>(k)].is_number()) return false;
    }
    x0 = a->arr[0].number();
    y0 = a->arr[1].number();
    x1 = a->arr[2].number();
    y1 = a->arr[3].number();
    if (x1 < x0) std::swap(x0, x1);
    if (y1 < y0) std::swap(y0, y1);
    return true;
}

}  // namespace

namespace {

// PDF 文本串 → UTF-8：带 BOM 按 UTF-16BE 解码，否则按字节透传（PDFDocEncoding 与 ASCII 兼容）。
std::string pdf_text_string(const PDFValue* v) {
    if (!v || !v->is_string()) return std::string();
    const std::string& s = v->s;
    if (s.size() < 2 || static_cast<uint8_t>(s[0]) != 0xFE || static_cast<uint8_t>(s[1]) != 0xFF) {
        return s;
    }
    std::string out;
    for (std::size_t i = 2; i + 1 < s.size(); i += 2) {
        uint32_t cp = (static_cast<uint32_t>(static_cast<uint8_t>(s[i])) << 8) |
                      static_cast<uint32_t>(static_cast<uint8_t>(s[i + 1]));
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 3 < s.size()) {
            const uint32_t lo = (static_cast<uint32_t>(static_cast<uint8_t>(s[i + 2])) << 8) |
                                static_cast<uint32_t>(static_cast<uint8_t>(s[i + 3]));
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                i += 2;
            }
        }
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
    return out;
}

}  // namespace

std::vector<PDFLink> pdf_collect_page_links(const PDFValue* page_dict, PDFPages& pages,
                                            PDFResolver& resolver) {
    std::vector<PDFLink> out;
    if (!page_dict) return out;
    std::shared_ptr<const PDFValue> annots;
    if (const PDFValue* anv = page_dict->find("Annots")) annots = resolver.deref(anv);
    if (!annots || !annots->is_array()) return out;
    std::shared_ptr<const PDFValue> catalog = pages.catalog();
    std::function<int(const PDFValue*)> resolve = [&](const PDFValue* dest) -> int {
        std::shared_ptr<const PDFValue> d = resolver.deref(dest);
        if (!d) return -1;
        if (d->is_array() && !d->arr.empty()) {
            const PDFValue& first = d->arr[0];
            if (first.is_ref()) return pages.index_of_page_object(static_cast<int>(first.i));
            if (first.is_number()) return static_cast<int>(first.to_int());
            return -1;
        }
        if (!d->is_name() && !d->is_string()) return -1;
        if (!catalog) return -1;
        const std::string key = d->s;
        // Catalog /Dests 字典：名字 -> 目标数组或带 /D 的字典。
        if (const PDFValue* dv = catalog->find("Dests")) {
            std::shared_ptr<const PDFValue> dd = resolver.deref(dv);
            if (dd && dd->is_dict()) {
                if (const PDFValue* e = dd->find(key)) {
                    std::shared_ptr<const PDFValue> ed = resolver.deref(e);
                    if (ed && ed->is_dict()) {
                        if (const PDFValue* ddv = ed->find("D")) return resolve(ddv);
                        return -1;
                    }
                    return resolve(e);
                }
            }
        }
        // /Names /Dests 名字树：/Names 数组里的 (key, dest) 成对出现，线性扫描（节点上限 4096）。
        if (const PDFValue* nv = catalog->find("Names")) {
            std::shared_ptr<const PDFValue> nd = resolver.deref(nv);
            if (nd && nd->is_dict()) {
                if (const PDFValue* dv = nd->find("Dests")) {
                    std::vector<std::shared_ptr<const PDFValue>> stack;
                    stack.push_back(resolver.deref(dv));
                    int guard = 0;
                    while (!stack.empty() && ++guard < 4096) {
                        std::shared_ptr<const PDFValue> node = stack.back();
                        stack.pop_back();
                        if (!node || !node->is_dict()) continue;
                        if (const PDFValue* names = node->find("Names")) {
                            std::shared_ptr<const PDFValue> na = resolver.deref(names);
                            if (na && na->is_array()) {
                                for (std::size_t i = 0; i + 1 < na->arr.size(); i += 2) {
                                    if (na->arr[i].is_string() && na->arr[i].s == key) {
                                        return resolve(&na->arr[i + 1]);
                                    }
                                }
                            }
                        }
                        if (const PDFValue* kids = node->find("Kids")) {
                            std::shared_ptr<const PDFValue> ka = resolver.deref(kids);
                            if (ka && ka->is_array()) {
                                for (const PDFValue& k : ka->arr) stack.push_back(resolver.deref(&k));
                            }
                        }
                    }
                }
            }
        }
        return -1;
    };
    const std::size_t kMaxLinks = 256;
    for (std::size_t i = 0; i < annots->arr.size() && i < kMaxLinks; ++i) {
        std::shared_ptr<const PDFValue> annot = resolver.deref(&annots->arr[i]);
        if (!annot || !annot->is_dict() || annot->name_of("Subtype") != "Link") continue;
        double rx0 = 0, ry0 = 0, rx1 = 0, ry1 = 0;
        if (!read_rect(resolver, annot->find("Rect"), rx0, ry0, rx1, ry1)) continue;
        PDFLink link;
        link.x0 = static_cast<float>(rx0);
        link.y0 = static_cast<float>(ry0);
        link.x1 = static_cast<float>(rx1);
        link.y1 = static_cast<float>(ry1);
        if (const PDFValue* dv = annot->find("Dest")) link.target_page = resolve(dv);
        if (const PDFValue* av = annot->find("A")) {
            std::shared_ptr<const PDFValue> act = resolver.deref(av);
            if (act && act->is_dict()) {
                const std::string s = act->name_of("S");
                if (s == "URI") {
                    if (const PDFValue* uv = act->find("URI")) {
                        std::shared_ptr<const PDFValue> u = resolver.deref(uv);
                        if (u) link.uri = pdf_text_string(u.get());
                    }
                } else if (s == "GoTo" && link.target_page < 0) {
                    link.target_page = resolve(act->find("D"));
                }
            }
        }
        if (link.uri.empty() && link.target_page < 0) continue;
        out.push_back(std::move(link));
    }
    return out;
}

std::vector<PDFAnnotAppearance> pdf_collect_annot_appearances(const PDFValue* page_dict,
                                                              PDFResolver& resolver) {
    std::vector<PDFAnnotAppearance> out;
    if (!page_dict) return out;
    std::shared_ptr<const PDFValue> annots;
    if (const PDFValue* anv = page_dict->find("Annots")) annots = resolver.deref(anv);
    if (!annots || !annots->is_array()) return out;
    const std::size_t kMaxAnnots = 256;
    for (std::size_t i = 0; i < annots->arr.size() && i < kMaxAnnots; ++i) {
        std::shared_ptr<const PDFValue> annot = resolver.deref(&annots->arr[i]);
        if (!annot || !annot->is_dict()) continue;
        double rx0 = 0, ry0 = 0, rx1 = 0, ry1 = 0;
        if (!read_rect(resolver, annot->find("Rect"), rx0, ry0, rx1, ry1)) continue;
        if (rx1 - rx0 <= 0 || ry1 - ry0 <= 0) continue;
        std::shared_ptr<const PDFValue> ap;
        if (const PDFValue* apv = annot->find("AP")) ap = resolver.deref(apv);
        if (!ap || !ap->is_dict()) continue;
        std::shared_ptr<const PDFValue> apn;
        if (const PDFValue* nv = ap->find("N")) apn = resolver.deref(nv);
        if (!apn || !apn->is_stream()) continue;
        double bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
        if (!read_rect(resolver, apn->find("BBox"), bx0, by0, bx1, by1)) continue;
        if (bx1 - bx0 <= 0 || by1 - by0 <= 0) continue;
        PDFAnnotAppearance item;
        std::string fstopped, ferr;
        if (!resolver.decode_stream(*apn, item.content, &fstopped, &ferr) || !fstopped.empty()) {
            continue;
        }
        // 外观的 /Matrix（可选），再接 BBox->Rect 的缩放平移。
        PDFMat am;
        if (const PDFValue* mv = apn->find("Matrix")) {
            std::shared_ptr<const PDFValue> mm = resolver.deref(mv);
            if (mm && mm->is_array() && mm->arr.size() >= 6) {
                float m[6] = {1, 0, 0, 1, 0, 0};
                for (int k = 0; k < 6; ++k) {
                    const PDFValue& e = mm->arr[static_cast<std::size_t>(k)];
                    m[k] = e.is_number() ? static_cast<float>(e.number()) : m[k];
                }
                am = PDFMat{m[0], m[1], m[2], m[3], m[4], m[5]};
            }
        }
        const double sx = (rx1 - rx0) / (bx1 - bx0);
        const double sy = (ry1 - ry0) / (by1 - by0);
        const PDFMat fit{static_cast<float>(sx), 0.f, 0.f, static_cast<float>(sy),
                         static_cast<float>(rx0 - bx0 * sx), static_cast<float>(ry0 - by0 * sy)};
        item.ctm = mul(fit, am);
        if (const PDFValue* rv = apn->find("Resources")) item.resources = resolver.deref(rv);
        out.push_back(std::move(item));
    }
    return out;
}

}  // namespace pdfdoc
