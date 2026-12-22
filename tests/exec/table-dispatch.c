// Calls through constant tables, as C51 programs write them: integers
// cast to function pointers. The call graph takes the targets from the
// tables, so frames of functions in different tables may overlay; every
// local must still hold its value across the calls.
// RUN: %run %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

typedef uint8_t (*fn_t)(uint8_t);
volatile uint8_t sel;

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
typedef uint16_t entry_t; // SDCC does not take these initializers
#define ENTRY(f) ((uint16_t)(f))
#else
#define NOINLINE
typedef fn_t entry_t;
#define ENTRY(f) (f)
#endif

NOINLINE static uint8_t twice(uint8_t n) { volatile uint8_t t = n; return (uint8_t)(t + t); }
NOINLINE static uint8_t plus7(uint8_t n) { volatile uint8_t t = 7; return (uint8_t)(n + t); }
static const entry_t leaves[] = {ENTRY(twice), ENTRY(plus7)};

NOINLINE static uint8_t mix(uint8_t n) {
    volatile uint8_t keep = (uint8_t)(n ^ 0x5a);
    uint8_t a = ((fn_t)leaves[sel & 1])(n);
    uint8_t b = ((fn_t)leaves[(sel + 1) & 1])(a);
    return (uint8_t)(a + b + keep);
}
NOINLINE static uint8_t same(uint8_t n) { volatile uint8_t t = n; return ((fn_t)leaves[sel & 1])(t); }
static const entry_t roots[] = {ENTRY(mix), ENTRY(same)};

void main(void) {
    for (uint8_t i = 0; i < 4; ++i) {
        sel = i;
        sim_hex8(((fn_t)roots[i >> 1])(0x21));
        sim_putc(' ');
    }
    // mix(0x21) with sel 0: a = 0x42, b = 0x49, keep = 0x7b
    // sel 1: a = 0x28, b = 0x50; then same(0x21) through each leaf
    // CHECK: 06 f3 42 28
    sim_putc('\n');
    sim_exit();
}
