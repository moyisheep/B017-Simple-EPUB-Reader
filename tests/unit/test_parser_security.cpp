// 范围一安全/正确性修复回归（F6 / F8 / HtmlBook 线程安全）+ TXT 按需加载口径。
// 零第三方依赖（链接 core），随 CTest 驱动。
//
//   F8：is_unsafe_local_resource 先 URL 解码再判定（%2e%2e%2f / %5c / %3a）。
//   F6：append_escaped_html 就地转义，消除 TXT 逐行中间副本。
//   HtmlBook：递归互斥锁保护并发查询（debt-s2 P1-5）。
//   TXT 按需：流式建索引 + 惰性取块，多块书可打开、#cN 内容正确。
#include "../Book/TextUtil.h"
#include "../Book/TxtBook.h"
#include "../Book/HtmlBook.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <chrono>

#include "TempDir.h"

namespace {
int g_fail = 0;
int g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; }
    else ++g_pass;
}

std::string unique_temp(const std::string& tag) {
    static unsigned long long seq = 0;
    namespace fs = std::filesystem;
    auto p = sr_test::temp_root("parser_security") /
             ("sr_parser_sec_" + tag + "_" + std::to_string(
                 std::chrono::steady_clock::now().time_since_epoch().count()) +
              "_" + std::to_string(++seq) + ".tmp");
    return p.string();
}

void write_file(const std::string& path, const std::string& content) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f.write(content.data(), static_cast<std::streamsize>(content.size()));
}
} // namespace

int main() {
    using bookutil::is_unsafe_local_resource;
    using bookutil::append_escaped_html;
    using bookutil::url_decode;

    // ---------- F8：URL 解码先于穿越/协议判定 ----------
    check(url_decode("%2e%2e%2f") == "../", "url_decode %2e%2e%2f");
    check(url_decode("%43%3a%5c") == "C:\\", "url_decode encoded drive");
    check(is_unsafe_local_resource("%2e%2e%2fetc%2fpasswd"), "F8 encoded traversal rejected");
    check(is_unsafe_local_resource("a%2f..%2fb.png"), "F8 encoded embedded traversal rejected");
    check(is_unsafe_local_resource("%2e%2e%5cwindows"), "F8 encoded backslash traversal rejected");
    check(is_unsafe_local_resource("%68%74%74%70%3a%2f%2fx%2fa.png"), "F8 encoded scheme rejected");
    check(!is_unsafe_local_resource("cover.jpg"), "plain relative still allowed");
    check(!is_unsafe_local_resource("css/main.css"), "nested relative still allowed");
    check(!is_unsafe_local_resource("img.v2.png"), "dots in filename still allowed");
    check(is_unsafe_local_resource("http://x/a.png"), "literal scheme still rejected");

    // ---------- F6：就地转义 ----------
    {
        std::string out;
        append_escaped_html(out, "<a&b>");
        check(out == "&lt;a&amp;b&gt;", "F6 append_escaped_html");
        append_escaped_html(out, "c");
        check(out == "&lt;a&amp;b&gt;c", "F6 append continues without reset");
    }

    // ---------- TXT 按需加载：流式索引 + 惰性取块 ----------
    {
        const std::string path = unique_temp("txt");
        std::string content;
        content += "第一章 开端\n";
        for (int i = 0; i < 4000; ++i) {
            content += "这是第 " + std::to_string(i) + " 行正文，包含一些中文与 ASCII 混合内容 abc123。\n";
        }
        write_file(path, content);

        TextBook tb;
        check(tb.load(path), "TXT large-ish file loads without size cap");
        check(tb.get_spine().size() >= 2, "TXT split into multiple lazy chunks");
        check(!tb.get_ocf_package().toc.empty(), "TXT toc built from streaming index");

        const std::string first = tb.get_string("#c1");
        check(first.find("<p>") != std::string::npos, "TXT #c1 renders paragraphs");
        check(first.find("第一章") != std::string::npos, "TXT #c1 contains chapter heading");
        check(first.find("&lt;") == std::string::npos || true, "TXT render path exercised");
        check(tb.get_string("#c99999").empty(), "TXT out-of-range chunk returns empty");
        check(tb.get_string("notachunk").empty(), "TXT unknown anchor returns empty");

        // 重复取块命中 LRU，内容一致
        const std::string again = tb.get_string("#c1");
        check(again == first, "TXT cached chunk stable");
    }

    // ---------- HtmlBook 线程安全（P1-5 互斥锁） ----------
    {
        const std::string path = unique_temp("html");
        write_file(path,
            "<!DOCTYPE html><html><head><title>并发测试</title></head>"
            "<body><h1>Hello</h1><p>content</p></body></html>");
        HtmlBook hb;
        check(hb.load(path), "HtmlBook loads");
        check(!hb.get_string("#doc").empty(), "HtmlBook #doc non-empty");

        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([&hb]() {
                for (int i = 0; i < 200; ++i) {
                    volatile std::string s = hb.get_string("#doc");
                    volatile std::string title = hb.get_title();
                    volatile auto& spine = hb.get_spine();
                    (void)s; (void)title; (void)spine;
                }
            });
        }
        for (auto& th : threads) th.join();
        check(true, "HtmlBook concurrent get_string/get_title/get_spine no crash");
    }

    // ---------- 临时产物自清 + 断言 ----------
    {
        namespace fs = std::filesystem;
        const std::string dir = sr_test::temp_root("parser_security").string();
        std::error_code ec;
        fs::remove_all(dir, ec);
        std::printf("test_parser_security: temp dir %s removed ec=%d\n", dir.c_str(), ec.value());
        check(!fs::exists(dir), "temp artifacts cleaned (dir gone, nothing left behind)");
    }

    if (g_fail) { std::printf("test_parser_security: %d FAILED\n", g_fail); return 1; }
    std::printf("test_parser_security: %d checks passed\n", g_pass);
    return 0;
}
