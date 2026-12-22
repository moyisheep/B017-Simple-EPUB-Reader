// golden_diff.cpp —— 像素回归两层判据实现（见 golden_diff.h 的设计说明）。
//
// 层次划分与「为什么这样判」：
//   · 感知层先做「内容是否移动/是否整体变色」，这两类是硬回归，不需要看版式；
//   · 结构层再解释「页面到底怎么变了」，产出逐行清单；
//   · 指纹距离只作辅助信号（大面积像素差异且结构未解释时才升级为回归），
//     因为单纯放大指纹阈值会把「换了内容」与「排版改了」混在同一格里。
#include "golden_diff.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

namespace golden {
namespace {

int luma_at(const std::vector<std::uint8_t>& rgb, std::size_t index) {
    // 整数亮度（ITU-R BT.601），避免浮点在灰度阈值上抖动。
    const int r = rgb[index * 3 + 0];
    const int g = rgb[index * 3 + 1];
    const int b = rgb[index * 3 + 2];
    return (r * 299 + g * 587 + b * 114) / 1000;
}

int popcount64(std::uint64_t v) {
    int n = 0;
    while (v) { v &= v - 1; ++n; }
    return n;
}

// 盒式降采样到固定网格的灰度图（指纹用）。
std::vector<double> gray_grid(const Image& image, int cols, int rows) {
    std::vector<double> grid(static_cast<std::size_t>(cols) * rows, 0.0);
    std::vector<double> weight(static_cast<std::size_t>(cols) * rows, 0.0);
    for (int y = 0; y < image.height; ++y) {
        int gy = y * rows / image.height;
        if (gy >= rows) gy = rows - 1;
        for (int x = 0; x < image.width; ++x) {
            int gx = x * cols / image.width;
            if (gx >= cols) gx = cols - 1;
            const std::size_t cell = static_cast<std::size_t>(gy) * cols + gx;
            grid[cell] += luma_at(image.rgb, static_cast<std::size_t>(y) * image.width + x);
            weight[cell] += 1.0;
        }
    }
    for (std::size_t i = 0; i < grid.size(); ++i)
        if (weight[i] > 0.0) grid[i] /= weight[i];
    return grid;
}

std::uint64_t dhash_of(const Image& image) {
    const std::vector<double> grid = gray_grid(image, 9, 8);
    std::uint64_t bits = 0;
    int bit = 0;
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            const double left = grid[static_cast<std::size_t>(y) * 9 + x];
            const double right = grid[static_cast<std::size_t>(y) * 9 + x + 1];
            if (left > right) bits |= (std::uint64_t{1} << bit);
            ++bit;
        }
    }
    return bits;
}

std::uint64_t ahash_of(const Image& image) {
    const std::vector<double> grid = gray_grid(image, 8, 8);
    double sum = 0.0;
    for (double v : grid) sum += v;
    const double mean = grid.empty() ? 0.0 : sum / static_cast<double>(grid.size());
    std::uint64_t bits = 0;
    for (std::size_t i = 0; i < grid.size(); ++i)
        if (grid[i] > mean) bits |= (std::uint64_t{1} << i);
    return bits;
}

std::uint64_t fnv1a64(std::uint64_t seed, std::uint64_t value) {
    std::uint64_t h = seed;
    for (int i = 0; i < 8; ++i) {
        h ^= (value >> (i * 8)) & 0xFFu;
        h *= 1099511628211ull;
    }
    return h;
}

std::string trim(const std::string& s) {
    std::size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}

std::string fmt(const char* format, ...) {
    char buffer[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    return std::string(buffer);
}

// 列剖面（每列是否有墨）在给定水平位移下的不一致列数，用于行内对齐。
int column_mismatch(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b, int dx) {
    const int width = static_cast<int>(a.size());
    int mismatch = 0;
    for (int x = 0; x < width; ++x) {
        const int bx = x + dx;
        if (bx < 0 || bx >= static_cast<int>(b.size())) continue;
        mismatch += (a[x] != b[bx]) ? 1 : 0;
    }
    return mismatch;
}

int run_count(const std::vector<std::uint8_t>& cols, int run_gap_px) {
    int runs = 0;
    int gap = 0;
    bool in_run = false;
    for (std::size_t x = 0; x < cols.size(); ++x) {
        if (cols[x]) {
            if (!in_run) { ++runs; in_run = true; gap = 0; }
            else gap = 0;
        } else {
            ++gap;
            if (in_run && gap >= run_gap_px) in_run = false;
        }
    }
    return runs;
}

// 在 [start,end] 内是否有墨（用于「内部缺口」判定：缺字两侧都还有字）。
bool ink_between(const std::vector<std::uint8_t>& cols, int start, int end) {
    if (start < 0) start = 0;
    if (end > static_cast<int>(cols.size())) end = static_cast<int>(cols.size());
    for (int x = start; x < end; ++x)
        if (cols[x]) return true;
    return false;
}

} // namespace

// ============================================================
// PPM 读写
// ============================================================

bool load_ppm(const std::string& path, Image& out) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    std::string magic;
    file >> magic;
    if (magic != "P6") return false;
    int width = 0, height = 0, max_value = 0;
    file >> width >> height >> max_value;
    if (width <= 0 || height <= 0 || max_value != 255) return false;
    // 头结束符：规范只要求一个空白字符；Windows 检出可能是 CRLF，吞掉成对字符。
    int separator = file.get();
    if (separator == '\r' && file.peek() == '\n') file.get();
    out.width = width;
    out.height = height;
    out.rgb.resize(static_cast<std::size_t>(width) * height * 3);
    file.read(reinterpret_cast<char*>(out.rgb.data()), static_cast<std::streamsize>(out.rgb.size()));
    return static_cast<std::size_t>(file.gcount()) == out.rgb.size();
}

bool write_ppm(const std::string& path, const Image& in) {
    if (!in.valid()) return false;
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) return false;
    file << "P6\n" << in.width << " " << in.height << "\n255\n";
    file.write(reinterpret_cast<const char*>(in.rgb.data()),
               static_cast<std::streamsize>(in.rgb.size()));
    return static_cast<bool>(file);
}

// ============================================================
// MD5（旧判据留档用：只报「逐字节是否相同」与指纹，不参与判定）
// ============================================================

namespace {

struct Md5Context {
    std::uint32_t state[4] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u};
    std::uint64_t bit_count = 0;
    std::uint8_t buffer[64];
    std::size_t buffered = 0;
};

inline std::uint32_t rotl(std::uint32_t v, int c) { return (v << c) | (v >> (32 - c)); }

void md5_block(Md5Context& ctx, const std::uint8_t* block) {
    static const std::uint32_t k[64] = {
        0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu, 0xf57c0fafu, 0x4787c62au,
        0xa8304613u, 0xfd469501u, 0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu,
        0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u, 0xf61e2562u, 0xc040b340u,
        0x265e5a51u, 0xe9b6c7aau, 0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
        0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu, 0xa9e3e905u, 0xfcefa3f8u,
        0x676f02d9u, 0x8d2a4c8au, 0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu,
        0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u, 0x289b7ec6u, 0xeaa127fau,
        0xd4ef3085u, 0x04881d05u, 0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
        0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u, 0x655b59c3u, 0x8f0ccc92u,
        0xffeff47du, 0x85845dd1u, 0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u,
        0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u};
    static const int s[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
                              5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20,
                              4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                              6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
    std::uint32_t m[16];
    for (int i = 0; i < 16; ++i) {
        m[i] = static_cast<std::uint32_t>(block[i * 4]) |
               (static_cast<std::uint32_t>(block[i * 4 + 1]) << 8) |
               (static_cast<std::uint32_t>(block[i * 4 + 2]) << 16) |
               (static_cast<std::uint32_t>(block[i * 4 + 3]) << 24);
    }
    std::uint32_t a = ctx.state[0], b = ctx.state[1], c = ctx.state[2], d = ctx.state[3];
    for (int i = 0; i < 64; ++i) {
        std::uint32_t f = 0;
        int g = 0;
        if (i < 16) { f = (b & c) | (~b & d); g = i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) % 16; }
        else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) % 16; }
        else { f = c ^ (b | ~d); g = (7 * i) % 16; }
        const std::uint32_t tmp = d;
        d = c;
        c = b;
        b = b + rotl(a + f + k[i] + m[g], s[i]);
        a = tmp;
    }
    ctx.state[0] += a;
    ctx.state[1] += b;
    ctx.state[2] += c;
    ctx.state[3] += d;
}

