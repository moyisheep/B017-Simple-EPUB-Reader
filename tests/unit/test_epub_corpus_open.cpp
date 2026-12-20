// tests/unit/test_epub_corpus_open.cpp —— 语料批量打开回归工具（SIMP-21 固化）
//
// 目的：一次跑完一个 EPUB 语料目录，逐本记录「能否打开、spine 结构、失败码/阶段」，
// 产出一份 CSV 作为容器层改动的回归基线。**不是渲染质量评价**。
//
// 形态：一本书一子进程（自我重入 `--one`），超时 Kill / 崩溃由父进程判定，
// 因此单本卡死或崩溃不会污染整批。默认不进全量 ctest：语料目录在工作区外，
// 由 CMake 选项 SR_ENABLE_CORPUS_TESTS 开启本目标，运行期再用参数/环境变量给语料。
//
// 用法：
//   epub_corpus_open --corpus <dir> [--csv <out.csv>] [--timeout 60] [--limit N]
//                    [--min-books 50] [--allow DRM-01,ENC-01] [--list <每行一个路径的清单>]
//   epub_corpus_open --one <book>            （内部子模式，父进程调用）
//
// 语料目录也可由环境变量 SR_CORPUS_DIR 提供；两者都没有 → 打印用法并返回 2（视为 SKIP）。
// 退出码：0 = 全部成功（白名单错误码计为 EXPECTED，不算失败）
//         1 = 存在未白名单的失败 / 超时 / 崩溃
//         2 = 用法错误或未提供语料目录（SKIP）
//         3 = 发现的本数低于 --min-books（语料疑似缩小；默认 50，0 关闭）
//
// 两条踩过的坑，勿"优化"回去：
//   1. 取命令行参数必须走 GetCommandLineW + CommandLineToArgvW（或 wmain）。MSVC 的
//      char** argv 是按 ACP 转换出来的，带 ç/ı/• 等字符的文件名会变成 '?'，探针会把
//      "打不开"误报成 ZIP-01/NotFound —— SIMP-21 首轮就这样污染了 8/360 个样本。
//   2. 绝不 fclose(stdout)。收尾关掉 stdout 会让后续 printf 触发
//      FAST_FAIL_INVALID_ARG (0xC0000409)，看起来像"产品退出期崩溃"，实际是探针 bug。
#include "BookFactory.h"
#include "Book.h"
#include "LoadFailure.h"
#include "TextUtil.h"
#include "Platform.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

// ---------------------------------------------------------------- 子进程执行

struct ChildResult {
    bool        started = false;
    bool        timed_out = false;
    int         exit_code = -1;
    long long   wall_ms = 0;
    std::string output;   // 子进程 stdout+stderr 合并
};

std::string self_exe_path() {
#if defined(_WIN32)
    wchar_t buf[32768];
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0 || n >= std::size(buf)) return {};
    return plat::utf16_to_utf8(reinterpret_cast<const char16_t*>(buf), n);
#else
    std::error_code ec;
    const fs::path p = fs::read_symlink("/proc/self/exe", ec);
    return ec ? std::string() : p.u8string();
#endif
}

#if defined(_WIN32)
// 按 CreateProcess 的解析规则给参数加引号（路径里可能有空格/中文，双引号需转义）。
std::wstring quote_arg(const std::string& utf8) {
    const std::u16string u16 = plat::utf8_to_utf16(utf8);
    std::wstring s(u16.begin(), u16.end());
    std::wstring out = L"\"";
    size_t backslashes = 0;
    for (wchar_t c : s) {
        if (c == L'\\') {
            ++backslashes;
            continue;
        }
        if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
            continue;
        }
        out.append(backslashes, L'\\');
        backslashes = 0;
        out.push_back(c);
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}
#endif

