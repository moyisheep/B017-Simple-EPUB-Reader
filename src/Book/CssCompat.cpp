#include "CssCompat.h"

#include <cctype>
#include <string>
#include <unordered_set>

namespace bookcss {
namespace {

// litehtml 支持的无前缀属性里，语料中真的出现带前缀写法的那些。
// 只收「改了名一定有意义」的：名字被引擎认，值语义与原写法一致。
const std::unordered_set<std::string>& supported_prefixed_bases() {
    static const std::unordered_set<std::string> kNames = {
        "border-radius",
        "border-top-left-radius", "border-top-right-radius",
        "border-bottom-left-radius", "border-bottom-right-radius",
        "box-shadow", "box-sizing",
        "background-size", "background-clip", "background-origin",
        "background-repeat", "background-position",
        "flex", "flex-direction", "flex-wrap", "flex-flow",
        "justify-content", "align-items", "align-self", "align-content", "order",
        "columns", "column-count", "column-gap", "column-width",
        "transform-origin",   // 仅记录：transform 本身不支持，值改了也不画
        "appearance", "text-decoration", "user-select",
        // 语料里确实出现过的带前缀盒模型/溢出写法（-moz-padding-bottom、-webkit-overflow …）
        "margin", "margin-top", "margin-right", "margin-bottom", "margin-left",
        "padding", "padding-top", "padding-right", "padding-bottom", "padding-left",
        "overflow",
        "hyphens",            // 仅记录：引擎暂不支持 hyphens，留着等待引擎补齐
    };
    return kNames;
}

bool starts_with(const std::string& s, const char* prefix) {
    const std::size_t n = std::char_traits<char>::length(prefix);
    return s.size() >= n && s.compare(0, n, prefix) == 0;
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool is_name_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_';
}

bool is_overflow_value(const std::string& v) {
    return v == "visible" || v == "hidden" || v == "scroll" || v == "auto";
}

} // namespace

std::string map_property(const std::string& name) {
    const std::string n = lower(name);
    static const char* kPrefixes[] = {"-webkit-", "-moz-", "-ms-", "-o-", "-epub-", "-khtml-"};
    for (const char* prefix : kPrefixes) {
        if (starts_with(n, prefix)) {
            const std::string base = n.substr(std::char_traits<char>::length(prefix));
            if (supported_prefixed_bases().count(base)) return base;
            return {};
        }
    }
    return {};
}

std::string normalize(const std::string& css) {
    std::string out;
    out.reserve(css.size());

    bool in_comment = false;
    bool in_string = false;
    bool in_url = false;
    char quote = 0;
    int depth = 0;
    // 声明块里「下一个标识符是属性名」：'{' 之后或 ';' 之后成立，':' 之后失效。
    bool expect_prop = false;

    std::size_t i = 0;
    const std::size_t n = css.size();
    while (i < n) {
        const char c = css[i];

        if (in_comment) {
            out.push_back(c);
            if (c == '*' && i + 1 < n && css[i + 1] == '/') {
                out.push_back('/');
                i += 2;
                in_comment = false;
                continue;
            }
            ++i;
            continue;
        }
        if (in_string) {
            out.push_back(c);
            if (c == '\\' && i + 1 < n) {
                out.push_back(css[i + 1]);
                i += 2;
                continue;
            }
            if (c == quote) in_string = false;
            ++i;
            continue;
        }
        if (in_url) {
            out.push_back(c);
            if (c == ')') in_url = false;
            ++i;
            continue;
        }

        if (c == '/' && i + 1 < n && css[i + 1] == '*') {
            out.push_back(c);
            out.push_back('*');
            i += 2;
            in_comment = true;
            continue;
        }
        if (c == '"' || c == '\'') {
            out.push_back(c);
            quote = c;
            in_string = true;
            ++i;
            continue;
        }
        if ((c == 'u' || c == 'U') && i + 3 < n &&
            std::tolower(static_cast<unsigned char>(css[i + 1])) == 'r' &&
            std::tolower(static_cast<unsigned char>(css[i + 2])) == 'l' && css[i + 3] == '(') {
            out.append(css, i, 4);
            i += 4;
            in_url = true;
            continue;
        }

        if (c == '{') {
            ++depth;
            expect_prop = true;
            out.push_back(c);
            ++i;
            continue;
        }
        if (c == '}') {
            if (depth > 0) --depth;
            expect_prop = false;
            out.push_back(c);
            ++i;
            continue;
        }
        if (c == ';') {
            expect_prop = (depth > 0);
            out.push_back(c);
            ++i;
            continue;
        }

        if (expect_prop && depth > 0 && (is_name_char(c) || c == '-')) {
            // 读属性名
            std::size_t j = i;
            while (j < n && is_name_char(css[j])) ++j;
            const std::string name = css.substr(i, j - i);
            // 名字后必须是 ':'（允许空白），否则是选择器/其他语法，原样输出
            std::size_t k = j;
            while (k < n && (css[k] == ' ' || css[k] == '\t' || css[k] == '\r' || css[k] == '\n')) ++k;
            if (k >= n || css[k] != ':') {
                out.append(name);
                i = j;
                continue;
            }
            // 取值（到 ';' 或 '}' 为止，跳过字符串）
            std::size_t v = k + 1;
            std::size_t vend = v;
            bool q = false;
            char qc = 0;
            for (; vend < n; ++vend) {
                const char ch = css[vend];
                if (q) {
                    if (ch == qc) q = false;
                    continue;
                }
                if (ch == '"' || ch == '\'') {
                    q = true;
                    qc = ch;
                    continue;
                }
                if (ch == ';' || ch == '}') break;
            }
            std::string value = css.substr(v, vend - v);
            std::string trimmed;
            for (char ch : value) {
                if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') trimmed.push_back(ch);
            }
            const std::string lowered = lower(trimmed);

            std::string emitted = name;
            const std::string mapped = map_property(name);
            if (!mapped.empty()) {
                emitted = mapped;
            } else {
                const std::string name_lower = lower(name);
                if ((name_lower == "overflow-x" || name_lower == "overflow-y") &&
                    is_overflow_value(lowered)) {
                    // 分轴溢出折叠成整体 overflow（近似，见头注释）
                    emitted = "overflow";
                }
            }
            out.append(emitted);
            out.append(css, j, k - j + 1);   // 原样的空白 + ':'
            out.append(css, v, vend - v);
            i = vend;
            expect_prop = false;
            continue;
        }

        out.push_back(c);
        if (c == ':' && depth > 0) expect_prop = false;
        ++i;
    }
    return out;
}

void normalize_inline_styles(std::string& html) {
    auto find_ci = [&](std::size_t from, const char* needle) -> std::size_t {
        const std::size_t n = std::char_traits<char>::length(needle);
        if (from >= html.size()) return std::string::npos;
        for (std::size_t i = from; i + n <= html.size(); ++i) {
            bool hit = true;
            for (std::size_t k = 0; k < n; ++k) {
                if (std::tolower(static_cast<unsigned char>(html[i + k])) != needle[k]) { hit = false; break; }
            }
            if (hit) return i;
        }
        return std::string::npos;
    };
    std::size_t pos = 0;
    for (int guard = 0; guard < 256; ++guard) {
        const std::size_t open = find_ci(pos, "<style");
        if (open == std::string::npos) return;
        const std::size_t gt = html.find('>', open);
        if (gt == std::string::npos) return;
        const std::size_t close = find_ci(gt + 1, "</style");
        if (close == std::string::npos) return;
        const std::string inner = html.substr(gt + 1, close - gt - 1);
        const std::string fixed = normalize(inner);
        if (fixed != inner) {
            html.replace(gt + 1, close - gt - 1, fixed);
            pos = gt + 1 + fixed.size();
        } else {
            pos = close + 7;
        }
    }
}

} // namespace bookcss