void md5_update(Md5Context& ctx, const std::uint8_t* data, std::size_t size) {
    ctx.bit_count += static_cast<std::uint64_t>(size) * 8;
    while (size > 0) {
        const std::size_t room = 64 - ctx.buffered;
        const std::size_t take = std::min(room, size);
        std::memcpy(ctx.buffer + ctx.buffered, data, take);
        ctx.buffered += take;
        data += take;
        size -= take;
        if (ctx.buffered == 64) {
            md5_block(ctx, ctx.buffer);
            ctx.buffered = 0;
        }
    }
}

std::string md5_final(Md5Context& ctx) {
    const std::uint64_t bits = ctx.bit_count;
    std::uint8_t pad = 0x80;
    md5_update(ctx, &pad, 1);
    std::uint8_t zero = 0;
    while (ctx.buffered != 56) md5_update(ctx, &zero, 1);
    std::uint8_t length[8];
    for (int i = 0; i < 8; ++i) length[i] = static_cast<std::uint8_t>((bits >> (i * 8)) & 0xFFu);
    md5_update(ctx, length, 8);
    std::string hex;
    hex.reserve(32);
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            const std::uint8_t byte = static_cast<std::uint8_t>((ctx.state[i] >> (j * 8)) & 0xFFu);
            char buf[3];
            std::snprintf(buf, sizeof(buf), "%02x", byte);
            hex += buf;
        }
    }
    return hex;
}

} // namespace

std::string md5_hex(const std::uint8_t* data, std::size_t size) {
    Md5Context ctx;
    md5_update(ctx, data, size);
    return md5_final(ctx);
}

std::string md5_hex_file(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return std::string();
    std::ostringstream sink;
    sink << file.rdbuf();
    const std::string bytes = sink.str();
    return md5_hex(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
}

// ============================================================
// 判据参数
// ============================================================

Criteria default_criteria() { return Criteria{}; }

std::string criteria_path() {
    if (const char* env = std::getenv("SR_GOLDEN_CRITERIA")) {
        if (*env) return std::string(env);
    }
#ifdef SR_GOLDEN_CRITERIA_DIR
    return std::string(SR_GOLDEN_CRITERIA_DIR) + "/criteria.ini";
#else
    return std::string("tests/golden/criteria.ini");
#endif
}

CriteriaLoad load_criteria(const std::string& path) {
    CriteriaLoad load;
    std::ifstream file(path);
    if (!file) {
        load.warnings.push_back("判据配置缺失：" + path + "（按默认参数判定）");
        return load;
    }
    auto set_int = [&](const std::string& key, int* target, const std::string& value) {
        try {
            std::size_t used = 0;
            const int parsed = std::stoi(value, &used);
            if (used != value.size()) throw std::invalid_argument("tail");
            *target = parsed;
        } catch (...) {
            load.warnings.push_back("判据配置 " + key + "=" + value + " 不是整数，保留默认值");
        }
    };
    auto set_double = [&](const std::string& key, double* target, const std::string& value) {
        try {
            std::size_t used = 0;
            const double parsed = std::stod(value, &used);
            if (used != value.size()) throw std::invalid_argument("tail");
            *target = parsed;
        } catch (...) {
            load.warnings.push_back("判据配置 " + key + "=" + value + " 不是数值，保留默认值");
        }
    };
    auto set_bool = [&](const std::string& key, bool* target, const std::string& value) {
        if (value == "1" || value == "true" || value == "on") *target = true;
        else if (value == "0" || value == "false" || value == "off") *target = false;
        else load.warnings.push_back("判据配置 " + key + "=" + value + " 不是布尔值，保留默认值");
    };

    std::string line;
    int line_number = 0;
    while (std::getline(file, line)) {
        ++line_number;
        const std::size_t comment = line.find('#');
        if (comment != std::string::npos) line = line.substr(0, comment);
        line = trim(line);
        if (line.empty()) continue;
        if (line.front() == '[') continue; // 分节标题只影响可读性
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos) {
            load.warnings.push_back("判据配置第 " + std::to_string(line_number) + " 行缺少 '='：" + line);
            continue;
        }
        const std::string key = trim(line.substr(0, eq));
        const std::string value = trim(line.substr(eq + 1));
        bool matched = true;
        if (key == "color_tolerance") set_int(key, &load.criteria.color_tolerance, value);
        else if (key == "max_diff_ratio") set_double(key, &load.criteria.max_diff_ratio, value);
        else if (key == "dhash_max_distance") set_int(key, &load.criteria.dhash_max_distance, value);
        else if (key == "ahash_max_distance") set_int(key, &load.criteria.ahash_max_distance, value);
        else if (key == "tone_median_max") set_double(key, &load.criteria.tone_median_max, value);
        else if (key == "large_diff_level") set_int(key, &load.criteria.large_diff_level, value);
        else if (key == "large_diff_ratio_max") set_double(key, &load.criteria.large_diff_ratio_max, value);
        else if (key == "shift_probe_px") set_int(key, &load.criteria.shift_probe_px, value);
        else if (key == "shift_fail_px") set_int(key, &load.criteria.shift_fail_px, value);
        else if (key == "ink_luma_max") set_int(key, &load.criteria.ink_luma_max, value);
        else if (key == "ink_row_min_ratio") set_double(key, &load.criteria.ink_row_min_ratio, value);
        else if (key == "line_gap_px") set_int(key, &load.criteria.line_gap_px, value);
        else if (key == "run_gap_px") set_int(key, &load.criteria.run_gap_px, value);
        else if (key == "line_start_tolerance_px") set_int(key, &load.criteria.line_start_tolerance_px, value);
        else if (key == "line_top_tolerance_px") set_int(key, &load.criteria.line_top_tolerance_px, value);
        else if (key == "line_end_tolerance_px") set_int(key, &load.criteria.line_end_tolerance_px, value);
        else if (key == "line_end_change_min_px") set_int(key, &load.criteria.line_end_change_min_px, value);
        else if (key == "line_count_delta_fail") set_int(key, &load.criteria.line_count_delta_fail, value);
        else if (key == "chapter_height_tolerance_px") set_int(key, &load.criteria.chapter_height_tolerance_px, value);
        else if (key == "missing_ink_min_width_px") set_int(key, &load.criteria.missing_ink_min_width_px, value);
        else if (key == "ink_run_delta_fail") set_int(key, &load.criteria.ink_run_delta_fail, value);
        else if (key == "line_shift_probe_px") set_int(key, &load.criteria.line_shift_probe_px, value);
        else if (key == "layout_change_is_failure") set_bool(key, &load.criteria.layout_change_is_failure, value);
        else matched = false;
        if (!matched)
            load.warnings.push_back("判据配置第 " + std::to_string(line_number) + " 行未知键：" + key);
    }
    load.loaded = true;
    return load;
}

