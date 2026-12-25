// Constants of up to 7 bytes fill the space between the vectors, 5 behind a
// handler's ljmp and 7 behind an unused vector. Nothing goes behind the
// last vector, and what finds no room stays in CONST. The handlers still
// run, and the constants keep their values through every kind of pointer.
// RUN: rm -rf %t && mkdir -p %t/std %t/sh
// RUN: %run --keep %t/std %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/std/prog_crt0.asm
// RUN: FileCheck %s --check-prefix=REST < %t/std/u0_vector-gaps.asm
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
__sfr __at(0x8d) TH1;
__sbit __at(0x8c) TR0;
__sbit __at(0x8e) TR1;
__sbit __at(0xa9) ET0;
__sbit __at(0xab) ET1;
__sbit __at(0xaf) EA;

// ASM: ljmp __mcc51_start
// ASM-NEXT: reti
// ASM-NEXT: .globl _seven
// ASM-NEXT: _seven:
// ASM-NEXT: .byte
// ASM-NEXT: ljmp _timer0_isr
// ASM-NEXT: .globl _four
// ASM-NEXT: _four:
// ASM-NEXT: .byte
// ASM-NEXT: .ds 1
// ASM-NEXT: reti
// ASM-NEXT: .globl _six
// ASM-NEXT: _six:
// ASM-NEXT: .byte
// ASM-NEXT: .ds 1
// ASM-NEXT: ljmp _timer1_isr
// ASM-NEXT: __mcc51_start:
// REST-NOT: _seven:
// REST: .area CONST
// REST-DAG: _six2:
// REST-DAG: _eight:
const uint8_t four[4] = {0x41, 0x42, 0x43, 0x44};
const uint8_t six[6] = {0x61, 0x62, 0x63, 0x64, 0x65, 0x66};
const uint8_t six2[6] = {0x69, 0x6a, 0x6b, 0x6c, 0x6d, 0x6e};
const uint8_t seven[7] = {0x71, 0x72, 0x73, 0x74, 0x75, 0x76, 0x77};
const uint8_t eight[8] = {0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88};

volatile uint8_t ticks0, ticks1;

void timer0_isr(void) __interrupt(1) { ++ticks0; }
void timer1_isr(void) __interrupt(3) { ++ticks1; }

NOINLINE void show(const uint8_t *p, uint8_t n) {
    while (n--) sim_hex8(*p++);
    sim_putc('\n');
}

volatile uint8_t at;

void main(void) {
    TMOD = 0x22;
    TH0 = TH1 = 0;
    TR0 = TR1 = 1;
    ET0 = ET1 = 1;
    EA = 1;
    while (ticks0 < 3 || ticks1 < 3) {}
    EA = 0;
    show(four, sizeof four);   // CHECK: 41424344
    show(six, sizeof six);     // CHECK: 616263646566
    show(six2, sizeof six2);   // CHECK: 696a6b6c6d6e
    show(seven, sizeof seven); // CHECK: 71727374757677
    show(eight, sizeof eight); // CHECK: 8182838485868788
    at = 3;
    sim_hex8(four[at]);
    sim_hex8(six[at]);
    sim_hex8(seven[at]);
    sim_putc('\n'); // CHECK: 446474
    sim_exit();
}
