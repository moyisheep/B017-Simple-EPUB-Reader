// 外部 scheme 判定回归：bookutil::is_external_scheme（EPUB 包内引用分类的唯一入口）。
//
// 正向用例锁「该拦的都拦」：10 个表内 scheme + 大小写/混合大小写；
// 反向用例锁「不该拦的一个都不能拦」——把 '../images/x.png'、'/favicon.ico'、
// 'OEBPS/Fonts/X.ttf' 判成外部，会让真正要查的包内引用被跳过（静默丢图/丢样式）；
// 边界用例锁「冒号不等于 scheme」：'data.json'、'a:b.png'、'files/x.png'。
#include "../Book/TextUtil.h"

#include <cstdio>
#include <string>

namespace {

int g_fail = 0;
int g_pass = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++g_fail;
    } else {
        ++g_pass;
    }
}

void expect_external(const char* url) {
    const bool got = bookutil::is_external_scheme(url);
    if (!got) std::printf("FAIL: expected external: %s\n", url);
    check(got, url);
}

void expect_internal(const char* url) {
    const bool got = bookutil::is_external_scheme(url);
    if (got) std::printf("FAIL: expected internal: %s\n", url);
    check(!got, url);
}

} // namespace

int main() {
    // ---- 正向：表内 scheme ----
    expect_external("http://example.com/a.png");
    expect_external("https://example.com/a.png");
    expect_external("mailto:someone@example.com");
    expect_external("javascript:void(0)");
    expect_external("data:image/png;base64,iVBORw0KGgo=");
    expect_external("res:///opt/sony/ebook/FONT/zw-himalaya.ttf");
    expect_external("res:///../../../../Windows/fonts/zw-himalaya.ttf");
    expect_external("file:///favicon.png");
    expect_external("ms-its:help.chm::/page.htm");
    expect_external("mhtml:archive.mht!page.htm");
    expect_external("jar:file:///app/res.jar!/img/x.png");
    // 大小写不敏感（真实书里出现过 HTTP:// 与 FILE://）
    expect_external("HTTP://example.com/a.png");
    expect_external("Https://example.com/a.png");
    expect_external("FILE:///favicon.png");
    expect_external("Res:///opt/sony/ebook/FONT/x.ttf");
    expect_external("MS-ITS:help.chm::/page.htm");

    // ---- 反向：包内引用一律不得判成外部 ----
    expect_internal("../images/x.png");
    expect_internal("../../images/x.png");
    expect_internal("/favicon.ico");
    expect_internal("OEBPS/Fonts/X.ttf");
    expect_internal("OEBPS/Fonts/X.ttf?v=2");
    expect_internal("images/a.png#frag");
    expect_internal("Text/chapter1.xhtml");
    expect_internal("./cover.jpg");
    expect_internal("");

    // ---- 边界：冒号 / 前缀相似都不是 scheme ----
    expect_internal("data.json");            // 无冒号
    expect_internal("data/cover.jpg");       // 目录名像 scheme
    expect_internal("res/font.ttf");         // 目录名像 scheme
    expect_internal("files/x.png");          // 与 file: 前缀相似
    expect_internal("a:b.png");              // 有冒号但 'a:' 不在表内
    expect_internal("OEBPS/a:b.png");        // 冒号前出现 '/'：是路径
    expect_internal("images/1:2.png");       // 同上
    expect_internal("httpsx://example.com/a.png");  // 前缀更长，不是表内 scheme

    std::printf("test_url_scheme: pass=%d fail=%d\n", g_pass, g_fail);
    if (g_pass == 0) {
        std::printf("FAIL: no assertion ran\n");
        return 1;
    }
    return g_fail == 0 ? 0 : 1;
}
