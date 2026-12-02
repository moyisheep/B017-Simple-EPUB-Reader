// LocaleFallback 回归：候选 locale 依次回退选择（注入 probe，隔离真实 setlocale）。
#define NOMINMAX
#include "../Core/LocaleFallback.h"

#include <cstdio>
#include <set>
#include <string>
#include <vector>

namespace {
int g_fail = 0;
int g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; }
    else ++g_pass;
}

std::set<std::string> g_available;

bool probe_injected(const std::string& name) {
    return g_available.count(name) != 0;
}

const std::vector<std::string> kCandidates = { "C.UTF-8", "C.utf8", "C" };
}

int main()
{
    // 1. 默认可用（全部候选可用）→ 返回首个候选；调用方在默认可用时不进入回退（等价不动）。
    g_available = { "C.UTF-8", "C.utf8", "C" };
    check(srlocale::pick_fallback(kCandidates, probe_injected) == "C.UTF-8",
          "first available candidate picked");

    // 2. C.UTF-8 不可用 → 回退 C.utf8。
    g_available = { "C.utf8", "C" };
    check(srlocale::pick_fallback(kCandidates, probe_injected) == "C.utf8",
          "fall back to C.utf8 when C.UTF-8 unavailable");

    // 3. C.UTF-8 / C.utf8 不可用 → 回退 C。
    g_available = { "C" };
    check(srlocale::pick_fallback(kCandidates, probe_injected) == "C",
          "fall back to C when utf8 variants unavailable");

    // 4. 全不可用 → 返回空串，且不崩溃。
    g_available.clear();
    check(srlocale::pick_fallback(kCandidates, probe_injected).empty(),
          "empty result when no locale available");

    std::printf("locale_fallback: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
