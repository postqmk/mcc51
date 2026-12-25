// MOVC adds the low product to the table address. The high product
// changes DPH even when the low byte of DPTR also carries.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=--no-outline %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_table-stride.asm
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"
#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

#define PAIR(i) {(i), 255 - (i)}
#define TRIPLE(i) {0, 0, (i) ^ 0x55}
#define FOUR(M, i) M(i), M(i + 1), M(i + 2), M(i + 3)
#define SIXTEEN(M, i) FOUR(M, i), FOUR(M, i + 4), FOUR(M, i + 8), FOUR(M, i + 12)
#define GROUP(M, i) SIXTEEN(M, i), SIXTEEN(M, i + 16), SIXTEEN(M, i + 32), SIXTEEN(M, i + 48)
#define ALL(M) GROUP(M, 0), GROUP(M, 64), GROUP(M, 128), GROUP(M, 192)
const uint8_t pairs[256][2] = {ALL(PAIR)};
const uint8_t triples[256][3] = {ALL(TRIPLE)};

// ASM-LABEL: _pair:
// ASM: add a,{{acc|r7}}
// ASM-NEXT: jnc
// ASM: inc dph
// ASM: movc a,@a+dptr
NOINLINE uint8_t pair(uint8_t i) { return pairs[i][1]; }

// ASM-LABEL: _nearby:
// ASM: rl a
// ASM-NEXT: movc a,@a+dptr
NOINLINE uint8_t nearby(uint8_t i) { return pairs[i & 127][0]; }

// ASM-LABEL: _triple:
// ASM: mul ab
// ASM-NEXT: xch a,dph
// ASM-NEXT: add a,b
// ASM-NEXT: xch a,dph
// ASM-NEXT: movc a,@a+dptr
NOINLINE uint8_t triple(uint8_t i) { return triples[i][2]; }

void main(void) {
    uint8_t bad = 0, i = 0;
    do {
        if (pair(i) != 255 - i) bad |= 1;
        if (nearby(i) != (i & 127)) bad |= 2;
        if (triple(i) != (i ^ 0x55)) bad |= 4;
    } while (++i);
    // CHECK: 00
    sim_hex8(bad);
    sim_exit();
}
