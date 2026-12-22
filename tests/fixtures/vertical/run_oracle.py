# -*- coding: utf-8 -*-
"""用本机 Edge（Chromium）无头取竖排几何，作为可比对的数字 oracle。

所有会影响结果的量都写死在这里：浏览器路径与版本、字体文件、视口、缩放比、字号与行距。
产出：.build/vertical-oracle/oracle.json（逐字矩形 + 逐列位置 + 关键元素矩形 + 截图）。

用法：
    python tests/fixtures/vertical/run_oracle.py [--keep]
"""
import html
import io
import json
import os
import re
import subprocess
import sys
import time

# ---- 固定参数（改这里就要在报告里重记一遍）--------------------------------
EDGE = r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe"
EDGE_VERSION_EXPECT = "159.0.4402.55"
FONT_FILE = r"C:/Windows/Fonts/simsun.ttc"
VIEWPORT_W = 804
VIEWPORT_H = 720
STAGE_W = 772
STAGE_H = 688
DEVICE_SCALE = 1
BASE_FONT_PX = 16
LINE_HEIGHT_PX = 24
VIRTUAL_TIME_BUDGET_MS = 1500

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "src")
REPO = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
WORK = os.path.join(REPO, ".build", "vertical-oracle")
CHAPTERS = ["ch01", "ch02", "ch03", "ch04", "ch05", "ch06"]

PROBE_JS = r"""
<script>
//<![CDATA[
(function(){
  function rectOf(r){ return [ +r.x.toFixed(2), +r.y.toFixed(2), +r.width.toFixed(2), +r.height.toFixed(2) ]; }
  function chars(){
    var out = [];
    var walker = document.createTreeWalker(document.body, NodeFilter.SHOW_TEXT, {
      acceptNode: function(node){
        var p = node.parentNode;
        while (p && p !== document.body) {
          var t = (p.tagName || '').toUpperCase();
          if (t === 'STYLE' || t === 'SCRIPT' || t === 'TITLE' || t === 'PRE') return NodeFilter.FILTER_REJECT;
          p = p.parentNode;
        }
        return NodeFilter.FILTER_ACCEPT;
      }
    });
    var n;
    while ((n = walker.nextNode())) {
      var t = n.nodeValue;
      for (var i = 0; i < t.length; i++) {
        if (/[\s\u0000]/.test(t[i])) continue;
        var r = document.createRange();
        r.setStart(n, i); r.setEnd(n, i + 1);
        var rc = r.getClientRects()[0];
        if (!rc) { out.push({ cp: t[i], code: t.charCodeAt(i), box: null }); continue; }
        var sb = document.getElementById('stage').getBoundingClientRect();
        out.push({ cp: t[i], code: t.charCodeAt(i),
                   box: [ +(rc.x - sb.x).toFixed(2), +(rc.y - sb.y).toFixed(2),
                          +rc.width.toFixed(2), +rc.height.toFixed(2) ] });
      }
    }
    return out;
  }
  function cols(list){
    var xs = [];
    list.forEach(function(c){ if (!c.box) return; var x = Math.round(c.box[0] * 100) / 100; if (xs.indexOf(x) < 0) xs.push(x); });
    xs.sort(function(a, b){ return b - a; });
    return xs;
  }
  function el(id){
    var e = document.getElementById(id); if (!e) return null;
    var r = e.getBoundingClientRect();
    var sb = document.getElementById('stage').getBoundingClientRect();
    return { id: id, box: [ +(r.x - sb.x).toFixed(2), +(r.y - sb.y).toFixed(2),
                            +r.width.toFixed(2), +r.height.toFixed(2) ],
             text: (e.textContent || "").slice(0, 40) };
  }
  window.addEventListener('load', function(){
    var cs = getComputedStyle(document.documentElement);
    var body = chars();
    var payload = {
      viewport: [window.innerWidth, window.innerHeight],
      font_loaded: document.fonts ? document.fonts.check(BASE + 'px UpSung') : null,
      writing_mode: cs.writingMode,
      text_orientation: cs.textOrientation,
      font_size: cs.fontSize,
      line_height: cs.lineHeight,
      chars: body,
      columns: cols(body),
      els: ['ch-title','para1','num13','year','ad','ruby1','rt1','ruby2','rt2','jiazhu','poem1','poem2','tbl1','long1']
             .map(el).filter(Boolean)
    };
    var pre = document.createElement('pre');
    pre.id = '__out';
    pre.style.cssText = 'position:fixed;left:-10000px;top:0;margin:0';
    pre.textContent = JSON.stringify(payload);
    document.body.appendChild(pre);
  });
})();
//]]>
</script>
""".replace("BASE", str(BASE_FONT_PX))


def edge_version():
    try:
        out = subprocess.run([EDGE, "--version"], capture_output=True, text=True, timeout=60).stdout
    except Exception as e:
        return "unknown(%r)" % (e,)
    return out.strip()


