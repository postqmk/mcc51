// Struct copies of 5 to 9 bytes, on both sides of the length from which a
// copy becomes a loop: 6 bytes with a second data pointer, 9 without.
// Between objects, through pointers, from CODE and onto itself; the bytes
// around the destination stay as they are.
// RUN: rm -rf %t && mkdir -p %t/dual %t/one
// RUN: %run --keep %t/paged --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=PAGED < %t/paged/u0_copy-short.asm
// RUN: %run --keep %t/dual --link=-mcpu=sh68f90 --link=-mno-xpage %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=DUAL < %t/dual/u0_copy-short.asm
// RUN: %run --keep %t/one %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ONE < %t/one/u0_copy-short.asm
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 --link=--no-peephole %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

#define COPY(n)                                                                                        \
    typedef struct { uint8_t b[n]; } s##n;                                                             \
    __xdata struct { uint8_t before; s##n s; uint8_t after; } to##n;                                   \
    __xdata s##n from##n;                                                                              \
    const __code s##n fixed##n = {{0xa1, 0xa2, 0xa3, 0xa4, 0xa5}};                                     \
    NOINLINE void object##n(void) { to##n.s = from##n; }                                               \
    NOINLINE void pointer##n(__xdata s##n *d, const __xdata s##n *s) { *d = *s; }                      \
    NOINLINE void code##n(void) { to##n.s = fixed##n; }                                                \
    uint8_t sum##n(void) {                                                                             \
        uint8_t h = 0;                                                                                 \
        for (uint8_t i = 0; i < n; ++i) h = (uint8_t)(h * 3 + to##n.s.b[i]);                           \
        if (to##n.before != 0x5a || to##n.after != 0xa5) h = 0xee;                                     \
        return h;                                                                                      \
    }                                                                                                  \
    uint8_t want##n(uint8_t seed) {                                                                    \
        uint8_t h = 0;                                                                                 \
        for (uint8_t i = 0; i < n; ++i) h = (uint8_t)(h * 3 + (uint8_t)(seed + i * 7));                \
        return h;                                                                                      \
    }                                                                                                  \
    void fill##n(uint8_t seed) {                                                                       \
        for (uint8_t i = 0; i < n; ++i) from##n.b[i] = (uint8_t)(seed + i * 7);                        \
    }                                                                                                  \
    void check##n(void) {                                                                              \
        to##n.before = 0x5a;                                                                           \
        to##n.after = 0xa5;                                                                            \
        fill##n(seed);                                                                                 \
        object##n();                                                                                   \
        sim_hex8(sum##n() == want##n(seed));                                                           \
        fill##n(seed + 1);                                                                             \
        pointer##n(&to##n.s, &from##n);                                                                \
        sim_hex8(sum##n() == want##n(seed + 1));                                                       \
        pointer##n(&to##n.s, &to##n.s);                                                                \
        sim_hex8(sum##n() == want##n(seed + 1));                                                       \
        code##n();                                                                                     \
        sim_hex8(to##n.s.b[0]);                                                                        \
        sim_hex8(to##n.s.b[4]);                                                                        \
        sim_hex8(to##n.s.b[n - 1]);                                                                    \
        sim_putc('\n');                                                                                \
    }

volatile uint8_t seed = 0x31;

// PAGED-LABEL: _object5:
// PAGED-NOT: djnz
// PAGED-LABEL: _pointer5:
// DUAL-LABEL: _object5:
// DUAL-NOT: djnz
// DUAL-LABEL: _pointer5:
COPY(5)
// PAGED-LABEL: _object6:
// PAGED: movx a,@dptr
// PAGED-NEXT: movx @r0,a
// PAGED-NEXT: inc r0
// PAGED-NEXT: inc dptr
// PAGED-NEXT: djnz
// PAGED-LABEL: _pointer6:
// Both callers pass the same destination, including the self-copy.
// PAGED: movx a,@dptr
// PAGED-NEXT: movx @r0,a
// PAGED: djnz
// DUAL-LABEL: _object6:
// DUAL: inc 0x86
// DUAL: djnz
// DUAL-LABEL: _pointer6:
COPY(6)
COPY(7)
// ONE-LABEL: _object8:
// ONE-NOT: djnz
// ONE-LABEL: _pointer8:
COPY(8)
// ONE-LABEL: _object9:
// ONE: djnz
// ONE-LABEL: _pointer9:
COPY(9)

int main(void) {
    // CHECK: 010101a1a5a5
    check5();
    // CHECK-NEXT: 010101a1a500
    check6();
    // CHECK-NEXT: 010101a1a500
    check7();
    // CHECK-NEXT: 010101a1a500
    check8();
    // CHECK-NEXT: 010101a1a500
    check9();
    sim_exit();
    return 0;
}
