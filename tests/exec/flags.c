// A byte that starts at 0 and only ever holds 0 or 1 becomes a bit, also if
// it is volatile, is stored a computed truth value, or is shared with an
// interrupt handler. A byte that may hold another value, starts at 1 or has
// its address taken stays a byte.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_flags.asm
// RUN: FileCheck %s --check-prefix=STAMP < %t/prog.mcc51.json
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=--no-promote-data %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"
#include <stdbool.h>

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

volatile uint8_t in;
volatile bool computed;
volatile uint8_t ticked;  // 0 or 1, from an interrupt
bool copied;
volatile uint8_t wider;   // also holds 2
volatile bool set = true; // starts at 1
bool pointed;             // written through a pointer
bool *volatile pointer = &pointed;

// STAMP: "space": "bit"
// STAMP-NEXT: "symbol": "_computed"
// STAMP: "space": "bit"
// STAMP-NEXT: "symbol": "_copied"
// STAMP: "space": "bit"
// STAMP-NEXT: "symbol": "_ticked"
// STAMP-NOT: "space": "bit"

// One write.
// ASM-LABEL: _raise:
// ASM: setb _computed
// ASM-NOT: _computed
// ASM: ret
NOINLINE void raise(void) { computed = true; }

// Two reads and a write of a volatile flag.
// ASM-LABEL: _again:
// ASM: _computed
// ASM: _computed
// ASM: _computed
// ASM-NOT: _computed
// ASM: ret
NOINLINE void again(void) { computed = computed & computed; }

NOINLINE void compare(uint8_t limit) {
    computed = in < limit;
    copied = computed;
}

void timer0(void) __interrupt(1) { ticked = 1; }

static void show(void) {
    sim_hex8(computed);
    sim_hex8(copied);
    sim_hex8(wider);
    sim_hex8(set);
    sim_hex8(pointed);
    sim_putc(' ');
}

void main(void) {
    show();
    // CHECK: 0000000100
    raise();
    again();
    show();
    // CHECK-SAME: 0100000100
    in = 7;
    compare(8);
    wider = 2;
    set = false;
    *pointer = true;
    show();
    // CHECK-SAME: 0101020001
    compare(7);
    wider = (uint8_t)(wider + copied);
    show();
    // CHECK-SAME: 0000020001
    TMOD = 0x02;
    TH0 = 0;
    ET0 = 1;
    EA = 1;
    TR0 = 1;
    while (!ticked) {}
    TR0 = 0;
    ticked = 0;
    sim_hex8(ticked);
    sim_putc('\n');
    // CHECK-SAME: 00
    sim_exit();
}
