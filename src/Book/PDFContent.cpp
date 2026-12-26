#include "PDFContent.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <utility>

#include "PDFContentLexer.h"
#include "PDFFont.h"
#include "PDFShading.h"
#include "PDFPages.h"
#include "PDFResolver.h"

namespace pdfdoc {

namespace {

struct Mat {
    float a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
};

Mat mul(const Mat& m, const Mat& n) {
    return Mat{m.a * n.a + m.b * n.c, m.a * n.b + m.b * n.d,
               m.c * n.a + m.d * n.c, m.c * n.b + m.d * n.d,
               m.e * n.a + m.f * n.c + n.e, m.e * n.b + m.f * n.d + n.f};
}

Mat translate_mat(float tx, float ty) {
    Mat m;
    m.e = tx;
    m.f = ty;
    return m;
}

PDFColor cmyk_to_rgb(float c, float m, float y, float k) {
    PDFColor col;
    col.r = 1.f - std::min(1.f, c + k);
    col.g = 1.f - std::min(1.f, m + k);
    col.b = 1.f - std::min(1.f, y + k);
    return col;
}

struct GState {
    Mat ctm;
    float line_width = 1.f;
    float fill_alpha = 1.f;    // ExtGState /ca
    float stroke_alpha = 1.f;  // ExtGState /CA
    PDFColor fill{0, 0, 0};
    PDFColor stroke{0, 0, 0};
    std::string fill_pattern;
    std::string stroke_pattern;
};

}  // namespace

PDFContent::PDFContent(PDFResolver& resolver, PDFPages& pages) : resolver_(resolver), pages_(pages) {}

bool PDFContent::interpret(int page, PDFDisplayList& out, std::string* err) {
    out = PDFDisplayList{};
    const PDFPageSize ps = pages_.page_size(page);
    out.width_pt = ps.width_pt > 0 ? ps.width_pt : 612.0;
    out.height_pt = ps.height_pt > 0 ? ps.height_pt : 792.0;
    out.rotate = ps.rotate;

    auto pd = pages_.page_dict(page);
    if (!pd) {
        if (err) *err = "no page dictionary";
        return false;
    }

    // ---- 内容字节（/Contents 可为流或流数组） ----
    std::vector<uint8_t> content;
    if (const PDFValue* c = pd->find("Contents"); c) {
        auto add_stream = [&](const std::shared_ptr<const PDFValue>& sp) {
            if (!sp || !sp->is_stream()) return;
            std::vector<uint8_t> d;
            std::string stopped, e;
            if (resolver_.decode_stream(*sp, d, &stopped, &e) && stopped.empty()) {
                content.insert(content.end(), d.begin(), d.end());
                content.push_back('\n');
            }
        };
        auto cv = resolver_.deref(c);
        if (cv && cv->is_stream()) {
            add_stream(cv);
        } else if (cv && cv->is_array()) {
            const std::size_t kMaxParts = 4096;  // 恶意 /Contents 数组的元素数上限
            for (std::size_t i = 0; i < cv->arr.size() && i < kMaxParts; ++i) {
                const PDFValue& el = cv->arr[i];
                if (el.is_ref()) add_stream(resolver_.deref(&el));
            }
        }
    }
    if (content.empty()) return true;

    // 放大保护：单页最多产生的绘制项数、以及整个解释过程中进入 Form 的总次数。
    // 表单树深度虽有 12 上限，但每层可反复 /Fm Do，没有总量预算时可把内存/CPU 打满。
    constexpr std::size_t kMaxDrawItems = 200000;
    constexpr int kMaxFormRuns = 4096;
    int form_runs = 0;

    // 递归解释一个内容流：页内容与 Form XObject 共用同一解释器。
    //   resources —— 当前作用域的资源字典（页或 Form 的 /Resources）；null 表示无资源
    //   gs        —— 进入时的图形状态（Form 的 /Matrix 已并入 ctm）
    //   depth     —— 递归深度；超过 12 层按循环处理并计 unsupported
    std::map<std::pair<int, std::string>, std::shared_ptr<PDFFont>> font_cache;
    std::function<bool(const std::vector<uint8_t>&, const PDFValue*, GState, int)> run;
    run = [&](const std::vector<uint8_t>& content, const PDFValue* resources, GState gs,
              int depth) -> bool {
        if (depth > 12) {
            ++unsupported_ops_;
            return true;
        }

        // ---- 资源：字体 / XObject ----
        std::map<std::string, PDFValue> font_res;
        std::map<std::string, PDFValue> xobj_res;
        std::map<std::string, PDFValue> extg_res;
        std::map<std::string, PDFValue> shad_res;
        std::map<std::string, PDFValue> pat_res;
        if (resources && resources->is_dict()) {
            if (const PDFValue* f = resources->find("Font")) {
                auto fd = resolver_.deref(f);
                if (fd && fd->is_dict()) {
                    for (const auto& kv : fd->dict) font_res.emplace(kv.first, kv.second);
                }
            }
            if (const PDFValue* x = resources->find("XObject")) {
                auto xd = resolver_.deref(x);
                if (xd && xd->is_dict()) {
                    for (const auto& kv : xd->dict) xobj_res.emplace(kv.first, kv.second);
                }
            }
            if (const PDFValue* g = resources->find("ExtGState")) {
                auto gd = resolver_.deref(g);
                if (gd && gd->is_dict()) {
                    for (const auto& kv : gd->dict) extg_res.emplace(kv.first, kv.second);
                }
            }
            if (const PDFValue* sh = resources->find("Shading")) {
                auto shd = resolver_.deref(sh);
                if (shd && shd->is_dict()) {
                    for (const auto& kv : shd->dict) shad_res.emplace(kv.first, kv.second);
                }
            }
            if (const PDFValue* pt = resources->find("Pattern")) {
                auto ptd = resolver_.deref(pt);
                if (ptd && ptd->is_dict()) {
                    for (const auto& kv : ptd->dict) pat_res.emplace(kv.first, kv.second);
                }
            }
        }

        std::map<std::string, std::shared_ptr<PDFFont>> fonts;
        auto get_font = [&](const std::string& name) -> std::shared_ptr<PDFFont> {
            auto it = fonts.find(name);
            if (it != fonts.end()) return it->second;
            auto rit = font_res.find(name);
            if (rit == font_res.end()) return nullptr;
            const int objnum = rit->second.is_ref() ? static_cast<int>(rit->second.i) : 0;
            const std::pair<int, std::string> ck(objnum, name);
            auto cit = font_cache.find(ck);
            if (cit != font_cache.end()) {
                fonts[name] = cit->second;
                return cit->second;
            }
            std::shared_ptr<const PDFValue> dict;
            if (rit->second.is_ref()) {
                dict = resolver_.get(objnum);
            } else if (rit->second.is_dict()) {
                dict = std::make_shared<const PDFValue>(rit->second);
            }
            if (!dict) return nullptr;
            auto f = std::make_shared<PDFFont>();
            if (!f->init(resolver_, objnum, dict)) return nullptr;
            fonts[name] = f;
            font_cache[ck] = f;
            return f;
        };

        // ---- 解释器状态 ----
        std::vector<GState> gstack;
        std::shared_ptr<PDFFont> cur_font;
        float cur_size = 0;
        float tc = 0, tw = 0, tz = 100.f, tl = 0, rise = 0;
        int tr = 0;
        Mat tm;   // 文本矩阵
        Mat tlm;  // 文本行矩阵
        bool in_text = false;
        PDFPathCommand cur_path;
        float curx = 0, cury = 0;
        bool clip_pending = false;
        bool clip_even = false;

        std::vector<PDFValue> ops;
        ops.reserve(16);

        auto opnd = [&](std::size_t from_back) -> const PDFValue* {
            if (from_back == 0 || from_back > ops.size()) return nullptr;
            return &ops[ops.size() - from_back];
        };
        auto num_at = [&](std::size_t from_back) -> double {
            const PDFValue* v = opnd(from_back);
            return (v && v->is_number()) ? v->number() : 0.0;
        };

        auto show = [&](const std::string& bytes) {
            if (!in_text || !cur_font) return;
            std::vector<uint32_t> codes;
            cur_font->split(bytes, codes);
            const float th = tz / 100.f;
            const Mat ts_mat{cur_size * th, 0, 0, cur_size, 0, rise};
            Mat ctm2 = mul(tm, gs.ctm);
            Mat trm = mul(ts_mat, ctm2);
            const float sx = std::sqrt(ctm2.a * ctm2.a + ctm2.b * ctm2.b);
            const float sy = std::sqrt(ctm2.c * ctm2.c + ctm2.d * ctm2.d);
            {
                Mat trm0 = mul(ts_mat, ctm2);
                const float dl = std::sqrt(trm0.a * trm0.a + trm0.b * trm0.b);
                (void)dl;
            }
            const float dl = std::sqrt(trm.a * trm.a + trm.b * trm.b);
            const float dirx = dl > 1e-9f ? trm.a / dl : 1.f;
            const float diry = dl > 1e-9f ? trm.b / dl : 0.f;
            const float glyph_size = cur_size * sy;

            PDFTextRun run;
            run.font_id = cur_font->object_num();
            run.size = cur_size;
            run.trm[0] = trm.a;
            run.trm[1] = trm.b;
            run.trm[2] = trm.c;
            run.trm[3] = trm.d;
            run.trm[4] = trm.e;
            run.trm[5] = trm.f;
            run.fill_color = gs.fill;
            run.stroke_color = gs.stroke;
            run.render_mode = static_cast<uint8_t>(tr);
            run.alpha = gs.fill_alpha;
            run.vertical = cur_font->is_vertical();

            for (size_t ci = 0; ci < codes.size(); ++ci) {
                const uint32_t code = codes[ci];
                const double w0 = cur_font->width_1000(code);
                double tx = (w0 / 1000.0 * cur_size + tc +
                             ((code == 32 && !cur_font->is_composite()) ? tw : 0.0)) *
                            th;
                Mat trm_g = mul(ts_mat, mul(tm, gs.ctm));
                PDFDisplayGlyph gl;
                gl.code = code;
                gl.unicode = cur_font->to_unicode(code);
                gl.gid = static_cast<uint16_t>(cur_font->glyph_id(code) & 0xffff);
                gl.x = trm_g.e;
                gl.y = trm_g.f;
                gl.adv = static_cast<float>(tx * sx);
                gl.size = glyph_size;
                gl.dir_x = dirx;
                gl.dir_y = diry;
                run.glyphs.push_back(gl);
                tm = mul(translate_mat(static_cast<float>(tx), 0.f), tm);
            }
            if (!run.glyphs.empty()) {
                out.order.push_back(PDFDrawItem{PDFDrawKind::Text, static_cast<int>(out.runs.size())});
                out.runs.push_back(std::move(run));
            }
        };

        if (out.order.size() >= kMaxDrawItems) {
            ++unsupported_ops_;
            return true;
        }
        PDFContentLexer lex(content.data(), content.size());
        PDFContentToken tok;
        while (lex.next(tok)) {
            if (out.order.size() >= kMaxDrawItems) {
                ++unsupported_ops_;
                break;
            }
            if (tok.kind == PDFContentToken::Kind::Value) {
                if (ops.size() < 64) ops.push_back(std::move(tok.value));
                continue;
            }
            if (tok.kind != PDFContentToken::Kind::Op) break;
            const std::string& op = tok.op;

            if (op == "q") {
                gstack.push_back(gs);
                if (gstack.size() > 64) gstack.erase(gstack.begin());
            } else if (op == "Q") {
                if (!gstack.empty()) {
                    gs = gstack.back();
                    gstack.pop_back();
                }
            } else if (op == "cm") {
                const float a = static_cast<float>(num_at(6));
                const float b = static_cast<float>(num_at(5));
                const float c = static_cast<float>(num_at(4));
                const float d = static_cast<float>(num_at(3));
                const float e = static_cast<float>(num_at(2));
                const float f = static_cast<float>(num_at(1));
                gs.ctm = mul(Mat{a, b, c, d, e, f}, gs.ctm);
            } else if (op == "w") {
                gs.line_width = static_cast<float>(num_at(1));
            } else if (op == "g" || op == "G") {
                const float v = static_cast<float>(num_at(1));
                const PDFColor col{v, v, v};
                if (op == "g") { gs.fill = col; gs.fill_pattern.clear(); } else { gs.stroke = col; gs.stroke_pattern.clear(); }
            } else if (op == "rg" || op == "RG") {
                const PDFColor col{static_cast<float>(num_at(3)), static_cast<float>(num_at(2)),
                                   static_cast<float>(num_at(1))};
                if (op == "rg") { gs.fill = col; gs.fill_pattern.clear(); } else { gs.stroke = col; gs.stroke_pattern.clear(); }
            } else if (op == "k" || op == "K") {
                const PDFColor col = cmyk_to_rgb(static_cast<float>(num_at(4)), static_cast<float>(num_at(3)),
                                                 static_cast<float>(num_at(2)), static_cast<float>(num_at(1)));
                if (op == "k") { gs.fill = col; gs.fill_pattern.clear(); } else { gs.stroke = col; gs.stroke_pattern.clear(); }
            } else if (op == "BT") {
                in_text = true;
                tm = Mat{};
                tlm = Mat{};
            } else if (op == "ET") {
                in_text = false;
            } else if (op == "Tf") {
                const PDFValue* name = opnd(2);
                cur_size = static_cast<float>(num_at(1));
                if (name && name->is_name()) {
                    auto f = get_font(name->s);
                    if (f) cur_font = f;
                }
            } else if (op == "Td" || op == "TD") {
                const float tx = static_cast<float>(num_at(2));
                const float ty = static_cast<float>(num_at(1));
                tlm = mul(translate_mat(tx, ty), tlm);
                tm = tlm;
                if (op == "TD") tl = -ty;
            } else if (op == "Tm") {
                tm = Mat{static_cast<float>(num_at(6)), static_cast<float>(num_at(5)),
                         static_cast<float>(num_at(4)), static_cast<float>(num_at(3)),
                         static_cast<float>(num_at(2)), static_cast<float>(num_at(1))};
                tlm = tm;
            } else if (op == "T*") {
                tlm = mul(translate_mat(0, -tl), tlm);
                tm = tlm;
            } else if (op == "TL") {
                tl = static_cast<float>(num_at(1));
            } else if (op == "Tc") {
                tc = static_cast<float>(num_at(1));
            } else if (op == "Tw") {
                tw = static_cast<float>(num_at(1));
            } else if (op == "Tz") {
                tz = static_cast<float>(num_at(1));
            } else if (op == "Ts") {
                rise = static_cast<float>(num_at(1));
            } else if (op == "Tr") {
                tr = static_cast<int>(num_at(1));
            } else if (op == "Tj") {
                const PDFValue* s = opnd(1);
                if (s && s->is_string()) show(s->s);
            } else if (op == "TJ") {
                const PDFValue* a = opnd(1);
                if (a && a->is_array()) {
                    for (const PDFValue& el : a->arr) {
                        if (el.is_string()) {
                            show(el.s);
                        } else if (el.is_number()) {
                            const float tx = static_cast<float>(-el.number() / 1000.0 * cur_size * (tz / 100.0));
                            tm = mul(translate_mat(tx, 0.f), tm);
                        }
                    }
                }
            } else if (op == "'") {
                tlm = mul(translate_mat(0, -tl), tlm);
                tm = tlm;
                const PDFValue* s = opnd(1);
                if (s && s->is_string()) show(s->s);
            } else if (op == "\"") {
                tw = static_cast<float>(num_at(3));
                tc = static_cast<float>(num_at(2));
                tlm = mul(translate_mat(0, -tl), tlm);
                tm = tlm;
                const PDFValue* s = opnd(1);
                if (s && s->is_string()) show(s->s);
            } else if (op == "m") {
                curx = static_cast<float>(num_at(2));
                cury = static_cast<float>(num_at(1));
                cur_path.verbs.push_back(0);
                cur_path.pts.push_back(curx);
                cur_path.pts.push_back(cury);
            } else if (op == "l") {
                curx = static_cast<float>(num_at(2));
                cury = static_cast<float>(num_at(1));
                cur_path.verbs.push_back(1);
                cur_path.pts.push_back(curx);
                cur_path.pts.push_back(cury);
            } else if (op == "c") {
                cur_path.verbs.push_back(2);
                for (int k = 6; k >= 1; --k) cur_path.pts.push_back(static_cast<float>(num_at(static_cast<std::size_t>(k))));
                curx = static_cast<float>(num_at(2));
                cury = static_cast<float>(num_at(1));
            } else if (op == "v") {
                cur_path.verbs.push_back(2);
                cur_path.pts.push_back(curx);
                cur_path.pts.push_back(cury);
                for (int k = 4; k >= 1; --k) cur_path.pts.push_back(static_cast<float>(num_at(static_cast<std::size_t>(k))));
                curx = static_cast<float>(num_at(2));
                cury = static_cast<float>(num_at(1));
            } else if (op == "y") {
                cur_path.verbs.push_back(2);
                cur_path.pts.push_back(static_cast<float>(num_at(4)));
                cur_path.pts.push_back(static_cast<float>(num_at(3)));
                cur_path.pts.push_back(static_cast<float>(num_at(2)));
                cur_path.pts.push_back(static_cast<float>(num_at(1)));
                cur_path.pts.push_back(static_cast<float>(num_at(2)));
                cur_path.pts.push_back(static_cast<float>(num_at(1)));
                curx = static_cast<float>(num_at(2));
                cury = static_cast<float>(num_at(1));
            } else if (op == "h") {
                cur_path.verbs.push_back(3);
            } else if (op == "re") {
                const float x = static_cast<float>(num_at(4));
                const float y = static_cast<float>(num_at(3));
                const float w = static_cast<float>(num_at(2));
                const float h = static_cast<float>(num_at(1));
                const float xs[4] = {x, x + w, x + w, x};
                const float ys[4] = {y, y, y + h, y + h};
                cur_path.verbs.push_back(0);
                cur_path.pts.push_back(xs[0]);
                cur_path.pts.push_back(ys[0]);
                for (int k = 1; k < 4; ++k) {
                    cur_path.verbs.push_back(1);
                    cur_path.pts.push_back(xs[k]);
                    cur_path.pts.push_back(ys[k]);
                }
                cur_path.verbs.push_back(3);
                curx = x;
                cury = y;
            } else if (op == "W" || op == "W*") {
                clip_pending = true;
                clip_even = (op == "W*");
            } else if (op == "S" || op == "s" || op == "f" || op == "F" || op == "f*" || op == "B" ||
                       op == "B*" || op == "b" || op == "b*" || op == "n") {
                PDFPathCommand pc = cur_path;
                const bool stroke = (op == "S" || op == "s" || op == "B" || op == "B*" || op == "b" || op == "b*");
                const bool fill = (op == "f" || op == "F" || op == "f*" || op == "B" || op == "B*" || op == "b" || op == "b*");
                const bool close = (op == "s" || op == "b" || op == "b*");
                if (close && !pc.verbs.empty()) pc.verbs.push_back(3);
                pc.fill = fill;
                pc.stroke = stroke;
                pc.even_odd = (op == "f*" || op == "B*" || op == "b*");
                pc.clip = clip_pending;
                pc.clip_even_odd = clip_even;
                pc.line_width = gs.line_width;
                pc.fill_alpha = gs.fill_alpha;
                pc.stroke_alpha = gs.stroke_alpha;
                pc.fill_color = gs.fill;
                pc.stroke_color = gs.stroke;
                if (!pc.verbs.empty()) {
                    // 平铺图案填充需要用户空间的路径范围，故在 CTM 变换前先量 bbox。
                    float ux0 = 1e30f, uy0 = 1e30f, ux1 = -1e30f, uy1 = -1e30f;
                    for (size_t k = 0; k + 1 < pc.pts.size(); k += 2) {
                        ux0 = std::min(ux0, pc.pts[k]);
                        ux1 = std::max(ux1, pc.pts[k]);
                        uy0 = std::min(uy0, pc.pts[k + 1]);
                        uy1 = std::max(uy1, pc.pts[k + 1]);
                    }
                    // 路径点从当前用户空间变换到页坐标（与文本/图像一致，DisplayList 只存页坐标）。
                    for (size_t k = 0; k + 1 < pc.pts.size(); k += 2) {
                        const float px = pc.pts[k], py = pc.pts[k + 1];
                        pc.pts[k] = gs.ctm.a * px + gs.ctm.c * py + gs.ctm.e;
                        pc.pts[k + 1] = gs.ctm.b * px + gs.ctm.d * py + gs.ctm.f;
                    }
                    pc.line_width *= std::sqrt(std::fabs(gs.ctm.a * gs.ctm.d - gs.ctm.b * gs.ctm.c));
                    bool filled_by_pattern = false;
                    if (fill && !gs.fill_pattern.empty()) {
                        auto pit = pat_res.find(gs.fill_pattern);
                        std::shared_ptr<const PDFValue> pat;
                        if (pit != pat_res.end()) {
                            if (pit->second.is_ref()) {
                                pat = resolver_.get(static_cast<int>(pit->second.i));
                            } else {
                                pat = resolver_.deref(&pit->second);
                            }
                        }
                        const PDFValue* ptv = pat ? pat->find("PatternType") : nullptr;
                        const PDFValue* xsv = pat ? pat->find("XStep") : nullptr;
                        const PDFValue* ysv = pat ? pat->find("YStep") : nullptr;
                        const double xstep = (xsv && xsv->is_number()) ? xsv->number() : 0.0;
                        const double ystep = (ysv && ysv->is_number()) ? ysv->number() : 0.0;
                        // 只做 PatternType 1 平铺图案；阴影图案（2）与零步长按不支持计。
                        if (pat && pat->is_stream() && ptv && ptv->is_number() && ptv->to_int() == 1 &&
                            std::fabs(xstep) > 1e-6 && std::fabs(ystep) > 1e-6) {
                            Mat pm;
                            if (const PDFValue* mv = pat->find("Matrix")) {
                                std::shared_ptr<const PDFValue> mm = resolver_.deref(mv);
                                if (mm && mm->is_array() && mm->arr.size() >= 6) {
                                    float m[6] = {0, 0, 0, 0, 0, 0};
                                    for (int k = 0; k < 6; ++k) {
                                        const PDFValue& el = mm->arr[static_cast<size_t>(k)];
                                        m[k] = el.is_number() ? static_cast<float>(el.number()) : 0.f;
                                    }
                                    pm = Mat{m[0], m[1], m[2], m[3], m[4], m[5]};
                                }
                            }
                            // pm 是图案空间 -> 用户空间，求逆把用户空间 bbox 四角映回图案空间。
                            const float det = pm.a * pm.d - pm.b * pm.c;
                            if (std::fabs(det) > 1e-9f) {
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
                                    qx0 = std::min(qx0, qx); qx1 = std::max(qx1, qx);
                                    qy0 = std::min(qy0, qy); qy1 = std::max(qy1, qy);
                                }
                                const int i0 = static_cast<int>(std::floor(qx0 / xstep));
                                const int i1 = static_cast<int>(std::ceil(qx1 / xstep));
                                const int j0 = static_cast<int>(std::floor(qy0 / ystep));
                                const int j1 = static_cast<int>(std::ceil(qy1 / ystep));
                                const long long tiles =
                                    static_cast<long long>(i1 - i0) * static_cast<long long>(j1 - j0);
                                std::vector<uint8_t> tbytes;
                                std::string tstop, terr;
                                if (tiles > 0 && tiles <= 256 &&
                                    resolver_.decode_stream(*pat, tbytes, &tstop, &terr) && tstop.empty()) {
                                    std::shared_ptr<const PDFValue> tres;
                                    if (const PDFValue* rv = pat->find("Resources")) tres = resolver_.deref(rv);
                                    const PDFValue* tresp =
                                        (tres && tres->is_dict()) ? tres.get() : resources;
                                    for (int j = j0; j < j1 && out.order.size() < kMaxDrawItems; ++j) {
                                        for (int i = i0; i < i1 && out.order.size() < kMaxDrawItems; ++i) {
                                            GState tgs = gs;
                                            tgs.fill_pattern.clear();
                                            tgs.stroke_pattern.clear();
                                            tgs.ctm = mul(mul(translate_mat(static_cast<float>(i * xstep),
                                                                            static_cast<float>(j * ystep)),
                                                              pm),
                                                          gs.ctm);
                                            if (!run(tbytes, tresp, tgs, depth + 1)) break;
                                            filled_by_pattern = true;
                                        }
                                    }
                                } else {
                                    ++unsupported_ops_;
                                }
                            } else {
                                ++unsupported_ops_;
                            }
                        } else {
                            ++unsupported_ops_;
                        }
                    }
                    if (!filled_by_pattern || pc.stroke || pc.clip) {
                        if (filled_by_pattern) pc.fill = false;
                        out.order.push_back(PDFDrawItem{PDFDrawKind::Path, static_cast<int>(out.paths.size())});
                        out.paths.push_back(std::move(pc));
                    }
                }
                cur_path = PDFPathCommand{};
                clip_pending = false;
                clip_even = false;
            } else if (op == "Do") {
                const PDFValue* name = opnd(1);
                if (name && name->is_name()) {
                    auto xit = xobj_res.find(name->s);
                    if (xit != xobj_res.end()) {
                        std::shared_ptr<const PDFValue> xo;
                        int objnum = 0;
                        if (xit->second.is_ref()) {
                            objnum = static_cast<int>(xit->second.i);
                            xo = resolver_.get(objnum);
                        }
                        if (xo && xo->is_dict() && xo->name_of("Subtype") == "Image") {
                            PDFImageDraw img;
                            img.xobject = objnum;
                            img.ctm[0] = gs.ctm.a;
                            img.ctm[1] = gs.ctm.b;
                            img.ctm[2] = gs.ctm.c;
                            img.ctm[3] = gs.ctm.d;
                            img.ctm[4] = gs.ctm.e;
                            img.ctm[5] = gs.ctm.f;
                            img.alpha = gs.fill_alpha;
                            img.mask_color = gs.fill;
                            out.order.push_back(PDFDrawItem{PDFDrawKind::Image, static_cast<int>(out.images.size())});
                            out.images.push_back(img);
                        } else if (xo && xo->is_stream() && xo->name_of("Subtype") == "Form") {
                            std::vector<uint8_t> fc;
                            std::string fstopped, ferr;
                            if (form_runs >= kMaxFormRuns) {
                                ++unsupported_ops_;
                            } else if (!resolver_.decode_stream(*xo, fc, &fstopped, &ferr) ||
                                       !fstopped.empty()) {
                                ++unsupported_ops_;
                            } else {
                                GState fgs = gs;
                                Mat fm;
                                if (const PDFValue* mv = xo->find("Matrix")) {
                                    std::shared_ptr<const PDFValue> mm = resolver_.deref(mv);
                                    if (mm && mm->is_array() && mm->arr.size() >= 6) {
                                        float m[6] = {0, 0, 0, 0, 0, 0};
                                        for (int k = 0; k < 6; ++k) {
                                            const PDFValue& el = mm->arr[static_cast<size_t>(k)];
                                            m[k] = el.is_number() ? static_cast<float>(el.number()) : 0.f;
                                        }
                                        fm = Mat{m[0], m[1], m[2], m[3], m[4], m[5]};
                                    }
                                }
                                fgs.ctm = mul(fm, gs.ctm);
                                std::shared_ptr<const PDFValue> fres;
                                if (const PDFValue* rv = xo->find("Resources")) fres = resolver_.deref(rv);
                                const PDFValue* fresp = (fres && fres->is_dict()) ? fres.get() : resources;
                                ++form_runs;
                                run(fc, fresp, fgs, depth + 1);
                            }
                        } else {
                            ++unsupported_ops_;
                        }
                    }
                }
            } else if (op == "BI") {
                PDFInlineImage ii;
                if (!lex.read_inline_image(ii)) {
                    ++unsupported_ops_;
                    break;
                }
                PDFImageDraw img;
                img.xobject = 0;
                img.inline_image = true;
                img.inline_dict = std::move(ii.dict);
                img.inline_data = std::move(ii.data);
                img.mask_color = gs.fill;
                img.alpha = gs.fill_alpha;
                img.ctm[0] = gs.ctm.a;
                img.ctm[1] = gs.ctm.b;
                img.ctm[2] = gs.ctm.c;
                img.ctm[3] = gs.ctm.d;
                img.ctm[4] = gs.ctm.e;
                img.ctm[5] = gs.ctm.f;
                out.order.push_back(PDFDrawItem{PDFDrawKind::Image, static_cast<int>(out.images.size())});
                out.images.push_back(std::move(img));
            } else if (op == "gs") {
                const PDFValue* gname = opnd(1);
                if (gname && gname->is_name()) {
                    auto git = extg_res.find(gname->s);
                    if (git != extg_res.end()) {
                        std::shared_ptr<const PDFValue> gv = resolver_.deref(&git->second);
                        if (gv && gv->is_dict()) {
                            if (const PDFValue* ca = gv->find("ca")) {
                                std::shared_ptr<const PDFValue> cv = resolver_.deref(ca);
                                if (cv && cv->is_number())
                                    gs.fill_alpha = static_cast<float>(std::clamp(cv->number(), 0.0, 1.0));
                            }
                            if (const PDFValue* ca = gv->find("CA")) {
                                std::shared_ptr<const PDFValue> cv = resolver_.deref(ca);
                                if (cv && cv->is_number())
                                    gs.stroke_alpha = static_cast<float>(std::clamp(cv->number(), 0.0, 1.0));
                            }
                        }
                    }
                }
            } else if (op == "sh") {
                const PDFValue* sname = opnd(1);
                if (sname && sname->is_name()) {
                    auto sit = shad_res.find(sname->s);
                    if (sit != shad_res.end()) {
                        std::shared_ptr<const PDFValue> sd = resolver_.deref(&sit->second);
                        const PDFValue* stv = sd ? sd->find("ShadingType") : nullptr;
                        const int stype = (stv && stv->is_number()) ? static_cast<int>(stv->to_int()) : 0;
                        const PDFValue* fnv = sd ? sd->find("Function") : nullptr;
                        std::shared_ptr<const PDFValue> cv;
                        if (const PDFValue* coords = sd ? sd->find("Coords") : nullptr)
                            cv = resolver_.deref(coords);
                        if ((stype == 2 || stype == 3) && fnv && cv && cv->is_array() &&
                            cv->arr.size() >= 4) {
                            auto cnum = [&](std::size_t i) {
                                return (i < cv->arr.size() && cv->arr[i].is_number())
                                           ? cv->arr[i].number() : 0.0;
                            };
                            PDFShadingDraw sh;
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
                                std::shared_ptr<const PDFValue> ev = resolver_.deref(ext);
                                if (ev && ev->is_array() && ev->arr.size() >= 2) {
                                    sh.extend0 = ev->arr[0].is_bool() && ev->arr[0].b;
                                    sh.extend1 = ev->arr[1].is_bool() && ev->arr[1].b;
                                }
                            }
                            sh.ctm[0] = gs.ctm.a;
                            sh.ctm[1] = gs.ctm.b;
                            sh.ctm[2] = gs.ctm.c;
                            sh.ctm[3] = gs.ctm.d;
                            sh.ctm[4] = gs.ctm.e;
                            sh.ctm[5] = gs.ctm.f;
                            sh.alpha = gs.fill_alpha;
                            sh.ramp.reserve(256);
                            bool ok = true;
                            for (int k = 0; k < 256; ++k) {
                                std::vector<double> comps;
                                if (!pdf_eval_shading_func(resolver_, fnv, k / 255.0, comps, 0)) {
                                    ok = false;
                                    break;
                                }
                                sh.ramp.push_back(pdf_shading_color(comps));
                            }
                            if (ok && !sh.ramp.empty()) {
                                out.order.push_back(
                                    PDFDrawItem{PDFDrawKind::Shading, static_cast<int>(out.shadings.size())});
                                out.shadings.push_back(std::move(sh));
                            } else {
                                ++unsupported_ops_;
                            }
                        } else {
                            ++unsupported_ops_;
                        }
                    }
                }
            } else if (op == "sc" || op == "scn" || op == "SC" || op == "SCN") {
                // 设备色彩空间下的设色算子：按数值个数（1 灰 / 3 RGB / 4 CMYK）设填充或描边色；
                // 操作数带图案名（/P1 scn）时切到平铺图案填充/描边，并清掉纯色。
                const bool fill_op = (op == "sc" || op == "scn");
                std::string pat_name;
                std::vector<double> nums;
                nums.reserve(4);
                for (const PDFValue& v : ops) {
                    if (v.is_number()) nums.push_back(v.number());
                    else if (v.is_name() && pat_res.find(v.s) != pat_res.end()) pat_name = v.s;
                }
                if (!pat_name.empty()) {
                    if (fill_op) gs.fill_pattern = pat_name; else gs.stroke_pattern = pat_name;
                } else {
                    PDFColor col;
                    bool ok = true;
                    if (nums.size() == 1) {
                        const float v = static_cast<float>(nums[0]);
                        col = PDFColor{v, v, v};
                    } else if (nums.size() == 3) {
                        col = PDFColor{static_cast<float>(nums[0]), static_cast<float>(nums[1]),
                                       static_cast<float>(nums[2])};
                    } else if (nums.size() == 4) {
                        col = cmyk_to_rgb(static_cast<float>(nums[0]), static_cast<float>(nums[1]),
                                          static_cast<float>(nums[2]), static_cast<float>(nums[3]));
                    } else {
                        ok = false;
                    }
                    if (ok) {
                        if (fill_op) {
                            gs.fill = col;
                            gs.fill_pattern.clear();
                        } else {
                            gs.stroke = col;
                            gs.stroke_pattern.clear();
                        }
                    }
                }
            } else if (op == "ri" || op == "i" || op == "j" || op == "J" || op == "M" ||
                       op == "d" || op == "BMC" || op == "BDC" || op == "EMC" || op == "MP" || op == "DP" ||
                       op == "BX" || op == "EX" || op == "CS" || op == "cs" ||
                       op == "d0" || op == "d1") {
                // 已知但不影响 M3 文本抽取的操作符：忽略
            } else {
                ++unsupported_ops_;
            }
            ops.clear();
        }

