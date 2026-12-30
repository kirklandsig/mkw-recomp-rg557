"""mem_early_writer (runtime/core/memory/memory_early.c): which unfinished submission writes a range of guest memory.

Why: the game looks at a block the GPU wrote to decide what is hidden (runtime/cpu/guest_native.c grid_number). It passes
over one the GPU has yet to finish, so a writer missed here is a grid half written, and one seen where there is none makes
the game do with older data or wait. Cut out of the source with what it calls, over fake page tables: the newer and the
older writer of a page, finished ones, a neighbour in the same page, a range over two pages, a writer whose writes are not
known, and no watch at all.
Not covered: that the submits list what they write (gfx/nvn/api/nvn_api_cmd.c), and the game code that asks.

Usage: uv run pytest tests/runtime/core/memory/test_memory_early_writer.py
"""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(ROOT / "tests/_lib"))
import srccut  # noqa: E402

SOURCE = ROOT / "runtime/core/memory/memory_early.c"
HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#define PAGE 0x1000ull
#define RT_ADDRESS_LIMIT 0x10000ull
typedef int PlatMutex;
static PlatMutex frz_lock, wm_lock;
static void plat_mutex_lock(PlatMutex *m) { ++*m; }
static void plat_mutex_unlock(PlatMutex *m) { --*m; }
typedef struct { uint64_t f[2], m[2]; } WMask;
static WMask table[16], *wmask = table;
static uint64_t lastf[16], prevf[16], *mem_lastf = lastf, *mem_prevf = prevf, done_v;
static uint64_t done_now(void) { return done_v; }
static uint64_t (*mem_fence_done)(void) = done_now;
static int on = 1;
static int mem_early_on(void) { return on; }
static int mem_early_sub_bits(uint64_t p, uint64_t w, uint64_t *bits) { (void)p, (void)w, (void)bits; return 0; }
%s
static int bad;
static void is(int line, uint64_t got, uint64_t want) {
    if (got != want) bad++, printf("line %d: %llu, not %llu\n", line, (unsigned long long)got, (unsigned long long)want);
}
#define IS(a, n, want) is(__LINE__, mem_early_writer(a, n), want)
int main(void) {
    /* page 1: submission 7 writes its first 64 bytes, 6 the next; page 2: 7 writes all of it, 5 nothing known */
    lastf[1] = 7, prevf[1] = 6, table[1] = (WMask){{7, 6}, {1, 2}};
    lastf[2] = 7, prevf[2] = 5, table[2] = (WMask){{7, 0}, {~0ull, 0}};
    lastf[3] = 9, prevf[3] = 0;
    done_v = 5;
    IS(0x1000, 64, 7);
    IS(0x1040, 64, 6);
    IS(0x1080, 64, 0);        /* in their page, but nobody writes it */
    IS(0x103f, 2, 7);         /* both: the newer */
    IS(0x1080, 0x1000, 7);    /* on into page 2 */
    IS(0x3000, 16, 9);        /* what 9 writes is not known: it counts */
    IS(0x4000, 0x1000, 0);
    done_v = 6;
    IS(0x1040, 64, 0);
    IS(0x1000, 0x80, 7);
    done_v = 7;
    IS(0x1000, 0x2000, 0);
    done_v = 4;
    IS(0x2000, 8, 7);
    IS(0x1000, 0, 0);
    IS(0xf000, 0x2000, 0);    /* past the end of the guest's memory */
    if (frz_lock || wm_lock) bad++, printf("a lock is still held\n");
    wmask = 0;
    IS(0x1000, 64, 0);
    wmask = table, on = 0;
    IS(0x1000, 64, 0);
    return bad;
}
"""


HEADS = (
    "static uint64_t page_bits(",
    "static int writer_mask(",
    "static int pending_writes(",
    "uint64_t mem_early_writer(",
)


def test_the_newest_unfinished_writer(tmp_path):
    c = tmp_path / "t.c"
    c.write_text(HARNESS.replace("%s", "\n".join(srccut.function(SOURCE, h) for h in HEADS)))
    exe = tmp_path / "t"
    cc = [srccut.compiler(), "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-o", str(exe), str(c)]
    r = subprocess.run(cc, capture_output=True, text=True)
    assert not r.returncode, r.stderr
    r = srccut.run(exe)
    assert not r.returncode, r.stdout
