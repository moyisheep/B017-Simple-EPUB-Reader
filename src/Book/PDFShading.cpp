#include "PDFShading.h"

#include <algorithm>
#include <cmath>

#include "PDFResolver.h"

namespace pdfdoc {

namespace {

PDFColor cmyk_to_rgb(float c, float m, float y, float k) {
    PDFColor col;
    col.r = 1.f - std::min(1.f, c + k);
    col.g = 1.f - std::min(1.f, m + k);
    col.b = 1.f - std::min(1.f, y + k);
    return col;
}

}  // namespace

// 渐变函数求值：FunctionType 2（指数插值 C0→C1）、3（拼接 Bounds/Encode/Functions）。
bool pdf_eval_shading_func(PDFResolver& r, const PDFValue* fv, double t, std::vector<double>& out,
                       int depth) {
    if (!fv || depth > 8) return false;
    std::shared_ptr<const PDFValue> f = r.deref(fv);
    if (!f || !f->is_dict()) return false;
    const PDFValue* ftv = f->find("FunctionType");
    const int ft = (ftv && ftv->is_number()) ? static_cast<int>(ftv->to_int()) : -1;
    auto num = [&](const char* k, double def) {
        const PDFValue* v = f->find(k);
        return (v && v->is_number()) ? v->number() : def;
    };
    if (ft == 2) {
        auto read_comp = [&](const char* key, double def) {
            std::vector<double> v;
            if (const PDFValue* p = f->find(key)) {
                std::shared_ptr<const PDFValue> pv = r.deref(p);
                if (pv && pv->is_array()) {
                    for (const PDFValue& e : pv->arr)
                        if (e.is_number()) v.push_back(e.number());
                } else if (pv && pv->is_number()) {
                    v.push_back(pv->number());
                }
            }
            if (v.empty()) v.push_back(def);
            return v;
        };
        const std::vector<double> c0 = read_comp("C0", 0.0);
        const std::vector<double> c1 = read_comp("C1", 1.0);
        const double nn = num("N", 1.0);
        double tt = std::clamp(t, 0.0, 1.0);
        if (nn != 1.0) tt = std::pow(tt, nn);
        out.assign(c0.size(), 0.0);
        for (std::size_t i = 0; i < c0.size(); ++i) {
            const double a = c0[i];
            const double b = i < c1.size() ? c1[i] : 1.0;
            out[i] = a + (b - a) * tt;
        }
        return true;
    }
    if (ft == 3) {
        std::shared_ptr<const PDFValue> fb, fe, ff;
        if (const PDFValue* v = f->find("Bounds")) fb = r.deref(v);
        if (const PDFValue* v = f->find("Encode")) fe = r.deref(v);
        if (const PDFValue* v = f->find("Functions")) ff = r.deref(v);
        if (!ff || !ff->is_array() || ff->arr.empty()) return false;
        const std::size_t n = ff->arr.size();
        std::size_t k = n - 1;
        if (fb && fb->is_array() && !fb->arr.empty()) {
            k = 0;
            while (k < fb->arr.size() && fb->arr[k].is_number() && t >= fb->arr[k].number()) ++k;
            if (k >= n) k = n - 1;
        }
        const double lo = (k > 0 && fb && fb->is_array() && k - 1 < fb->arr.size() &&
                           fb->arr[k - 1].is_number()) ? fb->arr[k - 1].number() : 0.0;
        const double hi = (fb && fb->is_array() && k < fb->arr.size() && fb->arr[k].is_number())
                              ? fb->arr[k].number() : 1.0;
        double e0 = 0.0, e1 = 1.0;
        if (fe && fe->is_array() && fe->arr.size() >= 2 * n && 2 * k + 1 < fe->arr.size()) {
            e0 = fe->arr[2 * k].number();
            e1 = fe->arr[2 * k + 1].number();
        }
        double sub = (hi > lo) ? (t - lo) / (hi - lo) : 0.0;
        sub = std::clamp(sub, 0.0, 1.0);
        return pdf_eval_shading_func(r, &ff->arr[k], e0 + (e1 - e0) * sub, out, depth + 1);
    }
    return false;
}

PDFColor pdf_shading_color(const std::vector<double>& v) {
    PDFColor c;
    if (v.size() >= 4) {
        c = cmyk_to_rgb(static_cast<float>(std::clamp(v[0], 0.0, 1.0)),
                        static_cast<float>(std::clamp(v[1], 0.0, 1.0)),
                        static_cast<float>(std::clamp(v[2], 0.0, 1.0)),
                        static_cast<float>(std::clamp(v[3], 0.0, 1.0)));
    } else if (v.size() == 3) {
        c.r = static_cast<float>(std::clamp(v[0], 0.0, 1.0));
        c.g = static_cast<float>(std::clamp(v[1], 0.0, 1.0));
        c.b = static_cast<float>(std::clamp(v[2], 0.0, 1.0));
    } else if (v.size() == 1) {
        c.r = c.g = c.b = static_cast<float>(std::clamp(v[0], 0.0, 1.0));
    }
    return c;
}

}  // namespace pdfdoc
