// ============================================================
// DynamicLib_posix.cpp —— DynamicLib POSIX 实现（dlopen/dlsym/dlclose）
// 仅在 CMake 非 WIN32 分支入选；路径字节透传（Linux 文件系统即 UTF-8 字节）。
// ============================================================
#include "../dynamic_lib.h"

#include <dlfcn.h>

namespace plat {

bool DynamicLib::open(const char* utf8_path)
{
    if (!utf8_path || !*utf8_path) return false;
    close();
    handle_ = dlopen(utf8_path, RTLD_LAZY | RTLD_LOCAL);
    return handle_ != nullptr;
}

bool DynamicLib::open_pdfium(const std::string& exe_dir)
{
    std::string base = exe_dir;
    while (!base.empty() && (base.back() == '/' || base.back() == '\\'))
        base.pop_back();
    if (base.empty()) return false;
    close();
    handle_ = dlopen((base + "/libpdfium.so").c_str(), RTLD_LAZY | RTLD_LOCAL);
    if (!handle_)
        handle_ = dlopen((base + "/third_party/pdfium/libpdfium.so").c_str(),
                         RTLD_LAZY | RTLD_LOCAL);
    return handle_ != nullptr;
}

void* DynamicLib::symbol(const char* name) const
{
    if (!handle_ || !name || !*name) return nullptr;
    return dlsym(handle_, name);
}

std::string DynamicLib::last_error() const
{
    const char* e = dlerror();
    return e ? std::string(e) : std::string("dlerror=null");
}

void DynamicLib::close()
{
    if (!handle_) return;
    dlclose(handle_);
    handle_ = nullptr;
}

} // namespace plat
