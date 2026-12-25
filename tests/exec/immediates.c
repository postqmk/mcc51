// With A free, clearing it once supplies four zero return bytes.
// Nonzero repeated literals also share a load. Changing a low byte by
// one needs ADD if its carry contributes to the result.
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
// ASM: dec a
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

// ASM-LABEL: _previous:
// ASM: dec r7
NOINLINE uint8_t previous(uint8_t v) { return (uint8_t)(v - 1); }

// ASM-LABEL: _carry:
// ASM: add a,#0x01
// ASM: clr a
// ASM-NEXT: rlc a
NOINLINE uint16_t carry(uint8_t v) { return v + 1u; }

// Exercise the R7 form above and its indirect entry on the same inputs.
static uint8_t (*volatile via_pointer)(uint8_t) = previous;

void main(void) {
    for (uint8_t i = 0; i < 3; ++i) {
        input = i == 2 ? 255 : i;
        sim_hex32(splat(input));
        if (via_pointer(input) != previous(input)) sim_exit();
        sim_hex8(previous(input));
        sim_hex16(carry(input));
        sim_putc('\n');
    }
    // CHECK: 00000000ff0001
    // CHECK-NEXT: 55555555000002
    // CHECK-NEXT: 00ff0000fe0100
    sim_exit();
}
