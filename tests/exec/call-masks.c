// A direct call changes only the registers its callee writes, itself or
// through its own calls, so values live across it stay in the others.
// Calls through pointers change all registers. A function shared by main
// and a handler keeps one copy when both copies write the same registers.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_call-masks.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=--demote-all %s | FileCheck %s
#include "sim.h"

__sfr __at(0x89) TMOD;
__sfr __at(0x8c) TH0;
__sbit __at(0x8c) TR0;
__sbit __at(0xa9) ET0;
__sbit __at(0xaf) EA;

#define NOINLINE __attribute__((noinline))

NOINLINE static uint8_t mix(uint8_t x) { return (uint8_t)(x * 3 + 1); }
NOINLINE static uint8_t deep(uint8_t x) { return mix(x) ^ 0x5a; }
NOINLINE static uint16_t wide(uint16_t a, uint16_t b) { return (uint16_t)(a * 7 + (b >> 3) + (a ^ b)); }
NOINLINE uint8_t shared(uint8_t x) { return (uint8_t)((x << 1) ^ (x >> 2) ^ 0x33); }
uint8_t (*volatile through)(uint8_t) = mix;

volatile uint8_t seed_a = 0x11, seed_b = 0x82, seed_c = 0xf0;
volatile uint8_t isr_acc = 0x5c, isr_n;

void timer0_isr(void) __interrupt(1) {
    if (isr_n < 10) {
        isr_acc = shared(isr_acc) + isr_n;
        ++isr_n;
    } else {
        ET0 = 0;
    }
}

void main(void) {
    TMOD = 0x02;
    TH0 = 0x40;
    TR0 = 1;
    ET0 = 1;
    EA = 1;
    uint8_t a = seed_a, b = seed_b, c = seed_c, s = 0;
    uint16_t sum = 0x1234;
    for (uint8_t k = 0; k < 16; ++k) {
        a = mix(a) + b;
        b = deep(b) ^ a;
        c = through(c) + a + b;
        s = shared(s ^ k) + c;
        sum += wide((uint16_t)(a << 8 | b), (uint16_t)(c << 8 | s));
    }
    while (isr_n < 10) {
    }
    EA = 0;
    sim_hex8(a);
    sim_hex8(b);
    sim_hex8(c);
    sim_hex8(s);
    sim_putc(' ');
    sim_hex16(sum);
    sim_putc(' ');
    sim_hex8(isr_acc);
    sim_putc('\n');
    // Python: the same steps on its integers.
    // CHECK: 143fe550 0b9e e6
    sim_exit();
}
// ASM-NOT: _shared.isr1:
