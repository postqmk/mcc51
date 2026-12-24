// A and carry die together at an equality branch. The high byte of a
// sum needs the carry even when A is overwritten. With only globaldce
// the selector sees the full 16-bit add in wrap as well as in high.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_acc-live.asm
// RUN: %run -O0 --keep %t/full %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ADD < %t/full/u0_acc-live.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

volatile __xdata __at(0x0200) uint8_t input[2];
volatile uint8_t hits;

// ASM-LABEL: _compare:
// ASM: movx a,@dptr
// ASM-NEXT: cjne a,0x07,
NOINLINE void compare(uint8_t x) {
    if (x != input[0]) ++hits;
}

// ADD-LABEL: _wrap:
// ADD: add a,#0x01
// ADD-NEXT: anl a,#0x07
NOINLINE uint8_t wrap(uint8_t x) {
    return (uint8_t)((x + 1u) & 7);
}

// ADD-LABEL: _high:
// ADD: add a,r
// ADD-NEXT: clr a
// ADD-NEXT: addc a,#0x00
NOINLINE uint8_t high(uint8_t x) {
    return (uint8_t)((x + (uint16_t)input[1]) >> 8);
}

void main(void) {
    input[0] = 0xff;
    input[1] = 1;
    compare(input[0]);
    sim_hex8(hits);
    compare(input[1]);
    sim_hex8(hits);
    sim_hex8(wrap(input[0]));
    sim_hex8(wrap(input[1]));
    sim_hex8(high(input[0]));
    sim_hex8(high(input[1]));
    // CHECK: 000100020100
    sim_exit();
}