// 启动 <exe> --one <book>，捕获合并输出，超时则强杀。返回退出码/耗时/输出。
ChildResult run_child(const std::string& book_path, int timeout_sec) {
    ChildResult result;
    const std::string exe = self_exe_path();
    if (exe.empty()) return result;

#if defined(_WIN32)
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE read_end = nullptr;
    HANDLE write_end = nullptr;
    if (!CreatePipe(&read_end, &write_end, &sa, 0)) return result;
    SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = write_end;
    si.hStdError = write_end;
    si.hStdInput = nullptr;

    PROCESS_INFORMATION pi{};
    std::wstring cmd = quote_arg(exe) + L" --one " + quote_arg(book_path);
    const auto begin = Clock::now();
    const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(write_end);
    if (!ok) {
        CloseHandle(read_end);
        return result;
    }
    result.started = true;

    const DWORD wait_ms = static_cast<DWORD>(timeout_sec > 0 ? timeout_sec * 1000 : 0);
    const DWORD waited = WaitForSingleObject(pi.hProcess, wait_ms == 0 ? INFINITE : wait_ms);
    if (waited == WAIT_TIMEOUT) {
        result.timed_out = true;
        TerminateProcess(pi.hProcess, 0xC000013A);
        WaitForSingleObject(pi.hProcess, 5000);
    }
    result.wall_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                         Clock::now() - begin).count();
    DWORD code = 0;
    if (GetExitCodeProcess(pi.hProcess, &code)) result.exit_code = static_cast<int>(code);

    char buf[4096];
    DWORD got = 0;
    while (ReadFile(read_end, buf, sizeof(buf), &got, nullptr) && got > 0) {
        result.output.append(buf, got);
    }
    CloseHandle(read_end);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
#else
    int fds[2];
    if (pipe(fds) != 0) return result;
    const auto begin = Clock::now();
    const pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return result;
    }
    if (pid == 0) {
        dup2(fds[1], STDOUT_FILENO);
        dup2(fds[1], STDERR_FILENO);
        close(fds[0]);
        close(fds[1]);
        std::vector<std::string> argv_storage{exe, "--one", book_path};
        std::vector<char*> argv;
        for (auto& s : argv_storage) argv.push_back(s.data());
        argv.push_back(nullptr);
        execv(exe.c_str(), argv.data());
        _exit(127);
    }
    close(fds[1]);
    result.started = true;
    int status = 0;
    bool done = false;
    while (true) {
        const pid_t got = waitpid(pid, &status, WNOHANG);
        if (got == pid) {
            done = true;
            break;
        }
        if (timeout_sec > 0 &&
            std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - begin).count() >=
                timeout_sec) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            result.timed_out = true;
            done = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    result.wall_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                         Clock::now() - begin).count();
    if (done && !result.timed_out) {
        result.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }
    char buf[4096];
    ssize_t got = 0;
    while ((got = read(fds[0], buf, sizeof(buf))) > 0) result.output.append(buf, got);
    close(fds[0]);
#endif
    return result;
}

// ---------------------------------------------------------------- 子模式：单本探测

std::vector<std::string> utf8_args(int argc, char** argv) {
    std::vector<std::string> out;
#if defined(_WIN32)
    int n = 0;
    LPWSTR* wide = CommandLineToArgvW(GetCommandLineW(), &n);
    if (wide) {
        for (int i = 0; i < n; ++i) {
            out.push_back(plat::utf16_to_utf8(
                reinterpret_cast<const char16_t*>(wide[i]), wcslen(wide[i])));
        }
        LocalFree(wide);
        return out;
    }
#endif
    for (int i = 0; i < argc; ++i) out.push_back(argv[i] ? argv[i] : "");
    return out;
}

std::string one_line(const std::string& in, size_t max_len = 400) {
    std::string s = in;
    for (char& c : s) {
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    }
    if (s.size() > max_len) {
        s.resize(max_len);
        s += "...";
    }
    return s;
}

