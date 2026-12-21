// Adding 1 or 255 to a byte in place becomes inc or dec only when neither
// A nor the carry is needed afterwards: 8-bit counters that wrap, loop
// counters, a 16-bit increment whose carry feeds the high byte, and a sum
// that reuses the incremented value in A.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_incdec.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

uint8_t hits = 0xfe, down = 1;
uint16_t wide = 0x00fe;
volatile uint8_t n = 5;

// ASM-LABEL: _bump:
// ASM: inc _hits
static NOINLINE void bump(void) { ++hits; }

// ASM-LABEL: _drop:
// ASM: dec _down
static NOINLINE void drop(void) { --down; }

static NOINLINE void bump_wide(void) { ++wide; }

static NOINLINE uint8_t reuse(uint8_t x) {
    uint8_t y = x;
    ++y;
    return (uint8_t)(y + (y << 1));
}

void main(void) {
    for (uint8_t i = 0; i < 3; ++i) {
        bump();
        drop();
        bump_wide();
    }
    uint8_t m = 0;
    for (uint8_t k = n; k; --k) m += k;
    sim_hex8(hits);
    sim_hex8(down);
    sim_hex16(wide);
    sim_hex8(m);
    sim_hex8(reuse(n));
    sim_putc('\n');
    // CHECK: 01fe01010f12
    sim_exit();
}
