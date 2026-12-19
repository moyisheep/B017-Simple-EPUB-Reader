#include "PageRenderPlan.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace page_render {
namespace {

int clamp_int(int value, int lo, int hi) {
    return value < lo ? lo : (value > hi ? hi : value);
}

int ceil_to_step(int value, int step) {
    if (step <= 1) return value;
    return ((value + step - 1) / step) * step;
}

int normalized_rotation(int rotation) {
    int r = rotation % 360;
    if (r < 0) r += 360;
    return r;
}

} // namespace

// ---------- 纯几何函数 ----------

double PageGeometry::display_aspect() const {
    double w = width_pt;
    double h = height_pt;
    if (w <= 0.0 || h <= 0.0) return 0.0;
    const int rot = normalized_rotation(rotation);
    if (rot == 90 || rot == 270) std::swap(w, h);
    return w / h;
}

int quantize_bucket(int target_width_px) {
    if (target_width_px <= 0) return kBucketMin;
    const int clamped = clamp_int(target_width_px, kBucketMin, kBucketMax);
    const int stepped = ceil_to_step(clamped, kBucketStep);
    return stepped > kBucketMax ? kBucketMax : stepped;
}

bool bucket_matches(int bucket_width, int target_width_px) {
    if (bucket_width <= 0 || target_width_px <= 0) return false;
    const long long diff = std::llabs(static_cast<long long>(bucket_width) - target_width_px);
    return diff * kBucketMatchDen <= static_cast<long long>(target_width_px) * kBucketMatchNum;
}

DisplayBox display_box(int target_width_px, const PageGeometry& geometry) {
    DisplayBox box;
    if (target_width_px <= 0) return box;
    const double aspect = geometry.display_aspect();
    if (aspect <= 0.0) return box;
    box.x = 0;
    box.y = 0;
    box.width = target_width_px;
    box.height = std::max(1, static_cast<int>(std::lround(target_width_px / aspect)));
    return box;
}

// ---------- RenderPlan ----------

RenderPlan::RenderPlan(PlanConfig config) : m_config(config) {
    if (m_config.page_count < 0) m_config.page_count = 0;
    if (m_config.viewport_height_px <= 0) m_config.viewport_height_px = 1200;
    m_config.max_inflight_sharp = std::max(1, m_config.max_inflight_sharp);
    m_config.max_inflight_preview = std::max(1, m_config.max_inflight_preview);
    m_entries.assign(static_cast<size_t>(m_config.page_count), Entry{});
    m_sharp_slots.assign(static_cast<size_t>(m_config.max_inflight_sharp), Slot{});
    m_preview_slots.assign(static_cast<size_t>(m_config.max_inflight_preview), Slot{});
}

int RenderPlan::settle_ms() const {
    switch (m_last_source) {
    case ChangeSource::Zoom:
    case ChangeSource::Resize:
        return kZoomSettleMs;
    default:
        return kScrollSettleMs;
    }
}

int RenderPlan::band_of_top(int band_top_px) const {
    if (m_config.mode != ViewMode::Continuous) return -1;
    const int top = std::max(0, band_top_px);
    return top / m_config.viewport_height_px;
}

void RenderPlan::mark_generation() { ++m_generation; }

void RenderPlan::show_page(int page, int target_width_px, const PageGeometry& geometry,
                           int64_t now_ms) {
    mark_generation();
    if (m_config.page_count <= 0) {
        m_current_page = -1;
        return;
    }
    m_current_page = clamp_int(page, 0, m_config.page_count - 1);
    m_target_width = target_width_px;
    m_target_bucket = quantize_bucket(target_width_px);
    m_preview_bucket = quantize_bucket(std::max(kBucketMin, target_width_px / 2));
    m_geometry = geometry;
    m_band = (m_config.mode == ViewMode::Continuous) ? 0 : -1;
    m_last_change_ms = now_ms;
    m_last_source = ChangeSource::Page;
}

void RenderPlan::change_geometry(int target_width_px, const PageGeometry& geometry,
                                 ChangeSource source, int64_t now_ms) {
    if (source != ChangeSource::Zoom && source != ChangeSource::Resize) {
        source = ChangeSource::Resize;
    }
    if (target_width_px == m_target_width && m_target_bucket == quantize_bucket(target_width_px)) {
        // 桶位未变：只需记下最近的动作用来判去抖，无需作废在飞结果。
        m_geometry = geometry;
        m_last_change_ms = now_ms;
        m_last_source = source;
        return;
    }
    mark_generation();
    m_target_width = target_width_px;
    m_target_bucket = quantize_bucket(target_width_px);
    m_preview_bucket = quantize_bucket(std::max(kBucketMin, target_width_px / 2));
    m_geometry = geometry;
    m_last_change_ms = now_ms;
    m_last_source = source;
}

