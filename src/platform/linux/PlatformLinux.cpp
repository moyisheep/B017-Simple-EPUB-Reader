// ============================================================
// PlatformLinux.cpp —— Platform 层 Linux 实现（骨架）
// 一期以 POSIX + wx 事件源为主；标注 TODO 的接口在壳层 wx 化批次接入。
// ============================================================
#if !defined(_WIN32)

#include "../Platform.h"

#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <thread>
#include <chrono>
#include <atomic>
#include <mutex>
#include <vector>
#include <iconv.h>
#include <langinfo.h>

namespace fs = std::filesystem;

namespace plat {

std::string documents_dir()
{
    // XDG: $XDG_DOCUMENTS_DIR > ~/Documents（先不加 libxdg 依赖）
    if (const char* xdg = std::getenv("XDG_DOCUMENTS_DIR"); xdg && *xdg)
        return std::string(xdg) + "/";
    if (const char* home = std::getenv("HOME"); home && *home)
        return std::string(home) + "/Documents/";
    return {};
}

std::string temp_dir()
{
    if (const char* t = std::getenv("TMPDIR"); t && *t)
        return std::string(t) + "/";
    return "/tmp/";
}

std::string exe_dir()
{
    std::error_code ec;
    auto p = fs::read_symlink("/proc/self/exe", ec);
    if (ec) return {};
    // POSIX 窄字符原生编码即 UTF-8：直接取 string()，避免 C++20 char8_t 转换问题
    return p.parent_path().string() + "/";
}

int dpi_for_system()
{
    // 一期：GTK 设置 Xft.dpi 由壳层注入；此处读环境变量兜底（未设置 = 96）
    if (const char* s = std::getenv("SIMPLEADER_DPI"); s && *s)
        return std::atoi(s);
    return 96;
}

int dpi_for_window(void* /*native_window*/) { return dpi_for_system(); }

// ---------- 精确定时器：std::thread 实现（线程生命周期由句柄管理） ----------
namespace {
struct TimerCtx
{
    TimerCallback cb;
    void*         ctx;
    int           interval_ms;
    bool          periodic;
    std::atomic<bool> stop{ false };
    std::thread       th;
};

void timer_loop(TimerCtx* t)
{
    const auto iv = std::chrono::milliseconds(t->interval_ms);
    do {
        std::this_thread::sleep_for(iv);
        if (t->stop.load(std::memory_order_acquire)) break;
        if (t->cb) t->cb(t->ctx);
    } while (t->periodic);
    // 一次性定时器线程退出后，ctx 由 stop_precise_timer 回收（当前 Linux 侧无
    // oneshot 调用方；接入时需补自释放/引用计数，避免回调后悬挂句柄）。
}
} // namespace

uintptr_t start_precise_timer(int interval_ms, bool periodic, TimerCallback cb, void* ctx)
{
    auto* t     = new TimerCtx{ cb, ctx, interval_ms, periodic };
    t->th       = std::thread(timer_loop, t);
    return reinterpret_cast<uintptr_t>(t);
}

void stop_precise_timer(uintptr_t id)
{
    if (!id) return;
    auto* t = reinterpret_cast<TimerCtx*>(id);
    t->stop.store(true, std::memory_order_release);
    if (t->th.joinable()) t->th.join();
    delete t;
}

// TODO(壳层 wx 化批次)：post_to_ui 经 wxQueueEvent/wxEVT 平台事件源派发；
// 一期 Linux 渲染线程通知由 VirtualDoc 的条件变量轮询链路兜底（功能不受阻）。
void post_to_ui(void* /*native_window*/, std::uint32_t /*msg*/, std::uintptr_t, std::uintptr_t)
{
}

// ---------- 代码页降级解码（batch14，Book/TextUtil.h 的 ACP 回退收敛至此） ----------
namespace {

// 逐字节 Latin-1 兜底（0x00-0xFF → U+0000-U+00FF）：永不失败、字节可逆
std::string latin1_to_utf8(const char* data, size_t len)
{
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        const unsigned char c = static_cast<unsigned char>(data[i]);
        if (c < 0x80) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back(static_cast<char>(0xC0 | (c >> 6)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        }
    }
    return out;
}

// iconv 整段转换：成功（输入全部消费）返回 true；EILSEQ/EINVAL/open 失败返回 false
bool iconv_convert(const char* from_codeset, const char* data, size_t len, std::string& out)
{
    // glibc：iconv 参数是 char**；POSIX 声明为 const char** —— 以 void* 中转消差异
    iconv_t cd = iconv_open("UTF-8", from_codeset);
    if (cd == (iconv_t)-1) return false;

    char* in_buf = const_cast<char*>(data);
    size_t in_left = len;
    // 输出最坏膨胀：1 字节（Latin-1 0x80-0xFF / CP1252 € 等）→ 3 字节，取 4 倍留余
    std::string buf;
    buf.resize(len * 4 + 16);
    char* out_buf = buf.data();
    size_t out_left = buf.size();

    const size_t rc = iconv(cd, &in_buf, &in_left, &out_buf, &out_left);
    iconv_close(cd);
    if (rc == static_cast<size_t>(-1) || in_left != 0) return false;

    out.append(buf.data(), buf.size() - out_left);
    return true;
}

// Windows 代码页 ID → glibc iconv 名（按命中顺序；glibc 均为标准 gconv 模块）
const char* const* iconv_names_for(int codepage)
{
    static const char* const cp936[]  = { "GBK", "CP936", "GB18030", nullptr };
    static const char* const cp950[]  = { "BIG5", "CP950", nullptr };
    static const char* const cp932[]  = { "SHIFT_JIS", "CP932", "SJIS", nullptr };
    static const char* const cp949[]  = { "EUC-KR", "CP949", nullptr };
    static const char* const cp1251[] = { "CP1251", "WINDOWS-1251", nullptr };
    static const char* const cp1252[] = { "CP1252", "WINDOWS-1252", nullptr };
    static const char* const cp54936[] = { "GB18030", nullptr };
    switch (codepage) {
    case 936:   return cp936;    // GBK（简体中文 ANSI）
    case 950:   return cp950;    // Big5（繁体中文 ANSI）
    case 932:   return cp932;    // Shift-JIS（日文 ANSI）
    case 949:   return cp949;    // EUC-KR（韩文 ANSI）
    case 1251:  return cp1251;   // 西里尔
    case 1252:  return cp1252;   // 西欧（Windows Latin-1 超集）
    case 54936: return cp54936;  // GB18030
    default:    return nullptr;  // 0=ACP 走专用路径；65001=UTF-8 透传；未知=原样透传
    }
}

} // namespace

std::string acp_to_utf8(const char* data, size_t len)
{
    if (!data || len == 0) return {};
    // Linux 无 ACP 概念：等价物 = locale 字符集（nl_langinfo(CODESET)，随环境变化）。
    // C/POSIX locale 下为 ASCII，高位字节转不动 → Latin-1 兜底；与 Windows 非 CJK
    // 区域 ACP 回退产生乱码的行为同级（见 batch14 报告「语义对齐」节）。
    const char* cs = nl_langinfo(CODESET);
    std::string out;
    if (cs && *cs && iconv_convert(cs, data, len, out)) return out;
    return latin1_to_utf8(data, len);
}

std::string codepage_to_utf8(int codepage, const char* data, size_t len)
{
    if (!data || len == 0) return {};
    if (codepage == 65001) return std::string(data, len);   // UTF-8：原样透传
    if (codepage == 0)     return acp_to_utf8(data, len);   // 0 = CP_ACP
    if (const char* const* names = iconv_names_for(codepage)) {
        std::string out;
        for (int i = 0; names[i]; ++i)
            if (iconv_convert(names[i], data, len, out)) return out;
    }
    // 未知代码页/转码失败：原字节透传（调用方按「转不动 = 原样」处理）
    return std::string(data, len);
}

// ---------- 文件系统 / 句柄边界（POSIX 窄字符即 UTF-8，字节透传） ----------
std::filesystem::path fs_path_from_utf8(const std::string& utf8)
{
    return fs::path(utf8);
}

FILE* fopen_utf8(const std::string& path, const char* mode)
{
    return std::fopen(path.c_str(), mode);
}

int fseek64(FILE* f, long long offset, int origin)
{
    static_assert(sizeof(long) >= 8, "fseek64 需要 LP64 平台");
    return std::fseek(f, static_cast<long>(offset), origin);
}

long long ftell64(FILE* f)
{
    static_assert(sizeof(long) >= 8, "ftell64 需要 LP64 平台");
    return std::ftell(f);
}

// ---------- 环境变量 ----------
std::string get_env(const char* name)
{
    if (!name || !*name) return {};
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string();
}

void set_env(const char* name, const char* value)
{
    if (!name || !*name) return;
    if (!value || !*value) unsetenv(name);
    else setenv(name, value, 1);
}

// ---------- 配置目录 ----------
std::string config_dir()
{
    if (const char* p = std::getenv("SR_SETTINGS_DIR"); p && *p) {
        std::string d = p;
        while (!d.empty() && (d.back() == '/' || d.back() == '\\')) d.pop_back();
        return d + "/";
    }
    if (const char* x = std::getenv("XDG_CONFIG_HOME"); x && *x)
        return std::string(x) + "/SimpleReader/";
    if (const char* h = std::getenv("HOME"); h && *h)
        return std::string(h) + "/.config/SimpleReader/";
    return "SimpleReader/";
}

// ---------- 调试输出 ----------
void debug_output(const char* msg)
{
    if (msg) std::fprintf(stderr, "%s\n", msg);
}

// ---------- 系统 UI 语言是否中文（locale 环境链） ----------
bool system_lang_is_zh()
{
    const char* loc = std::getenv("LC_ALL");
    if (!loc || !*loc) loc = std::getenv("LC_MESSAGES");
    if (!loc || !*loc) loc = std::getenv("LANG");
    return loc && loc[0] &&
           ((loc[0] == 'z' || loc[0] == 'Z') && (loc[1] == 'h' || loc[1] == 'H'));
}

// ---------- 线程安全 localtime ----------
std::tm* localtime_port(const std::time_t* t, std::tm* out)
{
    if (!t || !out) return nullptr;
    return localtime_r(t, out) == out ? out : nullptr;
}

// ---------- 旧 INI 迁移：Linux 无 legacy INI 场景 ----------
bool read_legacy_ini(const std::string&, LegacyIni& out)
{
    out = LegacyIni{};
    return false;
}

} // namespace plat

#endif // !_WIN32
