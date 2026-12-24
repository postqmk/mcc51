// Bit memory holds 128 booleans. The most used ones get it and the others
// stay in XRAM, each with its own value.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_bits-full.asm
// RUN: %run --link=--no-promote-data %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#include <stdbool.h>
#else
#define bool unsigned char
#define true 1
#define false 0
#endif

#define EIGHT(X, n) X(n##0) X(n##1) X(n##2) X(n##3) X(n##4) X(n##5) X(n##6) X(n##7)
#define ALL(X)                                                                                             \
    EIGHT(X, a) EIGHT(X, b) EIGHT(X, c) EIGHT(X, d) EIGHT(X, e) EIGHT(X, f) EIGHT(X, g) EIGHT(X, h)        \
    EIGHT(X, i) EIGHT(X, j) EIGHT(X, k) EIGHT(X, l) EIGHT(X, m) EIGHT(X, n) EIGHT(X, o) EIGHT(X, p)        \
    EIGHT(X, q)

volatile uint8_t in;
static uint16_t sum;
volatile uint8_t sets;

#define DEFINE(v) static bool v;
ALL(DEFINE)
// Defined last, used most.
static bool busy;

// ASM-LABEL: _main:
// ASM: setb _busy
// ASM: mov dptr,#_q7

// Constant stores in branches: these are booleans to the optimizer too.
#define SET(v) if ((in++ & 5) == 1) { v = true; ++sets; } else { v = false; }
static void set(void) { ALL(SET) }
#define GET(v) sum = (uint16_t)(sum * 3 + (v ? 1 : 0));
static void get(void) { ALL(GET) }

void main(void) {
    set();
    busy = true;
    get();
    if (busy) in = 7;
    busy = false;
    set();
    if (!busy) get();
    sim_hex16(sum);
    sim_putc('\n');
    // CHECK: fbf8
    sim_exit();
}
