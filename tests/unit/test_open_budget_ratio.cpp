// ============================================================
// test_open_budget_ratio.cpp —— 「打开预算」守护（比值口径，SIMP-21）
//
// 为什么用比值而不是绝对阈值：这台机器是 4 核共享机，Capy 自己的 agent 进程长期把
// CPU 吃到 82–100%，首屏绝对值能差 2–3 倍（实测对照书 2.3 s / 6.4 s 两个样本）。争用会
// 同时抬高对照书与目标书，**比值的漂移远小于绝对值**，所以判据只落比值。
//
// 口径（与 SIMP-21 附录 C3.1b 完全一致）：
//   open_ms  = 发 sr_test_open.txt → sr_test_status_dump.txt 报 book=1
//   ready_ms = 发 open → doc_h 连续两次相同（版式就绪；不含首帧呈现）
//   png_ms   = 版式就绪 → sr_test_reader_png_result.txt 落盘（ok=1 才算）
//   每轮交替跑「对照书 → 各目标书」，每本的比值 = 本轮目标 / 本轮对照，最后取比值中位。
//
// 先断言「内容非平凡」再比时间（队规：禁止空断言）：首屏 PNG 必须真的画出东西——
// 非白像素占比 ≥ min_nonwhite_fraction、墨迹包围盒覆盖 ≥ min_ink_width/height_fraction。
// 一条全白/全黑的截图配上漂亮的毫秒数是最容易混过 CI 的假绿。
//
// 首帧零墨不直接判缺陷（真书库里「空封面占位章 / 扉页 / 半书名页」都是合法内容）：
// 先**翻一屏**再看，翻页后有墨 → advisory（首帧稀疏 / 首帧抖白）；翻页后仍零墨 → 判红。
// 翻页本身必须被验证真的翻动了（轮询 spine / pgNo / scrollY），否则「白屏」与「没翻成」
// 不可区分 —— 早先这版用纵向滚动一屏当翻页，而分页模式下 scroll_y 被钳在
// [0, doc_h - 视口]，首屏文档比视口矮时位移恒为 0，两帧逐字节相同，于是把正常书判红。
//
// 争用检测：采样整个 case 期间的系统 CPU 占用，超 contended_cpu_percent 时打印
// ADVISORY-CONTENDED —— **只降级不判失败**（比值本身抗争用），超阈值仍然 FAIL。
//
// 落图等待的原因码（2026-12-21 拆分，勿再合并）：
//   png-timeout   —— 等到 60 s 结果文件**从未出现**：钩子没被消费或产品真卡住；
//   png-transient —— 文件出现过但始终读不到非空内容（应用 trunc 建文件与写内容之间的
//                    空窗被机器忙拉宽，轮询落进窗口）。两者含义不同，前者查产品，后者
//                    查争用与判据本身，混成一个 png-not-written 会让后来人拿它去猜产品。
//
// 样本（含对照书）由 tests/perf/gen_extremes.py 生成；ctest 步骤 open_budget_fixtures
// 负责生成到构建树，本用例用 FIXTURES_REQUIRED 依赖它。
//
// 用法：test_open_budget_ratio [--config <json>] [--rounds N] [--csv <out.csv>]
// 环境：SR_OPEN_BUDGET_APP=<app_wx.exe>（缺省取配置里的 app 字段）
//       SR_OPEN_BUDGET_CONFIG / SR_OPEN_BUDGET_FIXTURES / SR_OPEN_BUDGET_OUT 可覆盖路径
// 退出码：0 通过（含 advisory）｜1 任何缺陷（超阈值、首屏平凡、缺样本、路径风格不对）
//         2 SKIP（仅缺 GUI 二进制 —— 那是环境不是缺陷）
// CTest：注册为 open_budget_ratio（LABELS perf），SKIP_RETURN_CODE 2。
// ============================================================
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#else
#include <unistd.h>
#endif

#include <stb_image.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

#ifndef SR_OPEN_BUDGET_CONFIG
#define SR_OPEN_BUDGET_CONFIG ""
#endif

namespace {

using Clock = std::chrono::steady_clock;

struct Target {
    std::string name;
    std::string file;
    double maxOpenRatio = 2.0;
    double maxReadyRatio = 2.0;
};

struct Config {
    std::string app;
    std::string control;
    std::string fixtures;
    int rounds = 3;
    double budgetMs = 2000.0;
    double contendedCpu = 60.0;
    double minNonWhite = 0.01;
    double minInkWidth = 0.5;
    double minInkHeight = 0.3;
    std::vector<Target> targets;
};

struct Sample {
    std::string tag;
    int round = 0;
    double openMs = 0.0;
    double readyMs = 0.0;
    double pngMs = 0.0;
    double nonWhite = 0.0;
    double inkW = 0.0;
    double inkH = 0.0;
    double pngWidth = 0.0;
    double pngHeight = 0.0;
    bool pngOk = false;
    bool ok = false;
    bool transientWhite = false;   // 首帧整帧纯白、翻页后有墨
    bool sparseFrame = false;      // 首帧稀疏（扉页 / 半书名页）
    double afterNonWhite = -1.0;   // 翻页后那帧的非白占比；-1 = 没走翻页分支
    std::string turnNote;          // 翻页去向（spine/pgNo 变化），证明真的翻动了
    std::string crumbsTail;        // 开书超时时附应用自己的 crumb 尾巴（失败要能自证）
    std::string diag;              // 等待型失败时的现场：进程死活 / 目录文件 / 同名进程数
    std::string missingDetail;     // after-turn-png-missing 的子因（png-timeout / png-transient）
    std::string problem;
    double cpuBusy = 0.0;
};

// ---------------------------------------------------------------- 最小 JSON 读取
// 只覆盖本配置需要的形状（对象/数组/字符串/数字/布尔），不引入第三方依赖。
struct Json {
    enum Kind { Null, Bool, Number, String, Array, Object } kind = Null;
    bool b = false;
    double num = 0.0;
    std::string str;
    std::vector<Json> arr;
    std::map<std::string, Json> obj;

