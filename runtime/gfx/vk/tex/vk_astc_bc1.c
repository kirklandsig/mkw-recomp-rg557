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

static uint64_t pack_trits(const uint8_t *t, int n) {
    uint64_t out = 0;
    for (int i = 0, at = 0; i < n; i += 5, at += 8) {
        unsigned v = 0;
        for (int k = i + 4 < n ? i + 4 : n - 1; k >= i; k--) v = v * 3 + t[k];
        out |= (uint64_t)trits[v] << at;
    }
    return out;
}

void vk_astc_bc1_block(const uint8_t bc[8], uint8_t out[16]) {
    uint16_t c[2];
    uint32_t idx;
    memcpy(c, bc, 4), memcpy(&idx, bc + 4, 4);
    uint32_t v[2][3], sum[2];
    for (int k = 0; k < 2; k++) {
        const uint32_t r = c[k] >> 11, g = c[k] >> 5 & 63, b = c[k] & 31;
        v[k][0] = r << 3 | r >> 2, v[k][1] = g << 2 | g >> 4, v[k][2] = b << 3 | b >> 2;
        sum[k] = v[k][0] + v[k][1] + v[k][2];
    }
    // bits 0-10 the block mode (4x4 weights), 11-12 one partition, 13-16 the endpoint mode, from 17 the ends, component by
    // component; the weights from bit 127 down
    const uint32_t lo = idx & 0x55555555, hi = idx >> 1 & 0x55555555;
    uint64_t q0, q1;
    if (c[0] > c[1] || !(lo & hi)) {
        const int swap = sum[1] < sum[0];   // the decoder reads ends in falling order as another mode
        const uint32_t *a = v[swap], *b = v[!swap];
        q0 = 8ull << 13 | (uint64_t)a[0] << 17 | (uint64_t)b[0] << 25 | (uint64_t)a[1] << 33 | (uint64_t)b[1] << 41 |
             (uint64_t)a[2] << 49 | (uint64_t)(b[2] & 0x7f) << 57;
        if (c[0] > c[1]) {   // four colours: 0, 1, 2, 3 are the weights 0, 3, 1, 2
            const uint32_t w = lo << 1 | (lo ^ hi);
            q0 |= 0x42, q1 = __builtin_bitreverse64(swap ? ~w : w);
        } else {             // three: 0, 1, 2 are the weights 0, 2, 1
            uint8_t t[16];
            for (int i = 0; i < 16; i++) {
                const int x = idx >> 2 * i & 3, w = x ? 3 - x : 0;
                t[i] = (uint8_t)(swap ? 2 - w : w);
            }
            q0 |= 0x51, q1 = __builtin_bitreverse64(pack_trits(t, 16));
        }
        q1 |= b[2] >> 7;
    } else {   // transparent texels: alpha 0 to 255 in a plane of its own, the ends in 7 bits
        for (int k = 0; k < 2; k++) {
            sum[k] = 0;
            for (int j = 0; j < 3; j++) v[k][j] >>= 1, sum[k] += v[k][j] << 1 | v[k][j] >> 6;
        }
        const int swap = sum[1] < sum[0];
        const uint32_t *a = v[swap], *b = v[!swap];
        uint8_t t[32];
        for (int i = 0; i < 16; i++) {
            const int x = idx >> 2 * i & 3, w = x == 3 ? 1 : x ? 3 - x : 0;
            t[2 * i] = (uint8_t)(swap ? 2 - w : w), t[2 * i + 1] = x == 3 ? 0 : 2;
        }
        const uint64_t hi_a = 127ull;   // alpha's ends: 0 and 255
        q0 = 0x451 | 12ull << 13 | (uint64_t)a[0] << 17 | (uint64_t)b[0] << 24 | (uint64_t)a[1] << 31 | (uint64_t)b[1] << 38 |
             (uint64_t)a[2] << 45 | (uint64_t)b[2] << 52;
        q1 = hi_a << 2 | __builtin_bitreverse64(pack_trits(t, 32)) | 3ull << 10;   // bits 74-75: the second plane is alpha's
    }
    memcpy(out, &q0, 8), memcpy(out + 8, &q1, 8);
}
