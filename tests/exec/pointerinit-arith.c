// Known limitation. In a static initializer, arithmetic after the
// conversion makes Clang's constant evaluator forget the address space: it
// emits the bare number as a generic pointer, which the link cannot tell
// from a pointer deliberately made from a small integer. Do the arithmetic
// on the __xdata pointer instead (pointerinit.c).
// XFAIL: *
// RUN: %run %s | FileCheck %s
#include "sim.h"

#define RAW 0x0e10
volatile __xdata __at(RAW) uint8_t raw[4];
uint8_t *volatile outer = (uint8_t *)(__xdata uint8_t *)RAW + 2;

void main(void) {
    raw[2] = 0x53;
    sim_hex8(*outer);
    sim_putc('\n'); // CHECK: 53
    sim_exit();
}
