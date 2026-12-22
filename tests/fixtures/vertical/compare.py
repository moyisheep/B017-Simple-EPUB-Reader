# -*- coding: utf-8 -*-
"""把 Edge oracle 的几何与本目录 expect.json 的期望值逐条比对，六章各自独立判红。

用法：
    python tests/fixtures/vertical/run_oracle.py     # 先取几何
    python tests/fixtures/vertical/compare.py        # 再判定

退出码：0 = 六章全绿；1 = 至少一章有红；2 = oracle 缺失/损坏。
"""
import io
import json
import os
import statistics
import sys

from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
WORK = os.path.join(REPO, ".build", "vertical-oracle")


def load(path):
    with io.open(path, encoding="utf-8") as f:
        return json.load(f)


def median(xs):
    return statistics.median(xs) if xs else None


def chars_of(ch):
    return ch.get("chars") or []


def group_columns(chars):
    cols = {}
    for c in chars:
        key = round(c["box"][0], 1)
        cols.setdefault(key, []).append(c)
    return cols


def ink_bbox(png, box, scale):
    """在一张截图里取 box 内的墨迹包围盒（相对 box 的 0..1 比例）。"""
    im = Image.open(png).convert("L")
    w, h = im.size
    x0 = max(0, int(round(box[0] * scale)))
    y0 = max(0, int(round(box[1] * scale)))
    x1 = min(w, int(round((box[0] + box[2]) * scale)))
    y1 = min(h, int(round((box[1] + box[3]) * scale)))
    if x1 <= x0 or y1 <= y0:
        return None
    px = im.load()
    minx, miny, maxx, maxy = x1, y1, x0, y0
    n = 0
    for y in range(y0, y1):
        for x in range(x0, x1):
            if px[x, y] < 128:
                n += 1
                minx = min(minx, x); maxx = max(maxx, x)
                miny = min(miny, y); maxy = max(maxy, y)
    if n == 0:
        return None
    bw = max(1, x1 - x0)
    bh = max(1, y1 - y0)
    return {
        "ink_px": n,
        "w_rel": (maxx - minx + 1) / float(bw),
        "h_rel": (maxy - miny + 1) / float(bh),
        "aspect": (maxx - minx + 1) / float(max(1, maxy - miny + 1)),
        "cx_rel": ((minx + maxx) / 2.0 - x0) / bw,
        "cy_rel": ((miny + maxy) / 2.0 - y0) / bh,
    }


