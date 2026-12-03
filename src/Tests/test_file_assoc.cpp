// F12：文件关联脚本生成回归（只读查询不写注册表；脚本含 HKCU/扩展名/EXE）。
#include "../App/FileAssoc.h"

#include <cstdio>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

int main()
{
    using namespace file_assoc;

    const auto exts = default_extensions();
    CHECK(!exts.empty());
    bool hasEpub = false;
    for (const auto& e : exts) if (e == ".epub") hasEpub = true;
    CHECK(hasEpub);

    const std::string exe = "C:\\Program Files\\SimpleReader\\SimpleReader.exe";
    const std::string ps1 = build_ps1(exe, exts);
    CHECK(ps1.find("HKCU:") != std::string::npos);
    CHECK(ps1.find(".epub") != std::string::npos);
    CHECK(ps1.find("SimpleReader.exe") != std::string::npos);
    CHECK(ps1.find("SimpleReader.Book") != std::string::npos);
    CHECK(ps1.find("%1") != std::string::npos);

    const std::string reg = build_reg(exe, exts);
    CHECK(reg.find("Windows Registry Editor Version 5.00") != std::string::npos);
    CHECK(reg.find("HKEY_CURRENT_USER\\Software\\Classes\\.epub") != std::string::npos);
    CHECK(reg.find("SimpleReader.exe") != std::string::npos);
    // .reg 中反斜杠需双写转义。
    CHECK(reg.find("C:\\\\Program Files") != std::string::npos);

    // 只读查询不崩溃（Windows 上可能读到真实关联；非 Windows 恒 false）。
    AssocStatus st = query(".epub");
    CHECK(st.registered == (st.progId.empty() ? false : true));

    if (g_fail == 0) { std::printf("test_file_assoc: ALL PASS\n"); return 0; }
    std::printf("test_file_assoc: %d FAILURE(S)\n", g_fail);
    return 1;
}
