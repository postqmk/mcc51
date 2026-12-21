// Copy between XDATA buffers across two units: zero length, one byte and a
// copy crossing several 256-byte pages, with sentinels on both sides.
// RUN: %run %s %S/Inputs/xcopy-lib.c | FileCheck %s
// RUN: %run-sdcc %s %S/Inputs/xcopy-lib.c | FileCheck %s
#include "sim.h"

void xcopy(__xdata uint8_t *dst, const __xdata uint8_t *src, uint16_t n);
uint16_t xsum(const __xdata uint8_t *p, uint16_t n);

__xdata uint8_t a[600];
__xdata uint8_t b[600];
volatile uint16_t count = 520;
volatile uint8_t seed = 3;

void main(void) {
    uint8_t s = seed;
    for (uint16_t i = 0; i < sizeof a; ++i) {
        a[i] = s;
        s = (uint8_t)(s * 5 + 1);
    }
    for (uint16_t i = 0; i < sizeof b; ++i) b[i] = 0xee;

    xcopy(b + 10, a, 0);
    sim_hex8(b[10]); // CHECK: ee
    sim_putc('\n');

    xcopy(b + 10, a + 1, 1);
    sim_hex8(b[9]);
    sim_hex8(b[10]);
    sim_hex8(b[11]); // CHECK-NEXT: ee10ee
    sim_putc('\n');

    uint16_t n = count;
    xcopy(b + 20, a + 7, n);
    sim_hex8(b[19]);
    sim_hex8(b[20 + n]); // CHECK-NEXT: eeee
    sim_putc('\n');
    sim_hex16(xsum(b + 20, n));
    sim_putc(' ');
    sim_hex16(xsum(a + 7, n)); // CHECK-NEXT: 2c34 2c34
    sim_putc('\n');
    sim_hex16(xsum(b, sizeof b)); // CHECK-NEXT: 6452
    sim_putc('\n');
    sim_exit();
}
