// vk_astc_bc1.c
#pragma once
#include <stdint.h>

void vk_astc_bc1_block(const uint8_t bc[8], uint8_t out[16]);   // BC1 RGBA -> ASTC 4x4 LDR, sRGB or not
