// 64-bit division in main and in a timer handler. When the divisor's
// high bytes are known to be zero, both contexts fit in direct RAM.
// Hide those zeros behind a volatile load to force XRAM frames again.
// Both versions must compute the same results, regardless of ISR timing.
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: echo '#define NARROW' > %t.c
// RUN: cat %s >> %t.c
// RUN: %run %t.c | FileCheck %s
// RUN: %mcc51 -c -I %S %t.c -o %t.narrow.bc
// RUN: %mcc51 link -v %t.narrow.bc -o %t.narrow.hex 2>&1 | FileCheck %s --check-prefix=FIT
// FIT-NOT: XRAM frames for the values
// FIT: frames {{.*}}xovl 0
// RUN: %mcc51 -c -I %S %s -o %t.bc
// RUN: %mcc51 link -v %t.bc -o %t.hex 2>&1 | FileCheck %s --check-prefix=LAYOUT
// LAYOUT: XRAM frames for the values of {{.*}}__mcc51_udiv64
#include "sim.h"

__sfr __at(0x89) TMOD;
__sfr __at(0x8c) TH0;
__sbit __at(0x8c) TR0;
__sbit __at(0xa9) ET0;
__sbit __at(0xaf) EA;

#ifdef NARROW
#define DIVISOR_HIGH 0
#else
volatile uint64_t divisor_high;
#define DIVISOR_HIGH divisor_high
#endif

static uint64_t step(uint64_t x, uint8_t k) {
    return (x * 0x100000001b3ULL) ^ (x / (DIVISOR_HIGH | (uint8_t)(k | 1))) ^ (x % (uint8_t)((uint8_t)(k + 7) | 1));
}

volatile uint64_t isr_acc = 0x0123456789abcdefULL;
volatile uint8_t isr_n;

void timer0_isr(void) __interrupt(1) {
    if (isr_n < 10) {
        isr_acc = step(isr_acc, (uint8_t)(isr_n * 5));
        ++isr_n;
    } else {
        ET0 = 0;
    }
}

static void put64(uint64_t v) {
    sim_hex32((uint32_t)(v >> 32));
    sim_hex32((uint32_t)v);
    sim_putc('\n');
}

void main(void) {
    TMOD = 0x02;
    TH0 = 0x40;
    TR0 = 1;
    ET0 = 1;
    EA = 1;
    uint64_t acc = 0xcbf29ce484222325ULL;
    for (uint8_t k = 0; k < 40; ++k) acc = step(acc, k);
    while (isr_n < 10) {
    }
    EA = 0;
    put64(acc);
    put64(isr_acc);
    // Python: the same steps on its integers.
    // CHECK: 5dbf3c3e7bb614fd
    // CHECK-NEXT: 348177f2141b1b90
    sim_exit();
}
