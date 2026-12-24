// Code that several functions repeat, also across units, is emitted once
// and called. The copies store to different objects; the four-byte store
// itself is the same. The first function runs into the fragment and the
// others jump there, as nothing follows.
// RUN: rm -rf %t && mkdir -p %t/on %t/off
// RUN: %run --keep %t/on --link=--no-promote-data %s %S/Inputs/outline-lib.c | FileCheck %s
// RUN: cat %t/on/u0_outline.asm %t/on/u1_outline-lib.asm | FileCheck %s --check-prefix=ON
// RUN: cat %t/on/u0_outline.asm %t/on/u1_outline-lib.asm | FileCheck %s --check-prefix=ONCE
// RUN: %run --keep %t/off --link=--no-promote-data --link=--no-outline %s %S/Inputs/outline-lib.c | FileCheck %s
// RUN: cat %t/off/u0_outline.asm %t/off/u1_outline-lib.asm | FileCheck %s --check-prefix=OFF
// RUN: %run --link=--no-peephole %s %S/Inputs/outline-lib.c | FileCheck %s
// RUN: %run --link=--outline-all %s %S/Inputs/outline-lib.c | FileCheck %s
// RUN: %run --link=--no-paged-jumps %s %S/Inputs/outline-lib.c | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 --link=--no-promote-data %s %S/Inputs/outline-lib.c | FileCheck %s
// RUN: %run-sdcc %s %S/Inputs/outline-lib.c | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

// ON-LABEL: _set_first:
// ON: mov dptr,#_first
// ON-NEXT: [[STORE:__mcc51_of[0-9]+]]:
// ON-LABEL: _set_second:
// ON: mov dptr,#_second
// ON-NEXT: {{[al]jmp}} [[STORE]]
// ON-LABEL: _set_third:
// ON: mov dptr,#_third
// ON-NEXT: {{[al]jmp}} [[STORE]]
// ON-LABEL: _set_fourth:
// ON: mov dptr,#_fourth
// ON-NEXT: {{[al]jmp}} [[STORE]]

// The body holds the only copy.
// ONCE: __mcc51_of{{[0-9]+}}:
// ONCE-NEXT: mov a,r7
// ONCE-NEXT: movx @dptr,a
// ONCE-NEXT: inc dptr
// ONCE-NEXT: mov a,r6
// ONCE-NEXT: movx @dptr,a
// ONCE-NEXT: inc dptr
// ONCE-NEXT: mov a,r5
// ONCE-NEXT: movx @dptr,a
// ONCE-NEXT: inc dptr
// ONCE-NEXT: mov a,r4
// ONCE-NEXT: movx @dptr,a
// ONCE-NEXT: ret

// OFF-NOT: __mcc51_of

uint32_t first, second;
extern uint32_t third, fourth;

NOINLINE void set_first(uint32_t v) { first = v; }
NOINLINE void set_second(uint32_t v) { second = v; }
void set_third(uint32_t v);
void set_fourth(uint32_t v);

volatile uint32_t in = 0x12345678;

NOINLINE void show(void) {
    // CHECK: 12345678 12345679 edcba987 23456780
    sim_hex32(first);
    sim_putc(' ');
    sim_hex32(second);
    sim_putc(' ');
    sim_hex32(third);
    sim_putc(' ');
    sim_hex32(fourth);
    sim_exit();
}

void main(void) {
    set_first(in);
    set_second(in + 1);
    set_third(in ^ 0xffffffff);
    set_fourth(in << 4);
    for (;;) show();
}
