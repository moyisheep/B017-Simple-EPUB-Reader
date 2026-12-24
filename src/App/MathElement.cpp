// MathElement.cpp — 见 MathElement.height。
#include "MathElement.h"

#include "../Engine/MathFontBridge.h"

#include <litehtml/document.h>
#include <litehtml/document_container.h>
#include <litehtml/render_item.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <tuple>

namespace srmath {
namespace {

std::string lower_ascii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

void esc_text(std::string& out, const std::string& s) {
    for (char c : s) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        default: out.push_back(c);
        }
    }
}

void esc_attr(std::string& out, const char* s) {
    for (const char* p = s; p && *p; ++p) {
        switch (*p) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out.push_back(*p);
        }
    }
}

bool is_void_math_tag(const std::string& t) {
    return t == "mspace" || t == "mprescripts" || t == "none" || t == "mglyph" ||
           t == "maligngroup" || t == "malignmark";
}

const char* const kMathAttrs[] = {
    "mathvariant", "scriptlevel", "displaystyle", "display", "open", "close",
    "separators", "width", "height", "depth", "linethickness", "notation",
    "rowspan", "columnspan", "columnalign", "stretchy", "fence", "form",
    "accent", "accentunder", "movablelimits", "mathsize", "mathcolor",
    "mathbackground", "rowlines", "columnlines", "frame", "framespacing",
    "equalrows", "equalcolumns", "rowalign", "columnwidth", "rowspacing",
    "symmetric", "maxsize", "minsize", "largeop", "bevelled", "alttext", "alt",
    "src", "dir", "side", "minlabelspacing", "subscriptshift", "superscriptshift",
    "lspace", "rspace"
};

// 原子 MathML 行内盒：尺寸取 el_math 的内容盒，基线由元素提供。
class render_item_math : public litehtml::render_item {
protected:
    void calc_intrinsic_size() override {}

    litehtml::pixel_t _render(litehtml::pixel_t x, litehtml::pixel_t y,
                              const litehtml::containing_block_context& containing_block_size,
                              litehtml::formatting_context* /*fmt_ctx*/, bool /*second_pass*/) override {
        calc_outlines(containing_block_size.outline_width());
        m_pos.move_to(x, y);
        litehtml::size sz;
        src_el()->get_content_size(sz, containing_block_size.width);
        m_pos.width = sz.width;
        m_pos.height = sz.height;
        // 行内公式不撑高行盒：盒子高度钳到继承行高，公式超出部分由 draw() 溢出绘制
        // （视觉仍是完整公式，但行距按正文口径）。行间公式保留完整高度。
        // SR_MATH_NO_CLAMP=1 关闭钳制：回归用例用它量修复前后的行距。
        const bool isBlock = src_el()->css().get_display() == litehtml::display_block;
        if (!isBlock) {
            static const bool noClamp = std::getenv("SR_MATH_NO_CLAMP") != nullptr;
            const float lineH = static_cast<float>(src_el()->css().line_height().computed_value);
            const float fullH = static_cast<float>(sz.height);
            // 只钳「轻微超高」（如 x²、√x）：明显高出一截的（行内分式）保留完整高度，
            // 宁可让该行变高，也不把分子分母压进上一行/下一行（重叠比行距更糟）。
            if (!noClamp && lineH > 0.0f && fullH > lineH && fullH <= lineH * 1.4f)
                m_pos.height = litehtml::pixel_t(lineH);
        }
        src_el()->css().line_height().computed_value = m_pos.height;
        m_pos.x += content_offset_left();
        m_pos.y += content_offset_top();
        return m_pos.width + content_offset_width();
    }

public:
    explicit render_item_math(std::shared_ptr<litehtml::element> el)
        : render_item(std::move(el)) {}

    std::shared_ptr<litehtml::render_item> clone() override {
        return std::make_shared<render_item_math>(src_el());
    }

