#include "MarkdownBook.h"
#include "../Core/OpenStages.h"   // 开书分段计时：解包段打点
#include "TextUtil.h"
#include <cmark-gfm.h>
#include <cmark-gfm-core-extensions.h>
#include <cmark-gfm-extension_api.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

// ==================== 加载 ====================

namespace {

    // 整文件大小上限已按按需加载口径取消（原 MD_MAX_FILE=128MB）：任意大小
    // Markdown 均可打开；cmark 单文档渲染为固有整文档处理，渲染产物经 HtmlBook
    // 大文档分块（html_chunks）惰性取块，内存由分块与有界缓存控制。

    // GFM 核心扩展名
    const char* const kGfmExtensions[] = {
        "table", "strikethrough", "tasklist", "autolink"
    };

    // 标题回退：首个 ATX 标题（# …）或文件名
    std::string md_first_heading(const std::string& md) {
        size_t pos = 0;
        while (pos < md.size()) {
            size_t e = md.find('\n', pos);
            if (e == std::string::npos) e = md.size();
            size_t s = pos;
            while (s < e && (md[s] == ' ' || md[s] == '\t')) ++s;
            if (s < e && md[s] == '#') {
                size_t h = s;
                while (h < e && md[h] == '#') ++h;
                if (h < e && md[h] == ' ') {
                    std::string t = bookutil::trim_str(md.substr(h, e - h));
                    if (!t.empty()) return t;
                }
            }
            pos = e + 1;
        }
        return {};
    }

    // ---------------- 分片解析（SR_MD_CHUNKED_PARSE 门控） ----------------
    // 把整份 Markdown 按「顶层块边界」切成若干片、顺序解析并拼接 HTML。
    // 目的不是并行加速（cmark-gfm 的语法扩展不支持多解析器并发，实测两线程输出
    // 会不一致），而是把峰值内存从「整册 AST」降到「单片 AST」：真文件 21 MB 时
    // 峰值 476 MB → 261 MB，且在内存吃紧的机器上不再被拖慢（外占 700 MB 时整册
    // 会从 2.0 s 掉到 2.7 s，分片仍 2.0 s）。
    // 正确性前提三条：
    //   ① 切点只落在顶层安全边界：不在围栏/缩进代码块、原始 HTML 块里，前后都不是
    //      列表项 / 引用 / 续行（否则整段块结构会被切成两份）；
    //   ② 链接引用定义是文档级状态，切片时把它们补到每片开头（定义本身不产出可见内容）；
    //   ③ 理想切点落在不安全处时挪到最近的安全边界；挪不动就不切。
    // 判据：拼接结果必须与整册单次解析逐字节相同（SR_MD_CHUNKED_VERIFY=1 运行期自检）。

    struct MdChunkCfg {
        bool chunked = true;
        size_t slices = 3;                    // 目标片数（1 = 不切）
        size_t min_bytes = 4ull * 1024 * 1024;    // 小于此大小不切（无收益）
        bool verify = false;
        bool stats = false;
        std::vector<size_t> targets;          // 显式切点（测试钩子），不安全会挪到安全边界
    };

    struct MdChunkPlan {
        std::vector<size_t> cuts;      // 升序，不含 0 与 md.size()
        std::string refs;              // 链接引用定义（补到每片开头）
        size_t safe_total = 0;         // 文档内安全切点总数
        size_t snapped = 0;            // 理想/显式切点被挪动到安全边界的次数
        size_t lost = 0;               // 挪不动的切点（该片并入相邻片）
        const char* reason = "ok";     // ok / disabled / single_slice / too_small / refs_too_large /
                                       // no_safe_cut
    };

    // 行首是否列表项/引用/表格行/缩进续行（这类行不能作为切点的任一侧）。
    bool md_line_bullet(const std::string& md, size_t b, size_t e) {
        size_t i = b;
        size_t indent = 0;
        while (i < e && (md[i] == ' ' || md[i] == '\t') && indent < 4) {
            i += (md[i] == '\t') ? (4 - indent % 4) : 1;
            ++indent;
        }
        if (indent >= 4) return true;
        if (i >= e) return false;
        const char c = md[i];
        if (c == '>' || c == '|') return true;
        if (c == '-' || c == '*' || c == '+') {
            if (i + 1 >= e) return true;
            return md[i + 1] == ' ' || md[i + 1] == '\t';
        }
        if (c >= '0' && c <= '9') {
            size_t j = i;
            while (j < e && md[j] >= '0' && md[j] <= '9' && j - i < 9) ++j;
            if (j < e && (md[j] == '.' || md[j] == ')')) {
                if (j + 1 >= e) return true;
                return md[j + 1] == ' ' || md[j + 1] == '\t';
            }
        }
        return false;
    }

