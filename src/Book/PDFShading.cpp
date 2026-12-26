#include "PDFShading.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <string>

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
    if (ft == 0) {
        // 采样函数：/Domain /Range /Size /BitsPerSample，流数据为大端位打包的样本表（单输入维度）。
        std::shared_ptr<const PDFValue> rng, dom, szv;
        if (const PDFValue* v = f->find("Domain")) dom = r.deref(v);
        if (const PDFValue* v = f->find("Range")) rng = r.deref(v);
        if (const PDFValue* v = f->find("Size")) szv = r.deref(v);
        int bits = 8;
        if (const PDFValue* v = f->find("BitsPerSample")) {
            std::shared_ptr<const PDFValue> bv = r.deref(v);
            if (bv && bv->is_number()) bits = static_cast<int>(bv->to_int());
        }
        if (bits < 1 || bits > 32) return false;
        if (!szv || !szv->is_array() || szv->arr.empty()) return false;
        if (!rng || !rng->is_array() || rng->arr.size() < 2 || (rng->arr.size() % 2) != 0) return false;
        const std::size_t ncomp = rng->arr.size() / 2;
        const std::size_t n0 = static_cast<std::size_t>(std::max<int64_t>(1, szv->arr[0].to_int()));
        double d0 = 0.0, d1 = 1.0;
        if (dom && dom->is_array() && dom->arr.size() >= 2 && dom->arr[0].is_number() &&
            dom->arr[1].is_number()) {
            d0 = dom->arr[0].number();
            d1 = dom->arr[1].number();
        }
        std::vector<uint8_t> data;
        std::string stop, err;
        if (!r.decode_stream(*f, data, &stop, &err) || !stop.empty()) return false;
        auto sample = [&](std::size_t idx, std::size_t comp) -> double {
            const std::size_t bitpos = (idx * ncomp + comp) * static_cast<std::size_t>(bits);
            uint64_t acc = 0;
            for (int b = 0; b < bits; ++b) {
                const std::size_t bp = bitpos + static_cast<std::size_t>(b);
                const std::size_t byte = bp >> 3;
                const unsigned shift = 7u - static_cast<unsigned>(bp & 7u);
                acc = (acc << 1) | (byte < data.size() ? ((data[byte] >> shift) & 1u) : 0u);
            }
            return static_cast<double>(acc);
        };
        const double lo_dom = std::min(d0, d1), hi_dom = std::max(d0, d1);
        const double tt = std::clamp(t, lo_dom, hi_dom);
        double e = (d1 != d0) ? (tt - d0) / (d1 - d0) : 0.0;
        e = std::clamp(e, 0.0, 1.0) * static_cast<double>(n0 - 1);
        const std::size_t i0 = static_cast<std::size_t>(std::floor(e));
        const std::size_t i1 = std::min(i0 + 1, n0 - 1);
        const double frac = e - static_cast<double>(i0);
        const double maxv = std::pow(2.0, static_cast<double>(bits)) - 1.0;
        out.assign(ncomp, 0.0);
        for (std::size_t c = 0; c < ncomp; ++c) {
            const double v0 = sample(i0, c), v1 = sample(i1, c);
            const double sv = v0 + (v1 - v0) * frac;
            const double lo = rng->arr[2 * c].number();
            const double hi = rng->arr[2 * c + 1].number();
            out[c] = lo + sv * (hi - lo) / maxv;
        }
        return true;
    }
    if (ft == 4) {
        // PostScript 计算器函数：把流内程序记号化，用带过程值的双精度栈机求值（步数/递归双上限）。
        std::vector<uint8_t> data;
        std::string stop, err;
        if (!r.decode_stream(*f, data, &stop, &err) || !stop.empty()) return false;
        struct Tok {
            int kind = 0;  // 0 数字 / 1 算子 / 2 '{' / 3 '}' / 4 布尔
            double num = 0.0;
            std::string op;
        };
        std::vector<Tok> toks;
        const std::string prog(data.begin(), data.end());
        std::size_t p = 0;
        while (p < prog.size()) {
            const char c = prog[p];
            if (std::isspace(static_cast<unsigned char>(c)) || c == '\0') {
                ++p;
                continue;
            }
            if (c == '{') {
                toks.push_back(Tok{2, 0.0, std::string()});
                ++p;
                continue;
            }
            if (c == '}') {
                toks.push_back(Tok{3, 0.0, std::string()});
                ++p;
                continue;
            }
            std::size_t q = p;
            while (q < prog.size() && !std::isspace(static_cast<unsigned char>(prog[q])) &&
                   prog[q] != '{' && prog[q] != '}') {
                ++q;
            }
            const std::string word = prog.substr(p, q - p);
            p = q;
            if (word == "true" || word == "false") {
                toks.push_back(Tok{4, word == "true" ? 1.0 : 0.0, std::string()});
                continue;
            }
            char* endp = nullptr;
            const double dv = std::strtod(word.c_str(), &endp);
            if (endp && endp != word.c_str() && *endp == '\0') {
                toks.push_back(Tok{0, dv, std::string()});
            } else {
                toks.push_back(Tok{1, 0.0, word});
            }
        }
        if (toks.empty()) return false;
        struct Val {
            bool proc = false;
            double num = 0.0;
            std::size_t b = 0, e = 0;
        };
        std::vector<Val> st;
        st.push_back(Val{false, t, 0, 0});
        int steps = 0;
        bool failed = false;
        std::function<void(std::size_t, std::size_t, int)> exec;
        exec = [&](std::size_t pos, std::size_t end, int rdepth) {
            if (rdepth > 24) {
                failed = true;
                return;
            }
            auto push_num = [&](double v) { st.push_back(Val{false, v, 0, 0}); };
            auto pop_num = [&](double& d) -> bool {
                if (st.empty() || st.back().proc) return false;
                d = st.back().num;
                st.pop_back();
                return true;
            };
            auto bin = [&](double (*fn)(double, double)) {
                double a = 0, b = 0;
                if (!pop_num(b) || !pop_num(a)) {
                    failed = true;
                    return;
                }
                push_num(fn(a, b));
            };
            auto un = [&](double (*fn)(double)) {
                double a = 0;
                if (!pop_num(a)) {
                    failed = true;
                    return;
                }
                push_num(fn(a));
            };
            while (pos < end && !failed) {
                if (++steps > 20000) {
                    failed = true;
                    return;
                }
                const Tok& tk = toks[pos];
                if (tk.kind == 0 || tk.kind == 4) {
                    push_num(tk.num);
                    ++pos;
                    continue;
                }
                if (tk.kind == 2) {
                    std::size_t d = 1;
                    std::size_t q = pos + 1;
                    while (q < end && d > 0) {
                        if (toks[q].kind == 2) ++d;
                        else if (toks[q].kind == 3) --d;
                        ++q;
                    }
                    if (d != 0) {
                        failed = true;
                        return;
                    }
                    st.push_back(Val{true, 0.0, pos + 1, q - 1});
                    pos = q;
                    continue;
                }
                if (tk.kind == 3) {
                    failed = true;
                    return;
                }
                const std::string& op = tk.op;
                ++pos;
                if (op == "add") bin([](double a, double b) { return a + b; });
                else if (op == "sub") bin([](double a, double b) { return a - b; });
                else if (op == "mul") bin([](double a, double b) { return a * b; });
                else if (op == "div") bin([](double a, double b) { return b == 0.0 ? 0.0 : a / b; });
                else if (op == "idiv") bin([](double a, double b) { return b == 0.0 ? 0.0 : std::trunc(a / b); });
                else if (op == "mod") bin([](double a, double b) { return b == 0.0 ? 0.0 : std::fmod(a, b); });
                else if (op == "exp") bin([](double a, double b) { return std::pow(a, b); });
                else if (op == "atan") bin([](double a, double b) { return std::atan2(a, b) * 180.0 / 3.14159265358979323846; });
                else if (op == "eq") bin([](double a, double b) { return a == b ? 1.0 : 0.0; });
                else if (op == "ne") bin([](double a, double b) { return a != b ? 1.0 : 0.0; });
                else if (op == "gt") bin([](double a, double b) { return a > b ? 1.0 : 0.0; });
                else if (op == "ge") bin([](double a, double b) { return a >= b ? 1.0 : 0.0; });
                else if (op == "lt") bin([](double a, double b) { return a < b ? 1.0 : 0.0; });
                else if (op == "le") bin([](double a, double b) { return a <= b ? 1.0 : 0.0; });
                else if (op == "and") bin([](double a, double b) { return (a != 0.0 && b != 0.0) ? 1.0 : 0.0; });
                else if (op == "or") bin([](double a, double b) { return (a != 0.0 || b != 0.0) ? 1.0 : 0.0; });
                else if (op == "xor") bin([](double a, double b) { return ((a != 0.0) != (b != 0.0)) ? 1.0 : 0.0; });
                else if (op == "neg") un([](double a) { return -a; });
                else if (op == "abs") un([](double a) { return std::fabs(a); });
                else if (op == "ceiling") un([](double a) { return std::ceil(a); });
                else if (op == "floor") un([](double a) { return std::floor(a); });
                else if (op == "round") un([](double a) { return std::floor(a + 0.5); });
                else if (op == "trunc") un([](double a) { return std::trunc(a); });
                else if (op == "sqrt") un([](double a) { return a <= 0.0 ? 0.0 : std::sqrt(a); });
                else if (op == "sin") un([](double a) { return std::sin(a * 3.14159265358979323846 / 180.0); });
                else if (op == "cos") un([](double a) { return std::cos(a * 3.14159265358979323846 / 180.0); });
                else if (op == "log") un([](double a) { return a <= 0.0 ? 0.0 : std::log10(a); });
                else if (op == "ln") un([](double a) { return a <= 0.0 ? 0.0 : std::log(a); });
                else if (op == "cvi" || op == "cvr") un([](double a) { return a; });
                else if (op == "not") un([](double a) { return a == 0.0 ? 1.0 : 0.0; });
                else if (op == "dup") {
                    if (st.empty()) {
                        failed = true;
                    } else {
                        st.push_back(st.back());
                    }
                } else if (op == "exch") {
                    if (st.size() < 2) {
                        failed = true;
                    } else {
                        std::swap(st[st.size() - 1], st[st.size() - 2]);
                    }
                } else if (op == "pop") {
                    if (st.empty()) failed = true;
                    else st.pop_back();
                } else if (op == "copy") {
                    double n = 0;
                    if (!pop_num(n)) {
                        failed = true;
                    } else {
                        const std::size_t cnt = static_cast<std::size_t>(std::max(0.0, std::floor(n)));
                        if (st.size() < cnt) {
                            failed = true;
                        } else {
                            const std::size_t base = st.size() - cnt;
                            for (std::size_t k = 0; k < cnt; ++k) st.push_back(st[base + k]);
                        }
                    }
                } else if (op == "index") {
                    double n = 0;
                    if (!pop_num(n)) {
                        failed = true;
                    } else {
                        const long long k = static_cast<long long>(std::floor(n));
                        if (k < 0 || static_cast<std::size_t>(k) >= st.size()) {
                            failed = true;
                        } else {
                            st.push_back(st[st.size() - 1 - static_cast<std::size_t>(k)]);
                        }
                    }
                } else if (op == "roll") {
                    double jj = 0, nn = 0;
                    if (!pop_num(jj) || !pop_num(nn)) {
                        failed = true;
                    } else {
                        const long long j = static_cast<long long>(std::floor(jj));
                        const long long n = static_cast<long long>(std::floor(nn));
                        if (n >= 0 && static_cast<std::size_t>(n) <= st.size() && n > 1) {
                            const std::size_t base = st.size() - static_cast<std::size_t>(n);
                            const long long sh = ((j % n) + n) % n;
                            std::vector<Val> seg(st.begin() + static_cast<std::ptrdiff_t>(base), st.end());
                            for (long long k = 0; k < n; ++k) {
                                st[base + static_cast<std::size_t>(k)] =
                                    seg[static_cast<std::size_t>((k - sh + n) % n)];
                            }
                        }
                    }
                } else if (op == "if") {
                    double cond = 0;
                    Val proc;
                    bool has_proc = !st.empty() && st.back().proc;
                    if (has_proc) {
                        proc = st.back();
                        st.pop_back();
                    }
                    if (!has_proc || !pop_num(cond)) {
                        failed = true;
                    } else if (cond != 0.0) {
                        exec(proc.b, proc.e, rdepth + 1);
                    }
                } else if (op == "ifelse") {
                    Val p2, p1;
                    double cond = 0;
                    bool ok2 = st.size() >= 2 && st.back().proc;
                    if (ok2) {
                        p2 = st.back();
                        st.pop_back();
                    }
                    bool ok1 = !st.empty() && st.back().proc;
                    if (ok1) {
                        p1 = st.back();
                        st.pop_back();
                    }
                    if (!ok2 || !ok1 || !pop_num(cond)) {
                        failed = true;
                    } else {
                        const Val& chosen = (cond != 0.0) ? p1 : p2;
                        exec(chosen.b, chosen.e, rdepth + 1);
                    }
                } else {
                    failed = true;
                }
            }
        };
        exec(0, toks.size(), 0);
        if (failed) return false;
        std::vector<double> res;
        for (const Val& v : st) {
            if (!v.proc) res.push_back(v.num);
        }
        std::size_t nout = res.size();
        if (const PDFValue* rv = f->find("Range")) {
            std::shared_ptr<const PDFValue> rr = r.deref(rv);
            if (rr && rr->is_array() && !rr->arr.empty()) nout = std::min(nout, rr->arr.size() / 2);
        }
        if (nout == 0) return false;
        out.assign(res.end() - static_cast<std::ptrdiff_t>(nout), res.end());
        return true;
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

bool pdf_build_shading_draw(PDFResolver& r, const PDFValue* sd_in, const float ctm[6], float alpha,
                            PDFShadingDraw& sh) {
    std::shared_ptr<const PDFValue> sd = r.deref(sd_in);
    const PDFValue* stv = sd ? sd->find("ShadingType") : nullptr;
    const int stype = (stv && stv->is_number()) ? static_cast<int>(stv->to_int()) : 0;
    const PDFValue* fnv = sd ? sd->find("Function") : nullptr;
    std::shared_ptr<const PDFValue> cv;
    if (const PDFValue* coords = sd ? sd->find("Coords") : nullptr) cv = r.deref(coords);
    if ((stype != 2 && stype != 3) || !fnv || !cv || !cv->is_array() || cv->arr.size() < 4) {
        return false;
    }
    auto cnum = [&](std::size_t i) {
        return (i < cv->arr.size() && cv->arr[i].is_number()) ? cv->arr[i].number() : 0.0;
    };
    sh = PDFShadingDraw{};
    sh.type = stype;
    if (stype == 3) {
        // 径向：[x0 y0 r0 x1 y1 r1]
        sh.x0 = static_cast<float>(cnum(0));
        sh.y0 = static_cast<float>(cnum(1));
        sh.r0 = static_cast<float>(cnum(2));
        sh.x1 = static_cast<float>(cnum(3));
        sh.y1 = static_cast<float>(cnum(4));
        sh.r1 = static_cast<float>(cnum(5));
    } else {
        // 轴：[x0 y0 x1 y1]
        sh.x0 = static_cast<float>(cnum(0));
        sh.y0 = static_cast<float>(cnum(1));
        sh.x1 = static_cast<float>(cnum(2));
        sh.y1 = static_cast<float>(cnum(3));
    }
    if (const PDFValue* ext = sd->find("Extend")) {
        std::shared_ptr<const PDFValue> ev = r.deref(ext);
        if (ev && ev->is_array() && ev->arr.size() >= 2) {
            sh.extend0 = ev->arr[0].is_bool() && ev->arr[0].b;
            sh.extend1 = ev->arr[1].is_bool() && ev->arr[1].b;
        }
    }
    for (int k = 0; k < 6; ++k) sh.ctm[k] = ctm[k];
    sh.alpha = alpha;
    sh.ramp.reserve(256);
    for (int k = 0; k < 256; ++k) {
        std::vector<double> comps;
        if (!pdf_eval_shading_func(r, fnv, k / 255.0, comps, 0)) return false;
        sh.ramp.push_back(pdf_shading_color(comps));
    }
    return true;
}

}  // namespace pdfdoc
