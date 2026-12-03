// A5-5：video/audio/iframe 降级占位回归（头文件纯算法，无外部依赖）
#include "../Book/MediaFallback.h"

#include <cstdio>
#include <string>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static int count_of(const std::string& s, const std::string& sub) {
    int n = 0;
    size_t p = 0;
    while ((p = s.find(sub, p)) != std::string::npos) { ++n; p += sub.size(); }
    return n;
}

int main() {
    // 1) 成对 video：整段替换为占位，原标签消失
    {
        const std::string html =
            "<p>前段 <video src=\"m.mp4\" controls><track/></video> 后段</p>";
        auto r = srhtml::replace_media_placeholders(html);
        CHECK(r.video == 1);
        CHECK(r.audio == 0 && r.iframe == 0);
        CHECK(count_of(r.html, "<video") == 0);
        CHECK(count_of(r.html, "sr-media-fallback") == 1);
        CHECK(r.html.find("[视频]") != std::string::npos);
        CHECK(r.html.find("前段") != std::string::npos);
        CHECK(r.html.find("后段") != std::string::npos);
    }

    // 2) 自闭合 audio；3) iframe 成对；大小写不敏感
    {
        const std::string html =
            "<p>A <AUDIO src=\"a.mp3\"/> B <IFRAME src=\"x.html\"></IFRAME></p>";
        auto r = srhtml::replace_media_placeholders(html);
        CHECK(r.audio == 1);
        CHECK(r.iframe == 1);
        CHECK(r.video == 0);
        CHECK(count_of(r.html, "<audio") == 0);
        CHECK(count_of(r.html, "<iframe") == 0);
        CHECK(r.html.find("[音频]") != std::string::npos);
        CHECK(r.html.find("[嵌入页面]") != std::string::npos);
    }

    // 4) 无媒体元素：原样返回，计数全 0
    {
        const std::string html = "<p>普通正文 <b>加粗</b> 无媒体。</p>";
        auto r = srhtml::replace_media_placeholders(html);
        CHECK(r.video == 0 && r.audio == 0 && r.iframe == 0);
        CHECK(r.html == html);
    }

    if (g_fail == 0) std::printf("test_media_fallback: all passed\n");
    return g_fail ? 1 : 0;
}
