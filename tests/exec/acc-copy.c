// An immediate held across MOVX can also supply the result register.
// A second MOVX with a different value must invalidate that fact.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_acc-copy.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

volatile __xdata __at(0x0200) uint8_t sink;

// ASM-LABEL: _same:
// ASM: mov a,#0x35
// ASM-NEXT: movx @dptr,a
// ASM-NEXT: mov r7,a
uint8_t same(void) {
    sink = 0x35;
    return 0x35;
}

uint8_t changed(void) {
    sink = 0x35;
    sink = 0x42;
    return 0x35;
}

uint8_t (*volatile fn)(void) = same;

void main(void) {
    sim_hex8(fn());
    sim_hex8(sink);
    fn = changed;
    sim_hex8(fn());
    sim_hex8(sink);
    // CHECK: 35353542
    sim_exit();
}