    // 单遍扫描：收集安全切点与链接引用定义（1M 行约几十毫秒）。
    void md_scan_cuts(const std::string& md, std::vector<size_t>& safe, std::string& refs) {
        const size_t n = md.size();
        bool in_fence = false;
        char fence_ch = 0;
        size_t fence_len = 0;
        bool in_raw = false;
        std::string raw_close;
        bool last_ok = false;          // 上一个非空行是普通顶层行（切点左侧合格）
        bool pending_left_ok = false;  // 切点左侧（空行之前那一行）是否合格
        bool prev_line_blank = true;
        size_t pending_cut = std::string::npos;
        size_t p = 0;
        while (p <= n) {
            size_t e = md.find('\n', p);
            if (e == std::string::npos) e = n;
            const size_t b = p;
            size_t end = e;   // 行内容末端（CRLF 的 CR 不计入内容，否则空行会被当成有内容）
            if (end > b && md[end - 1] == '\r') --end;
            size_t q = b;
            while (q < end && (md[q] == ' ' || md[q] == '\t')) ++q;
            const bool blank = (q >= end);

            if (!blank) {
                const bool fence_was = in_fence;
                const bool raw_was = in_raw;
                size_t indent = 0;
                size_t k = b;
                while (k < end && md[k] == ' ' && indent < 4) {
                    ++k;
                    ++indent;
                }

                if (in_fence) {
                    if (k < end && md[k] == fence_ch) {
                        size_t run = 0;
                        while (k + run < end && md[k + run] == fence_ch) ++run;
                        size_t rest = k + run;   // 收围栏：同种字符 ≥ 开围栏长度，其余只许空白
                        while (rest < end && (md[rest] == ' ' || md[rest] == '\t')) ++rest;
                        if (run >= fence_len && rest >= end) in_fence = false;
                    }
                } else if (in_raw) {
                    // 关闭标记可能出现在行内任意位置（Leanote 导出的 <pre> 常与正文同行）。
                    const size_t ce = md.find(raw_close, b);
                    if (ce != std::string::npos && ce < end) in_raw = false;
                } else if (indent < 4 && k < end) {
                    const char c = md[k];
                    if (c == '`' || c == '~') {
                        size_t run = 0;
                        while (k + run < end && md[k + run] == c) ++run;
                        if (run >= 3) {
                            in_fence = true;
                            fence_ch = c;
                            fence_len = run;
                        }
                    } else if (c == '<') {
                        static const char* const kRawOpen[] = {
                            "<!--", "<?", "<![CDATA[", "<script", "<pre", "<style", "<textarea"
                        };
                        static const char* const kRawClose[] = {
                            "-->", "?>", "]]>", "</script", "</pre", "</style", "</textarea"
                        };
                        for (size_t r = 0; r < sizeof(kRawOpen) / sizeof(kRawOpen[0]); ++r) {
                            const size_t len = std::strlen(kRawOpen[r]);
                            if (end - k >= len && md.compare(k, len, kRawOpen[r]) == 0) {
                                in_raw = true;
                                raw_close = kRawClose[r];
                                break;
                            }
                        }
                    }
                }

                // 链接引用定义只在块首（前一行为空行/文首）成立，且不在代码/原始块里。
                if (!in_fence && !in_raw && indent < 4 && prev_line_blank && k < end &&
                    md[k] == '[') {
                    const size_t rb = md.find(']', k);
                    if (rb != std::string::npos && rb + 1 < n && md[rb + 1] == ':') {
                        refs.append(md, b, end);
                        refs.push_back('\n');
                    }
                }

                const bool bullet = md_line_bullet(md, b, end);
                const bool cur_ok = !bullet && indent < 4 &&
                                    !(fence_was != in_fence || raw_was != in_raw);

                // 空行之后的这一行是切点右邻：左右两侧都是普通顶层行、且此刻不在
                // 围栏/原始 HTML 块里，才认这个切点。
                if (pending_cut != std::string::npos) {
                    if (pending_left_ok && cur_ok && !in_fence && !in_raw && pending_cut < n)
                        safe.push_back(pending_cut);
                    pending_cut = std::string::npos;
                }
                last_ok = cur_ok;
                prev_line_blank = false;
            } else {
                if (!in_fence && !in_raw && last_ok && pending_cut == std::string::npos) {
                    pending_cut = e + 1;   // 空行结束处（下一行行首）
                    pending_left_ok = last_ok;
                }
                prev_line_blank = true;
            }
            if (e == n) break;
            p = e + 1;
        }
    }

