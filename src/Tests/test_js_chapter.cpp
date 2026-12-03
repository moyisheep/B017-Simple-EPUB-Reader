// 章节 JS 接入的回归测试：验证真实执行、DOM 回写、保真序列化与沙箱中止。
#include "../Engine/JsChapter.h"

#include <cstdio>
#include <string>

namespace {
int g_fail = 0;
int g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; }
    else ++g_pass;
}
std::size_t occurrences(const std::string& s, const std::string& sub) {
    std::size_t n = 0, p = 0;
    while ((p = s.find(sub, p)) != std::string::npos) { ++n; p += sub.size(); }
    return n;
}
}

int main() {
    using srjs::run_chapter_scripts;

    // 1. 无脚本：零解析、原样返回（保证绝大多数章节渲染完全不变）
    const std::string plain =
        "<html><body><p id=\"a\" class=\"x\">Hello &amp; bye</p></body></html>";
    auto r = run_chapter_scripts(plain, true);
    check(r.html == plain && !r.executed, "no script: unchanged, zero work");

    const std::string with =
        "<html><body><p id=\"a\">A</p>"
        "<script>document.getElementById('a').textContent='B';</script>"
        "</body></html>";

    // 2. 开关关闭：不做任何处理
    r = run_chapter_scripts(with, false);
    check(r.html == with && !r.executed, "disabled: unchanged");

    // 3. 真实执行 + textContent 回写 + 原始属性保真
    r = run_chapter_scripts(with, true);
    check(r.executed && r.script_count == 1, "script executed");
    check(r.html.find(">B</p>") != std::string::npos, "textContent writeback");
    check(r.html.find("<script") == std::string::npos, "script removed from output");
    check(r.html.find("id=\"a\"") != std::string::npos, "original attr preserved");

    // 4. style / className 回写，camelCase→kebab-case，未触碰属性原样保留
    const std::string h2 =
        "<html><body><div id=\"d\" class=\"old\" data-k=\"v1\" title=\"T\">t</div>"
        "<script>var e=document.getElementById('d');"
        "e.style.color='blue';e.style.fontSize='14px';e.className='new';</script>"
        "</body></html>";
    r = run_chapter_scripts(h2, true);
    check(r.html.find("color: blue") != std::string::npos, "style writeback");
    check(r.html.find("font-size: 14px") != std::string::npos, "camelCase to kebab-case");
    check(r.html.find("class=\"new\"") != std::string::npos, "className writeback");
    check(r.html.find("data-k=\"v1\"") != std::string::npos &&
          r.html.find("title=\"T\"") != std::string::npos, "untouched attrs preserved");

    // 5. querySelectorAll 批量操作
    const std::string h3 =
        "<html><body><p class=\"q\">1</p><p class=\"q\">2</p>"
        "<script>document.querySelectorAll('.q').forEach(function(e){e.textContent='Z';});</script>"
        "</body></html>";
    r = run_chapter_scripts(h3, true);
    check(occurrences(r.html, ">Z</p>") == 2, "querySelectorAll batch write");

    // 6. 看门狗：死循环被中止，章节仍可渲染（2s 预算）
    const std::string h4 =
        "<html><body><p id=\"p\">ok</p><script>while(true){}</script></body></html>";
    r = run_chapter_scripts(h4, true);
    check(!r.error.empty(), "watchdog reports interruption");
    check(r.html.find("id=\"p\"") != std::string::npos &&
          r.html.find("ok") != std::string::npos, "chapter still renders after timeout");

    // 7. console 捕获
    const std::string h5 =
        "<html><body><script>console.log('hi', 42);</script></body></html>";
    r = run_chapter_scripts(h5, true);
    check(r.console_lines >= 1, "console captured");

    // 8. 自闭合外链脚本不吞掉后续 HTML
    const std::string h6 =
        "<html><body><p>keep</p><script src=\"a.js\"/></body></html>";
    r = run_chapter_scripts(h6, true);
    check(r.html.find("keep") != std::string::npos, "self-closing script handled safely");
    check(r.html.find("</body>") != std::string::npos, "document structure intact");

    if (g_fail) { std::printf("js_chapter: %d FAILED\n", g_fail); return 1; }
    std::printf("js_chapter: %d checks passed\n", g_pass);
    return 0;
}