    if (lex.failed()) return false;
        return true;
    };

    auto page_res = pages_.page_resources(page);
    if (!run(content, page_res ? page_res.get() : nullptr, GState{}, 0)) {
        if (err) *err = "content stream tokenizer failed";
        return false;
    }

    // ---- 注解外观（/Annots 的 /AP /N 表单流）：按 /BBox→/Rect 映射后追加到同页 ----
    if (pd) {
        auto read_rect = [&](const PDFValue* v, double& x0, double& y0, double& x1, double& y1) {
            if (!v) return false;
            std::shared_ptr<const PDFValue> a = resolver_.deref(v);
            if (!a || !a->is_array() || a->arr.size() < 4) return false;
            for (int k = 0; k < 4; ++k)
                if (!a->arr[static_cast<std::size_t>(k)].is_number()) return false;
            x0 = a->arr[0].number();
            y0 = a->arr[1].number();
            x1 = a->arr[2].number();
            y1 = a->arr[3].number();
            if (x1 < x0) std::swap(x0, x1);
            if (y1 < y0) std::swap(y0, y1);
            return true;
        };
        std::shared_ptr<const PDFValue> annots;
        if (const PDFValue* anv = pd->find("Annots")) annots = resolver_.deref(anv);
        if (annots && annots->is_array()) {
            const std::size_t kMaxAnnots = 256;
            for (std::size_t i = 0; i < annots->arr.size() && i < kMaxAnnots; ++i) {
                std::shared_ptr<const PDFValue> annot = resolver_.deref(&annots->arr[i]);
                if (!annot || !annot->is_dict()) continue;
                double rx0 = 0, ry0 = 0, rx1 = 0, ry1 = 0;
                if (!read_rect(annot->find("Rect"), rx0, ry0, rx1, ry1)) continue;
                if (rx1 - rx0 <= 0 || ry1 - ry0 <= 0) continue;
                std::shared_ptr<const PDFValue> ap;
                if (const PDFValue* apv = annot->find("AP")) ap = resolver_.deref(apv);
                if (!ap || !ap->is_dict()) continue;
                std::shared_ptr<const PDFValue> apn;
                if (const PDFValue* nv = ap->find("N")) apn = resolver_.deref(nv);
                if (!apn || !apn->is_stream()) continue;
                double bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
                if (!read_rect(apn->find("BBox"), bx0, by0, bx1, by1)) continue;
                if (bx1 - bx0 <= 0 || by1 - by0 <= 0) continue;
                std::vector<uint8_t> fc;
                std::string fstopped, ferr;
                if (!resolver_.decode_stream(*apn, fc, &fstopped, &ferr) || !fstopped.empty())
                    continue;
                // 外观的 /Matrix（可选），再接 BBox→Rect 的缩放平移。
                Mat am;
                if (const PDFValue* mv = apn->find("Matrix")) {
                    std::shared_ptr<const PDFValue> mm = resolver_.deref(mv);
                    if (mm && mm->is_array() && mm->arr.size() >= 6) {
                        float m[6] = {1, 0, 0, 1, 0, 0};
                        for (int k = 0; k < 6; ++k) {
                            const PDFValue& e = mm->arr[static_cast<std::size_t>(k)];
                            m[k] = e.is_number() ? static_cast<float>(e.number()) : m[k];
                        }
                        am = Mat{m[0], m[1], m[2], m[3], m[4], m[5]};
                    }
                }
                const double sx = (rx1 - rx0) / (bx1 - bx0);
                const double sy = (ry1 - ry0) / (by1 - by0);
                const Mat fit{static_cast<float>(sx), 0.f, 0.f, static_cast<float>(sy),
                              static_cast<float>(rx0 - bx0 * sx), static_cast<float>(ry0 - by0 * sy)};
                GState ags;
                ags.ctm = mul(fit, am);
                std::shared_ptr<const PDFValue> fres;
                if (const PDFValue* rv = apn->find("Resources")) fres = resolver_.deref(rv);
                run(fc, (fres && fres->is_dict()) ? fres.get() : nullptr, ags, 1);
            }
        }
    }
    return true;
}

}  // namespace pdfdoc