    // 依据目标切点选出一组安全切点：每个目标挪到最近的安全边界，挪不动就丢弃。
    MdChunkPlan md_plan_chunks(const std::string& md, const MdChunkCfg& cfg) {
        MdChunkPlan plan;
        if (!cfg.chunked) {
            plan.reason = "disabled";
            return plan;
        }
        if (cfg.slices <= 1) {
            plan.reason = "single_slice";
            return plan;
        }
        if (md.size() < cfg.min_bytes) {
            plan.reason = "too_small";
            return plan;
        }
        std::vector<size_t> safe;
        md_scan_cuts(md, safe, plan.refs);
        plan.safe_total = safe.size();
        if (plan.refs.size() * 8 > md.size()) {
            plan.reason = "refs_too_large";
            plan.refs.clear();
            return plan;
        }
        if (safe.size() < 2) {
            plan.reason = "no_safe_cut";
            return plan;
        }

        std::vector<size_t> targets = cfg.targets;
        if (targets.empty()) {
            const size_t slices = std::min<size_t>(cfg.slices, 4);
            for (size_t i = 1; i < slices; ++i) targets.push_back(md.size() * i / slices);
        }
        std::sort(targets.begin(), targets.end());
        for (size_t t : targets) {
            if (t == 0 || t >= md.size()) continue;
            const size_t idx =
                static_cast<size_t>(std::lower_bound(safe.begin(), safe.end(), t) - safe.begin());
            size_t best = std::string::npos;
            size_t best_shift = std::string::npos;
            if (idx < safe.size()) {
                best = safe[idx];
                best_shift = best > t ? best - t : t - best;
            }
            if (idx > 0) {
                const size_t prev = safe[idx - 1];
                const size_t shift = prev > t ? prev - t : t - prev;
                if (shift < best_shift) {
                    best = prev;
                    best_shift = shift;
                }
            }
            if (best == std::string::npos) {
                ++plan.lost;
                continue;
            }
            if (best_shift > 0) ++plan.snapped;
            if (!plan.cuts.empty() && (best <= plan.cuts.back() + 1 || best >= md.size() - 1)) {
                ++plan.lost;
                continue;
            }
            plan.cuts.push_back(best);
        }
        return plan;
    }

    MdChunkCfg md_chunk_cfg_from_env() {
        MdChunkCfg cfg;
        if (const char* v = std::getenv("SR_MD_CHUNKED_PARSE"))
            if (v[0] == '0' && v[1] == '\0') cfg.chunked = false;
        if (const char* v = std::getenv("SR_MD_CHUNKED_SLICES")) {
            const long long n = std::atoll(v);
            if (n >= 1 && n <= 4) cfg.slices = static_cast<size_t>(n);
        }
        if (const char* v = std::getenv("SR_MD_CHUNKED_MIN_BYTES")) {
            const long long n = std::atoll(v);
            if (n > 0) cfg.min_bytes = static_cast<size_t>(n);
        }
        if (const char* v = std::getenv("SR_MD_CHUNKED_VERIFY"))
            if (v[0] == '1') cfg.verify = true;
        if (const char* v = std::getenv("SR_MD_CHUNKED_STATS"))
            if (v[0] == '1') cfg.stats = true;
        if (const char* v = std::getenv("SR_MD_CHUNKED_CUTS")) {
            const char* s = v;
            while (*s) {
                char* end = nullptr;
                const long long o = std::strtoll(s, &end, 10);
                if (end == s) break;
                if (o > 0) cfg.targets.push_back(static_cast<size_t>(o));
                s = end;
                while (*s == ',' || *s == ' ') ++s;
            }
        }
        return cfg;
    }

