// A branch to a block that only jumps goes to the jump's target instead,
// such as a loop's back edge after its exit test. Loops, else-if chains
// and a switch whose cases share code, outside any handler.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: python3 %S/Inputs/jumpchains.py %t/u0_thread-jumps.asm | FileCheck %s --check-prefix=CHAINS
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
// CHAINS: chains: 0
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

__xdata uint8_t src[300], dst[600];
volatile uint8_t front;

NOINLINE static void copy(void) {
    __xdata uint8_t *d = front ? dst : dst + 300;
    const __xdata uint8_t *s = src;
    do {
        *d++ = *s++;
    } while (s != src + 300);
}

NOINLINE static uint8_t classify(uint8_t x) {
    uint8_t r;
    if (x < 10) r = 1;
    else if (x < 50) r = 2;
    else if (x < 100) r = 3;
    else if (x & 1) r = 4;
    else r = 5;
    return r;
}

volatile uint8_t sink;
NOINLINE static uint8_t pick(uint8_t x) {
    uint8_t r = 0;
    switch (x & 7) {
    case 0: r = 3; break;
    case 1: r = 9; break;
    case 2: sink = 1; r = 4; break;
    case 3: r = 7; break;
    case 5: sink = 2; break;
    default: r = x; break;
    }
    return r + 1;
}

void main(void) {
    for (uint16_t i = 0; i < 300; ++i) src[i] = (uint8_t)(i * 7 + 3);
    copy();
    uint16_t s = 0;
    for (uint16_t i = 0; i < 300; ++i) s = (uint16_t)(s * 3 + dst[300 + i]);
    sim_hex16(s);
    uint8_t c = 0, p = 0;
    for (uint16_t x = 0; x < 256; ++x) {
        c = (uint8_t)(c * 5 + classify((uint8_t)x));
        p = (uint8_t)(p * 3 + pick((uint8_t)x));
    }
    sim_hex8(c);
    sim_hex8(p);
    sim_putc('\n'); // CHECK: dfd2bec0
    sim_exit();
}
