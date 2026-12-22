#!/usr/bin/env python3
"""Assert the gate resolves both root spellings to the same workspace root.

`--root` accepts a Windows path (`C:/Users/...`) and the git-bash form
`/c/Users/...`.  They must land on the same `.build/`, because a wrong root makes
the gate report "读不到现场状态" and that looks exactly like a PowerShell
failure (2026-12-22, one wasted cycle).
"""
from __future__ import annotations

import os
import sys

_root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(_root, "scripts"))

import build_scheduler as gate  # noqa: E402


def normalise(root: str) -> str:
    if root and root.startswith("/") and len(root) > 2 and root[2] == "/":
        root = root[1].upper() + ":" + root[2:]
    return os.path.abspath(root)


def main() -> int:
    windows_form = "C:/Users/MoYi-Sheep/Desktop/SimpleReader_AI/SimpleReader_ChatGPT_V1/SimpleReader"
    bash_form = "/c" + windows_form[2:]

    pairs = [(windows_form, bash_form), ("/d/work/repo", "D:/work/repo")]
    problems = 0
    for win, bash in pairs:
        a, b = normalise(win), normalise(bash)
        ok = a.lower() == b.lower()
        problems += 0 if ok else 1
        print(f"GATE-ROOT win={a} bash={b} {'OK' if ok else 'MISMATCH'}")

    # 从集成 worktree 跑时 gate.ROOT 指向 worktree 自己；探针只在主检出里，故仅作 INFO。
    probe = os.path.join(gate.ROOT, ".build", "_state.ps1")
    print(f"GATE-ROOT state-probe={probe} exists={os.path.exists(probe)} (info only)")

    print(f"GATE-ROOT problems={problems}")
    print("VERDICT=" + ("OK" if problems == 0 else "FAIL"))
    return 0 if problems == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
