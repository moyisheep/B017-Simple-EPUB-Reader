#include "PDFContent.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <utility>

#include "PDFContentLexer.h"
#include "PDFFont.h"
#include "PDFAnnot.h"
#include "PDFPattern.h"
#include "PDFShading.h"
#include "PDFPages.h"
#include "PDFResolver.h"

namespace pdfdoc {

namespace {

using Mat = PDFMat;

PDFColor cmyk_to_rgb(float c, float m, float y, float k) {
    PDFColor col;
    col.r = 1.f - std::min(1.f, c + k);
    col.g = 1.f - std::min(1.f, m + k);
    col.b = 1.f - std::min(1.f, y + k);
    return col;
}

// 一条生效裁剪：out.paths 索引 + 奇偶规则 + 描边线宽（0 = 填充形状裁剪）。
struct ClipRef {
    int path = 0;
    uint8_t even_odd = 0;
    float width = 0.f;
    bool operator==(const ClipRef& o) const {
        return path == o.path && even_odd == o.even_odd && width == o.width;
    }
};

struct GState {
    Mat ctm;
    float line_width = 1.f;
    float fill_alpha = 1.f;    // ExtGState /ca
    float stroke_alpha = 1.f;  // ExtGState /CA
    PDFColor fill{0, 0, 0};
    PDFColor stroke{0, 0, 0};
    std::string fill_pattern;
    std::string stroke_pattern;
    std::vector<float> dash;     // /D 虚线数组（用户空间单位）
    float dash_phase = 0.f;
    std::vector<ClipRef> clips;  // 生效裁剪（随 q/Q 恢复）
    uint8_t line_cap = 0;        // /J：0 平头 / 1 圆头 / 2 方头
    uint8_t line_join = 0;       // /j：0 斜接 / 1 圆角 / 2 斜切
    float miter_limit = 10.f;    // /M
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
        // 裁剪状态快照：按当前 gs.clips 追加一个 Clip 绘制项（光栅据此重建裁剪）。
        auto emit_clip = [&]() {
            PDFClipDraw cd;
            cd.paths.reserve(gs.clips.size());
            cd.even_odd.reserve(gs.clips.size());
            cd.widths.reserve(gs.clips.size());
            for (const ClipRef& e : gs.clips) {
                cd.paths.push_back(e.path);
                cd.even_odd.push_back(e.even_odd);
                cd.widths.push_back(e.width);
            }
            out.order.push_back(PDFDrawItem{PDFDrawKind::Clip, static_cast<int>(out.clips.size())});
            out.clips.push_back(std::move(cd));
        };

