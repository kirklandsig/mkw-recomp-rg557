"""Where a storage binding's bytes come from (runtime/gfx/vk/exec/vk_exec_bind.c ssbo_info), cut from the source over a
model of the submit's copy:

- a buffer the shader only reads comes from the copy: a small storage buffer, and a uniform block a compute shader reads
  as storage. Those were read in the game's own pages, where the culling dispatches found the next frame's constants once
  the game ran beside the GPU (MKW_FENCE_EARLY, RG557, 29/12/2026).
- what the copy lacks is read in place, and vk_mem_inplace.c is told; what the shader writes never comes from the copy.

Usage: uv run pytest tests/runtime/gfx/vk/exec/test_vk_exec_ssbo_info.py
"""

from __future__ import annotations

from pathlib import Path

import pytest

import srccut

ROOT = Path(__file__).resolve().parents[5]
SOURCE = ROOT / "runtime/gfx/vk/exec/vk_exec_bind.c"

HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { void *buffer; uint64_t offset, range; } VkDescriptorBufferInfo;
#define VK_NULL_HANDLE NULL
enum { VK_MUSE_UBO, VK_MUSE_SSBO, W_SSBO_ALIGN, W_SSBO_SLOT, RUB_UBO_PTR };
typedef struct { uint64_t addr, size; } p_bind_buf;
typedef struct { int cbuf_slot, handle; } GfxShaderRes;   // handle: the slot; cbuf_slot 1: a uniform block's
typedef struct { p_bind_buf ubo[6][18], ssbo[6][16]; int eye; } VkExec;
static struct { uint64_t ubo_max, sbo_max, sbo_align; } LIM = {65536, 1 << 27, 64};
static struct { uint32_t sbuf_align; } vk_caps = {64};
static int ru_cap, in_copy;
static void limits_init(void) {}
static void ru_note_slot(int k, int st, int s) { (void)k, (void)st, (void)s; }
static void ru_note_bad(int k) { (void)k; }
static int ssbo_slot(const GfxShaderRes *r, int st, int *ubo) { (void)st; *ubo = r->cbuf_slot; return r->handle; }
static int ubo_ptr_res(const GfxShaderRes *r) { (void)r; return 0; }
static uint64_t ubo_ptr(const VkExec *ex, int st, const GfxShaderRes *r) { (void)ex, (void)st, (void)r; return 0; }
static uint64_t vk_usnap_ssbo_max(void) { return 256 << 10; }
static int find(const char *what, uint64_t a, uint64_t n, VkDescriptorBufferInfo *o) {
    if (!in_copy) return 0;
    *o = (VkDescriptorBufferInfo){"copy", a, n};
    printf("%s ", what);
    return 1;
}
static int vk_usnap_find(uint64_t a, uint64_t n, uint64_t al, VkDescriptorBufferInfo *o) { (void)al; return find("block", a, n, o); }
static int vk_usnap_find_buf(uint64_t a, uint64_t n, uint64_t al, VkDescriptorBufferInfo *o) { (void)al; return find("buffer", a, n, o); }
static int vk_st_holds(uint64_t a, uint64_t n) { (void)a, (void)n; return 0; }
static void vk_mem_in_place(uint64_t a, uint64_t n) { printf("in place %llx+%llx ", (unsigned long long)a, (unsigned long long)n); }
static int bind_range(VkExec *ex, uint64_t a, uint64_t n, uint64_t al, uint64_t max, int use, int wr, VkDescriptorBufferInfo *o) {
    (void)ex, (void)al, (void)max, (void)use, (void)wr;
    *o = (VkDescriptorBufferInfo){"live", a, n};
    return 1;
}
static void note_written(VkExec *ex, uint64_t a, uint64_t n) { (void)ex, (void)a, (void)n; }
static VkDescriptorBufferInfo zero_info(uint64_t max) { return (VkDescriptorBufferInfo){"zero", 0, max}; }
#define warn_once(...) ((void)0)

#include "ssbo.inc"

int main(int argc, char **argv) {   // UBO WRITTEN IN_COPY SIZE
    static VkExec ex;
    const int ubo = atoi(argv[1]), written = atoi(argv[2]);
    in_copy = atoi(argv[3]);
    (ubo ? ex.ubo[5] : ex.ssbo[5])[3] = (p_bind_buf){0x10040 + 0x10, strtoull(argv[4], NULL, 0)};
    const GfxShaderRes r = {ubo, 3};
    const VkDescriptorBufferInfo bi = ssbo_info(&ex, 5, &r, written);
    printf("%s %llx+%llx\n", (const char *)bi.buffer, (unsigned long long)bi.offset, (unsigned long long)bi.range);
    return argc != 5;
}
"""


@pytest.fixture(scope="module")
def exe(tmp_path_factory: pytest.TempPathFactory) -> Path:
    cut = srccut.function(SOURCE, "static VkDescriptorBufferInfo ssbo_info(")
    return srccut.build(tmp_path_factory.mktemp("ssbo"), HARNESS, {"ssbo.inc": cut})


@pytest.mark.parametrize(
    ("ubo", "written", "in_copy", "size", "says"),
    [
        (0, 0, 1, 0x100, "buffer copy 10040+110"),  # from the address rounded down, as the shader takes it
        (1, 0, 1, 0x160, "block copy 10040+170"),  # the culling's constants
        (0, 0, 1, 0x50000, "in place 10050+50000 live 10040+0"),  # larger than the copy takes; to the pool's end
        (0, 0, 0, 0x100, "in place 10050+100 live 10040+0"),  # the game has not written it for a while
        (1, 0, 0, 0x160, "in place 10050+160 live 10040+0"),
        (0, 1, 1, 0x100, "live 10040+110"),  # written: its own size, never the copy
        (1, 1, 1, 0x160, "live 10040+170"),
    ],
)
def test_where_the_bytes_come_from(exe: Path, ubo: int, written: int, in_copy: int, size: int, says: str) -> None:
    r = srccut.run(exe, str(ubo), str(written), str(in_copy), hex(size))
    assert r.returncode == 0, r.stderr
    assert r.stdout.strip() == says