// 章节内容是否像 XHTML/HTML 标记：平台加密书里 container.xml 偶尔仍能解析，
// 只看 load() 返回值会漏判"打开成功但正文是密文"。
bool looks_markup(const std::string& html) {
    size_t i = 0;
    if (html.size() >= 3 && static_cast<unsigned char>(html[0]) == 0xEF &&
        static_cast<unsigned char>(html[1]) == 0xBB &&
        static_cast<unsigned char>(html[2]) == 0xBF) {
        i = 3;
    }
    const size_t n = html.size() < 4096 ? html.size() : 4096;
    for (; i < n; ++i) {
        const char c = html[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        return c == '<';
    }
    return false;
}

const char* kind_name(LoadErrorKind kind) {
    switch (kind) {
        case LoadErrorKind::None:        return "none";
        case LoadErrorKind::NotFound:    return "not_found";
        case LoadErrorKind::Unsupported: return "unsupported";
        case LoadErrorKind::Corrupt:     return "corrupt";
        case LoadErrorKind::Encrypted:   return "encrypted";
        case LoadErrorKind::Io:          return "io";
    }
    return "?";
}

int run_one(const std::string& book_path) {
    std::string status = "FAIL";
    long long load_ms = 0;
    long long content_ms = 0;
    unsigned long long file_bytes = 0;
    std::string format, version, title, author;
    size_t spine_count = 0, toc_count = 0;
    size_t ch1_bytes = 0, ch_mid_bytes = 0, ch_last_bytes = 0;
    bool ch1_markup = false, ch_last_markup = false;
    std::string code, stage, error, detail;
    int kind = 0;
    std::string kind_text = "none";

    std::printf("#phase=create\n");
    std::fflush(stdout);
    std::shared_ptr<Book> book = BookFactory::create(book_path);
    if (!book) {
        code = "FMT-01";
        stage = "probe";
        error = "BookFactory::create returned nullptr (unsupported format)";
    } else {
        if (FILE* bf = bookutil::fopen_utf8(book_path, "rb")) {
            bookutil::fseek64(bf, 0, SEEK_END);
            const long long size = bookutil::ftell64(bf);
            if (size > 0) file_bytes = static_cast<unsigned long long>(size);
            std::fclose(bf);
        }
        std::printf("#phase=load\n");
        std::fflush(stdout);
        const auto begin = Clock::now();
        const bool loaded = book->load(book_path);
        load_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      Clock::now() - begin).count();

        if (!loaded) {
            const bookfail::LoadFailure& failure = book->load_failure();
            kind = static_cast<int>(book->load_error_kind());
            kind_text = kind_name(book->load_error_kind());
            error = book->get_error();
            stage = bookfail::stage_name(failure.stage);
            if (stage.empty()) stage = bookfail::stage_name(bookfail::default_stage(kind));
            code = failure.code;
            if (code.empty()) code = bookfail::default_code(kind);
            detail = failure.detail.empty() ? failure.message : failure.detail;
        } else {
            status = "OK";
            format = book->format_info().format_name;
            version = book->get_version();
            title = book->get_title();
            author = book->get_author();
            const std::vector<OCFRef>& spine = book->get_spine();
            spine_count = spine.size();
            toc_count = book->get_ocf_package().toc.size();

            std::printf("#phase=content\n");
            std::fflush(stdout);
            const auto begin = Clock::now();
            if (spine_count > 0) {
                const ChapterContent first = book->get_content(spine.front().href);
                ch1_bytes = first.html.size();
                ch1_markup = looks_markup(first.html);
                if (spine_count > 1) {
                    const ChapterContent last = book->get_content(spine.back().href);
                    ch_last_bytes = last.html.size();
                    ch_last_markup = looks_markup(last.html);
                    const ChapterContent mid = book->get_content(spine[spine_count / 2].href);
                    ch_mid_bytes = mid.html.size();
                } else {
                    ch_mid_bytes = ch1_bytes;
                    ch_last_bytes = ch1_bytes;
                    ch_last_markup = ch1_markup;
                }
            }
            content_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             Clock::now() - begin).count();
        }
    }

    std::printf("status=%s\n", status.c_str());
    std::printf("load_ms=%lld\n", load_ms);
    std::printf("content_ms=%lld\n", content_ms);
    std::printf("size_bytes=%llu\n", file_bytes);
    std::printf("format=%s\n", one_line(format, 40).c_str());
    std::printf("version=%s\n", one_line(version, 40).c_str());
    std::printf("title=%s\n", one_line(title).c_str());
    std::printf("author=%s\n", one_line(author).c_str());
    std::printf("spine=%llu\n", static_cast<unsigned long long>(spine_count));
    std::printf("toc=%llu\n", static_cast<unsigned long long>(toc_count));
    std::printf("ch1_bytes=%llu\n", static_cast<unsigned long long>(ch1_bytes));
    std::printf("ch1_markup=%d\n", ch1_markup ? 1 : 0);
    std::printf("ch_mid_bytes=%llu\n", static_cast<unsigned long long>(ch_mid_bytes));
    std::printf("ch_last_bytes=%llu\n", static_cast<unsigned long long>(ch_last_bytes));
    std::printf("ch_last_markup=%d\n", ch_last_markup ? 1 : 0);
    std::printf("code=%s\n", code.c_str());
    std::printf("stage=%s\n", stage.c_str());
    std::printf("detail=%s\n", one_line(detail).c_str());
    std::printf("error=%s\n", one_line(error).c_str());
    std::printf("kind=%d\n", kind);
    std::printf("kind_name=%s\n", kind_text.c_str());
    std::fflush(stdout);
    return 0;   // 结果由 status 字段表达；父进程按退出码只判崩溃
}

