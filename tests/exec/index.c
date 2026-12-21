// Indexed access to placed objects: XDATA and CODE arrays with 8- and
// 16-bit indices, negative offsets from an interior pointer, multi-byte
// elements and struct fields. mcc51 forms these addresses directly in DPTR.
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

volatile uint8_t v3 = 3, v200 = 200;
volatile uint16_t w300 = 300, w5 = 5;
volatile int16_t wneg = -2;

uint8_t big[320];
uint8_t mid[16];
const uint8_t ctab[16] = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
                          0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f};
__xdata uint16_t words[8];
struct rec {
    uint8_t a;
    uint16_t b;
    uint8_t c[4];
};
struct rec recs[3];

void main(void) {
    for (uint8_t i = 0; i < 16; ++i) mid[i] = (uint8_t)(i * 7);
    sim_hex8(mid[v3]); // 21
    for (uint16_t i = 0; i < 320; ++i) big[i] = (uint8_t)(i ^ (i >> 8));
    sim_hex8(big[w300]); // 0x12c ^ 1
    sim_hex8(big[v200]);
    sim_hex8(ctab[v3]);
    sim_hex8(ctab[v3 + 9]);
    sim_hex8((&mid[8])[wneg]); // mid[6] = 42
    for (uint8_t i = 0; i < 8; ++i) words[i] = (uint16_t)(i * 0x1111u);
    sim_hex16(words[w5]);
    for (uint8_t i = 0; i < 3; ++i) {
        recs[i].a = i;
        recs[i].b = (uint16_t)(0x100u * i + i);
        for (uint8_t j = 0; j < 4; ++j) recs[i].c[j] = (uint8_t)(i * 16 + j);
    }
    sim_hex16(recs[v3 - 1].b);
    sim_hex8(recs[v3 - 1].c[v3]);
    mid[v3] += 1;
    sim_hex8(mid[3]);
    sim_putc('\n');
    // CHECK: 152dc8131c2a555502022316
    sim_exit();
}
