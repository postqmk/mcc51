// LLVM can narrow an operation down to a flag and then use an intrinsic on
// i1: here llvm.bitreverse.i1, from an addition that only carries bit 15.
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

volatile struct {
    uint8_t e : 3, f : 5;
} r = {6, 31};
__xdata int8_t selector = -128;

static NOINLINE uint8_t flag(void) {
    uint8_t v = (uint8_t)((int16_t)r.f < 1);
    switch ((uint8_t)(selector & 7)) {
    case 0:
        break;
    case 1:
        v |= (uint8_t)((uint16_t)(1u << 15) + (uint16_t)v);
        break;
    default:
        break;
    }
    return v;
}

void main(void) {
    for (uint8_t i = 0; i < 2; i++) {
        selector = i;
        sim_hex8(flag());
        r.f = 0;
        sim_hex8(flag());
        r.f = 31;
    }
    sim_putc('\n'); // CHECK: 00010001
    sim_exit();
}