    const Json* find(const std::string& key) const {
        auto it = obj.find(key);
        return it == obj.end() ? nullptr : &it->second;
    }
    double number_or(double fallback) const { return kind == Number ? num : fallback; }
    std::string string_or(const std::string& fallback) const {
        return kind == String ? str : fallback;
    }
};

class JsonReader {
public:
    explicit JsonReader(const std::string& text) : m_text(text) {}
    bool parse(Json& out) {
        skipSpace();
        if (!parseValue(out)) return false;
        skipSpace();
        return m_pos == m_text.size();
    }

private:
    const std::string& m_text;
    size_t m_pos = 0;

    void skipSpace() {
        while (m_pos < m_text.size() &&
               (m_text[m_pos] == ' ' || m_text[m_pos] == '\t' || m_text[m_pos] == '\n' ||
                m_text[m_pos] == '\r'))
            ++m_pos;
    }
    bool parseValue(Json& out) {
        skipSpace();
        if (m_pos >= m_text.size()) return false;
        const char c = m_text[m_pos];
        if (c == '{') return parseObject(out);
        if (c == '[') return parseArray(out);
        if (c == '"') {
            out.kind = Json::String;
            return parseString(out.str);
        }
        if (c == 't' || c == 'f') {
            if (m_text.compare(m_pos, 4, "true") == 0) {
                out.kind = Json::Bool;
                out.b = true;
                m_pos += 4;
                return true;
            }
            if (m_text.compare(m_pos, 5, "false") == 0) {
                out.kind = Json::Bool;
                out.b = false;
                m_pos += 5;
                return true;
            }
            return false;
        }
        if (c == 'n') {
            if (m_text.compare(m_pos, 4, "null") == 0) {
                out.kind = Json::Null;
                m_pos += 4;
                return true;
            }
            return false;
        }
        const size_t start = m_pos;
        while (m_pos < m_text.size() &&
               (std::isdigit(static_cast<unsigned char>(m_text[m_pos])) || m_text[m_pos] == '-' ||
                m_text[m_pos] == '+' || m_text[m_pos] == '.' || m_text[m_pos] == 'e' ||
                m_text[m_pos] == 'E'))
            ++m_pos;
        if (start == m_pos) return false;
        out.kind = Json::Number;
        out.num = std::atof(m_text.substr(start, m_pos - start).c_str());
        return true;
    }
    bool parseString(std::string& out) {
        if (m_pos >= m_text.size() || m_text[m_pos] != '"') return false;
        ++m_pos;
        out.clear();
        while (m_pos < m_text.size()) {
            const char c = m_text[m_pos++];
            if (c == '"') return true;
            if (c == '\\' && m_pos < m_text.size()) {
                const char e = m_text[m_pos++];
                if (e == 'n') out.push_back('\n');
                else if (e == 't') out.push_back('\t');
                else if (e == 'u' && m_pos + 3 < m_text.size()) {
                    m_pos += 4;   // 配置里不用非 ASCII 转义，跳过即可
                } else out.push_back(e);
                continue;
            }
            out.push_back(c);
        }
        return false;
    }
    bool parseArray(Json& out) {
        ++m_pos;
        out.kind = Json::Array;
        skipSpace();
        if (m_pos < m_text.size() && m_text[m_pos] == ']') {
            ++m_pos;
            return true;
        }
        while (m_pos < m_text.size()) {
            Json v;
            if (!parseValue(v)) return false;
            out.arr.push_back(std::move(v));
            skipSpace();
            if (m_pos < m_text.size() && m_text[m_pos] == ',') {
                ++m_pos;
                continue;
            }
            if (m_pos < m_text.size() && m_text[m_pos] == ']') {
                ++m_pos;
                return true;
            }
            return false;
        }
        return false;
    }
    bool parseObject(Json& out) {
        ++m_pos;
        out.kind = Json::Object;
        skipSpace();
        if (m_pos < m_text.size() && m_text[m_pos] == '}') {
            ++m_pos;
            return true;
        }
        while (m_pos < m_text.size()) {
            skipSpace();
            std::string key;
            if (!parseString(key)) return false;
            skipSpace();
            if (m_pos >= m_text.size() || m_text[m_pos] != ':') return false;
            ++m_pos;
            Json v;
            if (!parseValue(v)) return false;
            out.obj[key] = std::move(v);
            skipSpace();
            if (m_pos < m_text.size() && m_text[m_pos] == ',') {
                ++m_pos;
                continue;
            }
            if (m_pos < m_text.size() && m_text[m_pos] == '}') {
                ++m_pos;
                return true;
            }
            return false;
        }
        return false;
    }
};

// ---------------------------------------------------------------- 文件与进程
bool readFile(const fs::path& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

bool writeFile(const fs::path& path, const std::string& text) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(text.data(), static_cast<std::streamsize>(text.size()));
    f.flush();
    return static_cast<bool>(f);
}

// 等待循环必须能回答「它还没到」还是「它不会来」（SIMP-20 定位，2026-12-21）。
// 应用落盘用 trunc 先建文件再写内容，**建与写之间有空窗**；机器一忙空窗被拉宽，轮询正好
// 落在窗口里。旧写法「exists 成立就立刻按 size>0 下结论」把瞬时状态当终态：实测
// png_ms=676 ms 就报 first-frame-png-not-written，而超时设定是 60 s（它根本没等），
// 同一轮盘上 ok=1 与 414 KB 的 PNG 俱全。所以 size==0 / file_size 报错都只算「还没到」，
// 继续等满 timeout；判据一个字不放宽 —— 等到超时仍读不到非空内容照样失败。
struct FileWait {
    bool sawTransient = false; // 见过「存在但读不到非空内容」（刚 trunc 未写完 / 正被独占写）
};

bool waitFile(const fs::path& path, int timeoutMs, FileWait* detail = nullptr) {
    const auto t0 = Clock::now();
    while (std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count() <
           timeoutMs) {
        std::error_code ec;
        if (fs::exists(path, ec)) {
            std::error_code sec;
            const auto size = fs::file_size(path, sec);
            if (!sec && size > 0) return true;
            if (detail) detail->sawTransient = true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

std::string fileTail(const fs::path& path, size_t wantBytes) {
    std::string text;
    if (!readFile(path, text)) return std::string();
    if (text.size() > wantBytes) text = text.substr(text.size() - wantBytes);
    for (char& c : text)
        if (c == '\r' || c == '\n') c = ';';
    while (!text.empty() && text.back() == ';') text.pop_back();
    return text;
}

std::string envOr(const char* name, const std::string& fallback) {
    const char* v = std::getenv(name);
    return (v && *v) ? std::string(v) : fallback;
}

double systemCpuBusy() {
#if defined(_WIN32)
    FILETIME idle, kernel, user;
    if (!GetSystemTimes(&idle, &kernel, &user)) return -1.0;
    auto toU64 = [](const FILETIME& t) {
        ULARGE_INTEGER v;
        v.LowPart = t.dwLowDateTime;
        v.HighPart = t.dwHighDateTime;
        return v.QuadPart;
    };
    static ULONGLONG prevIdle = 0, prevKernel = 0, prevUser = 0;
    const ULONGLONG i = toU64(idle), k = toU64(kernel), u = toU64(user);
    if (prevKernel == 0 && prevUser == 0) {
        prevIdle = i;
        prevKernel = k;
        prevUser = u;
        return -1.0;   // 首次调用只建立基线
    }
    const ULONGLONG dIdle = i - prevIdle;
    const ULONGLONG dAll = (k - prevKernel) + (u - prevUser);
    prevIdle = i;
    prevKernel = k;
    prevUser = u;
    if (dAll == 0) return -1.0;
    return 100.0 * (1.0 - static_cast<double>(dIdle) / static_cast<double>(dAll));
#else
    return -1.0;
#endif
}

struct Status {
    bool valid = false;   // 真的读到并解析了 dump（读失败 vs 状态未变必须分得清）
    bool book = false;
    double docH = 0.0;
    double vhDoc = 0.0;
    double scrollY = 0.0;
    std::string spine = "-";
    std::string pageNo = "-";
};

Status readStatus(const fs::path& dir) {
    Status st;
    const fs::path dump = dir / "sr_test_status_dump.txt";
    std::error_code ec;
    fs::remove(dump, ec);
    if (!writeFile(dir / "sr_test_status.txt", "1\n")) return st;
    if (!waitFile(dump, 3000)) return st;
    std::string text;
    if (!readFile(dump, text)) return st;
    st.valid = !text.empty();
    std::istringstream iss(text);
    std::string tok;
    while (iss >> tok) {
        const size_t eq = tok.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = tok.substr(0, eq);
        const std::string val = tok.substr(eq + 1);
        if (key == "book") st.book = (val == "1");
        else if (key == "doc_h") st.docH = std::atof(val.c_str());
        else if (key == "vhDoc") st.vhDoc = std::atof(val.c_str());
        else if (key == "scrollY") st.scrollY = std::atof(val.c_str());
        else if (key == "spine") st.spine = val;
        else if (key == "pgNo") st.pageNo = val;
    }
    return st;
}

#if defined(_WIN32)
struct AppProcess {
    PROCESS_INFORMATION pi{};
    bool valid = false;
};

bool spawnApp(const fs::path& exe, const fs::path& settings, AppProcess& out) {
    _putenv_s("SR_SETTINGS_DIR", settings.u8string().c_str());
    _putenv_s("SR_ENABLE_TEST_HOOKS", "1");
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    std::wstring cmd = exe.wstring();
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(0);
    const std::wstring workDir = exe.parent_path().wstring();
    const BOOL ok = CreateProcessW(exe.wstring().c_str(), cmdBuf.data(), nullptr, nullptr, FALSE,
                                   CREATE_NO_WINDOW, nullptr, workDir.c_str(), &si, &out.pi);
    out.valid = ok != FALSE;
    return out.valid;
}

void killApp(AppProcess& app) {
    if (!app.valid) return;
    DWORD code = 0;
    if (GetExitCodeProcess(app.pi.hProcess, &code) && code == STILL_ACTIVE)
        TerminateProcess(app.pi.hProcess, 0);
    WaitForSingleObject(app.pi.hProcess, 5000);
    CloseHandle(app.pi.hThread);
    CloseHandle(app.pi.hProcess);
    app.valid = false;
}

// 探针超时时必须能回答「那时应用是活着还是死了」：killApp 之后就查不到了，
// 所以任何等待型失败都要在杀进程之前采一次现场。
std::string appState(const AppProcess& app) {
    if (!app.valid) return "app=not-spawned";
    DWORD code = 0;
    if (!GetExitCodeProcess(app.pi.hProcess, &code)) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "app=exitcode-unreadable(err=%lu)", GetLastError());
        return buf;
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "app=%s(exit=%lu)",
                  code == STILL_ACTIVE ? "alive" : "exited", static_cast<unsigned long>(code));
    return buf;
}

long currentProcessId() {
#if defined(_WIN32)
    return static_cast<long>(GetCurrentProcessId());
#else
    return static_cast<long>(getpid());
#endif
}

// 同名进程数：>1 说明有别人的/残留的实例可能在抢同一个钩子通道（或反过来吃掉我们的请求）。
int countProcessesByName(const std::string& exeName) {
    const std::wstring want(exeName.begin(), exeName.end());
    int count = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snap, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, want.c_str()) == 0) ++count;
        } while (Process32NextW(snap, &entry));
    }
    CloseHandle(snap);
    return count;
}
#else
struct AppProcess { bool valid = false; };
bool spawnApp(const fs::path&, const fs::path&, AppProcess&) { return false; }
void killApp(AppProcess&) {}
std::string appState(const AppProcess&) { return "app=unknown"; }
int countProcessesByName(const std::string&) { return -1; }
#endif