// ---------------------------------------------------------------- 父模式

struct BookRow {
    std::string file;          // 相对语料根
    std::string status;        // OK | FAIL | TIMEOUT | CRASH
    std::string verdict;       // OK | EXPECTED | FAIL | TIMEOUT | CRASH
    std::string kv_raw;
    std::string code;
    std::string stage;
    int         exit_code = -1;
    long long   wall_ms = 0;
    size_t      spine = 0;
};

std::string csv_quote(const std::string& in) {
    std::string out = "\"";
    for (char c : in) {
        if (c == '"') out += "\"\"";
        else out += c;
    }
    out += '"';
    return out;
}

std::string kv_value(const std::string& kv_raw, const char* key) {
    const std::string needle = std::string(key) + "=";
    size_t pos = 0;
    while (pos < kv_raw.size()) {
        const size_t end = kv_raw.find('\n', pos);
        const std::string line = kv_raw.substr(pos, end == std::string::npos ? std::string::npos
                                                                           : end - pos);
        if (line.rfind(needle, 0) == 0) {
            std::string value = line.substr(needle.size());
            while (!value.empty() && (value.back() == '\r' || value.back() == '\n')) {
                value.pop_back();
            }
            return value;
        }
        if (end == std::string::npos) break;
        pos = end + 1;
    }
    return {};
}

std::vector<std::string> split_list(const std::string& text, char sep) {
    std::vector<std::string> out;
    std::string current;
    for (char c : text) {
        if (c == sep) {
            out.push_back(current);
            current.clear();
        } else {
            current += c;
        }
    }
    out.push_back(current);
    return out;
}

bool in_allow_list(const std::vector<std::string>& allow, const std::string& code) {
    for (const auto& item : allow) {
        if (item == code) return true;
    }
    return false;
}

void print_usage() {
    std::fprintf(stderr,
                 "usage: epub_corpus_open --corpus <dir> [--csv <out.csv>] [--timeout 60]\n"
                 "                        [--limit N] [--min-books 50] [--allow DRM-01,...]\n"
                 "                        [--list <file>]\n"
                 "  corpus dir may also come from env SR_CORPUS_DIR\n"
                 "  exit: 0 all ok/expected, 1 real failures, 2 usage or missing corpus,\n"
                 "        3 corpus smaller than --min-books (suspected shrink)\n");
}

