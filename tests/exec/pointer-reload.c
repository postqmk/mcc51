// A pointer in registers or frame slots is loaded into DPTR once for
// consecutive accesses to the same address. It is loaded again when DPTR
// moved on or pointed elsewhere in between, or the pointer changed.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=--no-outline %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_pointer-reload.asm
// RUN: %run %s | FileCheck %s
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

__xdata uint8_t a[4] = {0x11, 0x22, 0x33, 0x44};
__xdata uint8_t b[4] = {0x55, 0x66, 0x77, 0x88};

// Where the pointers lead is not known at link time.
volatile uint8_t zero;
#define AT(array, i) ((array) + (uint8_t)(zero + (i)))

// Read, change and write back.
// ASM-LABEL: _mark:
// ASM: mov dph,r6
// ASM-NOT: dph
// ASM: movx a,@dptr
// ASM-NOT: dph
// ASM: movx @dptr,a
NOINLINE void mark(__xdata uint8_t *p) { *p |= 0x80; }

// The next byte.
// ASM-LABEL: _pair:
// ASM: mov dph,r6
// ASM-NOT: dph
// ASM: inc dptr
// ASM-NOT: dph
// ASM: ret
NOINLINE uint8_t pair(__xdata uint8_t *p) {
    uint8_t x = *p;
    *p = 1;
    return x ^ p[1];
}

// Another address in between.
NOINLINE void swap(__xdata uint8_t *p, __xdata uint8_t *q) {
    uint8_t x = *p;
    *p = *q;
    *q = x;
}

// The pointer moves.
NOINLINE uint8_t walk(__xdata volatile uint8_t *p, uint8_t n) {
    uint8_t sum = 0;
    do {
        sum += *p;
        *p = n;
        ++p;
        sum ^= *p;
    } while (--n);
    return sum;
}

NOINLINE uint8_t other(uint8_t x) { return a[x & 3]; }

// A call in between, which keeps the pointer in frame slots and uses DPTR.
NOINLINE uint8_t across(__xdata uint8_t *p, uint8_t i) {
    uint8_t x = *p;
    uint8_t y = other(i);
    *p = (uint8_t)(*p + y);
    return x + *p;
}

void main(void) {
    mark(AT(a, 0));
    sim_hex8(a[0]);
    sim_hex8(pair(AT(a, 1)));
    sim_hex8(a[1]);
    // CHECK: 911101
    swap(AT(a, 0), AT(b, 3));
    sim_hex8(a[0]);
    sim_hex8(b[3]);
    // CHECK-SAME: 8891
    sim_hex8(walk(AT(b, 0), 3));
    for (uint8_t i = 0; i < 4; ++i) sim_hex8(b[i]);
    // CHECK-SAME: f403020191
    sim_hex8(across(AT(a, 2), 3));
    sim_hex8(a[2]);
    // CHECK-SAME: aa77
    sim_putc('\n');
    sim_exit();
}