        // 渐变绘制项：按 /ShadingType 2/3 建 256 级色带（/Function 求值），不支持返回 false。
        auto emit_shading = [&](const PDFValue* sd_in, const Mat& ctm, float alpha) -> bool {
            std::shared_ptr<const PDFValue> sd = resolver_.deref(sd_in);
            const PDFValue* stv = sd ? sd->find("ShadingType") : nullptr;
            const int stype = (stv && stv->is_number()) ? static_cast<int>(stv->to_int()) : 0;
            const PDFValue* fnv = sd ? sd->find("Function") : nullptr;
            std::shared_ptr<const PDFValue> cv;
            if (const PDFValue* coords = sd ? sd->find("Coords") : nullptr) cv = resolver_.deref(coords);
            if ((stype != 2 && stype != 3) || !fnv || !cv || !cv->is_array() || cv->arr.size() < 4)
                return false;
            auto cnum = [&](std::size_t i) {
                return (i < cv->arr.size() && cv->arr[i].is_number()) ? cv->arr[i].number() : 0.0;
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
            sh.ctm[0] = ctm.a;
            sh.ctm[1] = ctm.b;
            sh.ctm[2] = ctm.c;
            sh.ctm[3] = ctm.d;
            sh.ctm[4] = ctm.e;
            sh.ctm[5] = ctm.f;
            sh.alpha = alpha;
            sh.ramp.reserve(256);
            for (int k = 0; k < 256; ++k) {
                std::vector<double> comps;
                if (!pdf_eval_shading_func(resolver_, fnv, k / 255.0, comps, 0)) return false;
                sh.ramp.push_back(pdf_shading_color(comps));
            }
            out.order.push_back(PDFDrawItem{PDFDrawKind::Shading, static_cast<int>(out.shadings.size())});
            out.shadings.push_back(std::move(sh));
            return true;
        };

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
                    const std::vector<ClipRef> before = gs.clips;
                    gs = gstack.back();
                    gstack.pop_back();
                    if (gs.clips != before) emit_clip();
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
                    const float ctm_scale =
                        std::sqrt(std::fabs(gs.ctm.a * gs.ctm.d - gs.ctm.b * gs.ctm.c));
                    pc.line_width *= ctm_scale;
                    pc.dash = gs.dash;
                    pc.dash_phase = gs.dash_phase * ctm_scale;
                    pc.line_cap = gs.line_cap;
                    pc.line_join = gs.line_join;
                    pc.miter_limit = gs.miter_limit;
                    bool filled_by_pattern = false;
                    std::shared_ptr<const PDFValue> shading_pat;  // PatternType 2 的阴影字典
                    Mat shading_pat_mat;                          // 图案 /Matrix：图案空间 -> 用户空间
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
                        const int ptype = (ptv && ptv->is_number()) ? static_cast<int>(ptv->to_int()) : 0;
                        if (pat && ptype == 2) {
                            // 阴影图案：渐变按图案 /Matrix 放置，并裁剪到当前路径。
                            if (const PDFValue* shv = pat->find("Shading")) {
                                shading_pat = resolver_.deref(shv);
                            }
                            if (const PDFValue* mv = pat->find("Matrix")) {
                                std::shared_ptr<const PDFValue> mm = resolver_.deref(mv);
                                if (mm && mm->is_array() && mm->arr.size() >= 6) {
                                    float m[6] = {1, 0, 0, 1, 0, 0};
                                    for (int k = 0; k < 6; ++k) {
                                        const PDFValue& el = mm->arr[static_cast<size_t>(k)];
                                        m[k] = el.is_number() ? static_cast<float>(el.number()) : m[k];
                                    }
                                    shading_pat_mat = Mat{m[0], m[1], m[2], m[3], m[4], m[5]};
                                }
                            }
                            filled_by_pattern = shading_pat != nullptr;
                        } else {
                            const PDFTileRunner run_tile = [&](const std::vector<uint8_t>& bytes,
                                                              const PDFValue* res,
                                                              const Mat& m) -> bool {
                                GState tgs = gs;
                                tgs.fill_pattern.clear();
                                tgs.stroke_pattern.clear();
                                tgs.ctm = m;
                                return run(bytes, res ? res : resources, tgs, depth + 1);
                            };
                            filled_by_pattern = pdf_expand_tiling_pattern(
                                pat, ux0, uy0, ux1, uy1, gs.ctm, resolver_, run_tile,
                                [&] { return out.order.size() < kMaxDrawItems; });
                        }
                        if (!filled_by_pattern) ++unsupported_ops_;
                    }
                    std::shared_ptr<const PDFValue> stroke_pat;
                    if (stroke && !gs.stroke_pattern.empty()) {
                        auto sitp = pat_res.find(gs.stroke_pattern);
                        if (sitp != pat_res.end()) {
                            if (sitp->second.is_ref()) {
                                stroke_pat = resolver_.get(static_cast<int>(sitp->second.i));
                            } else {
                                stroke_pat = resolver_.deref(&sitp->second);
                            }
                        }
                        // 只支持 PatternType 1 平铺图案的描边。
                        const PDFValue* sptv = stroke_pat ? stroke_pat->find("PatternType") : nullptr;
                        if (!stroke_pat || !sptv || !sptv->is_number() || sptv->to_int() != 1) {
                            stroke_pat.reset();
                            ++unsupported_ops_;
                        }
                    }
                    if (!filled_by_pattern || pc.stroke || pc.clip || shading_pat) {
                        if (filled_by_pattern) pc.fill = false;
                        const int path_idx = static_cast<int>(out.paths.size());
                        const bool by_stroke_pat = stroke_pat != nullptr;
                        const float pat_stroke_w = pc.line_width;
                        const bool emit_path_item =
                            (!shading_pat || pc.stroke || pc.clip) && !by_stroke_pat;
                        if (emit_path_item) out.order.push_back(PDFDrawItem{PDFDrawKind::Path, path_idx});
                        if (by_stroke_pat) pc.stroke = false;
                        out.paths.push_back(std::move(pc));
                        if (shading_pat) {
                            // 阴影图案：路径加入裁剪 -> 画渐变 -> 恢复裁剪。
                            gs.clips.push_back(ClipRef{path_idx, 0, 0.f});
                            emit_clip();
                            if (!emit_shading(shading_pat.get(), mul(shading_pat_mat, gs.ctm),
                                              gs.fill_alpha)) {
                                ++unsupported_ops_;
                            }
                            gs.clips.pop_back();
                            emit_clip();
                        }
                        if (by_stroke_pat) {
                            // 图案描边：先按描边区域裁剪，再在路径 bbox 外扩后铺 tile，最后恢复裁剪。
                            gs.clips.push_back(ClipRef{path_idx, 0, pat_stroke_w});
                            emit_clip();
                            const float grow = pat_stroke_w * 0.5f + 1.f;
                            const PDFTileRunner run_tile = [&](const std::vector<uint8_t>& bytes,
                                                              const PDFValue* res,
                                                              const Mat& m) -> bool {
                                GState tgs = gs;
                                tgs.fill_pattern.clear();
                                tgs.stroke_pattern.clear();
                                tgs.ctm = m;
                                return run(bytes, res ? res : resources, tgs, depth + 1);
                            };
                            if (!pdf_expand_tiling_pattern(stroke_pat, ux0 - grow, uy0 - grow,
                                                           ux1 + grow, uy1 + grow, gs.ctm,
                                                           resolver_, run_tile,
                                                           [&] { return out.order.size() < kMaxDrawItems; }))
                                ++unsupported_ops_;
                            gs.clips.pop_back();
                            emit_clip();
                        }
                        if (clip_pending) {
                            gs.clips.push_back(
                                ClipRef{path_idx, static_cast<uint8_t>(clip_even ? 1 : 0), 0.f});
                            emit_clip();
                        }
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
                        if (!emit_shading(&sit->second, gs.ctm, gs.fill_alpha)) ++unsupported_ops_;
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
                PDFColor col;
                bool col_ok = true;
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
                    col_ok = false;
                }
                if (!pat_name.empty()) {
                    if (fill_op) gs.fill_pattern = pat_name; else gs.stroke_pattern = pat_name;
                    // 未着色图案（PaintType 2）：scn 里的数值就是 tile 的着色颜色。
                    if (col_ok) {
                        if (fill_op) gs.fill = col; else gs.stroke = col;
                    }
                } else if (col_ok) {
                    if (fill_op) {
                        gs.fill = col;
                        gs.fill_pattern.clear();
                    } else {
                        gs.stroke = col;
                        gs.stroke_pattern.clear();
                    }
                }
            } else if (op == "J" || op == "j" || op == "M") {
                // 线帽 / 连接 / 斜接上限：随图形状态保存（q/Q 复制）。
                if (op == "J") gs.line_cap = static_cast<uint8_t>(std::clamp<int>(num_at(1), 0, 2));
                else if (op == "j") gs.line_join = static_cast<uint8_t>(std::clamp<int>(num_at(1), 0, 2));
                else if (num_at(1) >= 1.0) gs.miter_limit = static_cast<float>(num_at(1));
            } else if (op == "d") {
                // 虚线模式：`[array] phase d`，长度存用户空间，绘制时按 CTM 缩放。
                gs.dash.clear();
                gs.dash_phase = static_cast<float>(num_at(1));
                if (const PDFValue* arr = opnd(2)) {
                    auto ad = resolver_.deref(arr);
                    if (ad && ad->is_array()) {
                        for (const PDFValue& el : ad->arr) {
                            if (el.is_number() && el.number() >= 0.0) {
                                gs.dash.push_back(static_cast<float>(el.number()));
                            }
                        }
                    }
                }
            } else if (op == "ri" || op == "i" ||
                       op == "BMC" || op == "BDC" || op == "EMC" || op == "MP" || op == "DP" ||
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

    // ---- 注解外观（/Annots 的 /AP /N 表单流）：收集后按外观空间 -> 页面空间矩阵解释 ----
    for (const PDFAnnotAppearance& ap : pdf_collect_annot_appearances(pd.get(), resolver_)) {
        GState ags;
        ags.ctm = ap.ctm;
        run(ap.content, ap.resources ? ap.resources.get() : nullptr, ags, 1);
    }
    return true;
}

}  // namespace pdfdoc
