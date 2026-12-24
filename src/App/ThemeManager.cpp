// ThemeManager.cpp — 见 ThemeManager.height。
#include "ThemeManager.h"

#include <utility>
#include <vector>

namespace theme_mgr {

namespace {

struct Entry {
    int id;
    Observer cb;
};

std::vector<Entry> g_observers;
int g_nextId = 1;

} // namespace

int subscribe(Observer cb)
{
    const int id = g_nextId++;
    g_observers.push_back(Entry{ id, std::move(cb) });
    return id;
}

void unsubscribe(int id)
{
    for (auto it = g_observers.begin(); it != g_observers.end(); ++it) {
        if (it->id == id) {
            g_observers.erase(it);
            return;
        }
    }
}

void notify()
{
    // 先拷贝回调快照：观察者在回调内 subscribe/unsubscribe 不会使本轮迭代失效。
    std::vector<Observer> cbs;
    cbs.reserve(g_observers.size());
    for (const auto& e : g_observers) cbs.push_back(e.cb);
    for (auto& cb : cbs)
        if (cb) cb();
}

std::size_t observer_count() { return g_observers.size(); }

void reset() { g_observers.clear(); }

} // namespace theme_mgr
