// The third file contains only a callee. Move it next to main, across
// a 2200-byte gap in the second file. Both initialized XRAM objects
// must keep their addresses and initializers.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --link=--no-promote-data --keep %t %s %S/Inputs/page-gap.c %S/Inputs/page-add.c | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_page-layout.asm
// RUN: %run --link=--no-promote-data --keep %t/long --link=--no-paged-jumps %s %S/Inputs/page-gap.c %S/Inputs/page-add.c | FileCheck %s
// RUN: FileCheck %s --check-prefix=LONG < %t/long/u0_page-layout.asm
#include "sim.h"

volatile __xdata uint8_t first = 0x11;
extern volatile __xdata uint8_t second;
uint8_t add_one(uint8_t x);
void gap(void);

// ASM-LABEL: _main:
// ASM: acall _add_one
// ASM: acall _add_one
// LONG-LABEL: _main:
// LONG: lcall _add_one
void main(void) {
    sim_hex16((uint16_t)&first);
    sim_hex16((uint16_t)&second);
    sim_hex8(add_one(first));
    gap();
    sim_hex8(add_one(second));
    sim_putc('\n');
    // CHECK: 000100021224
    sim_exit();
}
