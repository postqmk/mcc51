// A table lookup leaves its result in A. Combining it with a mask or
// adding to a word can use it there. Save it if a later arm needs it.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=--no-outline %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_commute.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=--no-promote-data %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"
#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

volatile uint8_t input, mask;
const uint8_t lookup[] = {7, 91, 255, 1, 128, 39, 62, 3};

// ASM-LABEL: _table:
// ASM: movc a,@a+dptr
// ASM-NEXT: anl a,_mask
NOINLINE uint8_t table(uint8_t i) {
    uint8_t x = lookup[i];
    return mask & x;
}

// ASM-LABEL: _keep:
// ASM: movc a,@a+dptr
// ASM-NEXT: mov r7,a
// ASM-NEXT: anl a,_mask
NOINLINE uint8_t keep(uint8_t i) {
    uint8_t x = lookup[i];
    return (mask & x) ? x : 0;
}

// ASM-LABEL: _carry:
// ASM: movc a,@a+dptr
// ASM-NEXT: add a,r6
// ASM: clr a
// ASM-NEXT: addc a,{{r[0-7]}}
NOINLINE uint16_t carry(uint8_t i, uint16_t b) { return b + (uint16_t)lookup[i]; }

NOINLINE uint8_t minus(uint8_t i) {
    uint8_t x = lookup[i];
    return mask - x;
}

void main(void) {
    mask = 1 + input;
    sim_hex8(table(input));
    sim_hex8(keep(input));
    sim_hex16(carry(input, 0x1ff + input));
    sim_hex8(minus(input));
    // CHECK: 01070206fa
    sim_exit();
}
