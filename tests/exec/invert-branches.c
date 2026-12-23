// A conditional branch that only skips an unconditional jump becomes the
// opposite branch to where the jump goes, for tests of A, the carry and
// bits, near and out of reach of a short branch.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: python3 %S/Inputs/jumpovers.py %t/u0_invert-branches.asm | FileCheck %s --check-prefix=OVERS
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
// OVERS: jump overs: 0
#include "sim.h"
#include <stdbool.h>

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

volatile uint8_t a, b, c, sink;
static bool armed, fired;

// Tests of a byte, a compare and a flag, with a shared way out.
NOINLINE uint8_t pick(uint8_t x, uint8_t y) {
    uint8_t r = 7;
    if (x) {
        if (y == 3) goto out;
        a++;
        r = 2;
    } else {
        b++;
        if (y > 4) goto out;
        c++;
        r = 5;
    }
    if (armed) {
        a++;
        if (y < 2) goto out;
        fired = true;
    } else if (y & 1) {
        armed = true;
    }
    r += 0x10;
out:
    sink = r;
    return r + x;
}

NOINLINE uint8_t scan(uint8_t n) {
    uint8_t hits = 0;
    for (uint8_t i = 0; i < n; ++i) {
        if (i & 1) {
            if (b) hits++;
            else if (hits > 5) continue;
        } else if (c == i) {
            break;
        }
        hits += 0x10;
    }
    return hits;
}

#define WORK(k) sink = a; sink = b + k; c = sink; sink = c + a; b = sink ^ k;
// The jumps here reach past 127 bytes, some of them backwards.
NOINLINE uint8_t far(uint8_t n) {
    uint8_t turns = 0;
again:
    turns++;
    if (n & 1) {
        WORK(1) WORK(2) WORK(3) WORK(4) WORK(5) WORK(6)
    } else {
        if (n > 9) goto out;
        WORK(7) WORK(8) WORK(9) WORK(10) WORK(11) WORK(12)
    }
    n += 3;
    if (n < 14) goto again;
out:
    return turns;
}

int main(void) {
    // CHECK: 150013101521032115421352154208421584139407a513b5
    // CHECK-SAME: 0c060503 0504040403030302020201016e5c
    for (uint8_t i = 0; i < 12; ++i) {
        sim_hex8(pick(i & 1, i >> 1));
        sim_hex8(scan(i));
    }
    sim_putc(' ');
    sim_hex8(a);
    sim_hex8(b);
    sim_hex8(c);
    sim_hex8((uint8_t)(armed | (fired << 1)));
    sim_putc(' ');
    for (uint8_t i = 0; i < 12; ++i) sim_hex8(far(i));
    sim_hex8(b);
    sim_hex8(c);
    sim_putc('\n');
    sim_exit();
    return 0;
}
