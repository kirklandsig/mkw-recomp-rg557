"""tools/test/replay_ab.py: the runs' order, what it reads of a replay's log and its verdict.

Usage: uv run pytest tests/tools/test/test_replay_ab.py
"""

from __future__ import annotations

import importlib.util
from pathlib import Path

SOURCE = Path(__file__).resolve().parents[3] / "tools/test/replay_ab.py"
spec = importlib.util.spec_from_file_location("replay_ab", SOURCE)
assert spec and spec.loader
ab = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ab)


def test_each_pair_starts_with_the_other_side() -> None:
    assert ab.order(3) == list("ABBAAB")


def test_verdict_with_its_noise() -> None:
    a = [10.0, 10.2, 9.9, 10.1]
    assert "B faster" in ab.verdict(a, [x - 1 + d for x, d in zip(a, (0, 0.1, -0.1, 0))])
    assert "no difference past the noise" in ab.verdict(a, [10.3, 9.8, 10.1, 9.9])
    assert "too few to judge" in ab.verdict([10.0], [9.0])


def test_reads_the_times_of_a_log() -> None:
    log = ("[host] cap: frame 1857: submits 23024.9 ms (CPU 18208.8 ms)\n"
           "[host] cap: frame 1858: submits 534.6 ms (CPU 286.0 ms)\n[host] cap: frame 1859: submits 448.1 ms (CPU 270.0 ms)\n"
           "[host] vk: GPU ms per frame by pass size and compute program at frame 1860 (all 3211.01; compute 1.74 in 119.0 "
           "dispatches); outside 3199.95; 1280x720 5.25 (11.5 passes)\n"
           "replay: f: state 7.7 s (4160 MiB of memory), 8 submits replayed in 200.0 ms, 4 presents, 0 validation errors\n")
    assert ab.times(log) == {"cpu": 278.0, "gpu": 11.06}
    assert ab.times("FATAL") == {}
