// A __critical function runs with interrupts off and restores EA, whatever
// its size and however few callers it has: inlining may not dissolve it.
// Block-form critical sections nest and restore on early return.
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define FORCED __attribute__((always_inline)) inline
#else
#define FORCED
#endif

__sbit __at(0xaf) EA;
volatile uint8_t in = 5;

static uint8_t once(void) __critical { return EA; }                       // one caller
static uint8_t shared(uint8_t v) __critical { return (uint8_t)(EA + v); } // several
static FORCED uint8_t forced(void) __critical { return EA; }
static uint8_t early(uint8_t v) {
    __critical {
#ifdef __MCC51__
        if (v == 5) return EA;
        v = (uint8_t)(EA + 2);
#else // SDCC rejects a return here
        v = v == 5 ? EA : (uint8_t)(EA + 2);
#endif
    }
    return v;
}

static void show(uint8_t v) {
    sim_hex8(v);
    sim_hex8(EA);
    sim_putc(' ');
}

void main(void) {
    EA = 1;
    show(once());
    show(shared(0x10));
    show(shared(0x20));
    show(forced());
    show(early(in));
    show(early((uint8_t)(in + 1)));
    sim_putc('\n'); // CHECK: 0001 1001 2001 0001 0001 0201
    EA = 0;
    show(shared(0x30));
    show(forced());
    show(early(in));
    show(early((uint8_t)(in + 1)));
    sim_putc('\n'); // CHECK-NEXT: 3000 0000 0000 0200
    sim_exit();
}
