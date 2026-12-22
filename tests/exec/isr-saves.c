// A handler saves exactly the special registers and R0-R7 that it and its
// calls change. Two handlers interrupt a main line that keeps values in A,
// B, DPTR, the flags and R0-R7: one changes A, B, DPTR and PSW, the other
// only direct memory and so saves nothing.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_isr-saves.asm
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

__sfr __at(0x89) TMOD;
__sfr __at(0x8c) TH0;
__sfr __at(0x8d) TH1;
__sbit __at(0x8c) TR0;
__sbit __at(0x8e) TR1;
__sbit __at(0xa9) ET0;
__sbit __at(0xab) ET1;
__sbit __at(0xaf) EA;

__xdata uint8_t table[64];
volatile __xdata uint8_t isr_log[16];
volatile uint8_t log_i, factor = 37;
volatile __data uint8_t ticks1;

// ASM-LABEL: _timer0_isr$0:
// ASM-NEXT: push acc
// ASM-NEXT: push b
// ASM-NEXT: push dpl
// ASM-NEXT: push dph
// ASM-NEXT: push psw
// ASM-NEXT: push 0x06
// ASM-NEXT: push 0x07
// ASM-NEXT: mov psw,#0x00
// ASM-NOT: push
// ASM: pop 0x07
// ASM-NEXT: pop 0x06
// ASM-NEXT: pop psw
// ASM-NEXT: pop dph
// ASM-NEXT: pop dpl
// ASM-NEXT: pop b
// ASM-NEXT: pop acc
// ASM-NEXT: reti
void timer0_isr(void) __interrupt(1) {
    uint8_t i = log_i;
    isr_log[i & 15] = (uint8_t)(i * factor);
    log_i = i + 1;
}

// ASM-LABEL: _timer1_isr$0:
// ASM-NEXT: inc _ticks1
// ASM-NEXT: reti
void timer1_isr(void) __interrupt(3) {
    ++ticks1;
}

// ASM-LABEL: _unused_isr$0:
// ASM-NEXT: reti
void unused_isr(void) __interrupt(4) {
}

void main(void) {
    for (uint8_t i = 0; i < 64; ++i) table[i] = (uint8_t)(i * 13 + 7);
    TMOD = 0x22; // both timers 8-bit auto-reload
    TH0 = 0x00; // longer than the unoptimized handler, which otherwise starves timer 1
    TH1 = 0xa3;
    TR0 = 1;
    TR1 = 1;
    ET0 = 1;
    ET1 = 1;
    EA = 1;

    uint32_t h = 0x12345678;
    for (uint16_t n = 0; n < 2000; ++n) {
        uint8_t x = table[n & 63];
        h = (h << 5) + (h >> 27) + (uint16_t)(x * (uint8_t)n);
        table[(n * 7) & 63] = (uint8_t)(h ^ (h >> 11));
    }
    // The counter wraps, so look for a change across fewer than 256 ticks.
    uint8_t t0 = ticks1;
    for (volatile uint8_t d = 0; d < 50; ++d) {
    }
    uint8_t moved = ticks1 != t0;
    EA = 0;

    sim_hex32(h);
    uint8_t sum = 0;
    for (uint8_t i = 0; i < 64; ++i) sum += table[i];
    sim_hex8(sum); // CHECK: 90a2cee9a0
    sim_putc('\n');
    // Each log entry holds the product of its latest index.
    uint8_t good = 0, last = log_i;
    for (uint8_t k = 1; k <= 16; ++k) {
        uint8_t i = (uint8_t)(last - k);
        good += isr_log[i & 15] == (uint8_t)(i * 37);
    }
    sim_hex8(good);
    sim_hex8(moved);
    sim_putc('\n'); // CHECK-NEXT: 1001
    sim_exit();
}