    litehtml::pixel_t get_first_baseline() override {
        // 基线不得超过盒高：行内公式盒高被钳到行高后，若基线仍取完整公式基线，
        // 行盒会被重新撑开，钳制就白做了。
        if (auto* m = dynamic_cast<el_math*>(src_el().get())) {
            const litehtml::pixel_t base =
                content_offset_top() + litehtml::pixel_t(m->baseline_px());
            return std::min(height(), base);
        }
        return height() - margin_bottom();
    }

    litehtml::pixel_t get_last_baseline() override { return get_first_baseline(); }
};

} // namespace

el_math::el_math(const litehtml::document::ptr& doc) : litehtml::html_tag(doc) {
    m_css->set_display(litehtml::display_inline_block);   // 原子行内盒（同 el_image）
}

el_math::~el_math() { delete_fonts(); }

void el_math::delete_fonts() {
    auto doc = get_document();
    litehtml::document_container* cont = doc ? doc->container() : nullptr;
    if (cont) {
        for (auto& kv : fonts_) cont->delete_font(kv.second.height);
    }
    fonts_.clear();
}

void el_math::serialize_children(const litehtml::element::ptr& el, std::string& out) {
    if (!el) return;
    if (el->is_text()) {
        std::string t;
        el->get_text(t);
        esc_text(out, t);
        return;
    }
    if (el->is_comment()) return;
    const char* tagC = el->get_tagName();
    if (!tagC || !*tagC) return;
    const std::string raw = lower_ascii(tagC);
    const size_t colon = raw.find(':');
    const std::string tag = colon == std::string::npos ? raw : raw.substr(colon + 1);
    if (tag == "script") {
        // MathJax 式脚本（type="math/tex" / "math/tex; mode=display"）：JS 退役后
        // 没有渲染路径。把 TeX 源码当可见 mtext 排版，公式位置不留白；其余脚本丢弃。
        const char* type = el->get_attr("type");
        const std::string kind = type ? lower_ascii(type) : std::string();
        if (kind.rfind("math/tex", 0) == 0 || kind.rfind("math/mml", 0) == 0) {
            std::string src;
            el->get_text(src);
            if (src.empty()) {
                // 部分解析路径把脚本文本挂成子文本节点：逐个取回，避免漏掉内容。
                for (const auto& textChild : el->children()) {
                    if (!textChild->is_text()) continue;
                    std::string t;
                    textChild->get_text(t);
                    src += t;
                }
            }
            const size_t first = src.find_first_not_of(" \t\r\n");
            const size_t last = src.find_last_not_of(" \t\r\n");
            if (first != std::string::npos) {
                out += "<mtext>";
                esc_text(out, src.substr(first, last - first + 1));
                out += "</mtext>";
            }
        }
        return;
    }
    if (tag == "style" || tag == "head" || tag == "title") return;

    out += '<';
    out += tag;
    for (const char* a : kMathAttrs) {
        const char* v = el->get_attr(a);
        if (v && *v) {
            out += ' ';
            out += a;
            out += "=\"";
            esc_attr(out, v);
            out += '"';
        }
    }
    if (is_void_math_tag(tag)) {
        // HTML 解析器忽略非 void 元素的自闭合斜杠：<mspace/> / <mprescripts/> 的
        // 后续兄弟会被误挂成子节点。序列化时输出 <tag/> 并把子节点提升为兄弟。
        out += "/>";
        for (const auto& child : el->children()) serialize_children(child, out);
        return;
    }
    out += '>';
    for (const auto& child : el->children()) serialize_children(child, out);
    out += "</";
    out += tag;
    out += '>';
}

