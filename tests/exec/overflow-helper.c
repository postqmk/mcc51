// A checked multiplication that needs no runtime helper, in a program that
// uses none.
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
#include "sim.h"

volatile int8_t a = -5, c = 3;
volatile uint8_t b = 116, d = 7;

void main(void) {
    int8_t r;
    sim_hex8(__builtin_mul_overflow(a, b, &r));
    sim_hex8((uint8_t)r);
    sim_putc('\n'); // CHECK: 01bc
    sim_hex8(__builtin_mul_overflow(c, d, &r));
    sim_hex8((uint8_t)r);
    sim_putc('\n'); // CHECK-NEXT: 0015
    sim_exit();
}
