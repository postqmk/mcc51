// The source crosses a page. A timer interrupts the foreground stream
// with another stream, using a distinct register bank and destinations.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_xpage.asm
// RUN: %run --link=-mcpu=sh68f90 --link=--no-peephole %s | FileCheck %s
// RUN: %run --keep %t --link=-mcpu=sh68f90 --link=-mno-xpage %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=PLAIN < %t/u0_xpage.asm
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=PLAIN < %t/u0_xpage.asm
// PLAIN: .module
// PLAIN-NOT: movx @r{{[01]}},a
#include "sim.h"

__sfr __at(0xf7) page;
__sfr __at(0x89) mode;
__sfr __at(0x8a) low;
__sfr __at(0x8c) high;
__sbit __at(0x8c) run;
__sbit __at(0xa9) timer_ie;
__sbit __at(0xaf) ea;
volatile __xdata __at(0x03fc) uint8_t input[12];
volatile __xdata __at(0xff90) uint8_t flags[12];
volatile __xdata __at(0xffb0) uint8_t data_out[12];
volatile __xdata __at(0xfffc) uint8_t capture[4];
volatile __xdata uint8_t ticks;

// ASM-LABEL: _timer:
// ASM: mov 0xf7,#0xff
// ASM: movx @r1,a
// ASM: reti
void timer(void) __interrupt(1) __using(1) {
    ++ticks;
    volatile __xdata uint8_t *p = input + (ticks & 1);
    capture[0] = p[0];
    capture[1] = p[1];
    capture[2] = p[2];
    capture[3] = p[3];
}

#define PAIR(i) do { uint8_t v = p[i] + 17; flags[i] = 3; data_out[i] = v; } while (0)
// ASM-LABEL: _send:
// ASM: mov [[SAVE:r[0-7]]],0xf7
// ASM-NEXT: mov 0xf7,#0xff
// ASM: movx a,@dptr
// ASM: add a,#0x11
// ASM: movx @r0,a
// ASM: movx @r1,a
// ASM: djnz
// ASM: mov 0xf7,[[SAVE]]
__attribute__((noinline)) void send(const volatile __xdata uint8_t *p) {
    PAIR(0); PAIR(1); PAIR(2); PAIR(3); PAIR(4); PAIR(5);
    PAIR(6); PAIR(7); PAIR(8); PAIR(9); PAIR(10); PAIR(11);
}

void main(void) {
    page = 7;
    for (uint8_t i = 0; i < 12; ++i) input[i] = 235 + 3*i;
    mode = 2;
    high = low = (uint8_t)-137;
    timer_ie = ea = run = 1;
    for (uint8_t i = 0; i < 10; ++i) send(input);
    run = ea = 0;
    uint8_t ok = ticks != 0 && page == 7;
    for (uint8_t i = 0; i < 12; ++i)
        if (flags[i] != 3 || data_out[i] != (uint8_t)(252 + 3*i)) ok = 0;
    for (uint8_t i = 0; i < 4; ++i)
        if (capture[i] != input[i + (ticks & 1)]) ok = 0;
    sim_hex8(ok);
    sim_putc('\n');
    // CHECK: 01
    sim_exit();
}
