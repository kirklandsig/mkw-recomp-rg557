"""plat_start_again (runtime/platform/linux_mem.c) keeps the program's name: run again through /proc/self/exe the game was
called "exe", and the check for a running game (`pgrep -x mkw`) did not see one started from the start screen.

Usage: uv run pytest tests/runtime/platform/test_linux_start_again.py
"""

from __future__ import annotations

import sys
from pathlib import Path

import pytest

import srccut

pytestmark = pytest.mark.skipif(not sys.platform.startswith("linux"), reason="execv and /proc")
ROOT = Path(__file__).resolve().parents[3]
SOURCE = ROOT / "runtime/platform/linux_mem.c"

HARNESS = r"""
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "cut.c"
int main(int argc, char **argv) {
    char name[64] = "";
    if (!getenv("AGAIN")) {
        setenv("AGAIN", "1", 1);
        if (argc > 2) rename(argv[2], argv[1]);   // an update put another program in its place
        return plat_start_again();
    }
    FILE *f = fopen("/proc/self/comm", "r");
    if (f && fgets(name, sizeof name, f)) printf("%d %s", argc, name);
    return 0;
}
"""


@pytest.fixture
def exe(tmp_path: Path) -> Path:
    cut = srccut.function(SOURCE, "static const char *self_path(") + "\n" + srccut.function(SOURCE, "int plat_start_again(void)")
    return srccut.build(tmp_path, HARNESS, {"cut.c": cut}, name="mkw")


def test_the_new_process_has_the_programs_name(exe: Path) -> None:
    assert srccut.run(exe, "--play").stdout == f"2 {exe.name}\n"


def test_a_replaced_program_runs_itself_not_the_new_file(exe: Path, tmp_path: Path) -> None:
    other = tmp_path / "new"
    other.write_text("#!/bin/sh\necho another\n")
    other.chmod(0o755)
    assert srccut.run(exe, str(exe), str(other)).stdout == "3 exe\n"
