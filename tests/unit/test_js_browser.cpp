// test_js_browser.cpp —— 新 JS 引擎（srjs2::JsBrowser）无头回归。
// 测试用 litehtml 容器（JsTestContainer）：字体度量走 SkiaMetrics（真实排版），
// 绘制回调 no-op（本测试断言 DOM 文本/属性/几何，不做像素断言；像素面由
// test_skia_render / app 冒烟覆盖）。零 wx、零 Book。
//
// 固化冒烟：jsdom / jsmutation / jsclick / jsoffset / jsstate / jsattr（data/tests/），
// 另覆盖 module 本地 import、动态 import、看门狗、J5 增量 reflow 状态保持。
#include "../Engine/JsBrowser.h"
#include "../Render/SkiaMetrics.h"

#include <litehtml/document.h>
#include <litehtml/document_container.h>
#include <litehtml/element.h>
#include <litehtml/html_tag.h>
#include <litehtml/master_css.h>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

static int g_fail = 0;
static int g_checks = 0;

static void check(bool ok, const char* what)
{
    ++g_checks;
    if (!ok)
    {
        ++g_fail;
        std::printf("FAIL: %s\n", what);
    }
}

// ---------------- 测试容器 ----------------
class JsTestContainer final : public litehtml::document_container {
public:
    explicit JsTestContainer(render::IMetrics* m, int w = 600, int h = 800)
        : m_(m), w_(w), h_(h) {}

    litehtml::uint_ptr create_font(const litehtml::font_description& descr,
                                   const litehtml::document*,
                                   litehtml::font_metrics* fm) override {
        return m_->create_font(descr, fm);
    }
    void delete_font(litehtml::uint_ptr hFont) override { m_->delete_font(hFont); }
    litehtml::pixel_t text_width(const char* text, litehtml::uint_ptr hFont) override {
        return m_->text_width(text, hFont);
    }
    void draw_text(litehtml::uint_ptr, const char*, litehtml::uint_ptr,
                   litehtml::web_color, const litehtml::position&,
                   const litehtml::clipping*) override {}
    litehtml::pixel_t pt_to_px(float pt) const override { return m_->pt_to_px(pt); }
    litehtml::pixel_t get_default_font_size() const override { return m_->get_default_font_size(); }
    const char* get_default_font_name() const override { return m_->get_default_font_name(); }
    void draw_list_marker(litehtml::uint_ptr, const litehtml::list_marker&,
                          const litehtml::clipping*) override {}
    void load_image(const char*, const char*, bool) override {}
    void get_image_size(const char*, const char*, litehtml::size& sz) override { sz = { 0, 0 }; }
    void draw_image(litehtml::uint_ptr, const litehtml::background_layer&,
                    const std::string&, const std::string&, const litehtml::clipping*) override {}
    void draw_solid_fill(litehtml::uint_ptr, const litehtml::background_layer&,
                         const litehtml::web_color&, const litehtml::clipping*) override {}
    void draw_linear_gradient(litehtml::uint_ptr, const litehtml::background_layer&,
                              const litehtml::background_layer::linear_gradient&,
                              const litehtml::clipping*) override {}
    void draw_radial_gradient(litehtml::uint_ptr, const litehtml::background_layer&,
                              const litehtml::background_layer::radial_gradient&,
                              const litehtml::clipping*) override {}
    void draw_conic_gradient(litehtml::uint_ptr, const litehtml::background_layer&,
                             const litehtml::background_layer::conic_gradient&,
                             const litehtml::clipping*) override {}
    void draw_borders(litehtml::uint_ptr, const litehtml::borders&,
                      const litehtml::position&, bool, const litehtml::clipping*) override {}
    void draw_combobox_marker(litehtml::uint_ptr, const litehtml::position&,
                              const litehtml::web_color&, const litehtml::clipping*) override {}
    void draw_checkbox_marker(litehtml::uint_ptr, const litehtml::position&,
                              const litehtml::web_color&, const litehtml::clipping*) override {}
    void set_caption(const char*) override {}
    void set_base_url(const char*) override {}
    void link(const std::shared_ptr<litehtml::document>&, const litehtml::element::ptr&) override {}
    void on_anchor_click(const char*, const litehtml::element::ptr&) override {}
    void on_mouse_event(const litehtml::element::ptr&, litehtml::mouse_event) override {}
    void set_cursor(const char*) override {}
    void transform_text(std::string&, litehtml::text_transform) override {}
    void import_css(std::string&, const std::string&, std::string&) override {}
    void get_viewport(litehtml::position& client) const override {
        client = { 0, 0, static_cast<float>(w_), static_cast<float>(h_) };
    }
    litehtml::element::ptr create_element(const char*, const litehtml::string_map&,
                                          const std::shared_ptr<litehtml::document>&) override {
        return nullptr;
    }
    void get_media_features(litehtml::media_features& mf) const override {
        mf.type = litehtml::media_type_screen;
        mf.width = static_cast<float>(w_);
        mf.height = static_cast<float>(h_);
    }
    void get_language(std::string& language, std::string& culture) const override {
        language = "zh"; culture = "CN";
    }

private:
    render::IMetrics* m_;
    int w_, h_;
};

