// Copies, negation, comparisons and low-bit stores can stay in carry.
// Keep volatile accesses separate and retain a byte used after a store.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=--no-outline %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_carry-bit.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"
#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

volatile __bit __at(0x78) source;
volatile __bit __at(0x79) result;
volatile uint8_t input;

// ASM-LABEL: _transfer:
// ASM: mov c,_source
// ASM-NEXT: mov _result,c
NOINLINE void transfer(void) { result = source; }

// ASM-LABEL: _flip:
// ASM: mov c,_result
// ASM-NEXT: cpl c
// ASM-NEXT: mov _result,c
NOINLINE void flip(void) { result = !result; }

// ASM-LABEL: _compare:
// ASM: subb a,
// ASM-NEXT: mov _result,c
NOINLINE void compare(uint8_t x) { result = input < x; }

// ASM-LABEL: _low:
// ASM-NOT: anl a,#0x01
// ASM: rrc a
// ASM-NEXT: mov _result,c
NOINLINE uint8_t low(uint8_t x) {
    result = x & 1;
    return x >> 1;
}

void main(void) {
    source = 1;
    transfer();
    sim_hex8(result);
    flip();
    sim_hex8(result);
    input = 0xfe;
    compare(255);
    sim_hex8(result);
    compare(254);
    sim_hex8(result);
    sim_hex8(low(input));
    sim_hex8(result);
    sim_hex8(low(input + 1));
    sim_hex8(result);
    // CHECK: 010001007f007f01
    sim_exit();
}
