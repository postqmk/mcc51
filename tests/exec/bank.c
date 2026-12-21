// A handler may interrupt code that runs on another register bank: a
// lower-priority __using handler, or assembly that selected a bank itself.
// A bank-0 handler must select bank 0 as well as save it. Otherwise its
// register operands and its direct (ar) operands name different bytes, and
// it overwrites the interrupted bank.
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

__sfr __at(0xa8) IE;
__sfr __at(0xb8) IP;
__sbit __at(0x8d) TF0;
__sbit __at(0x8f) TF1;

volatile uint8_t seed = 12, high_ran, low_kept, done;
volatile uint16_t high_result;
volatile uint8_t table[4] = {0x10, 0x20, 0x30, 0x40};
volatile uint8_t bank1[8], bank0[8];

static NOINLINE uint16_t mix(uint16_t a) { return (uint16_t)((a << 1) + 1); }

// High priority, bank 0, with enough live values to use every register.
void high(void) __interrupt(3) {
    uint8_t a = table[0], b = table[1], c = table[2], d = table[3];
    uint8_t i = (uint8_t)(seed & 3);
    uint16_t m = mix((uint16_t)(seed + 5));
    high_result = (uint16_t)(m + a + b + c + d + table[i]);
    ++high_ran;
}

// Low priority, bank 1: x must survive the nested handler.
void low(void) __interrupt(1) __using(1) {
    uint8_t x = seed;
    TF1 = 1;
    while (!high_ran) {
    }
    low_kept = x;
    done = 1;
}

// Fill both banks, take a high interrupt while bank 1 is selected, and
// store what both banks hold afterwards.
void preempted(void) __naked {
    __asm
        mov  psw,#0x00
        mov  r0,#0xa0
        mov  r1,#0xa1
        mov  r2,#0xa2
        mov  r3,#0xa3
        mov  r4,#0xa4
        mov  r5,#0xa5
        mov  r6,#0xa6
        mov  r7,#0xa7
        mov  psw,#0x08
        mov  r0,#0xb0
        mov  r1,#0xb1
        mov  r2,#0xb2
        mov  r3,#0xb3
        mov  r4,#0xb4
        mov  r5,#0xb5
        mov  r6,#0xb6
        mov  r7,#0xb7
        setb 0x8f
        nop
        nop
        nop
        mov  dptr,#_bank1
        mov  a,r0
        movx @dptr,a
        inc  dptr
        mov  a,r1
        movx @dptr,a
        inc  dptr
        mov  a,r2
        movx @dptr,a
        inc  dptr
        mov  a,r3
        movx @dptr,a
        inc  dptr
        mov  a,r4
        movx @dptr,a
        inc  dptr
        mov  a,r5
        movx @dptr,a
        inc  dptr
        mov  a,r6
        movx @dptr,a
        inc  dptr
        mov  a,r7
        movx @dptr,a
        mov  psw,#0x00
        mov  dptr,#_bank0
        mov  a,r0
        movx @dptr,a
        inc  dptr
        mov  a,r1
        movx @dptr,a
        inc  dptr
        mov  a,r2
        movx @dptr,a
        inc  dptr
        mov  a,r3
        movx @dptr,a
        inc  dptr
        mov  a,r4
        movx @dptr,a
        inc  dptr
        mov  a,r5
        movx @dptr,a
        inc  dptr
        mov  a,r6
        movx @dptr,a
        inc  dptr
        mov  a,r7
        movx @dptr,a
        ret
    __endasm;
}

void main(void) {
    IP = 0x08; // timer 1 high
    IE = 0x8a;
    TF0 = 1;
    while (!done) {
    }
    sim_hex8(low_kept);
    sim_putc(' ');
    sim_hex16(high_result);
    sim_putc('\n'); // CHECK: 0c 00d3
    high_result = 0;
    preempted();
    IE = 0;
    sim_hex8(high_ran);
    sim_putc(' ');
    sim_hex16(high_result);
    sim_putc('\n'); // CHECK-NEXT: 02 00d3
    for (uint8_t i = 0; i < 8; ++i) sim_hex8(bank1[i]);
    sim_putc('\n'); // CHECK-NEXT: b0b1b2b3b4b5b6b7
    for (uint8_t i = 0; i < 8; ++i) sim_hex8(bank0[i]);
    sim_putc('\n'); // CHECK-NEXT: a0a1a2a3a4a5a6a7
    sim_hex16(mix(seed));
    sim_putc('\n'); // CHECK-NEXT: 0019
    sim_exit();
}
