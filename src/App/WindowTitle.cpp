// WindowTitle.cpp —— 窗口标题口径（书名/章名拼装、清理与截断）与落地。
//
// 口径唯一出口：开书入口与状态更新都走 apply_window_title；
// 书名口径统一走 window_book_title（EPUB metadata 名与 TXT 文件名一条线）。
#include "HostInternal.h"
#include "../Widgets/Widgets.h"
#include "AppSettings.h"
#include "HostState.h"
#include "../Book/Book.h"
#include <cstdlib>
#include <string>

namespace ui_portable {

// ---- moved from wx_portable_host.cpp line 4369 ----
std::string window_book_title(Book* b, const std::string& path)
{
    if (b) {
        const std::string title = b->get_title();
        if (!title.empty()) return title;
    }
    std::string name = path;
    const size_t slash = name.find_last_of("/\\");
    if (slash != std::string::npos) name = name.substr(slash + 1);
    const size_t dot = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0) name = name.substr(0, dot);
    return name.empty() ? path : name;
}


static constexpr std::size_t kMaxWindowTitleChars = 64;

static std::u32string title_utf8_decode(const std::string& s)
{
    std::u32string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        std::size_t len = 0;
        char32_t cp = 0;
        if (c < 0x80) { cp = c; len = 1; }
        else if ((c >> 5) == 0x6) { cp = c & 0x1Fu; len = 2; }
        else if ((c >> 4) == 0xE) { cp = c & 0x0Fu; len = 3; }
        else if ((c >> 3) == 0x1E) { cp = c & 0x07u; len = 4; }
        else { ++i; continue; }
        if (i + len > s.size()) break;
        bool ok = true;
        for (std::size_t k = 1; k < len; ++k) {
            const unsigned char b = static_cast<unsigned char>(s[i + k]);
            if ((b & 0xC0) != 0x80) { ok = false; break; }
            cp = (cp << 6) | (b & 0x3Fu);
        }
        if (!ok) { ++i; continue; }
        out.push_back(cp);
        i += len;
    }
    return out;
}

static std::string title_utf8_encode(const std::u32string& s)
{
    std::string out;
    out.reserve(s.size() * 3);
    for (char32_t cp : s) {
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

std::string window_title_text(const std::string& book, const std::string& chapter)
{
    std::string raw = g_cfg.appName;
    if (!book.empty()) raw += " - " + book;
    if (!chapter.empty()) raw += " \xC2\xB7 " + chapter;   // " · "
    // 反臂开关：保留旧口径（不清理、不截断），用于证明同一二进制能把红复现出来。
    if (std::getenv("SR_WINDOW_TITLE_OLD") != nullptr) return raw;
    const std::u32string src = title_utf8_decode(raw);
    std::u32string out;
    out.reserve(src.size());
    bool pendingSpace = false;
    for (char32_t cp : src) {
        const bool ctrl = cp < 0x20 || (cp >= 0x7F && cp <= 0x9F);
        if (ctrl || cp == U' ' || cp == 0x3000) {
            pendingSpace = !out.empty();
            continue;
        }
        if (pendingSpace) {
            out.push_back(U' ');
            pendingSpace = false;
        }
        out.push_back(cp);
    }
    if (out.size() > kMaxWindowTitleChars) {
        out.resize(kMaxWindowTitleChars - 1);
        while (!out.empty() && out.back() == U' ') out.pop_back();
        out.push_back(0x2026);
    }
    return title_utf8_encode(out);
}

void apply_window_title(const std::string& book, const std::string& chapter)
{
    static std::string last;
    if (!g_host.canvas) return;
    std::string bookName = book;
    if (std::getenv("SR_WINDOW_TITLE_OLD") != nullptr) {
        // 旧口径（反臂）：书名取 active->title（文件名），专辑名不清理不截断。
        bookName = g_host.active ? g_host.active->title : std::string();
        const std::size_t dot = bookName.find_last_of('.');
        if (dot != std::string::npos && dot > 0 && bookName.size() - dot <= 5)
            bookName.resize(dot);
        // 旧实现按 std::wstring 拼装；这里给同一份 UTF-8 文本（对 ASCII 文件名等价）。
    }
    const std::string title = window_title_text(bookName, chapter);
    if (title == last) return;
    last = title;
    if (widgets::Widget* top = g_host.canvas ? g_host.canvas->top_level() : nullptr)
        top->set_title(title);
}


}  // namespace ui_portable