// ---------------- 文档夹具 ----------------
namespace {

std::string read_text(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

litehtml::element::ptr find_by_id(const litehtml::element::ptr& root, const std::string& id)
{
    if (!root) return nullptr;
    if (const char* v = root->get_attr("id"))
        if (id == v) return root;
    for (const auto& c : root->children())
        if (auto hit = find_by_id(c, id)) return hit;
    return nullptr;
}

std::string text_of(const litehtml::element::ptr& el)
{
    std::string t;
    if (el) el->get_text(t);
    return t;
}

std::string attr_of(const litehtml::element::ptr& el, const char* name)
{
    const char* v = el ? el->get_attr(name) : nullptr;
    return v ? v : "";
}

// 一份文档 + 容器 + 度量；run() 执行初始脚本（persist），reflow_render() 走 J5 通道。
struct Doc {
    std::unique_ptr<render::IMetrics> metrics = render::create_skia_metrics();
    JsTestContainer container{ metrics.get() };
    litehtml::document::ptr doc;
    std::string html;

    bool open(const std::string& src)
    {
        html = src;
        doc = litehtml::document::createFromString(
            { html.c_str(), litehtml::encoding::utf_8 }, &container, litehtml::master_css);
        if (!doc) return false;
        doc->render(600);
        return true;
    }

    srjs2::RunResult run(const srjs2::RunOptions& opts = {})
    {
        srjs2::RunResult r;
        srjs2::run_and_persist(doc.get(), html, opts, &r);
        return r;
    }

    // J5：DOM 变更 → 同文档增量 reflow + 重排（宿主 run_js_for_adopted 同口径）。
    bool reflow_render()
    {
        if (!srjs2::reflow(doc.get())) return false;
        doc->render(600);
        return true;
    }

    litehtml::element::ptr by_id(const std::string& id) { return find_by_id(doc->root(), id); }

    ~Doc() { if (doc) srjs2::drop(doc.get()); }
};

std::string g_testdata;   // main argv[1]：data/ 目录

std::string fixture(const char* name)
{
    return read_text(g_testdata + "/tests/" + name);
}

} // namespace

// ---------------- 用例 ----------------

// jsdom.html：innerHTML 片段（class/data 属性、实体）+ insertBefore 顺序。
static void case_jsdom()
{
    Doc d;
    check(d.open(fixture("jsdom.html")), "jsdom open");
    auto r = d.run();
    check(r.ran && r.error.empty(), "jsdom scripts ran without error");
    check(r.dirty, "jsdom dirty");
    check(d.reflow_render(), "jsdom reflow");
    auto host = d.by_id("host");
    check(host && text_of(host) == "Hello inner html & more", "jsdom innerHTML text+entity");
    // 片段元素带 class/data 属性
    bool frag_attrs = false;
    if (host)
        for (const auto& c : host->children())
            if (attr_of(c, "class") == "msg" && attr_of(c, "data-k") == "v") frag_attrs = true;
    check(frag_attrs, "jsdom fragment class/data attrs");
    auto list = d.by_id("list");
    // X 是新建 li（无 id）：按标签序断言 a → X → b（文本 AXB 已由下方覆盖）。
    std::vector<std::string> seq;
    if (list)
        for (const auto& c : list->children()) {
            const std::string id = attr_of(c, "id");
            if (!id.empty()) seq.push_back(id);
            else if (text_of(c) == "X") seq.push_back("X");
        }
    check(seq.size() == 3 && seq[0] == "a" && seq[1] == "X" && seq[2] == "b",
          "jsdom insertBefore order (a X b)");
    // X 是新建 li（无 id），文本 X 且位于 a、b 之间
    std::string lt = text_of(list);
    check(lt.find('A') < lt.find('X') && lt.find('X') < lt.find('B'), "jsdom X between A and B");
}

// jsmutation.html：dataset 映射 + MutationObserver 批记录。
static void case_jsmutation()
{
    Doc d;
    check(d.open(fixture("jsmutation.html")), "jsmutation open");
    auto r = d.run();
    check(r.ran && r.error.empty(), "jsmutation ran without error");
    check(d.reflow_render(), "jsmutation reflow");
    auto s = d.by_id("s");
    check(s && attr_of(s, "data-x") == "1", "jsmutation setAttribute data-x");
    check(s && attr_of(s, "data-y") == "2", "jsmutation dataset camelCase -> data-y");
    check(s && text_of(s) == "T", "jsmutation textContent");
    auto log = d.by_id("log");
    check(log && text_of(log) == "recs=4 types=attributes,attributes,childList,childList",
          "jsmutation observer batch recs=4");
}

// jsclick.html：点击派发 + preventDefault + 状态写回；再点验证监听器仍有效（J5）。
static void case_jsclick()
{
    Doc d;
    check(d.open(fixture("jsclick.html")), "jsclick open");
    auto r = d.run();
    check(r.ran && r.error.empty(), "jsclick ran without error");
    check(!r.dirty, "jsclick initial not dirty");
    auto btn = d.by_id("btn");
    check(btn != nullptr, "jsclick btn exists");
    const bool prevented = srjs2::dispatch_click(d.doc.get(), btn);
    check(prevented, "jsclick preventDefault honored");
    check(d.reflow_render(), "jsclick reflow after click");
    check(text_of(d.by_id("btn")) == "CLICKED", "jsclick btn text CLICKED");
    check(text_of(d.by_id("log")) == "clicked", "jsclick log clicked");
    check(attr_of(d.by_id("btn"), "style").find("#4caf50") != std::string::npos,
          "jsclick style green written");
    // 第二次点击：同一引擎仍在（旧实现重建后靠重跑注册；J5 直接保留）
    const bool prevented2 = srjs2::dispatch_click(d.doc.get(), d.by_id("btn"));
    check(prevented2, "jsclick second click still prevented (engine persisted)");
}

// jsoffset.html：getBoundingClientRect / offsetWidth 真实几何。
static void case_jsoffset()
{
    Doc d;
    check(d.open(fixture("jsoffset.html")), "jsoffset open");
    auto r = d.run();
    check(r.ran && r.error.empty(), "jsoffset ran without error");
    check(d.reflow_render(), "jsoffset reflow");
    auto out = d.by_id("out");
    const std::string t = text_of(out);
    // 版心 600、body margin 20、ul 默认 padding-left 40（master CSS）→ 内容宽 520。
    int w = 0, h = 0, off = 0;
    const bool parsed = std::sscanf(t.c_str(), "rect w=%d h=%d off=%d", &w, &h, &off) == 3;
    check(parsed, "jsoffset rect text format");
    check(parsed && w == 520 && off == 520, "jsoffset width = 600 - margins 40 - ul padding 40");
    check(parsed && h > 10, "jsoffset height positive");
    check(attr_of(out, "style").find("#0a0") != std::string::npos, "jsoffset green verdict");
}

// jsstate.html：J5 核心——闭包状态跨多次 DOM 变更保持（旧序列化重建会归零）。
static void case_jsstate()
{
    Doc d;
    check(d.open(fixture("jsstate.html")), "jsstate open");
    auto r = d.run();
    check(r.ran && r.error.empty(), "jsstate ran without error");
    for (int i = 1; i <= 3; ++i)
    {
        const bool prevented = srjs2::dispatch_click(d.doc.get(), d.by_id("btn"));
        check(prevented, "jsstate click prevented");
        check(d.reflow_render(), "jsstate reflow");
        const std::string want = std::to_string(i);
        check(text_of(d.by_id("n")) == want, "jsstate counter increments (state kept)");
    }
    check(text_of(d.by_id("log")) == "- #1 #2 #3", "jsstate appended nodes accumulate");
    check(attr_of(d.by_id("btn"), "style").find("#4caf50") != std::string::npos,
          "jsstate button green after 2nd click");
}

// jsattr.html：表现性属性 hint（border/cellpadding/bgcolor/width）经 reflow 保留。
static void case_jsattr()
{
    Doc d;
    check(d.open(fixture("jsattr.html")), "jsattr open");
    auto r = d.run();
    check(r.ran && r.error.empty(), "jsattr ran without error");
    check(d.reflow_render(), "jsattr reflow");
    check(text_of(d.by_id("log")) == "mutated", "jsattr script ran");
    auto c1 = d.by_id("c1");
    check(c1 && text_of(c1) == "cell A +new", "jsattr append landed");
    // hint 进入计算样式：td bgcolor → 背景色非透明；table border → 边框宽度 > 0
    check(c1 && c1->css().get_bg().m_color.alpha > 0, "jsattr td bgcolor survives reflow");
    auto t = d.by_id("t");
    check(t && t->css().get_borders().is_visible(), "jsattr table border survives reflow");
    // td width=120 hint → 实际盒宽 120
    check(c1 && static_cast<int>(static_cast<float>(c1->get_placement().width)) == 120,
          "jsattr td width=120 survives reflow");
}

// module：外部链式 import + 内联 module + 动态 import 未命中 catch（_jsmodule.epub 固化）。
static void case_module()
{
    const std::string html =
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\"/>"
        "<script type=\"module\" src=\"scripts/main.js\"></script>"
        "<script type=\"module\">"
        "import { inlineTag } from './scripts/inline_dep.js';"
        "const p = document.querySelector('#r2');"
        "if (p) p.textContent = inlineTag + ' via inline module';"
        "</script></head><body>"
        "<p id=\"r\">PENDING</p><p id=\"r2\">PENDING</p><p id=\"r3\">PENDING</p>"
        "<script type=\"module\">"
        "import('missing/nope.js').catch(() => {"
        "  const p = document.querySelector('#r3');"
        "  if (p) p.textContent = 'missing module error handled';"
        "});"
        "</script></body></html>";
    std::map<std::string, std::string> files = {
        { "scripts/main.js",
          "import { makeMsg } from './util.js';"
          "import { common } from '../shared/common.js';"
          "const p = document.querySelector('#r');"
          "if (p) p.textContent = makeMsg('MODULE OK') + ' ' + common;" },
        { "scripts/util.js", "export function makeMsg(s){ return s + ':' + 'chained'; }" },
        { "scripts/inline_dep.js",
          "import { inlineTag } from '../shared/common.js'; export { inlineTag };" },
        { "shared/common.js",
          "export const common = '(deep)'; export const inlineTag = 'INLINE-DEP';" },
    };
    Doc d;
    check(d.open(html), "module open");
    srjs2::RunOptions ro;
    ro.resolver = [&files](const std::string& href, std::string& out) {
        const auto it = files.find(href);
        if (it == files.end()) return false;
        out = it->second;
        return true;
    };
    auto r = d.run(ro);
    check(r.ran && r.error.empty(), "module ran without error");
    check(r.dirty, "module dirty");
    check(d.reflow_render(), "module reflow");
    check(text_of(d.by_id("r")) == "MODULE OK:chained (deep)", "module chained external import");
    check(text_of(d.by_id("r2")) == "INLINE-DEP via inline module", "module inline import");
    check(text_of(d.by_id("r3")) == "missing module error handled", "module dynamic import catch");
}

// 看门狗：while(true) 在预算内中断，错误被记录，文档仍可排版。
static void case_watchdog()
{
    Doc d;
    check(d.open("<!DOCTYPE html><html><body><p id=\"p\">alive</p>"
                 "<script>while(true){}</script></body></html>"), "watchdog open");
    srjs2::RunOptions ro;
    ro.script_budget_ms = 150;
    const auto t0 = std::chrono::steady_clock::now();
    auto r = d.run(ro);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    check(r.ran, "watchdog script counted");
    check(!r.error.empty(), "watchdog interrupt recorded as error");
    check(ms < 2000, "watchdog interrupted within budget window");
    check(text_of(d.by_id("p")) == "alive", "watchdog document intact");
}

// 定时器 + DOMContentLoaded/load + 微任务：初始泵内完成。
static void case_events_timers()
{
    Doc d;
    check(d.open("<!DOCTYPE html><html><body><p id=\"p\">-</p><p id=\"q\">-</p><script>"
                 "let s = '';"
                 "document.addEventListener('DOMContentLoaded', () => { s += 'D'; });"
                 "window.addEventListener('load', () => {"
                 "  s += 'L'; document.getElementById('q').textContent = s;"
                 "});"
                 "Promise.resolve().then(() => { s += 'M'; });"
                 "setTimeout(() => { s += 'T'; document.getElementById('p').textContent = s; }, 0);"
                 "</script></body></html>"), "events open");
    auto r = d.run();
    check(r.ran && r.error.empty(), "events ran without error");
    check(d.reflow_render(), "events reflow");
    // 微任务先于 DOMContentLoaded（run_script 末 drain_jobs）；setTimeout(0) 在
    // DContentLoaded 后的泵内执行；load 最后触发并写 q。
    check(text_of(d.by_id("p")) == "MDT", "events microtask/DOMContentLoaded/timer order");
    check(text_of(d.by_id("q")) == "MDTL", "events load fired last");
}

// 语料回归：XHTML 自闭合 <script/>/<style/> 不得吞掉正文（gumbo HTML 解析兼容）。
static void case_xhtml_self_closing()
{
    Doc d;
    check(d.open("<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                 "<!DOCTYPE html><html xmlns=\"http://www.w3.org/1999/xhtml\"><head>"
                 "<title>t</title>"
                 "<script type=\"text/javascript\" src=\"x.js\"/>"
                 "<style type=\"text/css\">.k { color: #123456; }</style>"
                 "</head><body><p id=\"p\">kept text</p></body></html>"), "xhtml open");
    check(text_of(d.by_id("p")) == "kept text", "self-closing script does not swallow body");
    check(static_cast<float>(d.doc->height()) > 10.0f, "xhtml chapter has positive height");
    // 自闭合 style 同样展开；后续元素存活
    Doc d2;
    check(d2.open("<!DOCTYPE html><html><head><style/>.k{color:#123456;}</style></head>"
                  "<body><p id=\"q\">after style</p></body></html>"), "xhtml style open");
    check(text_of(d2.by_id("q")) == "after style", "self-closing style does not swallow body");
    // void 元素自闭合不受影响
    Doc d3;
    check(d3.open("<!DOCTYPE html><html><body><p>a<br/>b<img src=\"x.png\"/>c</p></body></html>"),
          "void open");
    check(static_cast<float>(d3.doc->height()) > 0.0f, "void self-closing intact");
}

// 语料回归：HTMLElement 等全局构造器存在（书内脚本做 prototype 扩展不抛 ReferenceError）。
static void case_global_ctors()
{
    Doc d;
    check(d.open("<!DOCTYPE html><html><body><p id=\"p\">-</p><script>"
                 "HTMLElement.prototype.wrap = function(x){ return x; };"
                 "var ok = (typeof HTMLElement === 'function')"
                 "  && (typeof Element === 'function')"
                 "  && (typeof Document === 'function')"
                 "  && (typeof Event === 'function')"
                 "  && (typeof window.innerWidth === 'number');"
                 "document.getElementById('p').textContent = ok ? 'CTOR-OK' : 'CTOR-MISSING';"
                 "</script></body></html>"), "ctors open");
    auto r = d.run();
    check(r.ran && r.error.empty(), "ctors script no ReferenceError");
    check(d.reflow_render(), "ctors reflow");
    check(text_of(d.by_id("p")) == "CTOR-OK", "global constructors exposed");
}

int main(int argc, char** argv)
{
    g_testdata = (argc > 1) ? argv[1] : SR_TESTDATA_DIR;
    if (!g_testdata.empty() && g_testdata.back() != '/' && g_testdata.back() != '\\')
        g_testdata += '/';

    case_jsdom();
    case_jsmutation();
    case_jsclick();
    case_jsoffset();
    case_jsstate();
    case_jsattr();
    case_module();
    case_watchdog();
    case_events_timers();
    case_xhtml_self_closing();
    case_global_ctors();

    std::printf("js_browser: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}