el_math::FontRec el_math::font_rec(int size, bool bold, bool italic) {
    const auto key = std::make_tuple(size, bold, italic);
    const auto it = fonts_.find(key);
    if (it != fonts_.end()) return it->second;

    FontRec rec;
    auto doc = get_document();
    litehtml::document_container* cont = doc ? doc->container() : nullptr;
    if (!cont) return rec;
    litehtml::font_description d;
    // 数学字面优先 STIX General（OFL，随应用部署）：数学符号/希腊字母全覆盖，
    // 度量与栅格路径同源；缺失时回退容器默认族。
    if (render::sdl_detail::math_font_available()) {
        d.family = "STIXGeneral";
    } else {
        const char* fam = cont->get_default_font_name();
        if (fam && *fam) d.family = fam;
    }
    d.size = litehtml::pixel_t(size);
    d.weight = bold ? 700 : 400;
    d.style = italic ? litehtml::font_style_italic : litehtml::font_style_normal;
    litehtml::font_metrics fm{};
    rec.height = cont->create_font(d, doc.get(), &fm);
    rec.asc = static_cast<int>(fm.ascent);
    rec.desc = static_cast<int>(fm.descent);
    if (rec.asc <= 0) rec.asc = size;
    if (rec.desc <= 0) rec.desc = std::max(2, size / 3);
    fonts_.emplace(key, rec);
    return rec;
}

void el_math::measure() {
    if (measured_) return;
    measured_ = true;   // 防重入（font_rec 不回调本函数，仍保守）

    auto doc = get_document();
    litehtml::document_container* cont = doc ? doc->container() : nullptr;
    const int new_fs = static_cast<int>(css().get_font_size());
    // 字体句柄跨 measure 复用：重排/滚动回退不再反复 create_font/delete_font
    // （每次注册都要进全局句柄表 + 族名解析）。只有根字号变了才整批回收。
    if (new_fs != root_fs_) delete_fonts();
    root_fs_ = new_fs > 0 ? new_fs : 16;
    if (!cont) return;

    std::string mml;
    for (const auto& child : children()) serialize_children(child, mml);

    TextMetrics tm;
    tm.width = [this](const std::string& t, int sz, bool b, bool i) -> int {
        const FontRec f = font_rec(sz, b, i);
        if (!f.height) return static_cast<int>(t.size()) * std::max(1, sz / 2);
        return static_cast<int>(get_document()->container()->text_width(t.c_str(), f.height));
    };
    tm.ascent = [this](int sz, bool b, bool i) { return font_rec(sz, b, i).asc; };
    tm.descent = [this](int sz, bool b, bool i) { return font_rec(sz, b, i).desc; };
    // 墨迹盒：间隔/根号顶线右端/重音贴合都按墨迹量（见 MathLayout.height MathOp::ink_*）。
    tm.ink_bbox = [this](const std::string& t, int sz, bool b, bool i,
                         int* l, int* top, int* r, int* bottom) -> bool {
        const FontRec f = font_rec(sz, b, i);
        if (!f.height) return false;
        float fl = 0, ft = 0, fr = 0, fb = 0;
        if (!render::sdl_detail::text_ink_box(f.height, t.c_str(), static_cast<float>(sz),
                                              &fl, &ft, &fr, &fb))
            return false;
        *l = static_cast<int>(std::lround(fl));
        *top = static_cast<int>(std::lround(ft));
        *r = static_cast<int>(std::lround(fr));
        *bottom = static_cast<int>(std::lround(fb));
        return true;
    };
    // 度量身份（族名 + 数学字面可用性）：参与排版缓存键，换字体/换书不会串用。
    // 私有字体变更由 PortableContainer::sync_private_fonts 清缓存兜底。
    {
        std::uint64_t tag = 1469598103934665603ULL;
        auto mix = [&tag](std::uint64_t v) {
            tag ^= v + 0x9e3779b97f4a7c15ULL + (tag << 6) + (tag >> 2);
        };
        for (const char* p = cont->get_default_font_name(); p && *p; ++p)
            mix(static_cast<unsigned char>(*p));
        mix(render::sdl_detail::math_font_available() ? 1u : 0u);
        mix(static_cast<std::uint64_t>(root_fs_));
        // 几何口径版本：接入墨迹盒后，同一字体/字号会产出与旧口径不同的排版，
        // 必须让进程级 LRU 失效（否则重排/缩放回退会命中旧几何）。
        mix(0x535232303034ULL);   // "SR2004" = SIMP-52 ink-bbox 口径
        tm.tag = tag;
    }

    // <math display="block">：行间公式才能把 limits 压到运算符上下方、放大大型运算符。
    const char* displayAttr = get_attr("display");
    const bool displayBlock = displayAttr && lower_ascii(displayAttr) == "block";
    m_css->set_display(displayBlock ? litehtml::display_block
                                    : litehtml::display_inline_block);
    layout_ = layout_mathml(mml, &tm, root_fs_, displayBlock);
    alt_ = layout_.alt;
    // 未知标签由 MathLayout 逐节点降级为子序列（不再整段退回纯文本）；
    // 仅无可绘制内容时走 alt 文本兜底。
    fallback_ = !layout_.ok;
    if (fallback_ && alt_.empty()) alt_ = "[math]";   // 不可排版也要可见，不能空白
    if (fallback_) {
        const FontRec f = font_rec(root_fs_, false, false);
        fallback_w_ = f.height ? static_cast<int>(cont->text_width(alt_.c_str(), f.height)) : 0;
        layout_baseline_ = f.asc;
    } else {
        layout_baseline_ = layout_.baseline;
    }
}

