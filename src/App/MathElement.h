// MathElement.height — 容器层原生 MathML 元素（el_math）
//
// 与栅格路径相对：litehtml 文档保留原始 <math> 子树，容器 create_element 返回
// srmath::el_math；元素按真实字体度量排版（srmath::MathLayout + TextMetrics），
// 自定义 render_item 作为原子行内盒参与 litehtml 行布局，draw() 直接经
// document_container 的原语绘制文本与线条（无 PNG、随字号/缩放/主题原生）。
//
// 仅支持 MathLayout 子集；未知标签逐节点降级为子序列，无可绘制内容时才整段退回 alt 文本。
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <tuple>

#include <litehtml.h>

#include "../Engine/MathLayout.h"

namespace srmath {

class el_math : public litehtml::html_tag {
public:
    explicit el_math(const litehtml::document::ptr& doc);
    ~el_math() override;

    bool is_replaced() const override { return true; }
    void compute_styles(bool recursive = true) override;
    void get_content_size(litehtml::size& sz, litehtml::pixel_t max_width) override;
    void draw(litehtml::uint_ptr hdc, litehtml::pixel_t x, litehtml::pixel_t y,
              const litehtml::position* clip, const litehtml::clipping* clip_chain,
              const std::shared_ptr<litehtml::render_item>& ri) override;
    std::shared_ptr<litehtml::render_item> create_render_item(
        const std::shared_ptr<litehtml::render_item>& parent_ri) override;
    std::string dump_get_name() override { return "math"; }

    // render_item_math 用于行内基线对齐。
    int baseline_px() const { return layout_baseline_; }

    // 字符级选择索引用：公式的可读纯文本（MathLayout::alt，等同浏览器 textContent）。
    // 索引在排版完成后构建，measure() 幂等，此处再调一次保证 alt_ 就绪。
    std::string selection_text();

private:
    struct FontRec {
        union { litehtml::uint_ptr h = 0; litehtml::uint_ptr height; };
        int asc = 0;
        int desc = 0;
    };
    FontRec font_rec(int size, bool bold, bool italic);
    void measure();
    void delete_fonts();
    static void serialize_children(const litehtml::element::ptr& el, std::string& out);

    MathLayout layout_;
    bool measured_ = false;
    bool fallback_ = false;
    std::string alt_;
    int fallback_w_ = 0;
    int root_fs_ = 16;
    int layout_baseline_ = 0;
    std::map<std::tuple<int, bool, bool>, FontRec> fonts_;
};

} // namespace srmath
