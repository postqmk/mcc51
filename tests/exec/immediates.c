// With A free, clearing it once supplies four zero return bytes.
// Nonzero repeated literals also share a load.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_immediates.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"
#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

volatile uint8_t input;

// ASM-LABEL: _splat:
// ASM: clr a
// ASM-NEXT: {{_splat.*:}}
// ASM-NEXT: mov r{{[0-7]}},a
// ASM-NEXT: mov r{{[0-7]}},a
// ASM-NEXT: mov r{{[0-7]}},a
// ASM: mov a,#0x55
NOINLINE uint32_t splat(uint8_t v) {
    if (v == 0) return 0;
    if (v == 1) return 0x55555555UL;
    return (uint32_t)v << 16;
}

void main(void) {
    for (uint8_t i = 0; i < 3; ++i) {
        input = i == 2 ? 255 : i;
        sim_hex32(splat(input));
        sim_putc('\n');
    }
    // CHECK: 00000000
    // CHECK-NEXT: 55555555
    // CHECK-NEXT: 00ff0000
    sim_exit();
}
