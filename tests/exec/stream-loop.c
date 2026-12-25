// Streams cross 256-byte boundaries. A mismatch ends equal immediately.
// update writes just the changed elements and sum walks one array.
// A different stride and a call that uses DPTR must take the ordinary path.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=DUAL < %t/u0_stream-loop.asm
// RUN: %run --keep %t/base %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=BASE < %t/base/u0_stream-loop.asm
// RUN: %run --link=-mcpu=sh68f90 --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=--demote-all %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

volatile __xdata __at(0x02fa) uint8_t x[20];
volatile __xdata __at(0x03fc) uint8_t y[20];
volatile __xdata __at(0x04fc) uint8_t z[20];
volatile uint8_t mode;

// DUAL-LABEL: _equal:
// DUAL: mov 0x84,#_x
// DUAL-NEXT: mov 0x85,#(_x >> 8)
// DUAL-NEXT: mov dptr,#_y
// DUAL: inc 0x86
// DUAL-NEXT: movx a,@dptr
// DUAL-NEXT: inc dptr
// DUAL-NEXT: dec 0x86
// BASE-LABEL: _equal:
// BASE-NOT: 0x86
// BASE: ret
NOINLINE uint8_t equal(void) {
    for (uint8_t i = 0; i < 20; ++i)
        if (x[i] != y[i]) return 0;
    return 1;
}

// DUAL-LABEL: _update:
// DUAL-DAG: mov 0x84,#_x
// DUAL-DAG: mov 0x84,#_z
// DUAL: xrl a,[[BYTE:r[0-7]]]
// DUAL: jz _update
// DUAL: mov a,[[BYTE]]
// DUAL: movx @dptr,a
// DUAL: inc dptr
// DUAL-NEXT: djnz
// DUAL: movx @dptr,a
// DUAL: inc dptr
// DUAL-NEXT: djnz
NOINLINE uint8_t update(uint8_t which) {
    uint8_t changed = 0;
    for (uint8_t i = 0; i < 20; ++i) {
        uint8_t a = which ? x[i] : z[i];
        if (a != y[i]) {
            y[i] = a;
            changed = 1;
        }
    }
    return changed;
}

// BASE-LABEL: _sum:
// BASE: mov dptr,#_y
// BASE-NOT: add a,#_y
// BASE: movx a,@dptr
// BASE: inc dptr
// BASE-NEXT: djnz
NOINLINE uint8_t sum(void) {
    uint8_t s = 0;
    for (uint8_t i = 0; i < 20; ++i) s += y[i];
    return s;
}

NOINLINE uint8_t odd(void) {
    uint8_t s = 0;
    for (uint8_t i = 1; i < 20; i += 2) s += y[i];
    return s;
}

NOINLINE uint8_t last(void) { return x[19]; }
NOINLINE uint8_t with_call(void) {
    uint8_t s = 0;
    for (uint8_t i = 0; i < 20; ++i) s += y[i] + last();
    return s;
}

// The accumulator needs the original index, even when DPTR walks y.
// BASE-LABEL: _indexed:
// BASE: mov dptr,#_y
// BASE: movx a,@dptr
// BASE: inc dptr
// BASE: cjne
NOINLINE uint8_t indexed(void) {
    uint8_t s = 0;
    for (uint8_t i = 0; i < 20; ++i) s += y[i] ^ i;
    return s;
}

// A derived address also uses the first GEP. Updates must remain visible
// to the next iteration when the selector falls back to indexed loads.
NOINLINE uint8_t overlap(void) {
    uint8_t s = 0;
    for (uint8_t i = 0; i < 19; ++i) {
        uint8_t v = x[i];
        if (x[i + 1] != v) x[i + 1] = v;
        s += i + v;
    }
    return s;
}

void main(void) {
    for (uint8_t i = 0; i < 20; ++i) {
        x[i] = i;
        y[i] = i;
        z[i] = 2 * i;
    }
    sim_hex8(equal());
    y[0] = 1;
    sim_hex8(equal());
    y[0] = 0;
    y[19] = 0;
    sim_hex8(equal());
    mode = 1;
    sim_hex8(update(mode));
    sim_hex8(equal());
    sim_hex8(update(mode));
    sim_hex8(sum());
    sim_hex8(odd());
    sim_hex8(with_call());
    uint8_t mismatch = indexed();
    mode = 0;
    sim_hex8(update(mode));
    sim_hex8(sum());
    // CHECK: 010000010100be643a017c
    sim_putc('\n');
    sim_hex8(overlap());
    sim_hex8(x[19]);
    sim_hex8(mismatch);
    // CHECK-NEXT: ab0000
    sim_exit();
}
