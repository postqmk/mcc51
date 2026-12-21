// Bytes whose value the program fixes, such as zext's upper bytes, shl's
// lower bytes and masked or sign-known bytes, are selected as constants.
// Also an integer converted to an XDATA pointer and then to a generic one.
// That conversion rebases the value, so neither IR folding nor known
// bits may treat it as a no-op.
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// SDCC's generic pointer keeps the XDATA address in its low 16 bits.
// RUN: %run-sdcc %s | FileCheck %s --check-prefix=SDCC
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

volatile uint8_t va = 0x12, vb = 0x34, vc = 0xab, vz = 0, v5 = 5;
volatile uint16_t vw = 0xabcd;

static NOINLINE uint16_t combine(uint8_t hi, uint8_t lo) { return (uint16_t)hi << 8 | lo; }
static NOINLINE uint16_t mask_add(uint16_t x, uint8_t y) { return (x & 0xff00) + y; }
static NOINLINE uint32_t widen(uint8_t a, uint16_t b) { return ((uint32_t)a << 16) | b; }
static NOINLINE uint8_t eq32(uint8_t a) {
    uint32_t x = a;
    return x == 0x12 ? 'y' : 'n';
}
static NOINLINE int16_t sx_pos(uint8_t v) { return (int8_t)(v & 0x7f); }
static NOINLINE int16_t sx_neg(uint8_t v) { return (int8_t)(v | 0x80); }
static NOINLINE uint16_t setlow(uint16_t x) { return x | 0x00ff; }
static NOINLINE uint16_t pick(uint8_t c, uint8_t a, uint8_t b) {
    uint16_t r;
    if (c) r = a;
    else r = (uint16_t)b << 8;
    return (uint16_t)(r + 0x0101);
}
static NOINLINE uint16_t generic(uint8_t v) {
    __xdata uint8_t *p = (__xdata uint8_t *)(uint16_t)v;
    return (uint16_t)(void *)p;
}

void main(void) {
    sim_hex16(combine(va, vb));
    sim_hex16(mask_add(vw, vb));
    sim_hex32(widen(va, vw));
    sim_putc(eq32(va));
    sim_putc(eq32(vb));
    sim_hex16((uint16_t)sx_pos(vc));
    sim_hex16((uint16_t)sx_neg(va));
    sim_hex16(setlow(vw));
    sim_hex16(pick(1, vc, vb));
    sim_hex16(pick(vz, vc, vb));
    sim_putc(' ');
    sim_hex16(generic(v5));
    sim_hex16(generic(vz));
    sim_putc('\n');
    // CHECK: 1234ab340012abcdyn002bff92abff01ac3501 c0050000
    // SDCC: 1234ab340012abcdyn002bff92abff01ac3501 00050000
    sim_exit();
}
