// Loop-invariant operations that become helper calls. Hoisting drops their
// source position, which a call in a function with debug info must have.
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

volatile uint32_t a = 0x00012345, b = 0x00000321;
volatile uint8_t n = 5;

void main(void) {
    uint32_t x = a, y = b, m = 0, d = 0;
    uint8_t count = n;
    for (uint8_t i = 0; i < count; i++) m += (x * y) ^ i;
    for (uint8_t i = 0; i < count; i++) d += (x / (y | 1)) ^ i;
    sim_hex32(m);
    sim_putc(' ');
    sim_hex32(d);
    sim_putc('\n'); // CHECK: 11ccc677 000001cf
    sim_exit();
}
