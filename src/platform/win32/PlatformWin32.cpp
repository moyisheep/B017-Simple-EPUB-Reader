// ============================================================
// PlatformWin32.cpp —— Platform 层 Windows 实现
// 现有散布的 Win32 调用逐步收敛至此；本文件不参与 app 逻辑，
// 仅被 shell/core 经 Platform.h 调用。
// ============================================================
#include "../Platform.h"

#ifndef _WIN32
#error "Windows implementation compiled on non-Windows target"
#endif

#define NOMINMAX
#include <Windows.h>
#include <ShlObj.h>        // SHGetKnownFolderPath
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <vector>
#include <map>
#include <filesystem>

namespace fs = std::filesystem;

namespace plat {

std::string documents_dir()
{
    PWSTR psz = nullptr;
    std::wstring docs;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &psz)))
    {
        docs = psz;
        CoTaskMemFree(psz);
    }
    while (!docs.empty() && (docs.back() == L'\\' || docs.back() == L'/')) docs.pop_back();
    if (docs.empty()) return {};
    // 宽路径 → UTF-8（经本层 UTF 实现，不再直接调 MultiByteToWideChar）
    const std::u16string u16(reinterpret_cast<const char16_t*>(docs.c_str()), docs.size());
    return utf16_to_utf8(u16) + "\\";
}

std::string temp_dir()
{
    wchar_t tmp[MAX_PATH]{};
    if (GetTempPathW(MAX_PATH, tmp) == 0) return {};
    std::wstring dir(tmp);
    const std::u16string u16(reinterpret_cast<const char16_t*>(dir.c_str()), dir.size());
    return utf16_to_utf8(u16);
}

std::string exe_dir()
{
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::error_code ec;
    auto dir = fs::path(buf).parent_path();
    auto u8 = dir.generic_u8string();
    return std::string(u8.begin(), u8.end()) + "/";
}

int dpi_for_system()
{
    return static_cast<int>(GetDpiForSystem());
}

int dpi_for_window(void* native_window)
{
    if (!native_window) return dpi_for_system();
    return static_cast<int>(GetDpiForWindow(static_cast<HWND>(native_window)));
}

// ---------- 精确定时器（timeSetEvent 包装） ----------
namespace {
struct TimerCtx { TimerCallback cb; void* ctx; UINT id; bool periodic; };

void CALLBACK timer_proc(UINT, UINT, DWORD_PTR user, DWORD_PTR, DWORD_PTR)
{
    auto* wrap = reinterpret_cast<TimerCtx*>(user);
    if (wrap && wrap->cb) wrap->cb(wrap->ctx);
    // 一次性定时器：回调返回后 wrap 自释放（mm id 已到期，无需 timeKillEvent）。
    // 契约：oneshot 触发后调用方不得再用该句柄调 stop_precise_timer（避免双重释放）。
    if (!wrap->periodic) delete wrap;
}
} // namespace

uintptr_t start_precise_timer(int interval_ms, bool periodic, TimerCallback cb, void* ctx)
{
    auto* wrap      = new TimerCtx{ cb, ctx, 0, periodic };
    const UINT flag = periodic ? (TIME_PERIODIC | TIME_CALLBACK_FUNCTION)
                               : (TIME_ONESHOT  | TIME_CALLBACK_FUNCTION);
    wrap->id = timeSetEvent(static_cast<UINT>(interval_ms), 0, timer_proc,
                            reinterpret_cast<DWORD_PTR>(wrap), flag);
    if (wrap->id == 0) { delete wrap; return 0; }
    return reinterpret_cast<uintptr_t>(wrap);
}

void stop_precise_timer(uintptr_t id)
{
    if (!id) return;
    auto* wrap = reinterpret_cast<TimerCtx*>(id);
    timeKillEvent(wrap->id);
    // 周期定时器由本函数回收；一次性 oneshot 已在回调内自释放，调用方不得传入
    // 已触发的 oneshot 句柄（与旧 timeSetEvent TIME_ONESHOT 语义对齐）。
    delete wrap;
}

void post_to_ui(void* native_window, std::uint32_t msg, std::uintptr_t wp, std::uintptr_t lp)
{
    if (native_window)
        PostMessageW(static_cast<HWND>(native_window), static_cast<UINT>(msg),
                     static_cast<WPARAM>(wp), static_cast<LPARAM>(lp));
}

