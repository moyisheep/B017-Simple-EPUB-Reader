// ============================================================
// DynamicLib.h —— 跨平台动态库加载（Win32 LoadLibrary / POSIX dlopen）
// 用于 PDFBook 等运行时可选加载的原生库（如 pdfium）。平台分支只出现在
// 本适配层内；core/Book 层只依赖此处的中性接口。
// ============================================================
#pragma once

#include "../platform/Platform.h"

#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace plat {

class DynamicLib {
public:
    DynamicLib() = default;
    ~DynamicLib() = default;

    DynamicLib(const DynamicLib&) = delete;
    DynamicLib& operator=(const DynamicLib&) = delete;

    bool is_open() const { return handle_ != nullptr; }
    void* handle() const { return handle_; }

#ifdef _WIN32
    bool open_wide(const wchar_t* path) {
        if (!path || !*path) return false;
        handle_ = reinterpret_cast<void*>(LoadLibraryW(path));
        return handle_ != nullptr;
    }
#endif

    bool open(const char* utf8_path) {
        if (!utf8_path || !*utf8_path) return false;
#ifdef _WIN32
        return open_wide(utf8_to_wstring(utf8_path).c_str());
#else
        handle_ = dlopen(utf8_path, RTLD_LAZY | RTLD_LOCAL);
        return handle_ != nullptr;
#endif
    }

    // pdfium 专用：只从「exe 所在目录」及其 third_party/pdfium 子目录按绝对全路径
    // 加载（不用裸库名/相对 CWD，防同名库劫持）。exe_dir 为 plat::exe_dir()。
    bool open_pdfium(const std::string& exe_dir)
    {
        std::string base = exe_dir;
        while (!base.empty() && (base.back() == '/' || base.back() == '\\'))
            base.pop_back();
        if (base.empty()) return false;
#ifdef _WIN32
        const DWORD flags = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32;
        const std::wstring wbase = utf8_to_wstring(base);
        handle_ = reinterpret_cast<void*>(
            LoadLibraryExW((wbase + L"\\pdfium.dll").c_str(), nullptr, flags));
        if (!handle_)
            handle_ = reinterpret_cast<void*>(
                LoadLibraryExW((wbase + L"\\third_party\\pdfium\\pdfium.dll").c_str(),
                               nullptr, flags));
#else
        handle_ = dlopen((base + "/libpdfium.so").c_str(), RTLD_LAZY | RTLD_LOCAL);
        if (!handle_)
            handle_ = dlopen((base + "/third_party/pdfium/libpdfium.so").c_str(),
                             RTLD_LAZY | RTLD_LOCAL);
#endif
        return handle_ != nullptr;
    }

    void* symbol(const char* name) const {
        if (!handle_ || !name || !*name) return nullptr;
#ifdef _WIN32
        return reinterpret_cast<void*>(GetProcAddress(reinterpret_cast<HMODULE>(handle_), name));
#else
        return dlsym(handle_, name);
#endif
    }

    // 最近一次加载失败的诊断串（Win=错误码；Linux=dlerror）。
    std::string last_error() const {
#ifdef _WIN32
        return "GetLastError=" + std::to_string(GetLastError());
#else
        const char* e = dlerror();
        return e ? std::string(e) : std::string("dlerror=null");
#endif
    }

    void close() {
        if (!handle_) return;
#ifdef _WIN32
        FreeLibrary(reinterpret_cast<HMODULE>(handle_));
#else
        dlclose(handle_);
#endif
        handle_ = nullptr;
    }

private:
    void* handle_ = nullptr;
};

} // namespace plat
