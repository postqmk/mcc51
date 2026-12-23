// A zero byte goes to A with clr a, a byte shorter than mov a,#0, also in
// the middle of multi-byte arithmetic: clr a leaves the carry alone.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_zero-acc.asm
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

volatile uint16_t in16;
volatile uint8_t in8;

NOINLINE uint16_t negate(uint16_t x) { return 0 - x; }
NOINLINE uint16_t widen(uint8_t a, uint8_t b) { return (uint16_t)a + b; }
NOINLINE uint8_t below(uint16_t x, uint8_t y) { return y < x; }
NOINLINE uint32_t mixed(uint32_t x, uint8_t y) { return y - x; }

// ASM-NOT: mov a,#0x00
// ASM-LABEL: _negate:
// ASM: clr a
// ASM: subb a,
// ASM: clr a
// ASM-NEXT: subb a,

int main(void) {
    static const uint16_t values[] = {0, 1, 0xff, 0x100, 0x1234, 0x8000, 0xffff};
    // CHECK: 000000000000000000 ffff000101ffffffff ff01017e01ffffff80
    // CHECK-SAME: ff00008001ffffff80 edcc004e01ffffede6 8000000001ffff8000
    // CHECK-SAME: 000101fe01ffff0100
    for (uint8_t i = 0; i < sizeof(values) / 2; ++i) {
        in16 = values[i];
        in8 = (uint8_t)(values[i] >> 1);
        sim_hex16(negate(in16));
        sim_hex16(widen((uint8_t)in16, in8));
        sim_hex8(below(in16, in8));
        sim_hex32(mixed(in16, in8));
        sim_putc(' ');
    }
    sim_putc('\n');
    sim_exit();
    return 0;
}