def check(kind, spec, ch, pins):
    chs = chars_of(ch)
    scale = pins["device_scale_factor"]
    if kind == "char_advance":
        adv = []
        for _, lst in group_columns(chs).items():
            lst.sort(key=lambda c: c["box"][1])
            for a, b in zip(lst, lst[1:]):
                d = b["box"][1] - a["box"][1]
                if 0 < d < 60:
                    adv.append(d)
        got = median(adv)
        return got, abs(got - spec["expect"]) <= spec["tol"] if got else (got, False)
    if kind == "column_pitch":
        cols = ch.get("columns") or []
        dx = [cols[i] - cols[i + 1] for i in range(len(cols) - 1)]
        got = median(dx)
        return got, abs(got - spec["expect"]) <= spec["tol"] if got else (got, False)
    if kind == "punct_ink_quadrant":
        cp = spec["cp"]
        for c in chs:
            if c["cp"] == cp:
                ink = ink_bbox(ch.get("png"), c["box"], scale)
                if not ink:
                    return None, False
                ok = ink["cx_rel"] >= spec["expect"]["x_rel_min"] and ink["cy_rel"] <= spec["expect"]["y_rel_max"]
                return "cx=%.2f cy=%.2f" % (ink["cx_rel"], ink["cy_rel"]), ok
        return None, False
    if kind == "glyph_ink_aspect":
        el = None
        for e in ch.get("els") or []:
            if e["id"] == spec["el"]:
                el = e
        if not el:
            return None, False
        eb = el["box"]
        for c in chs:
            if c["cp"] == spec["cp"] and eb[0] - 1 <= c["box"][0] <= eb[0] + eb[2] + 1 and eb[1] <= c["box"][1] <= eb[1] + eb[3]:
                ink = ink_bbox(ch.get("png"), c["box"], scale)
                if not ink:
                    return None, False
                return "aspect=%.2f" % ink["aspect"], ink["aspect"] >= spec["expect"]["w_over_h_min"]
        return None, False
    if kind == "element_box":
        el = None
        for e in ch.get("els") or []:
            if e["id"] == spec["el"]:
                el = e
        if not el:
            return None, False
        b = el["box"]
        checks = []
        if "w_ge" in spec["expect"]:
            checks.append(b[2] >= spec["expect"]["w_ge"])
        if "h_16_tol" in spec["expect"]:
            checks.append(abs(b[3] - pins["base_font_px"]) <= spec["expect"]["h_16_tol"])
        return "w=%.1f h=%.1f" % (b[2], b[3]), all(checks)
    if kind == "element_size":
        el = next((e for e in (ch.get("els") or []) if e["id"] == spec["el"]), None)
        if not el:
            return None, False
        b = el["box"]
        ex = spec["expect"]
        ok = True
        if "w_max" in ex:
            ok = ok and b[2] <= ex["w_max"]
        if "h_max" in ex:
            ok = ok and b[3] <= ex["h_max"]
        if "w_max_plus" in ex:
            ok = ok and b[2] <= pins["base_font_px"] + ex["w_max_plus"]
        return "w=%.1f h=%.1f" % (b[2], b[3]), ok
    if kind == "element_relative":
        el = next((e for e in (ch.get("els") or []) if e["id"] == spec["el"]), None)
        base = next((e for e in (ch.get("els") or []) if e["id"] == spec["base"]), None)
        if not el or not base:
            return None, False
        dx = el["box"][0] - base["box"][0]
        return "dx=%.1f (rt x=%.1f base x=%.1f)" % (dx, el["box"][0], base["box"][0]), dx >= spec["expect"]["dx_min"]
    if kind == "element_columns":
        el = None
        for e in ch.get("els") or []:
            if e["id"] == spec["el"]:
                el = e
        if not el:
            return None, False
        eb = el["box"]
        xs = set()
        for c in chs:
            cxm = c["box"][0] + c["box"][2] / 2.0
            cym = c["box"][1] + c["box"][3] / 2.0
            if eb[0] - 1 <= cxm <= eb[0] + eb[2] + 1 and eb[1] - 1 <= cym <= eb[1] + eb[3] + 1:
                xs.add(round(c["box"][0], 0))
        got = len(xs)
        return got, got == spec["expect"]
    if kind == "chapter_columns_at_least":
        got = len(ch.get("columns") or [])
        return got, got >= spec["expect"]
    if kind == "no_overflow":
        worst = max((c["box"][1] + c["box"][3]) for c in chs) if chs else 0
        return "max_bottom=%.1f" % worst, worst <= spec["expect"] + spec["tol"]
    return None, False


def main():
    op = os.path.join(WORK, "oracle.json")
    if not os.path.exists(op):
        print("MISSING oracle.json — run run_oracle.py first")
        return 2
    oracle = load(op)
    expect = load(os.path.join(HERE, "expect.json"))
    pins = oracle["pins"]
    print("pins: edge=%s (expect %s) font=%s viewport=%sx%s scale=%s" % (
        pins["edge_version"], pins["edge_version_expected"], pins["font_file"],
        pins["viewport"][0], pins["viewport"][1], pins["device_scale_factor"]))
    if pins["edge_version_expected"] not in pins["edge_version"]:
        print("WARN: Edge 版本与钉住的不一致（%s != %s），几何可能不可比" % (
            pins["edge_version"], pins["edge_version_expected"]))
    red = 0
    for chname, spec in expect["chapters"].items():
        ch = oracle["chapters"].get(chname) or {}
        print("\n== %s  %s" % (chname, spec.get("goal", "")))
        if "error" in ch:
            print("  RED  oracle 无输出：%s" % ch["error"])
            red += 1
            continue
        if not chars_of(ch):
            print("  RED  零字符（空断言不算绿）")
            red += 1
            continue
        nulls = sum(1 for c in chars_of(ch) if not c.get("box"))
        if nulls:
            print("  NOTE box:null = %d/%d 个字符没有矩形（探针疑似漏字，不为绿作证）" % (nulls, len(chars_of(ch))))
        bad = 0
        for a in spec["assertions"]:
            got, ok = check(a["kind"], a, ch, pins)
            print("  %-4s %-26s [%-8s] got=%s expect=%s  [%s]" % (
                "PASS" if ok else "RED", a["id"], a.get("source_kind", "?"), got,
                json.dumps(a.get("expect"), ensure_ascii=False), a["source"][:40]))
            if not ok:
                bad += 1
        for n in spec.get("no_oracle") or []:
            print("  ---- %-26s 无 oracle（按规范人工判）：%s" % (n["id"], n["note"][:60]))
        if bad:
            red += 1
    print("\nSUMMARY %s" % ("ALL GREEN (6/6)" if red == 0 else "RED chapters=%d/6" % red))
    return 0 if red == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
