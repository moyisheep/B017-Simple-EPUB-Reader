// MathElement.cpp — 见 MathElement.h。
#include "MathElement.h"

#include "../Engine/MathFontBridge.h"

#include <litehtml/document.h>
#include <litehtml/document_container.h>
#include <litehtml/render_item.h>

#include <algorithm>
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
        if (auto* m = dynamic_cast<el_math*>(src_el().get()))
            return content_offset_top() + litehtml::pixel_t(m->baseline_px());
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
        for (auto& kv : fonts_) cont->delete_font(kv.second.h);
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
    const std::string tag = lower_ascii(tagC);
    if (tag == "script" || tag == "style" || tag == "head" || tag == "title") return;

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
    rec.h = cont->create_font(d, doc.get(), &fm);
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
    delete_fonts();

    auto doc = get_document();
    litehtml::document_container* cont = doc ? doc->container() : nullptr;
    root_fs_ = static_cast<int>(css().get_font_size());
    if (root_fs_ <= 0) root_fs_ = 16;
    if (!cont) return;

    std::string mml;
    for (const auto& child : children()) serialize_children(child, mml);

    TextMetrics tm;
    tm.width = [this](const std::string& t, int sz, bool b, bool i) -> int {
        const FontRec f = font_rec(sz, b, i);
        if (!f.h) return static_cast<int>(t.size()) * std::max(1, sz / 2);
        return static_cast<int>(get_document()->container()->text_width(t.c_str(), f.h));
    };
    tm.ascent = [this](int sz, bool b, bool i) { return font_rec(sz, b, i).asc; };
    tm.descent = [this](int sz, bool b, bool i) { return font_rec(sz, b, i).desc; };

    layout_ = layout_mathml(mml, &tm, root_fs_);
    alt_ = layout_.alt;
    // 未知标签由 MathLayout 逐节点降级为子序列（不再整段退回纯文本）；
    // 仅无可绘制内容时走 alt 文本兜底。
    fallback_ = !layout_.ok;
    if (fallback_) {
        const FontRec f = font_rec(root_fs_, false, false);
        fallback_w_ = f.h ? static_cast<int>(cont->text_width(alt_.c_str(), f.h)) : 0;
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
        const litehtml::position tp(pos.x, pos.y, litehtml::pixel_t(0),
                                    litehtml::pixel_t(f.asc + f.desc));
        cont->draw_text(hdc, alt_.c_str(), f.h, color, tp, clip_chain);
        return;
    }

    for (const auto& op : layout_.ops) {
        if (op.kind == OpKind::Text) {
            const FontRec f = font_rec(op.size, op.bold, op.italic);
            if (!f.h) continue;
            // draw_text 基线 = tp.y + ascent；op.y 已是基线 → tp.y = op.y - ascent
            // 会使基线落在 op.y（与光栅路径同口径）。此前误用 op.y - asc 作 tp.y
            // 再被 draw_text 加 asc，基线落在 op.y（正确）——但 asc 用的是 op.size
            // 对应字体的 asc，与 tp 高度字段无关，保持。
            const litehtml::position tp(pos.x + op.x, pos.y + op.y - f.asc,
                                        litehtml::pixel_t(0),
                                        litehtml::pixel_t(f.asc + f.desc));
            cont->draw_text(hdc, op.text.c_str(), f.h, color, tp, clip_chain);
        } else if (op.kind == OpKind::HLine) {
            const int thick = std::max(1, op.thick);
            litehtml::background_layer layer;
            layer.border_box = litehtml::position(
                pos.x + op.x1, pos.y + op.y1 - litehtml::pixel_t(thick / 2.0f),
                litehtml::pixel_t(op.x2 - op.x1), litehtml::pixel_t(thick));
            layer.origin_box = layer.border_box;
            layer.clip_box = layer.border_box;
            layer.repeat = litehtml::background_repeat_no_repeat;
            cont->draw_solid_fill(hdc, layer, color, clip_chain);
        } else if (op.kind == OpKind::Radical) {
            // 根号：√ 钩子字形按头部预留宽限幅（大字号字形会溢出到被开方体上），
            // 顶部横线覆盖被开方体，竖干补齐字形顶到横线之间的间隙。
            const int boxH = std::max(8, op.y2 - op.y);
            const int headW = std::max(10, op.size > 0 ? op.size : boxH);
            // 钩子字形上限须小于头部预留宽：嵌套根号每层右移 headW-4，
            // 字形 advance 一旦超过该值就会压到被开方体的首字上。
            const int glyphFs = std::clamp(boxH, 10, headW * 4 / 5);
            const FontRec f = font_rec(glyphFs, false, false);
            int glyphW = std::max(6, glyphFs / 2);
            if (f.h) {
                const litehtml::position tp(pos.x + op.x, pos.y + op.y2 - f.asc,
                                            litehtml::pixel_t(0),
                                            litehtml::pixel_t(f.asc + f.desc));
                cont->draw_text(hdc, "\xE2\x88\x9A", f.h, color, tp, clip_chain);
                glyphW = std::max(glyphW,
                                  static_cast<int>(cont->text_width("\xE2\x88\x9A", f.h)));
            }
            auto fill_h = [&](int x1, int y1, int x2) {
                litehtml::background_layer layer;
                layer.border_box = litehtml::position(
                    pos.x + x1, pos.y + y1, litehtml::pixel_t(std::max(1, x2 - x1)),
                    litehtml::pixel_t(1));
                layer.origin_box = layer.border_box;
                layer.clip_box = layer.border_box;
                layer.repeat = litehtml::background_repeat_no_repeat;
                cont->draw_solid_fill(hdc, layer, color, clip_chain);
            };
            const int stemX = op.x + std::min(headW - 2, std::max(2, glyphW - 1));
            const int lineY = op.y + 1;
            fill_h(stemX, lineY, op.x2);
            const int glyphTop = op.y2 - (f.h ? f.asc : glyphFs);
            if (glyphTop > lineY + 2) {
                litehtml::background_layer layer;
                layer.border_box = litehtml::position(
                    pos.x + stemX, pos.y + lineY, litehtml::pixel_t(1),
                    litehtml::pixel_t(glyphTop - lineY));
                layer.origin_box = layer.border_box;
                layer.clip_box = layer.border_box;
                layer.repeat = litehtml::background_repeat_no_repeat;
                cont->draw_solid_fill(hdc, layer, color, clip_chain);
            }
        }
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