void RenderPlan::scroll_to(int page, int band_top_px, int64_t now_ms) {
    if (m_config.page_count <= 0) return;
    const int clamped_page = clamp_int(page, 0, m_config.page_count - 1);
    const int band = band_of_top(band_top_px);
    const bool page_changed = clamped_page != m_current_page;
    const bool band_changed = band != m_band;
    if (!page_changed && !band_changed) {
        // 带内平移不改变任何渲染键，只更新去抖计时。
        m_last_change_ms = now_ms;
        m_last_source = ChangeSource::Scroll;
        return;
    }
    mark_generation();
    m_current_page = clamped_page;
    m_band = band;
    m_last_change_ms = now_ms;
    m_last_source = ChangeSource::Scroll;
}

BucketLevel RenderPlan::level_of(int page) const {
    if (!page_valid(page)) return BucketLevel::None;
    return m_entries[static_cast<size_t>(page)].level;
}

int RenderPlan::bucket_of(int page) const {
    if (!page_valid(page)) return 0;
    return m_entries[static_cast<size_t>(page)].bucket_width;
}

bool RenderPlan::is_sharp(int page) const { return level_of(page) == BucketLevel::Sharp; }

bool RenderPlan::settled(int64_t now_ms) const {
    return now_ms - m_last_change_ms >= settle_ms();
}

DisplayBox RenderPlan::box() const { return display_box(m_target_width, m_geometry); }

int RenderPlan::inflight() const {
    int count = 0;
    for (const auto& slot : m_sharp_slots) if (slot.busy) ++count;
    for (const auto& slot : m_preview_slots) if (slot.busy) ++count;
    return count;
}

bool RenderPlan::is_failed(const RenderKey& key) const {
    for (const auto& item : m_failed) {
        if (item == key) return true;
    }
    return false;
}

bool RenderPlan::up_to_date(int page) const {
    if (!page_valid(page)) return false;
    const Entry& entry = m_entries[static_cast<size_t>(page)];
    if (entry.level != BucketLevel::Sharp) return false;
    if (entry.band != m_band) return false;
    return entry.bucket_width == m_target_bucket || bucket_matches(entry.bucket_width, m_target_width);
}

bool RenderPlan::has_preview(int page) const {
    if (!page_valid(page)) return false;
    const Entry& entry = m_entries[static_cast<size_t>(page)];
    if (entry.level == BucketLevel::None) return false;
    return entry.bucket_width >= m_preview_bucket;
}

bool RenderPlan::try_emit_preview(int page, RenderTask& out) const {
    if (!page_valid(page)) return false;
    if (has_preview(page)) return false;
    RenderKey key{page, m_preview_bucket, m_band};
    if (is_failed(key)) return false;
    out.key = key;
    out.preview = true;
    out.priority = (page == m_current_page) ? kPriorityPreviewCurrent : kPriorityPreviewNext;
    out.generation = m_generation;
    return true;
}

bool RenderPlan::try_emit_sharp(int page, RenderTask& out) const {
    if (!page_valid(page)) return false;
    if (up_to_date(page)) return false;
    RenderKey key{page, m_target_bucket, m_band};
    if (is_failed(key)) return false;
    out.key = key;
    out.preview = false;
    if (page == m_current_page) {
        out.priority = kPrioritySharpCurrent;
    } else if (std::abs(page - m_current_page) <= kPrefetchRadius) {
        out.priority = (page > m_current_page) ? kPrioritySharpNext : kPrioritySharpPrev;
    } else {
        out.priority = kPrioritySharpNext;
    }
    out.generation = m_generation;
    return true;
}

