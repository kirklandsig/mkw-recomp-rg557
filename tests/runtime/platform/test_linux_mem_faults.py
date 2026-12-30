"""The write watch by faults (runtime/platform/linux_mem.c, built with test_linux_mem_faults.c and without userfaultfd, as on
Android): what plat_ww_before is asked, the pages that stay writable after faulting often (plat_ww_cool) and those the
kernel is writing (plat_ww_hold), which alone stay open: with every page open during any file read, the game wrote a course's
scenery under the GPU as it streamed in (RG557, 29/12/2026). Linux only.

Usage: uv run pytest tests/runtime/platform/test_linux_mem_faults.py
"""

import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[3]
CC = shutil.which("clang") or shutil.which("cc")
SWAPS = {
    "linux_mem.c": [
        ("syscall(SYS_userfaultfd,", "syscall(-1L,"),  # a kernel without it
        # the handler put in with the bare system call returns on AArch64 only (x86-64 wants a restorer)
        (
            "wf_live = !syscall(SYS_rt_sigaction, SIGSEGV, &sa, &wf_next, 8);",
            "struct sigaction s = {.sa_sigaction = wf_signal, .sa_flags = SA_SIGINFO | SA_NODEFER};"
            " (void)sa; wf_live = !sigaction(SIGSEGV, &s, NULL);",
        ),
    ],
    "linux_share.c": [  # no dma-buf needed: nothing imports it
        ('open("/dev/udmabuf", O_RDWR | O_CLOEXEC)', "dup(2)"),
        ("ioctl(dev, UDMABUF_CREATE, &c)", "((void)c, dup(s->memfd))"),
        ("(uintptr_t)addr, n, prot, MAP_SHARED", "(uintptr_t)addr, (remaps++, n), prot, MAP_SHARED"),  # counted
        ("static int64_t nshared;", "extern int remaps;\nstatic int64_t nshared;"),
    ],
}


@pytest.mark.skipif(not sys.platform.startswith("linux") or not CC, reason="Linux only, needs a C compiler")
def test_faults(tmp_path: Path) -> None:
    plat, exe = ROOT / "runtime/platform", tmp_path / "t_faults"
    for name, swaps in SWAPS.items():
        text = (plat / name).read_text(encoding="utf-8")
        for a, b in swaps:
            assert text.count(a) == 1, a
            text = text.replace(a, b)
        (tmp_path / name).write_text(text, encoding="utf-8")
    subprocess.run(
        [CC, "-O1", "-Wall", "-Werror", "-I", str(plat), "-I", str(ROOT / "runtime"), *(str(tmp_path / name) for name in SWAPS),
         str(ROOT / "tests/runtime/platform/test_linux_mem_faults.c"), "-o", str(exe)],
        check=True,
    )  # fmt: skip
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, r.stdout + r.stderr
    assert r.stdout.strip().endswith("ok")
