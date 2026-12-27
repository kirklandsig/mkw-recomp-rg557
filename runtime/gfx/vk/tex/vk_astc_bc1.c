// A BC1 block (RGBA, 8 bytes) as an ASTC 4x4 LDR one (16 bytes): BC1 on a GPU without BC but with textureCompressionASTC_LDR
// (Mali), a quarter of the RGBA8 it would decode to. Not encoded anew: both are two colours and a weight a texel. BC1's
// four colours are ASTC's weights 0, 21, 43 and 64 of 64, its three 0, 32 and 64, and the ends of 5 and 6 bits a component
// are ASTC's of 8. Transparent texels take a second plane of weights, for alpha, and ends of 7 bits. Written from the
// format's specification (Khronos Data Format 1.3, "ASTC").
#include <stdint.h>
#include <string.h>

#include "vk_astc_bc1.h"

// Five trits (t0 + 3 t1 + 9 t2 + 27 t3 + 81 t4) as the 8 bits of ASTC's integer sequence encoding, the lowest that decode to
// them: one or two trits alone fit the 2 or 4 bits a shorter end has.
static const uint8_t trits[243] = {
    0, 1, 2, 4, 5, 6, 8, 9, 10, 16, 17, 18, 20, 21, 22, 24, 25, 26, 3, 7, 11, 19, 23, 27, 12, 13, 14,
    32, 33, 34, 36, 37, 38, 40, 41, 42, 48, 49, 50, 52, 53, 54, 56, 57, 58, 35, 39, 43, 51, 55, 59, 44, 45, 46,
    64, 65, 66, 68, 69, 70, 72, 73, 74, 80, 81, 82, 84, 85, 86, 88, 89, 90, 67, 71, 75, 83, 87, 91, 76, 77, 78,
    128, 129, 130, 132, 133, 134, 136, 137, 138, 144, 145, 146, 148, 149, 150, 152, 153, 154, 131, 135, 139, 147, 151, 155, 140, 141, 142,
    160, 161, 162, 164, 165, 166, 168, 169, 170, 176, 177, 178, 180, 181, 182, 184, 185, 186, 163, 167, 171, 179, 183, 187, 172, 173, 174,
    192, 193, 194, 196, 197, 198, 200, 201, 202, 208, 209, 210, 212, 213, 214, 216, 217, 218, 195, 199, 203, 211, 215, 219, 204, 205, 206,
    96, 97, 98, 100, 101, 102, 104, 105, 106, 112, 113, 114, 116, 117, 118, 120, 121, 122, 99, 103, 107, 115, 119, 123, 108, 109, 110,
    224, 225, 226, 228, 229, 230, 232, 233, 234, 240, 241, 242, 244, 245, 246, 248, 249, 250, 227, 231, 235, 243, 247, 251, 236, 237, 238,
    28, 29, 30, 60, 61, 62, 92, 93, 94, 156, 157, 158, 188, 189, 190, 220, 221, 222, 31, 63, 95, 159, 191, 223, 124, 125, 126,
};

// n trits; t has zeros up to the next multiple of five.
static uint64_t pack_trits(const uint8_t *t, int n) {
    uint64_t out = 0;
    for (int i = 0, at = 0; i < n; i += 5, at += 8) {
        unsigned v = 0;
        for (int k = 4; k >= 0; k--) v = v * 3 + t[i + k];
        out |= (uint64_t)trits[v] << at;
    }
    return out;
}

void vk_astc_bc1_block(const uint8_t bc[8], uint8_t out[16]) {
    uint16_t c[2];
    uint32_t idx;
    memcpy(c, bc, 4), memcpy(&idx, bc + 4, 4);
    // clear: transparent texels, the ends in 7 bits; four colours, or one, whatever the weights; else three
    const uint32_t lo = idx & 0x55555555, hi = idx >> 1 & 0x55555555;
    const int clear = c[0] <= c[1] && (lo & hi), four = !clear && c[0] >= c[1], bits = 8 - clear;
    uint32_t v[2][3], sum[2] = {0};
    for (int k = 0; k < 2; k++) {
        const uint32_t r = c[k] >> 11, g = c[k] >> 5 & 63, b = c[k] & 31;
        v[k][0] = r << 3 | r >> 2, v[k][1] = g << 2 | g >> 4, v[k][2] = b << 3 | b >> 2;
        for (int j = 0; j < 3; j++) v[k][j] >>= clear, sum[k] += clear ? v[k][j] << 1 | v[k][j] >> 6 : v[k][j];
    }
    const int swap = sum[1] < sum[0];   // the decoder reads ends in falling order as another mode
    const uint32_t *a = v[swap], *b = v[!swap];
    // bits 0-10 the block mode (4x4 weights), 11-12 one partition, 13-16 the endpoint mode, from 17 the ends, component by
    // component; the weights from bit 127 down
    uint64_t q0 = four ? 0x42 | 8 << 13 : clear ? 0x451 | 12 << 13 : 0x51 | 8 << 13;
    uint64_t q1 = clear ? 127 << 2 | 3 << 10 : b[2] >> 7;   // alpha's ends 0 and 255; bits 74-75: the second plane is alpha's
    for (int j = 0; j < 3; j++) q0 |= (uint64_t)a[j] << (17 + 2 * bits * j) | (uint64_t)b[j] << (17 + 2 * bits * j + bits);
    if (four) {   // 0, 1, 2, 3 are the weights 0, 3, 1, 2
        const uint32_t w = lo << 1 | (lo ^ hi);
        q1 |= __builtin_bitreverse64(swap ? ~w : w);
    } else {      // 0, 1, 2 are the weights 0, 2, 1; 3 is transparent, its alpha 0 in the second plane
        static const uint8_t wt[4] = {0, 2, 1, 1};
        uint8_t t[35] = {0};
        for (int i = 0; i < 16; i++) {
            const int x = idx >> 2 * i & 3;
            t[i << clear] = (uint8_t)(swap ? 2 - wt[x] : wt[x]);
            if (clear) t[2 * i + 1] = x == 3 ? 0 : 2;
        }
        q1 |= __builtin_bitreverse64(pack_trits(t, 16 << clear));
    }
    memcpy(out, &q0, 8), memcpy(out + 8, &q1, 8);
}