std::vector<RenderTask> RenderPlan::advance(int64_t now_ms) {
    std::vector<RenderTask> tasks;

    // 代次已变的在飞任务作废（结果仍会回来，但不再占用槽位与缓存）。
    for (auto& slot : m_sharp_slots) {
        if (slot.busy && slot.generation != m_generation) slot.busy = false;
    }
    for (auto& slot : m_preview_slots) {
        if (slot.busy && slot.generation != m_generation) slot.busy = false;
    }

    if (!page_valid(m_current_page)) return tasks;

    // 1) 当前页预览桶：最高优先级，不受去抖限制。
    bool preview_for_current = false;
    for (const auto& slot : m_preview_slots) {
        if (slot.busy && slot.key.page == m_current_page) preview_for_current = true;
    }
    for (auto& slot : m_preview_slots) {
        if (slot.busy) continue;
        RenderTask task;
        if (!try_emit_preview(m_current_page, task)) break;
        slot.busy = true;
        slot.preview = true;
        slot.key = task.key;
        slot.generation = task.generation;
        slot.start_ms = now_ms;
        preview_for_current = true;
        tasks.push_back(task);
        break;
    }

    // 2) 当前页目标桶：停手之后才发，且不与同页预览并行（同页两次渲染合并成一次）。
    const bool preview_queued_for_current = [&] {
        if (preview_for_current) return true;
        for (const auto& slot : m_preview_slots) {
            if (slot.busy && slot.key.page == m_current_page) return true;
        }
        return false;
    }();
    if (settled(now_ms) && !preview_queued_for_current) {
        for (auto& slot : m_sharp_slots) {
            if (slot.busy) continue;
            RenderTask task;
            if (!try_emit_sharp(m_current_page, task)) break;
            slot.busy = true;
            slot.preview = false;
            slot.key = task.key;
            slot.generation = task.generation;
            slot.start_ms = now_ms;
            tasks.push_back(task);
            break;
        }
    }

    // 3) 预取：当前页已达标（或有目标桶在飞）后，用空闲预览槽预取相邻页。
    const bool current_ready = up_to_date(m_current_page);
    if (current_ready || preview_queued_for_current) {
        bool sharp_current_inflight = false;
        for (const auto& slot : m_sharp_slots) {
            if (slot.busy && slot.key.page == m_current_page) sharp_current_inflight = true;
        }
        if (current_ready || sharp_current_inflight) {
            for (int delta = 1; delta <= kPrefetchRadius; ++delta) {
                for (int sign = 1; sign >= -1; sign -= 2) {
                    const int page = m_current_page + sign * delta;
                    if (page < 0 || page >= m_config.page_count) continue;
                    for (auto& slot : m_preview_slots) {
                        if (slot.busy) continue;
                        RenderTask task;
                        if (!try_emit_preview(page, task)) continue;
                        slot.busy = true;
                        slot.preview = true;
                        slot.key = task.key;
                        slot.generation = task.generation;
                        slot.start_ms = now_ms;
                        tasks.push_back(task);
                        break;
                    }
                }
            }
        }
    }

    std::stable_sort(tasks.begin(), tasks.end(),
                     [](const RenderTask& a, const RenderTask& b) { return a.priority < b.priority; });
    return tasks;
}

void RenderPlan::complete(const RenderKey& key, int64_t /*now_ms*/) {
    for (auto& slot : m_sharp_slots) {
        if (slot.busy && slot.key == key) slot.busy = false;
    }
    for (auto& slot : m_preview_slots) {
        if (slot.busy && slot.key == key) slot.busy = false;
    }
    if (!page_valid(key.page)) return;
    if (key.bucket_width <= 0) return;
    // 迟到的旧代次结果仍可进缓存（更高桶位是资产）：它不会让 up_to_date 误判 ——
    // up_to_date 同时要求桶位命中当前目标、条带命中当前带，否则会再排一次终稿渲染。

    Entry& entry = m_entries[static_cast<size_t>(key.page)];
    const bool is_target_level = key.bucket_width >= m_target_bucket;
    if (is_target_level) {
        entry.level = BucketLevel::Sharp;
        entry.bucket_width = key.bucket_width;
        entry.band = key.band;
        return;
    }
    if (entry.level == BucketLevel::Sharp) return;   // 不降级
    entry.level = BucketLevel::Preview;
    entry.bucket_width = key.bucket_width;
    entry.band = key.band;
}

void RenderPlan::fail(const RenderKey& key, int64_t /*now_ms*/) {
    for (auto& slot : m_sharp_slots) {
        if (slot.busy && slot.key == key) slot.busy = false;
    }
    for (auto& slot : m_preview_slots) {
        if (slot.busy && slot.key == key) slot.busy = false;
    }
    if (!key.valid()) return;
    if (!is_failed(key)) m_failed.push_back(key);
}

std::vector<RenderKey> RenderPlan::pinned() const {
    std::vector<RenderKey> keys;
    auto push = [&keys](const RenderKey& key) {
        if (!key.valid()) return;
        for (const auto& existing : keys) {
            if (existing == key) return;
        }
        keys.push_back(key);
    };

    if (page_valid(m_current_page)) {
        const Entry& current = m_entries[static_cast<size_t>(m_current_page)];
        if (current.level != BucketLevel::None) {
            push(RenderKey{m_current_page, current.bucket_width, current.band});
        }
    }
    const int next = m_current_page + 1;
    if (page_valid(next)) {
        const Entry& entry = m_entries[static_cast<size_t>(next)];
        if (entry.level != BucketLevel::None) push(RenderKey{next, entry.bucket_width, entry.band});
    }
    if (page_valid(m_current_page)) {
        push(RenderKey{m_current_page, m_preview_bucket, m_band});
    }
    return keys;
}

} // namespace page_render
