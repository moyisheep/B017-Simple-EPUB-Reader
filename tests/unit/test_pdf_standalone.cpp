// test_pdf_standalone —— pdfdoc 库的"可独立抽出"守卫（方案 §4.1 六条）。
//
// 静态扫描 src/Book/ 下的库文件（PDF*.h/.cpp 与 G4Decode.*，不含宿主适配 PDFBook.*）：
//   1. 不得 include 项目内其它模块的头（Book/OnDemand/Platform/mem/render/App…）；
//   2. 不得出现项目内命名空间（mem:: / plat:: / bookutil:: / bookio:: / sel:: / render:: …）；
//   3. 不得读环境变量（getenv）；
//   4. 每个库文件都必须在 namespace pdfdoc 里。
// 反臂：临时文件里加一行 `#include "Book.h"`，扫描必须报违规（证明检查器能红）。
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

int g_fail = 0;
int g_pass = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++g_fail;
    } else {
        ++g_pass;
    }
}

bool is_library_file(const std::string& name) {
    auto starts = [&](const char* p) { return name.rfind(p, 0) == 0; };
    auto ends = [&](const char* p) {
        const std::size_t n = std::char_traits<char>::length(p);
        return name.size() >= n && name.compare(name.size() - n, n, p) == 0;
    };
    const bool is_pdf = starts("PDF") && (ends(".h") || ends(".cpp"));
    const bool is_g4 = starts("G4Decode") && (ends(".h") || ends(".cpp"));
    if (!is_pdf && !is_g4) return false;
    if (name == "PDFBook.h" || name == "PDFBook.cpp") return false;   // 宿主适配，不进库
    return true;
}

// 返回违规行数（0 = 合法）。
int scan_violations(const std::string& text, std::string* detail = nullptr) {
    static const char* const kForbidden[] = {
        "\"Book.h\"", "\"OnDemand.h\"", "\"BookSource.h\"", "\"Platform.h\"",
        "\"MemoryBudget.h\"", "\"BoundedLruCache.h\"", "\"PageTextMap.h\"",
        "\"PageTextTypes.h\"", "\"PageRenderPlan.h\"",
        "\"../Render", "\"../App/", "\"../Core/", "\"../Platform/", "\"../Engine/",
        "mem::", "plat::", "bookutil::", "bookio::", "sel::", "render::",
        "booktext::", "bookfail::", "page_render::", "pagetext::", "getenv(",
    };
    int hits = 0;
    std::istringstream in(text);
    std::string line;
    int lineno = 0;
    while (std::getline(in, line)) {
        ++lineno;
        const std::size_t comment = line.find("//");
        if (comment != std::string::npos) line.erase(comment);
        for (const char* bad : kForbidden) {
            if (line.find(bad) != std::string::npos) {
                ++hits;
                if (detail) *detail = "line " + std::to_string(lineno) + ": " + line;
                break;
            }
        }
    }
    return hits;
}

bool read_file(const std::filesystem::path& p, std::string& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string src_dir = (argc > 1) ? argv[1] : ".";
    const std::string scratch = (argc > 2) ? argv[2] : ".";
    std::error_code ec0;
    std::filesystem::create_directories(scratch, ec0);

    int scanned = 0;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(src_dir, ec)) {
        if (!entry.is_regular_file()) continue;
        const std::string name = entry.path().filename().string();
        if (!is_library_file(name)) continue;
        ++scanned;
        std::string text;
        if (!read_file(entry.path(), text)) {
            check(false, ("readable: " + name).c_str());
            continue;
        }
        std::string detail;
        const int hits = scan_violations(text, &detail);
        if (hits > 0) {
            std::printf("VIOLATION in %s: %s\n", name.c_str(), detail.c_str());
        }
        check(hits == 0, ("standalone include/namespace rules: " + name).c_str());
        check(text.find("namespace pdfdoc") != std::string::npos,
              ("file lives in namespace pdfdoc: " + name).c_str());
    }
    check(scanned > 0, "scanned at least one library file (guard is not vacuous)");

    // ---- 反臂：检查器必须能发现违规（临时文件写在测试临时目录，自行删除） ----
    {
        const std::string bad_path = scratch + "/PDFBadGuard.h";
        {
            std::ofstream f(bad_path, std::ios::binary | std::ios::trunc);
            f << "#include \"Book.h\"\nnamespace pdfdoc { int x; }\n";
        }
        std::string text;
        const bool readable = read_file(bad_path, text);
        std::remove(bad_path.c_str());
        check(readable, "negative-control temp file readable");
        std::string detail;
        check(scan_violations(text, &detail) > 0, "negative control: Book.h include must be flagged");
    }

    std::printf("test_pdf_standalone: scanned=%d pass=%d fail=%d\n", scanned, g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