STAGE_CSS = (
    "<style>"
    "#stage{position:fixed;left:0;top:0;width:%dpx;height:%dpx;overflow:hidden;"
    "writing-mode:vertical-rl;-epub-writing-mode:vertical-rl;text-orientation:mixed;"
    "font-family:\"UpSung\",\"SimSun\",serif;font-size:%dpx;line-height:%dpx}"
    "body{margin:0;padding:0;writing-mode:horizontal-tb}"
    "</style>" % (STAGE_W, STAGE_H, BASE_FONT_PX, LINE_HEIGHT_PX)
)


def build_probe(ch):
    """把待测章节复制到工作目录，包进固定尺寸 stage，并插入探针脚本。

    stage 固定 772x688（= 804x720 视口减去 16×2 padding）并钉在 (0,0)，
    这样 DOM 几何与截图坐标同源，不受真实视口/滚动条影响。
    """
    src = io.open(os.path.join(SRC, ch + ".xhtml"), encoding="utf-8").read()
    assert "</body>" in src, ch
    assert "<body>" in src, ch
    # 必须显式声明 utf-8：.html 下 XML 声明不生效，缺 meta 会被按 GBK 解码成乱码
    probe = src.replace("</head>", '<meta charset="utf-8"/>' + STAGE_CSS + "</head>", 1)
    probe = probe.replace("<body>", '<body><div id="stage">', 1)
    probe = probe.replace("</body>", '</div>' + PROBE_JS + "\n</body>")
    dst = os.path.join(WORK, ch + ".probe.html")
    # 带 BOM 写：Edge 对 XML 声明 + doctype 组合的编码嗅探不稳，BOM 最可靠
    io.open(dst, "w", encoding="utf-8-sig", newline="\n").write(probe)
    return dst


def run_chapter(ch):
    page = build_probe(ch)
    url = "file:///" + page.replace("\\", "/")
    cmd = [EDGE, "--headless=new", "--disable-gpu", "--no-sandbox",
           "--disable-extensions", "--force-device-scale-factor=%d" % DEVICE_SCALE,
           "--window-size=%d,%d" % (VIEWPORT_W, VIEWPORT_H),
           "--virtual-time-budget=%d" % VIRTUAL_TIME_BUDGET_MS,
           "--dump-dom", url]
    # 必须以字节读再按 UTF-8 解码：text=True 会用本机 cp936 解 stdout，正文全变乱码
    r = subprocess.run(cmd, capture_output=True, timeout=180)
    dom = (r.stdout or b"").decode("utf-8", "replace")
    m = re.search(r'<pre id="__out"[^>]*>(.*?)</pre>', dom, re.S)
    if not m:
        return {"error": "no probe output",
                "stderr_tail": (r.stderr or b"").decode("utf-8", "replace")[-400:]}
    data = json.loads(html.unescape(m.group(1)))
    # 截图（同一页面、同一视口、同一缩放）：只有墨迹类断言需要
    if ch not in ("ch01", "ch02"):
        return data
    png = os.path.join(WORK, ch + ".png")
    subprocess.run([EDGE, "--headless=new", "--disable-gpu", "--no-sandbox",
                    "--force-device-scale-factor=%d" % DEVICE_SCALE,
                    "--window-size=%d,%d" % (VIEWPORT_W, VIEWPORT_H),
                    "--virtual-time-budget=%d" % VIRTUAL_TIME_BUDGET_MS,
                    "--screenshot=" + png.replace("\\", "/"), url],
                   capture_output=True, timeout=180)
    data["png"] = png if os.path.exists(png) else None
    return data


def main():
    os.makedirs(WORK, exist_ok=True)
    for f in ("style.css",):
        io.open(os.path.join(WORK, f), "w", encoding="utf-8", newline="\n").write(
            io.open(os.path.join(SRC, f), encoding="utf-8").read())
    ver = edge_version()
    out = {"pins": {"edge": EDGE, "edge_version": ver, "edge_version_expected": EDGE_VERSION_EXPECT,
                    "font_file": FONT_FILE, "viewport": [VIEWPORT_W, VIEWPORT_H],
                    "device_scale_factor": DEVICE_SCALE, "base_font_px": BASE_FONT_PX,
                    "line_height_px": LINE_HEIGHT_PX,
                    "virtual_time_budget_ms": VIRTUAL_TIME_BUDGET_MS,
                    "taken_at": time.strftime("%Y-%m-%dT%H:%M:%S")},
           "chapters": {}}
    rc = 0
    only = None
    if "--only" in sys.argv:
        only = sys.argv[sys.argv.index("--only") + 1]
    for ch in CHAPTERS:
        if only and ch != only:
            continue
        d = run_chapter(ch)
        out["chapters"][ch] = d
        n = len(d.get("chars") or [])
        print("%s: chars=%d cols=%d wm=%s font_loaded=%s%s" % (
            ch, n, len(d.get("columns") or []), d.get("writing_mode"),
            d.get("font_loaded"), "" if "error" not in d else "  ERROR " + str(d.get("error"))))
        if "error" in d:
            rc = 1
    path = os.path.join(WORK, "oracle.json")
    io.open(path, "w", encoding="utf-8").write(json.dumps(out, ensure_ascii=False, indent=1))
    print("wrote", path)
    return rc


if __name__ == "__main__":
    sys.exit(main())
