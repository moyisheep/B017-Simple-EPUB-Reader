#include "WordCount.h"

#include <string>
#include <vector>

#include <gumbo.h>

namespace bookword {
namespace {

// 迭代式 DFS：恶意文档可构造数万层嵌套标签，递归遍历会直接爆栈。
void extract_text_from_node(GumboNode* node, std::string& output) {
    if (!node) return;
    std::vector<GumboNode*> stack{ node };
    while (!stack.empty()) {
        GumboNode* cur = stack.back();
        stack.pop_back();
        if (!cur) continue;
        if (cur->type == GUMBO_NODE_TEXT) {
            if (cur->v.text.text) output.append(cur->v.text.text);
            if (output.size() > MAX_TEXT_BYTES) return;
            continue;
        }
        if (cur->type != GUMBO_NODE_ELEMENT) continue;
        if (cur->v.element.tag == GUMBO_TAG_SCRIPT ||
            cur->v.element.tag == GUMBO_TAG_STYLE) continue;
        GumboVector* children = &cur->v.element.children;
        // 逆序入栈以保持前序（左→右）文本顺序
        for (unsigned int i = children->length; i > 0; --i)
            stack.push_back(static_cast<GumboNode*>(children->data[i - 1]));
    }
}

} // namespace

size_t count_html(const std::string& html_content) {
    if (html_content.empty()) return 0;
    GumboOutput* output = gumbo_parse(html_content.c_str());
    if (!output || !output->root) return 0;
    std::string raw_text;
    extract_text_from_node(output->root, raw_text);
    gumbo_destroy_output(&kGumboDefaultOptions, output);
    return count_text(raw_text);
}

} // namespace bookword
