// Most results are computed in A. A caller that goes on with A needs no
// move from R7 then, and if no caller reads a result register the callee
// does not set it. A function that is also called through a pointer or
// shared with an interrupt keeps the usual convention.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=--no-outline %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_acc-result.asm
// RUN: %run %s | FileCheck %s
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=--demote-all %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

__sbit __at(0x8c) TR0;
__sbit __at(0x8d) TF0;
__sbit __at(0xa9) ET0;
__sbit __at(0xaf) EA;

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

volatile uint8_t in, wide, ticks;
volatile uint8_t out[4];

// ASM-LABEL: _pointed:
// ASM: mov r7,a
// ASM-NEXT: ret
NOINLINE static uint8_t pointed(void) { return in + 3; }
uint8_t (*volatile fp)(void) = pointed;

// main tests A as direct left it.
// ASM-LABEL: _main:
// ASM: call _direct
// ASM-NOT: mov a,
// ASM: j{{n?}}z

// ASM-LABEL: _direct:
// ASM-NOT: r7
// ASM: ret
NOINLINE static uint8_t direct(void) { return in ^ 0x5a; }

// Two ways out, one of them a branch straight to the return.
NOINLINE static uint8_t ways(uint8_t x) {
    uint8_t v = in & x;
    if (v) out[0] = x;
    return v;
}

// The caller wants only the low byte.
// ASM-LABEL: _word:
// ASM-NOT: r6
// ASM: ret
NOINLINE static uint16_t word(void) {
    uint16_t v = (uint16_t)(in << 8 | wide);
    out[1] = v >> 8;
    return v + 0x0102;
}

// The result passes through a call in return position.
NOINLINE static uint8_t outer(void) {
    out[2] = 7;
    return direct();
}

// Some callers go on with A, another needs the value again later.
NOINLINE static uint8_t both(void) { return in - 1; }

NOINLINE static uint8_t shared(uint8_t x) {
    uint8_t v = (uint8_t)(x + in);
    if (v == 0x11) v = wide;
    return v;
}

void timer0(void) __interrupt(1) { ticks = shared(ticks) ? 0x99 : 0x66; }

void main(void) {
    in = 0x5a;
    sim_hex8(direct() ? 1 : 2);
    in = 0x5b;
    sim_hex8(direct() ? 1 : 2);
    // CHECK: 0201
    sim_hex8(ways(0x5b));
    sim_hex8(ways(0xa4) ? 1 : 2);
    sim_hex8(out[0]);
    // CHECK-SAME: 5b025b
    wide = 0xff;
    sim_hex8((uint8_t)word());
    sim_hex8(out[1]);
    // CHECK-SAME: 015b
    sim_hex8(fp());
    sim_hex8(pointed() ? 1 : 2);
    // CHECK-SAME: 5e01
    sim_hex8(outer() == 1 ? 3 : 4);
    sim_hex8(out[2]);
    // CHECK-SAME: 0307
    // Doubles A, not a register that the callee no longer sets.
    sim_hex8((uint8_t)(direct() << 1));
    // CHECK-SAME: 02
    if (both()) out[3] = 9;
    uint8_t b = both();
    sim_hex8(out[3]);
    sim_hex8(b);
    // CHECK-SAME: 095a
    ticks = 1;
    TR0 = 0;
    TF0 = 1;
    ET0 = 1;
    EA = 1;
    while (ticks == 1) {
    }
    EA = 0;
    sim_hex8(ticks);
    sim_hex8(shared(0xb6));
    sim_hex8(shared(0x01) ? 1 : 2);
    // CHECK-SAME: 99ff01
    sim_exit();
}
