// Loops that count to a constant test their exit at the end, with one cjne
// when the counter steps by one. The number of rounds and the counter's
// values must not change: one round, the ends of 8 and 16 bits, other
// starts, steps and directions, signed counters, and early exits. SDCC
// 4.6.0 drops the 32-bit loop altogether: its defect, kept visible.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s --check-prefixes=CHECK,MCC51
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_counted-loops.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s --check-prefixes=CHECK,MCC51
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s --check-prefixes=CHECK,MCC51
// RUN: %run -O0 %s | FileCheck %s --check-prefixes=CHECK,MCC51
// RUN: %run-sdcc %s | FileCheck %s --check-prefixes=CHECK,SDCC
#include "sim.h"

// CHECK: 0011 a168
// CHECK-NEXT: 0001 0000
// CHECK-NEXT: 00ff 692b
// CHECK-NEXT: 00ff 692b
// CHECK-NEXT: 0100 3c80
// CHECK-NEXT: 0101 b680
// CHECK-NEXT: 0400 f200
// CHECK-NEXT: 00ff 142b
// CHECK-NEXT: 0010 4fe8
// CHECK-NEXT: 0021 6a31
// CHECK-NEXT: 0025 43de
// CHECK-NEXT: 007f 98b7
// CHECK-NEXT: 00ff beab
// CHECK-NEXT: 0132 2e29
// MCC51-NEXT: 0020 9b90
// SDCC-NEXT: 0000 0000
// CHECK-NEXT: 0b 0007 0253
// CHECK-NEXT: 1e 0010 a188
// CHECK-NEXT: 00 0000 0000
// CHECK-NEXT: 002a a70d
// CHECK-NEXT: 00010009

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

volatile uint16_t rounds, sum;
volatile uint8_t stop;

static void show(void) {
    sim_hex16(rounds);
    sim_putc(' ');
    sim_hex16(sum);
    sim_putc('\n');
    rounds = sum = 0;
}

#define BODY(i) (++rounds, sum = (uint16_t)(sum * 3 + (uint16_t)(i)))
#define LOOP(name, type, from, test, step) \
    NOINLINE void name(void) { for (type i = from; test; step) BODY(i); show(); }

// One jump, back to the start of the body.
// ASM-LABEL: _up17:
// ASM: [[TOP:_up17\$[1-9][0-9]*]]:
// ASM-NOT: {{jmp|jn?c}}
// ASM: cjne {{a|r[0-7]}},#0x11,[[TOP]]
LOOP(up17, uint8_t, 0, i < 17, ++i)
LOOP(once, uint8_t, 0, i < 1, ++i)
LOOP(up255, uint8_t, 0, i < 255, ++i)
LOOP(most8, uint8_t, 0, i != 255, ++i)
LOOP(up256, uint16_t, 0, i < 256, ++i)
LOOP(up257, uint16_t, 0, i < 257, ++i)
LOOP(up1024, uint16_t, 0, i < 1024, ++i)
LOOP(most16, uint16_t, 0xff00, i < 0xffff, ++i)
LOOP(upto, uint8_t, 5, i <= 20, ++i)
LOOP(step3, uint8_t, 1, i < 100, i += 3)
LOOP(down, uint8_t, 40, i > 3, --i)
LOOP(sign, int8_t, -100, i < 27, ++i)
LOOP(signto, int8_t, -128, i < 127, ++i)
LOOP(sign16, int16_t, -300, i <= 5, ++i)
LOOP(wide, uint32_t, 0xfff0, i < 0x10010, ++i)

NOINLINE void early(uint8_t at) {
    uint8_t i;
    for (i = 0; i < 30; ++i) {
        if (i == at) break;
        if (i & 4) continue;
        BODY(i);
    }
    sim_hex8(i);
    sim_putc(' ');
    show();
}

NOINLINE void nested(void) {
    for (uint8_t i = 2; i < 9; ++i)
        for (uint8_t j = 0; j < 6; ++j) BODY(i * 16 + j);
    show();
}

// Only the last value stored is needed, so the body becomes just the step.
uint16_t kept[4];
NOINLINE uint16_t last2(void) {
    for (uint16_t i = 0; i < 2; ++i) kept[1] = i;
    return kept[1];
}
NOINLINE uint16_t last9(void) {
    for (uint8_t i = 3; i <= 9; ++i) kept[2] = i;
    return kept[2];
}

void main(void) {
    up17();
    once();
    up255();
    most8();
    up256();
    up257();
    up1024();
    most16();
    upto();
    step3();
    down();
    sign();
    signto();
    sign16();
    wide();
    stop = 11;
    early(stop);
    stop = 30;
    early(stop);
    stop = 0;
    early(stop);
    nested();
    sim_hex16(last2());
    sim_hex16(last9());
    sim_putc('\n');
    sim_exit();
}
