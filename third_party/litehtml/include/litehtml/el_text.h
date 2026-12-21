#ifndef LITEHTML_EL_TEXT_H
#define LITEHTML_EL_TEXT_H

#include "element.h"
#include "document.h"
#include <optional>

namespace litehtml
{
    class el_text : public element
    {
      protected:
        std::string m_text;
        // Text to render instead of m_text (text-transform, collapsed white space, tabs)
        std::optional<std::string> m_transformed_text;
        size                       m_size;
        bool                       m_draw_spaces;

        const std::string& display_text() const
        {
            return m_transformed_text ? *m_transformed_text : m_text;
        }

      public:
        el_text(const char* text, const document::ptr& doc);

        void get_text(std::string& text) const override;

        const std::string* rendered_text() const override
        {
            return &display_text();
        }
        void compute_styles(bool recursive) override;
        bool is_text() const override
        {
            return true;
        }

        void        draw(uint_ptr hdc, pixel_t x, pixel_t y, const position* clip, const clipping* clip_chain,
                         const std::shared_ptr<render_item>& ri) override;
        std::string dump_get_name() override;

        // 绘制串（draw() 实际交给容器的那个串）：text-transform / 空白折叠生效时
        // 与 get_text() 返回的 m_text 长度不同，宿主按字符做几何/复制必须用这个。
        const std::string& drawn_text() const { return display_text(); }
        // 空白项是否参与绘制（false 时 draw() 直接 return，但仍占排版宽度）。
        bool draws_spaces() const { return m_draw_spaces; }

        std::vector<std::tuple<std::string, std::string>> dump_get_attrs() override;

      protected:
        void get_content_size(size& sz, pixel_t max_width) override;
    };
} // namespace litehtml

#endif // LITEHTML_EL_TEXT_H