std::string el_math::selection_text() {
    measure();
    return alt_;
}

void el_math::compute_styles(bool recursive) {    litehtml::html_tag::compute_styles(recursive);
    measured_ = false;
    measure();
}

void el_math::get_content_size(litehtml::size& sz, litehtml::pixel_t /*max_width*/) {
    measure();
    if (fallback_) {
        sz.width = litehtml::pixel_t(std::max(1, fallback_w_));
        const FontRec f = font_rec(root_fs_, false, false);
        sz.height = litehtml::pixel_t(std::max(1, f.asc + f.desc));
    } else {
        sz.width = litehtml::pixel_t(std::max(1, layout_.width));
        sz.height = litehtml::pixel_t(std::max(1, layout_.height));
    }
}

void el_math::draw(litehtml::uint_ptr hdc, litehtml::pixel_t x, litehtml::pixel_t y,
                   const litehtml::position* clip, const litehtml::clipping* clip_chain,
                   const std::shared_ptr<litehtml::render_item>& ri) {
    litehtml::html_tag::draw(hdc, x, y, clip, clip_chain, ri);
    measure();
    auto doc = get_document();
    litehtml::document_container* cont = doc ? doc->container() : nullptr;
    if (!cont || !ri) return;

    litehtml::position pos = ri->pos();
    pos.x += x;
    pos.y += y;
    if (clip && !pos.does_intersect(clip)) return;

    const litehtml::web_color color = css().get_color();
    if (fallback_) {
        const FontRec f = font_rec(root_fs_, false, false);
        litehtml::draw_text_opt opt;
        opt.font = f.height;
        opt.color = color;
        opt.pos = litehtml::position(pos.x, pos.y, litehtml::pixel_t(0), litehtml::pixel_t(f.asc + f.desc));
        opt.clip = clip_chain;
        cont->draw_text(hdc, alt_.c_str(), opt);
        return;
    }

    // mathcolor：op 自带颜色时覆盖元素颜色（mstyle mathcolor 沿子树继承）。
    auto op_color = [](const litehtml::web_color& base, const MathOp& op) {
        if (op.color == 0) return base;
        litehtml::web_color c = base;
        c.alpha = static_cast<litehtml::byte>((op.color >> 24) & 0xFF);
        c.red = static_cast<litehtml::byte>((op.color >> 16) & 0xFF);
        c.green = static_cast<litehtml::byte>((op.color >> 8) & 0xFF);
        c.blue = static_cast<litehtml::byte>(op.color & 0xFF);
        return c;
    };
    // 相邻同名样式文本合批：一次 draw_text 省掉逐条的字体查找/分段/裁剪设置。
    // 合批条件严格：同基线、同字号/粗斜/颜色、且首尾**恰好相接**、且拼接后的度量
    // 宽度等于两段宽度之和（跨边界若有 kerning/连字会不等，此时保持逐条绘制，
    // 保证合批前后像素完全一致）。
    size_t opIndex = 0;
    while (opIndex < layout_.ops.size()) {
        const MathOp& op = layout_.ops[opIndex];
        if (op.kind == OpKind::Text) {
            const FontRec f = font_rec(op.size, op.bold, op.italic);
            if (!f.height) { ++opIndex; continue; }
            std::string merged;
            int runW = static_cast<int>(cont->text_width(op.text.c_str(), f.height));
            size_t next = opIndex + 1;
            while (next < layout_.ops.size()) {
                const MathOp& n2 = layout_.ops[next];
                if (n2.kind != OpKind::Text || n2.size != op.size || n2.bold != op.bold ||
                    n2.italic != op.italic || n2.color != op.color || n2.y != op.y ||
                    n2.x != op.x + runW)
                    break;
                const std::string candidate =
                    (merged.empty() ? op.text : merged) + n2.text;
                const int candidateW =
                    static_cast<int>(cont->text_width(candidate.c_str(), f.height));
                const int partW = static_cast<int>(cont->text_width(n2.text.c_str(), f.height));
                if (candidateW != runW + partW) break;
                merged = candidate;
                runW = candidateW;
                ++next;
            }
            // draw_text 基线 = tp.y + ascent；op.y 已是基线 → tp.y = op.y - ascent。
            const litehtml::position tp(pos.x + op.x, pos.y + op.y - f.asc,
                                        litehtml::pixel_t(0),
                                        litehtml::pixel_t(f.asc + f.desc));
            litehtml::draw_text_opt op_opt;
            op_opt.font  = f.height;
            op_opt.color = op_color(color, op);
            op_opt.pos   = tp;
            op_opt.clip  = clip_chain;
            cont->draw_text(hdc, (merged.empty() ? op.text : merged).c_str(), op_opt);
            opIndex = next;
            continue;
        }
        if (op.kind == OpKind::HLine) {
            // 横/竖线一律**整数 DIP**落位与整数厚度：容器侧 push_clip 用 (int) 截断、
            // fill_rect 用 lround，两者对 `y − thick/2` 这种半像素相位会算到相邻行而
            // **交集为空**——奇数厚度（1 DIP）的分式条因此整条消失（SIMP-52 实测，
            // 24 px 字号下 6 个分式 2 个 0 行；同时刻 thick=2 的条两行满值）。
            // 改成整数取值后两条路径落在同一行，不再相消。
            const int thick = std::max(1, op.thick);
            const bool vertical = (op.y2 != op.y1) && (op.x2 == op.x1);
            const int x1 = static_cast<int>(std::lround(op.x1));
            const int y1 = static_cast<int>(std::lround(op.y1));
            const int x2 = static_cast<int>(std::lround(op.x2));
            const int y2 = static_cast<int>(std::lround(op.y2));
            litehtml::position box;
            if (vertical) {
                // 竖线：宽 thick、高 |y2−y1|（menclose 左右底、长除竖干、msline 竖线）
                const int top = std::min(y1, y2);
                box = litehtml::position(pos.x + x1 - thick / 2, pos.y + top,
                                         litehtml::pixel_t(thick),
                                         litehtml::pixel_t(std::max(1, std::abs(y2 - y1))));
            } else {
                const int left = std::min(x1, x2);
                const int top = y1 - thick / 2;
                box = litehtml::position(pos.x + left, pos.y + top,
                                         litehtml::pixel_t(std::max(1, std::abs(x2 - x1))),
                                         litehtml::pixel_t(thick));
            }
            litehtml::background_layer layer;
            layer.border_box = box;
            layer.origin_box = box;
            layer.clip_box = box;
            layer.repeat = litehtml::background_repeat_no_repeat;
            cont->draw_solid_fill(hdc, layer, op_color(color, op), clip_chain);
        } else if (op.kind == OpKind::Radical) {
            // 根号：√ 钩子字形按头部预留宽限幅（大字号字形会溢出到被开方体上），
            // 顶部横线覆盖被开方体，竖干补齐字形顶到横线之间的间隙。
            const int boxH = std::max(8, op.y2 - op.y);
            const int headW = std::max(10, op.size > 0 ? op.size : boxH);
            // 钩子字形上限须小于头部预留宽：嵌套根号每层右移 headW-4，
            // 字形 advance 一旦超过该值就会压到被开方体的首字上。
            const int glyphFs = std::clamp(boxH, 10, headW * 4 / 5);
            const litehtml::web_color rc = op_color(color, op);
            const FontRec f = font_rec(glyphFs, false, false);
            int glyphW = std::max(6, glyphFs / 2);
            if (f.height) {
                const litehtml::position tp(pos.x + op.x, pos.y + op.y2 - f.asc,
                                            litehtml::pixel_t(0),
                                            litehtml::pixel_t(f.asc + f.desc));
                litehtml::draw_text_opt sqrt_opt;
                sqrt_opt.font  = f.height;
                sqrt_opt.color = rc;
                sqrt_opt.pos   = tp;
                sqrt_opt.clip  = clip_chain;
                cont->draw_text(hdc, "\xE2\x88\x9A", sqrt_opt);
                glyphW = std::max(glyphW,
                                  static_cast<int>(cont->text_width("\xE2\x88\x9A", f.height)));
            }
            // 顶线与竖干同厚（RadicalRuleThickness），且与 HLine 一样按整数 DIP 落位：
            // 半像素相位会被容器 clip/lround 的分歧吃掉（见上面 HLine 分支的注释）。
            const int rt = std::max(1, op.thick);
            auto fill_h = [&](int x1, int y1, int x2) {
                litehtml::background_layer layer;
                layer.border_box = litehtml::position(
                    pos.x + x1, pos.y + y1 - rt / 2, litehtml::pixel_t(std::max(1, x2 - x1)),
                    litehtml::pixel_t(rt));
                layer.origin_box = layer.border_box;
                layer.clip_box = layer.border_box;
                layer.repeat = litehtml::background_repeat_no_repeat;
                cont->draw_solid_fill(hdc, layer, rc, clip_chain);
            };
            const int stemX = op.x + std::min(headW - 2, std::max(2, glyphW - 1));
            const int lineY = op.y + 1;
            fill_h(stemX, lineY, op.x2);
            const int glyphTop = op.y2 - (f.height ? f.asc : glyphFs);
            if (glyphTop > lineY + 2) {
                litehtml::background_layer layer;
                layer.border_box = litehtml::position(
                    pos.x + stemX - rt / 2, pos.y + lineY, litehtml::pixel_t(rt),
                    litehtml::pixel_t(glyphTop - lineY));
                layer.origin_box = layer.border_box;
                layer.clip_box = layer.border_box;
                layer.repeat = litehtml::background_repeat_no_repeat;
                cont->draw_solid_fill(hdc, layer, rc, clip_chain);
            }
        }
        ++opIndex;
    }
}

std::shared_ptr<litehtml::render_item> el_math::create_render_item(
    const std::shared_ptr<litehtml::render_item>& parent_ri) {
    if (css().get_display() == litehtml::display_none) return nullptr;
    auto ret = std::make_shared<render_item_math>(shared_from_this());
    ret->parent(parent_ri);
    return ret;
}

} // namespace srmath