// ---------- 代码页降级解码（batch14，Book/TextUtil.h 的 ACP 回退收敛至此） ----------
namespace {

// 多字节代码页 → UTF-16 → UTF-8（经本层 UTF 实现，不直接调 WideCharToMultiByte）
std::string codepage_to_utf8_impl(UINT codepage, const char* data, size_t len)
{
    if (!data || len == 0) return {};
    // flags=0：非法字节→系统替换符，不整段失败（与既有调用点行为一致）
    const int wl = MultiByteToWideChar(codepage, 0, data, static_cast<int>(len), nullptr, 0);
    if (wl <= 0) return std::string(data, len);   // 解码失败 = 原样透传
    std::wstring w(static_cast<size_t>(wl), L'\0');
    MultiByteToWideChar(codepage, 0, data, static_cast<int>(len), w.data(), wl);
    const std::u16string u16(reinterpret_cast<const char16_t*>(w.c_str()), w.size());
    return utf16_to_utf8(u16);
}

} // namespace

std::string acp_to_utf8(const char* data, size_t len)
{
    return codepage_to_utf8_impl(CP_ACP, data, len);
}

std::string codepage_to_utf8(int codepage, const char* data, size_t len)
{
    return codepage_to_utf8_impl(static_cast<UINT>(codepage), data, len);
}

// ---------- 文件系统 / 句柄边界 ----------
std::filesystem::path fs_path_from_utf8(const std::string& utf8)
{
    if (utf8.empty()) return {};
    return fs::path(utf8_to_wstring(utf8));
}

FILE* fopen_utf8(const std::string& path, const char* mode)
{
    const std::wstring w = utf8_to_wstring(path);
    if (w.empty()) return nullptr;
    const std::wstring wm = utf8_to_wstring(mode ? mode : "rb");
    FILE* f = nullptr;
    if (_wfopen_s(&f, w.c_str(), wm.c_str()) != 0) return nullptr;
    return f;
}

int fseek64(FILE* f, long long offset, int origin)
{
    return _fseeki64(f, offset, origin);
}

long long ftell64(FILE* f)
{
    return _ftelli64(f);
}

// ---------- 环境变量 ----------
std::string get_env(const char* name)
{
    if (!name || !*name) return {};
    const std::wstring wn = utf8_to_wstring(name);
    const int n = GetEnvironmentVariableW(wn.c_str(), nullptr, 0);
    if (n <= 1) return {};   // 0=未设置；1=仅 NUL
    std::wstring w(static_cast<size_t>(n), L'\0');
    GetEnvironmentVariableW(wn.c_str(), w.data(), static_cast<DWORD>(n));
    w.pop_back();
    return wstring_to_utf8(w);
}

void set_env(const char* name, const char* value)
{
    if (!name || !*name) return;
    const std::wstring wn = utf8_to_wstring(name);
    if (!value || !*value) SetEnvironmentVariableW(wn.c_str(), nullptr);
    else SetEnvironmentVariableW(wn.c_str(), utf8_to_wstring(value).c_str());
}

// ---------- 配置目录 ----------
std::string config_dir()
{
    const std::string override = get_env("SR_SETTINGS_DIR");
    if (!override.empty())
    {
        std::string d = override;
        while (!d.empty() && (d.back() == '/' || d.back() == '\\')) d.pop_back();
        return d + "/";
    }
    std::wstring appdata;
    wchar_t buf[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH) > 0) appdata = buf;
    while (!appdata.empty() && (appdata.back() == L'\\' || appdata.back() == L'/'))
        appdata.pop_back();
    if (appdata.empty()) return "SimpleReader/";
    return wstring_to_utf8(appdata) + "/SimpleReader/";
}

// ---------- 调试输出 ----------
void debug_output(const char* msg)
{
    if (msg) OutputDebugStringA(msg);
}

// ---------- 系统 UI 语言是否中文 ----------
bool system_lang_is_zh()
{
    const LANGID ui = GetSystemDefaultUILanguage();
    return static_cast<LANGID>(ui & 0x03FF) == 0x0004;   // 0x0004 = LANG_CHINESE
}

