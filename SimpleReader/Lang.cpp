// ============================================================================
// Lang.cpp —— SimpleReader 多语言（i18n）框架实现
// ============================================================================
// 语言包格式（lang\*.lang，UTF-8 无 BOM）：
//   key|value    每行一条；行内第一个 '|' 为分隔符，value 中可继续出现 '|'
//   #...         以 '#' 开头的行是注释
//   key 去两端空白；value 原样保留（仅去行尾 \r），可以为空
//
// 线程安全：
//   - init() 用 std::call_once 保证语言包在进程内只解析一次；
//   - 加载完成后映射表只读，tr/tr_or 无锁读取；
//   - 未命中的 key 会转成 UTF-16 写入缓存（互斥锁保护），
//     因此返回的 const wchar_t* 在进程生命周期内始终有效。
//
// 合规说明：/sdl 下禁止 getenv，本文件改用 GetEnvironmentVariableA；
//           无第三方依赖，C++20。
// ============================================================================

#include "Lang.h"

// batch15：windows.h（批13 失败清单 SimpleReader 层项）→ platform 层等价物。
// Windows 分支保持 Win32 API 原样（语义零变化）；POSIX 分支用 plat:: 与
// 标准库实现同语义替身（明细见各函数内注释）。
#ifdef _WIN32
#include <windows.h>
#else
#include "../platform/Platform.h"
#include <cstdlib>
#include <cstring>
#endif

#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace lang {
namespace {

// ---------- 内部状态 ----------

// 主映射表：key(narrow, UTF-8) -> value(wide)。init 之后只读。
std::unordered_map<std::string, std::wstring> g_table;

// 未命中 key 的缓存：key(narrow) -> key 的 UTF-16 形式。
// 仅用于 tr 未命中时返回“key 本身”，并保证返回指针长期有效。
std::unordered_map<std::string, std::wstring> g_miss;
std::mutex g_miss_mutex;   // 仅保护 g_miss

std::once_flag g_init_once;   // 保证语言包只加载一次

// reload() 保留区：旧表的字符串指针必须继续有效（tr/tr_or 返回裸指针），
// 因此旧表整体移动到这里而不销毁。
std::vector<std::unordered_map<std::string, std::wstring>> g_retired_tables;
std::mutex g_reload_mutex;

// 用户偏好语言（INI）：空 = 自动；"zh-CN"/"en-US" 强制
static std::string g_pref_lang;
} // namespace（匿名结束，以下为对外接口）

void set_preferred(const char* code) { g_pref_lang = code ? code : ""; }

namespace {

// ---------- 工具：UTF-8 -> UTF-16 ----------

std::wstring utf8_to_utf16(const std::string& utf8)
{
    if (utf8.empty()) return std::wstring();

    constexpr size_t kMaxBytes = 1u << 20;   // 单条文案上限 1 MiB，防御异常数据
    if (utf8.size() > kMaxBytes) return std::wstring();

#ifdef _WIN32
    const int bytes = static_cast<int>(utf8.size());

    // 严格模式：出现非法 UTF-8 序列直接判失败
    int need = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                   utf8.data(), bytes, nullptr, 0);
    if (need <= 0)
    {
        // 宽松模式：容错个别编辑器写入的坏字节（非法序列替换为 U+FFFD）
        need = MultiByteToWideChar(CP_UTF8, 0,
                                   utf8.data(), bytes, nullptr, 0);
        if (need <= 0) return std::wstring();
    }

