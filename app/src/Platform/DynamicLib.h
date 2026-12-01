// ============================================================
// DynamicLib.h —— 跨平台动态库加载中性接口（Win32 LoadLibrary / POSIX dlopen）
// 用于 PDFBook 等运行时可选加载的原生库（如 pdfium）。平台分支只出现在
// 平台后端 TU（win32/DynamicLib_win.cpp、linux/DynamicLib_posix.cpp）；
// core/Book 层只依赖此处的中性接口，路径一律 UTF-8 窄串。
// ============================================================
#pragma once

#include <string>

namespace plat {

class DynamicLib {
public:
    DynamicLib() = default;
    ~DynamicLib() { close(); }

    DynamicLib(const DynamicLib&) = delete;
    DynamicLib& operator=(const DynamicLib&) = delete;

    bool is_open() const { return handle_ != nullptr; }
    void* handle() const { return handle_; }

    // UTF-8 路径打开；平台后端内部转原生宽/窄形式。
    bool open(const char* utf8_path);

    // pdfium 专用：只从「exe 所在目录」及其 third_party/pdfium 子目录按绝对全路径
    // 加载（不用裸库名/相对 CWD，防同名库劫持）。exe_dir 为 plat::exe_dir()。
    bool open_pdfium(const std::string& exe_dir);

    void* symbol(const char* name) const;

    // 最近一次加载失败的诊断串（Win=错误码；Linux=dlerror）。
    std::string last_error() const;

    void close();

private:
    void* handle_ = nullptr;
};

} // namespace plat
