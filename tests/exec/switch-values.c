// A switch that only selects constants becomes a table of values, a bit
// mask or arithmetic instead of a jump table. Indices below, above and in
// a hole of the range still get the default, also when an interrupt handler
// does the lookup while main is in the middle of its own.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_switch-values.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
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

// ASM-LABEL: _bytes:
// ASM-NOT: jmp @a+dptr
// ASM: movc a,@a+dptr
// ASM-NOT: jmp @a+dptr
// ASM: ret
NOINLINE uint8_t bytes(uint8_t v) {
    switch (v) {
    case 0x20: return 0x31;
    case 0x21: return 0x02;
    case 0x22: return 0xf3;
    case 0x23: return 0x64;
    case 0x25: return 0x97;
    case 0x26: return 0x18;
    case 0x27: return 0xb9;
    default: return 0xee;
    }
}

// ASM-LABEL: _words:
// ASM-NOT: jmp @a+dptr
// ASM: ret
NOINLINE uint16_t words(uint16_t v) {
    switch (v) {
    case 0x7e10: return 0x1234;
    case 0x7e11: return 0xfedc;
    case 0x7e12: return 0x0001;
    case 0x7e13: return 0x8000;
    case 0x7e14: return 0x55aa;
    default: return 0xffff;
    }
}

// ASM-LABEL: _flags:
// ASM-NOT: jmp @a+dptr
// ASM: ret
NOINLINE uint8_t flags(uint8_t v) {
    switch (v) {
    case 1: case 4: case 5: return 1;
    default: return 0;
    }
}

// ASM-LABEL: _linear:
// ASM-NOT: jmp @a+dptr
// ASM: ret
NOINLINE uint8_t linear(uint8_t v) {
    switch (v) {
    case 0: return 5;
    case 1: return 8;
    case 2: return 11;
    case 3: return 14;
    case 4: return 17;
    default: return 0;
    }
}

volatile uint8_t ticks, wrong;
// Not the same function: SDCC would need it reentrant.
static uint8_t in_handler(uint8_t v) {
    switch (v) {
    case 0: return 0x41;
    case 1: return 0x07;
    case 2: return 0xc3;
    case 3: return 0x5e;
    default: return 0x99;
    }
}
void timer0(void) __interrupt(1) {
    static const uint8_t expected[] = {0x41, 0x07, 0xc3, 0x5e, 0x99, 0x99, 0x99, 0x99};
    uint8_t i = ticks & 7;
    if (in_handler(i) != expected[i]) wrong = 1;
    ++ticks;
}

void main(void) {
    uint16_t sum = 0, again;
    uint8_t v = 0, round = 0;
    TMOD = 0x02;
    TH0 = 0x47;
    ET0 = 1;
    TR0 = 1;
    EA = 1;
    do {
        again = sum;
        sum = 0;
        do {
            sum = (uint16_t)(sum * 5 + bytes(v));
            sum = (uint16_t)(sum * 3 + words((uint16_t)(0x7e00 | v)));
            sum = (uint16_t)(sum * 7 + flags(v));
            sum = (uint16_t)(sum * 5 + linear(v));
        } while (++v);
        if (round && sum != again) wrong = 1;
    } while (++round < 4);
    EA = 0;
    sim_hex16(sum);
    sim_putc(' ');
    sim_hex8(bytes(v + 0x1f));
    sim_hex8(bytes(v + 0x20));
    sim_hex8(bytes(v + 0x24));
    sim_hex8(bytes(v + 0x27));
    sim_hex8(bytes(v + 0x28));
    sim_putc(' ');
    sim_hex16(words((uint16_t)(v + 0x7e14)));
    sim_hex16(words((uint16_t)(v + 0x7f14)));
    sim_putc(' ');
    sim_hex8(flags(v + 4));
    sim_hex8(flags(v + 6));
    sim_hex8(linear(v + 4));
    sim_hex8(linear(v + 5));
    sim_putc(ticks > 8 && !wrong ? 'Y' : 'N');
    sim_putc('\n');
    // CHECK: {{[0-9a-f]+}} ee31eeb9ee 55aaffff 01001100Y
    sim_exit();
}
