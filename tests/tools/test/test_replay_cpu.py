"""tools/test/replay_cpu.sh draws on the CPU, every core for minutes and ~10 GB: it does not start unless asked with REPLAY_CPU=1.

Usage: uv run pytest tests/tools/test/test_replay_cpu.py
"""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

pytestmark = pytest.mark.skipif(sys.platform == "win32" or not shutil.which("bash"), reason="a bash script for Linux")
SOURCE = Path(__file__).resolve().parents[3] / "tools/test/replay_cpu.sh"


def test_it_asks_to_be_asked(tmp_path: Path) -> None:
    env = {k: v for k, v in os.environ.items() if k != "REPLAY_CPU"}
    r = subprocess.run(["bash", str(SOURCE), str(tmp_path)], env=env, capture_output=True, text=True, timeout=20, check=False)
    assert r.returncode == 2 and "REPLAY_CPU=1" in r.stderr and not any(tmp_path.iterdir())
