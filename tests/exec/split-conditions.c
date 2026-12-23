// A branch on several conditions tests them one after the other and stops
// at the first that decides, without making 0 or 1 values of them. Counts
// over all inputs from 0 to 3 check the logic; results that depend on the
// path, and a value read before a store, check what moves with a term.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_split-conditions.asm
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

uint8_t hits, last, saved;
struct { uint8_t type, request; uint16_t value; } setup;

// ASM-LABEL: _all:
// ASM-NOT: rlc a
// ASM: ret
NOINLINE void all(void) {
    if (setup.type == 1 && setup.request == 2 && setup.value == 3) ++hits;
}

// ASM-LABEL: _any:
// ASM-NOT: rlc a
// ASM: ret
NOINLINE void any(void) {
    if (setup.type == 1 || setup.request == 2 || setup.value == 3) ++hits;
}

NOINLINE void and_or(uint8_t a, uint8_t b, uint8_t c) {
    if ((a == 1 && b == 2) || c == 3) ++hits;
}

NOINLINE void or_and(uint8_t a, uint8_t b, uint8_t c) {
    if ((a == 1 || b == 2) && c) ++hits;
}

// Which value arrives depends on the branch that was taken.
NOINLINE uint8_t path(uint8_t a, uint8_t b, uint8_t c) {
    uint8_t r = c;
    if (a > 1 && b < 3 && c != 2) r = 7;
    else if (a == b || c == 0) r += 0x10;
    return r;
}

// The value is read before the store, so its test may not read it again.
NOINLINE uint8_t before_store(uint8_t a) {
    uint8_t v = saved;
    saved = 0;
    hits = 0;
    if (a == 1 && v == 9) all(); // counts one, see main
    return hits;
}

NOINLINE uint8_t loop(uint8_t n, uint8_t stop) {
    uint8_t i = 0;
    while (i < n && i != stop && (uint8_t)(i * 3) != 12) ++i;
    return i;
}

int main(void) {
    uint8_t counts[4] = {0, 0, 0, 0};
    uint16_t sum = 0;
    for (uint8_t a = 0; a < 4; ++a)
        for (uint8_t b = 0; b < 4; ++b)
            for (uint8_t c = 0; c < 4; ++c) {
                setup.type = a;
                setup.request = b;
                setup.value = c;
                hits = 0;
                all();
                counts[0] += hits;
                hits = 0;
                any();
                counts[1] += hits;
                hits = 0;
                and_or(a, b, c);
                counts[2] += hits;
                hits = 0;
                or_and(a, b, c);
                counts[3] += hits;
                sum += path(a, b, c);
            }
    // 1, 64 - 27, 4 + 16 - 1 and 7 * 3 of 64.
    // CHECK: 01251315
    for (uint8_t i = 0; i < 4; ++i) sim_hex8(counts[i]);
    sim_putc('\n');
    // path: 18 inputs give 7, the other 46 their c (72 together), 20 of
    // them 16 more.
    // CHECK-NEXT: 0206
    sim_hex16(sum);
    sim_putc('\n');
    // CHECK-NEXT: 010000
    setup.type = 1;
    setup.request = 2;
    setup.value = 3;
    saved = 9;
    sim_hex8(before_store(1));
    sim_hex8(before_store(1));
    saved = 9;
    sim_hex8(before_store(2));
    sim_putc('\n');
    // CHECK-NEXT: 03020400
    sim_hex8(loop(3, 9));
    sim_hex8(loop(9, 2));
    sim_hex8(loop(9, 9));
    sim_hex8(loop(0, 1));
    sim_putc('\n');
    sim_exit();
    return 0;
}
