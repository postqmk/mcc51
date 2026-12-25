// The startup code jumps to a main that never returns, which saves its
// return address. A main that ends in a jump to another function returns
// through that one, so it still needs a call. After it the program waits in
// the startup code, where the timer ends it. Without the return address it
// would start over and print again.
// RUN: rm -rf %t && mkdir -p %t/tail %t/endless
// RUN: %run --keep %t/tail %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=TAIL < %t/tail/prog_crt0.asm
// RUN: FileCheck %s --check-prefix=JUMP < %t/tail/u0_main-returns.asm
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run --keep %t/endless %S/Inputs/main-endless.c | FileCheck %s --check-prefix=ENDLESS
// RUN: FileCheck %s --check-prefix=CRT < %t/endless/prog_crt0.asm
// RUN: %run-sdcc %s | FileCheck %s
// TAIL: lcall _main
// TAIL-NEXT: [[WAIT:[0-9]+\$]]:
// TAIL-NEXT: sjmp [[WAIT]]
// CRT: ljmp _main
// CRT-NOT: sjmp
// ENDLESS: 05
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

__sfr __at(0x89) TMOD;
__sfr __at(0x8c) TH0;
__sbit __at(0x8c) TR0;
__sbit __at(0xa9) ET0;
__sbit __at(0xaf) EA;

void timer0_isr(void) __interrupt(1) {
    sim_putc('.');
    sim_putc('\n');
    sim_exit();
}

NOINLINE void start(uint8_t high) {
    TMOD = 1;
    TH0 = high;
    TR0 = 1;
    ET0 = 1;
    EA = 1;
    // The stack begins behind R7, so a return without an address goes to 0.
    __asm
        mov r6,#0
        mov r7,#0
    __endasm;
}

// CHECK: {{^}}main.{{$}}
// JUMP-LABEL: _main:
// JUMP: {{[al]jmp}} _start
// JUMP-NOT: ret
void main(void) {
    sim_putc('m');
    sim_putc('a');
    sim_putc('i');
    sim_putc('n');
    start(0xc0);
}
