// A five-byte store and a RET in two functions. Keep one copy in place
// and jump to it from the other function. Two calls would cost too much.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=--no-promote-data %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_outline-fallthrough.asm
// RUN: %run --link=--no-outline %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 --link=--no-promote-data %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline, cold))
#else
#define NOINLINE
#endif

volatile uint16_t left, right, input = 0x1234;

// ASM-LABEL: _save_left:
// ASM: mov dptr,#_left
// ASM-NEXT: [[STORE:__mcc51_of[0-9]+]]:
// ASM-NEXT: mov a,r7
// ASM-NEXT: movx @dptr,a
// ASM-NEXT: inc dptr
// ASM-NEXT: mov a,r6
// ASM-NEXT: movx @dptr,a
// ASM-NEXT: ret
NOINLINE void save_left(uint16_t x) { left = x; }

// ASM-LABEL: _save_right:
// ASM: mov dptr,#_right
// ASM-NEXT: {{[als]jmp}} [[STORE]]
NOINLINE void save_right(uint16_t x) { right = x; }

void main(void) {
    save_left(input);
    save_right(input + 1);
    sim_hex16(left);
    sim_hex16(right);
    // CHECK: 12341235
    sim_exit();
}
