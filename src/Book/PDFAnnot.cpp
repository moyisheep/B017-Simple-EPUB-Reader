#include "PDFAnnot.h"

#include <algorithm>
#include <utility>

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
