// Adding 1 or 255 to a byte in place becomes inc or dec when the carry is
// not needed afterwards: 8-bit counters that wrap, loop counters, a 16-bit
// increment whose carry feeds the high byte, and a sum that reuses the
// incremented value in A. A counter that is tested afterwards takes one
// cjne or djnz, unless it is volatile: then it is read only once.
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

// ASM-LABEL: _to_limit:
// ASM: inc [[R:r[0-7]]]
// ASM-NEXT: cjne [[R]],#0x09,
static NOINLINE uint8_t to_limit(uint8_t i) {
    uint8_t rounds = 0;
    do {
        rounds += 2;
        ++i;
    } while (i != 9);
    return rounds;
}

// ASM-LABEL: _to_zero:
// ASM: djnz r{{[0-7]}},
static NOINLINE uint8_t to_zero(uint8_t i) {
    uint8_t rounds = 0;
    do rounds += 3;
    while (--i);
    return rounds;
}

__data volatile uint8_t ticks;

// ASM-LABEL: _tick:
// ASM: mov a,_ticks
// ASM-NEXT: {{add a,#0x01|inc a}}
// ASM: mov _ticks,{{a|r[0-7]}}
// ASM-NOT: _ticks
// ASM: ret
static NOINLINE uint8_t tick(void) {
    uint8_t t = (uint8_t)(ticks + 1);
    ticks = t;
    return t == 7;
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
    sim_hex8(to_limit(8));
    sim_hex8(to_limit(9)); // all the way around
    sim_hex8(to_limit(0));
    sim_hex8(to_zero(1));
    sim_hex8(to_zero(0));
    sim_hex8(to_zero(n));
    ticks = n;
    sim_hex8(tick());
    sim_hex8(tick());
    sim_hex8(ticks);
    sim_putc('\n');
    // CHECK-NEXT: 02001203000f000107
    sim_exit();
}
