// One case makes the later targets too far for sjmp. The whole table
// must keep its three-byte stride. Exercise every entry and the default.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_far-table.asm
// RUN: %run --link=--no-paged-jumps %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
#include "sim.h"

volatile uint8_t input;

// ASM-LABEL: _pick:
// ASM: mul ab
// ASM: jmp @a+dptr
// ASM-NEXT: _pick$jt0:
// ASM-COUNT-8: ljmp _pick$
__attribute__((noinline)) uint8_t pick(uint8_t n) {
    switch (n) {
    case 0:
        __asm
            ljmp 00001$
            .ds 180
        00001$:
        __endasm;
        return 3;
    case 1: return 5;
    case 2: return 8;
    case 3: return 13;
    case 4: return 21;
    case 5: return 34;
    case 6: return 55;
    case 7: return 89;
    default: return 0xff;
    }
}

void main(void) {
    for (uint8_t i = 0; i <= 8; ++i) {
        input = i;
        sim_hex8(pick(input));
    }
    // CHECK: 0305080d15223759ff
    sim_exit();
}
