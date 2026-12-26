#include "PDFRaster.h"

#include <algorithm>
#include <cmath>

namespace pdfdoc {

namespace {

constexpr int kSubSamples = 4;

struct Edge {
    float x0, y0, x1, y1;
    int dir;
};

// double → int 的安全落点：NaN/inf/超范围先夹到 [lo, hi] 再转换（直接 static_cast 是 UB）。
int clamp_to_int(double v, int lo, int hi) {
    if (!(v == v)) return lo;  // NaN
    if (v <= static_cast<double>(lo)) return lo;
    if (v >= static_cast<double>(hi)) return hi;
    return static_cast<int>(v);
}

void add_edge(std::vector<Edge>& edges, float x0, float y0, float x1, float y1) {
    if (y0 == y1) return;
    if (y0 < y1) {
        edges.push_back(Edge{x0, y0, x1, y1, +1});
    } else {
        edges.push_back(Edge{x1, y1, x0, y0, -1});
    }
}


// 一个像素行的覆盖度累加（与 fill_subpaths 同一算法），结果写进 row[w]。
void scanline_coverage(const std::vector<Edge>& edges, bool even_odd, int y, int w,
                       std::vector<float>& row) {
    std::fill(row.begin(), row.end(), 0.f);
    std::vector<std::pair<float, int>> xs;
    const float wgt = 1.f / kSubSamples;
    for (int s = 0; s < kSubSamples; ++s) {
        const float sy = static_cast<float>(y) + (static_cast<float>(s) + 0.5f) / kSubSamples;
        xs.clear();
        for (const Edge& e : edges) {
            if (sy >= e.y0 && sy < e.y1) {
                const float t = (sy - e.y0) / (e.y1 - e.y0);
                xs.emplace_back(e.x0 + t * (e.x1 - e.x0), e.dir);
            }
        }
        if (xs.size() < 2) continue;
        std::sort(xs.begin(), xs.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        float span_start = 0.f;
        int winding = 0;
        bool inside = false;
        for (const auto& p : xs) {
            bool closing = false;
            if (even_odd) {
                if (!inside) {
                    span_start = p.first;
                    inside = true;
                } else {
                    inside = false;
                    closing = true;
                }
            } else {
                const bool was_inside = winding != 0;
                winding += p.second;
                const bool now_inside = winding != 0;
                if (!was_inside && now_inside) {
                    span_start = p.first;
                } else if (was_inside && !now_inside) {
                    closing = true;
                }
            }
            if (closing) {
                const int px0 = clamp_to_int(std::floor(static_cast<double>(span_start)), 0, w - 1);
                const int px1 = clamp_to_int(std::floor(static_cast<double>(p.first)), 0, w - 1);
                for (int px = px0; px <= px1; ++px) {
                    const float a = std::min(p.first, static_cast<float>(px + 1)) -
                                    std::max(span_start, static_cast<float>(px));
                    if (a > 0.f) row[static_cast<size_t>(px)] += a * wgt;
                }
            }
        }
    }
}

}  // namespace

std::vector<PDFSubpath> pdf_flatten_path(const PDFPathCommand& pc) {
    std::vector<PDFSubpath> out;
    PDFSubpath cur;
    float cx = 0, cy = 0;
    bool has_cur = false;
    std::size_t pi = 0;
    auto push_pt = [&](float x, float y) {
        cur.pts.push_back(x);
        cur.pts.push_back(y);
    };
    auto flush = [&]() {
        if (cur.pts.size() >= 4) out.push_back(cur);
        cur = PDFSubpath{};
        has_cur = false;
    };
    for (std::size_t vi = 0; vi < pc.verbs.size(); ++vi) {
        const uint8_t verb = pc.verbs[vi];
        if (verb == 0) {  // m
            if (pi + 1 >= pc.pts.size()) break;
            const float x = pc.pts[pi], y = pc.pts[pi + 1];
            pi += 2;
            flush();
            push_pt(x, y);
            cx = x;
            cy = y;
            has_cur = true;
        } else if (verb == 1) {  // l
            if (pi + 1 >= pc.pts.size() || !has_cur) break;
            const float x = pc.pts[pi], y = pc.pts[pi + 1];
            pi += 2;
            push_pt(x, y);
            cx = x;
            cy = y;
        } else if (verb == 2) {  // c
            if (pi + 5 >= pc.pts.size() || !has_cur) break;
            const float c1x = pc.pts[pi], c1y = pc.pts[pi + 1];
            const float c2x = pc.pts[pi + 2], c2y = pc.pts[pi + 3];
            const float ex = pc.pts[pi + 4], ey = pc.pts[pi + 5];
            pi += 6;
            const int n = 12;
            for (int k = 1; k <= n; ++k) {
                const float t = static_cast<float>(k) / n;
                const float mt = 1.f - t;
                const float x = mt * mt * mt * cx + 3 * mt * mt * t * c1x + 3 * mt * t * t * c2x + t * t * t * ex;
                const float y = mt * mt * mt * cy + 3 * mt * mt * t * c1y + 3 * mt * t * t * c2y + t * t * t * ey;
                push_pt(x, y);
            }
            cx = ex;
            cy = ey;
        } else if (verb == 3) {  // h
            if (has_cur) cur.closed = true;
        }
    }
    flush();
    return out;
}

PDFRaster::PDFRaster(int width, int height) : w_(width), h_(height), rgba_(static_cast<size_t>(width) * height * 4, 255) {}

void PDFRaster::clear(const PDFColor& c) {
    const uint8_t r = static_cast<uint8_t>(std::clamp(c.r, 0.f, 1.f) * 255.f + 0.5f);
    const uint8_t g = static_cast<uint8_t>(std::clamp(c.g, 0.f, 1.f) * 255.f + 0.5f);
    const uint8_t b = static_cast<uint8_t>(std::clamp(c.b, 0.f, 1.f) * 255.f + 0.5f);
    for (size_t i = 0; i + 3 < rgba_.size(); i += 4) {
        rgba_[i] = r;
        rgba_[i + 1] = g;
        rgba_[i + 2] = b;
        rgba_[i + 3] = 255;
    }
}

void PDFRaster::set_clip_box(float x0, float y0, float x1, float y1) {
    if (x1 < x0) std::swap(x0, x1);
    if (y1 < y0) std::swap(y0, y1);
    if (!has_clip_) {
        clip_x0_ = x0;
        clip_y0_ = y0;
        clip_x1_ = x1;
        clip_y1_ = y1;
        has_clip_ = true;
    } else {
        clip_x0_ = std::max(clip_x0_, x0);
        clip_y0_ = std::max(clip_y0_, y0);
        clip_x1_ = std::min(clip_x1_, x1);
        clip_y1_ = std::min(clip_y1_, y1);
    }
}

void PDFRaster::composite(int x, int y, float cov, const PDFColor& c, float alpha) {
    if (x < 0 || y < 0 || x >= w_ || y >= h_) return;
    if (cov <= 0.f || alpha <= 0.f) return;
    if (cov > 1.f) cov = 1.f;
    cov *= std::clamp(alpha, 0.f, 1.f);
    if (has_clip_) {
        if (x + 0.5f < clip_x0_ || x + 0.5f > clip_x1_ || y + 0.5f < clip_y0_ || y + 0.5f > clip_y1_) return;
    }
    if (!clip_masks_.empty()) {
        cov *= clip_cover(x, y);
        if (cov <= 0.f) return;
    }
    const size_t i = (static_cast<size_t>(y) * w_ + x) * 4;
    const float sr = std::clamp(c.r, 0.f, 1.f) * 255.f;
    const float sg = std::clamp(c.g, 0.f, 1.f) * 255.f;
    const float sb = std::clamp(c.b, 0.f, 1.f) * 255.f;
    rgba_[i + 0] = static_cast<uint8_t>(sr * cov + rgba_[i + 0] * (1.f - cov) + 0.5f);
    rgba_[i + 1] = static_cast<uint8_t>(sg * cov + rgba_[i + 1] * (1.f - cov) + 0.5f);
    rgba_[i + 2] = static_cast<uint8_t>(sb * cov + rgba_[i + 2] * (1.f - cov) + 0.5f);
    rgba_[i + 3] = 255;
}

void PDFRaster::set_clip_path(const std::vector<PDFSubpath>& subpaths, bool even_odd) {
    std::vector<Edge> edges;
    float miny = 1e30f, maxy = -1e30f;
    for (const PDFSubpath& sp : subpaths) {
        if (sp.pts.size() < 4) continue;
        const std::size_t n = sp.pts.size() / 2;
        for (std::size_t i = 0; i < n; ++i) {
            const float x0 = sp.pts[i * 2], y0 = sp.pts[i * 2 + 1];
            miny = std::min(miny, y0);
            maxy = std::max(maxy, y0);
            const std::size_t j = (i + 1) % n;
            add_edge(edges, x0, y0, sp.pts[j * 2], sp.pts[j * 2 + 1]);
        }
    }
    if (edges.empty()) return;
    const std::size_t w = static_cast<std::size_t>(w_);
    const std::size_t h = static_cast<std::size_t>(h_);
    std::vector<uint8_t> mask(w * h, 0);
    const int y_lo = clamp_to_int(std::floor(static_cast<double>(miny)), 0, h_ - 1);
    const int y_hi = clamp_to_int(std::ceil(static_cast<double>(maxy)), 0, h_ - 1);
    std::vector<float> row(w, 0.f);
    for (int y = y_lo; y <= y_hi; ++y) {
        scanline_coverage(edges, even_odd, y, w_, row);
        for (std::size_t x = 0; x < w; ++x) {
            const float v = std::clamp(row[x], 0.f, 1.f);
            mask[static_cast<std::size_t>(y) * w + x] = static_cast<uint8_t>(v * 255.f + 0.5f);
        }
    }
    // 裁剪层数上限：防止恶意文档用海量裁剪路径把内存打满。
    if (clip_masks_.size() >= 4) clip_masks_.erase(clip_masks_.begin());
    clip_masks_.push_back(std::move(mask));
}

void PDFRaster::set_clip_stroke(const std::vector<PDFSubpath>& subpaths, float width) {
    if (width <= 0.f) width = 1.f;
    const float half = width * 0.5f;
    const std::size_t w = static_cast<std::size_t>(w_);
    const std::size_t h = static_cast<std::size_t>(h_);
    std::vector<uint8_t> mask(w * h, 0);
    std::vector<float> row(w, 0.f);
    std::size_t segs_done = 0;
    for (const PDFSubpath& sp : subpaths) {
        const std::size_t n = sp.pts.size() / 2;
        if (n < 2) continue;
        const std::size_t segs = sp.closed ? n : n - 1;
        for (std::size_t i = 0; i < segs && segs_done < 4096; ++i, ++segs_done) {
            const std::size_t j = (i + 1) % n;
            const float ax = sp.pts[i * 2], ay = sp.pts[i * 2 + 1];
            const float bx = sp.pts[j * 2], by = sp.pts[j * 2 + 1];
            float dx = bx - ax, dy = by - ay;
            const float len = std::sqrt(dx * dx + dy * dy);
            if (len < 1e-6f) continue;
            dx /= len;
            dy /= len;
            const float nx = -dy * half, ny = dx * half;
            const float qx[4] = {ax + nx, bx + nx, bx - nx, ax - nx};
            const float qy[4] = {ay + ny, by + ny, by - ny, ay - ny};
            std::vector<Edge> edges;
            edges.reserve(4);
            float miny = 1e30f, maxy = -1e30f;
            for (int k = 0; k < 4; ++k) {
                const int k2 = (k + 1) % 4;
                add_edge(edges, qx[k], qy[k], qx[k2], qy[k2]);
                miny = std::min(miny, qy[k]);
                maxy = std::max(maxy, qy[k]);
            }
            const int y_lo = clamp_to_int(std::floor(static_cast<double>(miny)), 0, h_ - 1);
            const int y_hi = clamp_to_int(std::ceil(static_cast<double>(maxy)), 0, h_ - 1);
            for (int y = y_lo; y <= y_hi; ++y) {
                scanline_coverage(edges, false, y, w_, row);
                for (std::size_t x = 0; x < w; ++x) {
                    const std::size_t idx = static_cast<std::size_t>(y) * w + x;
                    const uint8_t v =
                        static_cast<uint8_t>(std::clamp(row[x], 0.f, 1.f) * 255.f + 0.5f);
                    if (v > mask[idx]) mask[idx] = v;
                }
            }
        }
    }
    if (clip_masks_.size() >= 4) clip_masks_.erase(clip_masks_.begin());
    clip_masks_.push_back(std::move(mask));
}

float PDFRaster::clip_cover(int x, int y) const {
    if (clip_masks_.empty()) return 1.f;
    const std::size_t i =
        static_cast<std::size_t>(y) * static_cast<std::size_t>(w_) + static_cast<std::size_t>(x);
    float m = 1.f;
    for (const std::vector<uint8_t>& mask : clip_masks_) m *= static_cast<float>(mask[i]) / 255.f;
    return m;
}

void PDFRaster::blend_pixel(int x, int y, const uint8_t* src, float alpha) {
    if (x < 0 || y < 0 || x >= w_ || y >= h_ || alpha <= 0.f) return;
    if (has_clip_) {
        if (x + 0.5f < clip_x0_ || x + 0.5f > clip_x1_ || y + 0.5f < clip_y0_ || y + 0.5f > clip_y1_) return;
    }
    const float a = std::clamp(alpha * (src[3] / 255.f), 0.f, 1.f) * clip_cover(x, y);
    if (a <= 0.f) return;
    const size_t i = (static_cast<size_t>(y) * w_ + x) * 4;
    rgba_[i + 0] = static_cast<uint8_t>(src[0] * a + rgba_[i + 0] * (1.f - a) + 0.5f);
    rgba_[i + 1] = static_cast<uint8_t>(src[1] * a + rgba_[i + 1] * (1.f - a) + 0.5f);
    rgba_[i + 2] = static_cast<uint8_t>(src[2] * a + rgba_[i + 2] * (1.f - a) + 0.5f);
    rgba_[i + 3] = 255;
}

void PDFRaster::fill_subpaths(const std::vector<PDFSubpath>& subpaths, bool even_odd, const PDFColor& color,
                              float alpha) {
    std::vector<Edge> edges;
    float miny = 1e30f, maxy = -1e30f;
    float minx = 1e30f, maxx = -1e30f;
    for (const PDFSubpath& sp : subpaths) {
        if (sp.pts.size() < 4) continue;
        const std::size_t n = sp.pts.size() / 2;
        for (std::size_t i = 0; i < n; ++i) {
            const float x0 = sp.pts[i * 2], y0 = sp.pts[i * 2 + 1];
            miny = std::min(miny, y0);
            maxy = std::max(maxy, y0);
            minx = std::min(minx, x0);
            maxx = std::max(maxx, x0);
            const std::size_t j = (i + 1) % n;  // 填充时子路径隐式闭合
            const float x1 = sp.pts[j * 2], y1 = sp.pts[j * 2 + 1];
            add_edge(edges, x0, y0, x1, y1);
        }
    }
    if (edges.empty()) return;
    const int y_lo = clamp_to_int(std::floor(static_cast<double>(miny)), 0, h_ - 1);
    const int y_hi = clamp_to_int(std::ceil(static_cast<double>(maxy)), 0, h_ - 1);
    std::vector<float> row(static_cast<size_t>(w_), 0.f);
    for (int y = y_lo; y <= y_hi; ++y) {
        scanline_coverage(edges, even_odd, y, w_, row);
        for (int x = 0; x < w_; ++x) {
            if (row[static_cast<size_t>(x)] > 0.f) composite(x, y, row[static_cast<size_t>(x)], color, alpha);
        }
    }
    (void)minx;
    (void)maxx;
}

void PDFRaster::stroke_subpaths(const std::vector<PDFSubpath>& subpaths, float width,
                                const PDFColor& color, float alpha, const std::vector<float>* dash,
                                float dash_phase, int cap, int join, float miter) {
    if (width <= 0.f) width = 1.f;
    const float half = width * 0.5f;
    if (cap < 0 || cap > 2) cap = 0;
    if (join < 0 || join > 2) join = 0;
    if (miter < 1.f) miter = 1.f;
    // 虚线模式：过滤非正长度；奇数个数按 PDF 规则复制一份补成偶数；全 0 / 空 = 实线。
    std::vector<float> pat;
    if (dash) {
        for (float d : *dash) {
            if (d > 1e-6f) pat.push_back(d);
        }
        if (!pat.empty() && (pat.size() % 2) == 1) pat.insert(pat.end(), pat.begin(), pat.end());
    }
    float cycle = 0.f;
    for (float v : pat) cycle += v;
    auto disc = [&](float cx, float cy) {
        const int kSeg = 12;
        PDFSubpath c;
        c.closed = true;
        for (int i = 0; i < kSeg; ++i) {
            const float ang = 6.28318530718f * static_cast<float>(i) / static_cast<float>(kSeg);
            c.pts.push_back(cx + std::cos(ang) * half);
            c.pts.push_back(cy + std::sin(ang) * half);
        }
        fill_subpaths({c}, false, color, alpha);
    };
    auto quad = [&](float ax, float ay, float bx, float by, bool square_ext) {
        float dx = bx - ax, dy = by - ay;
        const float len = std::sqrt(dx * dx + dy * dy);
        if (len < 1e-6f) return;
        dx /= len;
        dy /= len;
        if (square_ext) {
            ax -= dx * half;
            ay -= dy * half;
            bx += dx * half;
            by += dy * half;
        }
        const float nx = -dy * half, ny = dx * half;
        PDFSubpath q;
        q.closed = true;
        q.pts = {ax + nx, ay + ny, bx + nx, by + ny, bx - nx, by - ny, ax - nx, ay - ny};
        fill_subpaths({q}, false, color, alpha);
    };
    // 顶点连接：d0 为进入顶点的单位方向，d1 为离开顶点的单位方向。
    auto join_at = [&](float vx, float vy, float d0x, float d0y, float d1x, float d1y) {
        const float cross = d0x * d1y - d0y * d1x;
        if (std::fabs(cross) < 1e-6f) return;
        if (join == 1) {
            disc(vx, vy);
            return;
        }
        const float s = (cross > 0.f) ? -1.f : 1.f;  // 取外侧法线方向
        const float ax = vx + s * (-d0y * half), ay = vy + s * (d0x * half);
        const float bx = vx + s * (-d1y * half), by = vy + s * (d1x * half);
        PDFSubpath poly;
        poly.closed = true;
        if (join == 0) {
            // 斜接：两条外偏移线的交点，超出 miter_limit 时退化成斜切。
            const float det = -cross;
            const float ex = bx - ax, ey = by - ay;
            const float t = (ex * (-d1y) - ey * (-d1x)) / det;
            const float tx = ax + t * d0x, ty = ay + t * d0y;
            const float mx = tx - vx, my = ty - vy;
            if (std::sqrt(mx * mx + my * my) <= miter * half) {
                poly.pts = {ax, ay, tx, ty, bx, by, vx, vy};
                fill_subpaths({poly}, false, color, alpha);
                return;
            }
        }
        poly.pts = {ax, ay, bx, by, vx, vy};
        fill_subpaths({poly}, false, color, alpha);
    };
    for (const PDFSubpath& sp : subpaths) {
        const std::size_t n = sp.pts.size() / 2;
        if (n < 2) continue;
        const std::size_t segs = sp.closed ? n : n - 1;
        if (pat.empty() || cycle <= 1e-6f) {
            for (std::size_t i = 0; i < segs; ++i) {
                const std::size_t j = (i + 1) % n;
                quad(sp.pts[i * 2], sp.pts[i * 2 + 1], sp.pts[j * 2], sp.pts[j * 2 + 1], cap == 2);
            }
            // 接入/接出面：开放子路径的两端加圆头；闭合子路径无端点。
            if (cap == 1 && !sp.closed) {
                disc(sp.pts[0], sp.pts[1]);
                disc(sp.pts[(n - 1) * 2], sp.pts[(n - 1) * 2 + 1]);
            }
            {
                const std::size_t k0 = sp.closed ? 0 : 1;
                const std::size_t k1 = sp.closed ? n : n - 1;
                for (std::size_t k = k0; k < k1; ++k) {
                    const std::size_t pv = (k + n - 1) % n;
                    const std::size_t nx = (k + 1) % n;
                    const float vx = sp.pts[k * 2], vy = sp.pts[k * 2 + 1];
                    float d0x = vx - sp.pts[pv * 2], d0y = vy - sp.pts[pv * 2 + 1];
                    float d1x = sp.pts[nx * 2] - vx, d1y = sp.pts[nx * 2 + 1] - vy;
                    const float l0 = std::sqrt(d0x * d0x + d0y * d0y);
                    const float l1 = std::sqrt(d1x * d1x + d1y * d1y);
                    if (l0 < 1e-6f || l1 < 1e-6f) continue;
                    d0x /= l0;
                    d0y /= l0;
                    d1x /= l1;
                    d1y /= l1;
                    join_at(vx, vy, d0x, d0y, d1x, d1y);
                }
            }
            continue;
        }
        // 虚线：每条子路径从图案起点重新开始（PDF 规则），先把 phase 折算成当前 (idx, on, rem)。
        std::size_t idx = 0;
        bool on = true;
        float rem = pat[0];
        float phase = std::fmod(dash_phase, cycle);
        if (phase < 0.f) phase += cycle;
        while (phase > 1e-6f) {
            if (phase >= rem) {
                phase -= rem;
                idx = (idx + 1) % pat.size();
                on = (idx % 2) == 0;
                rem = pat[idx];
            } else {
                rem -= phase;
                phase = 0.f;
            }
        }
        for (std::size_t i = 0; i < segs; ++i) {
            const std::size_t j = (i + 1) % n;
            const float ax = sp.pts[i * 2], ay = sp.pts[i * 2 + 1];
            const float bx = sp.pts[j * 2], by = sp.pts[j * 2 + 1];
            float dx = bx - ax, dy = by - ay;
            const float len = std::sqrt(dx * dx + dy * dy);
            if (len < 1e-6f) continue;
            dx /= len;
            dy /= len;
            float pos = 0.f;
            while (pos < len - 1e-6f) {
                const float step = std::min(rem, len - pos);
                if (on) {
                    const float x0 = ax + dx * pos, y0 = ay + dy * pos;
                    const float x1 = ax + dx * (pos + step), y1 = ay + dy * (pos + step);
                    quad(x0, y0, x1, y1, cap == 2);
                    if (cap == 1) {
                        disc(x0, y0);
                        disc(x1, y1);
                    }
                }
                pos += step;
                rem -= step;
                if (rem <= 1e-6f) {
                    idx = (idx + 1) % pat.size();
                    on = (idx % 2) == 0;
                    rem = pat[idx];
                }
            }
        }
    }
}

}  // namespace pdfdoc
