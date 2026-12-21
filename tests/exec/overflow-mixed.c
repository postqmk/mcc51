// Overflow checks on operands and results of different types. Clang computes
// these in 9, 17 or 33 bits. The flag must be 0 or 1, not just nonzero.
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
#include "sim.h"

volatile int8_t s8 = 3, t8 = 5;
volatile uint8_t u8 = 116;
volatile int16_t s16 = -1, t16 = 0, a16 = -4272, b16 = 22600;
volatile int32_t s32 = -65536, t32 = 65536, one32 = 1;

#define SHOW(op, T, hex, a, b)                 \
    do {                                       \
        T r;                                   \
        uint8_t o = __builtin_##op##_overflow(a, b, &r); \
        sim_hex8(o);                           \
        sim_putc(' ');                         \
        hex(r);                                \
        sim_putc('\n');                        \
    } while (0)

void main(void) {
    SHOW(sub, uint8_t, sim_hex8, s8, t8);      // CHECK: 01 fe
    SHOW(sub, uint8_t, sim_hex8, t8, s8);      // CHECK-NEXT: 00 02
    SHOW(add, uint16_t, sim_hex16, s16, t16);  // CHECK-NEXT: 01 ffff
    SHOW(mul, uint16_t, sim_hex16, a16, b16);  // CHECK-NEXT: 01 ce80
    SHOW(mul, uint16_t, sim_hex16, t8, b16);   // CHECK-NEXT: 01 b968
    SHOW(mul, uint32_t, sim_hex32, s32, s32);  // CHECK-NEXT: 01 00000000
    SHOW(mul, uint32_t, sim_hex32, s32, t32);  // CHECK-NEXT: 01 00000000
    SHOW(mul, uint32_t, sim_hex32, t32, b16);  // CHECK-NEXT: 00 58480000
    SHOW(mul, int32_t, sim_hex32, s32, u8);    // CHECK-NEXT: 00 ff8c0000
    // Two int16_t always fit 33 bits: a plain multiplication and a sign test.
    SHOW(mul, uint32_t, sim_hex32, a16, (int32_t)b16); // CHECK-NEXT: 01 fa3ece80
    SHOW(sub, uint32_t, sim_hex32, one32, t32); // CHECK-NEXT: 01 ffff0001
    sim_exit();
}
