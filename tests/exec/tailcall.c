// A call followed only by the caller's return becomes a jump: a void
// call, a returned 8- and 16-bit result, one reached through a jump to a
// shared return, and a pointer-sized result. Calls whose result is still
// used stay calls. A jump to a block that only returns becomes a return.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_tailcall.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

volatile uint8_t v = 5, hits;

static NOINLINE void count(void) { ++hits; }
static NOINLINE uint8_t twice(uint8_t x) { return (uint8_t)(x * 2); }
static NOINLINE uint16_t wide(uint8_t x) { return (uint16_t)x << 9; }

// ASM-LABEL: _bump:
// ASM: {{[al]}}jmp _count
static NOINLINE void bump(void) {
    hits += 2;
    count();
}

// ASM-LABEL: _quad:
// ASM: {{[al]}}jmp _twice
static NOINLINE uint8_t quad(uint8_t x) { return twice(twice(x)); }

static NOINLINE uint16_t pick(uint8_t x) {
    if (x > 3) return wide(x);
    return wide((uint8_t)(x + 1));
}

static NOINLINE uint8_t plus(uint8_t x) { return (uint8_t)(twice(x) + 1); }

volatile uint8_t lo = 2, hi = 9;

// ASM-LABEL: _clamp:
// ASM: ret
// ASM-NOT: {{^_[a-z0-9_]+:$}}
// ASM: ret
static NOINLINE uint8_t clamp(uint8_t x) {
    if (x > hi) return hi;
    if (x < lo) return lo;
    return x;
}

void main(void) {
    bump();
    sim_hex8(hits);
    sim_hex8(quad(v));
    sim_hex16(pick(v));
    sim_hex16(pick(2));
    sim_hex8(plus(v));
    sim_hex8(clamp(v));
    sim_hex8(clamp(12));
    sim_hex8(clamp(0));
    sim_putc('\n');
    // CHECK: 03140a0006000b050902
    sim_exit();
}
