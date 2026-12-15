// C3：UI 状态库（settings.toml 只留偏好；tabs/toc_state 落 State.db + GC）。
#pragma once

#include <functional>
#include <mutex>
#include <string>

#include "../Book/SqliteDb.h"

namespace ui_portable {

class UiStateStore {
public:
    static UiStateStore& get();

    bool put(const std::string& key, const std::string& value);
    bool get(const std::string& key, std::string& out);
    bool erase(const std::string& key);
    void for_each_prefix(
        const std::string& prefix,
        const std::function<void(const std::string&, const std::string&)>& fn);
    // 仅保留该前缀下 updated_us 最新的 keep 行。
    int prune_prefix(const std::string& prefix, int keep);

    UiStateStore(const UiStateStore&) = delete;
    UiStateStore& operator=(const UiStateStore&) = delete;

private:
    UiStateStore() = default;

    void ensure_open_locked();
    void close_locked();

    std::mutex mu_;
    srutil::SqliteDb db_;
    std::string path_;
};

} // namespace ui_portable
