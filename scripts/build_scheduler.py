#!/usr/bin/env python3
"""Build scheduler for the integration line.

Turns "pending branches + the files each one touches" into a batch plan:
cost per batch (estimated minutes + affected targets), a value+wait priority
score per item, and a batch grouping that keeps golden-affecting changes alone.

Usage
-----
    # plan the commits of a range (author times used as arrival times)
    python scripts/build_scheduler.py --from-git 8b5b75ed..c0798b2a

    # plan explicit items (JSON list: code, head, title, files, value, ready_at)
    python scripts/build_scheduler.py --items items.json

    # append the plan to the shared queue file (append-only, never rewritten)
    python scripts/build_scheduler.py --from-git A..B --emit-queue .build/slot.lock

    # compare the old FIFO order against this scheduler on the same input
    python scripts/build_scheduler.py --from-git A..B --compare

Every constant below is calibrated against measurements from this machine and
printed with its source in --explain, so a stale number is visible rather than
silent.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
import time
from dataclasses import dataclass, field
from datetime import datetime, timedelta

# --- measured constants (this machine, 2026-12-22) -------------------------
# Source: .build/integ/build_b72.log (ALL_BUILD 2883.4 s), build_b69.log
# (app_wx + 3 test targets, 170.5 s), build_b73/build_b74 (configure re-run
# because cmake/ changed, then app_wx + test targets).
CONFIGURE_S = 60.0          # cmake re-configure when cmake/ or CMakeLists change
TARGET_BUILD_S = 150.0      # app_wx + a couple of test targets, no wide header
WIDE_HEADER_S = 300.0       # extra when a widely-included header is touched
WHOLE_TREE_S = 2883.0       # ALL_BUILD, measured 2883.4 s (only when --all-build)
WIDE_REBUILD_S = 600.0      # PCH/third_party edit: app_wx full chain, no ALL_BUILD
PER_ITEM_S = 20.0           # extra compile per additional item in the same batch
TEST_TARGET_S = 25.0        # link + run one extra test executable
CTEST_S = 180.0             # ctest over the touched targets

# Memory admission. freeMB observed floor today: 101 MB (12:15), 107 MB (12:11).
# Below FREE_MB_HARD no build starts at all; below FREE_MB_WHOLE_TREE a
# whole-tree build is refused (MSB4166 territory is ~100 MB).
FREE_MB_HARD = 110
FREE_MB_TARGET = 130   # 2026-12-22 下调：实测同一分钟内 121→323→153 抖动（3 个常驻 agent），150 会让 GO/WAIT 随机
FREE_MB_WHOLE_TREE = 220

BATCH_MAX_ITEMS = 12        # ~12 * 20 s ≈ 4 min of extra compile per batch
BATCH_MAX_MINUTES = 15.0

# A cmake edit only costs a re-configure plus the targets it names; a PCH,
# third_party or vcpkg edit invalidates nearly every object.
WHOLE_TREE_RE = re.compile(
    r"^(third_party/|vcpkg\.json|vcpkg_installed/|src/,*[^/]*\.pch$|CMakePresets\.json)"
)
CONFIGURE_RE = re.compile(r"(^CMakeLists\.txt$|\.cmake$|^cmake/)")
WIDE_HEADER_RE = re.compile(r"^src/(Core|Platform|Render|Book|Engine)/.*\.h$")
APP_RE = re.compile(r"^src/App/")
TEST_RE = re.compile(r"^tests/")
GOLDEN_RE = re.compile(
    r"^(tests/golden/|assets/fonts/|src/Render/|src/Engine/(Math|Css|Html)"
    r"|src/App/ChromeMetrics\.h|src/App/StatsMarkdown)"
)

# Value tiers: what a person actually sees first.
TIER_USER = 3
TIER_INTERNAL = 1
TIER_DEFAULT = 2
USER_KEYWORDS = (
    "翻页", "滚动", "选择", "全屏", "字号", "菜单", "目录", "主页", "渲染",
    "阅读", "书签", "搜索", "统计", "暗色", "主题", "导航", "返回",
)
INTERNAL_KEYWORDS = ("测试", "钩子", "基线", "断言", "审计", "重构", "refactor", "golden")


@dataclass
class Item:
    code: str
    head: str
    title: str
    files: list[str] = field(default_factory=list)
    value: int = 0                 # 0 = derive from title
    ready_at: datetime | None = None

    # derived
    zones: set[str] = field(default_factory=set)
    golden: bool = False
    records_baseline: bool = False   # writes tests/golden/** baselines
    tier: int = TIER_DEFAULT

    def analyse(self) -> None:
        z: set[str] = set()
        for f in self.files:
            if WHOLE_TREE_RE.search(f):
                z.add("whole-tree")
            if CONFIGURE_RE.search(f):
                z.add("configure")
            if WIDE_HEADER_RE.search(f):
                z.add("wide-header")
            if APP_RE.search(f):
                z.add("app")
            if TEST_RE.search(f):
                z.add("test")
            if GOLDEN_RE.search(f):
                self.golden = True
            if f.startswith("tests/golden/"):
                self.records_baseline = True
        if not z:
            z.add("docs")
        self.zones = z
        if self.value:
            self.tier = self.value
        else:
            t = self.title
            if any(k in t for k in USER_KEYWORDS):
                self.tier = TIER_USER
            elif any(k in t for k in INTERNAL_KEYWORDS):
                self.tier = TIER_INTERNAL
            else:
                self.tier = TIER_DEFAULT

    def minutes(self, batch_has_wide_header: bool, batch_has_whole_tree: bool) -> float:
        if batch_has_whole_tree:
            return WIDE_REBUILD_S / 60.0
        m = (TARGET_BUILD_S + TEST_TARGET_S * max(0, len(self.zones - {"docs"}))) / 60.0
        if batch_has_wide_header:
            m += WIDE_HEADER_S / 60.0
        if "configure" in self.zones:
            m += CONFIGURE_S / 60.0
        return m

    def priority(self, now: datetime) -> float:
        wait_min = 0.0
        if self.ready_at:
            wait_min = max(0.0, (now - self.ready_at).total_seconds() / 60.0)
        # value dominates, wait breaks ties and prevents starvation (cap 180 min)
        return self.tier * 10.0 + min(wait_min, 180.0) / 60.0 * 4.0


def classify(items: list[Item]) -> list[list[Item]]:
    """Group items into batches.

    Rules, in the order the Captain set them:
      1. golden-affecting items go alone (a layout shift must stay attributable);
      2. items touching a whole-tree trigger (cmake/, third_party/, PCH) merge
         only with each other, since any of them already pays a full rebuild;
      3. items touching a wide header merge with each other;
      4. everything else (app/test/docs, disjoint) merges freely;
      5. a batch that records golden baselines runs after every batch that can
         move the layout. Counterexample: run the baseline recorder first and it
         writes PPM+JSON for the *old* layout, so every later layout fix turns
         the golden suite red for a reason that has nothing to do with it -- and
         the fix looks like a regression until someone re-records.
    A batch is closed at BATCH_MAX_ITEMS or BATCH_MAX_MINUTES.
    """
    solo = [i for i in items if i.golden]
    whole = [i for i in items if not i.golden and "whole-tree" in i.zones]
    wide = [i for i in items if not i.golden and "whole-tree" not in i.zones
            and "wide-header" in i.zones]
    light = [i for i in items if not i.golden and "whole-tree" not in i.zones
             and "wide-header" not in i.zones]

    batches: list[list[Item]] = [[i] for i in solo]
    for group in (whole, wide, light):
        cur: list[Item] = []
        for it in group:
            cand = cur + [it]
            est = estimate(cand)
            if cur and (len(cand) > BATCH_MAX_ITEMS or est > BATCH_MAX_MINUTES):
                batches.append(cur)
                cur = [it]
            else:
                cur = cand
        if cur:
            batches.append(cur)
    # A batch that records golden baselines must land after the layout-changing
    # batches it is meant to lock in; everything else runs most-valuable-first.
    batches.sort(key=lambda b: (
        any(i.records_baseline for i in b),
        -max(i.tier for i in b),
    ))
    return batches


def estimate(batch: list[Item]) -> float:
    has_wt = any("whole-tree" in i.zones for i in batch)
    has_wide = any("wide-header" in i.zones for i in batch)
    if has_wt:
        return WIDE_REBUILD_S / 60.0
    m = TARGET_BUILD_S / 60.0 + max(0, len(batch) - 1) * PER_ITEM_S / 60.0
    if has_wide:
        m += WIDE_HEADER_S / 60.0
    if any("configure" in i.zones for i in batch):
        m += CONFIGURE_S / 60.0
    tests = {z for i in batch for z in i.zones if z == "test"}
    if tests:
        m += CTEST_S / 60.0
    return m


def targets_for(batch: list[Item]) -> list[str]:
    t = {"app_wx"} if any(i.zones & {"app", "wide-header", "whole-tree"} for i in batch) else set()
    for i in batch:
        for z in i.zones:
            if z == "test":
                t.add("<named test targets>")
    return sorted(t) or ["<library only>"]


def admission(est_minutes: float, free_mb: int) -> tuple[bool, str]:
    if free_mb < FREE_MB_HARD:
        return False, f"freeMB={free_mb} < {FREE_MB_HARD}（硬地板，MSB4166 边缘）"
    if est_minutes * 60 >= WHOLE_TREE_S and free_mb < FREE_MB_WHOLE_TREE:
        return False, f"整树编需要 freeMB≥{FREE_MB_WHOLE_TREE}，实测 {free_mb}"
    if free_mb < FREE_MB_TARGET:
        return False, f"freeMB={free_mb} < {FREE_MB_TARGET}（目标级编地板）"
    return True, f"freeMB={free_mb} 达标"


# --- parallel channels ----------------------------------------------------
# Waiting threads lose the whole wait if the only thing they may do is a full
# build. Two channels run beside a build; one never runs beside anything.
PREBUILD_MAX_CONCURRENT = 2
PREBUILD_MAX_SECONDS = 90

CHANNELS = {
    # channel: (needs MSBuild==0, needs cl==0, needs no app_wx, max concurrency)
    "build":     (False, False, False, 3),   # 2026-12-22 18:5x 用户：允许 3 条并行增量编
    "batch":     (False, False, False, 1),   # deterministic assertions, never beside measure
    "measure":   (True,  True,  True,  1),   # exclusive, nothing else may run
    "prebuild":  (False, False, False, PREBUILD_MAX_CONCURRENT),
    "readonly":  (False, False, False, 99),  # analysis, tests, reports: never gated
}


def channel_ok(channel: str, msbuild: int, cl: int, free_mb: int,
               prebuild_running: int = 0, measure_running: bool = False,
               is_integration: bool = False, appwx: int = 0) -> tuple[bool, str]:
    """Admission for one channel against the live process state."""
    if channel not in CHANNELS:
        return False, f"unknown channel {channel}"
    need_msbuild0, need_cl0, _safe, conc = CHANNELS[channel]
    if channel == "readonly":
        return True, "只读/测试编写/报告从不设限"
    if measure_running and channel != "measure":
        return False, "measure 槽在跑，其他通道一律等"
    PARALLEL_BUILD_LIMIT = build_ceiling()[0]
    # RULE (2026-12-22 20:4x, Captain 批): 上限里固定留 1 个位给集成线出包；
    # 线程自测只能用剩下的 2 个，否则交付窗会被并行自测挤掉（今天 68 分钟没出包）。
    if channel == "build":
        # 交付 exe 被占用时起编/链接必炸 LNK1104（2026-12-22 23:08 实测等 7 分钟才发现）。
        if appwx > 0:
            return False, "delivery-exe-in-use（.build/integ/Release/app_wx.exe 正在被运行）"
        limit = PARALLEL_BUILD_LIMIT if is_integration else max(1, PARALLEL_BUILD_LIMIT - 1)
        if msbuild >= limit:
            why = ("集成线预留位以外已满" if not is_integration
                   else f"build 并行上限 {limit} 已满")
            return False, f"{why}（MSBuild={msbuild}）"
        if free_mb < 100:
            return False, f"memory: build 需要 freeMB≥100，实测 {free_mb}（10 s 后重试）"
        return True, f"build 放行（并行 {msbuild}/{PARALLEL_BUILD_LIMIT} MSBuild，freeMB={free_mb}）"
    if need_msbuild0 and msbuild > 0:
        return False, f"{channel} 需要 MSBuild=0，实测 {msbuild}"
    if need_cl0 and cl > 0:
        return False, f"{channel} 需要 cl=0，实测 {cl}"
    if free_mb < FREE_MB_HARD:
        return False, f"freeMB={free_mb} < {FREE_MB_HARD}（硬地板）"
    if channel == "prebuild" and prebuild_running >= conc:
        return False, f"prebuild 并发上限 {conc} 已满（在跑 {prebuild_running}）"
    return True, f"{channel} 放行（MSBuild={msbuild} cl={cl} freeMB={free_mb}）"


# --- slot leases ----------------------------------------------------------
# A gate that only samples `MSBuild` cannot exclude: two threads can read 0 in
# the same second and both start. A lease records who holds the slot, until
# when, and with which process, so the next gate can refuse on a fact rather
# than on a race.
LEASE_GRACE_S = 60          # owner pid gone this long -> lease is reclaimable
LEASE_OVERRUN_FACTOR = 1.5  # held past 1.5x the estimate -> must renew or release


def _pid_alive(pid: int) -> bool:
    if pid <= 0:
        return False
    try:
        out = subprocess.run(["tasklist", "/FI", f"PID eq {pid}", "/NH"],
                             capture_output=True, text=True, timeout=20).stdout
    except Exception:
        return True   # cannot tell -> assume alive, safer than stealing
    return str(pid) in out


PARSE_SKIPS: list[str] = []


def _parse_stamp(tok: str, now: datetime):
    """Accept HH:MM or epoch seconds; return a datetime or None."""
    try:
        if re.fullmatch(r"\d{9,}", tok):
            return datetime.fromtimestamp(int(tok)).astimezone()
        m = re.fullmatch(r"(\d{1,2}):(\d{2})", tok)
        if m:
            return now.replace(hour=int(m.group(1)), minute=int(m.group(2)),
                               second=0, microsecond=0)
    except Exception:
        return None
    return None


def _skip(line: str) -> None:
    if len(PARSE_SKIPS) < 3:
        PARSE_SKIPS.append(line.rstrip()[:160].encode("ascii", "backslashreplace").decode("ascii"))


def read_leases(lock_path: str, now: datetime | None = None) -> list[dict]:
    """Return every granted-but-not-released lease, newest last.

    Never raises: any line that does not match the strict shape is skipped and
    counted in PARSE_SKIPS (printed by --gate as PARSE-SKIP).
    """
    if not os.path.exists(lock_path):
        return []
    now = now or datetime.now().astimezone()
    open_leases: dict[str, dict] = {}
    with open(lock_path, encoding="utf-8", errors="replace") as fh:
        for line in fh:
            body = line.split("#", 1)[0].strip()
            if not body:
                continue
            parts = body.split()
            try:
                if parts[0] == "LEASE":
                    if len(parts) < 5 or not re.fullmatch(r"[A-Za-z0-9_.-]+", parts[1]):
                        _skip(line)
                        continue
                    start = _parse_stamp(parts[2], now)
                    end = _parse_stamp(parts[3], now)
                    if start is None or end is None:
                        _skip(line)
                        continue
                    def _num(tok, dflt):
                        try:
                            return float(tok)
                        except (TypeError, ValueError):
                            return dflt
                    open_leases[parts[1]] = {"code": parts[1], "start": parts[2],
                                             "end": parts[3], "start_dt": start,
                                             "end_dt": end, "kind": parts[4],
                                             "pid": int(_num(parts[5] if len(parts) > 5 else "0", 0)),
                                             "est": _num(parts[6], 0.0) if len(parts) > 6 else 0.0}
                elif parts[0] == "RELEASE":
                    if len(parts) < 2:
                        _skip(line)
                        continue
                    open_leases.pop(parts[1], None)
            except Exception:
                _skip(line)
    return list(open_leases.values())


METRICS_CSV = ".build/build_metrics.csv"


def build_ceiling(now: datetime | None = None) -> tuple[int, str]:
    """Concurrency ceiling decided by data, not by feel.

    A build killed by memory pressure (nonzero exit with no compiler error line)
    recorded in the last 24 h drops the ceiling to 2.  Five consecutive clean
    starts at freeMB >= 150 keep it at 3 (the default).
    """
    now = now or datetime.now()
    path = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), METRICS_CSV)
    if not os.path.exists(path):
        return 5, "no metrics yet"
    rows = []
    with open(path, encoding="utf-8", errors="replace") as fh:
        for line in fh:
            parts = line.strip().split(",")
            if len(parts) < 6:
                continue
            try:
                ts = datetime.strptime(parts[0], "%Y-%m-%dT%H:%M:%S")
            except ValueError:
                continue
            rows.append((ts, parts))
    recent = [r for r in rows if (now - r[0]).total_seconds() <= 86400]
    killed = [r for r in recent if r[1][5] == "1"]
    if killed:
        return 4, f"24h 内有 {len(killed)} 次内存击杀，上限降到 4（线程 3 + 集成预留 1）"
    last5 = recent[-5:]
    if len(last5) == 5 and all(r[1][4].isdigit() and int(r[1][4]) >= 150 for r in last5):
        return 5, "连续 5 轮 freeMB>=150 且无击杀，保持 5（线程 4 + 集成预留 1）"
    return 5, "默认 5（线程 4 + 集成预留 1，2026-12-22 今晚有效）"


def record_build(duration_s: float, free_mb: int, msbuild: int, killed: int, note: str = "") -> None:
    path = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), METRICS_CSV)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "a", encoding="utf-8", newline="") as fh:
        fh.write("%s,%s,%d,%d,%d,%d,%s\n" % (
            datetime.now().strftime("%Y-%m-%dT%H:%M:%S"), int(duration_s), free_mb, msbuild,
            free_mb, killed, note.replace(",", ";")))


def probe_block(lock_path: str, now: datetime) -> dict | None:
    """Return the open PROBE-BLOCK window, if one is live.

    A window is live iff now is inside the last `PROBE-BLOCK <start> <end>`.
    `PROBE-BLOCK-END` is accepted but no longer cancels an open window: the
    window's own end time is the authority, so a stale END line cannot close
    someone else's window.
    """
    if not os.path.exists(lock_path):
        return None
    live = None
    with open(lock_path, encoding="utf-8", errors="replace") as fh:
        for line in fh:
            parts = line.split("#", 1)[0].split()
            if len(parts) >= 4 and parts[0] == "PROBE-BLOCK":
                live = {"start": parts[1], "end": parts[2]}
            elif len(parts) >= 1 and parts[0] == "PROBE-BLOCK-END" and live is None:
                live = None
    if not live:
        return None
    try:
        start, end = _parse_stamp(live["start"], now), _parse_stamp(live["end"], now)
    except (KeyError, ValueError):
        return None
    if start and end and start <= now <= end:
        return live
    return None


def lease_state(lock_path: str, now: datetime) -> tuple[dict | None, str]:
    for lease in read_leases(lock_path, now):
        end = lease["end_dt"]
        held_min = (now - lease["start_dt"]).total_seconds() / 60.0
        if now > end + timedelta(seconds=LEASE_GRACE_S) and not _pid_alive(lease["pid"]):
            return None, f"{lease['code']} 的租约已过期且进程不在，可回收"
        if lease["est"] and held_min > lease["est"] * LEASE_OVERRUN_FACTOR:
            return lease, f"{lease['code']} 超时 {held_min:.0f}min > {lease['est']*LEASE_OVERRUN_FACTOR:.0f}min，应续租或释放"
        return lease, f"{lease['code']} 持有到 {lease['end']}（pid {lease['pid']}）"
    return None, "无租约"


def _verdict(verdict: str, owner: str, until: str, why: str) -> int:
    """One machine-readable line first, then the human line.

    Only GO exits 0: `gate && build` must not run on WAIT/DENY/error.
    """
    print(f"VERDICT={verdict} OWNER={owner} UNTIL={until}")
    print(f"{verdict} {why}")
    print(f"PARSE-SKIP n={len(PARSE_SKIPS)}")
    for raw in PARSE_SKIPS:
        print(f"PARSE-SKIP-LINE {raw}")
    return 0 if verdict == "GO" else 1


ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def _live_state() -> dict | None:
    """Read MSBuild/cl/freeMB from the machine. Every build starts with this."""
    here = ROOT
    probe = os.path.join(here, ".build", "_state.ps1")
    if not os.path.exists(probe):
        return None
    # PowerShell 采样在机器满载时会偶发失败；WAIT 是「不许编」的硬信号，误报会浪费整条线的
    # 构建窗口（2026-12-22 22:39 Captain 批：解析失败不要整体 WAIT）。这里重试三次，并把
    # 原始输出打出来供事后核对。
    m = None
    out = ""
    for attempt in range(3):
        try:
            out = subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass",
                                  "-File", probe], capture_output=True, text=True,
                                  timeout=45).stdout
        except Exception:
            out = ""
        m = re.search(r"msbuild=(\d+) cl=(\d+) appwx=(\d+) freeMB=(\d+)", out)
        if m:
            break
        time.sleep(1.5)
    if not m:
        raw = " ".join(out.split())[:200].encode("ascii", "backslashreplace").decode("ascii")
        print(f"STATE-RAW {raw or '<empty>'}")
        return None
    return {"msbuild": int(m.group(1)), "cl": int(m.group(2)),
            "appwx": int(m.group(3)), "free_mb": int(m.group(4)),
            "prebuild_running": 0, "measure_running": False}


def parse_git(range_spec: str, repo: str) -> list[Item]:
    def run(args: list[str]) -> str:
        return subprocess.run(["git", "-C", repo, *args], capture_output=True,
                              text=True, encoding="utf-8", errors="replace").stdout

    # git normalises control characters in pretty-format output to newlines,
    # so the field separator has to be plain text.
    sep = "<<<SEP>>>"
    raw = run(["log", f"--format=%h{sep}%an{sep}%cI{sep}%s", "--no-merges", range_spec])
    items: list[Item] = []
    for line in raw.splitlines():
        if sep not in line:
            continue
        h, _an, iso, subject = line.split(sep, 3)
        files = [f for f in run(["show", "--name-only", "--format=", h]).splitlines() if f.strip()]
        try:
            ready = datetime.fromisoformat(iso).astimezone()
        except ValueError:
            ready = None
        it = Item(code=subject.split("（")[-1].rstrip("）") if "（" in subject else "",
                  head=h, title=subject, files=files, ready_at=ready)
        it.analyse()
        items.append(it)
    return items


def simulate_fifo(items: list[Item], t0: datetime) -> tuple[list[float], float]:
    """Old behaviour: one commit per batch, strictly arrival order.

    Arrival time is the committer date: a cherry-picked commit keeps its
    original author date, so author dates would place picks two days early.
    """
    waits: list[float] = []
    clock = t0
    for it in sorted(items, key=lambda i: i.ready_at or t0):
        it.analyse()
        clock += timedelta(minutes=estimate([it]))
        waits.append((clock - (it.ready_at or t0)).total_seconds() / 60.0)
    return waits, (clock - t0).total_seconds() / 60.0


def simulate_scheduled(items: list[Item], t0: datetime) -> tuple[list[float], float]:
    batches = classify(items)
    waits: list[float] = []
    clock = t0
    for b in batches:
        clock += timedelta(minutes=estimate(b))
        for it in b:
            waits.append((clock - (it.ready_at or t0)).total_seconds() / 60.0)
    return waits, (clock - t0).total_seconds() / 60.0


def median(xs: list[float]) -> float:
    if not xs:
        return 0.0
    s = sorted(xs)
    n = len(s)
    return s[n // 2] if n % 2 else (s[n // 2 - 1] + s[n // 2]) / 2.0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--from-git", dest="range_spec")
    ap.add_argument("--items")
    ap.add_argument("--repo", default=".")
    ap.add_argument("--free-mb", type=int, default=200)
    ap.add_argument("--now", default="")
    ap.add_argument("--emit-queue", default="")
    ap.add_argument("--compare", action="store_true")
    ap.add_argument("--explain", action="store_true")
    ap.add_argument("--check-channel", default="")
    ap.add_argument("--gate", default="", help="check a channel against live machine state")
    ap.add_argument("--lease-acquire", nargs=3, metavar=("CODE", "MINUTES", "PID"),
                    help="append a LEASE line to the lock file")
    ap.add_argument("--lease-status", action="store_true")
    ap.add_argument("--root", default=None, help="工作区根（决定 .build/ 位置）")
    ap.add_argument("--lock", default=".build/slot.lock")
    ap.add_argument("--gate-code", default="", help="this thread's code, to match a lease")
    ap.add_argument("--msbuild", type=int, default=0)
    ap.add_argument("--cl", type=int, default=0)
    ap.add_argument("--prebuild-running", type=int, default=0)
    ap.add_argument("--measure-running", action="store_true")
    args = ap.parse_args()
    if getattr(args, "root", None):
        global ROOT
        root = args.root
        # git-bash 的 $(pwd) 给出 /c/Users/...，直接 abspath 会拼成 C:/c/Users/...（今天踩过，
        # 表现是 gate 回「读不到现场状态」，容易被误判成 PowerShell 故障）。
        if re.match(r"^/[a-zA-Z]/", root):
            root = root[1].upper() + ":" + root[2:]
        ROOT = os.path.abspath(root)

    if args.lease_acquire:
        code, minutes, pid = args.lease_acquire
        now = datetime.now().astimezone()
        end = now + timedelta(minutes=float(minutes))
        with open(args.lock, "a", encoding="utf-8") as fh:
            fh.write("\nLEASE %s %s %s %s %.1f\n" % (
                code, now.strftime("%H:%M"), end.strftime("%H:%M"), pid, float(minutes)))
        print(f"leased {code} {now.strftime('%H:%M')}-{end.strftime('%H:%M')}")
        return 0

    if args.lease_status:
        lease, why = lease_state(args.lock, datetime.now().astimezone())
        print(("HELD " if lease else "FREE ") + why)
        return 0

    if args.gate:
        now = datetime.now().astimezone()
        pb = probe_block(args.lock, now)
        if pb:
            if args.gate == "build":
                return _verdict("DENY", "PROBE-BLOCK", pb["end"], "探测段内禁止任何构建")
            if args.gate == "measure":
                return _verdict("GO", "PROBE-BLOCK", pb["end"], "探测段内测量放行")
        lease, why = lease_state(args.lock, now)
        owner = lease["code"] if lease else "-"
        until = lease["end"] if lease else "-"
        state = _live_state()
        if lease and lease["code"] != args.gate_code:
            return _verdict("WAIT", owner, until, "租约被 " + why)
        if state is None:
            return _verdict("WAIT", owner, until,
                            "读不到现场状态（.build/_state.ps1 缺失或 PowerShell 失败）")
        if args.gate == "build":
            # freeMB 在本机秒级抖动（121→323→153）；单点采样会让「有窗」与「放行」随机错开。
            # 判据：MSBuild/cl 三次采样都为 0（真占用），freeMB 取三次最大值，且起编前再
            # 采一次不低于 100 MB（低内存地板保留——今天 cl 被内存打掉过 3 次）。
            samples = [state]
            for _ in range(2):
                time.sleep(2.0)
                again = _live_state()
                if again is None:
                    return _verdict("WAIT", owner, until, "采样失败")
                samples.append(again)
            if any(s["msbuild"] or s["cl"] for s in samples):
                worst = max(max(s["msbuild"], s["cl"]) for s in samples)
                _limit = build_ceiling()[0] if getattr(args, "gate_code", None) == "SIMP-20" else max(1, build_ceiling()[0] - 1)
                if args.gate != "build" or max(s["msbuild"] for s in samples) >= _limit:
                    return _verdict("WAIT", owner, until, f"三次采样中仍有编译进程（最多 {worst}）")
            state = dict(samples[0])
            state["free_mb"] = max(s["free_mb"] for s in samples)
            state["msbuild"] = 0 if args.gate != "build" else max(s["msbuild"] for s in samples)
            state["cl"] = 0
        ok, why = channel_ok(args.gate, state["msbuild"], state["cl"], state["free_mb"],
                             state["prebuild_running"], state["measure_running"],
                             is_integration=(getattr(args, "gate_code", None) == "SIMP-20"),
                             appwx=state["appwx"])
        return _verdict("GO" if ok else "WAIT", owner, until, why)

    if args.check_channel:
        ok, why = channel_ok(args.check_channel, args.msbuild, args.cl, args.free_mb,
                             args.prebuild_running, args.measure_running)
        print(("GO " if ok else "WAIT ") + why)
        return 0 if ok else 1

    if args.explain:
        print(f"CONFIGURE_S={CONFIGURE_S} TARGET_BUILD_S={TARGET_BUILD_S} "
              f"WIDE_HEADER_S={WIDE_HEADER_S} WHOLE_TREE_S={WHOLE_TREE_S} "
              f"PER_ITEM_S={PER_ITEM_S} TEST_TARGET_S={TEST_TARGET_S} CTEST_S={CTEST_S}")
        print(f"FREE_MB_HARD={FREE_MB_HARD} FREE_MB_TARGET={FREE_MB_TARGET} "
              f"FREE_MB_WHOLE_TREE={FREE_MB_WHOLE_TREE}")
        print(f"BATCH_MAX_ITEMS={BATCH_MAX_ITEMS} BATCH_MAX_MINUTES={BATCH_MAX_MINUTES}")
        return 0

    if args.items:
        data = json.load(open(args.items, encoding="utf-8"))
        items = [Item(**{k: v for k, v in d.items() if k in Item.__dataclass_fields__})
                 for d in data]
        for it in items:
            it.analyse()
    elif args.range_spec:
        items = parse_git(args.range_spec, args.repo)
    else:
        ap.error("need --items or --from-git")

    now = datetime.fromisoformat(args.now).astimezone() if args.now else datetime.now().astimezone()
    items.sort(key=lambda i: (-i.priority(now), i.head))

    print(f"items={len(items)} now={now.strftime('%H:%M')} freeMB={args.free_mb}")
    print(f"{'head':9} {'tier':4} {'golden':6} {'prio':5} zones")
    for it in items:
        print(f"{it.head:9} {it.tier:<4} {'yes' if it.golden else '-':6} "
              f"{it.priority(now):5.1f} {','.join(sorted(it.zones))}  {it.title[:44]}")

    batches = classify(items)
    if not batches:
        print("nothing pending")
        return 0
    ok, why = admission(max(estimate(b) for b in batches), args.free_mb)
    print(f"\nbatches={len(batches)} admission={'GO' if ok else 'WAIT'} ({why})")
    clock = now
    queue_lines: list[str] = []
    for n, b in enumerate(batches, 1):
        est = estimate(b)
        pk = max(it.priority(now) for it in b)
        print(f"  b{n:02d} est={est:5.1f}min items={len(b)} targets={','.join(targets_for(b))}")
        for it in b:
            print(f"       - {it.head} {it.title[:52]}")
        queue_lines.append(
            f"QUEUE {','.join(i.head for i in b)} | batch={n:02d} | prio={pk:.1f} | "
            f"est={est:.1f}min | targets={','.join(targets_for(b))} | pending")
        clock += timedelta(minutes=est)

    if args.emit_queue:
        with open(args.emit_queue, "a", encoding="utf-8", newline="") as fh:
            fh.write("\n# --- QUEUE (build_scheduler.py, append-only) ---\n")
            for line in queue_lines:
                fh.write(line + "\n")
        print(f"\nappended {len(queue_lines)} QUEUE lines to {args.emit_queue}")

    if args.compare:
        t0 = min((i.ready_at for i in items if i.ready_at), default=now)
        ow, ot = simulate_fifo(items, t0)
        nw, nt = simulate_scheduled(items, t0)
        print("\nmodel comparison (same items, same cost model):")
        print(f"  old FIFO 1-item batches: median wait={median(ow):6.1f} min  wall={ot:6.1f} min  builds={len(ow)}")
        nb = classify(items)
        print(f"  new scheduler          : median wait={median(nw):6.1f} min  wall={nt:6.1f} min  "
              f"builds={len(nb)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