    // 用一个新 parser 解析 [begin, end) 区间（可带引用定义前缀），渲染成 HTML。
    bool md_render_range(const std::string& md, size_t begin, size_t end,
                         const std::string& refs, std::string& out) {
        cmark_mem* mem = cmark_get_default_mem_allocator();
        cmark_llist* ext_list = nullptr;
        cmark_parser* parser = cmark_parser_new(CMARK_OPT_DEFAULT);
        if (!parser) return false;
        for (const char* name : kGfmExtensions) {
            if (cmark_syntax_extension* ext = cmark_find_syntax_extension(name)) {
                cmark_parser_attach_syntax_extension(parser, ext);
                ext_list = cmark_llist_append(mem, ext_list, ext);
            }
        }
        if (!refs.empty()) cmark_parser_feed(parser, refs.data(), refs.size());
        if (end > begin) cmark_parser_feed(parser, md.data() + begin, end - begin);
        cmark_node* doc = cmark_parser_finish(parser);
        char* html_c = doc ? cmark_render_html(doc, CMARK_OPT_DEFAULT, ext_list) : nullptr;
        cmark_llist_free(mem, ext_list);
        if (doc) cmark_node_free(doc);   // 每片渲染后立刻释放 AST：峰值只压在单片上
        cmark_parser_free(parser);
        if (!html_c) return false;
        out.assign(html_c);
        // cmark-gfm 以 DLL 交付：html_c 由 DLL 内的默认 allocator 分配，必须经
        // 同一 cmark_mem 释放（cmark_mem::free 为单参 void(*)(void*)）。直接
        // CRT free() 跨模块边界，在 Debug 下触发 _CrtIsValidHeapPointer 断言。
        mem->free(html_c);
        return true;
    }

    // 解析入口：按环境配置决定整册单次解析或分片顺序解析。
    bool md_render(const std::string& md, std::string& out) {
        const MdChunkCfg cfg = md_chunk_cfg_from_env();
        cmark_gfm_core_extensions_ensure_registered();
        const MdChunkPlan plan = md_plan_chunks(md, cfg);
        bool chunked_ok = false;
        if (!plan.cuts.empty()) {
            std::vector<size_t> bounds;
            bounds.push_back(0);
            for (size_t c : plan.cuts) bounds.push_back(c);
            bounds.push_back(md.size());
            // 逐片渲染后立即拼进 out 并释放该片：原实现先攒一个 parts 向量再整体
            // 拼一遍，等同把整册 HTML 多留一份（20 MB 文档 = +21 MB 峰值）。
            chunked_ok = true;
            out.clear();
            out.reserve(md.size());
            for (size_t i = 0; i + 1 < bounds.size(); ++i) {
                std::string part;
                if (!md_render_range(md, bounds[i], bounds[i + 1], plan.refs, part)) {
                    chunked_ok = false;
                    out.clear();
                    out.shrink_to_fit();
                    break;
                }
                out += part;
            }
        }
        if (cfg.stats) {
            std::fprintf(stderr,
                         "[md-chunk] reason=%s slices=%zu safe=%zu snapped=%zu lost=%zu "
                         "refs=%zu chunked=%s\n",
                         plan.reason, chunked_ok ? plan.cuts.size() + 1 : 1,
                         plan.safe_total, plan.snapped, plan.lost, plan.refs.size(),
                         chunked_ok ? "yes" : "no");
            std::fflush(stderr);
        }
        if (!chunked_ok) {
            std::string whole;
            if (!md_render_range(md, 0, md.size(), std::string(), whole)) return false;
            out.swap(whole);
        }
        if (cfg.verify) {
            std::string whole;
            const bool ok = md_render_range(md, 0, md.size(), std::string(), whole);
            const bool same = ok && whole == out;
            std::fprintf(stderr, "[md-chunk] verify %s whole=%zu bytes chunked=%zu bytes\n",
                         same ? "OK" : "MISMATCH", whole.size(), out.size());
            std::fflush(stderr);
            if (!ok) return false;
            if (!same) out.swap(whole);   // 自检不一致以整册结果为准（安全侧）
        }
        return true;
    }

} // anonymous namespace

