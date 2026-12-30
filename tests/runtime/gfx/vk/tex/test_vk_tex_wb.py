"""The rows of a write-back into storage (runtime/gfx/vk/tex/vk_tex_wb.c finish_reads), cut from the source over a scripted
texture, storage and write watch.

Why: a texture may be rendered again, and that render recorded, while the copy of the one before is on its way. The rows
the runtime then writes are no write of the game's after the newer render; taken for one, that render was dropped and
the game kept reading the one before.
Covered: the newer render goes back in its turn; the game's own write in between still drops both; a texture gone
meanwhile is left alone.
Not covered: the copies themselves (record_reads) and who waits for them.

Usage: uv run pytest tests/runtime/gfx/vk/tex/test_vk_tex_wb.py
"""

from __future__ import annotations

from pathlib import Path

import srccut

ROOT = Path(__file__).resolve().parents[5]
SOURCE = ROOT / "runtime/gfx/vk/tex/vk_tex_wb.c"
UPLOAD = ROOT / "runtime/gfx/vk/tex/vk_tex_upload.c"

HARNESS = r"""
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct {
    struct { uint64_t addr; } pub;
    struct { struct { uint64_t size; } L; struct { uint32_t width, height, format; } d; } t;
    uint8_t *gpu_base, gpu_dirty;
    uint32_t gpu_gen;
    uint64_t gpu_seq;
} Tex;
typedef struct { size_t img; int nz; } Region;
typedef struct { int v; } NVNcopyRegion;
typedef struct { uint8_t texels; } TexRead;
enum { WB_SMALL = 64 << 10 };
#define wb_at_fence(d, size) ((size) <= WB_SMALL)
static uint8_t guest[0x8000];
static uint32_t page_gen[8], gen_now;   // the write watch: the generation of the last write seen on each page
static int listed = 1;
static uint64_t plat_page_size(void) { return 0x1000; }
static void mem_copy_out(void *dst, uint64_t a, uint64_t n) { memcpy(dst, guest + a, n); }
static void guest_write(uint64_t a, uint8_t v, uint64_t n) {
    memset(guest + a, v, n);
    for (uint64_t p = a >> 12; p <= (a + n - 1) >> 12; p++) page_gen[p] = ++gen_now;
}
static int vk_mem_changed(uint64_t lo, uint64_t n, uint32_t since, uint32_t *now) {
    int c = 0;
    for (uint64_t p = lo >> 12; p <= (lo + n - 1) >> 12; p++) c |= page_gen[p] > since;
    *now = ++gen_now;
    return c;
}
static const char *cfg_get(const char *k) { (void)k; return NULL; }
static void log_limited(volatile int32_t *n, const char *fmt, ...) { (void)n, (void)fmt; }
static void rt_fatal(const char *fmt, ...) { (void)fmt; abort(); }
static int still_listed(const Tex *e, uint64_t addr) { (void)e, (void)addr; return listed; }
static void image_read_rows(const Region *g, const TexRead *rd, uint8_t *buf) { if (buf) memset(buf, rd->texels, g->img); }
static int storage_texels(const void *t, const Region *g, const NVNcopyRegion *r, uint8_t *mem, int write) {
    (void)t, (void)r, (void)write;
    guest_write(0x1000, mem[0], g->img);
    return 1;
}
#include "judge.inc"
#include "finish.inc"

static void render(Tex *e) {   // gpu_written_locked's part
    e->gpu_dirty = 1, e->gpu_seq++;
    storage_rewritten(e, 0, &e->gpu_gen);
    gpu_base_note(e);
}
static WbRead *copy_of(Tex *e, uint8_t texels) {
    WbRead *w = calloc(1, sizeof *w);
    w->e = e, w->addr = e->pub.addr, w->seq = e->gpu_seq, w->g = (Region){e->t.L.size, 1}, w->rd.texels = texels;
    return w;
}
static int bad;
#define CHECK(c) do { if (!(c)) bad++, printf("line %d: %s\n", __LINE__, #c); } while (0)
int main(void) {
    Tex e = {.pub = {0x1000}, .t = {{0x3000}, {16, 16, 1}}};
    render(&e);
    WbRead *one = copy_of(&e, 1);
    render(&e);   // again, before the first is back
    WbRead *two = copy_of(&e, 2);
    finish_reads(one, 1, 1);
    CHECK(guest[0x1000] == 1 && e.gpu_dirty);
    finish_reads(two, 1, 1);
    CHECK(guest[0x1000] == 2 && guest[0x3fff] == 2 && !e.gpu_dirty);

    render(&e);
    one = copy_of(&e, 3);
    render(&e);
    two = copy_of(&e, 4);
    guest_write(0x2000, 9, 8);   // the game's own, newer than both
    finish_reads(one, 1, 1);
    finish_reads(two, 1, 1);
    CHECK(guest[0x1000] == 2 && guest[0x2000] == 9 && !e.gpu_dirty);

    render(&e);
    one = copy_of(&e, 5);
    listed = 0;
    finish_reads(one, 1, 1);
    CHECK(guest[0x1000] == 2);
    free(e.gpu_base);
    return bad;
}
"""


def test_a_newer_render_is_not_dropped_for_our_own_rows(tmp_path: Path) -> None:
    cuts = {
        "judge.inc": srccut.between(UPLOAD, "static uint64_t watch_page(void)", "// Without a write watch"),
        "finish.inc": srccut.between(SOURCE, "typedef struct {\n    Tex *e;", "static int still_listed(")
        + srccut.function(SOURCE, "static void finish_reads("),
    }
    exe = srccut.build(tmp_path, HARNESS, cuts, flags=("-std=gnu11", "-Wall", "-Werror", "-Wno-unused-function"))
    r = srccut.run(exe)
    assert not r.returncode, r.stdout
