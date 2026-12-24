// The two ends of a copy share a place where they can: a counter and
// the value being shifted are not copied back on every round.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_merge-copies.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

volatile uint8_t in, out;

// ASM-LABEL: _steps:
// ASM: [[LOOP:_steps\$[1-9]+]]:
// ASM-NOT: mov r{{[0-7]}},0x0{{[0-7]}}
// ASM: jnz [[LOOP]]
NOINLINE uint8_t steps(uint8_t v) {
    uint8_t n = 0;
    do {
        out = n;
        v = (uint8_t)(v >> 1);
        n = (uint8_t)(n + 3);
    } while (v);
    return n;
}

// Values that swap on every round cannot share one place.
NOINLINE uint16_t fib(uint8_t n) {
    uint16_t a = 0, b = 1;
    while (n--) {
        uint16_t t = (uint16_t)(a + b);
        a = b;
        b = t;
    }
    return a;
}

NOINLINE uint8_t gcd(uint8_t a, uint8_t b) {
    while (b) {
        uint8_t t = b;
        while (a >= b) a = (uint8_t)(a - b);
        b = a;
        a = t;
    }
    return a;
}

void main(void) {
    in = 0xff;
    sim_hex8(steps(in));
    sim_hex8(steps(1));
    sim_hex8(out);
    sim_putc('\n'); // CHECK: 180300
    in = 24;
    sim_hex16(fib(in));
    sim_hex16(fib(1));
    sim_putc('\n'); // CHECK-NEXT: b5200001
    in = 84;
    sim_hex8(gcd(in, 36));
    sim_hex8(gcd(36, in));
    sim_hex8(gcd(in, 0));
    sim_putc('\n'); // CHECK-NEXT: 0c0c54
    sim_exit();
}