// 设置目录现场：钩子请求/结果文件还在不在、多大、什么时候改的，以及有没有 dump。
std::string dirDigest(const fs::path& dir) {
    std::ostringstream out;
    std::error_code ec;
    std::vector<std::string> rows;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (ec) break;
        const std::string name = entry.path().filename().u8string();
        const bool interesting = name.rfind("sr_test_", 0) == 0 || name == "setting.toml" ||
                                 name.size() > 4 &&
                                     name.compare(name.size() - 4, 4, ".dmp") == 0;
        if (!interesting) continue;
        std::error_code sec;
        const auto size = entry.is_regular_file(sec) ? fs::file_size(entry.path(), sec) : 0u;
        char stamp[64] = "?";
        const auto ftime = fs::last_write_time(entry.path(), sec);
        if (!sec) {
            const auto sys = std::chrono::time_point_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now() +
                (ftime - fs::file_time_type::clock::now()));
            const auto ms = sys.time_since_epoch().count();
            std::snprintf(stamp, sizeof(stamp), "%lld", static_cast<long long>(ms));
        }
        rows.push_back(name + ":" + std::to_string(static_cast<unsigned long long>(size)) +
                       "@" + stamp);
    }
    out << "files=";
    for (std::size_t i = 0; i < rows.size(); ++i) out << (i ? ";" : "") << rows[i];
    if (rows.empty()) out << "-";
    return out.str();
}

