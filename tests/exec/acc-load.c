// Take the remainder straight from B across carry setup. A later use
// of the unshifted byte still needs the original remainder.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=--no-outline %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_acc-load.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"
#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

volatile uint8_t input, divisor, saved;

// ASM-LABEL: _half:
// ASM: div ab
// ASM-NEXT: mov a,b
// ASM: rrc a
NOINLINE uint8_t half(uint8_t x, uint8_t d) {
    return (uint8_t)(x % d) >> 1;
}

NOINLINE uint8_t keep(uint8_t x, uint8_t d) {
    uint8_t r = x % d;
    saved = r >> 1;
    return r;
}

void main(void) {
    input = 253;
    divisor = 129;
    sim_hex8(half(input, divisor));
    input = 255;
    divisor = 202;
    sim_hex8(keep(input, divisor));
    sim_hex8(saved);
    // CHECK: 3e351a
    sim_exit();
}