int run_corpus(const std::string& corpus, const std::string& csv_path, int timeout_sec,
               int limit, int min_books, const std::vector<std::string>& allow,
               const std::string& list_file) {
    std::error_code ec;
    std::vector<std::string> books;
    if (!list_file.empty()) {
        if (FILE* f = bookutil::fopen_utf8(list_file, "rb")) {
            std::string text;
            char buf[4096];
            size_t got = 0;
            while ((got = std::fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, got);
            std::fclose(f);
            for (auto& line : split_list(text, '\n')) {
                std::string trimmed = line;
                while (!trimmed.empty() &&
                       (trimmed.back() == '\r' || trimmed.back() == ' ')) {
                    trimmed.pop_back();
                }
                if (!trimmed.empty()) books.push_back(trimmed);
            }
        }
    } else {
        if (!fs::is_directory(plat::fs_path_from_utf8(corpus), ec)) {
            std::fprintf(stderr, "corpus dir not found: %s\n", corpus.c_str());
            return 2;
        }
        for (auto it = fs::recursive_directory_iterator(plat::fs_path_from_utf8(corpus), ec);
             it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (ec) break;
            if (!it->is_regular_file(ec)) continue;
            std::string name = it->path().filename().u8string();
            std::string lower = name;
            for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (lower.size() > 5 && lower.compare(lower.size() - 5, 5, ".epub") == 0) {
                books.push_back(it->path().u8string());
            }
        }
        std::sort(books.begin(), books.end());
    }
    // 静默失效防线：样本目录缩小是这类批量验证最典型的假绿来源（跑 19 本全过，看起来一切正常）。
    // 阈值按「发现到的总数」判定，--limit 只控制实际跑多少本，不影响闸门。
    if (min_books > 0 && books.size() < static_cast<size_t>(min_books)) {
        std::fprintf(stderr,
                     "corpus too small: found %zu .epub, expected at least %d -- 语料疑似缩小\n",
                     books.size(), min_books);
        return 3;
    }
    if (limit > 0 && books.size() > static_cast<size_t>(limit)) books.resize(limit);
    if (books.empty()) {
        std::fprintf(stderr, "no .epub found under: %s\n", corpus.c_str());
        return 2;
    }

    std::printf("corpus books: %zu (allow: ", books.size());
    for (size_t i = 0; i < allow.size(); ++i) {
        std::printf("%s%s", i ? "," : "", allow[i].c_str());
    }
    std::printf(")\n");
    std::fflush(stdout);

    std::vector<BookRow> rows;
    rows.reserve(books.size());
    const auto started = Clock::now();
    for (size_t i = 0; i < books.size(); ++i) {
        const ChildResult child = run_child(books[i], timeout_sec);
        BookRow row;
        if (!corpus.empty() && books[i].rfind(corpus, 0) == 0) {
            row.file = books[i].substr(corpus.size());
            while (!row.file.empty() && (row.file[0] == '/' || row.file[0] == '\\')) {
                row.file.erase(row.file.begin());
            }
        } else {
            row.file = books[i];
        }
        row.wall_ms = child.wall_ms;
        row.exit_code = child.exit_code;
        row.kv_raw = child.output;
        const std::string status = kv_value(child.output, "status");
        if (child.timed_out) row.status = "TIMEOUT";
        else if (status.empty()) row.status = "CRASH";
        else row.status = status;
        row.code = kv_value(child.output, "code");
        row.stage = kv_value(child.output, "stage");
        const std::string spine_text = kv_value(child.output, "spine");
        row.spine = spine_text.empty() ? 0 : static_cast<size_t>(std::strtoull(spine_text.c_str(), nullptr, 10));

        if (row.status == "OK") row.verdict = "OK";
        else if (row.status == "FAIL") row.verdict = in_allow_list(allow, row.code) ? "EXPECTED" : "FAIL";
        else row.verdict = row.status;

        std::printf("[%zu/%zu] %6lldms %-8s spine=%-5zu %s%s\n", i + 1, books.size(),
                    row.wall_ms, row.status.c_str(), row.spine, row.file.c_str(),
                    row.code.empty() ? "" : ("  " + row.code).c_str());
        std::fflush(stdout);
        rows.push_back(row);
    }
    const long long total_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   Clock::now() - started).count();

    size_t ok = 0, expected = 0, failed = 0, timed_out = 0, crashed = 0;
    for (const auto& row : rows) {
        if (row.verdict == "OK") ++ok;
        else if (row.verdict == "EXPECTED") ++expected;
        else if (row.verdict == "FAIL") ++failed;
        else if (row.verdict == "TIMEOUT") ++timed_out;
        else ++crashed;
    }

    std::vector<std::pair<std::string, size_t>> by_code;
    for (const auto& row : rows) {
        if (row.status == "OK") continue;
        const std::string key = row.code.empty() ? row.status : row.code;
        auto hit = std::find_if(by_code.begin(), by_code.end(),
                                [&](const auto& item) { return item.first == key; });
        if (hit == by_code.end()) by_code.emplace_back(key, 1);
        else ++hit->second;
    }
    std::sort(by_code.begin(), by_code.end(),
              [](const auto& a, const auto& b) { return a.second > b.second; });

    if (!csv_path.empty()) {
        FILE* csv = bookutil::fopen_utf8(csv_path, "wb");
        if (!csv) {
            std::fprintf(stderr, "cannot write csv: %s\n", csv_path.c_str());
        } else {
            std::fprintf(csv,
                         "file,result,verdict,exit_code,wall_ms,load_ms,content_ms,size_bytes,"
                         "format,version,title,author,spine,toc,ch1_bytes,ch1_markup,"
                         "ch_mid_bytes,ch_last_bytes,ch_last_markup,code,stage,kind,error,detail\n");
            for (const auto& row : rows) {
                const auto value = [&](const char* key) { return kv_value(row.kv_raw, key); };
                std::fprintf(csv, "%s,%s,%s,%d,%lld,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s\n",
                             csv_quote(row.file).c_str(),
                             csv_quote(row.status).c_str(),
                             csv_quote(row.verdict).c_str(),
                             row.exit_code, row.wall_ms,
                             value("load_ms").c_str(), value("content_ms").c_str(),
                             value("size_bytes").c_str(), value("format").c_str(),
                             value("version").c_str(), csv_quote(value("title")).c_str(),
                             csv_quote(value("author")).c_str(), value("spine").c_str(),
                             value("toc").c_str(), value("ch1_bytes").c_str(),
                             value("ch1_markup").c_str(), value("ch_mid_bytes").c_str(),
                             value("ch_last_bytes").c_str(), value("ch_last_markup").c_str(),
                             csv_quote(value("code")).c_str(),
                             csv_quote(value("stage")).c_str(),
                             csv_quote(value("kind_name")).c_str(),
                             csv_quote(value("error")).c_str(),
                             csv_quote(value("detail")).c_str());
            }
            std::fclose(csv);
        }
    }

    std::printf("\n== summary ==\n");
    std::printf("books=%zu ok=%zu expected=%zu fail=%zu timeout=%zu crash=%zu total=%.1fs\n",
                rows.size(), ok, expected, failed, timed_out, crashed, total_ms / 1000.0);
    for (const auto& item : by_code) {
        std::printf("  code %-8s x%zu\n", item.first.c_str(), item.second);
    }
    if (!csv_path.empty()) std::printf("csv: %s\n", csv_path.c_str());

    return (failed + timed_out + crashed) == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    const std::vector<std::string> args = utf8_args(argc, argv);

    // 子模式：只探一本，结果打到 stdout（父进程解析）。
    if (args.size() >= 3 && args[1] == "--one") return run_one(args[2]);

    std::string corpus;
    std::string csv_path;
    std::string list_file;
    int timeout_sec = 60;
    int limit = 0;
    int min_books = 50;
    std::vector<std::string> allow{"DRM-01"};

    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& arg = args[i];
        const auto next = [&](const char* name) -> std::string {
            if (i + 1 >= args.size()) {
                std::fprintf(stderr, "missing value for %s\n", name);
                return {};
            }
            return args[++i];
        };
        if (arg == "--corpus") corpus = next("--corpus");
        else if (arg == "--csv") csv_path = next("--csv");
        else if (arg == "--list") list_file = next("--list");
        else if (arg == "--timeout") timeout_sec = std::atoi(next("--timeout").c_str());
        else if (arg == "--limit") limit = std::atoi(next("--limit").c_str());
        else if (arg == "--min-books") min_books = std::atoi(next("--min-books").c_str());
        else if (arg == "--allow") allow = split_list(next("--allow"), ',');
        else if (arg == "--help" || arg == "-h") {
            print_usage();
            return 0;
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", arg.c_str());
            print_usage();
            return 2;
        }
    }

    if (corpus.empty()) {
        if (const char* env = std::getenv("SR_CORPUS_DIR"); env && *env) corpus = env;
    }
    if (corpus.empty() && list_file.empty()) {
        print_usage();
        return 2;   // SKIP：没有语料目录时不判失败
    }
    while (!corpus.empty() && (corpus.back() == '/' || corpus.back() == '\\')) corpus.pop_back();
    return run_corpus(corpus, csv_path, timeout_sec, limit, min_books, allow, list_file);
}
