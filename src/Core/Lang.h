#ifndef SIMPLEREADER_LANG_H_
#define SIMPLEREADER_LANG_H_

// ============================================================================
// Lang.h —— SimpleReader 多语言（i18n）框架接口
// ============================================================================
// 语言包位置：exe 同目录的 lang\ 子目录（如 <exe目录>\lang\zh-CN.lang）。
// 语言包格式：行式 key|value，UTF-8 无 BOM，'#' 开头为注释。
//
// 语言选择（lang::init() 内部自动完成）：
//   1) 环境变量 SIMPLEADER_LANG：值以 zh 开头 -> zh-CN.lang，否则 -> en-US.lang；
//   2) 未设置时：GetSystemDefaultUILanguage() 主语言为中文 -> zh-CN.lang，
//      其他 -> en-US.lang。
//   首选语言包缺失或为空时，自动回退尝试另一种语言包。
//
// 典型用法：
//   lang::init();                                             // WinMain 里调用一次
//   SetStatus(STATUSBAR_INFO, lang::tr("status.loading"));    // 任意线程可用
//   MessageBox(nullptr, lang::tr("msg.file_not_found"),
//              lang::tr_or("msg.error", "Error"), MB_ICONERROR);
//
// 返回指针的生命周期：
//   - 命中语言包：指向映射表内的字符串，进程生命周期内有效；
//   - 未命中且无 fallback：key 本身缓存，同样长期有效；
//   - tr_or 的 fallback 指针由调用方保证生命周期（通常是字符串字面量）。
// 表内一律 UTF-8 窄串；需要 wxString 时在 UI 边缘经 wxString::FromUTF8 转换。
// ============================================================================

#include <string>

namespace lang {

// 语言包代码常量：两处 lang 文件名、html lang 属性、set_preferred 入参、
// current_code 返回值等十余处复用，避免各处手写 "zh-CN"/"en-US" 漂移。
inline constexpr const char* kZhCN = "zh-CN";
inline constexpr const char* kEnUS = "en-US";

// 加载语言包（进程内只加载一次，可重复调用；线程安全）。
void init();

// 按当前偏好（set_preferred）重新解析语言包，切换语言即时生效。
// 旧表字符串指针仍长期有效；线程安全。
void reload();

// 当前生效语言包代码："zh-CN" / "en-US"（与 init/reload 同一选择规则；
// 供容器 get_language 等需要 ISO 语言/地区判定的通道使用）。
// 返回值而非指针：本函数会被预排版 worker 与 UI 线程并发调用，返回进程级共享
// 缓冲的指针会让调用方读到被他人改写或已释放的字符串。
std::string current_code();

// 用户偏好语言（INI）："" = 自动跟随系统；"zh-CN" / "en-US" 强制指定。
// 必须在 init() 之前调用；运行时切换语言请调用 reload()。
void set_preferred(const char* code);

// 取 key 对应的当前语言文案；未命中返回 key 本身（UTF-8 缓存）。
const char* tr(const char* key);

// 取 key 对应的当前语言文案；未命中返回 fallback。
// fallback 传 nullptr 时等同于 tr（未命中返回 key 本身）。
const char* tr_or(const char* key, const char* fallback);

} // namespace lang

#endif // SIMPLEREADER_LANG_H_
