"""BC1 blocks written as ASTC 4x4 (runtime/gfx/vk/tex/vk_astc_bc1.c), decoded again by the project's own ASTC decoder
(runtime/gfx/nvn/tex/tex_astc.c) and held against the BC1 palette: every colour within 2 of 255, sRGB or not, alpha exact, for blocks
of four colours, of three, with transparent texels and with two equal ends.

Usage: uv run pytest tests/runtime/gfx/vk/tex/test_vk_astc_bc1.py
"""

from __future__ import annotations

from pathlib import Path
import subprocess

import pytest

import srccut

ROOT = Path(__file__).resolve().parents[5]

HARNESS = r"""
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef __clang__
static uint64_t bitreverse(uint64_t x) {
    uint64_t r = 0;
    for (int i = 0; i < 64; i++) r |= (x >> i & 1) << (63 - i);
    return r;
}
#define __builtin_bitreverse64 bitreverse
#endif
bool astc_decode_block(const uint8_t block[16], uint32_t bw, uint32_t bh, bool srgb, uint8_t *out);
bool astc_block_alpha_one(const uint8_t block[16], uint32_t bw, uint32_t bh);
void astc_decode_ldr(const uint8_t *blocks, uint32_t width, uint32_t height, uint32_t bw, uint32_t bh, bool srgb, uint8_t *out);
#include "bc1.inc"
#include "astc.inc"

// The block's 16 texels as RGBA8, from BC1's definition.
static void decode(const uint8_t b[8], int px[16][4]) {
    const int c0 = b[0] | b[1] << 8, c1 = b[2] | b[3] << 8;
    int p[4][4] = {{0}};
    for (int k = 0; k < 2; k++) {
        const int c = k ? c1 : c0, r = c >> 11, g = c >> 5 & 63, l = c & 31;
        p[k][0] = r << 3 | r >> 2, p[k][1] = g << 2 | g >> 4, p[k][2] = l << 3 | l >> 2, p[k][3] = 255;
    }
    for (int j = 0; j < 4; j++) {
        p[2][j] = c0 > c1 ? (2 * p[0][j] + p[1][j] + 1) / 3 : (p[0][j] + p[1][j] + 1) / 2;
        p[3][j] = c0 > c1 ? (p[0][j] + 2 * p[1][j] + 1) / 3 : 0;
    }
    for (int i = 0; i < 16; i++) memcpy(px[i], p[b[4 + i / 4] >> 2 * (i % 4) & 3], sizeof px[i]);
}

int main(int argc, char **argv) {
    const int kind = argc > 1 ? atoi(argv[1]) : 0;   // 0 four colours, 1 three, 2 three and transparent, 3 equal ends
    int worst = 0, alpha = 0, seen = 0;
    srand(1);
    for (int n = 0; n < 60000; n++) {
        uint8_t b[8], out[16], got[64];
        for (int i = 0; i < 8; i++) b[i] = (uint8_t)(rand() >> 7);
        if (kind == 3) b[2] = b[0], b[3] = b[1];
        const int c0 = b[0] | b[1] << 8, c1 = b[2] | b[3] << 8;
        if (kind < 3 && (kind == 0) != (c0 > c1)) {
            const uint8_t t[2] = {b[0], b[1]};
            memcpy(b, b + 2, 2), memcpy(b + 2, t, 2);
        }
        if (kind == 1)
            for (int i = 4; i < 8; i++) b[i] &= (uint8_t)~((b[i] & 0x55) & (b[i] >> 1 & 0x55));   // no fourth colour
        int want[16][4];
        decode(b, want);
        vk_astc_bc1_block(b, out);
        for (int srgb = 0; srgb < 2; srgb++) {
            if (!astc_decode_block(out, 4, 4, srgb, got)) return printf("block %d is not valid ASTC\n", n), 1;
            for (int i = 0; i < 16; i++) {
                alpha += got[4 * i + 3] != want[i][3], seen += !want[i][3];
                for (int j = 0; want[i][3] && j < 3; j++) {
                    const int d = abs(got[4 * i + j] - want[i][j]);
                    worst = d > worst ? d : worst;
                }
            }
        }
    }
    printf("alpha %d transparent %d within %d\n", alpha, seen > 0, worst <= 2 ? 2 : worst);
    return 0;
}
"""


@pytest.fixture(scope="module")
def exe(tmp_path_factory: pytest.TempPathFactory) -> Path:
    def source(path: str, header: str) -> str:
        return (ROOT / path).read_text(encoding="utf-8").replace(f'#include "{header}"', "")

    parts = {
        "bc1.inc": source("runtime/gfx/vk/tex/vk_astc_bc1.c", "vk_astc_bc1.h"),
        "astc.inc": source("runtime/gfx/nvn/tex/tex_astc.c", "tex.h"),
    }
    return srccut.build(tmp_path_factory.mktemp("bc1"), HARNESS, parts, flags=("-std=gnu11", "-O1"))


@pytest.mark.parametrize(("kind", "transparent"), [(0, 0), (1, 0), (2, 1), (3, 1)])
def test_a_block_keeps_its_colours_and_alpha(exe: Path, kind: int, transparent: int) -> None:
    r = subprocess.run([str(exe), str(kind)], capture_output=True, text=True, timeout=30)
    assert r.returncode == 0, r.stdout + r.stderr
    assert r.stdout.strip() == f"alpha 0 transparent {transparent} within 2"
