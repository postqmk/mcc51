// Bits and SFRs only have direct addresses, but the optimizer merges
// accesses to several of them into one through a phi or select of their
// addresses. Each must still become a direct access.
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

__bit __at(0x08) f0;
__bit __at(0x09) f1;
__bit __at(0x0a) f2;
__bit __at(0x0b) f3;
__bit __at(0x0c) f4;
__bit __at(0x0d) f5;
__bit __at(0x0e) f6;
__bit __at(0x0f) f7;
__bit __at(0x10) a0;
__bit __at(0x11) a1;
__bit __at(0x17) a7;
__sfr __at(0x8a) TL0;
__sfr __at(0x8b) TL1;
__sfr __at(0x8c) TH0;
__sfr __at(0x8d) TH1;
volatile uint8_t which = 3;

static NOINLINE uint8_t get(uint8_t i) {
    switch (i) {
    case 0: return f0;
    case 1: return f1;
    case 2: return f2;
    case 3: return f3;
    case 4: return f4;
    case 5: return f5;
    case 6: return f6;
    case 7: return f7;
    case 8: return a0;
    case 9: return a1;
    }
    return a7;
}

static NOINLINE void set(uint8_t i, uint8_t v) {
    switch (i) {
    case 0: f0 = v; break;
    case 1: f1 = v; break;
    case 2: f2 = v; break;
    case 3: f3 = v; break;
    case 4: f4 = v; break;
    case 5: f5 = v; break;
    case 6: f6 = v; break;
    case 7: f7 = v; break;
    case 8: a0 = v; break;
    case 9: a1 = v; break;
    default: a7 = v; break;
    }
}

static NOINLINE void either(uint8_t c, uint8_t v) {
    if (c) f5 = v;
    else a1 = v;
}

static NOINLINE uint8_t timer(uint8_t i) {
    switch (i & 3) {
    case 0: return TL0;
    case 1: return TL1;
    case 2: return TH0;
    }
    return TH1;
}

static NOINLINE void load(uint8_t i, uint8_t v) {
    switch (i & 3) {
    case 0: TL0 = v; break;
    case 1: TL1 = v; break;
    case 2: TH0 = v; break;
    default: TH1 = v; break;
    }
}

void main(void) {
    uint16_t bits = 0;
    uint8_t i, l = 0xa5;
    for (i = 0; i < 11; i++) set(i, 0);
    for (i = 0; i < 40; i++) {
        l = (uint8_t)((l >> 1) ^ (l & 1 ? 0xb8 : 0));
        set(l % 11, !get((uint8_t)(l >> 3) % 11));
    }
    either(which == 3, 1);
    either(which != 3, 1);
    for (i = 0; i < 11; i++) bits |= (uint16_t)get(i) << i;
    sim_hex16(bits);
    for (i = 0; i < 4; i++) load(i, (uint8_t)(0x11 * (i + 1)));
    load(which, 0x99);
    for (i = 0; i < 4; i++) sim_hex8(timer(i));
    sim_putc('\n'); // CHECK: 03f211223399
    sim_exit();
}
