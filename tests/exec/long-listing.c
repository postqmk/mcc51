// ASxxxx stops padding the line number at 10000. Keep the call on
// the same 2 KiB page as its target but past that point in the listing.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_long-listing.asm
#include "sim.h"

#define TEN(x) x x x x x x x x x x
static volatile uint8_t v;

static __attribute__((noinline)) void bump(void) { ++v; }

void main(void) {
    __asm__(TEN(TEN(TEN(TEN(".ds 0\n")))));
    // ASM-LABEL: _main:
    // ASM: acall _bump
    bump();
    sim_hex8(v);
    sim_putc('\n');
    // CHECK: 01
    sim_exit();
}
