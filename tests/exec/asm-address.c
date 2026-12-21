// Assembly stores a function's address, and C calls it through a pointer.
// The frames of leaf and outer must not overlap. In the second program the
// assembly is in another unit than the function.
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run %s %S/Inputs/asm-address.c | FileCheck %s
#include "sim.h"

typedef uint8_t (*fn_t)(uint8_t);
__xdata fn_t fp;
volatile uint8_t three = 3;

__attribute__((noinline)) uint8_t leaf(uint8_t n) {
    volatile uint8_t a = n, b = n;
    a += three;
    b += a;
    return a + b;
}

__attribute__((noinline)) uint8_t outer(uint8_t n) {
    volatile uint8_t l = n, m = n + 1;
    uint8_t r = fp(9);
    return l * 16 + m + (r - 33);
}

__attribute__((weak)) void set(void) {
    __asm__("mov dptr,#_fp\n"
            "mov a,#_leaf\n"
            "movx @dptr,a\n"
            "inc dptr\n"
            "mov a,#(_leaf >> 8)\n"
            "movx @dptr,a");
}

void main(void) {
    set();
    sim_hex8(outer(three)); // CHECK: 34
    sim_putc('\n');
    sim_exit();
}
