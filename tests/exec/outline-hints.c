// __builtin_expect tells the outliner how often code runs.
// All of these functions repeat the same stores with more code after them,
// so sharing them takes a call.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=--no-promote-data %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_outline-hints.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define ATTR(...) __attribute__((__VA_ARGS__))
#define UNLIKELY(x) __builtin_expect(!!(x), 0)
#define LIKELY(x) __builtin_expect(!!(x), 1)
#else
#define ATTR(...)
#define UNLIKELY(x) (x)
#define LIKELY(x) (x)
#endif

volatile uint8_t work[3], count, flag, other;

#define WORK(n)                                                                \
    work[0] = 7;                                                               \
    work[1] = 8;                                                               \
    work[2] = 9;                                                               \
    count += n

// Run once.
// ASM-LABEL: _once0:
// ASM: call [[WORK:__mcc51_of[0-9]+]]
// ASM-LABEL: _once1:
// ASM: call [[WORK]]
ATTR(noinline) void once0(void) { WORK(1); }
ATTR(noinline) void once1(void) { WORK(2); }

// Without a hint, a condition in the event loop goes either way.
// ASM-LABEL: _plain:
// ASM-NOT: __mcc51_of
// ASM: ret
ATTR(noinline) void plain(void) { WORK(3); }

// ASM-LABEL: _unlikely:
// ASM: call [[WORK]]
ATTR(noinline) void unlikely(void) { WORK(4); }

// Two terms, and the other sense.
// ASM-LABEL: _not_likely:
// ASM: call [[WORK]]
ATTR(noinline) void not_likely(void) { WORK(5); }

ATTR(noinline) void show(void) {
    // CHECK: 0f 070809
    sim_hex8(count);
    sim_putc(' ');
    sim_hex8(work[0]);
    sim_hex8(work[1]);
    sim_hex8(work[2]);
    sim_exit();
}

void main(void) {
    once0();
    once1();
    for (;;) {
        if (flag == 1) plain();
        if (UNLIKELY(flag == 2)) unlikely();
        if (!LIKELY(flag != 3 || other)) not_likely();
        if (++flag == 4) show();
    }
}