// ---------- 线程安全 localtime ----------
std::tm* localtime_port(const std::time_t* t, std::tm* out)
{
    if (!t || !out) return nullptr;
    return localtime_s(out, t) == 0 ? out : nullptr;
}

// ---------- 旧 INI 迁移（profile 引擎 + 重复段合并去重） ----------
namespace {

// 历史版本曾写出重复段（如两个 [view]）。GetPrivateProfile* 读**最后一个**同名段，
// 因此迁移读取前把同名段合并为一段：保留最后一段，丢弃它前面的同名段。
std::string dedupe_ini_sections(const std::string& text)
{
    std::string body = text;
    bool changed = false;
    if (body.size() >= 3 &&
        static_cast<unsigned char>(body[0]) == 0xEF &&
        static_cast<unsigned char>(body[1]) == 0xBB &&
        static_cast<unsigned char>(body[2]) == 0xBF) {
        body.erase(0, 3);
        changed = true;
    }

    struct Block { std::string header, name; std::vector<std::string> lines; };
    std::vector<Block> blocks;
    blocks.push_back(Block{});
    std::map<std::string, size_t> seen;
    size_t current = 0;

    std::istringstream in(body);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t first = line.find_first_not_of(" \t");
        const bool isComment = (first == std::string::npos || line[first] == ';' || line[first] == '#');
        const size_t lb = line.find('[');
        const size_t rb = line.find(']');
        if (!isComment && lb == first && rb != std::string::npos && rb > lb) {
            std::string name = line.substr(lb + 1, rb - lb - 1);
            for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (seen.count(name)) changed = true;
            Block b; b.header = line; b.name = name;
            blocks.push_back(std::move(b));
            seen[name] = blocks.size() - 1;
            current = blocks.size() - 1;
            continue;
        }
        blocks[current].lines.push_back(line);
    }
    if (!changed) return text;

    std::string out;
    bool firstLine = true;
    auto emit = [&](const std::string& l) {
        if (!firstLine) out += "\r\n";
        out += l; firstLine = false;
    };
    for (size_t i = 0; i < blocks.size(); ++i) {
        if (!blocks[i].name.empty()) {
            bool superseded = false;
            for (size_t j = i + 1; j < blocks.size(); ++j)
                if (blocks[j].name == blocks[i].name) { superseded = true; break; }
            if (superseded) continue;
        }
        if (!blocks[i].header.empty()) emit(blocks[i].header);
        for (const auto& l : blocks[i].lines) emit(l);
    }
    out += "\r\n";
    return out;
}

int ini_int(const std::wstring& file, const wchar_t* section,
            const wchar_t* key, int def)
{
    return GetPrivateProfileIntW(section, key, def, file.c_str());
}

std::string ini_str(const std::wstring& file, const wchar_t* section,
                    const wchar_t* key, const wchar_t* def, size_t cap)
{
    std::wstring w(cap, L'\0');
    const DWORD n = GetPrivateProfileStringW(section, key, def, w.data(),
                                             static_cast<DWORD>(cap), file.c_str());
    w.resize(n);
    return wstring_to_utf8(w);
}

} // namespace