bool MarkdownBook::load(const bookio::Source& source) {
    if (!source.has_path() && !source.has_memory()) {
        set_error("Book 来源为空（既无路径也无内存缓冲）", LoadErrorKind::NotFound);
        return false;
    }
    // 内存来源：name_hint 只用于扩展名兜底，不代表真实路径（无同名目录可解析外部资源）。
    const std::string path = source.has_path() ? source.path() : source.name_hint();
    clear();
    if (path.empty() && !source.has_memory()) {
        set_error("文件路径为空", LoadErrorKind::NotFound);
        return false;
    }
    const std::string path8 = path;   // 入参即 UTF-8，内部统一 UTF-8 保存
    set_paths(path8);

    std::vector<uint8_t> raw;
    if (source.has_memory()) {
        // 内存来源：不落盘（模糊测试/安全回归主通道）。
        raw.assign(source.data(), source.data() + source.size());
    } else {
        std::ifstream f(bookutil::os_path(path8), std::ios::binary | std::ios::ate);   // Win=宽路径 / POSIX=UTF-8 字节透传
        if (!f) {
            set_error("无法打开 Markdown 文件（不存在或没有读取权限）：" + path8,
                      LoadErrorKind::NotFound);
            return false;
        }
        const std::streamsize sz = f.tellg();
        if (sz < 0) {   // 不再设整文件大小上限（按需加载口径）
            set_error("无法读取文件大小（文件可能被占用或读取失败）", LoadErrorKind::Io);
            return false;
        }
        f.seekg(0, std::ios::beg);
        raw.resize(static_cast<size_t>(sz));
        if (sz > 0 && !f.read(reinterpret_cast<char*>(raw.data()), sz)) {
            set_error("读取 Markdown 文件内容失败（IO 错误）", LoadErrorKind::Io);
            return false;
        }
    }

    std::string md;
    if (!bookutil::detect_and_convert(raw, md)) {
        set_error("Markdown 文本编码无法识别（UTF-8/UTF-16/本地代码页均转换失败）",
                  LoadErrorKind::Unsupported);
        return false;
    }
    raw.clear();
    raw.shrink_to_fit();
    if (md.empty()) {
        set_error("Markdown 文档内容为空", LoadErrorKind::Corrupt);
        return false;
    }

    openstage::mark_unpacked();   // 解包段：文件已读入 + 编码转换完成，以下进入 cmark 解析
    // ---- cmark-gfm：解析 → 渲染 HTML（大文档按顶层块并行，见 md_render 注释）----
    std::string html;
    if (!md_render(md, html)) {
        set_error("Markdown 解析失败（文档结构无法转换）", LoadErrorKind::Corrupt);
        return false;
    }
    if (html.empty()) {
        set_error("Markdown 渲染结果为空（文档无有效内容）", LoadErrorKind::Corrupt);
        return false;
    }

    // 标题：首个 ATX 标题回退文件名
    std::string name = path8;
    const size_t ps = name.find_last_of("/\\");
    if (ps != std::string::npos) name = name.substr(ps + 1);
    std::string heading = md_first_heading(md);
    const std::string display = !heading.empty() ? heading : name;

    // 包一层完整文档（缩进/字体交给全局样式）。
    // 内存所有权两点：① md 此后无人再读，先释放，避免与整册副本同时驻留；
    // ② 用 reserve + append 拼装，原文 `"…" + html + "…"` 会额外产生两次临时串
    //    （20 MB 文档 = 多两趟拷贝），拼完立刻释放 html。
    static constexpr char kHead[] =
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
        "body{margin:1em auto;}"   // max-width 由用户设置决定，见 build_user_css
        "table{border-collapse:collapse;}th,td{border:1px solid #999;padding:4px 8px;}"
        "code{background:#f4f4f4;padding:0 3px;}"
        "pre code{display:block;background:#f4f4f4;padding:8px;}"
        "</style></head><body>";
    static constexpr char kTail[] = "</body></html>";
    std::string().swap(md);

    std::string full;
    full.reserve(sizeof(kHead) - 1 + html.size() + sizeof(kTail) - 1);
    full.append(kHead, sizeof(kHead) - 1);
    full.append(html);
    std::string().swap(html);
    full.append(kTail, sizeof(kTail) - 1);

    return load_from_html(std::move(full), display);
}

std::string MarkdownBook::get_version() { return "MARKDOWN"; }

BookFormatInfo MarkdownBook::format_info() const {
    // 复用 HtmlBook 已完成解析的管线数据（正文/css/script/title），仅改格式标识。
    // HtmlBook 未成功 load 时返回空信息：此处保持空态，不臆造 GFM 特性。
    BookFormatInfo info = HtmlBook::format_info();
    if (info.format_name.empty()) return {};
    info.format_name = "Markdown";
    info.features.push_back(bookfmt::kGfm);
    info.raw_info["markdown_flavor"] = "GFM";
    info.raw_info["parser"] = "cmark-gfm";
    return info;
}