    std::wstring out(static_cast<size_t>(need), L'\0');
    const int done = MultiByteToWideChar(CP_UTF8, 0,
                                         utf8.data(), bytes, out.data(), need);
    if (done <= 0) return std::wstring();
    out.resize(static_cast<size_t>(done));
    return out;
#else
    // POSIX（wchar_t=32 位，wstring 为 UTF-32 码位域）：
    // 严格模式对齐 MultiByteToWideChar(MB_ERR_INVALID_CHARS)——越长编码、
    // 截断、代理区编码值、>U+10FFFF 任一即整体失败（返回空串）；
    // 宽松模式对齐 flag=0——非法序列逐字节替换 U+FFFD 继续。
    // Windows 分支经 plat::utf8_to_utf16（test_utf 验证过的同语义实现）亦可，
    // 但其产出 UTF-16 码元还需二次解码为码位，这里直接一次解码到 wchar_t。
    auto decode = [&utf8](bool lenient) -> std::wstring {
        const unsigned char* p = reinterpret_cast<const unsigned char*>(utf8.data());
        const size_t n = utf8.size();
        std::wstring out;
        out.reserve(n);
        size_t i = 0;
        while (i < n)
        {
            const unsigned char c = p[i];
            size_t need = 0;
            unsigned cp = 0;
            if (c < 0x80)                { need = 1; cp = c; }
            else if ((c & 0xE0) == 0xC0) { need = 2; cp = c & 0x1Fu; }
            else if ((c & 0xF0) == 0xE0) { need = 3; cp = c & 0x0Fu; }
            else if ((c & 0xF8) == 0xF0) { need = 4; cp = c & 0x07u; }
            else
            {
                if (!lenient) return std::wstring();
                out += static_cast<wchar_t>(0xFFFD); ++i; continue;
            }
            if (i + need > n)
            {
                if (!lenient) return std::wstring();
                out += static_cast<wchar_t>(0xFFFD); ++i; continue;
            }
            bool ok = true;
            for (size_t k = 1; k < need; ++k)
            {
                if ((p[i + k] & 0xC0) != 0x80) { ok = false; break; }
                cp = (cp << 6) | (p[i + k] & 0x3Fu);
            }
            const bool overlong = (need == 2 && cp < 0x80u)
                               || (need == 3 && cp < 0x800u)
                               || (need == 4 && cp < 0x10000u);
            if (!ok || overlong || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu))
            {
                if (!lenient) return std::wstring();
                out += static_cast<wchar_t>(0xFFFD); ++i; continue;
            }
            out += static_cast<wchar_t>(cp);
            i += need;
        }
        return out;
    };
    std::wstring strict = decode(false);
    if (!strict.empty() || utf8.empty()) return strict;   // 严格成功（或空输入）即用
    return decode(true);                                   // 否则宽松兜底
#endif
}

// ---------- 工具：取 exe 所在目录（不含文件名，不含结尾斜杠） ----------

