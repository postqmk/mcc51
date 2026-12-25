// The first array ends at a page boundary. The second crosses one.
// Interrupt both exits of the scan with another scan on a different
// page. Both loops must restore the incoming XPAGE, even on a mismatch.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_xpage-scan.asm
// RUN: %run --keep %t/off --link=-mcpu=sh68f90 --link=-mno-xpage %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=OFF < %t/off/u0_xpage-scan.asm
// RUN: %run --link=-mcpu=sh68f90 --link=--no-peephole %s | FileCheck %s
// RUN: %run %s | FileCheck %s
#include "sim.h"

__sfr __at(0xf7) page;
__sfr __at(0x89) mode;
__sfr __at(0x8a) low;
__sfr __at(0x8c) high;
__sbit __at(0x8c) run;
__sbit __at(0xa9) timer_ie;
__sbit __at(0xaf) ea;
volatile __xdata __at(0x02f0) uint8_t x[16];
volatile __xdata __at(0x03fc) uint8_t y[16];
volatile __xdata __at(0x0500) uint8_t a[16];
volatile __xdata __at(0x0600) uint8_t b[16];
volatile uint8_t ticks, bad;

void timer(void) __interrupt(1) __using(1) {
    ++ticks;
    for (uint8_t i = 0; i < 16; ++i)
        if (a[i] != b[i]) {
            bad = 1;
            return;
        }
}

// ASM-LABEL: _timer:
// ASM: mov 0xf7,#(_a >> 8)
// ASM: movx a,@r0
// ASM: reti
// ASM-LABEL: _equal:
// ASM: mov [[S:r[0-7]]],0xf7
// ASM: mov 0xf7,#(_x >> 8)
// ASM: mov r0,#_x
// ASM-DAG: mov 0xf7,[[S]]
// ASM-DAG: movx a,@r0
// ASM-DAG: inc r0
// ASM-DAG: movx a,@dptr
// OFF-LABEL: _equal:
// OFF-NOT: movx a,@r0
// OFF: inc 0x86
// OFF: dec 0x86
__attribute__((noinline)) uint8_t equal(void) {
    for (uint8_t i = 0; i < 16; ++i)
        if (x[i] != y[i]) return 0;
    return 1;
}

void main(void) {
    for (uint8_t i = 0; i < 16; ++i) {
        x[i] = y[i] = i;
        a[i] = b[i] = 77 + i;
    }
    page = 7;
    mode = 2;
    high = low = (uint8_t)-113;
    timer_ie = ea = run = 1;
    uint8_t ok = equal() && page == 7;
    y[15] = 42;
    ok &= !equal() && page == 7;
    y[0] = 9;
    ok &= !equal() && page == 7;
    run = ea = 0;
    sim_hex8(ok && ticks && !bad);
    sim_putc('\n');
    // CHECK: 01
    sim_exit();
}
