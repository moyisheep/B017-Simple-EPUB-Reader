#include "MobiBook.h"
#include "SharedChapterCache.h"
#include "TextUtil.h"
#include <filesystem>
#include <fstream>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <algorithm>
#include <cstring>
#include <iostream>
#include <iomanip>
#include <cctype>
#include <chrono>
#include <functional>

namespace mobi {

    // 解析失败定位输出：设置环境变量 MOBI_DEBUG=1 启用
    static bool mobi_dbg_enabled() {
        static const bool on = [] {
            const char* v = std::getenv("MOBI_DEBUG");   // 与原 GetEnvironmentVariableA 等价：置位且 ≤7 字符生效
            return v && v[0] != '\0' && std::strlen(v) < 8;
        }();
        return on;
    }
    static void dbg(const char* stage) {
        if (mobi_dbg_enabled()) std::fprintf(stderr, "[MOBI] fail at: %s\n", stage);
    }
    static double dbg_ms_since(std::chrono::steady_clock::time_point t0) {
        return std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - t0).count();
    }

    // ==================== 常量与安全上限 ====================
    namespace {
        // 整文件大小上限已按按需加载口径取消（原 MAX_FILE_SIZE=512MB）：任意大小
        // MOBI/AZW/AZW3 均可打开；记录按 PDB 偏移惰性读取，单记录解压上限保留。
        constexpr size_t MAX_RECORD_OUT = 1024 * 1024;          // 单记录解压输出上限 1MB
        constexpr int    HUFF_MAX_DEPTH = 20;                   // HUFF/CDIC 递归深度上限
        constexpr uint32_t HUFF_CODELEN_MAX = 16;               // CDIC 码长上限
        constexpr uint32_t MAX_INDX_ENTRIES = 50000;            // INDX 条目上限
        constexpr uint32_t MAX_EXTH_RECORDS = 10000;            // EXTH 记录上限

        // CP1252 中 0x80-0x9F 的 Unicode 映射（其余与 Latin-1 一致）
        const uint16_t kCp1252High[32] = {
            0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
            0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
            0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
            0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178
        };

        void appendUtf8(std::string& out, uint32_t cp) {
            if (cp < 0x80) {
                out += static_cast<char>(cp);
            }
            else if (cp < 0x800) {
                out += static_cast<char>(0xC0 | (cp >> 6));
                out += static_cast<char>(0x80 | (cp & 0x3F));
            }
            else if (cp < 0x10000) {
                out += static_cast<char>(0xE0 | (cp >> 12));
                out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                out += static_cast<char>(0x80 | (cp & 0x3F));
            }
            else {
                out += static_cast<char>(0xF0 | (cp >> 18));
                out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
                out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                out += static_cast<char>(0x80 | (cp & 0x3F));
            }
        }

        inline int popcount32(uint32_t v) {
            int n = 0;
            while (v) { v &= v - 1; ++n; }
            return n;
        }

        // 已读入内存缓冲的大端整数解析（避免逐字段随机 read_at：HUFF/CDIC/INDX
        // 字典加载时每条目两次 2 字节寻道读是 load 期主要随机 IO 开销）。
        inline uint16_t bufBE16(const uint8_t* p) {
            return static_cast<uint16_t>((uint16_t(p[0]) << 8) | p[1]);
        }
        inline uint32_t bufBE32(const uint8_t* p) {
            return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
                   (uint32_t(p[2]) << 8) | uint32_t(p[3]);
        }

        // 大小写无关的 ASCII 子串查找：小写查表（C locale 仅折叠 A-Z）+ 首字符快筛，
        // 替代逐字符双 tolower 的暴力匹配（KF8 拼接流 1.8MB 上多轮扫描的热路径）。
        inline uint8_t asciiLower(uint8_t c) {
            return (c >= 'A' && c <= 'Z') ? static_cast<uint8_t>(c + 0x20) : c;
        }
        size_t findIcase(const std::string& hay, size_t from, const char* needle) {
            const size_t nlen = std::strlen(needle);
            if (nlen == 0 || hay.size() < nlen) return std::string::npos;
            std::string nlow(needle, needle + nlen);
            for (char& c : nlow) c = static_cast<char>(asciiLower(static_cast<uint8_t>(c)));
            const uint8_t* h = reinterpret_cast<const uint8_t*>(hay.data());
            for (size_t i = from; i + nlen <= hay.size(); ++i) {
                if (asciiLower(h[i]) != static_cast<uint8_t>(nlow[0])) continue;
                size_t j = 1;
                while (j < nlen &&
                       asciiLower(h[i + j]) == static_cast<uint8_t>(nlow[j])) {
                    ++j;
                }
                if (j == nlen) return i;
            }
            return std::string::npos;
        }

        // D4：剥离 MOBI 头部混入正文的 <guide> 目录元数据块与 <reference> 标签。
        // 这些是 PalmDOC/KF8 的导航元数据，不属于可见正文，旧链路原样保留进章节 HTML。
        void stripGuideReferences(std::string& html) {
            // <guide ...> ... </guide>（含其中全部 <reference/>）
            while (true) {
                const size_t gs = findIcase(html, 0, "<guide");
                if (gs == std::string::npos) break;
                size_t ge = findIcase(html, gs, "</guide");
                size_t geEnd;
                if (ge != std::string::npos) {
                    geEnd = html.find('>', ge);
                    if (geEnd == std::string::npos) break;
                    ++geEnd;
                } else {
                    // 无闭合 guide：删到下一个顶层标签起点（保守，不跨标签吞正文）
                    geEnd = html.find('<', gs + 6);
                    if (geEnd == std::string::npos) geEnd = html.size();
                }
                html.erase(gs, geEnd - gs);
            }
            // 残余独立 <reference .../> 或 <reference ...>...</reference>
            while (true) {
                const size_t rs = findIcase(html, 0, "<reference");
                if (rs == std::string::npos) break;
                const size_t gt = html.find('>', rs);
                if (gt == std::string::npos) break;
                size_t end;
                if (html[gt - 1] == '/') {
                    end = gt + 1;
                } else {
                    const size_t re = findIcase(html, gt, "</reference>");
                    end = (re == std::string::npos) ? gt + 1 : html.find('>', re) + 1;
                }
                if (end <= rs) break;
                html.erase(rs, end - rs);
            }
        }
        // D4：剔除章节开头被记录边界切断的孤儿标签残片（前一记录 `<p ...>` 开/闭
        // 标签留在本章头部的属性尾段，如 `h="72%" />`、`dth="2em">`、`/p>`）。
        // 只处理首个 `<` 之前、含属性引号 `="` 或以 `/` 开头的残片，吞到首个 `>`。
        void trimLeadingOrphanFragment(std::string& html) {
            size_t k = 0;
            while (k < html.size() && (html[k] == ' ' || html[k] == '\t' ||
                                       html[k] == '\r' || html[k] == '\n')) ++k;
            size_t first_tag = html.find('<', k);
            if (first_tag == std::string::npos || first_tag == k) return;
            const std::string pre = html.substr(k, first_tag - k);
            const bool orphan_attr = pre.find("=\"") != std::string::npos ||
                                     pre.find("='") != std::string::npos ||
                                     (!pre.empty() && pre[0] == '/');
            if (!orphan_attr) return;
            size_t gt = pre.find('>');
            const size_t cut = (gt == std::string::npos) ? pre.size() : gt + 1;
            html.erase(k, cut);
        }

        // 裸文本形态的 CSS 规则片段（不含 '<'）。正文散文几乎不含 '{'，据此区分。
        // 也覆盖记录边界切开规则块后、只剩声明与 '}' 的块尾（无 '{'）。
        bool looksLikeCssRules(const std::string& s) {
            if (s.find('<') != std::string::npos) return false;
            if (s.find('{') != std::string::npos)
                return s.find('}') != std::string::npos ||
                       s.find(';') != std::string::npos ||
                       s.find('@') != std::string::npos;
            return s.find('}') != std::string::npos &&
                   s.find(':') != std::string::npos &&
                   s.find(';') != std::string::npos;
        }

        // 记录边界切在 <style> 内时，下一记录的头部是裸 CSS，会被当正文渲染。
        void stripLeadingCssResidue(std::string& html) {
            size_t k = 0;
            while (k < html.size() && (html[k] == ' ' || html[k] == '\t' ||
                                       html[k] == '\r' || html[k] == '\n')) ++k;
            const size_t first_tag = html.find('<', k);
            if (first_tag == std::string::npos || first_tag == k) return;
            if (looksLikeCssRules(html.substr(k, first_tag - k)))
                html.erase(k, first_tag - k);
        }

        // KF8 链接目标用 aid 定位（KindleUnpack getIDTag 会造 "aid-<value>" 锚点）。
        // 给带 aid="X" 的标签补 id="aid-X"（已有 id 的跳过），使目录/脚注链接可跳。
        void addAidAnchors(std::string& html) {
            std::string out;
            out.reserve(html.size() + 64);
            for (size_t i = 0; i < html.size();) {
                if (html[i] != '<') { out += html[i++]; continue; }
                const size_t e = html.find('>', i);
                if (e == std::string::npos) { out.append(html, i, std::string::npos); break; }
                std::string tag = html.substr(i, e - i + 1);
                if (tag.find("aid=") != std::string::npos &&
                    tag.find("id=") == std::string::npos) {
                    const size_t p = tag.find("aid=");
                    const char q = (p + 4 < tag.size() &&
                                    (tag[p + 4] == '"' || tag[p + 4] == '\'')) ? tag[p + 4] : '\0';
                    std::string val;
                    if (q) {
                        const size_t v1 = p + 5, v2 = tag.find(q, v1);
                        if (v2 != std::string::npos) val = tag.substr(v1, v2 - v1);
                    } else {
                        const size_t v1 = p + 4;
                        const size_t v2 = tag.find_first_of(" \t>/", v1);
                        val = tag.substr(v1, v2 == std::string::npos ? std::string::npos : v2 - v1);
                    }
                    if (!val.empty() && val.size() < 64)
                        tag.insert(tag.size() - 1, " id=\"aid-" + val + "\"");
                }
                out += tag;
                i = e + 1;
            }
            html.swap(out);
        }

        // 记录本身可能带完整/半截文档脚手架（<html><head>…<body>…）。
        // 逐标签剥掉 html/body/head 包裹（记录在 </body> 前被切断时也能生效），
        // 避免 head/body 嵌套导致 CSS link 不生效、正文被截断；head 里的样式
        // 由 injectKf8Styles 统一补回。
        void unwrapBodyIfDocument(std::string& html) {
            auto stripTagAll = [&](const char* tag) {
                for (int guard = 0; guard < 128; ++guard) {
                    const size_t p = findIcase(html, 0, tag);
                    if (p == std::string::npos) break;
                    const size_t e = html.find('>', p);
                    if (e == std::string::npos) break;
                    html.erase(p, e - p + 1);
                }
            };
            auto stripBlock = [&](const char* open, const char* close) {
                for (int guard = 0; guard < 32; ++guard) {
                    const size_t p = findIcase(html, 0, open);
                    if (p == std::string::npos) break;
                    const size_t q = findIcase(html, p, close);
                    if (q == std::string::npos) {
                        const size_t e = html.find('>', p);
                        if (e == std::string::npos) break;
                        html.erase(p, e - p + 1);
                        break;
                    }
                    const size_t qe = html.find('>', q);
                    html.erase(p, (qe == std::string::npos ? html.size() : qe + 1) - p);
                }
            };
            // 保留 head 中的内联样式与 link（展开后贴回正文前部，样式不丢）。
            std::string keep;
            for (int guard = 0; guard < 64; ++guard) {
                const size_t p = findIcase(html, 0, "<style");
                if (p == std::string::npos) break;
                const size_t q = findIcase(html, p, "</style");
                if (q == std::string::npos) break;
                const size_t qe = html.find('>', q);
                keep += html.substr(p, (qe == std::string::npos ? html.size() : qe + 1) - p);
                html.erase(p, (qe == std::string::npos ? html.size() : qe + 1) - p);
            }
            for (int guard = 0; guard < 64; ++guard) {
                const size_t p = findIcase(html, 0, "<link");
                if (p == std::string::npos) break;
                const size_t e = html.find('>', p);
                if (e == std::string::npos) break;
                keep += html.substr(p, e - p + 1);
                html.erase(p, e - p + 1);
            }
            stripBlock("<?xml", "?>");
            stripBlock("<head", "</head");
            stripTagAll("<html");
            stripTagAll("</html");
            stripTagAll("<body");
            stripTagAll("</body");
            if (!keep.empty()) html = keep + html;
        }

        // kindlegen 把书内 flow CSS 以裸文本追加在最后一个标签之后（无 <style> 包裹），
        // 逐记录成章时会被当正文渲染成可见规则；保守裁掉该尾巴。
        void stripTrailingCssResidue(std::string& html) {
            const size_t gt = html.rfind('>');
            if (gt == std::string::npos) {
                if (looksLikeCssRules(html)) html.clear();
                return;
            }
            const size_t tail = gt + 1;
            if (tail >= html.size()) return;
            if (looksLikeCssRules(html.substr(tail))) html.erase(tail);
        }

        void appendCodepointUtf8(std::string& out, unsigned long cp) {
            if (cp < 0x80) out += char(cp);
            else if (cp < 0x800) {
                out += char(0xC0 | (cp >> 6));
                out += char(0x80 | (cp & 0x3F));
            } else if (cp < 0x10000) {
                out += char(0xE0 | (cp >> 12));
                out += char(0x80 | ((cp >> 6) & 0x3F));
                out += char(0x80 | (cp & 0x3F));
            } else if (cp < 0x110000) {
                out += char(0xF0 | (cp >> 18));
                out += char(0x80 | ((cp >> 12) & 0x3F));
                out += char(0x80 | ((cp >> 6) & 0x3F));
                out += char(0x80 | (cp & 0x3F));
            }
        }

        // CNCX 目录标题常含实体（如 "MASCULINE &#38; FEMININE"），
        // 目录要原文本，不是重新转义的实体串。
        std::string decodeEntityRefs(const std::string& in) {
            if (in.find('&') == std::string::npos) return in;
            std::string out;
            out.reserve(in.size());
            for (size_t i = 0; i < in.size();) {
                if (in[i] != '&') { out += in[i++]; continue; }
                const size_t semi = in.find(';', i + 1);
                if (semi == std::string::npos || semi - i > 12) { out += in[i++]; continue; }
                const std::string ent = in.substr(i + 1, semi - i - 1);
                if (ent == "amp") { out += '&'; i = semi + 1; continue; }
                if (ent == "lt") { out += '<'; i = semi + 1; continue; }
                if (ent == "gt") { out += '>'; i = semi + 1; continue; }
                if (ent == "quot") { out += '"'; i = semi + 1; continue; }
                if (ent == "apos" || ent == "#39") { out += '\''; i = semi + 1; continue; }
                if (ent == "nbsp") { out += ' '; i = semi + 1; continue; }
                if (ent.size() > 1 && ent[0] == '#') {
                    const bool hex = (ent[1] == 'x' || ent[1] == 'X');
                    const char* digits = ent.c_str() + (hex ? 2 : 1);
                    char* endp = nullptr;
                    const unsigned long cp = std::strtoul(digits, &endp, hex ? 16 : 10);
                    if (endp && *endp == '\0' && cp > 0 && cp < 0x110000) {
                        appendUtf8(out, cp);
                        i = semi + 1;
                        continue;
                    }
                }
                out += in[i++];   // 未知实体：保留原样
            }
            return out;
        }
    }

    // ==================== 安全读取工具 ====================

    bool MobiBook::inBounds(uint64_t off, uint64_t len) const {
        return m_file.range_ok(off, len);
    }

    uint16_t MobiBook::readBE16(uint64_t off) const {
        uint8_t b[2] = {0, 0};
        if (!m_file.read_at(off, b, 2)) return 0;
        return static_cast<uint16_t>((uint16_t(b[0]) << 8) | b[1]);
    }

    uint32_t MobiBook::readBE32(uint64_t off) const {
        uint8_t b[4] = {0, 0, 0, 0};
        if (!m_file.read_at(off, b, 4)) return 0;
        return (uint32_t(b[0]) << 24) | (uint32_t(b[1]) << 16) |
            (uint32_t(b[2]) << 8) | uint32_t(b[3]);
    }

    uint64_t MobiBook::readBE64(uint64_t off) const {
        uint8_t b[8] = {0};
        if (!m_file.read_at(off, b, 8)) return 0;
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v = (v << 8) | b[i];
        return v;
    }

    std::string MobiBook::readStr(uint64_t off, uint32_t len) const {
        if (len == 0 || !inBounds(off, len)) return "";
        auto v = m_file.read_vec(off, len);
        return v.empty() ? std::string()
                        : std::string(reinterpret_cast<const char*>(v.data()), v.size());
    }

    uint32_t MobiBook::recordOffset(uint32_t idx) const {
        if (idx >= m_record_info_list.size()) return 0;
        return m_record_info_list[idx].data_offset;
    }

    uint32_t MobiBook::recordLengthSafe(uint32_t idx) const {
        if (idx >= m_record_info_list.size()) return 0;
        uint32_t off = m_record_info_list[idx].data_offset;
        if (off >= m_file_size_) return 0;
        uint32_t end = static_cast<uint32_t>(m_file_size_);
        if (idx + 1 < m_record_info_list.size()) {
            uint32_t next = m_record_info_list[idx + 1].data_offset;
            if (next > off && next <= end) end = next;
        }
        return end - off;
    }

    // 前向变宽整数：0x80 为停止位，最多 4 字节
    bool MobiBook::readVarIntFwd(const uint8_t* data, uint32_t size, uint32_t& off, uint32_t& value) const {
        value = 0;
        for (int i = 0; i < 4; ++i) {
            if (off >= size) return false;
            uint8_t b = data[off++];
            value = (value << 7) | (b & 0x7F);
            if (b & 0x80) return true;
        }
        return false;
    }

    // 后向变宽整数：从 pos-1 向前读，0x80 为停止位，最多 4 字节
    bool MobiBook::readVarIntBwd(const uint8_t* data, uint32_t size, uint32_t& pos, uint32_t& value, uint32_t& len) const {
        value = 0;
        len = 0;
        uint32_t shift = 0;
        for (int i = 0; i < 4; ++i) {
            if (pos == 0 || pos > size) return false;
            uint8_t b = data[--pos];
            value |= uint32_t(b & 0x7F) << shift;
            shift += 7;
            ++len;
            if (b & 0x80) return true;
        }
        return false;
    }

    uint32_t MobiBook::readForwardVarWidthInt(const uint8_t* data, uint32_t data_size, uint32_t& offset) {
        uint32_t v = 0;
        readVarIntFwd(data, data_size, offset, v);
        return v;
    }

    uint32_t MobiBook::readBackwardVarWidthInt(const uint8_t* data, uint32_t data_size, uint32_t& offset) {
        uint32_t v = 0, len = 0;
        readVarIntBwd(data, data_size, offset, v, len);
        return v;
    }

    std::vector<uint8_t> MobiBook::readVariableWidthInteger(const uint8_t* data, uint32_t& offset, bool forward_encoded) const {
        std::vector<uint8_t> bytes;
        uint32_t size = static_cast<uint32_t>(m_file_size_);
        if (forward_encoded) {
            while (offset < size && bytes.size() < 4) {
                uint8_t b = data[offset++];
                bytes.push_back(b);
                if (b & 0x80) break;
            }
        }
        else {
            while (offset < size && bytes.size() < 4) {
                uint8_t b = data[offset++];
                bytes.push_back(b);
                if (b & 0x80) break;
            }
            std::reverse(bytes.begin(), bytes.end());
        }
        return bytes;
    }

    uint32_t MobiBook::decodeVariableWidthInteger(const std::vector<uint8_t>& bytes) const {
        uint32_t result = 0;
        for (uint8_t byte : bytes) {
            result = (result << 7) | (byte & 0x7F);
        }
        return result;
    }

    // ==================== 文件读取与主流程 ====================

    bool MobiBook::readFile(const std::string& path) {
        // 入参即 UTF-8；仅打开句柄记录大小，整包不读入内存（按需 read_at 取记录）。
        if (!m_file.open(path)) return false;
        m_file_size_ = m_file.size();
        return m_file_size_ > 0;   // 整文件大小上限已取消（按需加载口径）
    }

    std::string MobiBook::normalizePath(const std::string& path) {
        std::string result = path;
        std::replace(result.begin(), result.end(), '\\', '/');
        size_t pos;
        while ((pos = result.find("//")) != std::string::npos) {
            result.erase(pos, 1);
        }
        return result;
    }

    bool MobiBook::load(const std::string& mobi_path) {
        std::lock_guard<std::recursive_mutex> lk(mtx_);
        clear();

        if (!readFile(mobi_path)) {
            std::error_code ec;
            const bool exists = std::filesystem::exists(std::filesystem::u8path(mobi_path), ec);
            m_load_error_kind = exists ? LoadErrorKind::Corrupt : LoadErrorKind::NotFound;
            m_load_error = exists ? std::string("MOBI/PRC 文件为空或不可读")
                                  : std::string("文件不存在或无法访问：") + mobi_path;
            return false;
        }
        if (m_file_size_ < 100) {
            m_load_error_kind = LoadErrorKind::Corrupt;
            m_load_error = "文件过小，不是有效的 MOBI/PRC 容器";
            return false;
        }

        book_path_ = normalizePath(mobi_path);   // 入参即 UTF-8，内部统一 UTF-8 保存
        {
            std::error_code ec;
            const auto ft = std::filesystem::last_write_time(std::filesystem::u8path(mobi_path), ec);
            m_cache_mtime = ec ? 0 : static_cast<uint64_t>(ft.time_since_epoch().count());
        }
        size_t pos = book_path_.find_last_of('/');
        current_dir_ = (pos != std::string::npos) ? book_path_.substr(0, pos + 1) : "./";

        const auto t_all = std::chrono::steady_clock::now();
        auto el = [](std::chrono::steady_clock::time_point a,
                     std::chrono::steady_clock::time_point b) {
            return std::chrono::duration<double, std::milli>(b - a).count();
        };
        if (!parsePDBHeader()) {
            dbg("pdb_header");
            m_load_error_kind = LoadErrorKind::Corrupt;
            m_load_error = "PalmDB 头解析失败（不是有效的 MOBI/PRC 容器）";
            return false;
        }
        if (!parseRecordIndices()) {
            dbg("record_indices");
            m_load_error_kind = LoadErrorKind::Corrupt;
            m_load_error = "记录索引表解析失败（容器损坏）";
            return false;
        }
        if (m_record_info_list.empty()) {
            dbg("no_records");
            m_load_error_kind = LoadErrorKind::Corrupt;
            m_load_error = "容器没有记录（文件损坏）";
            return false;
        }
        const auto t1 = std::chrono::steady_clock::now();
        if (!parseRecord0()) {
            dbg("record0");
            if (m_load_error_kind == LoadErrorKind::None) {   // 未细分时兜底
                m_load_error_kind = LoadErrorKind::Corrupt;
                m_load_error = "MOBI 记录 0（头记录）解析失败";
            }
            return false;
        }
        const auto t2 = std::chrono::steady_clock::now();

        parseSpecialRecords();
        const auto t3 = std::chrono::steady_clock::now();

        // INDX 解析一次：MOBI7 用于目录；KF8 还用于按 filepos 切分章节
        std::vector<IndxEntry> indx_entries;
        std::vector<uint8_t> cncx_data;
        uint32_t cncx_encoding = 1252;
        const bool have_indx = m_has_mobi_header &&
            collectIndxEntries(indx_entries, cncx_data, cncx_encoding);
        const auto t4 = std::chrono::steady_clock::now();

        const bool content_ok = m_is_kf8
            ? buildKf8Content()
            : parseContentRecords();
        if (!content_ok) {
            dbg(m_is_kf8 ? "kf8_content" : "content_records");
            m_load_error_kind = LoadErrorKind::Corrupt;
            m_load_error = m_is_kf8 ? "KF8 内容重建失败（骨架/片段索引异常）"
                                    : "正文记录解析失败（内容损坏）";
            return false;
        }
        const auto t5 = std::chrono::steady_clock::now();
        if (mobi_dbg_enabled()) {
            size_t fps = 0;
            for (const auto& e : indx_entries) if (e.filepos != 0xFFFFFFFF) ++fps;
            std::fprintf(stderr, "[MOBI] kf8=%d indx=%d entries=%zu filepos=%zu chapters=%zu\n",
                         (int)m_is_kf8, (int)have_indx, indx_entries.size(), fps, m_chapters.size());
            std::fprintf(stderr,
                "[MOBI] stage ms: pdb_idx=%.1f rec0=%.1f special=%.1f indx=%.1f content=%.1f total=%.1f\n",
                el(t_all, t1), el(t1, t2), el(t2, t3), el(t3, t4), el(t4, t5), el(t_all, t5));
        }

        extractFlowResources();
        pruneFlowCssChapters();   // MOBI7/混合 azw：裁掉正文流尾部被当作章节的裸 CSS
        const auto t6 = std::chrono::steady_clock::now();
        setupOCFPackage();
        if (have_indx) {
            buildTocFromParsedIndx(indx_entries, cncx_data, cncx_encoding);
        }
        if (mobi_dbg_enabled()) {
            std::fprintf(stderr, "[MOBI] stage ms: flow=%.1f ocf_toc=%.1f\n",
                         el(t5, t6), el(t6, std::chrono::steady_clock::now()));
        }

#ifdef MOBI_DEBUG
        printPDBHeader();
        printRecord0();
#endif

        m_load_error.clear();
        m_load_error_kind = LoadErrorKind::None;
        is_loaded_ = true;
        return true;
    }

    bool MobiBook::parsePDBHeader() {
        if (m_file_size_ < sizeof(PDBHeader)) {
            return false;
        }

        PDBHeader raw{};
        auto head = m_file.read_vec(0, sizeof(raw));
        if (head.size() != sizeof(raw)) return false;
        std::memcpy(&raw, head.data(), sizeof(raw));
        m_pdb_header = swapPDBHeader(raw);

        const std::string type(m_pdb_header.type, 4);
        if (type != "BOOK" && type != "TEXt" && type != "MOBI") {
            return false;
        }
        m_is_plain_text = (type == "TEXt");
        return true;
    }

    bool MobiBook::parseRecordIndices() {
        uint32_t num_records = m_pdb_header.num_records;
        if (num_records == 0) return false;

        // 记录索引表必须完整落在文件内（防止越界读）
        uint64_t table_end = uint64_t(sizeof(PDBHeader)) + uint64_t(num_records) * sizeof(RecordInfo);
        if (table_end > m_file_size_) {
            return false;
        }

        auto table = m_file.read_vec(0, table_end);
        if (table.size() != table_end) return false;
        m_record_info_list.resize(num_records);
        for (uint32_t i = 0; i < num_records; ++i) {
            uint64_t off = sizeof(PDBHeader) + uint64_t(i) * sizeof(RecordInfo);
            RecordInfo raw{};
            std::memcpy(&raw, table.data() + off, sizeof(raw));
            m_record_info_list[i] = swapRecordInfo(raw);
            if (m_record_info_list[i].data_offset >= m_file_size_) {
                return false;
            }
        }
        return true;
    }

    std::string MobiBook::getFullName() const {
        if (m_mobi_header.full_name_offset > 0 && m_mobi_header.full_name_length > 0) {
            uint64_t name_offset = uint64_t(m_palm_doc_header_offset) + m_mobi_header.full_name_offset;
            if (inBounds(name_offset, m_mobi_header.full_name_length)) {
                return readStr(name_offset, m_mobi_header.full_name_length);
            }
        }
        return "";
    }

    bool MobiBook::parseRecord0() {
        const uint32_t rec0_off = recordOffset(0);
        const uint32_t rec0_len = recordLengthSafe(0);
        if (rec0_len < sizeof(PalmDocHeader)) {
            return false;
        }

        m_palm_doc_header_offset = rec0_off;
        m_palm_doc_header.compression = readBE16(rec0_off);
        m_palm_doc_header.unused = readBE16(rec0_off + 2);
        m_palm_doc_header.text_length = readBE32(rec0_off + 4);
        m_palm_doc_header.record_count = readBE16(rec0_off + 8);
        m_palm_doc_header.record_size = readBE16(rec0_off + 10);
        m_palm_doc_header.encryption_type = readBE16(rec0_off + 12);
        m_palm_doc_header.unknown = readBE16(rec0_off + 14);

        // 压缩类型校验
        if (m_palm_doc_header.compression != COMPRESSION_NONE &&
            m_palm_doc_header.compression != COMPRESSION_PALMDOC &&
            m_palm_doc_header.compression != COMPRESSION_HUFFCDIC) {
            dbg("compression");
            m_load_error_kind = LoadErrorKind::Corrupt;
            m_load_error = "不支持的 PalmDOC 压缩类型（" +
                           std::to_string(m_palm_doc_header.compression) + "）";
            return false;
        }
        // DRM 加密文件无法阅读，直接拒绝（而不是输出乱码）
        if (m_palm_doc_header.encryption_type != ENCRYPTION_NONE) {
            dbg("encryption");
            m_load_error_kind = LoadErrorKind::Encrypted;
            m_load_error = "此 MOBI/AZW3 含 DRM 加密（encryption_type=" +
                           std::to_string(m_palm_doc_header.encryption_type) +
                           "），阅读器无法解密打开";
            return false;
        }
        if (m_palm_doc_header.record_count == 0) {
            dbg("record_count0");
            m_load_error_kind = LoadErrorKind::Corrupt;
            m_load_error = "PalmDOC 头记录数为 0（文件损坏）";
            return false;
        }

        // MOBI 头（可选）
        m_mobi_header_offset = rec0_off + sizeof(PalmDocHeader);
        if (rec0_len < sizeof(PalmDocHeader) + 4 ||
            readStr(m_mobi_header_offset, 4) != "MOBI") {
            m_has_mobi_header = false;
            return true;   // 纯 PalmDOC 文件
        }

        uint32_t mobi_len = readBE32(m_mobi_header_offset + 4);
        if (mobi_len < 208 || mobi_len > rec0_len - sizeof(PalmDocHeader)) {
            dbg("mobi_len");
            return false;
        }

        // 只复制实际存在的头部字节，避免短头文件导致的越界读
        MobiHeader raw{};
        uint32_t copy_len = std::min<uint32_t>(mobi_len, sizeof(MobiHeader));
        auto rec0 = m_file.read_vec(rec0_off, rec0_len);
        if (rec0.size() != rec0_len) return false;
        std::memcpy(&raw, rec0.data() + sizeof(PalmDocHeader), copy_len);
        m_mobi_header = swapMobiHeader(raw);
        m_has_mobi_header = true;

        // mobi8 头布局（version>=8，偏移相对 record0 起点，见 KindleUnpack
        // mobi_header.py 的 mobi8_header 表）：0xC0=FDST 记录号, 0xC4=流片数,
        // 0xF4=NCX, 0xF8=Fragment Index, 0xFC=Skeleton Index。
        // 旧结构把 0xC0 当 first/last_content（mobi6 字段），v8 下不可用。
        if (m_mobi_header.file_version >= 8 && rec0_len >= 0x108) {
            auto rd32 = [&](uint32_t abs_off) {
                return readBE32(static_cast<uint64_t>(rec0_off) + abs_off);
            };
            const uint32_t fdst = rd32(0xC0), cnt = rd32(0xC4);
            const uint32_t frag = rd32(0xF8), skel = rd32(0xFC);
            if (fdst != 0xFFFFFFFF && fdst < m_record_info_list.size()) m_fdst_index = fdst;
            if (cnt > 0 && cnt <= 4096) m_fdst_count = cnt;
            if (frag != 0xFFFFFFFF && frag < m_record_info_list.size()) m_frag_index = frag;
            if (skel != 0xFFFFFFFF && skel < m_record_info_list.size()) m_skel_index = skel;
            if (mobi_dbg_enabled())
                std::fprintf(stderr, "[MOBI] mobi8 fdst=%u cnt=%u frag=%u skel=%u\n",
                             fdst, cnt, frag, skel);
        }

        // EXTH 元数据
        if (m_mobi_header.exth_flags & 0x40) {
            uint64_t exth_off = uint64_t(m_mobi_header_offset) + m_mobi_header.header_length;
            if (inBounds(exth_off, sizeof(ExthHeader)) && readStr(exth_off, 4) == "EXTH") {
                uint32_t exth_len = readBE32(exth_off + 4);
                uint32_t exth_count = readBE32(exth_off + 8);
                if (exth_len >= sizeof(ExthHeader) && exth_count <= MAX_EXTH_RECORDS &&
                    inBounds(exth_off, exth_len)) {
                    m_exth_header.identifier[0] = 'E'; m_exth_header.identifier[1] = 'X';
                    m_exth_header.identifier[2] = 'T'; m_exth_header.identifier[3] = 'H';
                    m_exth_header.header_length = exth_len;
                    m_exth_header.record_count = exth_count;
                    m_exth_header_offset = static_cast<uint32_t>(exth_off);
                    parseExthRecords(static_cast<uint32_t>(exth_off) + sizeof(ExthHeader),
                        exth_len - sizeof(ExthHeader), exth_count);
                }
            }
        }

        // KF8 边界（EXTH 121）：双格式文件的 KF8 部分从该记录开始（该记录应带
        // 自己的 MOBI 头，KindleUnpack 同口径）。部分书（kindlegen 2.8 混排导出）
        // EXTH121 残留旧值、指向图像等非头记录，此时忽略边界按 version>=8 走 KF8，
        // 否则会把 KF8 文本当 MOBI7 逐记录渲染（CSS/锚点全部失效）。
        uint32_t boundary = getExthRecordU32(EXTH_KF8_BOUNDARY_OFFSET);
        if (boundary > 1 && boundary < m_record_info_list.size()) {
            const uint32_t boff = recordOffset(boundary);
            const uint32_t blen = recordLengthSafe(boundary);
            bool looks_like_header = false;
            if (blen >= 20 && inBounds(boff, 20)) {
                auto head = m_file.read_vec(boff, std::min<uint32_t>(blen, 256));
                if (head.size() >= 20) {
                    if (std::memcmp(head.data() + 16, "MOBI", 4) == 0) looks_like_header = true;
                    if (!looks_like_header && std::memcmp(head.data(), "TEXt", 4) == 0)
                        looks_like_header = true;
                }
            }
            if (looks_like_header) m_kf8_boundary = boundary;
        }

        // 纯 KF8（azw3）：主格式即 KF8 且无 EXTH121 边界；文本记录为同一 HTML 流的分片
        m_is_kf8 = m_has_mobi_header && m_kf8_boundary == 0 &&
                   (m_mobi_header.mobi_type == MOBI_TYPE_KF8 ||
                    m_mobi_header.file_version >= 8);

        // HUFF/CDIC 表
        if (m_palm_doc_header.compression == COMPRESSION_HUFFCDIC) {
            if (!loadHuffCdic()) {
                dbg("huffcdic");
                return false;
            }
        }
        return true;
    }

    bool MobiBook::parseExthRecords(uint32_t start_offset, uint32_t data_length, uint32_t record_count) {
        if (!inBounds(start_offset, data_length)) {
            return false;
        }
        uint64_t end = uint64_t(start_offset) + data_length;
        uint32_t cur = start_offset;
        uint32_t parsed = 0;

        while (parsed < record_count && uint64_t(cur) + 8 <= end) {
            uint32_t type = readBE32(cur);
            uint32_t length = readBE32(cur + 4);
            if (length < 8 || uint64_t(cur) + length > end) {
                break;
            }
            m_exth_records[type] = readStr(cur + 8, length - 8);
            cur += length;
            ++parsed;
        }
        return parsed > 0;
    }

    bool MobiBook::parseSpecialRecords() {
        // 仅探测 FLIS/FCIS/EOF 等特殊记录的存在性，不影响加载结果
        if (m_record_info_list.size() < 3) return false;
        size_t last = m_record_info_list.size() - 1;

        auto matchAt = [&](size_t idx, const char* magic) -> bool {
            uint32_t off = recordOffset(static_cast<uint32_t>(idx));
            return readStr(off, 4) == magic;
        };

        if (recordLengthSafe(static_cast<uint32_t>(last)) >= 4) {
            uint32_t off = recordOffset(static_cast<uint32_t>(last));
            if (readBE32(off) == 0xE98E0D0A) {
                m_eof_record.byte0 = 0xE9; m_eof_record.byte1 = 0x8E;
                m_eof_record.byte2 = 0x0D; m_eof_record.byte3 = 0x0A;
            }
        }
        if (last >= 2 && matchAt(last - 1, "FCIS")) {
            uint32_t off = recordOffset(static_cast<uint32_t>(last - 1));
            uint32_t len = recordLengthSafe(static_cast<uint32_t>(last - 1));
            if (len >= sizeof(FcisRecord)) {
                auto rec = m_file.read_vec(off, sizeof(FcisRecord));
                if (rec.size() == sizeof(FcisRecord)) {
                    FcisRecord raw{};
                    std::memcpy(&raw, rec.data(), sizeof(raw));
                    m_fcis_record = swapFcisRecord(raw);
                }
            }
        }
        if (last >= 3 && matchAt(last - 2, "FLIS")) {
            uint32_t off = recordOffset(static_cast<uint32_t>(last - 2));
            uint32_t len = recordLengthSafe(static_cast<uint32_t>(last - 2));
            if (len >= sizeof(FlisRecord)) {
                auto rec = m_file.read_vec(off, sizeof(FlisRecord));
                if (rec.size() == sizeof(FlisRecord)) {
                    FlisRecord raw{};
                    std::memcpy(&raw, rec.data(), sizeof(raw));
                    m_flis_record = swapFlisRecord(raw);
                }
            }
        }
        return true;
    }

    // ==================== 尾部多余数据（extra record data flags） ====================

    size_t MobiBook::calcExtraSize(const uint8_t* data, uint32_t length, uint16_t flags, bool& ok) const {
        ok = true;
        if (flags == 0 || length == 0) return 0;

        uint32_t pos = length;
        size_t extra = 0;
        // 高位到低位依次剥离各扩展块（后向变宽整数编码，含自身长度）
        for (int bit = 15; bit >= 1; --bit) {
            if (flags & (1u << bit)) {
                uint32_t size = 0, len = 0;
                if (!readVarIntBwd(data, length, pos, size, len)) { ok = false; return 0; }
                if (size < len || size - len > pos) { ok = false; return 0; }
                pos -= (size - len);
                extra += size;
            }
        }
        // bit 0：多字节重叠段，最后一个字节的低 2 位 + 1 即其长度
        if (flags & 1) {
            if (pos == 0) { ok = false; return 0; }
            uint8_t b = data[--pos];
            extra += size_t(b & 0x3) + 1;
        }
        if (extra > length) { ok = false; return 0; }
        return extra;
    }

    // ==================== 解压 ====================

    std::vector<uint8_t> MobiBook::decompressPalmDoc(const uint8_t* data, uint32_t length) {
        std::vector<uint8_t> result;
        if (data == nullptr || length == 0) return result;
        result.reserve(std::min<uint32_t>(length * 2, MAX_RECORD_OUT));

        uint32_t pos = 0;
        while (pos < length) {
            uint8_t c = data[pos++];

            if (c >= 0xC0) {
                // 空格 + 字符
                result.push_back(' ');
                result.push_back(static_cast<uint8_t>(c ^ 0x80));
            }
            else if (c >= 0x80) {
                // 长度/距离对
                if (pos >= length) return {};
                uint8_t next = data[pos++];
                uint32_t distance = (((uint32_t(c) << 8) | next) >> 3) & 0x7FF;
                uint32_t len = (next & 0x07) + 3;
                if (distance == 0 || distance > result.size()) return {};
                for (uint32_t i = 0; i < len; ++i) {
                    result.push_back(result[result.size() - distance]);
                }
            }
            else if (c >= 0x09) {
                result.push_back(c);
            }
            else if (c >= 0x01) {
                if (pos + c > length) return {};
                for (uint8_t i = 0; i < c; ++i) result.push_back(data[pos++]);
            }
            else {
                result.push_back(0);
            }

            if (result.size() > MAX_RECORD_OUT) return {};
        }
        return result;
    }

    bool MobiBook::loadHuffCdic() {
        const auto t_huff0 = std::chrono::steady_clock::now();
        uint32_t huff_idx = m_mobi_header.huffman_record_offset;
        uint32_t cdic_count = m_mobi_header.huffman_record_count;
        if (huff_idx == 0 || huff_idx == 0xFFFFFFFF || cdic_count == 0 || cdic_count > 64) {
            dbg("huff:idx");
            return false;
        }
        if (uint64_t(huff_idx) + cdic_count >= m_record_info_list.size()) {
            dbg("huff:range");
            return false;
        }

        // ---- HUFF 记录：整记录一次读入，表项在本地缓冲解析 ----
        uint32_t hoff = recordOffset(huff_idx);
        uint32_t hlen = recordLengthSafe(huff_idx);
        auto huff = m_file.read_vec(hoff, hlen);
        if (huff.size() != hlen) { dbg("huff:read"); return false; }
        if (hlen < 24 || std::memcmp(huff.data(), "HUFF", 4) != 0) { dbg("huff:magic"); return false; }
        const uint8_t* hp = huff.data();
        uint32_t data1 = bufBE32(hp + 8);
        uint32_t data2 = bufBE32(hp + 12);
        if (uint64_t(data1) + 256 * 4 > hlen || uint64_t(data2) + 32 * 8 > hlen) { dbg("huff:tables"); return false; }

        for (int i = 0; i < 256; ++i) {
            m_huffcdic.table1[i] = bufBE32(hp + data1 + i * 4);
        }
        m_huffcdic.mincode[0] = 0;
        m_huffcdic.maxcode[0] = 0xFFFFFFFF;
        for (int i = 1; i <= 32; ++i) {
            uint32_t minc = bufBE32(hp + data2 + (i - 1) * 8);
            uint32_t maxc = bufBE32(hp + data2 + (i - 1) * 8 + 4);
            m_huffcdic.mincode[i] = minc << (32 - i);
            m_huffcdic.maxcode[i] = ((maxc + 1) << (32 - i)) - 1;
        }

        // ---- CDIC 记录（count 含 HUFF 自身，CDIC 数为 count-1） ----
        const auto t_cdic0 = std::chrono::steady_clock::now();
        uint32_t index_count = 0, code_length = 0;
        uint32_t index_read = 0;
        for (uint32_t j = 1; j < cdic_count; ++j) {
            uint32_t coff = recordOffset(huff_idx + j);
            uint32_t clen = recordLengthSafe(huff_idx + j);
            // 整记录一次读入后在缓冲内校验/解析，避免每条目两次随机 2 字节寻道读
            auto cdic = m_file.read_vec(coff, clen);
            if (cdic.size() != clen) { dbg("huff:cdic_read"); return false; }
            if (clen < 16 || std::memcmp(cdic.data(), "CDIC", 4) != 0) { dbg("huff:cdic_magic"); return false; }
            const uint8_t* cp = cdic.data();
            uint32_t ic = bufBE32(cp + 8);
            uint32_t cl = bufBE32(cp + 12);
            if (cl == 0 || cl > HUFF_CODELEN_MAX) { dbg("huff:codelen"); return false; }
            if (j == 1) {
                index_count = ic;
                code_length = cl;
                if (index_count == 0 || index_count > (1u << HUFF_CODELEN_MAX) * 64) { dbg("huff:index_count"); return false; }
                m_huffcdic.symbol_offsets.reserve(index_count);
            }
            else if (ic != index_count || cl != code_length) {
                dbg("huff:cdic_mismatch");
                return false;
            }

            uint32_t remaining = index_count - index_read;
            uint32_t n = std::min<uint32_t>(remaining, 1u << code_length);
            if (uint64_t(16) + uint64_t(n) * 2 > clen) { dbg("huff:offsets"); return false; }

            for (uint32_t k = 0; k < n; ++k) {
                uint32_t sym_off = bufBE16(cp + 16 + k * 2);
                // 校验符号长度字段与数据范围
                if (uint64_t(16) + sym_off + 2 > clen) { dbg("huff:symoff"); return false; }
                uint32_t sym_len = bufBE16(cp + 16 + sym_off) & 0x7FFF;
                if (uint64_t(16) + sym_off + 2 + sym_len > clen) { dbg("huff:symlen"); return false; }
                m_huffcdic.symbol_offsets.push_back(sym_off);
                ++index_read;
            }

            // 数据区自偏移 16 起（含偏移表本身，符号偏移相对此处）
            m_huffcdic.symbols.emplace_back(cdic.begin() + 16, cdic.end());
        }
        if (index_read != index_count) { dbg("huff:index_read"); return false; }

        m_huffcdic.code_length = code_length;
        m_huffcdic.index_count = index_count;
        m_huffcdic.valid = true;
        if (mobi_dbg_enabled()) {
            std::fprintf(stderr, "[MOBI] huffcdic ms: huff=%.1f cdic=%.1f entries=%u\n",
                std::chrono::duration<double, std::milli>(t_cdic0 - t_huff0).count(),
                dbg_ms_since(t_cdic0), index_count);
        }
        return true;
    }

    bool MobiBook::decompressHuffCdic(const uint8_t* data, uint32_t length, std::vector<uint8_t>& out, int depth) {
        if (!m_huffcdic.valid || depth > HUFF_MAX_DEPTH) return false;
        if (data == nullptr || length == 0) return true;

        // 64 位滑动位缓冲（与 libmobi 一致：每次前移 4 字节，重叠 4 字节）
        uint32_t byte_pos = 0;
        auto fill64 = [&]() -> uint64_t {
            uint64_t v = 0;
            for (int i = 0; i < 8; ++i) {
                v <<= 8;
                if (byte_pos + i < length) v |= data[byte_pos + i];
            }
            byte_pos += 4;
            return v;
        };

        int bitcount = 32;
        int bitsleft = static_cast<int>(length) * 8;
        uint64_t buffer = fill64();

        while (true) {
            if (bitcount <= 0) {
                bitcount += 32;
                buffer = fill64();
            }
            uint32_t code = static_cast<uint32_t>((buffer >> bitcount) & 0xFFFFFFFFull);
            uint32_t t1 = m_huffcdic.table1[code >> 24];
            uint32_t codelen = t1 & 0x1F;
            if (codelen == 0 || codelen > 32) return false;
            uint32_t maxcode = (((t1 >> 8) + 1) << (32 - codelen)) - 1;

            if (!(t1 & 0x80)) {
                while (code < m_huffcdic.mincode[codelen]) {
                    if (++codelen >= 33) return false;
                }
                maxcode = m_huffcdic.maxcode[codelen];
            }

            bitcount -= static_cast<int>(codelen);
            bitsleft -= static_cast<int>(codelen);
            if (bitsleft < 0) break;

            uint32_t index = (maxcode - code) >> (32 - codelen);
            if (index >= m_huffcdic.index_count) return false;
            uint32_t cdic_index = index >> m_huffcdic.code_length;
            if (cdic_index >= m_huffcdic.symbols.size()) return false;

            const std::vector<uint8_t>& sym = m_huffcdic.symbols[cdic_index];
            uint32_t offset = m_huffcdic.symbol_offsets[index];
            if (uint64_t(offset) + 2 > sym.size()) return false;
            uint32_t sym_len = (uint32_t(sym[offset]) << 8) | sym[offset + 1];
            bool is_decompressed = (sym_len >> 15) != 0;
            sym_len &= 0x7FFF;
            if (uint64_t(offset) + 2 + sym_len > sym.size()) return false;

            if (is_decompressed) {
                out.insert(out.end(), sym.begin() + offset + 2, sym.begin() + offset + 2 + sym_len);
                if (out.size() > MAX_RECORD_OUT) return false;
            }
            else {
                if (!decompressHuffCdic(sym.data() + offset + 2, sym_len, out, depth + 1)) {
                    return false;
                }
            }
        }
        return true;
    }

    bool MobiBook::decompressRecord(uint32_t record_index, std::vector<uint8_t>& out) {
        uint32_t off = recordOffset(record_index);
        uint32_t len = recordLengthSafe(record_index);
        if (len == 0) return true;   // 空记录

        std::vector<uint8_t> rec = m_file.read_vec(off, len);
        if (rec.size() != len) return false;
        const uint8_t* data = rec.data();
        uint16_t flags = m_has_mobi_header
            ? static_cast<uint16_t>(m_mobi_header.extra_record_data_flags) : 0;

        bool ok = true;
        size_t extra = calcExtraSize(data, len, flags, ok);
        if (!ok) return false;
        if (extra == len) return true;   // 全为扩展数据
        uint32_t payload = len - static_cast<uint32_t>(extra);

        switch (m_palm_doc_header.compression) {
        case COMPRESSION_NONE:
            out.assign(data, data + payload);
            return true;
        case COMPRESSION_PALMDOC:
            out = decompressPalmDoc(data, payload);
            return !out.empty() || payload == 0;
        case COMPRESSION_HUFFCDIC:
            // 按压缩载荷的 4 倍预留输出，避免符号分片多次 insert 触发 vector 扩容搬移。
            out.reserve(std::min<uint64_t>(payload * 4ull, MAX_RECORD_OUT));
            return decompressHuffCdic(data, payload, out, 0);
        default:
            return false;
        }
    }

    // UTF-8 序列总长（按首字节），非前导字节返回 0。
    static size_t utf8SeqLen(uint8_t c) {
        if ((c & 0xE0) == 0xC0) return 2;
        if ((c & 0xF0) == 0xE0) return 3;
        if ((c & 0xF8) == 0xF0) return 4;
        return 0;
    }

    // 隐藏锚点插入点若落在标签内部（INDX 流坐标不保证对齐标记边界），回退到
    // 该标签起始的 '<'，否则会把标签截成可见文本（如 <mbp:pagebreak/> → “ak/>”）。
    static void snapInsertOutsideTag(const std::string& s, size_t& local) {
        if (local > s.size()) local = s.size();
        const size_t lt = s.rfind('<', local ? local - 1 : 0);
        if (lt == std::string::npos || lt > local) return;
        const size_t gt = s.find('>', lt);
        if (gt == std::string::npos || gt >= local) local = lt;
    }

    // 从串尾回扫，判断是否停在未闭合的 '<' 之后（记录/章节边界劈开标签）。
    static bool endsInsideTag(const uint8_t* p, size_t n) {
        for (size_t i = n; i-- > 0;) {
            if (p[i] == '>') return false;
            if (p[i] == '<') return true;
        }
        return false;
    }

    // 惰性章节构建：命中 LRU 零重建；否则按记录区间解压、转码、改写、包壳后入缓存。
    std::vector<uint8_t> MobiBook::buildChapterDoc(size_t chapter_idx) {
        std::lock_guard<std::recursive_mutex> lk(mtx_);
        if (chapter_idx >= m_chapters.size()) return {};
        const ChapterRec& ch = m_chapters[chapter_idx];
        if (!ch.valid) return {};

        const std::string cacheKey = chapterCacheKey(chapter_idx);
        auto& chapterCache = bookutil::sharedChapterCache();
        std::shared_ptr<std::vector<uint8_t>> cached;
        if (chapterCache.get(cacheKey, cached) && cached)
            return *cached;

        std::string body;
        if (!m_is_kf8) {
            std::vector<uint8_t> raw;
            if (!decompressRecord(ch.rec_first, raw) || raw.empty()) return {};
            // 混合记录（HTML + 尾部裸 CSS）：只保留 CSS 起点之前的 HTML 部分。
            if (ch.content_cut < raw.size()) raw.resize(ch.content_cut);
            // 记录切分也会劈开 HTML 标签：上一记录停在标签内部时，本章开头的属性
            // 残片（如 "m\">"）会被当作正文渲染；同理本章结尾的残缺标签。两侧
            // 各修一刀：头部丢弃到首个 '>'，尾部截到最近 '<' 处。
            size_t head_erased = 0;    // 开头的标签残片丢弃字节数（影响 filepos 映射）
            size_t text_head_skip = 0; // 开头被丢弃的 UTF-8 残字节数
            size_t text_prefix = 0;    // 从上一记录补入的前导字节数
            if (!m_is_plain_text && !raw.empty()) {
                bool head_in_tag = false;
                if (ch.rec_first > 1) {
                    std::vector<uint8_t> prev;
                    if (decompressRecord(ch.rec_first - 1, prev) && !prev.empty())
                        head_in_tag = endsInsideTag(prev.data(), prev.size());
                }
                if (head_in_tag) {
                    // 残片里出现 '<' 说明不在标签内部（误判），放弃丢弃。
                    for (size_t i = 0; i < raw.size() && i < 256; ++i) {
                        if (raw[i] == '<') break;
                        if (raw[i] == '>') {
                            head_erased = i + 1;
                            raw.erase(raw.begin(), raw.begin() + head_erased);
                            break;
                        }
                    }
                }
                if (endsInsideTag(raw.data(), raw.size())) {
                    size_t lt = raw.size();
                    while (lt-- > 0)
                        if (raw[lt] == '<') break;
                    raw.resize(lt);
                }
            }
            // 记录切分可能劈开 UTF-8 多字节字符：本章以续字节开头时，从上一记录
            // 尾部取回前导字节补全；本章尾部残缺序列丢弃（由下一章开头补全）。
            // 否则 sanitizeUtf8 会在每章首尾各渲染一个 U+FFFD（显示为“?”）。
            const uint32_t enc = m_has_mobi_header ? m_mobi_header.text_encoding : 1252;
            std::string text;
            if (enc == 65001 && !raw.empty()) {
                size_t head_cont = 0;
                while (head_cont < raw.size() && head_cont < 3 &&
                       (raw[head_cont] & 0xC0) == 0x80)
                    ++head_cont;
                size_t tail_cut = 0;
                for (size_t back = 1; back <= 3 && back <= raw.size(); ++back) {
                    const uint8_t c = raw[raw.size() - back];
                    if ((c & 0xC0) == 0x80) continue;
                    const size_t need = utf8SeqLen(c);
                    if (need && need > back) tail_cut = back;
                    break;
                }
                std::string joined;
                if (head_cont > 0 && ch.rec_first > 1) {
                    std::vector<uint8_t> prev;
                    if (decompressRecord(ch.rec_first - 1, prev) && !prev.empty()) {
                        for (size_t back = 1; back <= 3 && back <= prev.size(); ++back) {
                            const uint8_t c = prev[prev.size() - back];
                            const size_t need = utf8SeqLen(c);
                            if (need == 0) continue;
                            bool ok = true;
                            for (size_t k = prev.size() - back + 1; k < prev.size(); ++k)
                                if ((prev[k] & 0xC0) != 0x80) { ok = false; break; }
                            if (ok && need == back + head_cont)
                                joined.assign(reinterpret_cast<const char*>(
                                                  prev.data() + prev.size() - back), back);
                            break;
                        }
                    }
                }
                const size_t head_skip = (head_cont > 0 && joined.empty()) ? head_cont : 0;
                text_head_skip = head_skip;
                text_prefix = joined.size();
                const size_t keep = raw.size() > head_skip + tail_cut
                    ? raw.size() - head_skip - tail_cut : 0;
                joined.append(reinterpret_cast<const char*>(raw.data() + head_skip), keep);
                text = decodeText(reinterpret_cast<const uint8_t*>(joined.data()),
                                  static_cast<uint32_t>(joined.size()));
            } else {
                text = decodeText(raw.data(), static_cast<uint32_t>(raw.size()));
            }
            // 同章多目录项且源 HTML 无锚点：按 filepos 局部偏移注入隐藏锚点
            // （从后往前插入，避免先插入的标签移动后续偏移）。
            auto inj = m_toc_inject_filepos.find(static_cast<int>(chapter_idx));
            if (inj != m_toc_inject_filepos.end() && !m_is_plain_text &&
                static_cast<size_t>(chapter_idx) < m_text_offsets.size()) {
                const uint64_t base = m_text_offsets[static_cast<size_t>(chapter_idx)];
                const uint64_t drop = head_erased + text_head_skip;
                std::vector<std::pair<size_t, uint32_t>> ins;
                for (uint32_t fp : inj->second) {
                    if (fp < base) continue;
                    const uint64_t lr = fp - base;
                    const size_t local = lr >= drop
                        ? static_cast<size_t>(lr - drop) + text_prefix : 0u;
                    if (local <= text.size()) ins.emplace_back(local, fp);
                }
                std::sort(ins.begin(), ins.end(),
                          [](const auto& a, const auto& b) { return a.first > b.first; });
                for (const auto& [local0, fp] : ins) {
                    size_t local = local0;
                    snapInsertOutsideTag(text, local);
                    char tag[56];
                    std::snprintf(tag, sizeof(tag), "<a id=\"filepos%010u\"></a>", fp);
                    text.insert(local, tag);
                }
            }
            body = m_is_plain_text
                ? "<pre>" + escapeHtml(text) + "</pre>"
                : rewriteHtml(text);
        }
        else {
            // KF8：重新解压章节覆盖的记录区间，拼回拼接流后按章节坐标切片。
            if (ch.kf8_part != 0xFFFFFFFF) {
                // 骨架+片段重建（KindleUnpack parts 口径）：得到完整 XHTML 文档，
                // 片段按原始插入位置进入 body；flow 资源已在 load 期从正文裁掉。
                body = assembleKf8Part(ch.kf8_part);
                if (body.empty()) return {};
                // 目录锚点注入（fid/off → 组装文档偏移）：必须在 addAidAnchors /
                // rewriteHtml 之前，二者的改写会移动字节偏移使局部坐标失效。
                auto kinj = m_toc_inject_kf8pos.find(static_cast<int>(chapter_idx));
                if (kinj != m_toc_inject_kf8pos.end() && !kinj->second.empty()) {
                    auto ins = kinj->second;
                    std::sort(ins.begin(), ins.end(),
                              [](const auto& a, const auto& b) { return a.first > b.first; });
                    for (const auto& [local0, fp] : ins) {
                        size_t local = static_cast<size_t>(
                            (std::min)(local0, static_cast<uint64_t>(body.size())));
                        snapInsertOutsideTag(body, local);
                        char tag[64];
                        std::snprintf(tag, sizeof(tag),
                                      "<a id=\"kf8pos%010u\"></a>", fp);
                        body.insert(local, tag);
                    }
                }
                addAidAnchors(body);       // aid → id="aid-X"，供链接定位
                body = rewriteHtml(body);
            } else {
            std::string full;
            for (uint32_t r = ch.rec_first; r <= ch.rec_last; ++r) {
                std::vector<uint8_t> raw;
                if (!decompressRecord(r, raw) || raw.empty()) continue;
                full.append(reinterpret_cast<const char*>(raw.data()), raw.size());
            }
            const uint64_t base = m_record_cum[ch.rec_first];
            size_t begin = static_cast<size_t>(ch.stream_begin - base);
            size_t endpos = static_cast<size_t>(ch.stream_end - base);
            if (endpos <= begin || begin >= full.size()) return {};
            // 流坐标（filepos）同样不保证落在标签边界：与 MOBI6 记录切片一致，
            // 头部残片跳到首个 '>' 之后，尾部残缺标签截到最近 '<'。
            if (!m_is_plain_text) {
                if (begin > 0 && endsInsideTag(
                        reinterpret_cast<const uint8_t*>(full.data()), begin)) {
                    for (size_t i = begin; i < full.size() && i < begin + 4096; ++i) {
                        if (full[i] == '>') { begin = i + 1; break; }
                    }
                }
                const size_t lim = std::min(endpos, full.size());
                if (lim > begin && endsInsideTag(
                        reinterpret_cast<const uint8_t*>(full.data()) + begin,
                        lim - begin)) {
                    size_t lt = lim;
                    while (lt-- > begin)
                        if (full[lt] == '<') break;
                    endpos = lt;
                }
            }
            if (endpos <= begin || begin >= full.size()) return {};
            body = full.substr(begin, std::min(endpos, full.size()) - begin);

            // KF8 同样会把书内 flow CSS 以裸文本追加在流末尾：该段多在 </html>
            // 之后（偶有片段在 CSS 之前）。骨架重建会把片段移进 body，CSS 若
            // 不先裁掉就会落在 <body> 内被渲染成正文。
            stripTrailingCssResidue(body);

            // KF8 skeleton/fragment 重建（KF8 正文全白的根因）：kindlegen 把每个
            // spine 条目存为 `<html>...<body aid="X"></body></html>` + 真实内容片段，
            // 片段位于 </html> 之后。必须把片段移回 <body> 内，否则下游
            // get_body_blocks 提取到的是空 body。
            const size_t bpos = findIcase(body, 0, "<body");
            if (bpos != std::string::npos) {
                const size_t bclose = findIcase(body, bpos, "</body");
                const size_t hclose = findIcase(body, bpos, "</html");
                if (bclose != std::string::npos && hclose != std::string::npos &&
                    hclose > bclose) {
                    const size_t tagEnd = body.find('>', hclose);
                    if (tagEnd != std::string::npos && tagEnd + 1 < body.size()) {
                        std::string frags = body.substr(tagEnd + 1);
                        while (!frags.empty() &&
                               (frags.front() == '\r' || frags.front() == '\n' ||
                                frags.front() == ' ' || frags.front() == '\t'))
                            frags.erase(frags.begin());
                        if (!frags.empty()) {
                            const std::string tail = body.substr(bclose, tagEnd + 1 - bclose);
                            body = body.substr(0, bclose) + frags + tail;
                        }
                    }
                }
            }
            body = rewriteHtml(body);
            }
        }

        // MOBI7 兜底：记录本身可能是完整文档（嵌套 html/body），先展开；
        // 再清掉记录头/尾的裸 CSS 残片，避免 CSS 规则作为正文可见文本渲染。
        if (!m_is_kf8 && !m_is_plain_text) {
            unwrapBodyIfDocument(body);
            stripLeadingCssResidue(body);
            stripTrailingCssResidue(body);
        }

        trimLeadingOrphanFragment(body);   // D4：切除章节头部孤儿标签残片

        // 骨架本身已是完整文档（含 <body>）时直接使用；纯片段才包壳，
        // 避免出现双层 <html>/<body> 令 get_body_blocks 取错 body。
        std::string doc = (m_is_kf8 && findIcase(body, 0, "<body") != std::string::npos)
            ? std::move(body)
            : wrapHtmlDocument(body);

        // KF8：把全部 CSS flow 以 <link> 注入 head（源文档缺 link 或 link
        // 指向被丢弃的嵌套 head 时仍能应用样式；flow 内容由 get_binary 供给）。
        // MOBI7 追加式 flow CSS 同样在此注入，保证样式真正生效。
        if (!m_is_plain_text) doc = injectKf8Styles(std::move(doc));

        auto sp = std::make_shared<std::vector<uint8_t>>(doc.begin(), doc.end());
        chapterCache.put(cacheKey, sp, sp->size());
        return *sp;
    }

    std::string MobiBook::chapterCacheKey(size_t chapter_idx) const {
        return book_path_ + "|" + std::to_string(m_file_size_) + "|" +
               std::to_string(m_cache_mtime) + "|" + std::to_string(m_cache_epoch) +
               "|" + std::to_string(chapter_idx);
    }

    // ==================== 文本转码与 HTML 处理 ====================

    std::string MobiBook::cp1252ToUtf8(const uint8_t* data, size_t len) {
        std::string out;
        out.reserve(len);
        for (size_t i = 0; i < len; ++i) {
            uint8_t b = data[i];
            if (b < 0x80) {
                out += static_cast<char>(b);
            }
            else if (b < 0xA0) {
                appendUtf8(out, kCp1252High[b - 0x80]);
            }
            else {
                appendUtf8(out, b);   // Latin-1 区段一致
            }
        }
        return out;
    }

    std::string MobiBook::sanitizeUtf8(const std::string& in) {
        std::string out;
        out.reserve(in.size());
        size_t i = 0, n = in.size();
        while (i < n) {
            unsigned char c = static_cast<unsigned char>(in[i]);
            size_t len;
            uint32_t cp;
            if (c < 0x80) { len = 1; cp = c; }
            else if ((c & 0xE0) == 0xC0) { len = 2; cp = c & 0x1F; }
            else if ((c & 0xF0) == 0xE0) { len = 3; cp = c & 0x0F; }
            else if ((c & 0xF8) == 0xF0) { len = 4; cp = c & 0x07; }
            else { appendUtf8(out, 0xFFFD); ++i; continue; }

            if (i + len > n) { appendUtf8(out, 0xFFFD); break; }
            bool valid = true;
            for (size_t k = 1; k < len; ++k) {
                unsigned char cc = static_cast<unsigned char>(in[i + k]);
                if ((cc & 0xC0) != 0x80) { valid = false; break; }
                cp = (cp << 6) | (cc & 0x3F);
            }
            if (!valid || (len == 2 && cp < 0x80) || (len == 3 && cp < 0x800) ||
                (len == 4 && cp < 0x10000) || cp > 0x10FFFF ||
                (cp >= 0xD800 && cp <= 0xDFFF)) {
                appendUtf8(out, 0xFFFD);
                ++i;
                continue;
            }
            out.append(in, i, len);
            i += len;
        }
        return out;
    }

    std::string MobiBook::decodeText(const uint8_t* data, uint32_t length) {
        if (data == nullptr || length == 0) return "";
        uint32_t enc = m_has_mobi_header ? m_mobi_header.text_encoding : 1252;
        if (enc == 65001) {
            return sanitizeUtf8(std::string(reinterpret_cast<const char*>(data), length));
        }
        // 1252 及绝大多数旧编码按 CP1252 处理（MOBI 实际仅使用 1252/65001）
        return cp1252ToUtf8(data, length);
    }

    std::string MobiBook::escapeHtml(const std::string& in) {
        std::string out;
        out.reserve(in.size());
        for (char c : in) {
            switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            default: out += c;
            }
        }
        return out;
    }

    std::string MobiBook::wrapHtmlDocument(const std::string& body) {
        return "<!DOCTYPE html><html><head><meta charset=\"utf-8\"></head><body>"
            + body + "</body></html>";
    }

    // KF8 part 重建：骨架切片 + 按 rawML 绝对插入位置依次嵌入片段
    //（与 KindleUnpack buildParts 的 insertpos - skelpos + 累计增量 同口径）。
    std::string MobiBook::assembleKf8Part(size_t part_idx) {
        if (part_idx >= m_kf8_skels.size() || m_record_cum.empty()) return {};
        const Kf8Skel& s = m_kf8_skels[part_idx];
        const uint64_t begin = s.start;
        uint64_t end = uint64_t(s.start) + s.len;
        for (uint32_t i = 0; i < s.frag_count; ++i) {
            const Kf8Frag& f = m_kf8_frags[s.frag_first + i];
            end = (std::max)(end, uint64_t(f.start) + f.len);
        }
        if (end <= begin) return {};

        auto recAt = [&](uint64_t pos) -> uint32_t {
            uint32_t lo = 1;
            uint32_t hi = static_cast<uint32_t>(m_record_cum.size()) - 2;
            while (lo < hi) {
                const uint32_t mid = lo + (hi - lo) / 2;
                if (m_record_cum[mid + 1] <= pos) lo = mid + 1; else hi = mid;
            }
            return lo;
        };
        const uint32_t r0 = recAt(begin);
        const uint32_t r1 = recAt(end - 1);
        std::string buf;
        for (uint32_t r = r0; r <= r1; ++r) {
            std::vector<uint8_t> raw;
            if (!decompressRecord(r, raw) || raw.empty()) continue;
            buf.append(reinterpret_cast<const char*>(raw.data()), raw.size());
        }
        const uint64_t base = m_record_cum[r0];
        if (s.start < base || s.start - base + s.len > buf.size()) return {};
        std::string doc = buf.substr(static_cast<size_t>(s.start - base), s.len);

        size_t delta = 0;
        for (uint32_t i = 0; i < s.frag_count; ++i) {
            const Kf8Frag& f = m_kf8_frags[s.frag_first + i];
            if (f.start < base || f.start - base + f.len > buf.size()) continue;
            int64_t rel = int64_t(f.insertpos) - int64_t(s.start) + int64_t(delta);
            if (rel < 0) rel = 0;
            if (rel > int64_t(doc.size())) rel = int64_t(doc.size());
            doc.insert(static_cast<size_t>(rel), buf,
                       static_cast<size_t>(f.start - base), f.len);
            delta += f.len;
        }
        return doc;
    }

    std::string MobiBook::injectKf8Styles(std::string doc) const {
        std::string links;
        if (m_kf8_flows.size() > 1) {
            for (size_t j = 1; j < m_kf8_flows.size(); ++j) {
                const Kf8Flow& fl = m_kf8_flows[j];
                if (fl.ext != ".css" || fl.data.empty()) continue;
                const std::string href = "flow_" + std::to_string(j) + ".css";
                if (doc.find(href) != std::string::npos) continue;   // 源文档已带该 link
                links += "<link rel=\"stylesheet\" type=\"text/css\" href=\"" + href + "\"/>";
            }
        } else {
            // MOBI7/混合：flow CSS 记录（manifest 编号 flow_{i+1}）。
            for (size_t i = 0; i < m_flow_records.size(); ++i) {
                if (m_flow_records[i].ext != ".css") continue;
                const std::string href = "flow_" + std::to_string(i + 1) + ".css";
                if (doc.find(href) != std::string::npos) continue;
                links += "<link rel=\"stylesheet\" type=\"text/css\" href=\"" + href + "\"/>";
            }
        }
        if (links.empty()) return doc;
        const size_t hp = findIcase(doc, 0, "</head");
        if (hp != std::string::npos) {
            doc.insert(hp, links);
            return doc;
        }
        const size_t bp = findIcase(doc, 0, "<body");
        if (bp != std::string::npos) {
            doc.insert(bp, "<head>" + links + "</head>");
            return doc;
        }
        return "<!DOCTYPE html><html><head><meta charset=\"utf-8\">" + links +
               "</head><body>" + doc + "</body></html>";
    }

    // Kindle Base32（0-9A-V，大小写不敏感）。
    long long MobiBook::kf8Base32(const std::string& s) {
        long long v = 0;
        for (char c : s) {
            int d;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'A' && c <= 'V') d = c - 'A' + 10;
            else if (c >= 'a' && c <= 'v') d = c - 'a' + 10;
            else return -1;
            v = v * 32 + d;
            if (v > 0x7FFFFFFF) return -1;
        }
        return v;
    }

    bool MobiBook::kf8ResolvePos(const std::string& fid, const std::string& off,
                                 int& part, std::string& anchor) {
        anchor.clear();
        const long long row = kf8Base32(fid);
        const long long o = kf8Base32(off);
        if (row < 0 || row >= static_cast<long long>(m_kf8_frags.size()) || o < 0) return false;
        const uint64_t pos = uint64_t(m_kf8_frags[static_cast<size_t>(row)].insertpos) +
                             uint64_t(o);
        int chosen = -1;
        for (size_t i = 0; i < m_kf8_skels.size(); ++i) {
            const Kf8Skel& s = m_kf8_skels[i];
            uint64_t end = uint64_t(s.start) + s.len;
            for (uint32_t k = 0; k < s.frag_count; ++k) {
                const Kf8Frag& f = m_kf8_frags[s.frag_first + k];
                end = (std::max)(end, uint64_t(f.start) + f.len);
            }
            if (pos >= s.start && pos < end) { chosen = int(i); break; }
        }
        if (chosen < 0) {
            for (size_t i = m_kf8_skels.size(); i-- > 0;) {
                if (m_kf8_skels[i].start <= pos) { chosen = int(i); break; }
            }
        }
        if (chosen < 0) return false;
        part = chosen;

        // KindleUnpack getIDTag 口径：在目标 part 的已重建文本中，从 pos 向前
        // 找最近的 id=/name=/aid= 标签；aid 统一映射到 id="aid-X"。
        const Kf8Skel& s = m_kf8_skels[static_cast<size_t>(chosen)];
        std::string doc;
        auto it = m_kf8_part_cache.find(static_cast<uint32_t>(chosen));
        if (it != m_kf8_part_cache.end()) {
            doc = it->second;
        } else {
            doc = assembleKf8Part(static_cast<size_t>(chosen));
            if (m_kf8_part_cache.size() >= 8) m_kf8_part_cache.erase(m_kf8_part_cache.begin());
            m_kf8_part_cache.emplace(static_cast<uint32_t>(chosen), doc);
        }
        if (doc.empty()) return true;
        size_t scan = static_cast<size_t>(
            (std::min)(uint64_t(doc.size()), pos >= s.start ? pos - s.start : 0));
        auto attr = [&](const std::string& tag, const char* name) -> std::string {
            size_t p = findIcase(tag, 0, name);
            if (p == std::string::npos) return {};
            p += std::char_traits<char>::length(name);
            while (p < tag.size() && (tag[p] == ' ' || tag[p] == '\t')) ++p;
            if (p >= tag.size() || tag[p] != '=') return {};
            ++p;
            while (p < tag.size() && (tag[p] == ' ' || tag[p] == '\t')) ++p;
            char quote = (p < tag.size() && (tag[p] == '"' || tag[p] == '\'')) ? tag[p] : '\0';
            if (quote) ++p;
            const size_t vs = p;
            while (p < tag.size() && (quote ? tag[p] != quote
                                            : (tag[p] != ' ' && tag[p] != '>' &&
                                               tag[p] != '/' && tag[p] != '\t'))) ++p;
            return tag.substr(vs, p - vs);
        };
        while (scan > 0) {
            const size_t lt = doc.rfind('<', scan - 1);
            if (lt == std::string::npos) break;
            const size_t gt = doc.find('>', lt);
            if (gt == std::string::npos) break;
            const std::string tag = doc.substr(lt, gt - lt + 1);
            if (findIcase(tag, 0, "<body") == 0) break;   // 正文内无更近锚点
            if (findIcase(tag, 0, "<meta") != 0) {
                std::string v = attr(tag, "id");
                if (!v.empty()) { anchor = v; break; }
                v = attr(tag, "name");
                if (!v.empty()) { anchor = v; break; }
                v = attr(tag, "aid");
                if (!v.empty()) { anchor = "aid-" + v; break; }
            }
            scan = lt;
        }
        return true;
    }

    // 片段行 → 所属骨架（part）。片段按骨架顺序连续存放，行号落在 [frag_first,
    // frag_first+frag_count) 内即为该骨架的片段。
    int MobiBook::kf8PartOfFrag(uint32_t row) const {
        if (!m_kf8_parts_ready) return -1;
        for (size_t i = 0; i < m_kf8_skels.size(); ++i) {
            const Kf8Skel& s = m_kf8_skels[i];
            if (row >= s.frag_first && row < s.frag_first + s.frag_count)
                return static_cast<int>(i);
        }
        return -1;
    }

    // (row, off) → assembleKf8Part 产物中的字节偏移：复刻其插入循环
    // （rel = insertpos - skel.start + 累计增量，夹取到 [0, 当前文档长度]）。
    bool MobiBook::kf8FragLocal(uint32_t part, uint32_t row, uint32_t off,
                                uint64_t& local) const {
        if (part >= m_kf8_skels.size()) return false;
        const Kf8Skel& s = m_kf8_skels[part];
        if (row < s.frag_first || row >= s.frag_first + s.frag_count) return false;
        uint64_t delta = 0;
        for (uint32_t i = 0; i < s.frag_count; ++i) {
            const Kf8Frag& f = m_kf8_frags[s.frag_first + i];
            int64_t rel = int64_t(f.insertpos) - int64_t(s.start) + int64_t(delta);
            const int64_t docsz = int64_t(s.len) + int64_t(delta);
            if (rel < 0) rel = 0;
            if (rel > docsz) rel = docsz;
            if (s.frag_first + i == row) {
                local = static_cast<uint64_t>(rel) + (off > f.len ? f.len : off);
                return true;
            }
            delta += f.len;
        }
        return false;
    }

    // 绝对 rawML 位置 → 该 part 组装文档内的字节偏移（无 fid/off 行号时的兜底）。
    bool MobiBook::kf8LocalFromPos(uint32_t part, uint64_t pos, uint64_t& local) const {
        if (part >= m_kf8_skels.size()) return false;
        const Kf8Skel& s = m_kf8_skels[part];
        if (pos < s.start) return false;
        const uint64_t q = pos - s.start;
        uint64_t delta = 0;
        if (q < s.len) {                 // 目标在骨架区间内
            uint64_t shift = 0;
            for (uint32_t i = 0; i < s.frag_count; ++i) {
                const Kf8Frag& f = m_kf8_frags[s.frag_first + i];
                int64_t rel = int64_t(f.insertpos) - int64_t(s.start) + int64_t(delta);
                const int64_t docsz = int64_t(s.len) + int64_t(delta);
                if (rel < 0) rel = 0;
                if (rel > docsz) rel = docsz;
                if (static_cast<uint64_t>(rel) <= q) shift += f.len;
                delta += f.len;
            }
            local = q + shift;
            return true;
        }
        for (uint32_t i = 0; i < s.frag_count; ++i) {   // 目标落在某个片段内容里
            const Kf8Frag& f = m_kf8_frags[s.frag_first + i];
            int64_t rel = int64_t(f.insertpos) - int64_t(s.start) + int64_t(delta);
            const int64_t docsz = int64_t(s.len) + int64_t(delta);
            if (rel < 0) rel = 0;
            if (rel > docsz) rel = docsz;
            if (pos >= f.insertpos && pos < uint64_t(f.insertpos) + f.len) {
                local = static_cast<uint64_t>(rel) + (pos - f.insertpos);
                return true;
            }
            delta += f.len;
        }
        local = static_cast<uint64_t>(s.len) + delta;   // 越过全部片段 → 文档末尾
        return true;
    }

    // 将 MOBI 专有图像引用（recindex / kindle:embed / kindle:flow）改写为标准引用
    static std::string mimeToExt(const std::string& mime) {
        if (mime.find("css") != std::string::npos) return ".css";
        if (mime.find("javascript") != std::string::npos) return ".js";
        if (mime.find("svg") != std::string::npos) return ".svg";
        if (mime.find("opentype") != std::string::npos) return ".otf";
        if (mime.find("truetype") != std::string::npos || mime.find("font") != std::string::npos) return ".ttf";
        if (mime.find("mp3") != std::string::npos || mime.find("mpeg") != std::string::npos) return ".mp3";
        if (mime.find("mp4") != std::string::npos || mime.find("video") != std::string::npos) return ".mp4";
        return ".bin";
    }

    std::string MobiBook::rewriteHtml(const std::string& src) {
        std::string html = src;
        stripGuideReferences(html);   // D4：剔除 guide/reference 导航元数据
        std::string out;
        out.reserve(html.size());
        size_t i = 0, n = html.size();
        auto base32ch = [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'V') ||
                   (c >= 'a' && c <= 'v');
        };
        // MOBI7 filepos 字节偏移 → 章节（m_text_offsets 为各章起点）。
        auto chapAt = [&](uint64_t fp) -> int {
            if (m_text_offsets.size() < 2) return 0;
            size_t lo = 0, hi = m_text_offsets.size() - 1;
            while (lo + 1 < hi) {
                const size_t mid = (lo + hi) / 2;
                if (m_text_offsets[mid] <= fp) lo = mid; else hi = mid;
            }
            return static_cast<int>(lo);
        };

        while (i < n) {
            // 1) recindex="NNNNN" 属性
            size_t attr = findIcase(html, i, "recindex");
            // 2) kindle:embed:NNNN 引用
            size_t embed = findIcase(html, i, "kindle:embed:");
            // 3) kindle:flow:NNNN?mime=... 引用（KF8 的 CSS/字体等资源）
            size_t flow = findIcase(html, i, "kindle:flow:");
            // 4) kindle:pos:fid:XXXX:off:YYYY 锚点（KF8 内部链接）
            size_t kpos = m_is_kf8 ? findIcase(html, i, "kindle:pos:") : std::string::npos;
            // 5) MOBI7 的 <a filepos=NNNN> 锚点（无 href 属性）
            size_t fpos = (!m_is_kf8 && !m_is_plain_text)
                ? findIcase(html, i, "filepos") : std::string::npos;

            size_t next = (std::min)(attr, embed);
            next = (std::min)(next, flow);
            next = (std::min)(next, kpos);
            next = (std::min)(next, fpos);
            if (next == std::string::npos) {
                out.append(html, i, n - i);
                break;
            }
            out.append(html, i, next - i);

            if (next == attr) {
                // 解析属性值
                size_t p = next + 8;
                while (p < n && (html[p] == ' ' || html[p] == '=')) ++p;
                char quote = (p < n && (html[p] == '"' || html[p] == '\'')) ? html[p] : '\0';
                if (quote) ++p;
                size_t vs = p;
                while (p < n && html[p] != quote && html[p] != '>' &&
                    !(quote == '\0' && (html[p] == ' ' || html[p] == '\t'))) ++p;
                std::string numstr = html.substr(vs, p - vs);
                if (quote && p < n) ++p;

                uint32_t recindex = 0;
                bool numeric = !numstr.empty();
                for (char c : numstr) {
                    if (c < '0' || c > '9') { numeric = false; break; }
                    recindex = recindex * 10 + static_cast<uint32_t>(c - '0');
                    if (recindex > 1000000) { numeric = false; break; }
                }
                auto it = numeric ? m_image_hrefs.find(recindex) : m_image_hrefs.end();
                if (it != m_image_hrefs.end() && !it->second.empty()) {
                    // 若所在标签已有 src，则仅移除 recindex 属性
                    size_t tag_start = html.rfind('<', next);
                    size_t tag_end = html.find('>', next);
                    bool has_src = false;
                    if (tag_start != std::string::npos && tag_end != std::string::npos) {
                        std::string tag = html.substr(tag_start, tag_end - tag_start);
                        has_src = findIcase(tag, 0, "src") != std::string::npos;
                    }
                    if (!has_src) out += "src=\"" + it->second + "\"";
                }
                i = p;
            }
            else if (next == kpos) {
                // kindle:pos:fid:<b32>:off:<b32> → 目标 part（章节）。fid 是 fragment
                // 索引行号，off 为片段内偏移；映射到 part 后按章节跳转（KindleUnpack
                // getIDTagByPosFid 的 pos 定位同口径，锚点粒度先到 part 起点）。
                size_t p = next + 11;   // len("kindle:pos:")
                bool ok = false;
                std::string fid, off;
                if (p + 4 <= n && html.compare(p, 4, "fid:") == 0) {
                    p += 4;
                    const size_t vs = p;
                    while (p < n && base32ch(html[p])) ++p;
                    fid = html.substr(vs, p - vs);
                    if (p + 5 <= n && html.compare(p, 5, ":off:") == 0) {
                        p += 5;
                        const size_t os = p;
                        while (p < n && base32ch(html[p])) ++p;
                        off = html.substr(os, p - os);
                        ok = !fid.empty() && !off.empty();
                    }
                }
                int part = -1;
                std::string anchor;
                if (ok && kf8ResolvePos(fid, off, part, anchor)) {
                    out += "content_" + std::to_string(part) + ".html";
                    if (!anchor.empty()) out += "#" + anchor;
                } else {
                    out.append(html, next, p - next);   // 映射失败保留原样
                }
                i = p;
            }
            else if (next == fpos) {
                // <a filepos=0000005376>：无 href 的 MOBI7 内部链接。改写为目标章节
                //（content_N.html）；同章内精确偏移暂不注入锚点。
                size_t p = next + 7;   // len("filepos")
                size_t q = p;
                while (q < n && (html[q] == ' ' || html[q] == '\t')) ++q;
                if (q < n && html[q] == '=') {
                    size_t vs = q + 1;
                    while (vs < n && (html[vs] == ' ' || html[vs] == '\t')) ++vs;
                    char quote = (vs < n && (html[vs] == '"' || html[vs] == '\'')) ? html[vs] : '\0';
                    if (quote) ++vs;
                    size_t ve = vs;
                    while (ve < n && html[ve] >= '0' && html[ve] <= '9') ++ve;
                    if (ve > vs) {
                        const std::string digits = html.substr(vs, ve - vs);
                        const uint64_t fp = std::strtoull(digits.c_str(), nullptr, 10);
                        const int chap = chapAt(fp);
                        // 目标章节内通常已有 id="filepos<原数字串>"（kindlegen 锚点），
                        // 保留 #fragment 可精确跳到段落而不是章首。
                        out += "href=\"content_" + std::to_string(chap) +
                               ".html#filepos" + digits + "\"";
                        if (quote && ve < n && html[ve] == quote) ++ve;
                        i = ve;
                    } else {
                        out.append(html, next, p - next);
                        i = p;
                    }
                } else {
                    out.append(html, next, p - next);
                    i = p;
                }
            }
            else {
                // kindle:embed:NNNN[?mime=...] 或 kindle:flow:NNNN?mime=...
                const bool is_flow = (next == flow);
                size_t p = next + (is_flow ? 12 : 13);
                size_t vs = p;
                while (p < n && std::isxdigit(static_cast<unsigned char>(html[p]))) ++p;
                std::string hexstr = html.substr(vs, p - vs);
                // 跳过查询参数直到引号/空白/标签结束
                size_t p_end = p;
                while (p_end < n && html[p_end] != '"' && html[p_end] != '\'' &&
                    html[p_end] != '>' && html[p_end] != ' ' && html[p_end] != '\t') ++p_end;

                uint32_t recindex = 0;
                bool ok = !hexstr.empty() && hexstr.size() <= 8;
                for (char c : hexstr) {
                    if (!ok) break;
                    recindex <<= 4;
                    if (c >= '0' && c <= '9') recindex |= static_cast<uint32_t>(c - '0');
                    else if (c >= 'a' && c <= 'f') recindex |= static_cast<uint32_t>(c - 'a' + 10);
                    else if (c >= 'A' && c <= 'F') recindex |= static_cast<uint32_t>(c - 'A' + 10);
                    else ok = false;
                }

                if (is_flow && ok) {
                    // flow 资源（KF8 的 CSS / 内嵌字体 / SVG 等）：编号是 flow 资源序号，
                    // 与图像 recindex 命名空间无关；必须一律改写为 flow_<序号>.<ext>，
                    // 不能查图像映射（旧实现误把 flow CSS/字体引用劫持成 image_N.jpg）。
                    std::string mime;
                    size_t mpos = findIcase(html, p, "mime=");
                    if (mpos != std::string::npos && mpos < p_end) {
                        size_t ms = mpos + 5, me = ms;
                        while (me < p_end && html[me] != '&' && html[me] != '"' &&
                               html[me] != '\'' && html[me] != ' ' && html[me] != '>') ++me;
                        mime = html.substr(ms, me - ms);
                    }
                    std::string ext;
                    if (static_cast<size_t>(recindex) < m_kf8_flows.size())
                        ext = m_kf8_flows[static_cast<size_t>(recindex)].ext;
                    if (ext.empty() || ext == ".bin") ext = mimeToExt(mime);
                    out += "flow_" + std::to_string(recindex) + ext;
                    i = p_end;
                    continue;
                }

                auto it = ok ? m_image_hrefs.find(recindex) : m_image_hrefs.end();
                if (it != m_image_hrefs.end() && !it->second.empty()) {
                    out += it->second;
                }
                else {
                    out.append(html, next, p_end - next);
                }
                i = p_end;
            }
        }
        return out;
    }

    // ==================== 图像提取 ====================

    bool MobiBook::detectImageType(const std::vector<uint8_t>& data, std::string& ext, std::string& mime) {
        return detectImageType(data.data(), data.size(), ext, mime);
    }

    bool MobiBook::detectImageType(const uint8_t* data, size_t len, std::string& ext, std::string& mime) {
        if (len >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) {
            ext = ".jpg"; mime = "image/jpeg"; return true;
        }
        if (len >= 8 && data[0] == 0x89 && data[1] == 0x50 && data[2] == 0x4E &&
            data[3] == 0x47 && data[4] == 0x0D && data[5] == 0x0A && data[6] == 0x1A && data[7] == 0x0A) {
            ext = ".png"; mime = "image/png"; return true;
        }
        if (len >= 6 && data[0] == 'G' && data[1] == 'I' && data[2] == 'F' &&
            data[3] == '8' && (data[4] == '7' || data[4] == '9') && data[5] == 'a') {
            ext = ".gif"; mime = "image/gif"; return true;
        }
        if (len >= 2 && data[0] == 'B' && data[1] == 'M') {
            ext = ".bmp"; mime = "image/bmp"; return true;
        }
        return false;
    }

    void MobiBook::extractImages() {
        m_res_records.clear();
        m_image_names.clear();
        m_image_hrefs.clear();
        if (!m_has_mobi_header) return;

        uint32_t first_img = m_mobi_header.first_image_index;
        uint32_t rec_count = static_cast<uint32_t>(m_record_info_list.size());
        if (first_img == 0 || first_img == 0xFFFFFFFF || first_img >= rec_count) return;

        uint32_t end = rec_count;
        uint32_t first_non_book = m_mobi_header.first_non_book_index;
        if (first_non_book > first_img && first_non_book < rec_count) {
            end = first_non_book;
        }
        if (m_kf8_boundary > first_img && m_kf8_boundary < end) {
            end = m_kf8_boundary;
        }

        for (uint32_t i = first_img; i < end; ++i) {
            uint32_t off = recordOffset(i);
            uint32_t len = recordLengthSafe(i);
            uint32_t recindex = i - first_img + 1;   // recindex 为 1 基
            if (len == 0 || len > 64 * 1024 * 1024) {
                m_image_hrefs[recindex] = "";
                continue;
            }
            std::string ext, mime;
            auto head = m_file.read_vec(off, std::min<uint32_t>(len, 8));
            if (head.empty() || !detectImageType(head.data(), head.size(), ext, mime)) {
                m_image_hrefs[recindex] = "";
                continue;
            }
            std::string name = "image_" + std::to_string(m_res_records.size()) + ext;
            m_image_hrefs[recindex] = name;
            m_image_names.push_back(name);
            ResRec r;
            r.off = off;
            r.len = len;
            r.ext = ext;
            r.mime = mime;
            m_res_records.push_back(std::move(r));
        }
    }

    // flow 资源类型识别：内嵌字体（sfnt/woff）、SVG，其余按书内 CSS 兜底。
    bool MobiBook::detectFlowType(const uint8_t* data, size_t len, std::string& ext, std::string& mime) {
        if (len >= 4) {
            if (data[0] == 'O' && data[1] == 'T' && data[2] == 'T' && data[3] == 'O') {
                ext = ".otf"; mime = "font/otf"; return true;
            }
            if (data[0] == 't' && data[1] == 't' && data[2] == 'c' && data[3] == 'f') {
                ext = ".ttc"; mime = "font/collection"; return true;
            }
            if (data[0] == 0 && data[1] == 1 && data[2] == 0 && data[3] == 0) {
                ext = ".ttf"; mime = "font/ttf"; return true;
            }
            if (data[0] == 'w' && data[1] == 'O' && data[2] == 'F' && data[3] == 'F') {
                ext = ".woff"; mime = "font/woff"; return true;
            }
            if (data[0] == 'w' && data[1] == 'O' && data[2] == 'F' && data[3] == '2') {
                ext = ".woff2"; mime = "font/woff2"; return true;
            }
        }
        // SVG：可读文本且含 <svg 标签
        size_t printable = 0;
        for (size_t k = 0; k < std::min<size_t>(len, 512); ++k) {
            const uint8_t c = data[k];
            if ((c >= 9 && c <= 126) || c == 10 || c == 13) ++printable;
        }
        if (len > 0 && printable * 10 >= std::min<size_t>(len, 512) * 9) {
            std::string head(reinterpret_cast<const char*>(data), std::min<size_t>(len, 512));
            if (head.find("<svg") != std::string::npos) {
                ext = ".svg"; mime = "image/svg+xml"; return true;
            }
        }
        // 兜底：KF8 flow 非图像资源以书内 CSS 为主
        ext = ".css"; mime = "text/css"; return true;
    }

    // 枚举正文记录之后、图像/索引记录之前的 flow 资源（CSS / 内嵌字体 / SVG / JS），
    // 供 manifest 清单与 has_css/has_font 判定对齐 EPUB 通道。
    //
    // 2026-12-02 修复：部分 MOBI7/azw3 书把书内 CSS 尾部拼进正文记录区间——HTML 流
    // 在某条记录内部结束，其后紧接 CSS，且 CSS 跨多条记录逐字节连续。旧实现只扫描
    // [text_end, first_img/kf8_boundary)，既漏掉区间内的 CSS 主片，又把混合记录整体
    // 判成正文跳过；本次重构为「Phase A 回扫定位起点 + Phase B 前扫合并区间」：同一
    // CSS 流的连续记录合并为一条 ResRec（rec_last 前移），首记录内部切片偏移记入
    // decomp_begin。
    void MobiBook::extractFlowResources() {
        m_flow_records.clear();
        if (!m_has_mobi_header) return;

        const uint32_t rec_count = static_cast<uint32_t>(m_record_info_list.size());
        if (rec_count == 0) return;

        // 正文记录区间以 PalmDoc record_count 为准（与 parseContentRecords 同口径）；
        // header 的 first/last_content_record 在部分 azw3 上不可靠，仅作兜底。
        uint32_t text_end = m_palm_doc_header.record_count;
        if (text_end == 0 || text_end >= rec_count) {
            text_end = m_mobi_header.last_content_record;
        }
        if (text_end == 0 || text_end == 0xFFFFFFFF || text_end >= rec_count) {
            text_end = 1;
        }
        uint32_t end = rec_count;
        // 注意：不能用 first_non_book_index 截断 flow 区间——KF8 的 CSS/内嵌字体
        // 常落在正文尾与首图记录之间（nonbook 指针早于 first_image_index），
        // 过早截断会把真实 flow 资源排除在外。边界只以首图 / KF8 边界为准。
        const uint32_t first_img = m_mobi_header.first_image_index;
        if (first_img != 0 && first_img != 0xFFFFFFFF && first_img < end) end = first_img;
        if (m_kf8_boundary > text_end && m_kf8_boundary < end) end = m_kf8_boundary;

        static const char* kStructMagic[] = {
            "INDX", "FLIS", "FCIS", "TAGX", "CNCX", "HUFF", "CDIC",
            "FDST", "RESC", "SRCS", "CMET", "AUDI", "VIDE"
        };
        static const char* kHtmlMarks[] = {
            "<html", "<body", "<head", "<!doctype", "<?xml", "<div", "<p>", "<p ",
            "<a ", "</a>", "<span", "<font", "<sup", "<em", "<guide", "<reference",
            "<mbp:", "filepos=", "kindle:pos", "id=\"filepos"
        };

        // 解压文本缓存：Phase A 回扫与 Phase B 前扫复用，避免重复解压同一记录。
        std::map<uint32_t, std::string> decomp_text;
        auto getDecomp = [&](uint32_t i) -> const std::string* {
            auto it = decomp_text.find(i);
            if (it != decomp_text.end()) return it->second.empty() ? nullptr : &it->second;
            std::vector<uint8_t> decomp;
            if (!decompressRecord(i, decomp) || decomp.empty()) {
                decomp_text.emplace(i, std::string());
                return nullptr;
            }
            auto res = decomp_text.emplace(
                i, std::string(reinterpret_cast<const char*>(decomp.data()), decomp.size()));
            return &res.first->second;
        };

        enum class RecPrecheck { Ok, BadLen, Padding, Struct, Image };
        auto precheck = [&](uint32_t i, std::vector<uint8_t>& head) -> RecPrecheck {
            const uint32_t off = recordOffset(i);
            const uint32_t len = recordLengthSafe(i);
            if (len == 0 || len > 64 * 1024 * 1024) return RecPrecheck::BadLen;
            head = m_file.read_vec(off, std::min<uint32_t>(len, 8));
            if (head.empty()) return RecPrecheck::BadLen;
            // 空 padding 记录（1~4 字节全零）跳过，不进入 flow 清单
            if (len <= 4) {
                bool all_zero = true;
                for (uint32_t z = 0; z < len; ++z) if (head[z] != 0) { all_zero = false; break; }
                if (all_zero) return RecPrecheck::Padding;
            }
            std::string magic = readStr(off, 4);
            for (const char* s : kStructMagic) if (magic == s) return RecPrecheck::Struct;
            std::string ext, mime;
            if (detectImageType(head.data(), head.size(), ext, mime)) return RecPrecheck::Image;
            return RecPrecheck::Ok;
        };

        // HTML 正文嗅探 + CSS 正向特征（沿用旧 extractFlowResources 口径）。
        auto classify = [&](const std::string& text, bool& is_text, bool& looks_css) {
            std::string low = text;
            for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            is_text = false;
            for (const char* mark : kHtmlMarks) {
                if (low.find(mark) != std::string::npos) { is_text = true; break; }
            }
            // 正文散文：含 HTML 实体或 CJK 且无 CSS 规则特征，按正文碎片跳过。
            if (!is_text) {
                const bool entity = low.find("&#") != std::string::npos ||
                                    low.find("&amp;") != std::string::npos ||
                                    low.find("&lt;") != std::string::npos;
                bool cjk = false;
                for (size_t k = 0; k + 2 < text.size(); ++k) {
                    const unsigned char b0 = static_cast<unsigned char>(text[k]);
                    if (b0 >= 0xE0 && b0 <= 0xEF) { cjk = true; break; }
                }
                if (entity || cjk) is_text = true;
            }
            const bool has_atrule =
                low.find("@font-face") != std::string::npos ||
                low.find("@page") != std::string::npos ||
                low.find("@import") != std::string::npos ||
                low.find("@media") != std::string::npos ||
                low.find("@charset") != std::string::npos;
            const bool has_rule_block =
                low.find("{") != std::string::npos &&
                (low.find(":", 0) != std::string::npos);
            const bool has_url = low.find("url(") != std::string::npos;
            looks_css = has_atrule || has_rule_block || has_url;
        };

        // ---- Phase A：从正文尾向前回扫，定位 CSS 区间左边界 ----
        // 纯 CSS 记录继续向前回扫并更新起点；HTML+CSS 混合记录在记录内部切出 CSS
        // 起点后停止；纯 HTML / 结构 / 图像 / padding / 解压失败立即停止。
        uint32_t start_rec = 0, start_begin = 0;
        bool found_start = false;
        constexpr uint32_t kBackDepth = 64;
        uint32_t depth = 0;
        for (uint32_t i = (text_end > 0 ? text_end - 1 : 0);
             i >= 1 && depth < kBackDepth; --i, ++depth) {
            std::vector<uint8_t> head;
            const RecPrecheck pc = precheck(i, head);
            if (pc != RecPrecheck::Ok) break;
            const std::string* textp = getDecomp(i);
            if (!textp) break;
            bool is_text = false, looks_css = false;
            classify(*textp, is_text, looks_css);

            if (is_text && looks_css) {
                // 混合记录：最后一个 `</` 之后的 `>` 再跳过空白，即记录内 CSS 起点。
                const std::string& text = *textp;
                size_t last_close = text.rfind("</");
                size_t cut = std::string::npos;
                if (last_close != std::string::npos) {
                    size_t gt = text.find('>', last_close);
                    if (gt != std::string::npos) {
                        ++gt;
                        while (gt < text.size() &&
                               (text[gt] == ' ' || text[gt] == '\t' ||
                                text[gt] == '\r' || text[gt] == '\n')) ++gt;
                        cut = gt;
                    }
                }
                if (cut != std::string::npos && cut < text.size()) {
                    const std::string slice = text.substr(cut);
                    bool slice_text = false, slice_css = false;
                    classify(slice, slice_text, slice_css);
                    // 切片不得含 HTML 标记，且需通过 CSS 正向特征；额外要求出现
                    // '}' / ';' / '@' 之一，降低散文片段被误判为 CSS 的置信风险。
                    const bool css_punct = slice.find('}') != std::string::npos ||
                                           slice.find(';') != std::string::npos ||
                                           slice.find('@') != std::string::npos;
                    if (!slice_text && slice_css && css_punct) {
                        start_rec = i;
                        start_begin = static_cast<uint32_t>(cut);
                        found_start = true;
                    }
                }
                break;
            }

            if (!is_text && looks_css) {
                // 纯 CSS 记录：继续向前回扫，看更早记录是否仍属同一 CSS 流。
                const bool css_punct = textp->find('}') != std::string::npos ||
                                       textp->find(';') != std::string::npos ||
                                       textp->find('@') != std::string::npos;
                if (!css_punct) break;
                start_rec = i;
                start_begin = 0;
                found_start = true;
                continue;
            }
            break;
        }

        // ---- Phase B：从起点记录前扫到 end，合并连续 CSS 为一条区间 ----
        ResRec cur;
        bool cur_open = false;
        auto closeCur = [&]() {
            if (cur_open) {
                m_flow_records.push_back(cur);
                cur_open = false;
            }
        };
        if (found_start) {
            cur.rec_index = start_rec;
            cur.rec_last = start_rec;
            cur.decomp_begin = start_begin;
            cur.off = recordOffset(start_rec);
            cur.len = recordLengthSafe(start_rec);
            cur.ext = ".css";
            cur.mime = "text/css";
            cur_open = true;
        }

        for (uint32_t i = found_start ? start_rec : text_end; i < end; ++i) {
            std::vector<uint8_t> head;
            const RecPrecheck pc = precheck(i, head);
            if (pc != RecPrecheck::Ok) { closeCur(); continue; }

            // 字体 / SVG 由原始字节头魔数识别，单记录保留旧行为；先于 CSS 合并收口。
            std::string ext, mime;
            if (detectFlowType(head.data(), head.size(), ext, mime)) {
                const bool is_font_or_svg =
                    ext == ".otf" || ext == ".ttc" || ext == ".ttf" ||
                    ext == ".woff" || ext == ".woff2" || ext == ".svg";
                if (is_font_or_svg) {
                    closeCur();
                    ResRec r;
                    r.off = recordOffset(i);
                    r.len = recordLengthSafe(i);
                    r.rec_index = i;
                    r.rec_last = i;
                    r.decomp_begin = 0;
                    r.ext = ext;
                    r.mime = mime;
                    m_flow_records.push_back(std::move(r));
                    continue;
                }
            }

            const std::string* textp = getDecomp(i);
            if (!textp) { closeCur(); continue; }

            // 混合首记录（decomp_begin>0）的 CSS 切片已在 Phase A 验证，
            // 不再按整记录判定，避免被前缀 HTML 误收口。
            if (cur_open && i == cur.rec_index && cur.decomp_begin > 0) continue;

            bool is_text = false, looks_css = false;
            classify(*textp, is_text, looks_css);
            if (!is_text && looks_css) {
                if (cur_open) {
                    cur.rec_last = i;
                } else {
                    cur = ResRec();
                    cur.off = recordOffset(i);
                    cur.len = recordLengthSafe(i);
                    cur.rec_index = i;
                    cur.rec_last = i;
                    cur.decomp_begin = 0;
                    cur.ext = ".css";
                    cur.mime = "text/css";
                    cur_open = true;
                }
            } else {
                closeCur();
            }
        }
        closeCur();
    }

    // extractFlowResources 之后调用：MOBI7/混合 azw 的书内 flow CSS 以裸文本追加在
    // 正文记录流末尾。逐记录成章时，混合记录（HTML + CSS）的后半段和其后的纯 CSS
    // 记录都会被当作章节正文渲染成可见的 CSS 规则。只在尾部收缩：纯 CSS 记录从
    // 章节表移除，混合记录记下截断点（buildChapterDoc 只保留 HTML 前缀）。
    void MobiBook::pruneFlowCssChapters() {
        if (m_is_kf8 || m_chapters.empty() || m_flow_records.empty()) return;

        std::map<uint32_t, uint32_t> cut;   // 混合记录号 → 保留的解压字节数
        std::map<uint32_t, char> pure_css;  // 整条记录都是 CSS
        for (const ResRec& r : m_flow_records) {
            if (r.ext != ".css") continue;
            if (r.decomp_begin > 0) cut[r.rec_index] = r.decomp_begin;
            else pure_css[r.rec_index] = 1;
            for (uint32_t i = r.rec_index + 1; i <= r.rec_last && i > r.rec_index; ++i)
                pure_css[i] = 1;
        }
        if (cut.empty() && pure_css.empty()) return;

        auto tagFreeCss = [&](uint32_t rec) {
            std::vector<uint8_t> raw;
            if (!decompressRecord(rec, raw) || raw.empty()) return false;
            const std::string text = decodeText(raw.data(), static_cast<uint32_t>(raw.size()));
            return text.find('<') == std::string::npos && looksLikeCssRules(text);
        };

        // 只裁尾部连续记录，前面章节的 filepos→章节映射不受影响。
        while (m_chapters.size() > 1 && pure_css.count(m_chapters.back().rec_first)) {
            if (!tagFreeCss(m_chapters.back().rec_first)) break;
            m_chapters.pop_back();
        }
        if (m_chapters.empty()) return;

        auto it = cut.find(m_chapters.back().rec_first);
        if (it != cut.end() && it->second > 0) {
            std::vector<uint8_t> raw;
            if (decompressRecord(m_chapters.back().rec_first, raw) &&
                it->second < raw.size()) {
                const uint8_t* p = raw.data() + it->second;
                if (std::memchr(p, '<', raw.size() - it->second) == nullptr)
                    m_chapters.back().content_cut = it->second;
            }
        }

        if (m_text_offsets.size() > m_chapters.size() + 1)
            m_text_offsets.resize(m_chapters.size() + 1);
    }

    // 读取跨记录 flow 资源（书内 CSS 区间）：逐记录解压拼接，再按 decomp_begin
    // 切去首记录内的 HTML 前缀；单条记录解压失败时回退该记录原始字节。
    // 单记录且 decomp_begin==0 的资源不走此路径（见 get_binary 快路径）。
    std::vector<uint8_t> MobiBook::readFlowResource(const ResRec& r) {
        std::vector<uint8_t> out;
        const uint32_t rec_count = static_cast<uint32_t>(m_record_info_list.size());
        const uint32_t first = r.rec_index;
        const uint32_t last = (r.rec_last > r.rec_index) ? r.rec_last : r.rec_index;
        if (first >= rec_count) return {};
        for (uint32_t i = first; i <= last && i < rec_count; ++i) {
            std::vector<uint8_t> decomp;
            if (decompressRecord(i, decomp) && !decomp.empty()) {
                out.insert(out.end(), decomp.begin(), decomp.end());
            } else {
                // 该记录解压失败：回退原始字节，避免区间内出现空洞。
                const uint32_t off = recordOffset(i);
                const uint32_t len = recordLengthSafe(i);
                if (len > 0 && m_file.range_ok(off, len)) {
                    std::vector<uint8_t> raw = m_file.read_vec(off, len);
                    out.insert(out.end(), raw.begin(), raw.end());
                }
            }
        }
        if (r.decomp_begin > 0 && out.size() > r.decomp_begin) {
            out.erase(out.begin(), out.begin() + r.decomp_begin);
        }
        return out;
    }

    // ==================== 内容记录解析 ====================

    bool MobiBook::parseContentRecords() {
        m_chapters.clear();
        m_record_cum.clear();
        m_text_offsets.clear();

        uint32_t rec_count = static_cast<uint32_t>(m_record_info_list.size());
        uint32_t first = 1, last = 0;

        if (m_has_mobi_header &&
            m_mobi_header.first_content_record > 0 &&
            m_mobi_header.last_content_record >= m_mobi_header.first_content_record &&
            m_mobi_header.last_content_record < rec_count) {
            first = m_mobi_header.first_content_record;
            last = m_mobi_header.last_content_record;
        }
        else {
            last = std::min<uint32_t>(m_palm_doc_header.record_count, rec_count - 1);
        }
        // 以 PalmDOC 文本记录数为准，并避开 KF8 部分
        last = std::min<uint32_t>(last, first + m_palm_doc_header.record_count - 1);
        if (m_kf8_boundary > first) {
            last = std::min<uint32_t>(last, m_kf8_boundary - 1);
        }
        if (last < first || last >= rec_count) return false;

        // 先提取图像，供后续 HTML 中的 recindex/kindle:embed 引用改写使用
        extractImages();

        // load 期只建记录索引：每条正文记录对应一章，解压/转码/包壳推迟到翻章时
        // （buildChapterDoc），产物入有界 LRU。m_text_offsets 以记录号为单位，
        // 供 INDX filepos 粗定位章节（MOBI7 的 NCX filepos 为解压流字节偏移，
        // 记录块大小见 PalmDocHeader.record_size）。
        const uint32_t rec_size = m_palm_doc_header.record_size ? m_palm_doc_header.record_size : 4096;
        for (uint32_t i = first; i <= last; ++i) {
            ChapterRec ch;
            ch.rec_first = i;
            ch.rec_last = i;
            ch.valid = true;
            m_chapters.push_back(std::move(ch));
            m_text_offsets.push_back(static_cast<size_t>((i - first) * rec_size));
        }
        m_text_offsets.push_back(static_cast<size_t>((last - first + 1) * rec_size));

        if (m_chapters.empty()) return false;
        return true;
    }

    // ==================== 纯 KF8（azw3）内容构建 ====================

    // 通用 INDX 链读取（NCX 之外的 KF8 Skeleton/Fragment 索引共用）：
    // 主记录 TAGX/entries_count 描述后续链记录数；每个链记录含 n 个条目。
    // 条目名字段（骨架名 / 片段插入位置）保留在 GenericIndxEntry::name。
    bool MobiBook::readIndexEntries(uint32_t start_rec, std::vector<GenericIndxEntry>& out) {
        out.clear();
        const uint32_t rec_count = static_cast<uint32_t>(m_record_info_list.size());
        if (start_rec == 0xFFFFFFFF || start_rec >= rec_count) return false;

        struct Tag { uint8_t tag, values, bitmask, control; };
        const uint32_t off = recordOffset(start_rec);
        const uint32_t len = recordLengthSafe(start_rec);
        if (len < 56 || readStr(off, 4) != "INDX") return false;

        const uint32_t header_length = readBE32(off + 4);
        const uint32_t entries_count = readBE32(off + 24);
        if (header_length < 56 || header_length > len ||
            entries_count == 0 || entries_count > 4096) return false;

        const uint32_t txoff = off + header_length;
        const uint32_t txlen = len - header_length;
        if (txlen < 12 || readStr(txoff, 4) != "TAGX") return false;
        const uint32_t tagx_len = readBE32(txoff + 4);
        const uint32_t control_bytes = readBE32(txoff + 8);
        if (tagx_len < 12 || tagx_len > txlen || control_bytes > 16) return false;
        const uint32_t tag_count = (tagx_len - 12) / 4;
        if (tag_count > 256) return false;
        std::vector<Tag> tags;
        tags.reserve(tag_count);
        for (uint32_t i = 0; i < tag_count; ++i) {
            const uint32_t t = readBE32(txoff + 12 + i * 4);
            tags.push_back(Tag{ uint8_t(t >> 24), uint8_t(t >> 16),
                                uint8_t(t >> 8), uint8_t(t) });
        }

        uint32_t cur = start_rec;
        for (uint32_t k = 0; k < entries_count; ++k) {
            if (++cur >= rec_count) break;
            const uint32_t roff = recordOffset(cur);
            const uint32_t rlen = recordLengthSafe(cur);
            if (rlen < 8) break;
            auto rec = m_file.read_vec(roff, rlen);
            if (rec.size() != rlen) break;
            const uint8_t* rp = rec.data();
            if (std::memcmp(rp, "INDX", 4) != 0) break;
            const uint32_t n = bufBE32(rp + 24);
            const uint32_t idxt = bufBE32(rp + 20);
            if (n == 0 || n > MAX_INDX_ENTRIES || idxt < 4 ||
                uint64_t(idxt) + 4 + uint64_t(n) * 2 > rlen) break;
            if (std::memcmp(rp + idxt, "IDXT", 4) != 0) break;

            for (uint32_t e = 0; e < n; ++e) {
                const uint32_t eoff = bufBE16(rp + idxt + 4 + e * 2);
                const uint32_t eend = (e + 1 < n) ? bufBE16(rp + idxt + 4 + (e + 1) * 2) : rlen;
                if (eoff >= rlen || eend > rlen || eend <= eoff) continue;
                const uint8_t* base = rp + eoff;
                const uint32_t elen = eend - eoff;
                if (elen < 1) continue;
                const uint32_t label_len = base[0];
                if (uint64_t(1) + label_len + control_bytes > elen) continue;

                GenericIndxEntry ge;
                ge.name.assign(reinterpret_cast<const char*>(base + 1), label_len);
                const uint8_t* ctrl = base + 1 + label_len;
                uint32_t pos = 1 + label_len + control_bytes;
                uint32_t ctrl_idx = 0;
                for (const Tag& tag : tags) {
                    if (tag.control == 1) { ++ctrl_idx; continue; }
                    if (ctrl_idx >= control_bytes) break;
                    uint32_t value = ctrl[ctrl_idx] & tag.bitmask;
                    if (value == 0) continue;
                    uint32_t value_count = 0xFFFFFFFF;
                    uint32_t value_bytes = 0;
                    if (value == tag.bitmask) {
                        if (popcount32(tag.bitmask) > 1) {
                            if (!readVarIntFwd(base, elen, pos, value_bytes)) break;
                        } else {
                            value_count = 1;
                        }
                    } else {
                        uint8_t mask = tag.bitmask;
                        while ((mask & 1) == 0) { mask >>= 1; value >>= 1; }
                        value_count = value;
                    }
                    std::vector<uint32_t> vals;
                    if (value_count != 0xFFFFFFFF) {
                        const uint32_t total = value_count * tag.values;
                        if (total > 100) break;
                        for (uint32_t q = 0; q < total; ++q) {
                            uint32_t v = 0;
                            if (!readVarIntFwd(base, elen, pos, v)) break;
                            vals.push_back(v);
                        }
                    } else {
                        uint32_t consumed = 0;
                        while (consumed < value_bytes && vals.size() < 100) {
                            uint32_t v = 0, before = pos;
                            if (!readVarIntFwd(base, elen, pos, v)) break;
                            consumed += pos - before;
                            vals.push_back(v);
                        }
                    }
                    auto& dst = ge.tags[tag.tag];
                    dst.insert(dst.end(), vals.begin(), vals.end());
                }
                out.push_back(std::move(ge));
            }
        }
        return !out.empty();
    }

    void MobiBook::buildKf8Parts(const std::string& /*rawml*/, size_t text_end) {
        m_kf8_skels.clear();
        m_kf8_frags.clear();
        m_kf8_part_to_chapter.clear();
        m_kf8_parts_ready = false;
        if (m_skel_index == 0xFFFFFFFF || m_frag_index == 0xFFFFFFFF) return;

        std::vector<GenericIndxEntry> skel_entries, frag_entries;
        if (!readIndexEntries(m_skel_index, skel_entries) ||
            !readIndexEntries(m_frag_index, frag_entries)) {
            if (mobi_dbg_enabled()) std::fprintf(stderr, "[KF8] index parse failed\n");
            return;
        }

        if (mobi_dbg_enabled()) {
            for (size_t i = 0; i < skel_entries.size() && i < 6; ++i) {
                const auto& e = skel_entries[i];
                std::fprintf(stderr, "[KF8] skel[%zu] name='%s'", i, e.name.c_str());
                for (const auto& kv : e.tags) {
                    std::fprintf(stderr, " t%u=[", unsigned(kv.first));
                    for (uint32_t v : kv.second) std::fprintf(stderr, "%u,", v);
                    std::fprintf(stderr, "]");
                }
                std::fprintf(stderr, "\n");
            }
            for (size_t i = 0; i < frag_entries.size() && i < 6; ++i) {
                const auto& e = frag_entries[i];
                std::fprintf(stderr, "[KF8] frag[%zu] name='%s'", i, e.name.c_str());
                for (const auto& kv : e.tags) {
                    std::fprintf(stderr, " t%u=[", unsigned(kv.first));
                    for (uint32_t v : kv.second) std::fprintf(stderr, "%u,", v);
                    std::fprintf(stderr, "]");
                }
                std::fprintf(stderr, "\n");
            }
        }
        m_kf8_frags.reserve(frag_entries.size());
        for (const auto& e : frag_entries) {
            if (e.name.empty()) return;   // 片段名是十进制插入位置
            Kf8Frag f;
            f.insertpos = static_cast<uint32_t>(std::strtoull(e.name.c_str(), nullptr, 10));
            auto t3 = e.tags.find(3);
            auto t4 = e.tags.find(4);
            auto t6 = e.tags.find(6);
            if (t6 == e.tags.end() || t6->second.size() < 2) return;
            f.fileno = (t3 != e.tags.end() && !t3->second.empty()) ? t3->second[0] : 0;
            f.seq = (t4 != e.tags.end() && !t4->second.empty()) ? t4->second[0] : 0;
            // KindleUnpack buildParts：片段内容在 rawML 中紧接各骨架顺序排布，
            // tag6 的 [start,len] 此处不可靠（start 常与骨架重叠）；内容起点在
            // 下面按骨架顺序累计得到，这里只取长度。
            f.start = 0;
            f.len = t6->second[1];
            if (f.len == 0 || f.len > 16u * 1024 * 1024) return;
            m_kf8_frags.push_back(f);
        }

        uint32_t frag_ptr = 0;
        for (const auto& e : skel_entries) {
            auto t1 = e.tags.find(1);
            auto t6 = e.tags.find(6);
            if (t6 == e.tags.end() || t6->second.size() < 2) return;
            Kf8Skel s;
            s.start = t6->second[0];
            s.len = t6->second[1];
            s.frag_count = (t1 != e.tags.end() && !t1->second.empty()) ? t1->second[0] : 0;
            s.frag_first = frag_ptr;
            if (uint64_t(s.start) + s.len > text_end) return;
            if (uint64_t(frag_ptr) + s.frag_count > m_kf8_frags.size()) return;
            frag_ptr += s.frag_count;
            m_kf8_skels.push_back(s);
        }
        if (m_kf8_skels.empty()) return;

        // 片段内容按 “骨架, 本骨架的片段…” 顺序连续排布（KindleUnpack baseptr 口径）。
        uint64_t bp = 0;
        for (auto& s : m_kf8_skels) {
            bp = std::max<uint64_t>(bp, uint64_t(s.start) + s.len);
            for (uint32_t i = 0; i < s.frag_count; ++i) {
                Kf8Frag& f = m_kf8_frags[s.frag_first + i];
                f.start = static_cast<uint32_t>(bp);
                bp += f.len;
                if (bp > text_end) {
                    if (mobi_dbg_enabled())
                        std::fprintf(stderr, "[KF8] frag content overrun at %llu > %zu\n",
                                     (unsigned long long)bp, text_end);
                    return;
                }
            }
        }
        m_kf8_parts_ready = true;
        if (mobi_dbg_enabled())
            std::fprintf(stderr, "[KF8] parts: skels=%zu frags=%zu flows=%zu text_end=%zu\n",
                         m_kf8_skels.size(), m_kf8_frags.size(),
                         m_kf8_flows.size() > 0 ? m_kf8_flows.size() - 1 : 0, text_end);
    }

    // KF8 文本记录是同一 HTML 流的分片：拼接后按顶层文档边界切分章节
    //（kindlegen 把每个 spine 条目存为完整 XHTML 文档，NCX 的 filepos 指向
    //  片段起点，需要 skel/frag 重建才能精确映射；按文档切分等效且稳健）
    bool MobiBook::buildKf8Content() {
        m_chapters.clear();
        m_record_cum.clear();
        m_text_offsets.clear();

        uint32_t rec_count = static_cast<uint32_t>(m_record_info_list.size());
        uint32_t first = 1, last = 0;
        if (m_mobi_header.first_content_record > 0 &&
            m_mobi_header.last_content_record >= m_mobi_header.first_content_record &&
            m_mobi_header.last_content_record < rec_count) {
            first = m_mobi_header.first_content_record;
            last = m_mobi_header.last_content_record;
        }
        else {
            last = std::min<uint32_t>(m_palm_doc_header.record_count, rec_count - 1);
        }
        last = std::min<uint32_t>(last, first + m_palm_doc_header.record_count - 1);
        if (last < first || last >= rec_count) return false;

        // 先提取资源，供 kindle:embed/flow 改写使用
        extractImages();

        // 索引扫描：逐记录解压拼接以定位顶层文档边界（cuts），同时记录各记录在
        // 拼接流中的累计偏移 m_record_cum，供翻章时按区间重新解压。扫描结束后
        // 拼接流即释放，正文不驻留；章节文档在 buildChapterDoc 中按需重建并入 LRU。
        std::string full;
        m_record_cum.assign(last + 2, 0);
        // 按头声明的解压文本长度预留容量，避免拼接过程中多次扩容整串搬移；
        // 声明值缺失/偏小时仅作提示，不足仍按增长策略扩容。
        {
            const uint64_t hint = m_palm_doc_header.text_length;
            const size_t cap = static_cast<size_t>(
                std::min<uint64_t>(std::max<uint64_t>(hint, 16384), 256ull * 1024 * 1024));
            full.reserve(cap);
        }
        size_t ok_records = 0;
        size_t failed_records = 0;
        uint64_t cumulative = 0;
        const auto t_decomp0 = std::chrono::steady_clock::now();
        for (uint32_t i = first; i <= last; ++i) {
            m_record_cum[i] = cumulative;
            std::vector<uint8_t> raw;
            if (!decompressRecord(i, raw) || raw.empty()) {
                // 解压失败不再静默：计数 + 调试日志（MOBI_DEBUG=1），
                // 失败超过 10% 视为整书损坏，返回失败而非无声缺章
                ++failed_records;
                if (mobi_dbg_enabled())
                    std::fprintf(stderr, "[MOBI] record %u decompress failed (%zu)\n",
                                 i, failed_records);
                continue;
            }
            cumulative += raw.size();
            full.append(reinterpret_cast<const char*>(raw.data()), raw.size());
            ++ok_records;
        }
        m_record_cum[last + 1] = cumulative;
        if (ok_records == 0 || full.empty()) return false;
        {
            const uint32_t total = last - first + 1;
            if (failed_records * 10 >= total) {
                dbg("kf8_decompress_fail");
                return false;
            }
        }

        const auto t_scan0 = std::chrono::steady_clock::now();

        // FDST：rawML = 正文流 [0] + 资源流片 [1..N]（CSS/SVG/字体）。
        // KindleUnpack k8proc 同口径；资源流必须从正文裁掉（否则 CSS 会混入
        // 最后一章正文），并由 get_binary(flow_N) 按流片供给。
        size_t text_end = full.size();
        if (m_fdst_index != 0xFFFFFFFF && m_fdst_count >= 2) {
            const uint32_t roff = recordOffset(m_fdst_index);
            const uint32_t rlen = recordLengthSafe(m_fdst_index);
            auto fd = m_file.read_vec(roff, rlen);
            if (fd.size() >= 12 && std::memcmp(fd.data(), "FDST", 4) == 0) {
                const uint32_t n = bufBE32(fd.data() + 8);
                if (n == m_fdst_count && 12ull + 8ull * n <= fd.size()) {
                    std::vector<uint32_t> starts(n);
                    bool ok = true;
                    for (uint32_t j = 0; j < n; ++j) {
                        starts[j] = bufBE32(fd.data() + 12 + j * 8);
                        if (starts[j] > full.size() ||
                            (j > 0 && starts[j] < starts[j - 1])) { ok = false; break; }
                    }
                    if (ok) {
                        m_kf8_flows.assign(n, Kf8Flow{});
                        for (uint32_t j = 0; j < n; ++j) {
                            const uint32_t s = starts[j];
                            const uint32_t e = (j + 1 < n) ? starts[j + 1]
                                                           : static_cast<uint32_t>(full.size());
                            if (e > s) {
                                auto& fl = m_kf8_flows[j];
                                fl.data.assign(full.begin() + s, full.begin() + e);
                                detectFlowType(fl.data.data(), fl.data.size(), fl.ext, fl.mime);
                            }
                        }
                        m_kf8_flows[0].data.clear();   // 正文流由骨架/片段提供
                        text_end = starts[1];
                        full.resize(text_end);         // 资源流已搬出，正文不再包含 CSS
                    }
                }
            }
        }

        buildKf8Parts(full, text_end);
        if (m_kf8_parts_ready) {
            // 章节 = 骨架 + 该骨架的全部片段（KindleUnpack "parts"）。
            auto recAt = [&](uint64_t pos) -> uint32_t {
                uint32_t lo = first, hi = last;
                while (lo < hi) {
                    const uint32_t mid = lo + (hi - lo) / 2;
                    if (m_record_cum[mid + 1] <= pos) lo = mid + 1; else hi = mid;
                }
                return lo;
            };
            m_kf8_part_to_chapter.assign(m_kf8_skels.size(), -1);
            for (size_t k = 0; k < m_kf8_skels.size(); ++k) {
                const Kf8Skel& s = m_kf8_skels[k];
                uint64_t begin = s.start;
                uint64_t end = uint64_t(s.start) + s.len;
                for (uint32_t i = 0; i < s.frag_count; ++i) {
                    const Kf8Frag& f = m_kf8_frags[s.frag_first + i];
                    end = (std::max)(end, uint64_t(f.start) + f.len);
                }
                end = (std::min)(end, uint64_t(text_end));
                if (end <= begin) continue;
                ChapterRec ch;
                ch.kf8_part = static_cast<uint32_t>(k);
                ch.rec_first = recAt(begin);
                ch.rec_last = recAt(end - 1);
                ch.stream_begin = begin;
                ch.stream_end = end;
                ch.valid = true;
                m_kf8_part_to_chapter[k] = static_cast<int>(m_chapters.size());
                m_chapters.push_back(std::move(ch));
                m_text_offsets.push_back(static_cast<size_t>(begin));
            }
            m_text_offsets.push_back(text_end);
            if (m_chapters.empty()) return false;
            if (mobi_dbg_enabled())
                std::fprintf(stderr,
                    "[MOBI] kf8build(parts) full=%zu skels=%zu frags=%zu flows=%zu chapters=%zu\n",
                    full.size(), m_kf8_skels.size(), m_kf8_frags.size(),
                    m_kf8_flows.empty() ? 0 : m_kf8_flows.size() - 1, m_chapters.size());
            return true;
        }

        // 按顶层文档起点切分（优先 <?xml 声明，无则退回 <html>）
        std::vector<size_t> cuts;
        cuts.push_back(0);
        const char* docMark = full.find("<?xml", 0) != std::string::npos ? "<?xml" : "<html";
        size_t search = 0;
        while (cuts.size() < 800) {
            const size_t p = findIcase(full, search, docMark);
            if (p == std::string::npos) break;
            if (p > cuts.back()) cuts.push_back(p);
            search = p + 1;
        }
        const auto t_orphan0 = std::chrono::steady_clock::now();

        // 孤儿声明段防护：文档标记命中的是标记位置而非文档起点（如 docMark=<html
        // 而首文档带 <?xml/DOCTYPE 前缀）时，前缀会自成一个 28~200 字节的"空章"，
        // 打开即第一屏空白。把无 <html/<body 的过小段并入下一章（只删切点不删内容，
        // m_text_offsets 映射随之保持一致）。
        auto segHasDoc = [&](size_t b, size_t e) {
            const size_t ph = findIcase(full, b, "<html");
            if (ph != std::string::npos && ph < e) return true;
            const size_t pb = findIcase(full, b, "<body");
            return pb != std::string::npos && pb < e;
        };
        for (size_t k = 0; k + 1 < cuts.size(); ) {
            const size_t segLen = cuts[k + 1] - cuts[k];
            if (segLen < 2048 && !segHasDoc(cuts[k], cuts[k + 1])) {
                cuts.erase(cuts.begin() + static_cast<ptrdiff_t>(k + 1));
                continue;   // 可能连续孤儿，重查当前段
            }
            ++k;
        }
        if (mobi_dbg_enabled()) {
            const double decomp_ms = std::chrono::duration<double, std::milli>(t_scan0 - t_decomp0).count();
            const double scan_ms = std::chrono::duration<double, std::milli>(t_orphan0 - t_scan0).count();
            const double orphan_ms = dbg_ms_since(t_orphan0);
            std::fprintf(stderr,
                "[MOBI] kf8build ms: decomp=%.1f scan=%.1f orphan=%.1f full=%zu ok=%zu cuts=%zu\n",
                decomp_ms, scan_ms, orphan_ms, full.size(), ok_records, cuts.size());
        }

        // 流坐标 → 记录区间：为每章定位覆盖 [begin,end) 的首末记录。
        auto recordAt = [&](uint64_t pos) -> uint32_t {
            uint32_t lo = first, hi = last;
            while (lo < hi) {
                const uint32_t mid = lo + (hi - lo) / 2;
                if (m_record_cum[mid + 1] <= pos) lo = mid + 1; else hi = mid;
            }
            return lo;
        };

        for (size_t k = 0; k < cuts.size(); ++k) {
            const uint64_t begin = cuts[k];
            const uint64_t endpos = (k + 1 < cuts.size()) ? cuts[k + 1] : full.size();
            if (endpos <= begin) continue;
            ChapterRec ch;
            ch.rec_first = recordAt(begin);
            ch.rec_last = recordAt(endpos > begin ? endpos - 1 : begin);
            ch.stream_begin = begin;
            ch.stream_end = endpos;
            ch.valid = true;
            m_chapters.push_back(std::move(ch));
        }
        if (m_chapters.empty()) return false;

        // m_text_offsets 改存切分点，供 chapterByPos(filepos) 映射章节
        m_text_offsets = cuts;
        m_text_offsets.push_back(full.size());

        // 调试：dump 拼接流（MOBI_DEBUG=1 且设置 MOBI_DUMP 路径）
        if (mobi_dbg_enabled()) {
            if (const char* dump_path = std::getenv("MOBI_DUMP"); dump_path && dump_path[0] != '\0') {
                std::ofstream df(dump_path, std::ios::binary);
                if (df) df.write(full.data(), static_cast<std::streamsize>(full.size()));
            }
        }
        return true;
    }

    // ==================== INDX/NCX 目录 ====================

    // 解析 INDX/NCX 索引链，返回条目（filepos/cncx/level）与 CNCX 字符串数据
    bool MobiBook::collectIndxEntries(std::vector<IndxEntry>& entries,
                                      std::vector<uint8_t>& cncx_data, uint32_t& cncx_encoding) {
        uint32_t rec_count = static_cast<uint32_t>(m_record_info_list.size());

        // ---- 内部结构 ----
        struct TagxTag { uint8_t tag, values, bitmask, control; };
        struct IndxMeta {
            uint32_t header_length = 0, type = 0, idxt_offset = 0;
            uint32_t entries_count = 0, encoding = 1252, total = 0, cncx_count = 0;
            uint32_t control_bytes = 0;
            std::vector<TagxTag> tags;
            bool has_filepos = false, has_label = false, has_level = false, has_parent = false;
        };

        auto parseTagx = [&](uint32_t off, uint32_t len, IndxMeta& meta) -> bool {
            if (len < 12 || readStr(off, 4) != "TAGX") return false;
            uint32_t tagx_len = readBE32(off + 4);
            meta.control_bytes = readBE32(off + 8);
            if (tagx_len < 12 || tagx_len > len || meta.control_bytes > 16) return false;
            uint32_t count = (tagx_len - 12) / 4;
            if (count > 256) return false;
            for (uint32_t i = 0; i < count; ++i) {
                uint32_t t = readBE32(off + 12 + i * 4);
                TagxTag tag{ uint8_t(t >> 24), uint8_t(t >> 16), uint8_t(t >> 8), uint8_t(t) };
                meta.tags.push_back(tag);
                if (tag.tag == 1) meta.has_filepos = true;  // link target byte offset
                if (tag.tag == 3) meta.has_label = true;    // title offset into CNCX
                if (tag.tag == 4) meta.has_level = true;    // hierarchy level (0-based)
                // 21/22/23 = parent / first child / last child（显式父子链）
                if (tag.tag == 21 || tag.tag == 22 || tag.tag == 23) meta.has_parent = true;
            }
            // NCX 必须同时具备 label(3) / level(4) 以及 filepos(1) 或父子链(21/22/23)。
            // 仅凭 tag4 会误判 KF8 的 SKEL 索引（tag4 是 fragment 序号，
            // 标题为 "P-//*[@aid='..']" 选择器），导致目录退化为扁平章节。
            return meta.has_label && meta.has_level && (meta.has_filepos || meta.has_parent);
        };

        // 解析单条索引条目，提取 tag1(filepos)/tag3(cncx)/tag4(level)；base 指向条目本地缓冲
        auto parseEntry = [&](const uint8_t* base, uint32_t len, const IndxMeta& meta, IndxEntry& e) -> bool {
            if (len < 1 || !base) return false;
            uint32_t label_len = base[0];
            if (uint64_t(1) + label_len + meta.control_bytes > len) return false;
            uint32_t pos = 1 + label_len;
            const uint8_t* ctrl = base + pos;
            pos += meta.control_bytes;

            uint32_t ctrl_idx = 0;
            for (const auto& tag : meta.tags) {
                if (tag.control == 1) { ++ctrl_idx; continue; }
                if (ctrl_idx >= meta.control_bytes) break;
                uint32_t value = ctrl[ctrl_idx] & tag.bitmask;
                if (value == 0) continue;

                uint32_t value_count = 0xFFFFFFFF;
                uint32_t value_bytes = 0;
                if (value == tag.bitmask) {
                    if (popcount32(tag.bitmask) > 1) {
                        if (!readVarIntFwd(base, len, pos, value_bytes)) return false;
                    }
                    else {
                        value_count = 1;
                    }
                }
                else {
                    uint8_t mask = tag.bitmask;
                    while ((mask & 1) == 0) { mask >>= 1; value >>= 1; }
                    value_count = value;
                }

                // 读取该标签的值序列
                std::vector<uint32_t> vals;
                if (value_count != 0xFFFFFFFF) {
                    uint32_t n = value_count * tag.values;
                    if (n > 100) return false;
                    for (uint32_t k = 0; k < n; ++k) {
                        uint32_t v = 0;
                        if (!readVarIntFwd(base, len, pos, v)) return false;
                        vals.push_back(v);
                    }
                }
                else {
                    uint32_t consumed = 0;
                    while (consumed < value_bytes && vals.size() < 100) {                        uint32_t v = 0, before = pos;
                        if (!readVarIntFwd(base, len, pos, v)) return false;
                        consumed += pos - before;
                        vals.push_back(v);
                    }
                }

                if (tag.tag == 1 && !vals.empty()) e.filepos = vals[0];
                else if (tag.tag == 3 && !vals.empty()) e.cncx = vals[0];
                else if (tag.tag == 4 && !vals.empty()) e.level = vals[0];
                else if (tag.tag == 21 && !vals.empty()) e.parent = int32_t(vals[0]);
                else if (tag.tag == 22 && !vals.empty()) e.child1 = int32_t(vals[0]);
                else if (tag.tag == 23 && !vals.empty()) e.childn = int32_t(vals[0]);
                else if (tag.tag == 6 && vals.size() >= 2) {
                    // KF8 nav：[fragment 行, 行内偏移]（与 kindle:pos:fid/off 同口径）
                    e.nav_row = int32_t(vals[0]);
                    e.nav_off = vals[1];
                }
            }
            return true;
        };

        // 候选 INDX 起点：先只试 MOBI 头里的索引指针。kindlegen 正常书可一次命中，
        // 免去逐记录探测（实测暖缓存下 250~1075 次 4B 小读要 4~17ms）；
        // 头指针全部失败时才扫描记录区兜底。
        std::vector<uint32_t> header_candidates;
        auto addHeaderCandidate = [&](uint32_t v) {
            if (v > 0 && v != 0xFFFFFFFF && v < rec_count) header_candidates.push_back(v);
        };
        addHeaderCandidate(m_mobi_header.orthographic_index);
        addHeaderCandidate(m_mobi_header.inflection_index);
        addHeaderCandidate(m_mobi_header.index_names);
        addHeaderCandidate(m_mobi_header.index_keys);
        addHeaderCandidate(m_mobi_header.extra_index0);
        addHeaderCandidate(m_mobi_header.extra_index1);
        addHeaderCandidate(m_mobi_header.extra_index2);
        addHeaderCandidate(m_mobi_header.extra_index3);
        addHeaderCandidate(m_mobi_header.extra_index4);
        addHeaderCandidate(m_mobi_header.extra_index5);
        std::sort(header_candidates.begin(), header_candidates.end());
        header_candidates.erase(std::unique(header_candidates.begin(), header_candidates.end()),
                                header_candidates.end());

        std::vector<bool> consumed(rec_count, false);

        // 尝试把 start 作为 NCX INDX 链起点解析；成功才把条目/CNCX 提交到输出
        // （失败尝试的产物留在局部容器，不污染结果）。
        auto try_candidate = [&](uint32_t start) -> bool {
            if (start >= rec_count || consumed[start]) return false;
            uint32_t off = recordOffset(start);
            uint32_t len = recordLengthSafe(start);
            if (len < 56 || readStr(off, 4) != "INDX") return false;

            IndxMeta meta;
            meta.header_length = readBE32(off + 4);
            meta.type = readBE32(off + 12);
            meta.idxt_offset = readBE32(off + 20);
            meta.entries_count = readBE32(off + 24);
            meta.encoding = readBE32(off + 28);
            meta.total = readBE32(off + 36);
            meta.cncx_count = readBE32(off + 52);
            if (mobi_dbg_enabled())
                std::fprintf(stderr, "[INDX] rec=%u len=%u hdrlen=%u type=%u entries=%u total=%u cncx=%u\n",
                             start, len, meta.header_length, meta.type,
                             meta.entries_count, meta.total, meta.cncx_count);
            if (meta.header_length < 56 || meta.header_length > len) return false;
            if (meta.type == 2) {   // 变形索引，跳过
                consumed[start] = true;
                return false;
            }
            if (meta.entries_count > 1000 || meta.total > MAX_INDX_ENTRIES || meta.cncx_count > 64) return false;
            if (!parseTagx(off + meta.header_length, len - meta.header_length, meta)) {
                consumed[start] = true;
                return false;
            }
            if (mobi_dbg_enabled()) {
                std::fprintf(stderr, "[INDX] tags=");
                for (const auto& t : meta.tags)
                    std::fprintf(stderr, "%u(v%u,m%02x,c%u),", unsigned(t.tag),
                                 unsigned(t.values), unsigned(t.bitmask), unsigned(t.control));
                std::fprintf(stderr, " (filepos=%d label=%d level=%d parent=%d)\n",
                             meta.has_filepos ? 1 : 0, meta.has_label ? 1 : 0,
                             meta.has_level ? 1 : 0, meta.has_parent ? 1 : 0);
            }

            // 标记整条索引链占用记录
            consumed[start] = true;
            uint32_t r = start;
            for (uint32_t k = 0; k < meta.entries_count && r + 1 < rec_count; ++k) {
                ++r;
                consumed[r] = true;
            }

            // 逐条解析索引记录中的条目
            std::vector<IndxEntry> local_entries;
            bool chain_ok = true;
            uint32_t cur = start;
            for (uint32_t k = 0; k < meta.entries_count && chain_ok; ++k) {
                ++cur;
                if (cur >= rec_count) { chain_ok = false; break; }
                uint32_t roff = recordOffset(cur);
                uint32_t rlen = recordLengthSafe(cur);
                if (rlen < 8) { chain_ok = false; break; }
                auto rec = m_file.read_vec(roff, rlen);
                if (rec.size() != rlen) { chain_ok = false; break; }
                const uint8_t* rp = rec.data();
                if (std::memcmp(rp, "INDX", 4) != 0) { chain_ok = false; break; }
                uint32_t n = bufBE32(rp + 24);
                uint32_t idxt = bufBE32(rp + 20);
                if (n == 0 || n > MAX_INDX_ENTRIES || idxt < 4 || uint64_t(idxt) + 4 + uint64_t(n) * 2 > rlen) {
                    chain_ok = false; break;
                }
                if (std::memcmp(rp + idxt, "IDXT", 4) != 0) { chain_ok = false; break; }
                for (uint32_t e = 0; e < n; ++e) {
                    uint32_t eoff = bufBE16(rp + idxt + 4 + e * 2);
                    uint32_t eend = (e + 1 < n) ? bufBE16(rp + idxt + 4 + (e + 1) * 2) : rlen;
                    if (eoff >= rlen || eend > rlen || eend <= eoff) continue;
                    IndxEntry entry;
                    if (parseEntry(rec.data() + eoff, eend - eoff, meta, entry)) {
                        local_entries.push_back(entry);
                    }
                    if (local_entries.size() > MAX_INDX_ENTRIES) { chain_ok = false; break; }
                }
            }
            if (!chain_ok || local_entries.empty()) return false;

            // CNCX 字符串记录（紧随索引链之后；kindlegen 文件可能无 CNCX 魔数，
            // 靠结构解析验证，无效内容自然解析为空）
            std::vector<uint8_t> local_cncx;
            for (uint32_t c = 0; c < meta.cncx_count && r + 1 < rec_count; ++c) {
                ++r;
                consumed[r] = true;
                uint32_t coff = recordOffset(r);
                uint32_t clen = recordLengthSafe(r);
                if (clen > 0 && clen <= 4 * 1024 * 1024) {
                    auto rec = m_file.read_vec(coff, clen);
                    if (rec.size() == clen)
                        local_cncx.insert(local_cncx.end(), rec.begin(), rec.end());
                }
            }

            entries = std::move(local_entries);
            cncx_data = std::move(local_cncx);
            cncx_encoding = (meta.encoding == 65001) ? 65001 : 1252;
            if (mobi_dbg_enabled())
                std::fprintf(stderr, "[INDX] chosen start=%u chain_recs=%u total=%u entries=%zu\n",
                             start, meta.entries_count, meta.total, entries.size());
            return true;
        };

        const auto t_parse0 = std::chrono::steady_clock::now();
        bool found = false;
        for (uint32_t start : header_candidates) {
            if (try_candidate(start)) { found = true; break; }
        }

        uint32_t scanned = 0;
        if (!found) {
            uint32_t scan_start = m_mobi_header.first_non_book_index;
            const bool bad_start = (scan_start == 0 || scan_start == 0xFFFFFFFF ||
                                    scan_start >= rec_count);
            // PalmDoc 文本记录数是 1 基记录号；其后才是非文本（索引）区。
            // 有些书 first_non_book 指向 1（首个文本记录），取两者较大值可跳过
            // 整段文本探测（理想国 249 章：1075 → 825 次探测）。
            const uint32_t after_text = uint32_t(m_palm_doc_header.record_count) + 1;
            if (!bad_start && after_text < rec_count && after_text > scan_start)
                scan_start = after_text;
            else if (bad_start)
                scan_start = (after_text < rec_count) ? after_text
                                                      : m_mobi_header.orthographic_index;
            if (scan_start > 0 && scan_start < rec_count) {
                // 逐条读 4 字节魔数并在命中时立即尝试解析：一旦找到 NCX 就停止
                // 扫描（避免为纯 MOBI7 扫完上千条图像/文本记录）。>1MB 的记录
                // 承载不了 INDX（实测索引记录均 < 64KB），直接跳过。
                for (uint32_t i = scan_start; i < rec_count; ++i) {
                    if (recordLengthSafe(i) > (1u << 20)) continue;
                    ++scanned;
                    if (readStr(recordOffset(i), 4) == "INDX" && try_candidate(i)) {
                        found = true;
                        break;
                    }
                }
            }
        }
        if (mobi_dbg_enabled())
            std::fprintf(stderr, "[INDX] header_candidates=%zu scanned=%u found=%d scan_ms=%.1f\n",
                         header_candidates.size(), scanned, found ? 1 : 0,
                         std::chrono::duration<double, std::milli>(
                             std::chrono::steady_clock::now() - t_parse0).count());

        if (mobi_dbg_enabled())
            std::fprintf(stderr, "[INDX] parse_ms=%.1f entries=%zu\n",
                std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - t_parse0).count(), entries.size());

        if (!found || entries.empty()) return false;
        return true;
    }

    void MobiBook::buildTocFromIndx() {
        if (!m_has_mobi_header) return;
        std::vector<IndxEntry> entries;
        std::vector<uint8_t> cncx_data;
        uint32_t cncx_encoding = 1252;
        if (collectIndxEntries(entries, cncx_data, cncx_encoding))
            buildTocFromParsedIndx(entries, cncx_data, cncx_encoding);
    }

    // CNCX 字符串表：记录为 (cword 长度 + 字符串) 顺序序列，
    // 条目中的 cncx 值 = 长度字段的字节偏移（实测 kindlegen2 文件）
    std::map<uint32_t, std::string> MobiBook::parseCncxStrings(const std::vector<uint8_t>& cncx_data,
                                                               uint32_t encoding) const {
        std::map<uint32_t, std::string> out;
        if (cncx_data.empty()) return out;
        const uint32_t size = static_cast<uint32_t>(cncx_data.size());
        const uint8_t* p = cncx_data.data();
        uint32_t pos = 0;
        uint32_t count = 0;
        while (pos < size && count < MAX_INDX_ENTRIES) {
            const uint32_t key = pos;
            uint32_t at = pos;
            uint32_t len = 0;
            if (!readVarIntFwd(p, size, at, len)) break;
            if (len > 4096 || uint64_t(at) + len > size) break;
            std::string s;
            if (len > 0) {
                if (encoding == 65001) {
                    s = sanitizeUtf8(std::string(reinterpret_cast<const char*>(p + at), len));
                } else {
                    s = cp1252ToUtf8(p + at, len);
                }
            }
            out[key] = std::move(s);
            pos = at + len;
            ++count;
        }
        return out;
    }

    void MobiBook::buildTocFromParsedIndx(const std::vector<IndxEntry>& entries,
                                          const std::vector<uint8_t>& cncx_data, uint32_t cncx_encoding) {
        // filepos → 章节号（m_text_offsets 为各章节起点）
        auto chapterByPos = [&](uint32_t filepos) -> int {
            if (m_text_offsets.size() < 2) return 0;
            size_t lo = 0, hi = m_text_offsets.size() - 1;
            while (lo + 1 < hi) {
                size_t mid = (lo + hi) / 2;
                if (m_text_offsets[mid] <= filepos) lo = mid; else hi = mid;
            }
            return static_cast<int>(lo);
        };

        // 从 CNCX 中取字符串（条目 cncx 值为键，查表）
        const std::map<uint32_t, std::string> cncx_map = parseCncxStrings(cncx_data, cncx_encoding);
        if (mobi_dbg_enabled())
            std::fprintf(stderr, "[INDX] cncx_bytes=%zu strings=%zu entries=%zu\n",
                         cncx_data.size(), cncx_map.size(), entries.size());
        auto cncxString = [&](uint32_t offset) -> std::string {
            auto it = cncx_map.find(offset);
            if (it == cncx_map.end()) return {};
            // 过滤 skeleton/fragment 索引的选择器标签（如 "P-//*[@aid='0']"）
            if (it->second.find("aid=") != std::string::npos ||
                it->second.find("//") != std::string::npos)
                return {};
            return it->second;
        };

        std::vector<OCFNavPoint> toc;
        std::vector<int> toc_chaps;          // 与 toc 对齐：目标章索引
        std::vector<uint32_t> toc_pos;       // 与 toc 对齐：INDX filepos
        std::vector<int32_t> toc_rows;       // 与 toc 对齐：KF8 fragment 行号
        std::vector<uint32_t> toc_offs;      // 与 toc 对齐：KF8 行内偏移
        std::vector<bool> labeled(m_chapters.size(), false);
        size_t dbg_i = 0;
        auto add_nav = [&](const IndxEntry& e, int depth) -> bool {
            if (e.filepos == 0xFFFFFFFF || e.cncx == 0xFFFFFFFF) return false;
            std::string label = cncxString(e.cncx);
            if (mobi_dbg_enabled() && dbg_i++ < 120)
                std::fprintf(stderr, "[TOC] e#%zu L%u fp=%u par=%d c1=%d cn=%d label='%s'\n",
                             dbg_i, e.level, e.filepos, e.parent, e.child1, e.childn,
                             label.c_str());
            if (label.empty()) return false;
            label = bookutil::normalize_toc_label(decodeEntityRefs(label));
            if (label.empty()) return false;
            int chap = chapterByPos(e.filepos);
            if (chap < 0 || chap >= static_cast<int>(m_chapters.size())) return false;

            OCFNavPoint nav;
            nav.label = label;
            nav.href = "content_" + std::to_string(chap) + ".html";
            nav.order = depth;
            toc.push_back(std::move(nav));
            toc_chaps.push_back(chap);
            toc_pos.push_back(e.filepos);
            toc_rows.push_back(e.nav_row);
            toc_offs.push_back(e.nav_off);
            if (!labeled[chap]) {
                labeled[chap] = true;
                m_chapter_labels[chap] = label;
            }
            return true;
        };

        // kindlegen 的 NCX INDX 条目按层级分组存放（先全部 L0，再全部 L1…），
        // 不是阅读序；tag21/22/23 给出 0 基的 parent/child1/childn 下标。
        // 有父子链时按链前序遍历（与 KindleUnpack 一致，回退 NoC），
        // 无链时退化为按 filepos 稳定排序（TOC 前序 ≈ 位置升序）。
        const size_t n = entries.size();
        bool has_chain = false;
        for (const auto& e : entries) {
            if (e.parent >= 0 || e.child1 >= 0) { has_chain = true; break; }
        }
        if (has_chain) {
            std::vector<char> visited(n, 0);
            std::function<void(size_t, int)> walk = [&](size_t idx, int depth) {
                if (idx >= n || visited[idx] || depth > 63) return;
                visited[idx] = 1;
                const IndxEntry& e = entries[idx];
                const bool emitted = add_nav(e, depth);
                const int child_depth = emitted ? depth + 1 : depth;
                if (e.child1 >= 0 && e.childn >= e.child1) {
                    const size_t c1 = static_cast<size_t>(e.child1);
                    const size_t cn = std::min<size_t>(static_cast<size_t>(e.childn), n - 1);
                    for (size_t c = c1; c <= cn; ++c)
                        walk(c, child_depth);
                }
            };
            for (size_t i = 0; i < n; ++i) {
                if (entries[i].parent < 0 || static_cast<size_t>(entries[i].parent) >= n)
                    walk(i, 0);
            }
            // 链条异常（范围越界/成环）漏掉的条目兜底，避免目录缺项。
            for (size_t i = 0; i < n; ++i) {
                if (visited[i]) continue;
                add_nav(entries[i], std::max(0, static_cast<int>(entries[i].level)));
            }
        } else {
            std::vector<const IndxEntry*> ordered;
            ordered.reserve(entries.size());
            for (const auto& e : entries) {
                if (e.filepos == 0xFFFFFFFF || e.cncx == 0xFFFFFFFF) continue;
                ordered.push_back(&e);
            }
            std::stable_sort(ordered.begin(), ordered.end(),
                             [](const IndxEntry* a, const IndxEntry* b) {
                                 return a->filepos < b->filepos;
                             });
            for (const IndxEntry* pe : ordered)
                add_nav(*pe, static_cast<int>(pe->level));
        }
        // 同章多个目录项（扉页/版权页/卷首等）：INDX filepos 坐标与正文
        // id="fileposNNNN" 锚点编号存在整体偏移，不能直接把 filepos 拼成片段。
        // 这里读取该章 HTML 的真实锚点序列，按目录项在章内的先后顺序对齐。
        {
            std::map<int, std::vector<size_t>> by_chap;
            for (size_t i = 0; i < toc_chaps.size() && i < toc.size(); ++i)
                by_chap[toc_chaps[i]].push_back(i);
            for (auto& [chap, idxs] : by_chap) {
                if (idxs.empty() || chap < 0 || chap >= static_cast<int>(m_chapters.size()))
                    continue;
                std::vector<uint8_t> bin = buildChapterDoc(static_cast<size_t>(chap));
                if (bin.empty()) continue;
                const std::string html(bin.begin(), bin.end());
                std::vector<std::string> anchors;
                for (const char* pat : { "id=\"filepos", "id='filepos" }) {
                    const size_t plen = std::strlen(pat);
                    size_t p = 0;
                    while ((p = html.find(pat, p)) != std::string::npos) {
                        const size_t d0 = p + plen;
                        size_t d1 = d0;
                        while (d1 < html.size() && std::isdigit(
                                   static_cast<unsigned char>(html[d1])))
                            ++d1;
                        if (d1 > d0) {
                            std::string id = html.substr(d0, d1 - d0);
                            if (std::find(anchors.begin(), anchors.end(), id) == anchors.end())
                                anchors.push_back(std::move(id));
                        }
                        p = d0;
                    }
                }
                if (anchors.empty()) {
                    if (!m_is_kf8) {
                        // MOBI6/7 源 HTML 无 id=filepos 锚点：在记录解码文本的 filepos
                        // 偏移处注入隐藏锚点，目录链接直接使用该 filepos。单条目章
                        // 也必须处理——章边界是记录切分而非逻辑节，条目常落在章节
                        // 中部（如“第六章”在本章 1772 字节处），裸链接会跳到章首。
                        const uint32_t chap_start2 = (static_cast<size_t>(chap) < m_text_offsets.size())
                            ? static_cast<uint32_t>(m_text_offsets[static_cast<size_t>(chap)]) : 0u;
                        auto& inj = m_toc_inject_filepos[chap];
                        for (size_t idx : idxs) {
                            const uint32_t fp = toc_pos[idx];
                            if (fp < chap_start2) continue;
                            if (fp - chap_start2 <= 64u) continue;   // 章首条目：裸链接即可
                            char frag[32];
                            std::snprintf(frag, sizeof(frag), "#filepos%010u", fp);
                            toc[idx].href = "content_" + std::to_string(chap) + ".html" + frag;
                            inj.push_back(fp);
                        }
                        std::sort(inj.begin(), inj.end());
                        inj.erase(std::unique(inj.begin(), inj.end()), inj.end());
                    }
                    // KF8（v8）使用 fid/off 坐标系，源 HTML 无 filepos 锚点：
                    // 保留裸章链接（章首），不做不可靠的标题猜测。
                    continue;
                }
                if (idxs.size() <= 1) continue;   // 有真实锚点时单条目录 = 章首，无需片段
                std::sort(idxs.begin(), idxs.end(), [&](size_t a, size_t b) {
                    return toc_pos[a] < toc_pos[b];
                });
                // 章首附近的目录项保持裸章链接（章节本身就从该处开始）。
                size_t first = 0;
                const uint32_t chap_start = (static_cast<size_t>(chap) < m_text_offsets.size())
                    ? static_cast<uint32_t>(m_text_offsets[static_cast<size_t>(chap)]) : 0u;
                while (first < idxs.size() && toc_pos[idxs[first]] <= chap_start + 64u)
                    ++first;
                const size_t k = idxs.size() - first;
                const size_t m = anchors.size();
                // 目录项多于锚点数时，多出的前导项（如“目录”自身）保持章首链接；
                // 其余条目与真实锚点按文档顺序一一对应（取前 min(k,m) 个）。
                const size_t drop = (k > m) ? (k - m) : 0;
                const size_t mapk = std::min(k - drop, m);
                for (size_t j = 0; j < mapk; ++j) {
                    OCFNavPoint& nav = toc[idxs[first + drop + j]];
                    nav.href = "content_" + std::to_string(chap) + ".html#filepos" + anchors[j];
                }
            }
        }
        // KF8：其余条目按 TAGX6 的 [fragment 行, 行内偏移] 定位并注入隐藏锚点。
        // KF8 的 INDX filepos 与正文锚点不同源（fid/off 坐标系），已有真实锚点的
        // 条目跳过；章首条目保持裸链接。
        if (m_is_kf8 && m_kf8_parts_ready) {
            std::map<int, std::vector<std::pair<uint64_t, uint32_t>>> inj;
            for (size_t i = 0; i < toc.size() && i < toc_pos.size(); ++i) {
                if (toc[i].href.find('#') != std::string::npos) continue;
                int chap = toc_chaps[i];
                if (chap < 0 || chap >= static_cast<int>(m_chapters.size())) continue;
                const uint32_t p = toc_pos[i];
                uint64_t local = 0;
                bool ok = false;
                const int32_t row = (i < toc_rows.size()) ? toc_rows[i] : -1;
                const uint32_t off = (i < toc_offs.size()) ? toc_offs[i] : 0xFFFFFFFFu;
                if (row >= 0) {
                    const int rp = kf8PartOfFrag(static_cast<uint32_t>(row));
                    if (rp >= 0 && rp < static_cast<int>(m_kf8_part_to_chapter.size())) {
                        // part 下标必须换成章节下标：空骨架被跳过时两者并不相等。
                        const int ci = m_kf8_part_to_chapter[rp];
                        if (ci >= 0 && ci < static_cast<int>(m_chapters.size())) {
                            if (chap != ci) { chap = ci; toc_chaps[i] = ci; }
                            ok = kf8FragLocal(static_cast<uint32_t>(rp),
                                              static_cast<uint32_t>(row),
                                              (off == 0xFFFFFFFFu) ? 0u : off, local);
                        }
                    }
                }
                if (!ok) {
                    const uint32_t part = m_chapters[chap].kf8_part;
                    if (part != 0xFFFFFFFF)
                        ok = kf8LocalFromPos(part, p, local);
                }
                if (!ok) continue;
                const uint64_t cstart =
                    (static_cast<size_t>(chap) < m_text_offsets.size())
                    ? m_text_offsets[static_cast<size_t>(chap)] : 0ull;
                if (p <= cstart + 64) continue;      // 章首条目：裸链接即可
                char frag[32];
                std::snprintf(frag, sizeof(frag), "#kf8pos%010u", p);
                toc[i].href = "content_" + std::to_string(chap) + ".html" + frag;
                inj[chap].emplace_back(local, p);
            }
            for (auto& kv : inj) {
                auto& v = kv.second;
                std::sort(v.begin(), v.end(),
                          [](const std::pair<uint64_t, uint32_t>& a,
                             const std::pair<uint64_t, uint32_t>& b) {
                              if (a.first != b.first) return a.first < b.first;
                              return a.second < b.second;
                          });
                v.erase(std::unique(v.begin(), v.end(),
                                    [](const std::pair<uint64_t, uint32_t>& a,
                                       const std::pair<uint64_t, uint32_t>& b) {
                                        return a.second == b.second;
                                    }),
                        v.end());
            }
            if (!inj.empty())
                m_toc_inject_kf8pos = std::move(inj);
        }
        if (!m_toc_inject_filepos.empty() || !m_toc_inject_kf8pos.empty())
            ++m_cache_epoch;   // 丢弃无锚点版本，首次打开按注入表重建
        if (!toc.empty()) {
            m_ocf_package.toc = std::move(toc);
            // B3：锚点片段最终化后统一归一化 spine/fragment。
            booktoc::resolve_targets(m_ocf_package.toc, m_ocf_package.spine);
        }
    }

    // ==================== OCF 包 ====================

    std::string MobiBook::getExthRecord(ExthRecordType type) {
        auto it = m_exth_records.find(type);
        if (it != m_exth_records.end()) {
            // 去除尾部空字符
            std::string v = it->second;
            while (!v.empty() && v.back() == '\0') v.pop_back();
            return v;
        }
        return "";
    }

    uint32_t MobiBook::getExthRecordU32(ExthRecordType type) {
        auto it = m_exth_records.find(type);
        if (it == m_exth_records.end() || it->second.size() < 4) return 0;
        const uint8_t* p = reinterpret_cast<const uint8_t*>(it->second.data());
        return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
    }

    std::string MobiBook::get_title() {
        std::string t = getExthRecord(EXTH_UPDATED_TITLE);
        if (!t.empty()) return t;
        t = getFullName();
        if (!t.empty()) return t;
        // 回退到 PDB 数据库名
        std::string name(m_pdb_header.name, 32);
        size_t nul = name.find('\0');
        if (nul != std::string::npos) name = name.substr(0, nul);
        return name;
    }

    BookFormatInfo MobiBook::format_info() const {
        std::lock_guard<std::recursive_mutex> lk(mtx_);
        // 未成功 load：返回完全空的信息，不暴露默认/哨兵解析字段。
        if (!is_loaded_) return {};
        BookFormatInfo info;
        info.format_name = "MOBI";
        if (m_has_mobi_header) {
            info.format_version = "v" + std::to_string(m_mobi_header.file_version);
        }
        // 能力判定全部取自已解析字段（m_* / m_ocf_package），不重开文件。
        info.features.push_back(bookfmt::kTextLayer);
        info.features.push_back(bookfmt::kReflow);
        if (!m_ocf_package.meta.empty()) info.features.push_back(bookfmt::kMetadata);
        if (!m_ocf_package.toc.empty()) {
            info.features.push_back(bookfmt::kOutline);
            bool deep = false;
            for (const auto& n : m_ocf_package.toc) if (n.order > 0) { deep = true; break; }
            if (deep) info.features.push_back(bookfmt::kTocHierarchy);
        }
        if (m_has_mobi_header && m_exth_records.count(EXTH_COVER_OFFSET))
            info.features.push_back(bookfmt::kCover);
        // 加密权威标志是 PalmDOC encryption_type；MOBI 头 drm_offset/drm_count
        // 无 DRM 时常为 0xFFFFFFFF 哨兵值，不可直接当布尔判断（避免误报）。
        if (m_palm_doc_header.encryption_type != 0)
            info.features.push_back(bookfmt::kEncryption);
        for (const auto& m : m_ocf_package.manifest) {
            if (((m.href).size() >= 4 && (m.href).compare((m.href).size() - 4, 4, ".css") == 0)) { info.features.push_back(bookfmt::kCss); break; }
        }
        for (const auto& m : m_ocf_package.manifest) {
            if (((m.href).size() >= 4 && (m.href).compare((m.href).size() - 4, 4, ".ttf") == 0) || ((m.href).size() >= 4 && (m.href).compare((m.href).size() - 4, 4, ".otf") == 0) ||
                ((m.href).size() >= 4 && (m.href).compare((m.href).size() - 4, 4, ".ttc") == 0) || ((m.href).size() >= 5 && (m.href).compare((m.href).size() - 5, 5, ".woff") == 0) ||
                ((m.href).size() >= 6 && (m.href).compare((m.href).size() - 6, 6, ".woff2") == 0)) {
                info.features.push_back(bookfmt::kFont); break;
            }
        }
        // 原始解析数据（EXTH 类型编号按 mobi::ExthRecordType 定义）
        info.raw_info["mobi_file_version"] = std::to_string(m_mobi_header.file_version);
        info.raw_info["mobi_type"] = std::to_string(m_mobi_header.mobi_type);
        info.raw_info["compression"] = std::to_string(m_palm_doc_header.compression);
        info.raw_info["encryption_type"] = std::to_string(m_palm_doc_header.encryption_type);
        info.raw_info["text_encoding"] = std::to_string(m_mobi_header.text_encoding);
        info.raw_info["encoding"] = m_has_mobi_header
            ? getEncodingName(m_mobi_header.text_encoding) : "CP1252";
        info.raw_info["exth_record_count"] = std::to_string(m_exth_records.size());
        info.raw_info["kf8"] = m_is_kf8 ? "1" : "0";
        info.raw_info["palm_doc"] = m_has_mobi_header ? "0" : "1";
        auto ev = m_exth_records.find(EXTH_VERSION_NUMBER);
        if (ev != m_exth_records.end()) info.raw_info["exth_114_version_number"] = ev->second;
        auto pd = m_exth_records.find(EXTH_PUBLISHING_DATE);
        if (pd != m_exth_records.end()) info.raw_info["exth_106_publishing_date"] = pd->second;
        return info;
    }

    void MobiBook::setupOCFPackage() {
        m_ocf_package = OCFPackage();
        m_ocf_package.rootfile = book_path_;
        m_ocf_package.opf_dir = current_dir_;
        m_ocf_package.version = m_has_mobi_header
            ? (m_is_kf8 ? std::string("KF8")
                        : std::to_string(m_mobi_header.file_version))
            : "PalmDOC";

        m_ocf_package.meta["title"] = get_title();
        m_ocf_package.meta["author"] = getExthRecord(EXTH_AUTHOR);
        m_ocf_package.meta["publisher"] = getExthRecord(EXTH_PUBLISHER);
        m_ocf_package.meta["isbn"] = getExthRecord(EXTH_ISBN);
        m_ocf_package.meta["version"] = m_ocf_package.version;        m_ocf_package.meta["encoding"] = m_has_mobi_header
            ? getEncodingName(m_mobi_header.text_encoding) : "CP1252";
        m_ocf_package.meta["description"] = getExthRecord(EXTH_DESCRIPTION);
        m_ocf_package.meta["language"] = getExthRecord(EXTH_LANGUAGE);

        m_chapter_labels.assign(m_chapters.size(), "");

        for (size_t i = 0; i < m_chapters.size(); ++i) {
            std::string id = "content_" + std::to_string(i);
            std::string href = id + ".html";

            OCFItem item;
            item.id = id;
            item.href = href;
            item.media_type = "application/xhtml+xml";
            m_ocf_package.manifest.push_back(item);

            OCFRef ref;
            ref.idref = id;
            ref.href = href;
            ref.linear = "yes";
            m_ocf_package.spine.push_back(ref);

            std::string label = "Chapter " + std::to_string(i + 1);
            m_chapter_labels[i] = label;

            OCFNavPoint nav;
            nav.label = label;
            nav.href = href;
            nav.order = 0;
            m_ocf_package.toc.push_back(nav);
        }
        // B3：无 INDX 目录时的逐章兜底目录同样解析期归一化。
        booktoc::resolve_targets(m_ocf_package.toc, m_ocf_package.spine);

        for (size_t i = 0; i < m_res_records.size(); ++i) {
            OCFItem item;
            item.id = "image_" + std::to_string(i);
            item.href = m_image_names[i];
            item.media_type = m_res_records[i].mime.empty() ? "image/jpeg" : m_res_records[i].mime;
            m_ocf_package.manifest.push_back(item);
        }

        // KF8 flow 资源（书内 CSS / 内嵌字体 / SVG）列入 manifest，对齐 EPUB 清单通道。
        // mobi8：资源来自 FDST 流片（[0]=正文），编号与 kindle:flow:N 一致。
        if (m_kf8_flows.size() > 1) {
            for (size_t j = 1; j < m_kf8_flows.size(); ++j) {
                const Kf8Flow& fl = m_kf8_flows[j];
                if (fl.data.empty()) continue;
                OCFItem item;
                item.id = "flow_" + std::to_string(j);
                item.href = "flow_" + std::to_string(j) + fl.ext;
                item.media_type = fl.mime.empty() ? "text/css" : fl.mime;
                m_ocf_package.manifest.push_back(item);
            }
        }
        for (size_t i = 0; i < m_flow_records.size(); ++i) {
            OCFItem item;
            item.id = "flow_" + std::to_string(i);
            item.href = "flow_" + std::to_string(i + 1) + m_flow_records[i].ext;
            item.media_type = m_flow_records[i].mime.empty() ? "text/css" : m_flow_records[i].mime;
            m_ocf_package.manifest.push_back(item);
        }

        m_ocf_package.toc_path = "toc.ncx";
    }

    // ==================== Book 接口 ====================

    // F3 封面提取：EXTH 201 封面 recindex（1 基，相对 first_image_index）。
    // 经 m_image_hrefs 映射取资源名——extractImages 会跳过字体/flow 等非图像记录，
    // m_res_records 下标与 recindex 存在间隙，不能直接 N-1 寻址。
    // 缺 EXTH 201 时兜底取首个图像资源（MOBI7 常见做法）。
    std::vector<uint8_t> MobiBook::get_cover() {
        std::lock_guard<std::recursive_mutex> lk(mtx_);
        const uint32_t cover_rec = getExthRecordU32(EXTH_COVER_OFFSET);
        if (cover_rec > 0) {
            auto it = m_image_hrefs.find(cover_rec);
            if (it != m_image_hrefs.end() && it->second.compare(0, 6, "image_") == 0)
                return get_binary("", it->second);
        }
        if (!m_res_records.empty())
            return get_binary("", "image_0" + m_res_records.front().ext);
        return {};
    }

    std::vector<uint8_t> MobiBook::get_binary(std::string base_url, std::string url) {
        std::lock_guard<std::recursive_mutex> lk(mtx_);
        (void)base_url;
        // 去除查询参数与片段
        size_t q = url.find('?');
        if (q != std::string::npos) url = url.substr(0, q);
        size_t f = url.find('#');
        if (f != std::string::npos) url = url.substr(0, f);

        auto parseIndex = [](const std::string& s, size_t prefix_len) -> long long {
            std::string num = s.substr(prefix_len);
            size_t dot = num.find('.');
            if (dot != std::string::npos) num = num.substr(0, dot);
            if (num.empty() || num.size() > 9) return -1;
            long long v = 0;
            for (char c : num) {
                if (c < '0' || c > '9') return -1;
                v = v * 10 + (c - '0');
            }
            return v;
        };

        if (url.compare(0, 8, "content_") == 0) {
            long long idx = parseIndex(url, 8);
            if (idx >= 0 && idx < static_cast<long long>(m_chapters.size())) {
                return buildChapterDoc(static_cast<size_t>(idx));
            }
        }
        else if (url.compare(0, 6, "image_") == 0) {
            long long idx = parseIndex(url, 6);
            if (idx >= 0 && idx < static_cast<long long>(m_res_records.size())) {
                const ResRec& r = m_res_records[static_cast<size_t>(idx)];
                if (r.len > 0 && m_file.range_ok(r.off, r.len)) {
                    return m_file.read_vec(r.off, r.len);
                }
            }
        }
        else if (url.compare(0, 5, "flow_") == 0) {
            // KF8 flow 资源（CSS/内嵌字体/SVG 等）：先按 enumerate 出的 flow 序号定位
            //（与 manifest 清单同序）；enumeration 未覆盖时再用正文尾记录基址兜底。
            long long idx = parseIndex(url, 5);
            // mobi8：kindle:flow:N 的 N 即 FDST 流片号（KindleUnpack flowinfo 同序）。
            if (idx >= 1 && static_cast<size_t>(idx) < m_kf8_flows.size() &&
                !m_kf8_flows[static_cast<size_t>(idx)].data.empty()) {
                return m_kf8_flows[static_cast<size_t>(idx)].data;
            }
            const uint32_t rec_count = static_cast<uint32_t>(m_record_info_list.size());
            uint32_t rec = 0;
            bool have_rec = false;
            if (idx >= 1) {
                const size_t ord = static_cast<size_t>(idx) - 1;
                if (ord < m_flow_records.size()) {
                    const ResRec& r = m_flow_records[ord];
                    // 跨记录 CSS 区间（或首记录内部切片）：逐记录解压拼接后切片返回；
                    // 单记录且 decomp_begin==0 保留下方原始读 + 魔数防护快路径。
                    if (r.rec_last > r.rec_index || r.decomp_begin > 0) {
                        return readFlowResource(r);
                    }
                    rec = r.rec_index;
                    have_rec = true;
                } else {
                    const uint32_t first_img = m_mobi_header.first_image_index;
                    const bool img_valid = (first_img != 0 && first_img != 0xFFFFFFFF && first_img < rec_count);
                    uint32_t base = 0;
                    const uint32_t last_content = static_cast<uint32_t>(m_mobi_header.last_content_record);
                    if (last_content > 0 && last_content + 1 < rec_count &&
                        (!img_valid || last_content + 1 < first_img)) {
                        base = last_content + 1;
                    } else if (img_valid) {
                        base = first_img;
                    }
                    if (base != 0) {
                        const uint64_t candidate = static_cast<uint64_t>(base) + static_cast<uint64_t>(idx) - 1;
                        const uint64_t limit = img_valid ? static_cast<uint64_t>(first_img)
                                                         : static_cast<uint64_t>(rec_count);
                        if (candidate < limit && candidate < rec_count) {
                            rec = static_cast<uint32_t>(candidate);
                            have_rec = true;
                        }
                    }
                }
            }
            if (have_rec) {
                const uint32_t off = recordOffset(rec);
                const uint32_t len = recordLengthSafe(rec);
                if (len > 0 && m_file.range_ok(off, len)) {
                    std::vector<uint8_t> data = m_file.read_vec(off, len);
                    // flow 不应是图像/音频；命中图像魔数说明基址判断失效，返回空
                    if (data.size() >= 4 &&
                        ((data[0] == 0xFF && data[1] == 0xD8) ||                 // JPEG
                         (data[0] == 0x89 && data[1] == 'P' && data[2] == 'N') || // PNG
                         (data[0] == 'G' && data[1] == 'I' && data[2] == 'F') ||  // GIF
                         (data[0] == 'B' && data[1] == 'M'))) {                  // BMP
                        return {};
                    }
                    // 内嵌字体（sfnt/woff）在 mobi 中恒为原始字节，不参与 PalmDOC/HUFF 解压；
                    // 其余 flow 资源（CSS/SVG/JS）与正文记录同压缩口径，先解压，
                    // 解压失败或为空再回退原始字节（未压缩 flow 记录兜底）。
                    const bool looks_font = data.size() >= 4 &&
                        ((data[0] == 'O' && data[1] == 'T' && data[2] == 'T' && data[3] == 'O') ||
                         (data[0] == 'w' && data[1] == 'O' && data[2] == 'F') ||
                         (data[0] == 0 && data[1] == 1 && data[2] == 0 && data[3] == 0) ||
                         (data[0] == 't' && data[1] == 't' && data[2] == 'c' && data[3] == 'f'));
                    if (!looks_font) {
                        std::vector<uint8_t> decomp;
                        if (decompressRecord(rec, decomp) && !decomp.empty()) {
                            return decomp;
                        }
                    }
                    return data;
                }
            }
        }
        return {};
    }

    std::string MobiBook::get_string(const std::string& path) {
        std::lock_guard<std::recursive_mutex> lk(mtx_);
        auto binary = get_binary("", path);
        if (!binary.empty()) {
            return std::string(reinterpret_cast<char*>(binary.data()), binary.size());
        }
        return "";
    }

    // D4 诊断：逐记录分类摘要，供测试/取证核对 record/flow 边界。
    std::string MobiBook::debug_record_summary() {
        std::lock_guard<std::recursive_mutex> lk(mtx_);
        std::ostringstream out;
        const uint32_t rec_count = static_cast<uint32_t>(m_record_info_list.size());
        static const char* kStructMagic[] = {
            "INDX", "FLIS", "FCIS", "TAGX", "CNCX", "HUFF", "CDIC",
            "FDST", "RESC", "SRCS", "CMET", "AUDI", "VIDE"
        };
        out << "DBG rec_count=" << rec_count
            << " palm_records=" << m_palm_doc_header.record_count
            << " first_content=" << m_mobi_header.first_content_record
            << " last_content=" << m_mobi_header.last_content_record
            << " first_img=" << m_mobi_header.first_image_index
            << " nonbook=" << m_mobi_header.first_non_book_index
            << " kf8_boundary=" << m_kf8_boundary << "\n";
        // 取证：MOBI_DUMPREC="140,141,..." 时把指定记录解压全文落盘，
        // 定位 HTML 流结束 / CSS 流起点的精确字节边界。
        if (const char* dr = std::getenv("MOBI_DUMPREC"); dr && dr[0]) {
            std::string spec(dr);
            size_t sp = 0;
            while (sp < spec.size()) {
                size_t comma = spec.find(',', sp);
                if (comma == std::string::npos) comma = spec.size();
                uint32_t ri = static_cast<uint32_t>(std::strtoul(spec.c_str() + sp, nullptr, 10));
                sp = comma + 1;
                if (ri >= rec_count) continue;
                std::vector<uint8_t> dc;
                if (!decompressRecord(ri, dc) || dc.empty()) continue;
                char fn[64];
                std::snprintf(fn, sizeof(fn), "mobi-rec%u.txt", ri);
                std::ofstream rf(fn, std::ios::binary);
                rf.write(reinterpret_cast<const char*>(dc.data()),
                         static_cast<std::streamsize>(dc.size()));
            }
        }
        for (uint32_t i = 1; i < rec_count; ++i) {
            const uint32_t off = recordOffset(i);
            const uint32_t len = recordLengthSafe(i);
            if (len == 0) continue;
            auto head = m_file.read_vec(off, std::min<uint32_t>(len, 8));
            const std::string magic = readStr(off, 4);
            std::string ext, mime;
            std::string kind;
            if (detectImageType(head.data(), head.size(), ext, mime)) kind = "img";
            else {
                bool structural = false;
                for (const char* s : kStructMagic) if (magic == s) { structural = true; break; }
                if (structural) kind = "struct";
                else {
                    std::vector<uint8_t> decomp;
                    std::string dh;
                    bool has_html_end = false, has_flow_ref = false;
                    if (decompressRecord(i, decomp) && !decomp.empty()) {
                        dh.assign(reinterpret_cast<const char*>(decomp.data()),
                                  std::min<size_t>(decomp.size(), 3000));
                        std::string low = dh;
                        for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                        has_html_end = low.find("</html>") != std::string::npos;
                        has_flow_ref = low.find("kindle:flow") != std::string::npos;
                        bool css = low.find("{") != std::string::npos ||
                                   low.find("@font-face") != std::string::npos ||
                                   low.find("color:") != std::string::npos ||
                                   low.find("font-family") != std::string::npos ||
                                   low.find("font-size") != std::string::npos;
                        bool text = low.find("<html") != std::string::npos ||
                                    low.find("<body") != std::string::npos ||
                                    low.find("<head") != std::string::npos ||
                                    low.find("<p") != std::string::npos ||
                                    low.find("<a ") != std::string::npos ||
                                    low.find("<font") != std::string::npos ||
                                    low.find("filepos=") != std::string::npos ||
                                    low.find("</a>") != std::string::npos;
                        kind = css ? "flow-css" : (text ? "text" : "flow-other");
                        if (kind == "text") dh.resize(std::min<size_t>(dh.size(), 160));
                    } else {
                        kind = "raw";
                    }
                    std::string esc;
                    for (unsigned char c : dh) {
                        if (c >= 32 && c <= 126) esc += static_cast<char>(c);
                        else if (c == 9) esc += "\\t";
                        else if (c == 10) esc += "\\n";
                        else if (c == 13) esc += "\\r";
                        else { char buf[8]; std::snprintf(buf, sizeof(buf), "\\x%02X", c); esc += buf; }
                    }
                    dh.swap(esc);
                    // 尾部 150 字节 + 关键标记：定位 HTML 流结束 / CSS 流起点
                    std::string tail_src = dh.size() > 600
                        ? dh.substr(dh.size() - 400) : std::string();
                    // magic 为原始压缩字节（可含 NUL），必须转义后再进
                    // printf("%s")，否则首个 \0 会截断整份摘要输出。
                    std::string mesc;
                    for (unsigned char c : magic) {
                        if (c >= 32 && c <= 126) mesc += static_cast<char>(c);
                        else { char buf[8]; std::snprintf(buf, sizeof(buf), "\\x%02X", c); mesc += buf; }
                    }
                    out << "rec=" << i << " raw=" << len << " magic=" << mesc
                        << " kind=" << kind << " head=" << dh;
                    if (has_html_end) out << " [HAS</html>]";
                    if (has_flow_ref) out << " [HAS kindle:flow]";
                    if (!tail_src.empty() && (has_html_end || kind == "flow-css"))
                        out << " tail=" << tail_src;
                    out << "\n";
                    continue;
                }
            }
            {
                std::string mesc;
                for (unsigned char c : magic) {
                    if (c >= 32 && c <= 126) mesc += static_cast<char>(c);
                    else { char buf[8]; std::snprintf(buf, sizeof(buf), "\\x%02X", c); mesc += buf; }
                }
                out << "rec=" << i << " raw=" << len << " magic=" << mesc << " kind=" << kind << "\n";
            }
        }
        // flow 资源区间摘要：取证核对 CSS 合并边界（如 FLOW n=1 [141..145] begin=2402 ext=.css）。
        out << "FLOW n=" << m_flow_records.size();
        for (const auto& f : m_flow_records) {
            out << " [" << f.rec_index << ".." << f.rec_last
                << "] begin=" << f.decomp_begin << " ext=" << f.ext;
        }
        out << "\n";
        return out.str();
    }

    std::string MobiBook::get_chapter_name_by_id(int spine_id) {
        if (spine_id >= 0 && spine_id < static_cast<int>(m_chapter_labels.size()) &&
            !m_chapter_labels[spine_id].empty()) {
            return m_chapter_labels[spine_id];
        }
        return "Chapter " + std::to_string(spine_id + 1);
    }

    // 廉价尺寸：KF8 用记录累计偏移差（解压流字节数，精确）；MOBI7 每条正文记录
    // 解压上限为 record_size（4096），按记录数估算，content_cut 章节取裁剪后上限。
    std::vector<uint32_t> MobiBook::get_chapter_text_sizes() {
        std::vector<uint32_t> out(m_chapters.size(), 0);
        const uint32_t rec_size = m_palm_doc_header.record_size
                                      ? m_palm_doc_header.record_size : 4096u;
        for (size_t i = 0; i < m_chapters.size(); ++i) {
            const ChapterRec& ch = m_chapters[i];
            uint64_t est = 0;
            if (ch.stream_end > ch.stream_begin) {
                est = ch.stream_end - ch.stream_begin;
            } else {
                const uint64_t nrec = (ch.rec_last >= ch.rec_first)
                                          ? static_cast<uint64_t>(ch.rec_last - ch.rec_first + 1)
                                          : 1u;
                est = nrec * rec_size;
                if (ch.content_cut != 0xFFFFFFFFu)
                    est = std::min<uint64_t>(est, ch.content_cut);
            }
            out[i] = static_cast<uint32_t>(std::min<uint64_t>(est, 0xFFFFFFFFu));
        }
        return out;
    }

    bool MobiBook::has_font() {
        for (const auto& m : m_ocf_package.manifest) {
            if (((m.href).size() >= 4 && (m.href).compare((m.href).size() - 4, 4, ".ttf") == 0) || ((m.href).size() >= 4 && (m.href).compare((m.href).size() - 4, 4, ".otf") == 0) ||
                ((m.href).size() >= 4 && (m.href).compare((m.href).size() - 4, 4, ".ttc") == 0) || ((m.href).size() >= 5 && (m.href).compare((m.href).size() - 5, 5, ".woff") == 0) ||
                ((m.href).size() >= 6 && (m.href).compare((m.href).size() - 6, 6, ".woff2") == 0)) {
                return true;
            }
        }
        return false;
    }

    bool MobiBook::has_css() {
        for (const auto& m : m_ocf_package.manifest) {
            if (((m.href).size() >= 4 && (m.href).compare((m.href).size() - 4, 4, ".css") == 0)) {
                return true;
            }
        }
        return false;
    }

    void MobiBook::clear() {
        std::lock_guard<std::recursive_mutex> lk(mtx_);
        book_path_.clear();
        current_dir_.clear();

        m_file.close();
        m_file_size_ = 0;
        m_record_info_list.clear();
        m_exth_records.clear();
        m_chapters.clear();
        m_record_cum.clear();
        ++m_cache_epoch;   // 共享缓存按代号失效，不做全表清理
        m_cache_mtime = 0;
        m_load_error.clear();
        m_load_error_kind = LoadErrorKind::None;
        m_res_records.clear();
        m_flow_records.clear();
        m_text_offsets.clear();
        m_fdst_index = 0xFFFFFFFF;
        m_fdst_count = 0;
        m_frag_index = 0xFFFFFFFF;
        m_skel_index = 0xFFFFFFFF;
        m_kf8_flows.clear();
        m_kf8_frags.clear();
        m_kf8_skels.clear();
        m_kf8_part_to_chapter.clear();
        m_kf8_parts_ready = false;
        m_kf8_part_cache.clear();
        m_image_names.clear();
        m_image_hrefs.clear();
        m_chapter_labels.clear();
        m_toc_inject_filepos.clear();
        m_toc_inject_kf8pos.clear();
        m_huffcdic = HuffCdic();

        m_ocf_package = OCFPackage();
        m_pdb_header = PDBHeader{};
        m_mobi_header = MobiHeader{};
        m_palm_doc_header = PalmDocHeader{};
        m_exth_header = ExthHeader{};
        m_full_name.clear();
        m_indx_list.clear();
        m_tagx_list.clear();
        m_flis_record = FlisRecord{};
        m_fcis_record = FcisRecord{};
        m_eof_record = EofRecord{};
        m_srcs_record = SrcsRecord{};

        m_palm_doc_header_offset = 0;
        m_mobi_header_offset = 0;
        m_exth_header_offset = 0;
        m_kf8_boundary = 0;
        m_has_mobi_header = false;
        m_is_plain_text = false;
        m_is_kf8 = false;
        is_loaded_ = false;
    }

    std::string MobiBook::resolve_path(std::string base_url, std::string href) {
        if (href.empty()) return "";

        if (href[0] == '/' ||
            href.find("://") != std::string::npos ||
            (href.length() > 1 && href[1] == ':')) {
            return normalizePath(href);
        }

        std::string base_dir = current_dir_;
        if (!base_url.empty()) {
            size_t pos = base_url.find_last_of('/');
            if (pos != std::string::npos) {
                base_dir = base_url.substr(0, pos + 1);
            }
        }

        std::string result = normalizePath(base_dir + href);

        std::vector<std::string> parts;
        std::stringstream ss(result);
        std::string part;
        while (std::getline(ss, part, '/')) {
            if (part == "..") {
                if (!parts.empty()) parts.pop_back();
            }
            else if (part != "." && !part.empty()) {
                parts.push_back(part);
            }
        }
        result.clear();
        for (size_t i = 0; i < parts.size(); ++i) {
            if (i > 0) result += "/";
            result += parts[i];
        }
        return result;
    }

    uint32_t MobiBook::getRecordLength(uint32_t record_index) const {
        return recordLengthSafe(record_index);
    }

    // ==================== 字节序转换 ====================

    uint16_t MobiBook::swapUint16(uint16_t value) {
        return static_cast<uint16_t>(((value & 0xFF00) >> 8) | ((value & 0x00FF) << 8));
    }

    uint32_t MobiBook::swapUint32(uint32_t value) {
        return ((value & 0xFF000000) >> 24) |
            ((value & 0x00FF0000) >> 8) |
            ((value & 0x0000FF00) << 8) |
            ((value & 0x000000FF) << 24);
    }

    int32_t MobiBook::swapInt32(int32_t value) {
        return static_cast<int32_t>(swapUint32(static_cast<uint32_t>(value)));
    }

    uint64_t MobiBook::swapUint64(uint64_t value) {
        return ((value & 0x00000000000000FFULL) << 56) |
            ((value & 0x000000000000FF00ULL) << 40) |
            ((value & 0x0000000000FF0000ULL) << 24) |
            ((value & 0x00000000FF000000ULL) << 8) |
            ((value & 0x000000FF00000000ULL) >> 8) |
            ((value & 0x0000FF0000000000ULL) >> 24) |
            ((value & 0x00FF000000000000ULL) >> 40) |
            ((value & 0xFF00000000000000ULL) >> 56);
    }

    PalmDocHeader MobiBook::swapPalmDocHeader(const PalmDocHeader& header) {
        PalmDocHeader swapped = header;
        swapped.compression = swapUint16(header.compression);
        swapped.unused = swapUint16(header.unused);
        swapped.text_length = swapUint32(header.text_length);
        swapped.record_count = swapUint16(header.record_count);
        swapped.record_size = swapUint16(header.record_size);
        swapped.encryption_type = swapUint16(header.encryption_type);
        swapped.unknown = swapUint16(header.unknown);
        return swapped;
    }

    // 锁定 MobiHeader 的 pack(1) 布局：下方条件换序阈值依赖逐字段偏移核算，
    // 头文件字段增删导致布局漂移时在此立即报错。
    static_assert(sizeof(MobiHeader) == 256,
                  "MobiHeader pack(1) layout drifted; swapMobiHeader thresholds assume sizeof==256");

    MobiHeader MobiBook::swapMobiHeader(const MobiHeader& header) {
        MobiHeader swapped = header;
        // 先取得主机序头部长度，再按实际长度转换条件字段（修复原实现按原始大端值判断的问题）
        const uint32_t len = swapUint32(header.header_length);

        swapped.header_length = len;
        swapped.mobi_type = swapUint32(header.mobi_type);
        swapped.text_encoding = swapUint32(header.text_encoding);
        swapped.unique_id = swapUint32(header.unique_id);
        swapped.file_version = swapUint32(header.file_version);
        swapped.orthographic_index = swapUint32(header.orthographic_index);
        swapped.inflection_index = swapUint32(header.inflection_index);
        swapped.index_names = swapUint32(header.index_names);
        swapped.index_keys = swapUint32(header.index_keys);
        swapped.extra_index0 = swapUint32(header.extra_index0);
        swapped.extra_index1 = swapUint32(header.extra_index1);
        swapped.extra_index2 = swapUint32(header.extra_index2);
        swapped.extra_index3 = swapUint32(header.extra_index3);
        swapped.extra_index4 = swapUint32(header.extra_index4);
        swapped.extra_index5 = swapUint32(header.extra_index5);
        swapped.first_non_book_index = swapUint32(header.first_non_book_index);
        swapped.full_name_offset = swapUint32(header.full_name_offset);
        swapped.full_name_length = swapUint32(header.full_name_length);
        swapped.locale = swapUint32(header.locale);
        swapped.input_language = swapUint32(header.input_language);
        swapped.output_language = swapUint32(header.output_language);
        swapped.min_version = swapUint32(header.min_version);
        swapped.first_image_index = swapUint32(header.first_image_index);
        swapped.huffman_record_offset = swapUint32(header.huffman_record_offset);
        swapped.huffman_record_count = swapUint32(header.huffman_record_count);
        swapped.huffman_table_offset = swapUint32(header.huffman_table_offset);
        swapped.huffman_table_length = swapUint32(header.huffman_table_length);
        swapped.exth_flags = swapUint32(header.exth_flags);
        swapped.unknown_a4 = swapUint32(header.unknown_a4);
        swapped.drm_offset = swapUint32(header.drm_offset);
        swapped.drm_count = swapUint32(header.drm_count);
        swapped.drm_size = swapUint32(header.drm_size);
        swapped.drm_flags = swapUint32(header.drm_flags);

        // 条件字段按 pack(1) 实际偏移分段换序。MobiHeader 字段起始偏移（含头部 4 字节 identifier）：
        // unknown_b8@168(0xA8)、first/last_content_record@176/178(0xB0/0xB2)、
        // unknown_c4..unknown_ec@180..220(0xB4..0xDC)、extra_record_data_flags@224(0xE0)、
        // indx_record_offset@228(0xE4)、unknown_f8/fc@232..236(0xE8/0xEC)、
        // unknown_100..unknown_10b@240..252(0xF0..0xFC)，sizeof==256（上方 static_assert 锁定）。
        // 换序条件 = 字段完整落在 header_length 内（即 header_length ≥ 字段末偏移）。
        // 旧代码的 228/244/248/256 与实际偏移整体错位，导致 header_length=232（MOBI6 主头）
        // 的 first/last_content_record 与 extra_record_data_flags 漏换序 → 文本记录区间与尾部扩展数据解析错误。
        if (len >= 176) {                  // 0xB0: unknown_b8（168+8）
            swapped.unknown_b8 = swapUint64(header.unknown_b8);
        }
        if (len >= 180) {                  // 0xB4: last_content_record（178+2）
            swapped.first_content_record = swapUint16(header.first_content_record);
            swapped.last_content_record = swapUint16(header.last_content_record);
        }
        if (len >= 224) {                  // 0xE0: unknown_ec（220+4）
            swapped.unknown_c4 = swapUint32(header.unknown_c4);
            swapped.fcis_record = swapUint32(header.fcis_record);
            swapped.fcis_count = swapUint32(header.fcis_count);
            swapped.flis_record = swapUint32(header.flis_record);
            swapped.flis_count = swapUint32(header.flis_count);
            swapped.unknown_d8 = swapUint64(header.unknown_d8);
            swapped.unknown_e0 = swapUint32(header.unknown_e0);
            swapped.first_compilation_section = swapUint32(header.first_compilation_section);
            swapped.num_compilation_sections = swapUint32(header.num_compilation_sections);
            swapped.unknown_ec = swapUint32(header.unknown_ec);
        }
        if (len >= 228) {                  // 0xE4: extra_record_data_flags（224+4）
            swapped.extra_record_data_flags = swapUint32(header.extra_record_data_flags);
        }
        if (len >= 232) {                  // 0xE8: indx_record_offset（228+4）
            swapped.indx_record_offset = swapUint32(header.indx_record_offset);
        }
        if (len >= 240) {                  // 0xF0: unknown_fc（236+4）；232 头不含这两段
            swapped.unknown_f8 = swapUint32(header.unknown_f8);
            swapped.unknown_fc = swapUint32(header.unknown_fc);
        }
        if (len >= 256) {                  // 0x100: unknown_10b（252+4）；248 头的 0xF0..0xF7 段为未读填充，保守不换
            swapped.unknown_100 = swapUint32(header.unknown_100);
            swapped.unknown_104 = swapUint32(header.unknown_104);
            swapped.unknown_108 = swapUint32(header.unknown_108);
            swapped.unknown_10b = swapUint32(header.unknown_10b);
        }
        return swapped;
    }

    PDBHeader MobiBook::swapPDBHeader(const PDBHeader& header) {
        PDBHeader swapped = header;
        swapped.attributes = swapUint16(header.attributes);
        swapped.version = swapUint16(header.version);
        swapped.creation_time = swapUint32(header.creation_time);
        swapped.modification_time = swapUint32(header.modification_time);
        swapped.backup_time = swapUint32(header.backup_time);
        swapped.modification_number = swapUint32(header.modification_number);
        swapped.app_info_offset = swapUint32(header.app_info_offset);
        swapped.sort_info_offset = swapUint32(header.sort_info_offset);
        swapped.unique_id_seed = swapUint32(header.unique_id_seed);
        swapped.next_record_list_id = swapUint32(header.next_record_list_id);
        swapped.num_records = swapUint16(header.num_records);
        return swapped;
    }

    RecordInfo MobiBook::swapRecordInfo(const RecordInfo& index) {
        RecordInfo swapped = index;
        swapped.data_offset = swapUint32(index.data_offset);
        return swapped;
    }

    ExthHeader MobiBook::swapExthHeader(const ExthHeader& header) {
        ExthHeader swapped = header;
        swapped.header_length = swapUint32(header.header_length);
        swapped.record_count = swapUint32(header.record_count);
        return swapped;
    }

    ExthRecord MobiBook::swapExthRecord(const ExthRecord& record) {
        ExthRecord swapped = record;
        swapped.type = swapUint32(record.type);
        swapped.length = swapUint32(record.length);
        return swapped;
    }

    FlisRecord MobiBook::swapFlisRecord(const FlisRecord& record) {
        FlisRecord swapped = record;
        swapped.unknown_4 = swapUint32(record.unknown_4);
        swapped.unknown_8 = swapUint16(record.unknown_8);
        swapped.unknown_a = swapUint16(record.unknown_a);
        swapped.unknown_c = swapUint32(record.unknown_c);
        swapped.unknown_10 = swapUint32(record.unknown_10);
        swapped.unknown_14 = swapUint16(record.unknown_14);
        swapped.unknown_16 = swapUint16(record.unknown_16);
        swapped.unknown_18 = swapUint32(record.unknown_18);
        swapped.unknown_1c = swapUint32(record.unknown_1c);
        swapped.unknown_20 = swapUint32(record.unknown_20);
        return swapped;
    }

    FcisRecord MobiBook::swapFcisRecord(const FcisRecord& record) {
        FcisRecord swapped = record;
        swapped.unknown_4 = swapUint32(record.unknown_4);
        swapped.unknown_8 = swapUint32(record.unknown_8);
        swapped.unknown_c = swapUint32(record.unknown_c);
        swapped.unknown_10 = swapUint32(record.unknown_10);
        swapped.text_length = swapUint32(record.text_length);
        swapped.unknown_18 = swapUint32(record.unknown_18);
        swapped.unknown_1c = swapUint32(record.unknown_1c);
        swapped.unknown_20 = swapUint32(record.unknown_20);
        swapped.unknown_24 = swapUint16(record.unknown_24);
        swapped.unknown_26 = swapUint16(record.unknown_26);
        swapped.unknown_28 = swapUint32(record.unknown_28);
        return swapped;
    }

    ImageRecordIndex MobiBook::swapImageRecordIndex(const ImageRecordIndex& index) {
        ImageRecordIndex swapped = index;
        swapped.offset = swapUint32(index.offset);
        swapped.length = swapUint32(index.length);
        swapped.width = swapUint16(index.width);
        swapped.height = swapUint16(index.height);
        return swapped;
    }

    IndxHeader MobiBook::swapIndxHeader(const IndxHeader& header) {
        IndxHeader swapped = header;
        swapped.header_length = swapUint32(header.header_length);
        swapped.index_type = swapUint32(header.index_type);
        swapped.unknown_c = swapUint32(header.unknown_c);
        swapped.unknown_10 = swapUint32(header.unknown_10);
        swapped.idxt_offset = swapUint32(header.idxt_offset);
        swapped.index_record_count = swapUint32(header.index_record_count);
        swapped.index_encoding = swapUint32(header.index_encoding);
        swapped.index_language = swapUint32(header.index_language);
        swapped.total_index_count = swapUint32(header.total_index_count);
        swapped.ordt_offset = swapUint32(header.ordt_offset);
        swapped.ligt_offset = swapUint32(header.ligt_offset);
        swapped.unknown_30 = swapUint32(header.unknown_30);
        swapped.unknown_34 = swapUint32(header.unknown_34);
        return swapped;
    }

    TagxHeader MobiBook::swapTagxHeader(const TagxHeader& header) {
        TagxHeader swapped = header;
        swapped.header_length = swapUint32(header.header_length);
        swapped.control_byte_count = swapUint32(header.control_byte_count);
        return swapped;
    }


    // ==================== 调试输出与名称辅助（保留自原实现） ====================

    std::string MobiBook::convertPalmTime(uint32_t palm_time) const {
        if (palm_time == 0) return "Not set";

        const uint32_t PALM_TO_UNIX_OFFSET = 2082844800u;
        time_t unix_time = (time_t)palm_time - PALM_TO_UNIX_OFFSET;

        if (unix_time < 0) return "Invalid time";

        // 线程安全本地时间转换（平台分支收敛于 plat::localtime_port）
        struct tm timeinfo;
        if (!plat::localtime_port(&unix_time, &timeinfo)) {
            return "Time conversion error";
        }

        char buffer[80];
        strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &timeinfo);
        return std::string(buffer);
    }

    void MobiBook::printPDBHeader() const {
        if (!m_file_size_) {
            std::cout << "No PDB data loaded." << std::endl;
            return;
        }

        constexpr int label_width = 25;

        std::cout << "\n" << std::string(60, '=') << std::endl;
        std::cout << "PDB HEADER INFORMATION" << std::endl;
        std::cout << std::string(60, '=') << std::endl << std::endl;

        // 1. 基本信息
        std::cout << "BASIC INFORMATION" << std::endl;
        std::cout << std::string(40, '-') << std::endl;

        std::string db_name(m_pdb_header.name, sizeof(m_pdb_header.name));
        size_t null_pos = db_name.find('\0');
        if (null_pos != std::string::npos) {
            db_name = db_name.substr(0, null_pos);
        }

        std::string type_str(m_pdb_header.type, sizeof(m_pdb_header.type));
        null_pos = type_str.find('\0');
        if (null_pos != std::string::npos) {
            type_str = type_str.substr(0, null_pos);
        }

        std::string creator_str(m_pdb_header.creator, sizeof(m_pdb_header.creator));
        null_pos = creator_str.find('\0');
        if (null_pos != std::string::npos) {
            creator_str = creator_str.substr(0, null_pos);
        }

        printField("Database Name:", db_name, label_width);
        printField("Type:", type_str + " " + getTypeDescription(type_str), label_width);
        printField("Creator:", creator_str + " " + getCreatorDescription(creator_str), label_width);
        printField("Version:", std::to_string(m_pdb_header.version), label_width);
        printField("Modification Number:", std::to_string(m_pdb_header.modification_number), label_width);

        std::cout << std::endl;

        // 2. 属性信息
        std::cout << "ATTRIBUTES" << std::endl;
        std::cout << std::string(40, '-') << std::endl;

        std::cout << std::left << std::setw(label_width) << "Attributes Value:"
            << "0x" << std::hex << std::setw(4) << std::setfill('0')
            << m_pdb_header.attributes << std::dec << std::setfill(' ') << std::endl;

        std::cout << std::left << std::setw(label_width) << "Attribute Flags:";

        std::vector<std::string> flags;
        if (m_pdb_header.attributes & 0x0002) flags.push_back("Read-Only");
        if (m_pdb_header.attributes & 0x0004) flags.push_back("Dirty AppInfo");
        if (m_pdb_header.attributes & 0x0008) flags.push_back("Backup");
        if (m_pdb_header.attributes & 0x0010) flags.push_back("OK to Install Newer");
        if (m_pdb_header.attributes & 0x0020) flags.push_back("Force Reset");
        if (m_pdb_header.attributes & 0x0040) flags.push_back("No Beam");
        if (m_pdb_header.attributes & 0x0080) flags.push_back("Stream");
        if (m_pdb_header.attributes & 0x0100) flags.push_back("Hidden");
        if (m_pdb_header.attributes & 0x0200) flags.push_back("Launchable Data");
        if (m_pdb_header.attributes & 0x0400) flags.push_back("Copy Protected");
        if (m_pdb_header.attributes & 0x0800) flags.push_back("OK to Install Older");

        if (flags.empty()) {
            std::cout << "[None]";
        }
        else {
            for (size_t i = 0; i < flags.size(); i++) {
                if (i > 0) std::cout << ", ";
                std::cout << flags[i];
            }
        }
        std::cout << std::endl << std::endl;

        // 3. 时间信息
        std::cout << "TIMESTAMP INFORMATION" << std::endl;
        std::cout << std::string(40, '-') << std::endl;

        printField("Creation Time:",
            convertPalmTime(m_pdb_header.creation_time) +
            " (Palm: " + std::to_string(m_pdb_header.creation_time) + ")",
            label_width);

        printField("Modification Time:",
            convertPalmTime(m_pdb_header.modification_time) +
            " (Palm: " + std::to_string(m_pdb_header.modification_time) + ")",
            label_width);

        printField("Last Backup Time:",
            convertPalmTime(m_pdb_header.backup_time) +
            " (Palm: " + std::to_string(m_pdb_header.backup_time) + ")",
            label_width);

        std::cout << std::endl;

        // 4. 偏移信息
        std::cout << "OFFSET INFORMATION" << std::endl;
        std::cout << std::string(40, '-') << std::endl;

        printHexDecField("App Info Offset:", m_pdb_header.app_info_offset, label_width);
        if (m_pdb_header.app_info_offset == 0) {
            printField("", "[No Application Info]", label_width);
        }
        else if (m_pdb_header.app_info_offset < m_file_size_) {
            printField("", "[√ Application Info present]", label_width);
        }
        else {
            printField("", "[× Application Info offset out of range]", label_width);
        }

        printHexDecField("Sort Info Offset:", m_pdb_header.sort_info_offset, label_width);
        if (m_pdb_header.sort_info_offset == 0) {
            printField("", "[No Sort Info]", label_width);
        }
        else if (m_pdb_header.sort_info_offset < m_file_size_) {
            printField("", "[√ Sort Info present]", label_width);
        }
        else {
            printField("", "[× Sort Info offset out of range]", label_width);
        }

        std::cout << std::endl;

        // 5. ID信息
        std::cout << "IDENTIFIERS" << std::endl;
        std::cout << std::string(40, '-') << std::endl;

        printHexDecField("Unique ID Seed:", m_pdb_header.unique_id_seed, label_width);
        printHexDecField("Next Record List ID:", m_pdb_header.next_record_list_id, label_width);

        if (m_pdb_header.next_record_list_id != 0) {
            std::cout << std::left << std::setw(label_width) << "Warning:"
                << "Expected 0, got " << m_pdb_header.next_record_list_id << std::endl;
        }

        std::cout << std::endl;

        // 6. 记录和文件信息
        std::cout << "FILE & RECORD INFORMATION" << std::endl;
        std::cout << std::string(40, '-') << std::endl;

        printField("Number of Records:", std::to_string(m_pdb_header.num_records), label_width);

        // 文件大小
        std::string file_size_str = formatFileSize(m_file_size_);
        printField("File Size:", file_size_str, label_width);

        // 验证文件大小是否足够
        size_t header_size = 78; // PDB头部大小
        size_t record_info_table_size = m_pdb_header.num_records * 8; // 每个记录信息8字节
        size_t min_required_size = header_size + record_info_table_size;

        printField("Minimum Required:", formatFileSize(min_required_size), label_width);

        if (m_file_size_ < min_required_size) {
            std::cout << std::left << std::setw(label_width) << "STATUS:"
                << "× INVALID - File truncated!" << std::endl;
            std::cout << std::left << std::setw(label_width) << "Missing Bytes:"
                << formatFileSize(min_required_size - m_file_size_) << std::endl;
        }
        else {
            std::cout << std::left << std::setw(label_width) << "STATUS:"
                << "√ VALID" << std::endl;
            std::cout << std::left << std::setw(label_width) << "Header Overhead:"
                << formatFileSize(header_size) << std::endl;
            std::cout << std::left << std::setw(label_width) << "Record Info Table:"
                << formatFileSize(record_info_table_size) << std::endl;
            std::cout << std::left << std::setw(label_width) << "Data Space:"
                << formatFileSize(m_file_size_ - min_required_size) << std::endl;
        }

        // 如果有AppInfo和SortInfo，计算实际数据偏移
        uint32_t first_data_offset = static_cast<uint32_t>(min_required_size);
        if (m_pdb_header.app_info_offset > min_required_size &&
            m_pdb_header.app_info_offset < m_file_size_) {
            first_data_offset = (std::min)(first_data_offset, m_pdb_header.app_info_offset);
        }
        if (m_pdb_header.sort_info_offset > min_required_size &&
            m_pdb_header.sort_info_offset < m_file_size_) {
            first_data_offset = (std::min)(first_data_offset, m_pdb_header.sort_info_offset);
        }

        if (first_data_offset > min_required_size) {
            std::cout << std::left << std::setw(label_width) << "Padding After Header:"
                << formatFileSize(first_data_offset - min_required_size) << std::endl;
        }

        std::cout << std::endl << std::string(60, '=') << std::endl << std::endl;
    }

    void MobiBook::printRecordInfoStat() const
    {
        if (m_record_info_list.empty()) {
            std::cout << "No record information parsed. Call parseRecordIndices() first." << std::endl;
            return;
        }
        // 添加简要统计
        std::cout << std::endl << "=== Record Statistics ===" << std::endl;
        std::cout << "Total records: " << m_record_info_list.size() << std::endl;
        std::cout << std::endl;
        // 计算有效记录数量（In Use标志）
        int in_use_count = 0;
        int secret_count = 0;
        int dirty_count = 0;
        int delete_on_hotsync_count = 0;

        for (const auto& record : m_record_info_list) {
            if (record.attributes & 0x20) in_use_count++;
            if (record.attributes & 0x10) secret_count++;
            if (record.attributes & 0x40) dirty_count++;
            if (record.attributes & 0x80) delete_on_hotsync_count++;
        }

        std::cout << "Records 'In Use': " << in_use_count << std::endl;
        std::cout << "Secret records: " << secret_count << std::endl;
        std::cout << "Dirty records: " << dirty_count << std::endl;
        std::cout << "Delete on HotSync: " << delete_on_hotsync_count << std::endl;

        // 计算总数据大小
        uint64_t total_data_size = 0;
        for (size_t i = 0; i < m_record_info_list.size(); i++) {
            const RecordInfo& record = m_record_info_list[i];
            uint32_t record_size = 0;

            if (i + 1 < m_record_info_list.size()) {
                record_size = m_record_info_list[i + 1].data_offset - record.data_offset;
            }
            else if (record.data_offset < m_file_size_) {
                record_size = static_cast<uint32_t>(m_file_size_ - record.data_offset);
            }

            total_data_size += record_size;
        }

        std::cout << "Total data size: " << total_data_size << " bytes" << std::endl;
        std::cout << "Average record size: "
            << (m_record_info_list.size() > 0 ? total_data_size / m_record_info_list.size() : 0)
            << " bytes" << std::endl;
    }

    void MobiBook::printRecordInfoList() const {
        if (m_record_info_list.empty()) {
            std::cout << "No record information parsed. Call parseRecordIndices() first." << std::endl;
            return;
        }

        std::cout << "=== Record Information List ===" << std::endl;
        std::cout << "Total records: " << m_record_info_list.size() << std::endl;
        std::cout << std::endl;

        // 显示表格标题
        std::cout << std::left << std::setw(8) << "Index"
            << std::setw(12) << "Offset(hex)"
            << std::setw(10) << "Offset(dec)"
            << std::setw(12) << "Attributes"
            << std::setw(12) << "Unique ID"
            << std::setw(15) << "Record Size"
            << std::endl;

        std::cout << std::string(65, '-') << std::endl;

        for (size_t i = 0; i < m_record_info_list.size(); i++) {
            const RecordInfo& record = m_record_info_list[i];

            // 计算记录大小（下一个记录的偏移减当前偏移）
            uint32_t record_size = 0;
            if (i + 1 < m_record_info_list.size()) {
                record_size = m_record_info_list[i + 1].data_offset - record.data_offset;
            }
            else {
                // 最后一个记录：文件大小减去偏移
                if (record.data_offset < m_file_size_) {
                    record_size = static_cast<uint32_t>(m_file_size_ - record.data_offset);
                }
            }

            // 构建唯一ID（3字节）
            uint32_t unique_id = (static_cast<uint32_t>(record.unique_id[0]) << 16) |
                (static_cast<uint32_t>(record.unique_id[1]) << 8) |
                static_cast<uint32_t>(record.unique_id[2]);

            // 分析属性
            std::string attribute_str;
            uint8_t category = record.attributes & 0x0F; // 低4位是类别

            // 添加属性标记
            if (record.attributes & 0x10) attribute_str += "S"; // Secret
            if (record.attributes & 0x20) attribute_str += "U"; // In Use
            if (record.attributes & 0x40) attribute_str += "D"; // Dirty
            if (record.attributes & 0x80) attribute_str += "X"; // Delete on HotSync

            // 如果没有任何标记，显示类别
            if (attribute_str.empty()) {
                attribute_str = std::to_string(static_cast<int>(category));
            }
            else {
                // 包含类别信息
                attribute_str = std::to_string(static_cast<int>(category)) + ":" + attribute_str;
            }

            // 输出记录信息
            std::cout << std::left << std::setw(8) << i
                << "0x" << std::hex << std::setw(10) << std::right << record.data_offset
                << std::setw(12) << std::dec << record.data_offset
                << std::setw(12) << attribute_str
                << "0x" << std::hex << std::setw(10) << std::right << unique_id << std::dec
                << std::setw(15) << record_size
                << std::endl;

            // 添加警告信息（如果需要）
            if (record.data_offset >= m_file_size_) {
                std::cout << "  WARNING: Offset beyond file size!" << std::endl;
            }
            else if (record.data_offset + record_size > m_file_size_) {
                std::cout << "  WARNING: Record extends beyond file end!" << std::endl;
            }
        }

        // 添加简要统计
        std::cout << std::endl << "=== Record Statistics ===" << std::endl;

        // 计算有效记录数量（In Use标志）
        int in_use_count = 0;
        int secret_count = 0;
        int dirty_count = 0;
        int delete_on_hotsync_count = 0;

        for (const auto& record : m_record_info_list) {
            if (record.attributes & 0x20) in_use_count++;
            if (record.attributes & 0x10) secret_count++;
            if (record.attributes & 0x40) dirty_count++;
            if (record.attributes & 0x80) delete_on_hotsync_count++;
        }

        std::cout << "Records 'In Use': " << in_use_count << std::endl;
        std::cout << "Secret records: " << secret_count << std::endl;
        std::cout << "Dirty records: " << dirty_count << std::endl;
        std::cout << "Delete on HotSync: " << delete_on_hotsync_count << std::endl;

        // 计算总数据大小
        uint64_t total_data_size = 0;
        for (size_t i = 0; i < m_record_info_list.size(); i++) {
            const RecordInfo& record = m_record_info_list[i];
            uint32_t record_size = 0;

            if (i + 1 < m_record_info_list.size()) {
                record_size = m_record_info_list[i + 1].data_offset - record.data_offset;
            }
            else if (record.data_offset < m_file_size_) {
                record_size = static_cast<uint32_t>(m_file_size_ - record.data_offset);
            }

            total_data_size += record_size;
        }

        std::cout << "Total data size: " << total_data_size << " bytes" << std::endl;
        std::cout << "Average record size: "
            << (m_record_info_list.size() > 0 ? total_data_size / m_record_info_list.size() : 0)
            << " bytes" << std::endl;
    }

    void MobiBook::printPalmDocHeader() const {
        constexpr int label_width = 25;

        std::cout << "\n" << std::string(60, '=') << std::endl;
        std::cout << "PALMDOC HEADER INFORMATION" << std::endl;
        std::cout << std::string(60, '=') << std::endl << std::endl;

        std::cout << "HEADER STRUCTURE" << std::endl;
        std::cout << std::string(40, '-') << std::endl;

        printHexDecField("Header Offset:", m_palm_doc_header_offset, label_width);
        printHexDecField("Header Length:", 16, label_width); // PalmDoc头部固定16字节

        std::cout << std::endl;

        // 压缩信息
        std::cout << "COMPRESSION SETTINGS" << std::endl;
        std::cout << std::string(40, '-') << std::endl;

        printField("Compression Type:",
            std::to_string(m_palm_doc_header.compression) +
            " - " + getCompressionName(m_palm_doc_header.compression),
            label_width);

        printField("Compression Status:",
            m_palm_doc_header.compression == COMPRESSION_NONE ?
            "None (Uncompressed)" : "Compressed",
            label_width);

        std::cout << std::endl;

        // 文本信息
        std::cout << "TEXT INFORMATION" << std::endl;
        std::cout << std::string(40, '-') << std::endl;

        printField("Text Length:", formatFileSize(m_palm_doc_header.text_length), label_width);

        // 计算压缩率（如果有）
        size_t uncompressed_size = m_palm_doc_header.text_length;
        size_t compressed_size = 0;

        // 估算压缩后大小
        for (size_t i = 0; i < m_record_info_list.size(); i++) {
            const RecordInfo& record = m_record_info_list[i];
            uint32_t record_size = 0;

            if (i + 1 < m_record_info_list.size()) {
                record_size = m_record_info_list[i + 1].data_offset - record.data_offset;
            }
            else if (record.data_offset < m_file_size_) {
                record_size = static_cast<uint32_t>(m_file_size_ - record.data_offset);
            }
            compressed_size += record_size;
        }

        if (uncompressed_size > 0 && compressed_size > 0) {
            double compression_ratio = static_cast<double>(compressed_size) / uncompressed_size;
            double compression_percent = (1.0 - compression_ratio) * 100;

            std::ostringstream oss;
            oss << formatFileSize(compressed_size) << " (";
            oss << std::fixed << std::setprecision(1) << compression_percent << "% smaller)";

            printField("Compressed Size:", oss.str(), label_width);
        }

        std::cout << std::endl;

        // 记录信息
        std::cout << "RECORD INFORMATION" << std::endl;
        std::cout << std::string(40, '-') << std::endl;

        printField("Record Count:", std::to_string(m_palm_doc_header.record_count), label_width);

        // 验证记录数
        if (m_record_info_list.size() > 0) {
            bool matches = static_cast<uint32_t>(m_record_info_list.size()) == m_palm_doc_header.record_count;
            std::string status = matches ? "√ MATCH" : "× MISMATCH";
            printField("Actual Records:", std::to_string(m_record_info_list.size()) + " " + status, label_width);
        }

        printField("Record Size:", formatFileSize(m_palm_doc_header.record_size), label_width);

        std::cout << std::endl;

        // 加密和杂项
        std::cout << "SECURITY & MISC" << std::endl;
        std::cout << std::string(40, '-') << std::endl;

        printField("Encryption Type:",
            std::to_string(m_palm_doc_header.encryption_type) +
            " - " + getEncryptionName(m_palm_doc_header.encryption_type),
            label_width);

        std::cout << std::endl;

        // 验证信息
        std::cout << "VALIDATION" << std::endl;
        std::cout << std::string(40, '-') << std::endl;

        bool is_valid = validatePalmDocHeader();
        printField("Header Integrity:", is_valid ? "√ VALID" : "× INVALID", label_width);

        if (m_palm_doc_header.record_count == 0) {
            printField("Warning:", "Record count is 0", label_width);
        }

        if (m_palm_doc_header.text_length == 0) {
            printField("Warning:", "Text length is 0", label_width);
        }

        std::cout << std::endl << std::string(60, '=') << std::endl << std::endl;
    }

    void MobiBook::printMobiHeader() const {
        constexpr int label_width = 25;

        std::cout << "\n" << std::string(60, '=') << std::endl;
        std::cout << "MOBI HEADER INFORMATION" << std::endl;
        std::cout << std::string(60, '=') << std::endl << std::endl;

        std::cout << "BASIC INFORMATION" << std::endl;
        std::cout << std::string(40, '-') << std::endl;

        printHexDecField("Header Offset:", m_mobi_header_offset, label_width);
        printHexDecField("Header Length:", m_mobi_header.header_length, label_width);
        printHexDecField("Mobi Type:", m_mobi_header.mobi_type, label_width);

        printField("Mobi Type Name:", getMobiTypeName(m_mobi_header.mobi_type), label_width);

        printField("Text Encoding:",
            std::to_string(m_mobi_header.text_encoding) +
            " - " + getEncodingName(m_mobi_header.text_encoding),
            label_width);

        std::cout << std::endl;

        // 标识信息
        std::cout << "IDENTIFIERS" << std::endl;
        std::cout << std::string(40, '-') << std::endl;

        printHexDecField("Unique ID:", m_mobi_header.unique_id, label_width);
        printHexDecField("File Version:", m_mobi_header.file_version, label_width);


        printField("Full Name:", getFullName(), label_width);


        // 本地化信息
        std::cout << std::endl;
        std::cout << "LOCALIZATION" << std::endl;
        std::cout << std::string(40, '-') << std::endl;

        std::string locale_info = "0x" +
            std::to_string(m_mobi_header.locale) + " - " +
            getLocaleName(m_mobi_header.locale);
        printField("Locale:", locale_info, label_width);

        std::cout << std::endl;

        // 文本信息
        std::cout << "TEXT INFORMATION" << std::endl;
        std::cout << std::string(40, '-') << std::endl;

        printField("Text Length:", formatFileSize(m_palm_doc_header.text_length), label_width);
        printHexDecField("First Content Record:", m_mobi_header.first_content_record, label_width);
        printHexDecField("First Image Record:", m_mobi_header.first_image_index, label_width);
        printHexDecField("First Non-Text Record:", m_mobi_header.first_non_book_index, label_width);

        std::cout << std::endl;

        // 链接和目录信息
        std::cout << "LINKS & NAVIGATION" << std::endl;
        std::cout << std::string(40, '-') << std::endl;

        printHexDecField("EXTH Flags:", m_mobi_header.exth_flags, label_width);

        bool has_exth = (m_mobi_header.exth_flags & 0x40) != 0;
        printField("Has EXTH Header:", has_exth ? "√ YES" : "× NO", label_width);

        printHexDecField("DRM Offset:", m_mobi_header.drm_offset, label_width);
        printHexDecField("DRM Count:", m_mobi_header.drm_count, label_width);
        printHexDecField("DRM Size:", m_mobi_header.drm_size, label_width);

        if (m_mobi_header.drm_offset > 0 || m_mobi_header.drm_count > 0 || m_mobi_header.drm_size > 0) {
            printField("DRM Protection:", "⚠️ Protected", label_width);
        }

        std::cout << std::endl;

        // 杂项信息
        std::cout << "MISCELLANEOUS" << std::endl;
        std::cout << std::string(40, '-') << std::endl;

        printHexDecField("Extra Record Data Flags:", m_mobi_header.extra_record_data_flags, label_width);
        printHexDecField("INDX Offset:", m_mobi_header.indx_record_offset, label_width);
        printHexDecField("Last Content Record:", m_mobi_header.last_content_record, label_width);
        printHexDecField("FCIS Record:", m_mobi_header.fcis_record, label_width);
        printHexDecField("FLIS Record:", m_mobi_header.flis_record, label_width);

        std::cout << std::endl;

        // 验证信息
        std::cout << "VALIDATION" << std::endl;
        std::cout << std::string(40, '-') << std::endl;

        bool has_required_fields = validateMobiHeader();
        printField("Header Validation:", has_required_fields ? "√ VALID" : "× INVALID", label_width);

        // 检查版本兼容性
        if (m_mobi_header.file_version >= 8) {
            printField("File Version:", "KF8/New Format (Version " +
                std::to_string(m_mobi_header.file_version) + ")", label_width);
        }
        else if (m_mobi_header.file_version >= 6) {
            printField("File Version:", "Old Format (Version " +
                std::to_string(m_mobi_header.file_version) + ")", label_width);
        }

        std::cout << std::endl << std::string(60, '=') << std::endl << std::endl;
    }

    void MobiBook::printExthHeader() const {
        constexpr int label_width = 25;

        std::cout << "\n" << std::string(60, '=') << std::endl;
        std::cout << "EXTH HEADER INFORMATION" << std::endl;
        std::cout << std::string(60, '=') << std::endl << std::endl;

        if (m_exth_records.empty()) {
            std::cout << "No EXTH records found." << std::endl;
            return;
        }

        std::cout << "HEADER OVERVIEW" << std::endl;
        std::cout << std::string(40, '-') << std::endl;

        printHexDecField("Header Offset:", m_exth_header_offset, label_width);
        printHexDecField("Header Length:", m_exth_header.header_length, label_width);
        printField("Record Count:", std::to_string(m_exth_header.record_count), label_width);

        // 计算总数据大小
        size_t total_data_size = 0;
        for (const auto& pair : m_exth_records) {
            total_data_size += pair.second.size();
        }

        printField("Total Data Size:", formatFileSize(total_data_size), label_width);

        std::cout << std::endl;

        // 打印EXTH记录
        printExthRecords();

        std::cout << std::endl << std::string(60, '=') << std::endl << std::endl;
    }

    void MobiBook::printExthRecords() const {
        if (m_exth_records.empty()) return;

        std::cout << "EXTH RECORDS DETAIL" << std::endl;
        std::cout << std::string(40, '-') << std::endl;

        constexpr int type_width = 15;
        constexpr int length_width = 20;
        constexpr int name_width = 35;

        std::cout << std::left
            << std::setw(type_width) << "Type"
            << std::setw(name_width) << "Name"
            << std::setw(length_width) << "Length"
            << "Value" << std::endl;

        std::cout << std::string(70, '-') << std::endl;

        for (const auto& pair : m_exth_records) {
            uint32_t type = pair.first;
            const std::string& data = pair.second;

            std::string type_name = getExthTypeName(type);
            std::string formatted_value = formatExthValue(type, data);

            std::cout << std::left
                << std::setw(type_width) << type
                << std::setw(name_width) << type_name
                << std::setw(length_width) << formatFileSize(data.size());

            // 截断长文本
            if (formatted_value.length() > 50) {
                std::cout << formatted_value.substr(0, 47) << "...";
            }
            else {
                std::cout << formatted_value;
            }
            std::cout << std::endl;
        }
    }

    void MobiBook::printRecord0() const {
        // 先检查是否有数据
        if (m_record_info_list.empty()) {
            std::cout << "No record data available. Call parseRecordIndices() first." << std::endl;
            return;
        }

        // 打印PalmDOC头（如果有）
        if (m_palm_doc_header.compression != 0) {
            printPalmDocHeader();
        }

        // 检查是否有MOBI头
        const RecordInfo& record0 = m_record_info_list[0];
        uint32_t mobi_header_offset = record0.data_offset + sizeof(PalmDocHeader);

        auto mobi_id = m_file.read_vec(mobi_header_offset, 4);
        if (mobi_id.size() == 4) {
            const char* mobi_identifier = reinterpret_cast<const char*>(mobi_id.data());

            if (std::memcmp(mobi_identifier, "MOBI", 4) == 0) {
                printMobiHeader();

                // 检查是否有EXTH头
                if (m_mobi_header.exth_flags & 0x40) {
                    printExthHeader();
                }
            }
            else {
                std::cout << "\nNote: No MOBI header found (this may be a simple PalmDOC file)" << std::endl;
            }
        }
    }

    std::string MobiBook::getTypeDescription(const std::string& type) const {
        if (type == "BOOK") return "(Generic Book)";
        if (type == "TEXt") return "(Plain Text)";
        if (type == "MOBI") return "(Mobipocket)";
        if (type == "TEXtREAd") return "(TealDoc)";
        if (type == "DB99") return "(iSilo)";
        if (type == "DATA") return "(Database)";
        if (type == "PNRd") return "(Palm Reader)";
        if (type == "vIMG") return "(Images)";
        if (type == "zTXT") return "(Palm ZTXT)";
        return "(Unknown Type)";
    }

    std::string MobiBook::getCreatorDescription(const std::string& creator) const {
        if (creator == "MOBI") return "(Mobipocket)";
        if (creator == "REAd") return "(Palm Reader)";
        if (creator == "TlDc") return "(TealDoc)";
        if (creator == "SilX") return "(iSilo)";
        if (creator == "appl") return "(Palm Application)";
        if (creator == "PmDB") return "(Palm Database)";
        if (creator == "PNRd") return "(Palm Reader)";
        if (creator == "GmEP") return "(Palm Game)";
        return "(Unknown Creator)";
    }

    void MobiBook::printField(const std::string& label, const std::string& value, int label_width) const {
        std::cout << std::left << std::setw(label_width) << label << value << std::endl;
    }

    void MobiBook::printHexDecField(const std::string& label, uint32_t value, int label_width) const {
        std::cout << std::left << std::setw(label_width) << label
            << "0x" << std::hex << std::setw(8) << std::setfill('0') << value
            << " (" << std::dec << value << ")" << std::setfill(' ') << std::endl;
    }

    std::string MobiBook::formatFileSize(size_t bytes) const {
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(2);

        if (bytes < 1024) {
            oss << bytes << " B";
        }
        else if (bytes < 1024 * 1024) {
            oss << bytes / 1024.0 << " KB";
        }
        else if (bytes < 1024 * 1024 * 1024) {
            oss << bytes / (1024.0 * 1024.0) << " MB";
        }
        else {
            oss << bytes / (1024.0 * 1024.0 * 1024.0) << " GB";
        }

        oss << " (" << bytes << " bytes)";
        return oss.str();
    }

    std::string MobiBook::getCompressionName(uint16_t compression) const {
        switch (compression) {
        case COMPRESSION_NONE: return "No Compression";
        case COMPRESSION_PALMDOC: return "PalmDOC/LZ77";
        case COMPRESSION_HUFFCDIC: return "Huffman/CDIC";
        default: return "Unknown (" + std::to_string(compression) + ")";
        }
    }

    std::string MobiBook::getEncryptionName(uint16_t  encryption) const {
        switch (encryption) {
        case ENCRYPTION_NONE: return "No Encryption";
        case ENCRYPTION_OLD_MOBI: return "Old Mobipocket";
        case ENCRYPTION_MOBI: return "Mobipocket";
        default: return "Unknown (" + std::to_string(encryption) + ")";
        }
    }

    std::string MobiBook::getMobiTypeName(uint32_t  mobi_type) const {
        switch (mobi_type) {
        case MOBI_TYPE_BOOK: return "Mobipocket Book";
        case MOBI_TYPE_PALMDOC: return "PalmDoc Book";
        case MOBI_TYPE_AUDIO: return "Audio Book";
        case MOBI_TYPE_KINDLEGEN1: return "KindleGen 1.x";
        case MOBI_TYPE_KF8: return "KF8 (Kindle Format 8)";
        case MOBI_TYPE_NEWS: return "News";
        case MOBI_TYPE_NEWS_FEED: return "News Feed";
        case MOBI_TYPE_NEWS_MAGAZINE: return "News Magazine";
        case MOBI_TYPE_PICS: return "PICS";
        case MOBI_TYPE_WORD: return "WORD";
        case MOBI_TYPE_XLS: return "XLS";
        case MOBI_TYPE_PPT: return "PPT";
        case MOBI_TYPE_TEXT: return "TEXT";
        case MOBI_TYPE_HTML: return "HTML";
        default: return "Unknown (" + std::to_string(mobi_type) + ")";
        }
    }

    std::string MobiBook::getEncodingName(uint32_t  encoding) const
    {
        switch (encoding) {
            // 拉丁语系编码
        case ENCODING_LATIN1:      return "ISO-8859-1 (Latin-1)";
        case ENCODING_CP1250:      return "Windows-1250 (Central European)";
        case ENCODING_CP1252:      return "Windows-1252 (Western European)";
        case ENCODING_CP1254:      return "Windows-1254 (Turkish)";
        case ENCODING_CP1257:      return "Windows-1257 (Baltic)";
        case ENCODING_CP1258:      return "Windows-1258 (Vietnamese)";

            // 西里尔语系编码
        case ENCODING_CP1251:      return "Windows-1251 (Cyrillic)";
        case ENCODING_ISO_8859_5:  return "ISO-8859-5 (Cyrillic)";
        case ENCODING_MAC_CYRILLIC:return "Mac Cyrillic";

            // 希腊语编码
        case ENCODING_CP1253:      return "Windows-1253 (Greek)";
        case ENCODING_ISO_8859_7:  return "ISO-8859-7 (Greek)";
        case ENCODING_MAC_GREEK:   return "Mac Greek";

            // 中东语言编码
        case ENCODING_CP1255:      return "Windows-1255 (Hebrew)";
        case ENCODING_CP1256:      return "Windows-1256 (Arabic)";
        case ENCODING_ISO_8859_6:  return "ISO-8859-6 (Arabic)";
        case ENCODING_ISO_8859_8:  return "ISO-8859-8 (Hebrew)";
        case ENCODING_MAC_ARABIC:  return "Mac Arabic";
        case ENCODING_MAC_HEBREW:  return "Mac Hebrew";

            // 日语编码
        case ENCODING_JIS:         return "JIS (Japanese)";
        case ENCODING_SJIS:        return "Shift-JIS (Japanese)";
        case ENCODING_MAC_JAPANESE:return "Mac Japanese";

            // 中文编码
        case ENCODING_GB2312:      return "GB2312 (Simplified Chinese)";
        case ENCODING_BIG5:        return "Big5 (Traditional Chinese)";
        case ENCODING_MAC_TRADCHINESE: return "Mac Traditional Chinese";

            // 韩语编码
        case ENCODING_EUC_KR:      return "EUC-KR (Korean)";
        case ENCODING_MAC_KOREAN:  return "Mac Korean";

            // Unicode 编码
        case ENCODING_UTF8:        return "UTF-8 (Unicode)";
        case ENCODING_UTF16:       return "UTF-16";
        case ENCODING_UCS2:        return "UCS-2";
        case ENCODING_UTF16BE:     return "UTF-16 Big Endian";

            // 其他 ISO 编码
        case ENCODING_ISO_8859_2:  return "ISO-8859-2 (Latin-2)";
        case ENCODING_ISO_8859_3:  return "ISO-8859-3 (Latin-3)";
        case ENCODING_ISO_8859_4:  return "ISO-8859-4 (Latin-4)";
        case ENCODING_ISO_8859_9:  return "ISO-8859-9 (Latin-5)";
        case ENCODING_ISO_8859_10: return "ISO-8859-10 (Latin-6)";
        case ENCODING_ISO_8859_11: return "ISO-8859-11 (Thai)";
        case ENCODING_ISO_8859_13: return "ISO-8859-13 (Latin-7)";
        case ENCODING_ISO_8859_14: return "ISO-8859-14 (Latin-8)";
        case ENCODING_ISO_8859_15: return "ISO-8859-15 (Latin-9)";
        case ENCODING_ISO_8859_16: return "ISO-8859-16 (Latin-10)";

            // Mac 编码
        case ENCODING_MAC_ROMAN:   return "Mac Roman";
        case ENCODING_MAC_DEVANAGARI: return "Mac Devanagari";
        case ENCODING_MAC_GURMUKHI:   return "Mac Gurmukhi";

            // 默认情况
        default:
            // 检查是否在 10000-20000 的 Mac 编码范围内
            if (encoding >= 10000 && encoding <= 20000) {
                return "Mac Encoding (" + std::to_string(encoding) + ")";
            }
            // 检查是否在 1250-1258 的 Windows 编码范围内
            else if (encoding >= 1250 && encoding <= 1258) {
                return "Windows-" + std::to_string(encoding);
            }
            // 检查是否在 65000-66000 的 UTF 范围
            else if (encoding >= 65000 && encoding <= 66000) {
                return "UTF Encoding (" + std::to_string(encoding) + ")";
            }
            else {
                return "Unknown Encoding (" + std::to_string(encoding) + ")";
            }
        }
    }

    std::string MobiBook::getLocaleName(uint32_t  locale) const {
        switch (locale) {
            // 英语
        case LOCALE_EN_US: return "en-US (English, United States)";
        case LOCALE_EN_GB: return "en-GB (English, United Kingdom)";
        case LOCALE_EN_CA: return "en-CA (English, Canada)";
        case LOCALE_EN_AU: return "en-AU (English, Australia)";
        case LOCALE_EN_NZ: return "en-NZ (English, New Zealand)";
        case LOCALE_EN_IE: return "en-IE (English, Ireland)";
        case LOCALE_EN_IN: return "en-IN (English, India)";
        case LOCALE_EN_SG: return "en-SG (English, Singapore)";

            // 简体中文
        case LOCALE_ZH_CN: return "zh-CN (Chinese Simplified, China)";
        case LOCALE_ZH_SG: return "zh-SG (Chinese Simplified, Singapore)";

            // 繁体中文
        case LOCALE_ZH_TW: return "zh-TW (Chinese Traditional, Taiwan)";
        case LOCALE_ZH_HK: return "zh-HK (Chinese Traditional, Hong Kong)";
        case LOCALE_ZH_MO: return "zh-MO (Chinese Traditional, Macau)";

            // 日语
        case LOCALE_JA_JP: return "ja-JP (Japanese, Japan)";

            // 韩语
        case LOCALE_KO_KR: return "ko-KR (Korean, Korea)";

            // 法语
        case LOCALE_FR_FR: return "fr-FR (French, France)";
        case LOCALE_FR_CA: return "fr-CA (French, Canada)";
        case LOCALE_FR_CH: return "fr-CH (French, Switzerland)";
        case LOCALE_FR_BE: return "fr-BE (French, Belgium)";

            // 德语
        case LOCALE_DE_DE: return "de-DE (German, Germany)";
        case LOCALE_DE_AT: return "de-AT (German, Austria)";
        case LOCALE_DE_CH: return "de-CH (German, Switzerland)";

            // 西班牙语
        case LOCALE_ES_ES: return "es-ES (Spanish, Spain)";
        case LOCALE_ES_MX: return "es-MX (Spanish, Mexico)";
        case LOCALE_ES_AR: return "es-AR (Spanish, Argentina)";

            // 意大利语
        case LOCALE_IT_IT: return "it-IT (Italian, Italy)";
        case LOCALE_IT_CH: return "it-CH (Italian, Switzerland)";

            // 葡萄牙语
        case LOCALE_PT_BR: return "pt-BR (Portuguese, Brazil)";
        case LOCALE_PT_PT: return "pt-PT (Portuguese, Portugal)";

            // 俄语
        case LOCALE_RU_RU: return "ru-RU (Russian, Russia)";

            // 阿拉伯语
        case LOCALE_AR_SA: return "ar-SA (Arabic, Saudi Arabia)";
        case LOCALE_AR_EG: return "ar-EG (Arabic, Egypt)";

            // 印地语
        case LOCALE_HI_IN: return "hi-IN (Hindi, India)";

            // 其他亚洲语言
        case LOCALE_TH_TH: return "th-TH (Thai, Thailand)";
        case LOCALE_VI_VN: return "vi-VN (Vietnamese, Vietnam)";

            // 北欧语言
        case LOCALE_SV_SE: return "sv-SE (Swedish, Sweden)";
        case LOCALE_NB_NO: return "nb-NO (Norwegian Bokmål, Norway)";
        case LOCALE_DA_DK: return "da-DK (Danish, Denmark)";
        case LOCALE_FI_FI: return "fi-FI (Finnish, Finland)";

            // 中东欧语言
        case LOCALE_PL_PL: return "pl-PL (Polish, Poland)";
        case LOCALE_CS_CZ: return "cs-CZ (Czech, Czech Republic)";
        case LOCALE_HU_HU: return "hu-HU (Hungarian, Hungary)";
        case LOCALE_RO_RO: return "ro-RO (Romanian, Romania)";
        case LOCALE_EL_GR: return "el-GR (Greek, Greece)";
        case LOCALE_TR_TR: return "tr-TR (Turkish, Turkey)";

            // 希伯来语
        case LOCALE_HE_IL: return "he-IL (Hebrew, Israel)";

            // 荷兰语
        case LOCALE_NL_NL: return "nl-NL (Dutch, Netherlands)";
        case LOCALE_NL_BE: return "nl-BE (Dutch, Belgium)";



        default: {
            uint16_t primary = (locale >> 10) & 0x3FF;  // 主语言ID
            uint16_t sub = locale & 0x3FF;              // 子语言ID

            std::ostringstream oss;
            oss << "0x" << std::hex << std::setw(4) << std::setfill('0') << locale;

            // 尝试解析未知locale的结构
            if (primary > 0) {
                oss << " [Lang: 0x" << std::hex << std::setw(3) << std::setfill('0') << primary;
                if (sub > 0) {
                    oss << ", Sub: 0x" << std::hex << std::setw(3) << std::setfill('0') << sub;
                }
                oss << "]";
            }

            return oss.str();
        }
        }
    }

    std::string MobiBook::getExthTypeName(uint32_t  type) const {
        switch (type) {
            // 0-99: 基础信息
        case EXTH_AUTHOR: return "Author";
        case EXTH_PUBLISHER: return "Publisher";
        case EXTH_IMPRINT: return "Imprint";
        case EXTH_DESCRIPTION: return "Description";
        case EXTH_ISBN: return "ISBN";
        case EXTH_SUBJECT: return "Subject/Categories";
        case EXTH_PUBLISHING_DATE: return "Publishing Date";
        case EXTH_REVIEW: return "Review";
        case EXTH_CONTRIBUTOR: return "Contributor";
        case EXTH_RIGHTS: return "Rights";
        case EXTH_SUBJECT_CODE: return "Subject Code";
        case EXTH_TYPE: return "Type";
        case EXTH_SOURCE: return "Source";
        case EXTH_ASIN: return "ASIN (Amazon)";

            // 100-199: 元数据和阅读信息
        case EXTH_VERSION_NUMBER: return "Version Number";
        case EXTH_SAMPLE: return "Sample";
        case EXTH_START_READING: return "Start Reading Location";
        case EXTH_ADULT: return "Adult Content";
        case EXTH_RETAIL_PRICE: return "Retail Price";
        case EXTH_RETAIL_PRICE_CURRENCY: return "Retail Price Currency";
        case EXTH_KF8_BOUNDARY_OFFSET: return "KF8 Boundary Offset";
        case EXTH_FIXED_LAYOUT: return "Fixed Layout";
        case EXTH_BOOK_TYPE: return "Book Type";
        case EXTH_ORIENTATION_LOCK: return "Orientation Lock";
        case EXTH_COUNT_OF_RESOURCES: return "Count of Resources";
        case EXTH_ORIGINAL_RESOLUTION: return "Original Resolution";
        case EXTH_ZERO_GUTTER: return "Zero Gutter";
        case EXTH_ZERO_MARGIN: return "Zero Margin";
        case EXTH_METADATA_RESOURCE_URI: return "Metadata Resource URI";
        case EXTH_UNKNOWN_131: return "Unknown (131)";
        case EXTH_UNKNOWN_132: return "Unknown (132)";

            // 200-299: 封面和软件信息
        case EXTH_DICTIONARY_SHORT_NAME: return "Dictionary Short Name";
        case EXTH_COVER_OFFSET: return "Cover Offset";
        case EXTH_THUMB_OFFSET: return "Thumbnail Offset";
        case EXTH_HAS_FAKE_COVER: return "Has Fake Cover";
        case EXTH_CREATOR_SOFTWARE: return "Creator Software";
        case EXTH_CREATOR_MAJOR_VERSION: return "Creator Major Version";
        case EXTH_CREATOR_MINOR_VERSION: return "Creator Minor Version";
        case EXTH_CREATOR_BUILD_NUMBER: return "Creator Build Number";
        case EXTH_WATERMARK: return "Watermark";
        case EXTH_TAMPER_PROOF_KEYS: return "Tamper Proof Keys";

            // 300-399: 字体和排版
        case EXTH_FONT_SIGNATURE: return "Font Signature";

            // 400-499: DRM和限制
        case EXTH_CLIPPING_LIMIT: return "Clipping Limit";
        case EXTH_PUBLISHER_LIMIT: return "Publisher Limit";
        case EXTH_TTS_FLAG: return "Text-to-Speech Flag";
        case EXTH_RENT_BORROW_FLAG: return "Rent/Borrow Flag";
        case EXTH_RENT_BORROW_EXPIRATION: return "Rent/Borrow Expiration";
        case EXTH_UNKNOWN_407: return "Unknown (407)";

            // 500-599: CDE和更新信息
        case EXTH_CDE_TYPE: return "CDE Type";
        case EXTH_LAST_UPDATE_TIME: return "Last Update Time";
        case EXTH_UPDATED_TITLE: return "Updated Title";
        case EXTH_ASIN2: return "ASIN (Alternate)";

            // 520-529: 语言和排版
        case EXTH_LANGUAGE: return "Language";
        case EXTH_WRITING_MODE: return "Writing Mode";

            // 530-549: 构建信息和时间戳
        case EXTH_CREATOR_BUILD_NUMBER2: return "Creator Build Number (Alternate)";
        case EXTH_UNKNOWN_536: return "Unknown (536)";
        case EXTH_UNIX_TIMESTAMP: return "Unix Timestamp";
        case EXTH_IN_MEMORY: return "In-Memory Flag";

            // 常见的其他记录类型（您的原始代码中的部分）

        case 403: return "Last Update Time (Alternate)";
        case 505: return "Language Pronunciation";
        case 506: return "TTS License";

        default: {
            // 尝试根据类型范围分类
            if (type < 100) return "Basic Metadata (" + std::to_string(type) + ")";
            else if (type < 200) return "Metadata and Reading (" + std::to_string(type) + ")";
            else if (type < 300) return "Cover and Software (" + std::to_string(type) + ")";
            else if (type < 400) return "Font and Layout (" + std::to_string(type) + ")";
            else if (type < 500) return "DRM and Restrictions (" + std::to_string(type) + ")";
            else if (type < 600) return "CDE and Updates (" + std::to_string(type) + ")";
            else return "Unknown EXTH Record (" + std::to_string(type) + ")";
        }
        }
    }

    std::string MobiBook::toHexString(uint32_t value) const {
        std::ostringstream oss;
        oss << std::hex << std::setw(8) << std::setfill('0') << value;
        return oss.str();
    }

    std::string MobiBook::formatExthValue(uint32_t type, const std::string& data) const
    {
        // 特殊处理某些类型的值
        switch (type)
        {
        case EXTH_LANGUAGE:
            if (data.length() >= 2) {
                std::string lang_code = data.substr(0, 2);
                // 这里可以添加语言代码到名称的映射
                return data + " (" + lang_code + ")";
            }
            break;

        case EXTH_ADULT:
            if (!data.empty() && data[0] == '1') {
                return "Yes (Adult Content)";
            }
            else if (!data.empty() && data[0] == '0') {
                return "No";
            }
            break;

        case EXTH_TTS_FLAG:
            if (!data.empty()) {
                if (data[0] == '1') return "Enabled";
                else if (data[0] == '0') return "Disabled";
            }
            break;

        case EXTH_FIXED_LAYOUT:
            if (!data.empty()) {
                if (data[0] == '1') return "Fixed Layout";
                else if (data[0] == '0') return "Reflowable";
            }
            break;

        case EXTH_ORIENTATION_LOCK:
            if (data == "portrait") return "Portrait Only";
            else if (data == "landscape") return "Landscape Only";
            else if (data == "none") return "No Lock";
            break;

        case EXTH_RETAIL_PRICE_CURRENCY:
            if (data == "USD") return "US Dollar";
            else if (data == "EUR") return "Euro";
            else if (data == "GBP") return "British Pound";
            else if (data == "JPY") return "Japanese Yen";
            else if (data == "CNY") return "Chinese Yuan";
            break;
        }

        // 默认返回原始数据，但做适当清理
        std::string result = data;
        // 移除末尾的空字符
        while (!result.empty() && result.back() == '\0') {
            result.pop_back();
        }

        // 如果数据看起来像数字，显示数值
        if (!result.empty() && result.length() <= 8) {
            bool is_numeric = true;
            for (char c : result) {
                if (c != '\0' && !std::isdigit(static_cast<unsigned char>(c))) {
                    is_numeric = false;
                    break;
                }
            }
            if (is_numeric) {
                uint32_t num = 0;
                for (char c : result) {
                    if (c != '\0') {
                        num = num * 256 + static_cast<unsigned char>(c);
                    }
                }
                result = std::to_string(num) + " [0x" + toHexString(num) + "]";
            }
        }

        return result.empty() ? "(empty)" : result;
    }

    std::string MobiBook::getIndexTypeName(uint32_t type) const {
        switch (type) {
        case 0: return "Normal Index";
        case 2: return "Inflections Index";
        default: return "Unknown";
        }
    }

    std::string MobiBook::getEncodingNameFromCode(uint32_t encoding) const {
        switch (encoding) {
        case 1252: return "CP1252 (WinLatin1)";
        case 65001: return "UTF-8";
        default: return "Unknown";
        }
    }

    bool MobiBook::validatePalmDocHeader() const {
        return (m_palm_doc_header.compression == COMPRESSION_NONE ||
            m_palm_doc_header.compression == COMPRESSION_PALMDOC ||
            m_palm_doc_header.compression == COMPRESSION_HUFFCDIC) &&
            m_palm_doc_header.encryption_type <= 2 &&
            m_palm_doc_header.record_size > 0;
    }

    bool MobiBook::validateMobiHeader() const {
        return m_mobi_header.header_length >= 208 &&
            m_mobi_header.first_content_record < m_record_info_list.size();
    }

} // namespace mobi
