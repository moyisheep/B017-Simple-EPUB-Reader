// ============================================================
// Platform.h —— 跨平台适配层（E7/E9）
//
// 目标：把散布在 core/shell 的 Win32 专属 API 收敛到本层，core 与
// 渲染抽象只依赖这里的接口。三平台语义统一：
//   - 字符串：core 内部一律 UTF-8 (std::string)；宽字符仅在平台层内部出现
//   - Windows: 宽字符 = UTF-16 (wchar_t 16 位)；Linux: wchar_t 为 32 位，
//     平台实现内部自行处理，**不暴露 wchar_t 接口给 core**
//
// 分阶段接入（见 docs/cross-platform-plan.md 步骤 1）：
//   第一批：UTF 转换（纯标准实现）+ 环境查询
//   第二批：定时器 / UI 线程通知（替代 timeSetEvent / PostMessage）
//   第三批：剪贴板 / 文件对话框
// ============================================================
#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace plat {

// ---------- UTF 转换（纯标准 C++ 实现，platform/utf.cpp，三平台共用） ----------
// 非法字节序列返回空串；合法性与 Windows API 行为对齐由 tests/test_utf.cpp 验证。
// 指针重载（batch14）：零拷贝版本，供整册大文件（TXT/HTML）检测路径使用，
// 语义与 string 版完全一致（data 为 nullptr 或 len 为 0 → 空结果）。
std::u16string utf8_to_utf16(const std::string& utf8);
std::string     utf16_to_utf8(const std::u16string& utf16);
std::u16string utf8_to_utf16(const char* data, size_t len);
std::string     utf16_to_utf8(const char16_t* data, size_t len);

// UTF-16 原始字节（2 字节/码元，按 big_endian 选字节序）→ UTF-8。
// 供 Book 层解析 UTF-16 BOM 载荷使用：Book 侧不接触 char16_t/wstring，码元
// 拆装与代理项处理全部收敛在本层。孤立代理 → U+FFFD，语义对齐 utf16_to_utf8。
std::string utf16_bytes_to_utf8(const unsigned char* data, size_t bytes, bool big_endian);

// 系统已装字体族名（UTF-8，去重升序）。SDL_EnumerateDirectory 遍历字体目录 +
// FreeType 读族名，三平台同源（FontEnum.cpp）。
std::vector<std::string> list_font_families();

// ---------- 界面（UI）字体族（SIMP-123，UiFont.cpp） ----------
// 作用范围 = 除正文外的全部界面文字（菜单栏/目录栏/状态栏/弹出菜单/设置页…）。
// 取值为 UTF-8 族名；空串 = 自动：Windows 用 "Microsoft YaHei UI"（微软雅黑 UI），
// 其它平台沿用系统默认（与改前一致）。
std::string ui_font_setting();
void set_ui_font_setting(const std::string& family8);
// 平台默认族名（自动档）：Windows = "Microsoft YaHei UI"；其它平台空串。
std::string ui_font_default();
// 实际查找顺序：设置值（若有）→ 平台默认 → 回退链（Windows：微软雅黑 → Segoe UI →
// Noto Sans CJK SC）。不含通用族 sans-serif —— 那是候选都缺席时的最后兜底。
std::vector<std::string> ui_font_candidates();

// ---------- 代码页降级解码（batch14，Book 层 ACP 回退的等价物） ----------
// ACP（Windows 系统 ANSI 代码页）→ UTF-8：
//   Windows = MultiByteToWideChar(CP_ACP, 0)（非法字节→系统替换符，不失败）；
//   Linux   = locale 字符集（nl_langinfo(CODESET)）经 iconv，转不动时逐字节
//             Latin-1 兜底（0x80-0xFF → U+0080-U+00FF），永不失败、字节可逆。
// 说明：Linux 无 ACP 概念，取 locale 字符集为最贴近的系统默认编码；与 Windows
// 非 CJK 区域下 ACP 回退得到乱码的行为同级（详见 batch14 报告「语义对齐」节）。
std::string acp_to_utf8(const char* data, size_t len);

// 指定 Windows 代码页 ID → UTF-8（CHM charset 表：936/950/932/949/1251/1252…）：
//   Windows = MultiByteToWideChar(codepage, 0)；
//   Linux   = 代码页 → iconv 名（GBK/BIG5/SHIFT_JIS/EUC-KR/CP1251/CP1252）。
// codepage 0 = ACP（同上）；65001 = UTF-8 原样透传；未知代码页/转码失败 =
// 原字节透传（调用方按「转不动 = 原样」处理，与既有 CHM ansi_to_utf8 语义一致）。
std::string codepage_to_utf8(int codepage, const char* data, size_t len);

// ---------- 环境查询（返回 UTF-8 路径，目录带尾部分隔符） ----------
std::string documents_dir();   // 用户文档目录（Win: SHGetKnownFolderPath）
std::string temp_dir();        // 临时目录（Win: GetTempPath）
std::string exe_dir();         // 可执行文件所在目录（带尾部分隔符）
std::string exe_path();        // 可执行文件完整路径（UTF-8）

// ---------- 物理内存 ----------
// 物理内存总量（字节）；查询失败返回 0。仅供 mem::MemoryBudget 推导缓存额度
// 使用（见 MemoryBudget.h），不用于任何"按内存拒绝打开书籍"的判定。
std::uint64_t physical_memory_bytes();

