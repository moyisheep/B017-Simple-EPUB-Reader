// 本轮安全/边界修复的轻量回归测试：零第三方依赖，随默认构建编译并由 CTest 驱动。
// 覆盖：书内资源 URL 白名单（get_binary / resolve_path 共用）、解析游标有界推进
// （DIRM 防 size_t 下溢）、HTML 文本转义。其余修复由完整构建 + 代码审查保证。
#define NOMINMAX
#include "../Book/TextUtil.h"

#include <cstdio>

namespace {
int g_fail = 0;
int g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; }
    else ++g_pass;
}
}

int main() {
    // ---- 1. 本地资源 URL 白名单 ----
    using bookutil::is_unsafe_local_resource;
    check(!is_unsafe_local_resource("cover.jpg"),        "relative image allowed");
    check(!is_unsafe_local_resource("css/main.css"),     "nested relative allowed");
    check(!is_unsafe_local_resource("img.v2.png"),       "dots inside filename allowed");
    check(is_unsafe_local_resource(""),                  "empty rejected");
    check(is_unsafe_local_resource("http://x/a.png"),    "http scheme rejected");
    check(is_unsafe_local_resource("https://x/y"),       "https scheme rejected");
    check(is_unsafe_local_resource("file:///etc/passwd"),"file scheme rejected");
    check(is_unsafe_local_resource("/etc/passwd"),       "posix absolute rejected");
    check(is_unsafe_local_resource("\\Windows\\a.dll"),  "windows absolute rejected");
    check(is_unsafe_local_resource("C:/Windows/win.ini"),"drive letter rejected");
    check(is_unsafe_local_resource("D:\\secret.txt"),    "drive letter backslash rejected");
    check(is_unsafe_local_resource("../../secret.txt"),  "parent traversal rejected");
    check(is_unsafe_local_resource("a/../b.png"),        "embedded parent traversal rejected");
    check(is_unsafe_local_resource("..\\b.png"),         "windows parent traversal rejected");

    // ---- 2. 有界推进（防 size_t 回绕 / 越界读） ----
    using bookutil::checked_advance;
    size_t p = 0;
    check(checked_advance(p, 4, 10) && p == 4,           "normal advance");
    check(checked_advance(p, 6, 10) && p == 10,          "advance exactly to end");
    check(checked_advance(p, 0, 10) && p == 10,          "zero step at end");
    check(!checked_advance(p, 1, 10) && p == 10,         "overrun rejected, pos unchanged");
    check(!checked_advance(p, static_cast<size_t>(-1), 10), "huge step cannot wrap around");
    p = 11;
    check(!checked_advance(p, 0, 10),                    "already-out-of-range pos rejected");

    // ---- 3. HTML 转义（预览气泡注入面） ----
    check(bookutil::escape_html_txt("<a&b>") == "&lt;a&amp;b&gt;", "html escape");

    // ---- 4. UTF-8 字节预算截断（TXT 目录标签防半截汉字） ----
    // 预算落在 3 字节汉字中间时回退到字符起点，结果必须仍是合法 UTF-8。
    const std::string zh = "第一章你好世界";   // 每字 3 字节
    for (size_t budget = 0; budget <= zh.size() + 2; ++budget) {
        const std::string clipped = bookutil::utf8_clip(zh, budget);
        check(clipped.size() <= budget, "utf8_clip respects byte budget");
        // plat::utf8_to_utf16 对非法序列返回空串：合法（含空串除外）即通过。
        if (!clipped.empty())
            check(!plat::utf8_to_utf16(clipped).empty(), "utf8_clip never cuts mid-character");
    }
    check(bookutil::utf8_clip(zh, 48) == zh, "utf8_clip no-op within budget");
    check(bookutil::utf8_clip("abc", 3) == "abc", "utf8_clip exact ascii budget");
    check(bookutil::utf8_clip("abc", 2) == "ab", "utf8_clip ascii budget");

    if (g_fail) { std::printf("hardening: %d FAILED\n", g_fail); return 1; }
    std::printf("hardening: %d checks passed\n", g_pass);
    return 0;
}