// ============================================================
// 结构指纹
// ============================================================

std::uint64_t break_hash_from_offsets(const std::vector<std::int64_t>& line_char_offsets) {
    std::uint64_t hash = 1469598103934665603ull;
    for (std::int64_t offset : line_char_offsets)
        hash = fnv1a64(hash, static_cast<std::uint64_t>(offset));
    return hash;
}

Structure analyze(const Image& image, const Criteria& criteria) {
    Structure structure;
    if (!image.valid()) return structure;
    const int width = image.width;
    const int height = image.height;

    std::vector<int> row_ink(static_cast<std::size_t>(height), 0);
    for (int y = 0; y < height; ++y) {
        int ink = 0;
        for (int x = 0; x < width; ++x) {
            if (luma_at(image.rgb, static_cast<std::size_t>(y) * width + x) < criteria.ink_luma_max) ++ink;
        }
        row_ink[static_cast<std::size_t>(y)] = ink;
    }
    const int row_min = std::max(1, static_cast<int>(std::ceil(width * criteria.ink_row_min_ratio)));

    // 行分组：连续有墨行成一行；连续无墨行 ≥ line_gap_px 才断开。
    std::vector<std::pair<int, int>> groups; // top, bottom
    int group_top = -1;
    int last_ink = -1;
    int blank_run = 0;
    for (int y = 0; y < height; ++y) {
        if (row_ink[static_cast<std::size_t>(y)] >= row_min) {
            if (group_top < 0) group_top = y;
            last_ink = y;
            blank_run = 0;
        } else if (group_top >= 0) {
            ++blank_run;
            if (blank_run >= criteria.line_gap_px) {
                groups.emplace_back(group_top, last_ink);
                group_top = -1;
                blank_run = 0;
            }
        }
    }
    if (group_top >= 0) groups.emplace_back(group_top, last_ink);

    structure.line_count = static_cast<int>(groups.size());
    std::vector<int> heights;
    std::uint64_t hash = 1469598103934665603ull;
    for (const auto& group : groups) {
        TextLine line;
        line.top = group.first;
        line.bottom = group.second;
        line.cols.assign(static_cast<std::size_t>(width), 0);
        for (int y = line.top; y <= line.bottom; ++y) {
            for (int x = 0; x < width; ++x) {
                if (luma_at(image.rgb, static_cast<std::size_t>(y) * width + x) < criteria.ink_luma_max)
                    line.cols[static_cast<std::size_t>(x)] = 1;
            }
        }
        line.left = 0;
        while (line.left < width && !line.cols[static_cast<std::size_t>(line.left)]) ++line.left;
        line.right = width - 1;
        while (line.right >= 0 && !line.cols[static_cast<std::size_t>(line.right)]) --line.right;
        if (line.right < line.left) continue; // 不该发生（有墨行必有墨列），保险跳过
        line.runs = run_count(line.cols, criteria.run_gap_px);
        heights.push_back(line.bottom - line.top + 1);
        hash = fnv1a64(hash, static_cast<std::uint64_t>(line.left));
        hash = fnv1a64(hash, static_cast<std::uint64_t>(line.right));
        structure.lines.push_back(std::move(line));
    }
    structure.line_count = static_cast<int>(structure.lines.size());
    structure.break_hash = hash;
    if (!structure.lines.empty()) {
        structure.chapter_top = structure.lines.front().top;
        structure.chapter_bottom = structure.lines.back().bottom;
        structure.chapter_height = structure.chapter_bottom - structure.chapter_top + 1;
        std::sort(heights.begin(), heights.end());
        structure.line_height_median = heights.empty() ? 0 : heights[heights.size() / 2];
    }
    return structure;
}

// ============================================================
// 比对与判定
// ============================================================

