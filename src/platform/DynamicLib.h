// ============================================================
// DynamicLib.h —— 跨平台动态库加载（Win32 LoadLibrary / POSIX dlopen）
// 用于 PDFBook 等运行时可选加载的原生库（如 pdfium）。
// ============================================================
#pragma once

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
        int n = MultiByteToWideChar(CP_UTF8, 0, utf8_path, -1, nullptr, 0);
        if (n <= 0) return false;
        std::wstring w(static_cast<size_t>(n), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8_path, -1, w.data(), n);
        return open_wide(w.c_str());
#else
        handle_ = dlopen(utf8_path, RTLD_LAZY | RTLD_LOCAL);
        return handle_ != nullptr;
#endif
    }

    void* symbol(const char* name) const {
        if (!handle_ || !name || !*name) return nullptr;
#ifdef _WIN32
        return reinterpret_cast<void*>(GetProcAddress(reinterpret_cast<HMODULE>(handle_), name));
#else
        return dlsym(handle_, name);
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
