// A 4-byte access counts for each of its bytes when direct RAM goes to what
// the program accesses most often. The 8 bytes read twice in each turn would
// otherwise come before the clock, which is accessed three times.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=STAMP < %t/prog.mcc51.json
// RUN: %run --link=--no-promote-data %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
// STAMP: "_clock"
#include "sim.h"

#define EACH8(M, p) M(p##0) M(p##1) M(p##2) M(p##3) M(p##4) M(p##5) M(p##6) M(p##7)
#define EACH(M)                                                                \
    EACH8(M, a) EACH8(M, b) EACH8(M, c) EACH8(M, d) EACH8(M, e) EACH8(M, f)    \
    EACH8(M, g) EACH8(M, h) EACH8(M, i) EACH8(M, j) EACH8(M, k) EACH8(M, l)    \
    EACH8(M, m) EACH8(M, n) EACH8(M, o) EACH8(M, p)
#define DEFINE(x) volatile uint8_t set_##x;
EACH(DEFINE)
EACH8(DEFINE, often)

volatile uint32_t clock;
volatile uint8_t turns = 20;
uint16_t sum;
uint32_t last;

#define USE(x) set_##x += 3; set_##x ^= 5; sum += set_##x;
#define TWICE(x) sum += set_##x; sum ^= set_##x;

int main(void) {
    EACH(USE)
    for (uint8_t i = 0; i < turns; ++i) {
        clock += 0x01000001;
        last = clock;
        EACH8(TWICE, often)
    }
    // CHECK: 14000014
    sim_hex32(last);
    sim_exit();
    return 0;
}