Report compare(const Image& a, const Image& b, const Criteria& criteria) {
    Report report;
    report.md5_a = md5_hex(a.rgb.data(), a.rgb.size());
    report.md5_b = md5_hex(b.rgb.data(), b.rgb.size());
    report.identical = report.md5_a == report.md5_b && a.width == b.width && a.height == b.height;
    report.a = analyze(a, criteria);
    report.b = analyze(b, criteria);

    if (!a.valid() || !b.valid()) {
        report.verdict.kind = Verdict::Regression;
        report.verdict.reasons.push_back("图像无效（空或字节数不符）");
        return report;
    }
    if (a.width != b.width || a.height != b.height) {
        report.verdict.kind = Verdict::Regression;
        report.verdict.reasons.push_back(fmt("尺寸 %dx%d → %dx%d", a.width, a.height, b.width, b.height));
        return report;
    }

    const int width = a.width;
    const int height = a.height;

    // ---- 感知层：零位移统计 + 直方图分位 ----
    Perceptual& per = report.perceptual;
    per.dhash[0] = dhash_of(a);
    per.dhash[1] = dhash_of(b);
    per.ahash[0] = ahash_of(a);
    per.ahash[1] = ahash_of(b);
    per.dhash_distance = popcount64(per.dhash[0] ^ per.dhash[1]);
    per.ahash_distance = popcount64(per.ahash[0] ^ per.ahash[1]);

    auto offset_mean = [&](int dx, int dy) {
        const int x0 = std::max(0, -dx);
        const int x1 = std::min(width, width - dx);
        const int y0 = std::max(0, -dy);
        const int y1 = std::min(height, height - dy);
        if (x1 <= x0 || y1 <= y0) return 1e9;
        long double sum = 0.0L;
        long count = 0;
        for (int y = y0; y < y1; y += 2) {
            const std::uint8_t* ra = a.rgb.data() + static_cast<std::size_t>(y) * width * 3;
            const std::uint8_t* rb = b.rgb.data() + static_cast<std::size_t>(y + dy) * width * 3;
            for (int x = x0; x < x1; x += 2) {
                const int dr = std::abs(static_cast<int>(ra[x * 3 + 0]) - static_cast<int>(rb[(x + dx) * 3 + 0]));
                const int dg = std::abs(static_cast<int>(ra[x * 3 + 1]) - static_cast<int>(rb[(x + dx) * 3 + 1]));
                const int db = std::abs(static_cast<int>(ra[x * 3 + 2]) - static_cast<int>(rb[(x + dx) * 3 + 2]));
                sum += static_cast<long double>(dr + dg + db) / 3.0L;
                ++count;
            }
        }
        return count > 0 ? static_cast<double>(sum / count) : 1e9;
    };
    {
        const int probe = std::max(1, criteria.shift_probe_px);
        per.mean_abs_at_zero = offset_mean(0, 0);
        double best = per.mean_abs_at_zero;
        per.best_dx = 0;
        per.best_dy = 0;
        for (int radius = 1; radius <= probe; ++radius) {
            for (int dy = -radius; dy <= radius; ++dy) {
                for (int dx = -radius; dx <= radius; ++dx) {
                    if (std::max(std::abs(dx), std::abs(dy)) != radius) continue;
                    const double value = offset_mean(dx, dy);
                    if (value < best - 1e-9) {
                        best = value;
                        per.best_dx = dx;
                        per.best_dy = dy;
                    }
                }
            }
        }
        per.mean_abs_at_best = best;
    }

    // ---- 感知层：扣除最佳对齐位移后的差异统计 ----
    // 统计必须在「对齐后」做：否则 1px 的取整差会把每个字形边缘都算成大面积色差，
    // 「整体调暗」与「整页位移」就会被混成同一条判据。
    {
        const int dx = per.best_dx;
        const int dy = per.best_dy;
        const int x0 = std::max(0, -dx);
        const int x1 = std::min(width, width - dx);
        const int y0 = std::max(0, -dy);
        const int y1 = std::min(height, height - dy);
        std::vector<long> histogram(256, 0);
        long double sum_abs = 0.0L;
        long compared = 0;
        long diff_pixels = 0;
        long large_diff_pixels = 0;
        int bbox[4] = {width, height, -1, -1};
        for (int y = y0; y < y1; ++y) {
            const std::uint8_t* ra = a.rgb.data() + static_cast<std::size_t>(y) * width * 3;
            const std::uint8_t* rb = b.rgb.data() + static_cast<std::size_t>(y + dy) * width * 3;
            for (int x = x0; x < x1; ++x) {
                const int dr = std::abs(static_cast<int>(ra[x * 3 + 0]) -
                                        static_cast<int>(rb[(x + dx) * 3 + 0]));
                const int dg = std::abs(static_cast<int>(ra[x * 3 + 1]) -
                                        static_cast<int>(rb[(x + dx) * 3 + 1]));
                const int db = std::abs(static_cast<int>(ra[x * 3 + 2]) -
                                        static_cast<int>(rb[(x + dx) * 3 + 2]));
                sum_abs += static_cast<long double>(dr + dg + db) / 3.0L;
                ++compared;
                const int peak = std::max(dr, std::max(dg, db));
                ++histogram[static_cast<std::size_t>(peak)];
                per.max_abs_diff = std::max(per.max_abs_diff, peak);
                if (peak > criteria.large_diff_level) ++large_diff_pixels;
                if (peak > criteria.color_tolerance) {
                    ++diff_pixels;
                    bbox[0] = std::min(bbox[0], x);
                    bbox[1] = std::min(bbox[1], y);
                    bbox[2] = std::max(bbox[2], x);
                    bbox[3] = std::max(bbox[3], y);
                }
            }
        }
        per.mean_abs_diff = compared > 0
                                ? static_cast<double>(sum_abs / static_cast<long double>(compared))
                                : 0.0;
        per.diff_pixels = diff_pixels;
        per.diff_ratio = compared > 0 ? static_cast<double>(diff_pixels) / static_cast<double>(compared) : 0.0;
        per.large_diff_ratio =
            compared > 0 ? static_cast<double>(large_diff_pixels) / static_cast<double>(compared) : 0.0;
        if (diff_pixels > 0) {
            per.bbox[0] = bbox[0];
            per.bbox[1] = bbox[1];
            per.bbox[2] = bbox[2];
            per.bbox[3] = bbox[3];
        }
        const long median_index = static_cast<long>(std::floor(0.50 * static_cast<double>(compared)));
        const long threshold_index = static_cast<long>(std::floor(0.99 * static_cast<double>(compared)));
        long running = 0;
        bool median_found = false;
        for (int d = 0; d < 256; ++d) {
            running += histogram[static_cast<std::size_t>(d)];
            if (!median_found && running >= median_index) {
                per.median_abs_diff = d;
                median_found = true;
            }
            if (running >= threshold_index) { per.p99_abs_diff = d; break; }
        }
    }

    // ---- 结构层：行匹配 + 行级差异 ----
    const Structure& sa = report.a;
    const Structure& sb = report.b;
    std::vector<int> match_a(static_cast<std::size_t>(sa.line_count), -1);
    std::vector<int> match_b(static_cast<std::size_t>(sb.line_count), -1);
    {
        const int window = std::max(3, sa.line_height_median / 2);
        for (int i = 0; i < sa.line_count; ++i) {
            int best_index = -1;
            int best_gap = window + 1;
            for (int j = 0; j < sb.line_count; ++j) {
                if (match_b[static_cast<std::size_t>(j)] >= 0) continue;
                const int gap = std::abs(sb.lines[static_cast<std::size_t>(j)].top - sa.lines[static_cast<std::size_t>(i)].top);
                if (gap <= window && gap < best_gap) {
                    best_gap = gap;
                    best_index = j;
                }
            }
            match_a[static_cast<std::size_t>(i)] = best_index;
            if (best_index >= 0) match_b[static_cast<std::size_t>(best_index)] = i;
        }
    }

    for (int i = 0; i < sa.line_count; ++i) {
        const TextLine& la = sa.lines[static_cast<std::size_t>(i)];
        const int j = match_a[static_cast<std::size_t>(i)];
        if (j < 0) {
            LineDelta delta;
            delta.line = i + 1;
            delta.matched = 0;
            report.line_deltas.push_back(delta);
            continue;
        }
        const TextLine& lb = sb.lines[static_cast<std::size_t>(j)];
        LineDelta delta;
        delta.line = i + 1;
        delta.matched = j + 1;
        delta.top_dy = lb.top - la.top;
        delta.start_dx = lb.left - la.left;
        delta.end_dx = lb.right - la.right;
        delta.run_delta = lb.runs - la.runs;
        // 行内对齐：排版改动会整体推移一行里的字形，先找最佳水平位移再看「洞」。
        // 只有「明显更对齐」才接受位移：门槛随位移量线性抬高，否则等距排列的字块
        // （每个字宽相同、间距相同）会让「整挪一个字宽」看起来比「不动」更匹配，
        // 结果把「某个字没了」误判成「什么都没变」。
        int best_line_dx = 0;
        {
            int best_mismatch = column_mismatch(la.cols, lb.cols, 0);
            const int probe = std::max(0, criteria.line_shift_probe_px);
            for (int dx = -probe; dx <= probe; ++dx) {
                if (dx == 0) continue;
                const int mismatch = column_mismatch(la.cols, lb.cols, dx);
                if (mismatch <= best_mismatch - std::max(2, std::abs(dx))) {
                    best_mismatch = mismatch;
                    best_line_dx = dx;
                }
            }
        }
        // 缺墨 / 多墨：在「一行内」比较列剖面上的「洞」。
        // 只看一段连续墨迹（run）内部：两侧都还有墨才算「字没了」，行末缩短不算（那是排版）。
        // 之前按「从有墨列往后找第一个 B 有墨列」的写法是错的——那个墨列在行内到处都有，
        // 于是任何缺口都被判成「后面有墨」，缺字永远检不出来。
        auto widest_interior_hole = [&](const std::vector<std::uint8_t>& a_cols,
                                        const std::vector<std::uint8_t>& b_cols, int shift,
                                        int& hole_x) -> int {
            const int width = static_cast<int>(a_cols.size());
            const int b_width = static_cast<int>(b_cols.size());
            int best = 0;
            hole_x = -1;
            int x = 0;
            while (x < width) {
                if (!a_cols[static_cast<std::size_t>(x)]) { ++x; continue; }
                int run_end = x;
                while (run_end + 1 < width && a_cols[static_cast<std::size_t>(run_end + 1)]) ++run_end;
                int hole_start = -1;
                auto close_hole = [&](int hole_end) {
                    if (hole_start < 0) return;
                    const int hole_width = hole_end - hole_start + 1;
                    const int after = hole_end + shift + 1;
                    const bool interior = ink_between(b_cols, 0, after) && ink_between(b_cols, after, b_width);
                    if (interior && hole_width > best) {
                        best = hole_width;
                        hole_x = hole_start;
                    }
                    hole_start = -1;
                };
                for (int k = x; k <= run_end; ++k) {
                    const int bk = k + shift;
                    const bool b_ink = (bk >= 0 && bk < b_width) && b_cols[static_cast<std::size_t>(bk)];
                    if (!b_ink) {
                        if (hole_start < 0) hole_start = k;
                    } else {
                        close_hole(k - 1);
                    }
                }
                close_hole(run_end);
                x = run_end + 1;
            }
            return best;
        };
        delta.missing_ink_width = widest_interior_hole(la.cols, lb.cols, best_line_dx, delta.missing_ink_x);
        delta.added_ink_width = widest_interior_hole(lb.cols, la.cols, -best_line_dx, delta.added_ink_x);
        if (delta.interesting()) report.line_deltas.push_back(delta);
    }

    // ---- 判定（顺序即优先级：先硬回归，再版式变化，最后通过） ----
    const int line_count_delta = sb.line_count - sa.line_count;
    const int shift_magnitude = std::max(std::abs(per.best_dx), std::abs(per.best_dy));
    const bool shift_explains = per.mean_abs_at_zero > 0.0 &&
                                per.mean_abs_at_best < per.mean_abs_at_zero * 0.5;

    if (shift_magnitude >= criteria.shift_fail_px && shift_explains) {
        report.verdict.kind = Verdict::Regression;
        report.verdict.reasons.push_back(
            fmt("内容位移 dx=%d dy=%d（阈值 %dpx 判回归；对齐后平均差 %.2f → %.2f）",
                per.best_dx, per.best_dy, criteria.shift_fail_px, per.mean_abs_at_zero,
                per.mean_abs_at_best));
    }
    // 「版式是否真的动了」按材料性判定：≤1px 的墨迹边界差属于抗锯齿/覆盖度，
    // 不能因为某行行末被抗锯齿吃掉 1px 就把整张图判成版式变化。
    auto material = [&](const LineDelta& delta) {
        return delta.matched == 0 ||
               std::abs(delta.end_dx) >= criteria.line_end_change_min_px ||
               std::abs(delta.run_delta) >= criteria.ink_run_delta_fail ||
               delta.added_ink_width >= criteria.missing_ink_min_width_px;
    };
    bool has_material_line_change = false;
    for (const LineDelta& delta : report.line_deltas)
        if (material(delta)) { has_material_line_change = true; break; }
    // 结构变了（换行点/行数/行末位置变了）时，平均差与 p99 会被「内容跟着动」污染，
    // 不能再用它们判色调：真正能分开「整页调色」与「版式改动」的是**差的中位数**——
    // 调暗 1 级中位数就是 1，调暗 6 级是 6；而排版改动只动少数像素，中位数仍是 0。
    const bool structure_changed = has_material_line_change || line_count_delta != 0;
    if (report.verdict.kind == Verdict::Pass && per.median_abs_diff > criteria.tone_median_max) {
        report.verdict.kind = Verdict::Regression;
        report.verdict.reasons.push_back(
            fmt("整体色调漂移：差的中位数 %.0f > %.0f（平均差 %.2f，p99=%.0f）",
                per.median_abs_diff, criteria.tone_median_max, per.mean_abs_diff, per.p99_abs_diff));
    }
    // 实质改动面积：结构没变却有大片像素「明显变了」（单像素差 > large_diff_level），
    // 说明换的不是排版而是内容/配色。局部重绘（抗锯齿、控件边框覆盖度）面积小，不触发；
    // 而「平均差 / p99」不适合做这条判据——局部重绘会把它们顶上去，实测会把圆角 AA 判红。
    if (report.verdict.kind == Verdict::Pass && !structure_changed &&
        per.large_diff_ratio > criteria.large_diff_ratio_max) {
        report.verdict.kind = Verdict::Regression;
        report.verdict.reasons.push_back(
            fmt("实质改动面积 %.1f%% > %.0f%%（单像素差 >%d 的像素占比；结构未变→疑似换内容或配色错配）",
                per.large_diff_ratio * 100.0, criteria.large_diff_ratio_max * 100.0,
                criteria.large_diff_level));
    }
    if (report.verdict.kind == Verdict::Pass &&
        std::abs(line_count_delta) >= criteria.line_count_delta_fail) {
        report.verdict.kind = Verdict::Regression;
        report.verdict.reasons.push_back(
            fmt("行数 %d → %d（差 %d，阈值 %d）", sa.line_count, sb.line_count, line_count_delta,
                criteria.line_count_delta_fail));
    }
    if (report.verdict.kind == Verdict::Pass) {
        for (const LineDelta& delta : report.line_deltas) {
            if (delta.matched == 0) {
                report.verdict.kind = Verdict::Regression;
                report.verdict.reasons.push_back(fmt("A 第 %d 行在 B 中找不到对应行（整行缺失）", delta.line));
                break;
            }
            if (std::abs(delta.top_dy) > criteria.line_top_tolerance_px) {
                report.verdict.kind = Verdict::Regression;
                report.verdict.reasons.push_back(fmt("第 %d 行纵向错位 dy=%+d", delta.line, delta.top_dy));
                break;
            }
            if (std::abs(delta.start_dx) > criteria.line_start_tolerance_px) {
                report.verdict.kind = Verdict::Regression;
                report.verdict.reasons.push_back(
                    fmt("第 %d 行行首移动 %+dpx（阈值 %d）", delta.line, delta.start_dx,
                        criteria.line_start_tolerance_px));
                break;
            }
            if (delta.missing_ink_width >= criteria.missing_ink_min_width_px) {
                report.verdict.kind = Verdict::Regression;
                report.verdict.reasons.push_back(fmt("第 %d 行缺墨 x=%d..%d 宽 %dpx（疑似缺字）", delta.line,
                                                     delta.missing_ink_x,
                                                     delta.missing_ink_x + delta.missing_ink_width - 1,
                                                     delta.missing_ink_width));
                break;
            }
            if (std::abs(delta.run_delta) >= criteria.ink_run_delta_fail) {
                report.verdict.kind = Verdict::Regression;
                report.verdict.reasons.push_back(
                    fmt("第 %d 行墨块数变化 %+d（分段/字形缺失）", delta.line, delta.run_delta));
                break;
            }
        }
    }
    // 整帧 1px 位移且对齐后几乎无差 → 取整差，通过并在报告里留痕。
    // 这不是「版式改动」：像素层面两边是同一张图，只是整体挪了 1px。
    if (report.verdict.kind == Verdict::Pass && shift_magnitude > 0 &&
        shift_magnitude < criteria.shift_fail_px && shift_explains &&
        per.mean_abs_at_best <= criteria.tone_median_max && !has_material_line_change &&
        line_count_delta == 0) {
        report.verdict.reasons.push_back(
            fmt("整帧位移 dx=%d dy=%d（低于 %dpx 阈值，对齐后平均差 %.3f，按取整差通过）", per.best_dx,
                per.best_dy, criteria.shift_fail_px, per.mean_abs_at_best));
        return report;
    }

    // 指纹只在「大面积像素差异且结构层解释不了」时才升级为回归：它不区分「换内容」与
    // 「排版变了」，单独用会把有意改动判红。
    if (report.verdict.kind == Verdict::Pass && per.diff_ratio > criteria.max_diff_ratio &&
        !has_material_line_change && line_count_delta == 0 &&
        (per.dhash_distance > criteria.dhash_max_distance ||
         per.ahash_distance > criteria.ahash_max_distance)) {
        report.verdict.kind = Verdict::Regression;
        report.verdict.reasons.push_back(
            fmt("大面积像素差异（%.1f%%，指纹距 %d/%d）且结构未变——疑似换内容或配色错配",
                per.diff_ratio * 100.0, per.dhash_distance, per.ahash_distance));
    }
    if (report.verdict.kind == Verdict::Pass) {
        std::vector<std::string> layout_reasons;
        if (shift_magnitude > 0 && shift_magnitude < criteria.shift_fail_px && shift_explains)
            layout_reasons.push_back(fmt("整帧位移 dx=%d dy=%d（低于 %dpx 阈值，按取整差处理）",
                                         per.best_dx, per.best_dy, criteria.shift_fail_px));
        if (line_count_delta != 0)
            layout_reasons.push_back(fmt("行数 %d → %d", sa.line_count, sb.line_count));
        if (std::abs(sa.chapter_height - sb.chapter_height) > criteria.chapter_height_tolerance_px)
            layout_reasons.push_back(fmt("章高 %d → %d", sa.chapter_height, sb.chapter_height));
        int reported = 0;
        for (const LineDelta& delta : report.line_deltas) {
            if (!material(delta)) continue;
            if (delta.matched == 0) layout_reasons.push_back(fmt("第 %d 行整行缺失", delta.line));
            else if (std::abs(delta.end_dx) >= criteria.line_end_change_min_px)
                layout_reasons.push_back(fmt("第 %d 行行末 %+dpx（超出 %dpx 容差 %s）", delta.line,
                                             delta.end_dx, criteria.line_end_tolerance_px,
                                             std::abs(delta.end_dx) > criteria.line_end_tolerance_px
                                                 ? "是"
                                                 : "否"));
            else if (std::abs(delta.run_delta) >= criteria.ink_run_delta_fail)
                layout_reasons.push_back(fmt("第 %d 行墨块 %+d", delta.line, delta.run_delta));
            else if (delta.added_ink_width >= criteria.missing_ink_min_width_px)
                layout_reasons.push_back(fmt("第 %d 行多墨 x=%d..%d", delta.line, delta.added_ink_x,
                                             delta.added_ink_x + delta.added_ink_width - 1));
            if (++reported >= 8) {
                layout_reasons.push_back("…（更多行级差异见 --json）");
                break;
            }
        }
        if (sa.break_hash != sb.break_hash && !has_material_line_change && line_count_delta == 0)
            layout_reasons.push_back("断行点序列变化");
        if (per.diff_ratio > criteria.max_diff_ratio && layout_reasons.empty())
            layout_reasons.push_back(
                fmt("差异像素占比 %.1f%%（有意视觉改动，需人工确认）", per.diff_ratio * 100.0));
        if (!layout_reasons.empty()) {
            report.verdict.kind = Verdict::LayoutChange;
            report.verdict.reasons = layout_reasons;
        }
    }
    return report;
}

