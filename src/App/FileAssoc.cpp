// FileAssoc.cpp — F12 文件关联只读查询 + 脚本生成实现（见 FileAssoc.h）。
#include "FileAssoc.h"
#include "../Core/Lang.h"   // 生成脚本内的说明文字随界面语言（key: assoc.ps1.*）

#include <algorithm>
#include <cctype>
#include <sstream>

#if defined(_WIN32)
#include <windows.h>
#include <winreg.h>
#pragma comment(lib, "advapi32.lib")
#endif

namespace file_assoc {

std::vector<std::string> default_extensions()
{
    return {".epub", ".mobi", ".azw", ".azw3", ".prc", ".djvu", ".txt",
            ".html", ".htm", ".xhtml", ".md", ".chm", ".cbz", ".cbr", ".pdf"};
}

namespace {

std::string normalize_ext(std::string ext)
{
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!ext.empty() && ext.front() != '.') ext.insert(ext.begin(), '.');
    return ext;
}

#if defined(_WIN32)
std::wstring utf8_to_wide(const std::string& s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()),
                                      nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// 只读读取 HKCU 下某键的默认（或指定）字符串值；失败返回空。
std::string read_hkcu_string(const std::wstring& subkey, const wchar_t* valueName)
{
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, KEY_READ, &hKey) != ERROR_SUCCESS)
        return {};
    DWORD type = 0, cb = 0;
    LSTATUS st = RegQueryValueExW(hKey, valueName, nullptr, &type, nullptr, &cb);
    std::string result;
    if (st == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && cb > 0) {
        std::wstring buf(cb / sizeof(wchar_t), L'\0');
        st = RegQueryValueExW(hKey, valueName, nullptr, &type,
                              reinterpret_cast<BYTE*>(buf.data()), &cb);
        if (st == ERROR_SUCCESS) {
            int len = static_cast<int>(wcslen(buf.c_str()));
            if (len > 0) {
                const int n = WideCharToMultiByte(CP_UTF8, 0, buf.c_str(), len,
                                                  nullptr, 0, nullptr, nullptr);
                result.resize(n);
                WideCharToMultiByte(CP_UTF8, 0, buf.c_str(), len, result.data(), n,
                                    nullptr, nullptr);
            }
        }
    }
    RegCloseKey(hKey);
    return result;
}
#endif

} // namespace

AssocStatus query(const std::string& ext)
{
    AssocStatus st;
#if defined(_WIN32)
    const std::string e = normalize_ext(ext);
    if (e.empty()) return st;
    const std::wstring extKey = L"Software\\Classes\\" + utf8_to_wide(e);
    st.progId = read_hkcu_string(extKey, nullptr);   // 默认值 = ProgID
    if (!st.progId.empty()) {
        st.registered = true;
        const std::wstring cmdKey =
            L"Software\\Classes\\" + utf8_to_wide(st.progId) + L"\\shell\\open\\command";
        st.command = read_hkcu_string(cmdKey, nullptr);
    }
#else
    (void)ext;
#endif
    return st;
}

std::string build_ps1(const std::string& exePath, const std::vector<std::string>& exts)
{
    const std::string progId = "SimpleReader.Book";
    std::ostringstream os;
    os << "# " << lang::tr_or("assoc.ps1.title", "SimpleReader 文件关联注册脚本（F12）") << "\n";
    os << "# " << lang::tr_or("assoc.ps1.hint", "仅写入当前用户 HKCU（免管理员）；请在 PowerShell 中运行：") << "\n";
    os << "#   powershell -ExecutionPolicy Bypass -File register-simplereader-file-assoc.ps1\n";
    os << "$ErrorActionPreference = 'Stop'\n";
    os << "$exe = '" << exePath << "'\n";
    os << "$progId = '" << progId << "'\n";
    os << "$exts = @(";
    for (size_t i = 0; i < exts.size(); ++i) {
        if (i) os << ", ";
        os << "'" << normalize_ext(exts[i]) << "'";
    }
    os << ")\n";
    os << "foreach ($ext in $exts) {\n";
    os << "    New-Item -Path \"HKCU:\\Software\\Classes\\$ext\" -Force | Out-Null\n";
    os << "    Set-ItemProperty -Path \"HKCU:\\Software\\Classes\\$ext\" -Name '' -Value $progId\n";
    os << "    $cmdKey = \"HKCU:\\Software\\Classes\\$progId\\shell\\open\\command\"\n";
    os << "    New-Item -Path $cmdKey -Force | Out-Null\n";
    os << "    Set-ItemProperty -Path $cmdKey -Name '' -Value ('\"' + $exe + '\" \"%1\"')\n";
    os << "}\n";
    os << "Write-Host ('" << lang::tr_or("assoc.ps1.done", "SimpleReader 文件关联已注册") << ": ' + ($exts -join ', '))\n";
    os << "Write-Host '" << lang::tr_or("assoc.ps1.restart", "若资源管理器未立即生效，请重启资源管理器或重新登录。") << "'\n";
    return os.str();
}

std::string build_reg(const std::string& exePath, const std::vector<std::string>& exts)
{
    const std::string progId = "SimpleReader.Book";
    auto reg_escape = [](std::string s) {
        std::string out;
        for (char c : s) {
            if (c == '\\' || c == '"') out.push_back('\\');
            out.push_back(c);
        }
        return out;
    };
    std::ostringstream os;
    os << "Windows Registry Editor Version 5.00\n\n";
    for (const std::string& e : exts) {
        const std::string ext = normalize_ext(e);
        os << "[HKEY_CURRENT_USER\\Software\\Classes\\" << ext << "]\n";
        os << "@=\"" << progId << "\"\n\n";
        os << "[HKEY_CURRENT_USER\\Software\\Classes\\" << progId << "\\shell\\open\\command]\n";
        os << "@=\"\\\"" << reg_escape(exePath) << "\\\" \\\"%1\\\"\"\n\n";
    }
    return os.str();
}

} // namespace file_assoc
