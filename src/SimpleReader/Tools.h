#pragma once

// E2 拆分（docs/analysis/03-architecture-crossplatform.md 迁移步骤 2）：
//   Tools.h 收敛为**可移植纯算法**声明——实现单元 tools_text.cpp，
//   仅依赖标准库 + litehtml/gumbo/blake3，三平台（Win/Linux/macOS）可编译。
//   Win32 平台件（状态栏/定时器回调/对话框/HDC/DWrite 字体名等）声明在
//   ToolsWin.h，实现单元 tools_win.cpp，仅 Windows 壳使用。
//
// 历史：本头原为大杂烩（Windows.h/ShlObj/dwrite/litehtml 全量拖入），
// batch14 起 Book 层编码转换已收敛 plat::（Book/TextUtil.h），本头随之瘦身。

#include <string>
#include <string_view>
#include <filesystem>
#include <fstream>
#include <set>
#include <vector>
#include <cstdint>

#include <litehtml.h>
#include <gumbo.h>

namespace fs = std::filesystem;

// 自闭合标签集合
static const std::set<std::string> void_tags = {
    "area", "base", "br", "col", "embed", "hr", "img",
    "input", "keygen", "link", "meta", "param", "source",
    "track", "wbr"
};


struct HtmlFeatureFlags {
    bool has_svg = false;
    bool has_math = false;
    bool has_script = false;
    bool all() const { return has_svg && has_math && has_script; }
};

std::wstring seconds2string(int64_t sec);

std::string read_file(const fs::path& p);

int64_t nowUs();

std::string blade16(std::string_view data);

std::string base64_encode(const std::vector<uint8_t>& in);

std::string _escape_html(const std::string& s);

std::string to_lower(const std::string& str);

bool is_word_boundary(wchar_t ch);

bool ends_with(const std::string& str, const std::string& suffix);

bool is_image_url(const char* url);

HtmlFeatureFlags detect_html_features(const std::string& html) noexcept;

void gumbo_serialize(const GumboNode* node, std::string& out);

std::string generate_html(litehtml::element::ptr elem);

std::string get_document_html(litehtml::document::ptr doc);

void save_document_html(litehtml::document::ptr doc);

void LogPtrint(std::string txt);
