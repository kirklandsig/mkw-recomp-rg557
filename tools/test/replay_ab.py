#!/usr/bin/env python3
"""Two variants of the back end compared on captures: the picture, and the GPU's and the CPU's time with their noise.

Why: replay.sh compares a replay with its chunked self; every other comparison (a setting on and off, two binaries) was a
script of the day, 14 of them on 26/12/2026, each with its own pairs, clocks and waits: one took too few pairs and its
saving went from 0.75 to 0.5 ms when repeated. Here the runs go A B B A, with the GPU's clocks fixed, and B - A comes with
its 95 % interval over the pairs; the pictures of the first pair are compared frame by frame (dircmp.py).

A capture of few frames is noisy: `race` (4) gave +-0.9 ms of GPU over 5 pairs, 8 minutes; race2pl (82) and race4pl (70)
are the ones for a time, any for the picture (--pairs 0).

Usage: uv run tools/test/replay_ab.py CAPTURE[,CAPTURE...] --b MKW_X=1 [--a MKW_X=0] [--bin-b PATH] [--pairs 6]
       (--a and --b: settings, as many as needed; --bin-b: another build/mkw for B; --pairs 0: the pictures only)
"""

from __future__ import annotations

import argparse
import math
import os
from pathlib import Path
import re
import statistics
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/runner"))
from abstat import t95  # noqa: E402

END = re.compile(r"submits replayed in [\d.]+ ms, \d+ presents")
CPU = re.compile(r"cap: frame \d+: submits [\d.]+ ms \(CPU ([\d.]+) ms\)")
# vk_passtime.c, at the replay's end: "outside" is the loads between passes and the GPU waiting, 99 % of a short replay
GPU = re.compile(r"vk: GPU ms per frame by pass size .*?\(all ([\d.]+);.*?\); outside ([\d.]+)")


def order(pairs: int) -> list[str]:
    """A B, B A, A B...: a slow drift of the machine falls once on each side."""
    return [s for i in range(pairs) for s in ("AB" if i % 2 == 0 else "BA")]


def times(log: str) -> dict[str, float]:
    """ms per present of one replay's log: the GPU in passes and programs, the recording's CPU past the first frame (it
    loads everything)."""
    out: dict[str, float] = {}
    if not END.search(log):
        return out
    if cpu := [float(x) for x in CPU.findall(log)][1:]:
        out["cpu"] = statistics.median(cpu)
    if g := GPU.search(log):
        out["gpu"] = round(float(g[1]) - float(g[2]), 3)
    return out


def verdict(a: list[float], b: list[float]) -> str:
    """B - A over the pairs (the n-th of each side), with the 95 % interval."""
    d = [y - x for x, y in zip(a, b)]
    mean, base = statistics.fmean(d), statistics.fmean(a)
    if len(d) < 3:
        return f"A {base:.2f}, B {base + mean:.2f} ms a present ({len(d)} pairs: too few to judge)"
    half = t95(len(d) - 1) * statistics.stdev(d) / math.sqrt(len(d))
    said = f"B {'slower' if mean > 0 else 'faster'}" if abs(mean) > half else "no difference past the noise"
    return f"A {base:.2f}, B {base + mean:.2f} ms a present; B - A {mean:+.2f} +- {half:.2f} (95 %, {len(d)} pairs): {said}"


def replay(cap: Path, name: str, sets: list[str], binary: Path | None) -> str:
    env = {**os.environ, "MODES": "serial", "COMPARE": "0", "MKW_GPU_CLOCKS": os.environ.get("MKW_GPU_CLOCKS", "peak"),
           "MKW_PASS_TIMING": os.environ.get("MKW_PASS_TIMING", "1"), **dict(s.split("=", 1) for s in sets)}  # fmt: skip
    if binary:
        env["REPLAY_BIN"] = str(binary)
    r = subprocess.run(["tools/test/replay.sh", str(cap), name], cwd=ROOT, env=env, capture_output=True, text=True, check=False)
    log = cap / name / "serial.log"
    text = log.read_text(errors="replace") if log.exists() else ""
    if not END.search(text):   # the exit code alone also says that the picture differs from the game's
        sys.exit(f"replay_ab: {cap.name} {name} did not reach the end:\n{(r.stdout + r.stderr)[-1500:]}")
    return text


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("captures", help="names in build/cap or folders, with commas")
    ap.add_argument("--a", nargs="*", default=[], metavar="MKW_X=Y")
    ap.add_argument("--b", nargs="*", default=[], metavar="MKW_X=Y")
    ap.add_argument("--bin-b", type=Path)
    ap.add_argument("--pairs", type=int, default=6)
    a = ap.parse_args()
    if not a.b and not a.bin_b:
        ap.error("nothing differs: give --b or --bin-b")
    if bad := [s for s in a.a + a.b if "=" not in s]:
        ap.error(f"not NAME=VALUE: {' '.join(bad)}")
    sides = {"A": (a.a, None), "B": (a.b, a.bin_b.resolve() if a.bin_b else None)}
    for word in a.captures.split(","):
        cap = Path(word) if Path(word, "capture.zst").exists() else ROOT / "build/cap" / word
        got: dict[str, list[dict[str, float]]] = {"A": [], "B": []}
        for i, side in enumerate(order(max(1, a.pairs))):
            # the first pair's pictures stay for dircmp; the rest write over one folder
            got[side].append(times(replay(cap, f"ab-{side}" if i < 2 else "ab-more", *sides[side])))
        shown = subprocess.run(["uv", "run", "tools/imagen/dircmp.py", str(cap / "ab-A/serial"), str(cap / "ab-B/serial"),
                                "--worst", "2"], cwd=ROOT, capture_output=True, text=True, check=False).stdout  # fmt: skip
        print(f"== {cap.name}: " + " ".join(ln for ln in shown.splitlines() if "frames:" in ln or ln.startswith("worst")))
        for what in ("gpu", "cpu"):
            x, y = ([t[what] for t in got[s] if what in t] for s in "AB")
            if a.pairs and x and len(x) == len(y):
                print(f"  {what}: {verdict(x, y)}", flush=True)


if __name__ == "__main__":
    main()
