// A naked callee takes its first argument in DPL and DPH. Constant
// arguments load both with one "mov dptr,#": a number with a zero or
// nonzero high byte, and the address of an object.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_dptr-pair.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// ASM-LABEL: _main:
// ASM-NOT: mov{{[ \t]+}}dp{{[lh]}},#
// ASM: mov{{[ \t]+}}dptr,#0x0002
// ASM: mov{{[ \t]+}}dptr,#0x1234
// ASM: mov{{[ \t]+}}dptr,#(_table
#include "sim.h"

__data uint8_t got_lo, got_hi;
uint8_t table[4] = {1, 2, 3, 4};

void take(uint16_t v) __naked {
    __asm
        mov  _got_lo,dpl
        mov  _got_hi,dph
        ret
    __endasm;
}

static void show(void) {
    sim_hex8(got_hi);
    sim_hex8(got_lo);
    sim_putc(' ');
}

void main(void) {
    take(2);
    show();
    take(0x1234);
    show();
    take((uint16_t)(uintptr_t)&table[2]);
    sim_hex8(*(uint8_t *)(uintptr_t)(got_hi << 8 | got_lo));
    sim_putc('\n');
    // CHECK: 0002 1234 03
    sim_exit();
}
