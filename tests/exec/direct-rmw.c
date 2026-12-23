// A compound AND, OR or XOR on a direct byte (an SFR or a __data object)
// must be one anl, orl or xrl on that byte. A timer interrupt sets bit 0
// while the main line changes other bits of the same byte; a separate read,
// operation and write lets an interrupt between the read and the write lose
// its bit. The handler counts each bit it sets, and the main line counts
// each bit it sees and clears, so a lost bit shows as a difference.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_direct-rmw.asm
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

__sfr __at(0x89) TMOD;
__sfr __at(0x8c) TH0;
__sfr __at(0x90) P1;
__sbit __at(0x8c) TR0;
__sbit __at(0xa9) ET0;
__sbit __at(0xaf) EA;

volatile __data uint8_t flags;
volatile uint16_t set_p1, set_flags;
volatile uint8_t mask = 0xf0;

void timer0_isr(void) __interrupt(1) {
    if (!(P1 & 1)) {
        P1 |= 1;
        ++set_p1;
    }
    if (!(flags & 1)) {
        flags |= 1;
        ++set_flags;
    }
}

// ASM-LABEL: _main:
// ASM-NOT: mov a,_P1
// ASM: anl _P1,#0xfd
// ASM: orl _P1,#0x04
// ASM: xrl _P1,#0x08
// ASM: anl _P1,a
// ASM: anl _flags,#0xfd
// ASM: orl _flags,#0x04
void main(void) {
    P1 = 0;
    TMOD = 0x02; // timer 0: 8-bit auto-reload
    TH0 = 0x80;
    TR0 = 1;
    ET0 = 1;
    EA = 1;

    uint16_t seen_p1 = 0, seen_flags = 0;
    uint8_t m = mask;
    for (uint16_t i = 0; i < 3000; ++i) {
        P1 &= ~0x02;
        P1 |= 0x04;
        P1 ^= 0x08;
        P1 &= m | 0x01;
        if (P1 & 1) {
            P1 &= ~1;
            ++seen_p1;
        }
        flags &= ~0x02;
        flags |= 0x04;
        if (flags & 1) {
            flags &= ~1;
            ++seen_flags;
        }
    }
    EA = 0;
    seen_p1 += P1 & 1;
    seen_flags += flags & 1;

    // Interrupts ran, and none of their bits was lost.
    sim_hex8(set_p1 > 100);
    sim_hex8(set_flags > 100);
    sim_putc(' ');
    sim_hex16(set_p1 - seen_p1);
    sim_putc(' ');
    sim_hex16(set_flags - seen_flags);
    sim_putc('\n'); // CHECK: 0101 0000 0000
    sim_hex8(P1 & 0xfe); // the last "&= m | 1" clears bits 1 to 3
    sim_hex8(flags & 0xfe);
    sim_putc('\n'); // CHECK-NEXT: 0004
    sim_exit();
}
