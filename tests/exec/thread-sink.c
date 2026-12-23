// A result that is known on the way into a test skips the test, and work
// that only one path needs happens on that path. Neither may change how
// often or in which order volatile objects are accessed, nor move a read of
// shared data out of its critical section.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --link=--no-promote-data --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_thread-sink.asm
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

__sbit __at(0xaf) EA;

volatile __xdata uint8_t port;
volatile uint8_t six = 6, seven = 7;
__xdata uint8_t trace[16];
uint8_t used;
__xdata uint16_t shared;
__xdata uint8_t table[8];

NOINLINE void note(uint8_t v) { trace[used++ & 15] = v; }

// Below 3 the second test is known to fail, so the first call is the last
// thing on its path, and becomes a jump.
// ASM-LABEL: _known:
// ASM-NOT: call
// ASM-LABEL: _only_one:
NOINLINE void known(uint8_t k) {
    if (k < 3) note((uint8_t)(0x10 + k));
    else port = k;
    if (k == 7) note(port);
}

// The product is needed two tests further on only.
// ASM: {{jz|jnz|cjne}}
// ASM: {{jz|jnz|cjne}}
// ASM: mul ab
// ASM-LABEL: _ordered:
NOINLINE void only_one(uint8_t a, uint8_t b) {
    uint8_t product = (uint8_t)(a * b);
    port = b;
    if (a == 7) {
        port = a;
        if (six == 6) {
            note(product);
            note((uint8_t)(product + 1));
        }
    }
}

// Both reads of the port happen, in this order, whatever the path uses.
NOINLINE uint8_t ordered(uint8_t a) {
    uint8_t first = port;
    port = (uint8_t)(first + 1);
    uint8_t second = port;
    if (a) return first;
    return second;
}

// The store after the read must not be seen by it.
NOINLINE uint8_t old_value(uint8_t i, uint8_t v) {
    uint8_t old = table[i & 7];
    table[i & 7] = v;
    if (v & 1) return old;
    return 0xff;
}

NOINLINE void change(void) { shared = 0x5678; }

// The read stays between disabling and restoring interrupts.
// ASM-LABEL: _snapshot:
// ASM: clr {{0xaf|ea}}
// ASM: mov dptr,#_shared
// ASM: mov {{0xaf|ea}},c
// ASM-LABEL: _main:
NOINLINE uint16_t snapshot(uint8_t want) {
    uint16_t v;
    __critical { v = shared; }
    change();
    if (want) return v;
    return 0;
}

int main(void) {
    for (uint8_t k = 0; k < 10; ++k) known(k);
    // CHECK: 04 10111207 09
    sim_hex8(used);
    sim_putc(' ');
    for (uint8_t i = 0; i < 4; ++i) sim_hex8(trace[i]);
    sim_putc(' ');
    sim_hex8(port);
    sim_putc('\n');
    // CHECK-NEXT: 062a2b06 0002 02
    only_one(seven, seven - 1);
    only_one(six, six);
    sim_hex8(used);
    sim_hex8(trace[4]);
    sim_hex8(trace[5]);
    sim_hex8(port);
    sim_putc(' ');
    port = 0;
    sim_hex8(ordered(1));
    sim_hex8(ordered(0));
    sim_putc(' ');
    sim_hex8(port);
    sim_putc('\n');
    // CHECK-NEXT: 00ff0402
    table[3] = 0;
    sim_hex8(old_value(3, 1));
    sim_hex8(old_value(3, 4));
    sim_hex8(old_value(3, 5));
    table[3] = 2;
    sim_hex8(old_value(11, 7));
    sim_putc('\n');
    // CHECK-NEXT: 12340000
    shared = 0x1234;
    sim_hex16(snapshot(1));
    sim_hex16(snapshot(0));
    sim_putc('\n');
    sim_exit();
    return 0;
}