std::wstring exe_dir()
{
#ifdef _WIN32
    // /sdl 合规：栈上缓冲区改为堆缓冲并显式检查返回长度，避免截断/溢出
    std::vector<wchar_t> buf(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(),
                                       static_cast<DWORD>(buf.size()));
    if (n == 0 || static_cast<size_t>(n) >= buf.size()) return std::wstring(L".");
    std::wstring full(buf.data(), n);

    const size_t pos = full.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return std::wstring(L".");
    return full.substr(0, pos);
#else
    // POSIX：plat::exe_dir() 已返回 exe 所在目录（UTF-8 窄串，POSIX 窄编码即
    // UTF-8，见 batch14；实现为 /proc/self/exe 的 parent_path + 尾分隔符）。
    // 语言包路径统一用宽串域：剥掉尾分隔符后转 UTF-32 码位（与本 TU
    // utf8_to_utf16 的 POSIX 解码同源）。
    std::string dir = plat::exe_dir();
    while (!dir.empty() && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();
    if (dir.empty()) return std::wstring(L".");
    return utf8_to_utf16(dir);
#endif
}

// ---------- 工具：决定语言包名 ----------

// 返回 L"zh-CN" 或 L"en-US"。
// 规则：环境变量 SIMPLEADER_LANG 优先（值以 zh 开头 -> zh-CN，否则 -> en-US）；
//       未设置时按 GetSystemDefaultUILanguage()：主语言为中文 -> zh-CN。
std::wstring pick_language()
{
    // INI 偏好优先（不受是否设置环境变量影响）
    if (g_pref_lang == "zh-CN") return std::wstring(L"zh-CN");
    if (g_pref_lang == "en-US") return std::wstring(L"en-US");

#ifdef _WIN32
    char env[32] = { 0 };
    // /sdl 合规：不用 getenv；返回值含义：
    //   0              未设置或值为空
    //   < sizeof(env)  已读入，含结尾 NUL
    //   >= sizeof(env) 缓冲区不够（异常取值），放弃并回退到系统语言
    const DWORD n = GetEnvironmentVariableA("SIMPLEADER_LANG", env,
                                            static_cast<DWORD>(sizeof(env)));
    if (n > 0 && n < sizeof(env))
    {
        const bool zh = (n >= 2)
            && (env[0] == 'z' || env[0] == 'Z')
            && (env[1] == 'h' || env[1] == 'H');
        return zh ? std::wstring(L"zh-CN") : std::wstring(L"en-US");
    }

    const LANGID ui_lang = GetSystemDefaultUILanguage();
    const LANGID primary = static_cast<LANGID>(ui_lang & 0x03FF);   // 主语言 ID
    const bool zh = (primary == 0x0004);                           // 0x0004 = LANG_CHINESE
    return zh ? std::wstring(L"zh-CN") : std::wstring(L"en-US");
#else
    // POSIX：std::getenv 对齐 GetEnvironmentVariableA 的「未设置/空 = 0」；
    // 超长值（>=32）同样视为异常取值，回退系统语言判定。
    const char* env = std::getenv("SIMPLEADER_LANG");
    const size_t n = env ? std::strlen(env) : 0;
    if (n > 0 && n < 32)
    {
        const bool zh = (n >= 2)
            && (env[0] == 'z' || env[0] == 'Z')
            && (env[1] == 'h' || env[1] == 'H');
        return zh ? std::wstring(L"zh-CN") : std::wstring(L"en-US");
    }

    // Linux 无系统 UI 语言 API：取 locale 环境链（LC_ALL → LC_MESSAGES → LANG）
    // 的语言子标记判定（zh* → 中文；C/POSIX/unset → 非中文）。与
    // GetSystemDefaultUILanguage 的「系统主语言为中文 → zh-CN」语义同级。
    const char* loc = std::getenv("LC_ALL");
    if (!loc || !*loc) loc = std::getenv("LC_MESSAGES");
    if (!loc || !*loc) loc = std::getenv("LANG");
    const bool zh = loc && (loc[0] == 'z' || loc[0] == 'Z')
                        && (loc[1] == 'h' || loc[1] == 'H');
    return zh ? std::wstring(L"zh-CN") : std::wstring(L"en-US");
#endif
}

// ---------- 解析一个语言包文件 ----------

// 成功读到至少一条 key|value 时返回 true；文件缺失/为空/全是注释返回 false。
bool load_one_file(const std::wstring& path,
                   std::unordered_map<std::string, std::wstring>& out)
{
    // batch15：经 fs::path 打开——libstdc++ 的 ifstream 不做 wstring 隐式转换
    //（Windows 宽路径域不变；Linux wchar_t(32 位) 宽串按码位转 UTF-8 窄路径）
    std::ifstream f(std::filesystem::path(path), std::ios::binary);
    if (!f.is_open()) return false;

    std::string data((std::istreambuf_iterator<char>(f)),
                     std::istreambuf_iterator<char>());
    if (data.empty()) return false;

    // 容错：语言包约定无 BOM，但个别编辑器会加上，这里跳过
    if (data.size() >= 3
        && static_cast<unsigned char>(data[0]) == 0xEF
        && static_cast<unsigned char>(data[1]) == 0xBB
        && static_cast<unsigned char>(data[2]) == 0xBF)
    {
        data.erase(0, 3);
    }

    size_t loaded = 0;
    size_t pos = 0;
    while (pos <= data.size())
    {
        const size_t eol = data.find('\n', pos);
        const size_t end = (eol == std::string::npos) ? data.size() : eol;
        std::string line = data.substr(pos, end - pos);
        pos = (eol == std::string::npos) ? data.size() + 1 : eol + 1;

        // 去掉行尾 \r，兼容 Windows / Unix 两种换行
        if (!line.empty() && line.back() == '\r') line.pop_back();

        // 空行 / 注释行（允许行首空白后跟 '#'）
        const size_t first = line.find_first_not_of(" \t");
        if (first == std::string::npos) continue;
        if (line[first] == '#') continue;

        // 分隔符：行内第一个 '|'
        const size_t bar = line.find('|');
        if (bar == std::string::npos) continue;   // 无分隔符的行忽略

        // key：去两端空白；value：原样保留（可以含前导/尾部空格，可以为空）
        std::string key = line.substr(0, bar);
        const size_t k1 = key.find_first_not_of(" \t");
        if (k1 == std::string::npos) continue;    // 空 key 忽略
        const size_t k2 = key.find_last_not_of(" \t");
        key = key.substr(k1, k2 - k1 + 1);

        std::string value = line.substr(bar + 1);

        // UTF-8 -> UTF-16 后入库；同名 key 后面的行覆盖前面的行
        out[key] = utf8_to_utf16(value);
        ++loaded;
    }
    return loaded > 0;
}

// ---------- 真正的初始化（只会在 call_once 内执行一次） ----------

void do_init()
{
    const std::wstring dir = exe_dir();
    const std::wstring want = pick_language();
    const std::wstring other =
        (want == L"zh-CN") ? std::wstring(L"en-US") : std::wstring(L"zh-CN");

    // batch15：路径分隔符平台化（POSIX 窄路径即 UTF-8，宽串经 fs::path
    // 隐式转换后按平台原生命名打开，两平台 load_one_file 的 ifstream 行为不变）
#ifdef _WIN32
    const std::wstring lang_dir = dir + L"\\lang\\";
#else
    const std::wstring lang_dir = dir + L"/lang/";
#endif

    // 首选语言包；缺失或为空时回退尝试另一种语言包（避免界面整体变裸 key）
    if (!load_one_file(lang_dir + want + L".lang", g_table))
    {
        load_one_file(lang_dir + other + L".lang", g_table);
    }
}

} // namespace

