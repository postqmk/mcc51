// Copies and fills of 0, 1, 255, 256, 257 and 306 bytes into XDATA, from
// XDATA and CODE: typed loops, which become counted loops, and runtime
// calls with constant lengths, which do too. Each starts 16 bytes before a
// page boundary or on one, chosen at run time, and is checked with a byte
// of sentinel on each side. Overlapping and volatile loops keep their
// order. The checks do not depend on where the arrays are placed.
// RUN: rm -rf %t && mkdir -p %t/shared
// RUN: %run --keep %t --link=--no-outline %s | FileCheck %s
// RUN: %run --keep %t/shared %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=SHARED < %t/shared/u0_copy-loops.asm
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_copy-loops.asm
// RUN: FileCheck %s --check-prefix=CALLS --implicit-check-not=_memcpy --implicit-check-not=_memset < %t/u0_copy-loops.asm
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
//
// A 306-byte copy runs as one loop with a two-byte count, without calls.
// ASM-LABEL: _copy306:
// ASM-NOT: call
// ASM: mov r{{[0-7]}},#0x32
// ASM: mov r{{[0-7]}},#0x02
// ASM: movx a,@dptr
// ASM: movx @dptr,a
// ASM: djnz
// ASM-NEXT: djnz
// ASM-LABEL: _set256:
// ASM-NOT: call
// ASM: mov r{{[0-7]}},#0x00
// ASM: movx @dptr,a
// ASM-NEXT: inc dptr
// ASM-NEXT: djnz
//
// Shared fragments may set the copy up, but leave the loop alone.
// SHARED: _copy306$1:
// SHARED-NOT: call
// SHARED: djnz
// SHARED-NEXT: djnz
// SHARED: _set256$1:
// SHARED-NEXT: movx @dptr,a
// SHARED-NEXT: inc dptr
// SHARED-NEXT: djnz
//
// Runtime calls of more than 8 bytes become loops in place.
// CALLS: _main:
#include <string.h>
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

#define B(i) (uint8_t)((i) * 37 + 11)
#define R2(i) B(i), B(i + 1)
#define R4(i) R2(i), R2(i + 2)
#define R16(i) R4(i), R4(i + 4), R4(i + 8), R4(i + 12)
#define R32(i) R16(i), R16(i + 16)
#define R256(i) R32(i), R32(i + 32), R32(i + 64), R32(i + 96), R32(i + 128), R32(i + 160), R32(i + 192), R32(i + 224)
const __code uint8_t tab[306] = {R256(0), R32(256), R16(288), R2(304)};

__xdata uint8_t src[700];
__xdata uint8_t dst[700];
volatile uint8_t seed = 3, value = 0x5a;

#define COPY(N)                                                                          \
    NOINLINE void copy##N(__xdata uint8_t *restrict d, const __xdata uint8_t *restrict s) { \
        for (uint16_t i = 0; i < N; ++i) d[i] = s[i];                                    \
    }
COPY(0)
COPY(1)
COPY(255)
COPY(256)
COPY(257)
COPY(306)

#define SET(N)                                     \
    NOINLINE void set##N(__xdata uint8_t *d, uint8_t v) { \
        for (uint16_t i = 0; i < N; ++i) d[i] = v; \
    }
SET(1)
SET(255)
SET(256)
SET(257)
SET(306)

NOINLINE void code306(__xdata uint8_t *d) {
    for (uint16_t i = 0; i < 306; ++i) d[i] = tab[i];
}

// Overlapping shifts by one byte, up and down, and a volatile copy.
NOINLINE void shift_up(__xdata uint8_t *d, uint16_t n) {
    for (uint16_t i = n; i--;) d[i + 1] = d[i];
}
NOINLINE void shift_down(__xdata uint8_t *d, uint16_t n) {
    for (uint16_t i = 0; i < n; ++i) d[i] = d[i + 1];
}
NOINLINE void copy_volatile(volatile __xdata uint8_t *d, const __xdata uint8_t *s) {
    for (uint8_t i = 0; i < 20; ++i) d[i] = s[i];
}

// Print the checksum of the n bytes at p and one byte on each side, then
// restore them to the sentinel.
void check(__xdata uint8_t *p, uint16_t n) {
    uint16_t s = 0;
    for (__xdata uint8_t *q = p - 1; q != p + n + 1; ++q) {
        s = (uint16_t)(s * 31u + *q);
        *q = 0xee;
    }
    sim_hex16(s);
    sim_putc(' ');
}

// Start in dst 16 bytes before a page boundary, or on one.
__xdata uint8_t *crossing(void) { return dst + 2 + (uint8_t)(0xee - (uint8_t)(uint16_t)(dst + 2)); }
__xdata uint8_t *aligned(void) { return dst + 2 + (uint8_t)(0 - (uint8_t)(uint16_t)(dst + 2)); }

void main(void) {
    uint8_t s = seed;
    for (uint16_t i = 0; i < sizeof src; ++i) {
        src[i] = s;
        s = (uint8_t)(s * 5 + 1);
    }
    for (uint16_t i = 0; i < sizeof dst; ++i) dst[i] = 0xee;
    for (uint8_t k = 0; k < 2; ++k) {
        __xdata uint8_t *p = k ? aligned() : crossing();
        copy0(p, src + 5), check(p, 0);
        copy1(p, src + 5), check(p, 1);
        copy255(p, src + 5), check(p, 255);
        copy256(p, src + 5), check(p, 256);
        copy257(p, src + 5), check(p, 257);
        copy306(p, src + 5), check(p, 306);
        sim_putc('\n');
        // Crossing, then aligned: copies, then fills and a copy from CODE.
        // CHECK: 1dc0 9330 416d ed40 b3b0 24f7
        // CHECK-NEXT: 8942 e182 3dc0 6942 7400 f363
        // CHECK-NEXT: 1dc0 9330 416d ed40 b3b0 24f7
        set1(p, value), check(p, 1);
        set255(p, value), check(p, 255);
        set256(p, value), check(p, 256);
        set257(p, value), check(p, 257);
        set306(p, value), check(p, 306);
        code306(p), check(p, 306);
        sim_putc('\n');
        // CHECK-NEXT: 8942 e182 3dc0 6942 7400 f363
    }
    // Runtime calls with constant lengths into a fixed place.
    memcpy((void *)(dst + 300), (void *)(src + 5), 0), check(dst + 300, 0);
    memcpy((void *)(dst + 300), (void *)(src + 5), 9), check(dst + 300, 9);
    memcpy((void *)(dst + 300), (void *)(src + 5), 257), check(dst + 300, 257);
    memcpy((void *)(dst + 300), (const void *)tab, 306), check(dst + 300, 306);
    memset((void *)(dst + 300), value, 256), check(dst + 300, 256);
    memset((void *)(dst + 300), 0, 306), check(dst + 300, 306);
    sim_putc('\n');
    // CHECK-NEXT: 1dc0 af8c b3b0 f363 3dc0 4540
    memcpy((void *)(dst + 10), (void *)(src + 5), 301);
    shift_up(dst + 10, 300), check(dst + 10, 301);
    memcpy((void *)(dst + 10), (void *)(src + 5), 301);
    shift_down(dst + 10, 300), check(dst + 10, 301);
    copy_volatile(dst + 10, src + 5), check(dst + 10, 20);
    sim_putc('\n');
    // CHECK-NEXT: 0492 fd92 6cde
    sim_exit();
}