// ---------- 文件系统 / 句柄边界（UTF-8 窄串入参，平台后端转原生宽/窄形式） ----------
// UTF-8 路径 → 原生 fs::path（Win=宽路径构造，规避窄构造按 ANSI 解释；POSIX=字节透传）。
std::filesystem::path fs_path_from_utf8(const std::string& utf8);
// 以 UTF-8 路径打开文件（mode 为 ASCII，如 "rb"/"wb"）；失败返回 nullptr。
FILE* fopen_utf8(const std::string& path, const char* mode);
// 64 位偏移定位（Win: _fseeki64/_ftelli64；POSIX: LP64 fseek/ftell）。
int      fseek64(FILE* f, long long offset, int origin);
long long ftell64(FILE* f);

// ---------- 环境变量 ----------
std::string get_env(const char* name);                 // 未设置/空 → 空串
void        set_env(const char* name, const char* value);  // value=nullptr/空 → 清除

// ---------- 配置目录（UTF-8，尾部分隔符） ----------
// SR_SETTINGS_DIR 覆盖；否则 Win=%APPDATA%/SimpleReader，
// Linux=$XDG_CONFIG_HOME/SimpleReader 或 ~/.config/SimpleReader。
std::string config_dir();

// ---------- 调试输出（Win: OutputDebugStringA；Linux: stderr） ----------
void debug_output(const char* msg);

// ---------- 系统 UI 语言是否为中文 ----------
bool system_lang_is_zh();

// ---------- 线程安全 localtime（Win: localtime_s；POSIX: localtime_r） ----------
std::tm* localtime_port(const std::time_t* t, std::tm* out);

// ---------- 当前显示器的垂直刷新率（Hz；取不到返回 0） ----------
// 平滑滚动的帧间隔 T = 1000/hz 由它决定（60/120/144 都要正确）。
int display_refresh_hz();

// ---------- 精确定时器（替代 timeSetEvent；回调在独立线程触发） ----------
using TimerCallback = void (*)(void* ctx);
uintptr_t start_precise_timer(int interval_ms, bool periodic, TimerCallback cb, void* ctx);
void      stop_precise_timer(uintptr_t id);

// ---------- 高精度系统定时器粒度（Win: timeBeginPeriod；Linux: no-op） ----------
// 平滑滚动需 >=120Hz 节拍：默认 WM_TIMER 粒度受系统时钟约束（~15.6ms），
// 初始化后调用一次提升至 1ms；退出时成对恢复。
void begin_high_res_timer();
void end_high_res_timer();

// ---------- 界面缩放（DPI 倍率，platform/SdlCompat/SdlCompatWindow.cpp） ----------
// 0 = 跟随系统；>0 = 显式倍率（1.25 = 125%）。只影响「DIP ↔ 物理像素」的折算，
// 不改任何布局常量：窗口 DIP 尺寸保持，物理像素按倍率放大，版式不因缩放重排。
double ui_scale();
void set_ui_scale(double scale);
// 当前实际生效的界面倍率（显式 ui_scale 优先，否则取主显示器缩放；恒 > 0）。
// 离屏导出/取证必须按它把位图分配成「DIP × 倍率」的设备像素，否则在 125% 下
// 只会画出左上 1/倍率 的内容（位图是设备像素、绘制却是 DIP 1:1）。
double ui_scale_factor();

// 系统「减少动画」偏好（Windows: SPI_GETCLIENTAREAANIMATION；其它平台恒 false）。
// 目录的 90 ms 选中填充在它为 true 时全部归 0。
bool ui_reduce_motion();
// 设置倍率并让所有顶层窗口按新 DIP 尺寸重新布局 + 全量重绘（立即生效，无需重启）。
void apply_ui_scale(double scale);

// ---------- 点击取证探针（SIMP-38：platform/SdlCompat/SdlCompatWindow.cpp） ----------
// 按平台真实命中测试派发一次左键按下+抬起；canvas 为客户区内 DIP 坐标的参照窗口。
// 与真实鼠标只差 SDL 事件解析这一层，用来回答「点到底落到哪个窗口」。
void probe_click_at(void* canvas, int cx, int cy);
// 同上，但派发一次真实次序的双击：DOWN/UP/DCLICK/DOWN/UP（与 handle_mouse 同序）。
void probe_dclick_at(void* canvas, int cx, int cy);
// 拖选探针（SIMP-37 验收）：MOTION → DOWN → N×MOTION(带 FL_LEFT_DOWN) → UP。
// 用途：真鼠标链路上「按下状态」是否同步（set_flags 写 m_leftDown）只能这样验；
// 应用层自己构造 wx 事件再手写 m_leftDown = true 会绕过被修的那条路。
void probe_drag_at(void* canvas, int x1, int y1, int x2, int y2, int steps);

// ---------- 全屏尸检探针（platform/SdlCompat/SdlCompatWindow.cpp） ----------
// 一行窗口状态：flags=0x.. tops=N client=WxH dpi=.. fs=0/1。
// 全屏切换的验收必须能区分「真的切了」和「调用被吞了」，否则 20 轮跑的是空转。
std::string window_probe_state();

// 跳转帧标记（诊断）：新主循环按脏区绘制、不分类帧，保留空实现。
inline void mark_jump_frame() {}

// 绘制管线耗时/计数插桩（诊断；新管线按脏区整帧重画，取值恒 0）。
inline double last_direct_lock_ms = 0.0;
inline double last_direct_conv_ms = 0.0;
inline double last_direct_upd_ms = 0.0;
inline double last_toplevel_ms = 0.0;
inline int paint_count = 0;

} // namespace plat
