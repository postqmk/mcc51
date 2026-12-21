// Switch lowering: 8-bit cases including 0 and 255, out of order, with
// shared targets and the default; 16-bit cases in several high-byte
// groups, including values that share a low byte; a 32-bit switch; and a
// case whose target takes a phi value. Every value from a sweep is checked.
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

static NOINLINE uint8_t s8(uint8_t v) {
    switch (v) {
    case 7: return 1;
    case 0: return 2;
    case 255: return 3;
    case 3: case 4: return 4;
    case 128: return 5;
    case 6: return 6;
    case 254: return 7;
    case 9: return 1;
    default: return 0;
    }
}

static NOINLINE uint8_t s16(uint16_t v) {
    switch (v) {
    case 0x0004: return 1;
    case 0x0104: return 2;
    case 0x0005: return 3;
    case 0xff04: return 4;
    case 0x0100: return 5;
    case 0x0000: return 6;
    case 0x8000: return 7;
    case 0x00ff: return 8;
    default: return 0;
    }
}

static NOINLINE uint8_t s32(uint32_t v) {
    switch (v) {
    case 0x00000001UL: return 1;
    case 0x00010001UL: return 2;
    case 0x01000001UL: return 3;
    case 0xffffffffUL: return 4;
    default: return 0;
    }
}

static NOINLINE uint8_t phi(uint8_t v, uint8_t w) {
    uint8_t r = w;
    switch (v) {
    case 1: r = (uint8_t)(w + 1); break;
    case 2: r = (uint8_t)(w * 2); break;
    case 5: break;
    default: r = 0; break;
    }
    return r;
}

void main(void) {
    // Sum of s8 over all byte values with position weights, as 16 bits.
    uint16_t acc = 0;
    uint8_t v = 0;
    do {
        acc = (uint16_t)(acc * 3 + s8(v));
    } while (++v);
    sim_hex16(acc);
    sim_putc(' ');
    static const uint16_t probes[] = {0x0004, 0x0104, 0x0005, 0xff04, 0x0100, 0x0000, 0x8000,
                                      0x00ff, 0x0204, 0x0105, 0xff05, 0x01ff, 0x8001, 0x0001};
    for (uint8_t i = 0; i < sizeof probes / sizeof probes[0]; ++i) sim_putc('0' + s16(probes[i]));
    sim_putc(' ');
    static const uint32_t probes32[] = {0x00000001UL, 0x00010001UL, 0x01000001UL, 0xffffffffUL,
                                        0x00000101UL, 0x01010001UL, 0xfffffffeUL, 0};
    for (uint8_t i = 0; i < sizeof probes32 / sizeof probes32[0]; ++i) sim_putc('0' + s32(probes32[i]));
    sim_putc(' ');
    for (uint8_t i = 0; i < 7; ++i) sim_hex8(phi(i, 0x21));
    sim_putc('\n');
    // CHECK: af41 12345678000000 12340000 00224200002100
    sim_exit();
}
