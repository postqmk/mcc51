// Overflow checks of 64-bit products. The optimizer turns the hand-written
// test into llvm.umul.with.overflow.i64. Mixing int64_t with uint64_t makes
// Clang check at 65 bits, and int32_t times uint32_t into uint64_t leaves a
// plain 65-bit product once the optimizer drops a check that always passes.
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
#include "sim.h"

volatile uint64_t ua[] = {0x100000000ULL, 3, 0xffffffffffffffffULL, 0x123456789ULL};
volatile uint64_t ub[] = {0x100000000ULL, 5, 1, 0xe0000000ULL};
volatile int64_t sa[] = {-0x80000000LL, 0x7fffffffffffffffLL, -1, -0x123456789LL};
volatile int32_t s32 = -0x7654321;
volatile uint32_t u32 = 0xfedcba98;

static uint8_t wraps(uint64_t x, uint64_t y) {
    return y != 0 && (x * y) / y != x;
}

static void put64(uint64_t v) {
    sim_hex32((uint32_t)(v >> 32));
    sim_hex32((uint32_t)v);
}

void main(void) {
    for (uint8_t i = 0; i < 4; ++i) sim_hex8(wraps(ua[i], ub[i]));
    sim_putc('\n');
    // CHECK: 01000000
    for (uint8_t i = 0; i < 4; ++i) {
        int64_t r;
        uint8_t o = __builtin_mul_overflow(sa[i], ub[i], &r);
        put64((uint64_t)r);
        sim_putc(' ');
        sim_hex8(o);
        sim_putc('\n');
    }
    uint64_t p;
    uint8_t o = __builtin_mul_overflow(s32, u32, &p);
    put64(p);
    sim_putc(' ');
    sim_hex8(o);
    sim_putc('\n');
    o = __builtin_mul_overflow((int32_t)-s32, u32, &p);
    put64(p);
    sim_putc(' ');
    sim_hex8(o);
    sim_putc('\n');
    // Python: exact products, wrapped to the result type. -2^31 * 2^32 is
    // the smallest int64_t.
    // CHECK-NEXT: 8000000000000000 00
    // CHECK-NEXT: 7ffffffffffffffb 01
    // CHECK-NEXT: ffffffffffffffff 00
    // CHECK-NEXT: 0123456820000000 01
    // CHECK-NEXT: f8a326fb9abe2a68 01
    // CHECK-NEXT: 075cd9046541d598 00
    sim_exit();
}
