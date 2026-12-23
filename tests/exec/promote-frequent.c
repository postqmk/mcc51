// Direct RAM goes to what the program accesses most often, not only to what
// its code mentions most. The clock is read in one place, by a function that
// loops call; the 128 settings are each mentioned more often, but only used
// once. Tasks run through a table of pointers; the function that calls them
// is kept in the second build, which does not make it a target of its own calls.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=STAMP < %t/prog.mcc51.json
// RUN: %run --link=--keep-function --link=run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=STAMP < %t/prog.mcc51.json
// RUN: %run --link=--no-promote-data %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
// STAMP-DAG: "_clock"
// STAMP-DAG: "_polled"
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

#define EACH8(M, p) M(p##0) M(p##1) M(p##2) M(p##3) M(p##4) M(p##5) M(p##6) M(p##7)
#define EACH(M)                                                                \
    EACH8(M, a) EACH8(M, b) EACH8(M, c) EACH8(M, d) EACH8(M, e) EACH8(M, f)    \
    EACH8(M, g) EACH8(M, h) EACH8(M, i) EACH8(M, j) EACH8(M, k) EACH8(M, l)    \
    EACH8(M, m) EACH8(M, n) EACH8(M, o) EACH8(M, p)
#define DEFINE(x) volatile uint8_t set_##x;
EACH(DEFINE)

volatile uint32_t clock;
volatile uint8_t polled;
volatile uint8_t turns = 20;
uint16_t sum;

NOINLINE uint32_t now(void) { return clock; }
NOINLINE uint32_t left(uint32_t end) { return end - now(); }

NOINLINE void tick(void) { clock = 0x01000001 - left(0); }
NOINLINE void poll(void) { polled++; }
void (*const __code tasks[])(void) = {tick, poll};
NOINLINE void run(void) {
    for (uint8_t t = 0; t < 2; ++t) tasks[t]();
}

#define USE(x) set_##x += 3; set_##x ^= 5; sum += set_##x;

int main(void) {
    EACH(USE)
    // CHECK: 0300 8c 8c00008c 8c
    sim_hex16(sum);
    sim_putc(' ');
    uint8_t waits = 0;
    for (uint8_t i = 0; i < turns; ++i) {
        uint32_t end = 0x03000003 - left(0);
        while (left(end)) {
            run();
            waits++;
        }
        for (uint8_t t = 0; t < 4; ++t) run();
    }
    sim_hex8((uint8_t)(waits + 80));
    sim_putc(' ');
    sim_hex32(0 - left(0));
    sim_putc(' ');
    sim_hex8(polled);
    sim_putc('\n');
    sim_exit();
    return 0;
}
