#include "PDFPattern.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "PDFResolver.h"

namespace pdfdoc {

PDFPatternInfo pdf_resolve_pattern(const PDFValue* pattern_obj, PDFResolver& resolver) {
    PDFPatternInfo info;
    std::shared_ptr<const PDFValue> pat = resolver.deref(pattern_obj);
    if (!pat || !pat->is_dict()) return info;
    const PDFValue* ptv = pat->find("PatternType");
    const int ptype = (ptv && ptv->is_number()) ? static_cast<int>(ptv->to_int()) : 0;
    if (ptype == 1) {
        info.kind = PDFPatternKind::Tiling;
    } else if (ptype == 2) {
        info.kind = PDFPatternKind::Shading;
        if (const PDFValue* shv = pat->find("Shading")) info.shading = resolver.deref(shv);
    } else {
        return info;
    }
    info.pattern = pat;
    if (const PDFValue* mv = pat->find("Matrix")) {
        std::shared_ptr<const PDFValue> mm = resolver.deref(mv);
        if (mm && mm->is_array() && mm->arr.size() >= 6) {
            float m[6] = {1, 0, 0, 1, 0, 0};
            for (int k = 0; k < 6; ++k) {
                const PDFValue& el = mm->arr[static_cast<size_t>(k)];
                m[k] = el.is_number() ? static_cast<float>(el.number()) : m[k];
            }
            info.matrix = PDFMat{m[0], m[1], m[2], m[3], m[4], m[5]};
        }
    }
    return info;
}

bool pdf_expand_tiling_pattern(const std::shared_ptr<const PDFValue>& pat, float ux0, float uy0,
                               float ux1, float uy1, const PDFMat& ctm, PDFResolver& resolver,
                               const PDFTileRunner& run_tile,
                               const std::function<bool()>& can_add_item) {
    const PDFValue* ptv = pat ? pat->find("PatternType") : nullptr;
    const PDFValue* xsv = pat ? pat->find("XStep") : nullptr;
    const PDFValue* ysv = pat ? pat->find("YStep") : nullptr;
    const double xstep = (xsv && xsv->is_number()) ? xsv->number() : 0.0;
    const double ystep = (ysv && ysv->is_number()) ? ysv->number() : 0.0;
    // 只做 PatternType 1 平铺图案；阴影图案（2）与零步长按不支持计。
    if (!pat || !pat->is_stream() || !ptv || !ptv->is_number() || ptv->to_int() != 1 ||
        std::fabs(xstep) <= 1e-6 || std::fabs(ystep) <= 1e-6) {
        return false;
    }
    PDFMat pm;
    if (const PDFValue* mv = pat->find("Matrix")) {
        std::shared_ptr<const PDFValue> mm = resolver.deref(mv);
        if (mm && mm->is_array() && mm->arr.size() >= 6) {
            float m[6] = {0, 0, 0, 0, 0, 0};
            for (int k = 0; k < 6; ++k) {
                const PDFValue& el = mm->arr[static_cast<size_t>(k)];
                m[k] = el.is_number() ? static_cast<float>(el.number()) : 0.f;
            }
            pm = PDFMat{m[0], m[1], m[2], m[3], m[4], m[5]};
        }
    }
    // pm 是图案空间 -> 用户空间，求逆把用户空间 bbox 四角映回图案空间。
    const float det = pm.a * pm.d - pm.b * pm.c;
    if (std::fabs(det) <= 1e-9f) return false;
    const float ia = pm.d / det, ib = -pm.b / det;
    const float ic = -pm.c / det, id = pm.a / det;
    const float ie = -(ia * pm.e + ic * pm.f);
    const float if_ = -(ib * pm.e + id * pm.f);
    float qx0 = 1e30f, qy0 = 1e30f, qx1 = -1e30f, qy1 = -1e30f;
    const float cxs[4] = {ux0, ux1, ux0, ux1};
    const float cys[4] = {uy0, uy0, uy1, uy1};
    for (int k = 0; k < 4; ++k) {
        const float qx = ia * cxs[k] + ic * cys[k] + ie;
        const float qy = ib * cxs[k] + id * cys[k] + if_;
        qx0 = std::min(qx0, qx);
        qx1 = std::max(qx1, qx);
        qy0 = std::min(qy0, qy);
        qy1 = std::max(qy1, qy);
    }
    const int i0 = static_cast<int>(std::floor(qx0 / xstep));
    const int i1 = static_cast<int>(std::ceil(qx1 / xstep));
    const int j0 = static_cast<int>(std::floor(qy0 / ystep));
    const int j1 = static_cast<int>(std::ceil(qy1 / ystep));
    const long long tiles = static_cast<long long>(i1 - i0) * static_cast<long long>(j1 - j0);
    // 单次填充的 tile 上限：防止小步长图案把一页放大成海量绘制项。
    constexpr long long kMaxTiles = 256;
    if (tiles <= 0 || tiles > kMaxTiles) return false;
    std::vector<uint8_t> tbytes;
    std::string tstop, terr;
    if (!resolver.decode_stream(*pat, tbytes, &tstop, &terr) || !tstop.empty()) return false;
    std::shared_ptr<const PDFValue> tres;
    if (const PDFValue* rv = pat->find("Resources")) tres = resolver.deref(rv);
    const PDFValue* tresp = (tres && tres->is_dict()) ? tres.get() : nullptr;
    bool any = false;
    for (int j = j0; j < j1; ++j) {
        for (int i = i0; i < i1; ++i) {
            if (can_add_item && !can_add_item()) return any;
            const PDFMat m = mul(mul(translate_mat(static_cast<float>(i * xstep),
                                                   static_cast<float>(j * ystep)),
                                     pm),
                                 ctm);
            if (!run_tile(tbytes, tresp, m)) return any;
            any = true;
        }
    }
    return any;
}

}  // namespace pdfdoc