// ---------------------------------------------------------------- 首屏图非平凡
struct InkStats {
    bool loaded = false;
    double nonWhite = 0.0;
    double bboxW = 0.0;
    double bboxH = 0.0;
    double width = 0.0;
    double height = 0.0;
};

InkStats analyseShot(const fs::path& png) {
    InkStats s;
    int w = 0, h = 0, comp = 0;
    // stb_image_impl.cpp 定义了 STBI_NO_STDIO（core 不提供 stbi_load(path)），
    // 这里自己读字节再走 from_memory，语义与 stbi_load 相同。
    std::vector<unsigned char> bytes;
    {
        std::ifstream in(png, std::ios::binary);
        if (!in) return s;
        bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    if (bytes.empty()) return s;
    unsigned char* px = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &comp, 3);
    if (!px || w <= 0 || h <= 0) {
        if (px) stbi_image_free(px);
        return s;
    }
    s.loaded = true;
    s.width = w;
    s.height = h;
    long nonWhite = 0;
    int x0 = w, y0 = h, x1 = -1, y1 = -1;
    for (int y = 0; y < h; ++y) {
        const unsigned char* row = px + static_cast<size_t>(y) * static_cast<size_t>(w) * 3;
        for (int x = 0; x < w; ++x) {
            const unsigned char r = row[x * 3 + 0];
            const unsigned char g = row[x * 3 + 1];
            const unsigned char b = row[x * 3 + 2];
            if (r < 245 || g < 245 || b < 245) {
                ++nonWhite;
                if (x < x0) x0 = x;
                if (y < y0) y0 = y;
                if (x > x1) x1 = x;
                if (y > y1) y1 = y;
            }
        }
    }
    stbi_image_free(px);
    s.nonWhite = static_cast<double>(nonWhite) / (static_cast<double>(w) * static_cast<double>(h));
    s.bboxW = (x1 >= x0) ? static_cast<double>(x1 - x0 + 1) / w : 0.0;
    s.bboxH = (y1 >= y0) ? static_cast<double>(y1 - y0 + 1) / h : 0.0;
    return s;
}

