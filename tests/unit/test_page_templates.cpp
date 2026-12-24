// PageTemplates 模板渲染回归：替换/未知名保留/单次扫描/缺标记兜底/提示页。
#include "../App/PageTemplates.h"

#include <cstdio>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

int main()
{
    using Vars = std::vector<std::pair<std::string, std::string>>;

    const std::string tpl =
        "<html><body><h1>{{title}}</h1><div>{{body}}</div><i>{{unknown}}</i></body></html>";
    const Vars vars = {{"title", "T"}, {"body", "<p>B</p>"}};
    const std::string out = page_templates::render(tpl, "{{body}}", vars);
    CHECK(out ==
        "<html><body><h1>T</h1><div><p>B</p></div><i>{{unknown}}</i></body></html>");

    // 替换值中出现的 {{title}} 不得被递归展开。
    const std::string once = page_templates::render(
        "<a>{{v}}</a>", nullptr, Vars{{"v", "{{v}}"}, {"title", "X"}});
    CHECK(once == "<a>{{v}}</a>");

    // 缺结构标记 / 空模板 → 空串，由调用方展示提示页。
    CHECK(page_templates::render(tpl, "{{nav}}", vars).empty());
    CHECK(page_templates::render("", nullptr, vars).empty());

    // 非法页面名不拼接路径（load 返回空串，不读写文件）。
    CHECK(page_templates::load("../evil").empty());

    const std::string miss = page_templates::missing_page("about");
    CHECK(miss.find("about.html") != std::string::npos);
    CHECK(miss.find("ui") != std::string::npos);

    if (g_fail == 0) std::printf("test_page_templates: OK\n");
    return g_fail == 0 ? 0 : 1;
}
