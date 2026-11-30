// ============================================================
// DynamicLib_win.cpp —— DynamicLib Windows 实现（LoadLibrary/LoadLibraryEx）
// 仅在 CMake WIN32 分支入选；UTF-8 路径经本地 u16 助手转 UTF-16。
// ============================================================
#include "../dynamic_lib.h"
#include "../platform.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace {
// UTF-8 → UTF-16(wchar_t) 本地转换：经保留的 u16 API，不依赖 plat wstring 包装。
std::wstring utf8_to_w(const std::string& s)
{
    const std::u16string u16 = plat::utf8_to_utf16(s);
    std::wstring w;
    w.reserve(u16.size());
    for (char16_t c : u16) w.push_back(static_cast<wchar_t>(c));
    return w;
}
} // namespace

namespace plat {

bool DynamicLib::open(const char* utf8_path)
{
    if (!utf8_path || !*utf8_path) return false;
    close();
    const std::wstring w = utf8_to_w(utf8_path);
    handle_ = reinterpret_cast<void*>(LoadLibraryW(w.c_str()));
    return handle_ != nullptr;
}

bool DynamicLib::open_pdfium(const std::string& exe_dir)
{
    std::string base = exe_dir;
    while (!base.empty() && (base.back() == '/' || base.back() == '\\'))
        base.pop_back();
    if (base.empty()) return false;
    close();
    const DWORD flags = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32;
    const std::wstring wbase = utf8_to_w(base);
    handle_ = reinterpret_cast<void*>(
        LoadLibraryExW((wbase + L"\\pdfium.dll").c_str(), nullptr, flags));
    if (!handle_)
        handle_ = reinterpret_cast<void*>(
            LoadLibraryExW((wbase + L"\\third_party\\pdfium\\pdfium.dll").c_str(),
                           nullptr, flags));
    return handle_ != nullptr;
}

void* DynamicLib::symbol(const char* name) const
{
    if (!handle_ || !name || !*name) return nullptr;
    return reinterpret_cast<void*>(
        GetProcAddress(reinterpret_cast<HMODULE>(handle_), name));
}

std::string DynamicLib::last_error() const
{
    return "GetLastError=" + std::to_string(GetLastError());
}

void DynamicLib::close()
{
    if (!handle_) return;
    FreeLibrary(reinterpret_cast<HMODULE>(handle_));
    handle_ = nullptr;
}

} // namespace plat