// ---------------------------------------------------------------- 单次测量
Sample measureOne(const Config& cfg, const fs::path& exe, const fs::path& root,
                  const std::string& tag, const fs::path& book, int round) {
    Sample s;
    s.tag = tag;
    s.round = round;
    const fs::path caseDir = root / (tag + "-r" + std::to_string(round));
    std::error_code ec;
    fs::remove_all(caseDir, ec);
    const fs::path settings = caseDir / "settings";
    fs::create_directories(settings, ec);
    fs::create_directories(caseDir / "shots", ec);

    const double cpuBefore = systemCpuBusy();
    AppProcess app;
    if (!spawnApp(exe, settings, app)) {
        s.problem = "spawn-failed";
        return s;
    }
    const auto tAll = Clock::now();
    auto ms = [](Clock::time_point a, Clock::time_point b) {
        return std::chrono::duration<double, std::milli>(b - a).count();
    };
    bool booted = false;
    while (ms(tAll, Clock::now()) < 120000.0) {
        Status st = readStatus(settings);
        if (st.book || st.docH > 0.0 || fs::exists(settings / "sr_test_status_dump.txt", ec)) {
            booted = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (!booted) {
        s.problem = "app-did-not-answer-hooks";
        killApp(app);
        return s;
    }

    const auto tOpen = Clock::now();
    if (!writeFile(settings / "sr_test_open.txt", book.u8string() + "\n")) {
        s.problem = "open-hook-write-failed";
        killApp(app);
        return s;
    }
    bool opened = false;
    Status st;
    while (ms(tOpen, Clock::now()) < 180000.0) {
        st = readStatus(settings);
        if (st.book) {
            opened = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    s.openMs = ms(tOpen, Clock::now());
    if (!opened) {
        // 失败要能自证：把应用自己写的 crumb 尾巴带上，省得下次还要去翻临时目录。
        s.crumbsTail = fileTail(settings / "sr_test_crumbs.txt", 400);
        s.problem = "open-timeout";
        killApp(app);
        return s;
    }

    double prevDocH = -1.0;
    int stable = 0;
    while (ms(tOpen, Clock::now()) < 180000.0) {
        st = readStatus(settings);
        const bool same = st.docH > 0.0 && std::fabs(st.docH - prevDocH) < 0.01;
        stable = same ? stable + 1 : 0;
        prevDocH = st.docH;
        if (stable >= 2) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    s.readyMs = ms(tOpen, Clock::now());

    // 等待型失败的现场快照：进程死活、钩子请求文件是否被消费、目录里的落盘文件、同名进程数。
    // 「请求文件还在」= 钩子循环根本没跑（hang 嫌疑）；「请求没了但结果没来」= 钩子早退。
    auto collect_diag = [&]() {
        std::error_code dec;
        const bool requestPending = fs::exists(settings / "sr_test_reader_png.txt", dec);
        std::string exeName = exe.filename().u8string();
        std::ostringstream out;
        out << appState(app) << " same_name_procs=" << countProcessesByName(exeName)
            << " png_request_pending=" << (requestPending ? 1 : 0) << " "
            << dirDigest(settings) << " crumbs=[" << fileTail(settings / "sr_test_crumbs.txt", 300)
            << "]";
        return out.str();
    };

    // 落一张帧：钩子写 <settings 父目录>/shots/<name>，ok=1 且能解码才算落成。
    auto shoot = [&](const std::string& name, InkStats& out, std::string& why) {
        const fs::path result = settings / "sr_test_reader_png_result.txt";
        std::error_code sec;
        fs::remove(result, sec);
        writeFile(settings / "sr_test_reader_png.txt", name + "\n");
        FileWait fw;
        if (!waitFile(result, 60000, &fw)) {
            // 等到超时才报，且区分「真没来」与「来了但读不了」：前者是产品/钩子问题，
            // 后者多半是被占用的瞬时窗口，别再让一句话概括两种情形。
            why = fw.sawTransient ? "png-transient" : "png-timeout";
            s.diag = collect_diag();
            return false;
        }
        std::string txt;
        readFile(result, txt);
        if (txt.find("ok=1") == std::string::npos) {
            why = "png-result-not-ok:" + txt.substr(0, 200);
            s.diag = collect_diag();
            return false;
        }
        out = analyseShot(caseDir / "shots" / name);
        if (!out.loaded) {
            why = "png-unreadable";
            s.diag = collect_diag();
            return false;
        }
        return true;
    };

    const std::string shotName = "budget-" + tag + "-r" + std::to_string(round);
    InkStats ink;
    std::string shotWhy;
    const auto tPng = Clock::now();
    const bool gotFirst = shoot(shotName, ink, shotWhy);
    s.pngMs = ms(tPng, Clock::now());
    s.pngOk = gotFirst;
    if (!gotFirst) {
        s.problem = "first-frame-" + shotWhy;
    } else {
        s.pngWidth = ink.width;
        s.pngHeight = ink.height;
        s.nonWhite = ink.nonWhite;
        s.inkW = ink.bboxW;
        s.inkH = ink.bboxH;
        if (ink.bboxW < cfg.minInkWidth || ink.bboxH < cfg.minInkHeight)
            s.problem = "first-frame-ink-too-small";
        // 两段式白屏判据：只看一幅图会把「空封面占位章 / 扉页 / 半书名页」误判成缺陷
        // （真书库长跑里 8 条「白屏」有 6 条是这类合法稀疏页）。所以首帧不够墨时
        // **翻一屏再看**：
        //   翻页后有墨 → 首帧稀疏或首帧抖白（advisory，不判失败）
        //   翻页后仍零墨 → 真白屏（判失败）
        // 「翻页」本身必须被验证真的翻动了：分页模式下 scroll_by_impl 把 scroll_y 钳在
        // [0, doc_h - 视口]，首屏文档比视口矮时位移恒为 0，两帧会逐字节相同 —— 那样
        // 「白屏」和「根本没翻成」不可区分（SIMP-21 实测：真书对照书就这么被误判成
        // control-sample-broken）。这里改用 page_delta（与 PgDn 同一条链路）并轮询
        // spine / pgNo / scrollY 确认位移，最多翻两屏（连着两个空页也算通过）。
        if (ink.nonWhite < cfg.minNonWhite) {
            Status before = st;
            for (int i = 0; i < 50 && !before.valid; ++i) before = readStatus(settings);
            bool turned = false;
            double afterInk = -1.0;
            for (int attempt = 0; attempt < 2; ++attempt) {
                if (!writeFile(settings / "sr_test_page.txt", "1\n")) break;
                bool moved = false;
                Status cur;
                const auto tTurn = Clock::now();
                while (ms(tTurn, Clock::now()) < 15000.0) {
                    cur = readStatus(settings);
                    // 只认「读到了状态」的样本：读失败时字段全是占位符，会伪装成状态变化
                    // （第一版就这么把「根本翻不动」判成了「翻过了」）。
                    if (cur.valid && (cur.spine != before.spine || cur.pageNo != before.pageNo ||
                                      std::fabs(cur.scrollY - before.scrollY) > 1.0)) {
                        moved = true;
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
                if (!moved) break;   // 翻不动：不再重试，下面按「翻页失败」定性
                turned = true;
                if (!s.turnNote.empty()) s.turnNote += " ; ";
                s.turnNote += "spine " + before.spine + "->" + cur.spine + " pg" +
                              before.pageNo + "->" + cur.pageNo;
                before = cur;
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
                InkStats after;
                std::string afterWhy;
                const std::string afterName =
                    shotName + "-after" + std::to_string(attempt + 1);
                if (!shoot(afterName, after, afterWhy)) {
                    // 页面确实翻过去了，只是翻页后那张图没落到我们手上 —— 与「首帧就白」
                    // 是两件事，必须分开报（否则会被读成「产品白屏」）。
                    s.problem = "after-turn-png-missing";
                    s.missingDetail = afterWhy;
                    break;
                }
                afterInk = after.nonWhite;
                if (afterInk > 0.0) break;
            }
            s.afterNonWhite = afterInk;
            if (s.problem.empty() || s.problem == "first-frame-ink-too-small") {
                if (!turned) {
                    s.problem = "first-frame-blank-no-page-turn";
                } else if (afterInk < 0.0) {
                    // 翻页成功、却没有翻页后那张图：这是「探针没拿到证据」，不是「产品白屏」。
                    if (s.missingDetail.empty()) s.missingDetail = "shot-missing";
                    s.problem = "after-turn-png-missing";
                } else if (afterInk <= 0.0) {
                    s.problem = "first-frame-blank-after-turn";
                } else if (ink.nonWhite <= 0.0) {
                    s.problem.clear();
                    s.transientWhite = true;   // 首帧整帧白、翻页后有墨 = 首帧抖白
                } else {
                    s.problem.clear();
                    s.sparseFrame = true;      // 首帧稀疏（扉页）但非全白
                }
            }
        }
    }
    s.cpuBusy = systemCpuBusy();
    if (s.cpuBusy < 0.0) s.cpuBusy = cpuBefore;
    killApp(app);
    s.ok = s.problem.empty();
    return s;
}

double median(std::vector<double> v) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    return (n % 2) ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

}  // namespace

int main(int argc, char** argv) {
    std::string configPath = envOr("SR_OPEN_BUDGET_CONFIG", SR_OPEN_BUDGET_CONFIG);
    int roundsOverride = 0;
    std::string csvPath;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--config" && i + 1 < argc) configPath = argv[++i];
        else if (a == "--rounds" && i + 1 < argc) roundsOverride = std::atoi(argv[++i]);
        else if (a == "--csv" && i + 1 < argc) csvPath = argv[++i];
    }
    if (configPath.empty()) {
        std::printf("OPEN-BUDGET | verdict=SKIP | reason=no-config\n");
        return 2;
    }
    std::string text;
    if (!readFile(fs::path(configPath), text)) {
        std::printf("OPEN-BUDGET | verdict=SKIP | reason=config-unreadable | file=%s\n",
                    configPath.c_str());
        return 2;
    }
    Json root;
    JsonReader reader(text);
    if (!reader.parse(root) || root.kind != Json::Object) {
        std::printf("OPEN-BUDGET | verdict=FAIL | reason=config-bad-json | file=%s\n",
                    configPath.c_str());
        return 1;
    }

    Config cfg;
    if (const Json* v = root.find("rounds")) cfg.rounds = static_cast<int>(v->number_or(3));
    if (const Json* v = root.find("budget_ms")) cfg.budgetMs = v->number_or(2000.0);
    if (const Json* v = root.find("contended_cpu_percent"))
        cfg.contendedCpu = v->number_or(60.0);
    if (const Json* v = root.find("min_nonwhite_fraction"))
        cfg.minNonWhite = v->number_or(0.01);
    if (const Json* v = root.find("min_ink_width_fraction"))
        cfg.minInkWidth = v->number_or(0.5);
    if (const Json* v = root.find("min_ink_height_fraction"))
        cfg.minInkHeight = v->number_or(0.3);
    if (const Json* v = root.find("control")) cfg.control = v->string_or("");
    if (const Json* v = root.find("fixtures")) cfg.fixtures = v->string_or("");
    if (roundsOverride > 0) cfg.rounds = roundsOverride;
    if (const Json* v = root.find("targets"); v && v->kind == Json::Array) {
        for (const Json& item : v->arr) {
            Target t;
            if (const Json* n = item.find("name")) t.name = n->string_or("");
            if (const Json* f = item.find("file")) t.file = f->string_or("");
            if (const Json* m = item.find("max_open_ratio")) t.maxOpenRatio = m->number_or(2.0);
            if (const Json* m = item.find("max_ready_ratio")) t.maxReadyRatio = m->number_or(2.0);
            if (!t.name.empty() && !t.file.empty()) cfg.targets.push_back(std::move(t));
        }
    }
    if (cfg.targets.empty()) {
        std::printf("OPEN-BUDGET | verdict=SKIP | reason=no-targets\n");
        return 2;
    }

    // 二进制：环境变量优先，其次配置里的 app 字段。
    std::string appPath = envOr("SR_OPEN_BUDGET_APP", cfg.app);
    if (appPath.empty() && argc > 0) {
        const fs::path self = fs::absolute(fs::path(argv[0])).parent_path();
        for (const char* cand : { "app_wx.exe", "appwx_openbudget.exe" }) {
            if (fs::exists(self / cand)) {
                appPath = (self / cand).u8string();
                break;
            }
        }
    }
    if (appPath.empty() || !fs::exists(fs::path(appPath))) {
        std::printf("OPEN-BUDGET | verdict=SKIP | reason=app-missing | app=%s\n",
                    appPath.empty() ? "(unset)" : appPath.c_str());
        return 2;
    }

    // 路径风格闸门：应用只认 Windows 盘符路径。MSYS 风格的 /c/Users/... 会被它当成相对
    // 路径，最终写到 C:\c\... —— 也就是工作区之外（队规 SIMP-31）。在 spawn / 开书之前
    // 把这一关卡死，比事后去查「文件凭空出现在 C 盘根」便宜得多。
    auto msys_like = [](const std::string& p) {
        return p.size() >= 3 && p[0] == '/' &&
               std::isalpha(static_cast<unsigned char>(p[1])) && (p[2] == '/' || p[2] == '\\');
    };
    auto is_abs = [](const std::string& p) {
#if defined(_WIN32)
        return p.size() >= 3 && std::isalpha(static_cast<unsigned char>(p[0])) && p[1] == ':' &&
               (p[2] == '/' || p[2] == '\\');
#else
        return !p.empty() && p[0] == '/';
#endif
    };
    auto path_guard = [&](const char* field, const std::string& value) {
        if (!msys_like(value)) return true;
        std::printf(
            "OPEN-BUDGET | verdict=FAIL | reason=msys-style-path | field=%s | value=%s | "
            "hint=用 cygpath -w 转成 C:\\... 形式\n",
            field, value.c_str());
        return false;
    };
    const std::string fixturesRaw = envOr("SR_OPEN_BUDGET_FIXTURES", cfg.fixtures);
    const std::string controlRaw = cfg.control;
    if (!path_guard("app", appPath) || !path_guard("fixtures", fixturesRaw) ||
        !path_guard("control", controlRaw))
        return 1;

    const fs::path fixtures = fs::absolute(fs::path(fixturesRaw));
    // 对照书按 fixtures 目录解析（缺省用配置里的相对名），不再依赖 data/ 语料目录：
    // 守护用例必须能在任何一棵 checkout / worktree 里真跑。
    const fs::path control = fs::path(controlRaw).is_absolute()
                                 ? fs::path(controlRaw)
                                 : (fixtures / controlRaw);
    const fs::path appAbs = fs::absolute(fs::path(appPath));
    for (const auto* pair : { &control, &fixtures, &appAbs }) {
        if (is_abs(pair->u8string())) continue;
        std::printf("OPEN-BUDGET | verdict=FAIL | reason=msys-style-path | value=%s\n",
                    pair->u8string().c_str());
        return 1;
    }
    // 夹具缺失不再 SKIP：ctest 的 open_budget_fixtures 步骤负责现生成，缺了就是真红。
    if (!fs::exists(control)) {
        std::printf(
            "OPEN-BUDGET | verdict=FAIL | reason=control-missing | path=%s | hint=python "
            "tests/perf/gen_extremes.py --out %s\n",
            control.u8string().c_str(), fixtures.u8string().c_str());
        return 1;
    }
    std::vector<std::pair<Target, fs::path>> runnable;
    for (const Target& t : cfg.targets) {
        const fs::path p = fixtures / t.file;
        if (!fs::exists(p)) {
            std::printf("OPEN-BUDGET | note=target-fixture-missing | target=%s | file=%s\n",
                        t.name.c_str(), p.u8string().c_str());
            continue;
        }
        runnable.emplace_back(t, p);
    }
    if (runnable.empty()) {
        std::printf(
            "OPEN-BUDGET | verdict=FAIL | reason=no-fixtures | dir=%s | hint=python "
            "tests/perf/gen_extremes.py --out %s\n",
            fixtures.u8string().c_str(), fixtures.u8string().c_str());
        return 1;
    }

    // 工作目录默认按 PID 分家：两个实例（例如集成线 ctest 与某人的手工跑）用同一个缺省目录时
    // 会互相 remove_all 掉对方的 case、抢同一个 shots 路径，症状正是「翻页后那张图没落上来」。
    // 实测：2026-12-21 02:15 机器上同时有两个 open_budget_ratio 在跑。
    const fs::path workRoot = fs::path(envOr(
        "SR_OPEN_BUDGET_OUT",
        (fs::temp_directory_path() / "SimpleReader-out" /
         ("open-budget-" + std::to_string(static_cast<unsigned long>(currentProcessId()))))
            .u8string()));
    std::error_code ec;
    fs::create_directories(workRoot, ec);
    // 并发探针自报：>1 说明另一个实例在同时 spawn/kill 同名 app_wx，本轮数值与钩子通道都不可信。
    const int selfInstances = countProcessesByName(fs::path(argv[0]).filename().u8string());
    if (selfInstances > 1) {
        std::printf("OPEN-BUDGET | ADVISORY-CONCURRENT-PROBE | same_name_procs=%d | "
                    "另一个实例在同时驱动同名 app_wx，结果不可全信\n", selfInstances);
        std::fflush(stdout);
    }

    std::vector<Sample> all;
    std::vector<double> ctlOpen, ctlReady;
    auto print_sample = [](const Sample& s) {
        std::printf("OPEN-BUDGET | round=%d | tag=%s | open=%.1f ready=%.1f png=%.1f "
                    "nonwhite=%.4f ink=%.2fx%.2f | after=%.4f | turn=%s | %s%s%s\n",
                    s.round, s.tag.c_str(), s.openMs, s.readyMs, s.pngMs, s.nonWhite, s.inkW,
                    s.inkH, s.afterNonWhite, s.turnNote.empty() ? "-" : s.turnNote.c_str(),
                    s.ok ? "ok" : s.problem.c_str(),
                    s.sparseFrame ? " (sparse-frame)" : "",
                    s.transientWhite ? " (transient-white)" : "");
        if (!s.crumbsTail.empty())
            std::printf("OPEN-BUDGET | trace | round=%d | tag=%s | %s\n", s.round,
                        s.tag.c_str(), s.crumbsTail.c_str());
        if (!s.missingDetail.empty())
            std::printf("OPEN-BUDGET | detail | round=%d | tag=%s | why=%s\n", s.round,
                        s.tag.c_str(), s.missingDetail.c_str());
        if (!s.diag.empty())
            std::printf("OPEN-BUDGET | diag | round=%d | tag=%s | %s\n", s.round,
                        s.tag.c_str(), s.diag.c_str());
        std::fflush(stdout);   // 探针被强杀时不能丢已得出的行（队规：诊断输出逐行 flush）
    };
    std::printf("OPEN-BUDGET | app=%s | control=%s | rounds=%d | fixtures=%s\n",
                appAbs.u8string().c_str(), control.u8string().c_str(), cfg.rounds,
                fixtures.u8string().c_str());
    for (int round = 1; round <= cfg.rounds; ++round) {
        Sample ctl = measureOne(cfg, appAbs, workRoot, "control", control, round);
        print_sample(ctl);
        all.push_back(ctl);
        if (!ctl.ok) {
            std::printf("OPEN-BUDGET | verdict=FAIL | reason=control-sample-broken | detail=%s"
                        " | trace=%s\n",
                        ctl.problem.c_str(),
                        ctl.crumbsTail.empty() ? "-" : ctl.crumbsTail.c_str());
            return 1;
        }
        ctlOpen.push_back(ctl.openMs);
        ctlReady.push_back(ctl.readyMs);
        for (auto& [target, path] : runnable) {
            Sample s = measureOne(cfg, appAbs, workRoot, target.name, path, round);
            print_sample(s);
            all.push_back(s);
        }
    }

    if (!csvPath.empty()) {
        std::ofstream csv(csvPath, std::ios::binary | std::ios::trunc);
        if (csv) {
            csv << "round,tag,open_ms,ready_ms,png_ms,nonwhite,ink_w,ink_h,after_nonwhite,"
                   "png_w,png_h,cpu_busy,ok,problem,turn,detail,diag\n";
            for (const Sample& s : all) {
                csv << s.round << "," << s.tag << "," << s.openMs << "," << s.readyMs << ","
                    << s.pngMs << "," << s.nonWhite << "," << s.inkW << "," << s.inkH << ","
                    << s.afterNonWhite << "," << s.pngWidth << "," << s.pngHeight << ","
                    << s.cpuBusy << "," << (s.ok ? 1 : 0) << "," << s.problem << ","
                    << s.turnNote << "," << s.missingDetail << "," << s.diag << "\n";
            }
        }
    }

    int failures = 0;
    const double ctlOpenMed = median(ctlOpen);
    const double ctlReadyMed = median(ctlReady);
    std::printf("OPEN-BUDGET | control-median | open=%.1f ms | ready=%.1f ms\n", ctlOpenMed,
                ctlReadyMed);
    double busyMax = 0.0;
    for (const Sample& s : all)
        if (s.cpuBusy > busyMax) busyMax = s.cpuBusy;
    if (busyMax > cfg.contendedCpu) {
        std::printf("OPEN-BUDGET | ADVISORY-CONTENDED | cpu_busy=%.0f%% > %.0f%% | "
                    "绝对值不可比，判据只看比值\n",
                    busyMax, cfg.contendedCpu);
    }

    for (auto& [target, path] : runnable) {
        std::vector<double> openRatio, readyRatio, pngMs;
        bool broken = false;
        std::string brokenWhy;
        for (const Sample& s : all) {
            if (s.tag != target.name) continue;
            if (!s.ok) {
                broken = true;
                brokenWhy = s.problem;
                break;
            }
            pngMs.push_back(s.pngMs);
        }
        for (int round = 1; round <= cfg.rounds; ++round) {
            double ctlO = 0.0, ctlR = 0.0, tgtO = 0.0, tgtR = 0.0;
            bool have = true;
            for (const Sample& s : all) {
                if (s.round != round) continue;
                if (s.tag == "control") {
                    ctlO = s.openMs;
                    ctlR = s.readyMs;
                } else if (s.tag == target.name) {
                    tgtO = s.openMs;
                    tgtR = s.readyMs;
                }
            }
            if (ctlO <= 0.0 || ctlR <= 0.0 || tgtO <= 0.0 || tgtR <= 0.0) have = false;
            if (have) {
                openRatio.push_back(tgtO / ctlO);
                readyRatio.push_back(tgtR / ctlR);
            }
        }
        if (broken) {
            std::printf("OPEN-BUDGET | VERDICT=FAIL | target=%s | reason=first-frame-check | "
                        "detail=%s\n",
                        target.name.c_str(), brokenWhy.c_str());
            ++failures;
            continue;
        }
        const double rOpen = median(openRatio);
        const double rReady = median(readyRatio);
        const bool badOpen = rOpen > target.maxOpenRatio;
        const bool badReady = rReady > target.maxReadyRatio;
        std::printf("OPEN-BUDGET | target=%s | ratio_open=%.2f (max %.2f) | ratio_ready=%.2f "
                    "(max %.2f) | png_median=%.1f ms | %s\n",
                    target.name.c_str(), rOpen, target.maxOpenRatio, rReady,
                    target.maxReadyRatio, median(pngMs), (badOpen || badReady) ? "FAIL" : "PASS");
        if (badOpen || badReady) ++failures;
    }

    int sparse = 0, transient = 0;
    for (const Sample& s : all) {
        if (s.sparseFrame) ++sparse;
        if (s.transientWhite) ++transient;
    }
    if (sparse || transient) {
        std::printf("OPEN-BUDGET | ADVISORY-FRAME-CONTENT | sparse=%d transient_white=%d | two-stage blank rule passed (ink after page turn), not a failure\n",
                    sparse, transient);
    }
    const double readyVsBudget = ctlReadyMed / cfg.budgetMs;
    std::printf("OPEN-BUDGET | budget-context | control_ready=%.0f ms = %.2fx of %.0f ms "
                "budget（对照书自己也超即说明是环境，不是极端输入）\n",
                ctlReadyMed, readyVsBudget, cfg.budgetMs);
    std::printf("OPEN-BUDGET | verdict=%s | failures=%d\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
