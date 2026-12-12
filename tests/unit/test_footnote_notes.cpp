// epub:type 脚注纯函数回归：
//   1) attr_has_token：空白分词 + ASCII 大小写不敏感 + 整词匹配
//   2) same_doc_fragment：仅 "#id" 视为同章片段
#include "../Engine/FootnoteNotes.h"

#include <cstdio>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

int main() {
    CHECK(footnote::attr_has_token("noteref", "noteref"));
    CHECK(footnote::attr_has_token(" footnote   NoteRef ", "noteref"));
    CHECK(!footnote::attr_has_token("noteref2", "noteref"));
    CHECK(!footnote::attr_has_token("", "noteref"));
    CHECK(!footnote::attr_has_token(nullptr, "noteref"));
    CHECK(footnote::attr_has_token("doc-noteref", "doc-noteref"));

    CHECK(footnote::same_doc_fragment("#fn1") == "fn1");
    CHECK(footnote::same_doc_fragment("ch2.xhtml#fn1").empty());
    CHECK(footnote::same_doc_fragment("#").empty());
    CHECK(footnote::same_doc_fragment("").empty());

    if (g_fail == 0) std::printf("test_footnote_notes: all passed\n");
    return g_fail ? 1 : 0;
}
