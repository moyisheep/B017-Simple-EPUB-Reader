#ifndef MARKDOWN_BOOK_H
#define MARKDOWN_BOOK_H

#include "html_book.h"

// Markdown 阅读：cmark-gfm 解析（GitHub Flavored Markdown：
// 表格 / 删除线 / 任务列表 / 自动链接），渲染复用 HtmlBook 管线与本地资源读取。
class MarkdownBook : public HtmlBook {
public:
    bool load(const std::string& utf8_path) override;
    std::string get_version() override;
};

#endif // MARKDOWN_BOOK_H
