// Initial borrow lets SUBB compare for <=, including equal low bytes.
// Keep a volatile load in A and reverse the sense of the branch.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=--no-outline %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_cmp-borrow.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"
#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

volatile __xdata __at(0x0200) uint8_t limit;
volatile __xdata __at(0x0201) int8_t signed_limit;
volatile uint8_t hits;
volatile uint16_t a, b;

// ASM-LABEL: _below:
// ASM: movx a,@dptr
// ASM-NEXT: setb c
// ASM-NEXT: subb a,r
NOINLINE void below(uint8_t x) {
    if (x < limit) ++hits;
}

// Loading signed_limit into A must not trigger the unsigned reversal.
// Only -128 is below -1. An unsigned comparison would count 0 too.
NOINLINE void signed_below(int8_t x) {
    if (x < signed_limit) ++hits;
}

// ASM-LABEL: _at_least:
// ASM: setb c
// ASM: subb a,r
// ASM: subb a,r
// ASM-NEXT: clr a
// ASM-NEXT: rlc a
NOINLINE uint8_t at_least(uint16_t x, uint16_t y) { return x >= y; }

NOINLINE uint8_t at_most(int16_t x, int16_t y) { return x <= y; }

void main(void) {
    limit = 128;
    below(127);
    below(128);
    below(255);
    sim_hex8(hits);
    a = 0xff;
    b = 0x100;
    sim_hex8(at_least(a, b));
    sim_hex8(at_least(b, b));
    sim_hex8(at_least(b, a));
    sim_hex8(at_most(-32767 - 1, (int16_t)a));
    sim_hex8(at_most(-1, -1));
    sim_hex8(at_most((int16_t)b, -1));
    hits = 0;
    signed_limit = -1;
    signed_below(-128);
    signed_below(-1);
    signed_below(0);
    sim_hex8(hits);
    // CHECK: 0100010101010001
    sim_exit();
}
