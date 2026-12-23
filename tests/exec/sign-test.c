// Comparisons with 0 and -1 that only depend on the sign look at the top
// byte alone: x < 0, x >= 0, x > -1 and x <= -1, as branches and as values.
// x > 0 and x <= 0 depend on every byte and must not take that path.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_sign-test.asm
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

uint8_t hits;

#define TESTS(name, type)                                                                              \
    NOINLINE void name##_branch(type x) {                                                              \
        hits = 0;                                                                                      \
        if (x < 0) hits |= 1;                                                                          \
        if (x >= 0) hits |= 2;                                                                         \
        if (x > -1) hits |= 4;                                                                         \
        if (x <= -1) hits |= 8;                                                                        \
        if (x > 0) hits |= 16;                                                                         \
        if (x <= 0) hits |= 32;                                                                        \
    }                                                                                                  \
    NOINLINE uint8_t name##_neg(type x) { return x < 0; }                                              \
    NOINLINE uint8_t name##_pos(type x) { return x > -1; }                                             \
    NOINLINE uint8_t name##_above(type x) { return x > 0; }                                            \
    void name##_show(type x) {                                                                         \
        name##_branch(x);                                                                              \
        sim_hex8(hits);                                                                                \
        sim_hex8((uint8_t)(name##_neg(x) | (name##_pos(x) << 1) | (name##_above(x) << 2)));            \
        sim_putc(' ');                                                                                 \
    }

TESTS(b, int8_t)
TESTS(w, int16_t)
TESTS(l, int32_t)

// ASM-LABEL: _stop:
// ASM-NOT: subb
// ASM: ret
// ASM-LABEL: _go:
// ASM-NOT: subb
// ASM: ret
// ASM-LABEL: _end:
NOINLINE void stop(int16_t x) {
    if (x < 0) hits = 1;
}
NOINLINE void go(int16_t x) {
    if (x > -1) hits = 2;
}
NOINLINE void end(void) { hits = 0; }

int main(void) {
    // Negative: 2901. Zero: 2602. Positive: 1606.
    // CHECK: 2901 2901 2602 1606 1606
    b_show(-128);
    b_show(-1);
    b_show(0);
    b_show(1);
    b_show(127);
    sim_putc('\n');
    // CHECK-NEXT: 2901 2901 2901 2602 1606 1606 1606 1606
    w_show(-32767 - 1);
    w_show(-256);
    w_show(-1);
    w_show(0);
    w_show(1);
    w_show(0x80);
    w_show(0x100);
    w_show(0x7fff);
    sim_putc('\n');
    // CHECK-NEXT: 2901 2901 2901 2602 1606 1606 1606
    l_show(-2147483647L - 1);
    l_show(-65536L);
    l_show(-1);
    l_show(0);
    l_show(0x80);
    l_show(0x8000L);
    l_show(0x7fffffffL);
    sim_putc('\n');
    // CHECK-NEXT: 010002
    end();
    stop(-5);
    sim_hex8(hits);
    end();
    go(-5);
    sim_hex8(hits);
    go(5);
    sim_hex8(hits);
    sim_putc('\n');
    sim_exit();
    return 0;
}
