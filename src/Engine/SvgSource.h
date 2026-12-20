// SvgSource.h —— 内联 SVG 源码的命名空间前缀归一（core 层）。
//
// litehtml 侧接受 `<svg:svg>` / `<svg:image xlink:href=…>` 这类带命名空间前缀的写法，
// 直接交给 lunasvg 会解析失败（返回空文档 → 盒尺寸 0 → 整页空白）。这里只剥标签名
// 位置上的 `svg:` 前缀，属性名（含 `xlink:href`）与文本内容一概不动。
//
// 放在 core 层是因为 Engine/MathRaster（core）与 Render/SvgCache（render）都要用，
// 上层头不得被下层包含——两边都包含这一个头即可。
#ifndef SR_SVGSOURCE_H
#define SR_SVGSOURCE_H

#include <cctype>
#include <cstddef>
#include <string>

namespace svgsrc
{
inline std::string normalize_namespace(const std::string& markup)
{
    if (markup.find("svg:") == std::string::npos) return markup;
    std::string out;
    out.reserve(markup.size());
    for (std::size_t i = 0; i < markup.size();)
    {
        if (markup[i] == '<')
        {
            out.push_back(markup[i++]);
            if (i < markup.size() && markup[i] == '/') out.push_back(markup[i++]);
            // 只剥标签名首位的 "svg:"：`<svg:svg>`/`</svg:image>` 会命中，
            // 属性值里的 "svg:"（如 xmlns 声明）不在这个位置，不受影响。
            if (markup.compare(i, 4, "svg:") == 0 && i + 4 < markup.size() &&
                std::isalpha(static_cast<unsigned char>(markup[i + 4])))
            {
                i += 4;
            }
            continue;
        }
        out.push_back(markup[i++]);
    }
    return out;
}
} // namespace svgsrc

#endif // SR_SVGSOURCE_H