// ============================================================================
// 对外接口
// ============================================================================

void init()
{
    std::call_once(g_init_once, do_init);
}

void reload()
{
    // 按当前 set_preferred() 重新解析语言包（切换语言即时生效）。
    // 先 init 一次保证状态完整，再把旧表移入保留区（指针继续有效）后重载。
    std::call_once(g_init_once, do_init);
    std::lock_guard<std::mutex> lock(g_reload_mutex);
    g_retired_tables.push_back(std::move(g_table));
    g_table.clear();   // 移动后状态未指定，显式清空
    do_init();
}

const wchar_t* tr_or(const char* key, const wchar_t* fallback)
{
    if (key == nullptr) return (fallback != nullptr) ? fallback : L"";

    // 即使调用方忘了 init() 也能安全工作（call_once 幂等且线程安全）
    std::call_once(g_init_once, do_init);

    // 主表查找：init 之后只读，无锁
    const auto it = g_table.find(key);
    if (it != g_table.end()) return it->second.c_str();

    // 未命中：优先返回调用方给的 fallback
    if (fallback != nullptr) return fallback;

    // 无 fallback：返回 key 本身（转 UTF-16 后缓存，指针长期有效）
    std::lock_guard<std::mutex> lock(g_miss_mutex);
    const auto mit = g_miss.find(key);
    if (mit != g_miss.end()) return mit->second.c_str();
    return g_miss.emplace(key, utf8_to_utf16(key)).first->second.c_str();
}

const wchar_t* tr(const char* key)
{
    return tr_or(key, nullptr);
}

} // namespace lang
