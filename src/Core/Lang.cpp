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
//   - 未命中的 key 以 UTF-8 窄串写入缓存（互斥锁保护），
//     因此返回的 const char* 在进程生命周期内始终有效。
//
// 合规说明：环境变量查询经 plat::get_env（封装各平台安全取值接口）；
//           无第三方依赖，C++20。
// ============================================================================

#include "Lang.h"

// B7：环境变量查询 / 系统语言判定 / UTF 转换全部收敛到 plat 适配层，本 TU
// 不再出现任何 Win32 头或平台守卫。
#include "../Platform/Platform.h"

#include <cstdlib>
#include <cstring>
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

// 主映射表：key/value 均为 UTF-8 窄串。init 之后只读。
std::unordered_map<std::string, std::string> g_table;

// 未命中 key 的缓存：key -> key 本身。
// 仅用于 tr 未命中时返回“key 本身”，并保证返回指针长期有效。
std::unordered_map<std::string, std::string> g_miss;
std::mutex g_miss_mutex;   // 仅保护 g_miss

std::once_flag g_init_once;   // 保证语言包只加载一次

// reload() 保留区：旧表的字符串指针必须继续有效（tr/tr_or 返回裸指针），
// 因此旧表整体移动到这里而不销毁。
std::vector<std::unordered_map<std::string, std::string>> g_retired_tables;
std::mutex g_reload_mutex;

// 用户偏好语言（INI）：空 = 自动；"zh-CN"/"en-US" 强制
static std::string g_pref_lang;
} // namespace（匿名结束，以下为对外接口）

void set_preferred(const char* code) { g_pref_lang = code ? code : ""; }

namespace {

// ---------- 工具：取 exe 所在目录（不含文件名，不含结尾斜杠，UTF-8） ----------

std::string exe_dir()
{
    std::string dir = plat::exe_dir();
    while (!dir.empty() && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();
    if (dir.empty()) return ".";
    return dir;
}

// ---------- 工具：决定语言包名 ----------

// 返回 "zh-CN" 或 "en-US"。
// 规则：偏好/环境变量 SIMPLEADER_LANG 优先（zh 开头 -> zh-CN，否则 -> en-US）；
//       未设置时按系统 UI 语言判定（platform 后端）。
std::string pick_language()
{
    // 偏好优先（不受是否设置环境变量影响）
    if (g_pref_lang == kZhCN) return kZhCN;
    if (g_pref_lang == kEnUS) return kEnUS;

    const std::string env = plat::get_env("SIMPLEADER_LANG");
    const size_t n = env.size();
    if (n > 0 && n < 32)
    {
        const bool zh = (n >= 2)
            && (env[0] == 'z' || env[0] == 'Z')
            && (env[1] == 'h' || env[1] == 'H');
        return zh ? kZhCN : kEnUS;
    }

    return plat::system_lang_is_zh() ? kZhCN : kEnUS;
}

// ---------- 解析一个语言包文件 ----------

// 成功读到至少一条 key|value 时返回 true；文件缺失/为空/全是注释返回 false。
bool load_one_file(const std::string& path,
                   std::unordered_map<std::string, std::string>& out)
{
    // 路径已是 UTF-8 窄串，经 plat 中性路径打开（两平台同一路径口径）
    std::ifstream f(plat::fs_path_from_utf8(path), std::ios::binary);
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

        // 去掉**全部行尾 CR**（不只是第一个），兼容 Windows / Unix 两种换行，并吃掉
        // 「外部工具把行尾写成 CR CR LF」这类写入事故：2026-12-22 状态栏出现
        // 「全书：□0.0%」，根因就是 lang 里一行写成 CR CR LF，旧逻辑只剥一个 CR，
        // 值尾残留的 U+000D 没有任何字体有字形，渲染成 tofu 方框。
        // 只针对 CR：value 的前导/尾部空格是约定允许的，不许顺手剥。
        while (!line.empty() && line.back() == '\r') line.pop_back();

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

        // value 原样为 UTF-8 入库；同名 key 后面的行覆盖前面的行
        out[key] = value;
        ++loaded;
    }
    return loaded > 0;
}

// ---------- 真正的初始化（只会在 call_once 内执行一次） ----------

void do_init()
{
    const std::string dir = exe_dir();
    const std::string want = pick_language();
    const std::string other =
        (want == kZhCN) ? std::string(kEnUS) : std::string(kZhCN);

    // 语言包目录经 fs::path 拼接（分隔符由平台原生命名规则决定，本层不显式分支）
    const std::filesystem::path lang_dir = std::filesystem::path(
        plat::fs_path_from_utf8(dir)) / "lang";
    const auto to_u8 = [](const std::filesystem::path& p) {
        auto u8 = p.u8string();
        return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
    };

    // 首选语言包；缺失或为空时回退尝试另一种语言包（避免界面整体变裸 key）
    if (!load_one_file(to_u8(lang_dir / (want + ".lang")), g_table))
    {
        load_one_file(to_u8(lang_dir / (other + ".lang")), g_table);
    }
}

} // namespace

// 当前生效语言代码（"zh-CN" / "en-US"）；与语言包选择同一规则。
// 每次返回副本：本函数被预排版 worker（PortableContainer::get_language）与 UI 线程
// 并发调用，若改写成进程级 static 缓冲再返回其指针，后一次赋值可能重分配缓冲，
// 使先一次返回的指针悬垂或被改写（旧实现的缺陷）。
std::string current_code()
{
    return pick_language();
}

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

const char* tr_or(const char* key, const char* fallback)
{
    if (key == nullptr) return (fallback != nullptr) ? fallback : "";

    // 即使调用方忘了 init() 也能安全工作（call_once 幂等且线程安全）
    std::call_once(g_init_once, do_init);

    // 主表查找：init 之后只读，无锁
    const auto it = g_table.find(key);
    if (it != g_table.end()) return it->second.c_str();

    // 未命中：优先返回调用方给的 fallback
    if (fallback != nullptr) return fallback;

    // 无 fallback：返回 key 本身（缓存，指针长期有效）
    std::lock_guard<std::mutex> lock(g_miss_mutex);
    const auto mit = g_miss.find(key);
    if (mit != g_miss.end()) return mit->second.c_str();
    return g_miss.emplace(key, key).first->second.c_str();
}

const char* tr(const char* key)
{
    return tr_or(key, nullptr);
}

} // namespace lang
