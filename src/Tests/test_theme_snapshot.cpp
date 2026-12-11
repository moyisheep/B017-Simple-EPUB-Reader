// 跨线程主题快照回归：is_dark() 原子读、snapshot() 单次读取自洽，
// 写线程来回切主题时读者不得看到撕裂状态。
#include "../Core/Theme.h"

#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static bool dark_of(const theme::ThemeTokens& t)
{
    const auto& bg = t.content_bg;
    return 0.299f * bg.r + 0.587f * bg.g + 0.114f * bg.b < 0.5f;
}

int main()
{
    theme::apply(theme::LIGHT);
    CHECK(!theme::is_dark());
    {
        auto v = theme::snapshot();
        CHECK(v && !v->dark);
        CHECK(v->tokens.content_bg.r == theme::current().content_bg.r);
    }

    theme::apply(theme::DARK);
    CHECK(theme::is_dark());
    {
        auto v = theme::snapshot();
        CHECK(v && v->dark);
        CHECK(v->tokens.content_bg.r == theme::current().content_bg.r);
    }

    theme::apply(theme::SEPIA);
    CHECK(!theme::is_dark());
    CHECK(!theme::snapshot()->dark);

    // 自定义主题同样发布快照。
    theme::ThemeTokens custom = theme::current();
    custom.content_bg = Color4F{ 0.1f, 0.1f, 0.1f, 1.0f };
    theme::apply_custom(custom);
    CHECK(theme::is_dark());
    {
        auto v = theme::snapshot();
        CHECK(v && v->dark && dark_of(v->tokens));
    }

    // 并发：写者反复切主题，读者只做原子读；每份快照的 token 与夜间标志必须自洽。
    std::atomic<bool> stop{ false };
    std::atomic<int> bad{ 0 };
    std::thread writer([&] {
        for (int i = 0; i < 20000; ++i) theme::apply((i & 1) ? theme::DARK : theme::LIGHT);
        stop.store(true, std::memory_order_release);
    });
    std::vector<std::thread> readers;
    for (int t = 0; t < 3; ++t) {
        readers.emplace_back([&] {
            while (!stop.load(std::memory_order_acquire)) {
                auto v = theme::snapshot();
                if (!v) { bad.fetch_add(1); continue; }
                if (v->dark != dark_of(v->tokens)) bad.fetch_add(1);
                (void)theme::is_dark();
            }
        });
    }
    writer.join();
    for (auto& th : readers) th.join();
    CHECK(bad.load() == 0);

    theme::apply(theme::LIGHT);
    if (g_fail == 0) std::printf("theme_snapshot OK\n");
    return g_fail == 0 ? 0 : 1;
}