bool read_legacy_ini(const std::string& path_utf8, LegacyIni& out)
{
    out = LegacyIni{};
    const std::wstring file = utf8_to_wstring(path_utf8);

    FILE* f = fopen_utf8(path_utf8, "rb");
    if (!f) return false;
    std::string text;
    {
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
    }
    fclose(f);
    if (text.size() < 4) return false;

    // UTF-16 文件由 profile API 正常处理，不做字节级合并（避免损坏编码）
    const unsigned char b0 = static_cast<unsigned char>(text[0]);
    const unsigned char b1 = static_cast<unsigned char>(text[1]);
    if (!((b0 == 0xFF && b1 == 0xFE) || (b0 == 0xFE && b1 == 0xFF))) {
        const std::string fixed = dedupe_ini_sections(text);
        if (fixed != text) {
            const std::wstring tmp = file + L".tmp";
            FILE* tf = nullptr;
            if (_wfopen_s(&tf, tmp.c_str(), L"wb") == 0 && tf) {
                const bool ok = fwrite(fixed.data(), 1, fixed.size(), tf) == fixed.size();
                fclose(tf);
                if (ok) MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING);
                else DeleteFileW(tmp.c_str());
            }
        }
    }

    out.present = true;
    out.night_mode          = ini_int(file, L"view", L"night_mode", 0);
    out.page_mode           = ini_int(file, L"view", L"page_mode", 0);
    out.ui_lang             = ini_int(file, L"view", L"ui_lang", 0);
    out.page_preset         = ini_int(file, L"view", L"page_preset", 0);
    out.enableCSS           = ini_int(file, L"view", L"enable_css", 1) != 0;
    out.enableJS            = ini_int(file, L"view", L"enable_js", 0) != 0;
    out.enableEPUBFonts     = ini_int(file, L"view", L"enable_epub_fonts", 1) != 0;
    out.enableGlobalCSS     = ini_int(file, L"view", L"enable_global_css", 1) != 0;
    out.enableScrollAnimation    = ini_int(file, L"view", L"enable_scroll_animation", 0) != 0;
    out.enableHoverPreview  = ini_int(file, L"view", L"enable_hover_preview", 1) != 0;
    out.enableClickPreview  = ini_int(file, L"view", L"enable_click_preview", 1) != 0;
    out.enableCustomFont    = ini_int(file, L"view", L"enable_custom_font", 0) != 0;
    out.enableFontRealtimePreview = ini_int(file, L"view", L"enable_font_realtime_preview", 1) != 0;
    out.displayTOC          = ini_int(file, L"view", L"display_toc", 1) != 0;
    out.displayStatusBar    = ini_int(file, L"view", L"display_statusbar", 1) != 0;
    out.displayMenuBar      = ini_int(file, L"view", L"display_menubar", 1) != 0;
    out.displayScrollBar     = ini_int(file, L"view", L"display_scrollbar", 1) != 0;
    out.displayToolbar      = ini_int(file, L"view", L"display_toolbar", 1) != 0;
    out.displayFrameRate     = ini_int(file, L"view", L"display_frame_rate", 1) != 0;
    out.autoscroll_px       = ini_int(file, L"view", L"autoscroll_px", 0);

    out.comic_rtl      = ini_str(file, L"comic", L"rtl", L"0", 15) == "1";
    out.comic_fit_width = ini_str(file, L"comic", L"fit_width", L"1", 15) != "0";

    out.font_size      = ini_int(file, L"typography", L"font_size", 16);
    out.line_height    = ini_int(file, L"typography", L"line_height_x100", 150) / 100.0f;
    out.document_width = ini_int(file, L"typography", L"document_width", 600);
    out.page_w_mm      = ini_int(file, L"typography", L"page_w_mm", 210);
    out.page_h_mm      = ini_int(file, L"typography", L"page_h_mm", 297);
    out.page_margin_mm = ini_int(file, L"typography", L"page_margin_mm", 20);
    out.tooltip_width  = ini_int(file, L"typography", L"tooltip_width", 500);
    out.font_name      = ini_str(file, L"typography", L"font_name", L"Georgia", 128);
    out.background     = ini_str(file, L"typography", L"background", L"", 64);

    out.win_x = ini_int(file, L"window", L"x", -1);
    out.win_y = ini_int(file, L"window", L"y", -1);
    out.win_w = ini_int(file, L"window", L"w", -1);
    out.win_h = ini_int(file, L"window", L"h", -1);
    out.win_maximized = ini_int(file, L"window", L"maximized", 0) != 0;

    out.paragraph_spacing_px    = ini_int(file, L"typography", L"para_spacing_px", 0);
    out.first_line_indent_em    = ini_int(file, L"typography", L"indent_em_x100", 0) / 100.0f;
    out.text_align_justify      = ini_int(file, L"typography", L"justify", 0) != 0;
    out.body_font_override        = ini_int(file, L"typography", L"body_font_override", 0) != 0;
    out.body_font_family_override = ini_int(file, L"typography", L"body_font_family_override", 0) != 0;

    out.theme_id = ini_int(file, L"theme", L"theme_id", -1);

    static const char* const kStatusKeys[] = {
        "info", "progress", "current", "time", "font_name", "font_size",
        "line_height", "doc_width", "zoom", "format", "frame_rate", "hover_text" };
    for (const char* k : kStatusKeys) {
        const std::wstring wk = utf8_to_wstring(k);
        out.statusbar[k] = ini_int(file, L"statusbar", wk.c_str(), 1);
    }
    return true;
}

} // namespace plat
