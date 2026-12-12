// 可观测性批：环形面包屑回归——容量 64、超量丢弃最旧、顺序稳定、清空、分类/细节落盘。
#define NOMINMAX
#include "../Core/Breadcrumbs.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {
int g_fail = 0;
int g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; }
    else ++g_pass;
}
}

int main()
{
    auto& bc = obs::Breadcrumbs::instance();
    bc.clear();

    // ---- 1. 少量入环，快照保留顺序（旧 → 新） ----
    bc.push("book", "open a.epub");
    bc.push("render", "spine=0 w=800");
    bc.push("ui", "find bar");
    auto snap = bc.snapshot();
    check(snap.size() == 3, "three entries recorded");
    check(snap.at(0).find("book") != std::string::npos, "first category = book");
    check(snap.at(2).find("find bar") != std::string::npos, "last message kept");

    // ---- 2. 容量上限：推入 80 条，只留最新 64，最旧被丢弃 ----
    bc.clear();
    for (int i = 0; i < 80; ++i) {
        char msg[24];
        std::snprintf(msg, sizeof(msg), "item %d", i);
        bc.push("test", msg);
    }
    snap = bc.snapshot();
    check(snap.size() == obs::Breadcrumbs::kCapacity, "ring capped at 64");
    check(snap.size() == 64, "capacity literal = 64");
    check(snap.at(0).find("item 16") != std::string::npos, "oldest dropped, entry 16 first");
    check(snap.at(63).find("item 79") != std::string::npos, "newest kept last");

    // ---- 3. clear 后为空 ----
    bc.clear();
    check(bc.snapshot().empty(), "clear empties the ring");

    // ---- 4. 便利入口与快照通道 ----
    obs::crumb("palette", "open");
    auto via = obs::crumb_snapshot();
    check(via.size() == 1, "crumb() convenience entry works");
    check(via.at(0).find("palette") != std::string::npos, "snapshot carries category");
    bc.clear();

    std::printf("breadcrumbs: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
