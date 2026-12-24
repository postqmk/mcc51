// Any failing guard skips the large body. Only the last guard adds
// 0x40. Exercise the shared far jump with both two- and three-byte jumps.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_shared-jump.asm
// RUN: %run --link=--no-paged-jumps --keep %t/long %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/long/u0_shared-jump.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
#include "sim.h"

volatile uint8_t x, y, total;
volatile __bit __at(0x78) enabled;

// ASM-LABEL: _guard:
// ASM: jnb _x,[[VIA:_guard\$via[0-9]+]]
// ASM: [[VIA]]:
// ASM-NEXT: {{[al]jmp}} _guard$
// ASM: jz [[VIA]]
__attribute__((noinline)) void guard(void) {
    if (x && y == 3 && enabled) {
        __asm
            ljmp 00001$
            .ds 180
        00001$:
        __endasm;
        total += 0x40;
    }
    ++total;
}

// A lone bit test can invert to skip the far jump in one instruction.
// ASM-LABEL: _single:
// ASM: jb _x,.+{{[56]}}
// ASM-NEXT: {{[al]jmp}} _single$
__attribute__((noinline)) void single(void) {
    if (x) {
        __asm
            ljmp 00002$
            .ds 180
        00002$:
        __endasm;
        ++total;
    }
}

void main(void) {
    enabled = 0;
    guard();
    sim_hex8(total);
    x = 1;
    guard();
    sim_hex8(total);
    y = 3;
    guard();
    sim_hex8(total);
    enabled = 1;
    guard();
    sim_hex8(total);
    single();
    sim_hex8(total);
    x = 0;
    single();
    sim_hex8(total);
    // CHECK: 010203444545
    sim_exit();
}
