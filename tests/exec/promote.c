// XDATA objects whose address never escapes may move to free direct RAM:
// scalars of every width, initial values, a struct accessed field by field
// and a counter shared with an interrupt handler. Booleans that start false
// become bits, tested by jb/jnb. An indexed array and an object whose
// address is taken stay in XDATA. The stamp lists the moved objects, and
// --no-promote-data keeps everything in XDATA.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=STAMP < %t/prog.mcc51.json
// RUN: not grep -e '"_table"' -e '"_escaped"' %t/prog.mcc51.json
// RUN: %run --link=--no-promote-data %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"
#include <stdbool.h>

__sfr __at(0x89) TMOD;
__sfr __at(0x8c) TH0;
__sbit __at(0x8c) TR0;
__sbit __at(0xa9) ET0;
__sbit __at(0xaf) EA;

uint8_t counter;
uint16_t total = 0x1234;
uint32_t wide = 0x89abcdefUL;
struct pair {
    uint8_t lo;
    uint16_t mid;
    uint8_t hi;
} pair = {1, 0x0203, 4};
uint8_t table[8];
uint8_t escaped = 0x55;
volatile uint8_t ticks;
volatile uint8_t vi = 3;

uint8_t *volatile escape = &escaped;
static bool seen, other;

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

static NOINLINE void note(uint8_t v) {
    if (v > 9) seen = true;
    else other = true;
}

void timer0_isr(void) __interrupt(1) {
    if (++ticks == 20) ET0 = 0;
}

void main(void) {
    TMOD = 0x02;
    TH0 = 0;
    TR0 = 1;
    ET0 = 1;
    EA = 1;
    for (uint8_t i = 0; i < 10; ++i) {
        counter += 3;
        total += counter;
        table[(i + vi) & 7] += i;
    }
    wide += total;
    pair.mid += pair.lo + pair.hi;
    ++*escape;
    while (ticks < 20) {
    }
    sim_hex8(counter);
    sim_hex16(total);
    sim_hex32(wide);
    sim_hex16(pair.mid);
    sim_hex8(table[vi & 7]);
    sim_hex8(escaped);
    sim_hex8(ticks);
    note(counter);
    sim_putc(seen ? 'S' : 's');
    if (other) sim_putc('O');
    note(vi);
    if (other) sim_putc('O');
    sim_putc('\n');
    // CHECK: 1e12d989abe0c80208085614SO
    sim_exit();
}

// STAMP: "direct": [
// STAMP-DAG: "symbol": "_counter"
// STAMP-DAG: "symbol": "_total"
// STAMP-DAG: "symbol": "_wide"
// STAMP-DAG: "symbol": "_pair{{[.0-9]*}}"
// STAMP-DAG: "symbol": "_vi"
// STAMP-DAG: "symbol": "_ticks"
// STAMP-DAG: "space": "bit"