bool compare_against_json_file(const std::string& json_path, const Image& current,
                               const Criteria& criteria, LayoutDiff& diff, std::string& error) {
    std::ifstream in(json_path, std::ios::binary);
    if (!in) {
        error = "没有 JSON 基线 " + json_path + "（用 golden_diff --update 生成，并与代码同批提交）";
        return false;
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    LayoutGolden expected;
    if (!parse_layout_json(buffer.str(), expected, error)) {
        error = "JSON 基线解析失败 " + json_path + "：" + error;
        return false;
    }
    std::string sample = expected.sample;
    diff = compare_layout(expected, layout_fingerprint(current, criteria, sample), criteria);
    return true;
}

void Tally::record(const Report& report) {
    switch (report.verdict.kind) {
    case Verdict::Pass: ++pass; break;
    case Verdict::LayoutChange: ++layout_change; break;
    case Verdict::Regression: ++regression; break;
    }
}

std::string Tally::line() const {
    return fmt("golden: PASS=%d LAYOUT-CHANGE=%d REGRESSION=%d", pass, layout_change, regression);
}


// ============================================================
// 版式不变式（可读 JSON golden）
// ============================================================

LayoutGolden layout_fingerprint(const Image& image, const Criteria& criteria,
                               const std::string& sample) {
    LayoutGolden golden;
    golden.sample = sample;
    if (!image.valid()) return golden;
    golden.width = image.width;
    golden.height = image.height;
    golden.md5 = md5_hex(image.rgb.data(), image.rgb.size());
    golden.dhash = dhash_of(image);
    golden.ahash = ahash_of(image);

    const Structure structure = analyze(image, criteria);
    golden.line_count = structure.line_count;
    golden.line_height_px = structure.line_height_median;
    // 首行缩进用「首行墨迹左边界」而不是「版心左边界」：缩进/对齐/1 DIP 横移都会改它。
    golden.first_indent_px = structure.lines.empty() ? -1 : structure.lines.front().left;

    int x0 = image.width, y0 = image.height, x1 = -1, y1 = -1;
    for (const TextLine& line : structure.lines) {
        x0 = std::min(x0, line.left);
        x1 = std::max(x1, line.right);
        y0 = std::min(y0, line.top);
        y1 = std::max(y1, line.bottom);
        golden.lines.push_back({line.top, line.left, line.right});
    }
    golden.ink_bbox[0] = x0;
    golden.ink_bbox[1] = y0;
    golden.ink_bbox[2] = std::max(x1, x0);
    golden.ink_bbox[3] = std::max(y1, y0);
    return golden;
}

std::string layout_json(const LayoutGolden& golden) {
    std::ostringstream out;
    out << "{\n";
    out << "  \"sample\": \"" << golden.sample << "\",\n";
    out << "  \"size\": [" << golden.width << ", " << golden.height << "],\n";
    out << "  \"line_count\": " << golden.line_count << ",\n";
    out << "  \"first_indent_px\": " << golden.first_indent_px << ",\n";
    out << "  \"line_height_px\": " << golden.line_height_px << ",\n";
    out << "  \"ink_bbox\": [" << golden.ink_bbox[0] << ", " << golden.ink_bbox[1] << ", "
        << golden.ink_bbox[2] << ", " << golden.ink_bbox[3] << "],\n";
    // 逐行块坐标：[[top,left,right], ...]，用来定位「哪一块变了」。
    out << "  \"lines\": [";
    for (std::size_t i = 0; i < golden.lines.size(); ++i) {
        const LayoutGolden::LineBox& box = golden.lines[i];
        out << (i ? ", " : "") << "[" << box.top << ", " << box.left << ", " << box.right << "]";
    }
    out << "],\n";
    out << "  \"dhash\": \"" << fmt("%016llx", static_cast<unsigned long long>(golden.dhash))
        << "\",\n";
    out << "  \"ahash\": \"" << fmt("%016llx", static_cast<unsigned long long>(golden.ahash))
        << "\",\n";
    out << "  \"md5\": \"" << golden.md5 << "\"\n";
    out << "}\n";
    return out.str();
}

namespace {

// 极简取值：本文件自己生成的 JSON，格式固定；解析失败一律返回 false + 原因，不猜。
bool json_scalar(const std::string& text, const char* key, std::string& value) {
    const std::string needle = std::string("\"") + key + "\"";
    const std::size_t key_pos = text.find(needle);
    if (key_pos == std::string::npos) return false;
    const std::size_t colon = text.find(':', key_pos + needle.size());
    if (colon == std::string::npos) return false;
    std::size_t begin = text.find_first_not_of(" \t\r\n", colon + 1);
    if (begin == std::string::npos) return false;
    std::size_t end = begin;
    if (text[begin] == '"') {
        begin += 1;
        end = text.find('"', begin);
    } else if (text[begin] == '[') {
        end = text.find(']', begin);
        if (end != std::string::npos) end += 1;
    } else {
        end = text.find_first_of(",}\r\n", begin);
    }
    if (end == std::string::npos) return false;
    value = text.substr(begin, end - begin);
    return true;
}

bool json_int(const std::string& text, const char* key, int& out) {
    std::string value;
    if (!json_scalar(text, key, value)) return false;
    try {
        std::size_t used = 0;
        out = std::stoi(value, &used);
        return used == value.size();
    } catch (...) {
        return false;
    }
}

bool json_ints(const std::string& text, const char* key, std::vector<int>& out) {
    std::string value;
    if (!json_scalar(text, key, value)) return false;
    if (value.size() < 2 || value.front() != '[' || value.back() != ']') return false;
    const std::string inner = value.substr(1, value.size() - 2);
    std::istringstream stream(inner);
    std::string item;
    out.clear();
    while (std::getline(stream, item, ',')) {
        try {
            out.push_back(std::stoi(trim(item)));
        } catch (...) {
            return false;
        }
    }
    return !out.empty();
}

// 逐行块坐标 [[top,left,right], ...]：允许空数组，格式不对则解析失败（不猜）。
bool json_line_boxes(const std::string& text, const char* key,
                     std::vector<LayoutGolden::LineBox>& out) {
    const std::string needle = std::string("\"") + key + "\"";
    const std::size_t key_pos = text.find(needle);
    if (key_pos == std::string::npos) return false;
    std::size_t index = text.find('[', key_pos);
    if (index == std::string::npos) return false;
    ++index;
    out.clear();
    while (index < text.size()) {
        while (index < text.size() && (text[index] == ' ' || text[index] == ',' ||
                                       text[index] == '\n' || text[index] == '\r' ||
                                       text[index] == '\t'))
            ++index;
        if (index >= text.size()) return false;
        if (text[index] == ']') return true;
        if (text[index] != '[') return false;
        const std::size_t close = text.find(']', index);
        if (close == std::string::npos) return false;
        const std::string inner = text.substr(index + 1, close - index - 1);
        std::istringstream stream(inner);
        std::string item;
        int values[3] = {0, 0, 0};
        int count = 0;
        while (std::getline(stream, item, ',') && count < 3) {
            try {
                values[count++] = std::stoi(trim(item));
            } catch (...) {
                return false;
            }
        }
        if (count != 3) return false;
        LayoutGolden::LineBox box;
        box.top = values[0];
        box.left = values[1];
        box.right = values[2];
        out.push_back(box);
        index = close + 1;
    }
    return false;
}

bool json_hash(const std::string& text, const char* key, std::uint64_t& out) {
    std::string value;
    if (!json_scalar(text, key, value)) return false;
    try {
        out = std::stoull(value, nullptr, 16);
        return true;
    } catch (...) {
        return false;
    }
}

} // namespace

bool parse_layout_json(const std::string& text, LayoutGolden& out, std::string& error) {
    if (!json_scalar(text, "sample", out.sample)) { error = "缺 sample 字段"; return false; }
    if (!json_int(text, "line_count", out.line_count)) { error = "line_count 缺失或不是整数"; return false; }
    if (!json_int(text, "first_indent_px", out.first_indent_px)) { error = "first_indent_px 缺失或不是整数"; return false; }
    if (!json_int(text, "line_height_px", out.line_height_px)) { error = "line_height_px 缺失或不是整数"; return false; }
    std::vector<int> bbox;
    if (!json_ints(text, "ink_bbox", bbox) || bbox.size() != 4) {
        error = "ink_bbox 缺失或不是四个整数";
        return false;
    }
    for (int i = 0; i < 4; ++i) out.ink_bbox[i] = bbox[static_cast<std::size_t>(i)];
    std::vector<int> size;
    if (!json_ints(text, "size", size) || size.size() != 2) {
        error = "size 缺失或不是两个整数";
        return false;
    }
    out.width = size[0];
    out.height = size[1];
    if (!json_line_boxes(text, "lines", out.lines)) { error = "lines 缺失或不是 [[top,left,right],…]"; return false; }
    if (!json_hash(text, "dhash", out.dhash)) { error = "dhash 缺失或不是十六进制"; return false; }
    if (!json_hash(text, "ahash", out.ahash)) { error = "ahash 缺失或不是十六进制"; return false; }
    std::string md5;
    if (json_scalar(text, "md5", md5)) out.md5 = md5;
    return true;
}

LayoutDiff compare_layout(const LayoutGolden& golden, const LayoutGolden& current,
                          const Criteria& criteria) {
    LayoutDiff diff;
    auto note = [&](const std::string& reason) {
        diff.equal = false;
        diff.reasons.push_back(reason);
    };
    if (golden.width != current.width || golden.height != current.height)
        note(fmt("渲染尺寸 %dx%d → %dx%d", golden.width, golden.height, current.width,
                 current.height));
    if (golden.line_count != current.line_count)
        note(fmt("行数 %d → %d", golden.line_count, current.line_count));
    if (golden.first_indent_px != current.first_indent_px)
        note(fmt("首行缩进 %d → %d px（整页横移 1 DIP 就会改它）", golden.first_indent_px,
                 current.first_indent_px));
    if (golden.line_height_px != current.line_height_px)
        note(fmt("行高 %d → %d px（字号改 1px 就会改它）", golden.line_height_px,
                 current.line_height_px));
    for (int i = 0; i < 4; ++i) {
        if (golden.ink_bbox[i] != current.ink_bbox[i])
            note(fmt("墨迹包围盒 %s %d → %d px", i < 2 ? (i == 0 ? "x0" : "y0") : (i == 2 ? "x1" : "y1"),
                     golden.ink_bbox[i], current.ink_bbox[i]));
    }
    // 逐行块坐标：说清楚「哪一块变了」——第几行、行带 y、行首/行末各移动多少。
    {
        const std::size_t common = std::min(golden.lines.size(), current.lines.size());
        int reported = 0;
        for (std::size_t i = 0; i < common; ++i) {
            const LayoutGolden::LineBox& g = golden.lines[i];
            const LayoutGolden::LineBox& c = current.lines[i];
            if (g.top == c.top && g.left == c.left && g.right == c.right) continue;
            ++diff.changed_lines;
            const int top = std::min(g.top, c.top);
            const int bottom = std::max(g.top, c.top) + std::max(current.line_height_px, 1);
            diff.changed_top = diff.changed_top < 0 ? top : std::min(diff.changed_top, top);
            diff.changed_bottom = std::max(diff.changed_bottom, bottom);
            if (reported < 6) {
                std::string detail = fmt("第 %d 行（行带 y=%d..%d）", static_cast<int>(i) + 1, g.top,
                                         g.top + std::max(golden.line_height_px, 1) - 1);
                if (g.top != c.top) detail += fmt(" 纵向 %d → %d", g.top, c.top);
                if (g.left != c.left) detail += fmt(" 行首 %d → %d", g.left, c.left);
                if (g.right != c.right) detail += fmt(" 行末 %d → %d（%+d）", g.right, c.right,
                                                      c.right - g.right);
                diff.reasons.push_back(detail);
                ++reported;
            }
        }
        if (diff.changed_lines > reported)
            diff.reasons.push_back(fmt("…另有 %d 行结构不同（共 %d 行）", diff.changed_lines - reported,
                                       diff.changed_lines));
        if (diff.changed_lines > 0) {
            diff.equal = false;
            diff.reasons.push_back(fmt("变化集中在 y=%d..%d（%d 行）", diff.changed_top,
                                       diff.changed_bottom, diff.changed_lines));
        }
    }

    const int dhash_distance = popcount64(golden.dhash ^ current.dhash);
    const int ahash_distance = popcount64(golden.ahash ^ current.ahash);
    if (dhash_distance > criteria.dhash_max_distance || ahash_distance > criteria.ahash_max_distance)
        note(fmt("指纹偏离 dHash=%d aHash=%d（上限 %d/%d）", dhash_distance, ahash_distance,
                 criteria.dhash_max_distance, criteria.ahash_max_distance));
    return diff;
}

const char* Verdict::label() const {
    switch (kind) {
    case Pass: return "PASS";
    case LayoutChange: return "LAYOUT-CHANGE";
    case Regression: return "REGRESSION";
    }
    return "?";
}

// ============================================================
// 报告输出
// ============================================================

std::string format_text(const std::string& name_a, const std::string& name_b, const Report& report,
                        const Criteria& criteria, int max_lines) {
    std::ostringstream out;
    const char* verdict = report.verdict.kind == Verdict::Pass
                              ? "PASS"
                              : (report.verdict.kind == Verdict::LayoutChange
                                     ? (criteria.layout_change_is_failure ? "LAYOUT-CHANGE(判失败)" : "LAYOUT-CHANGE(只报不拦)")
                                     : "REGRESSION");
    out << "[golden] " << name_b << " vs " << name_a << "  →  " << verdict << "\n";
    out << "  md5(old)  " << report.md5_b << " vs " << report.md5_a
        << "  逐字节=" << (report.identical ? "相同" : "不同") << "\n";
    const Perceptual& per = report.perceptual;
    out << fmt("  感知      dHash距=%d aHash距=%d 中位差=%.0f 平均差=%.3f 最大差=%d p99=%.0f 差异像素=%ld"
               " (%.2f%%, 实质 %.2f%%) bbox=(%d,%d)-(%d,%d) 最佳对齐=(%+d,%+d) 对齐后平均差=%.3f\n",
               per.dhash_distance, per.ahash_distance, per.median_abs_diff, per.mean_abs_diff,
               per.max_abs_diff, per.p99_abs_diff, per.diff_pixels, per.diff_ratio * 100.0,
               per.large_diff_ratio * 100.0,
               per.bbox[0], per.bbox[1], per.bbox[2], per.bbox[3], per.best_dx, per.best_dy,
               per.mean_abs_at_best);
    out << fmt("  结构      行数 %d/%d 章高 %d/%d 行高中位 %d/%d 断行哈希 %016llx/%016llx\n",
               report.a.line_count, report.b.line_count, report.a.chapter_height,
               report.b.chapter_height, report.a.line_height_median, report.b.line_height_median,
               static_cast<unsigned long long>(report.a.break_hash),
               static_cast<unsigned long long>(report.b.break_hash));
    if (!report.line_deltas.empty()) {
        out << "  行级      ";
        int shown = 0;
        for (const LineDelta& delta : report.line_deltas) {
            if (shown >= max_lines) {
                out << "…（另有 " << (static_cast<int>(report.line_deltas.size()) - max_lines) << " 行）";
                break;
            }
            if (shown) out << "；";
            if (delta.matched == 0) {
                out << fmt("第 %d 行整行缺失", delta.line);
            } else {
                out << fmt("第 %d 行", delta.line);
                if (delta.start_dx) out << fmt(" 行首%+dpx", delta.start_dx);
                if (delta.end_dx) out << fmt(" 行末%+dpx", delta.end_dx);
                if (delta.top_dy) out << fmt(" 纵向%+dpx", delta.top_dy);
                if (delta.missing_ink_width)
                    out << fmt(" 缺墨 x=%d..%d", delta.missing_ink_x,
                               delta.missing_ink_x + delta.missing_ink_width - 1);
                if (delta.added_ink_width)
                    out << fmt(" 多墨 x=%d..%d", delta.added_ink_x,
                               delta.added_ink_x + delta.added_ink_width - 1);
                if (delta.run_delta) out << fmt(" 墨块%+d", delta.run_delta);
            }
            ++shown;
        }
        out << "\n";
    }
    if (!report.verdict.reasons.empty()) {
        out << "  判据      ";
        for (std::size_t i = 0; i < report.verdict.reasons.size(); ++i) {
            if (i) out << "；";
            out << report.verdict.reasons[i];
        }
        out << "\n";
    }
    return out.str();
}

std::string format_json(const std::string& name_a, const std::string& name_b, const Report& report,
                        const Criteria& criteria) {
    const Perceptual& per = report.perceptual;
    std::ostringstream out;
    out << "{";
    out << "\"a\":\"" << name_a << "\",\"b\":\"" << name_b << "\",";
    out << "\"verdict\":\"" << report.verdict.label() << "\",";
    out << "\"failed\":" << (report.verdict.failed(criteria) ? "true" : "false") << ",";
    out << "\"identical\":" << (report.identical ? "true" : "false") << ",";
    out << "\"md5_a\":\"" << report.md5_a << "\",\"md5_b\":\"" << report.md5_b << "\",";
    out << "\"perceptual\":{";
    out << "\"dhash_distance\":" << per.dhash_distance << ",\"ahash_distance\":" << per.ahash_distance;
    out << ",\"mean_abs_diff\":" << per.mean_abs_diff << ",\"max_abs_diff\":" << per.max_abs_diff;
    out << ",\"median_abs_diff\":" << per.median_abs_diff;
    out << ",\"large_diff_ratio\":" << per.large_diff_ratio;
    out << ",\"p99_abs_diff\":" << per.p99_abs_diff << ",\"diff_pixels\":" << per.diff_pixels;
    out << ",\"diff_ratio\":" << per.diff_ratio << ",\"bbox\":[" << per.bbox[0] << "," << per.bbox[1]
        << "," << per.bbox[2] << "," << per.bbox[3] << "]";
    out << ",\"best_dx\":" << per.best_dx << ",\"best_dy\":" << per.best_dy;
    out << "},";
    out << "\"structure\":{";
    out << "\"line_count_a\":" << report.a.line_count << ",\"line_count_b\":" << report.b.line_count;
    out << ",\"chapter_height_a\":" << report.a.chapter_height
        << ",\"chapter_height_b\":" << report.b.chapter_height;
    out << ",\"line_height_a\":" << report.a.line_height_median
        << ",\"line_height_b\":" << report.b.line_height_median;
    out << ",\"break_hash_a\":" << report.a.break_hash << ",\"break_hash_b\":" << report.b.break_hash;
    out << "},";
    out << "\"lines\":[";
    for (std::size_t i = 0; i < report.line_deltas.size(); ++i) {
        const LineDelta& d = report.line_deltas[i];
        if (i) out << ",";
        out << "{\"line\":" << d.line << ",\"matched\":" << d.matched << ",\"top_dy\":" << d.top_dy
            << ",\"start_dx\":" << d.start_dx << ",\"end_dx\":" << d.end_dx
            << ",\"run_delta\":" << d.run_delta << ",\"missing_ink\":" << d.missing_ink_width
            << ",\"missing_ink_x\":" << d.missing_ink_x << ",\"added_ink\":" << d.added_ink_width
            << ",\"added_ink_x\":" << d.added_ink_x << "}";
    }
    out << "],";
    out << "\"reasons\":[";
    for (std::size_t i = 0; i < report.verdict.reasons.size(); ++i) {
        if (i) out << ",";
        out << "\"" << report.verdict.reasons[i] << "\"";
    }
    out << "]}";
    return out.str();
}

} // namespace golden
