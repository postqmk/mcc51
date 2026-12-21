// Calls and long jumps become acall and ajmp only where the linked layout
// keeps the target in the 2 KiB page of the next instruction. A 2200-byte
// gap, jumped over in inline assembly, puts one callee beyond the page of
// main. Calls before the gap shorten, the call across it stays long, and a
// loop branch over an inline assembly block (sized as long) jumps with ajmp
// past a ".+4" skip. Both outcomes of every branch run.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_paged.asm
// RUN: %run --link=--no-paged-jumps --keep %t/long %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=LONG --implicit-check-not=acall --implicit-check-not=ajmp < %t/long/u0_paged.asm
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

volatile uint8_t v0 = 0, v1 = 1, v7 = 7;

static NOINLINE uint8_t near_fn(uint8_t x) { return (uint8_t)(x + 1); }

// The loop's backward branch crosses an inline assembly block, which
// counts as long, and so takes a long form; in this page, with ajmp. The
// unconditional form needs phi copies on the back edge; the counted loop
// over volatile objects has none, so its branch is conditional.
volatile uint8_t vn, vx;
static NOINLINE uint8_t loop(uint8_t n, uint8_t x) {
    do {
        __asm
            nop
        __endasm;
        x = (uint8_t)(x * 3);
    } while (--n);
    return (uint8_t)(x + 2);
}
static NOINLINE void counted(void) {
    do {
        __asm
            nop
        __endasm;
        vx = (uint8_t)(vx * 3);
    } while (--vn);
}

// A tail call to a near function.
static NOINLINE uint8_t tail(uint8_t x) { return near_fn((uint8_t)(x ^ v7)); }

static NOINLINE uint8_t far_fn(uint8_t x);

static NOINLINE void gap(void) {
    __asm
        ljmp 00001$
        .ds 2200
    00001$:
    __endasm;
}

// Static functions are laid out in order of first use, so everything main
// uses before gap() sits in its page, and far_fn() follows the gap.
// ASM-LABEL: _main:
// ASM-DAG: acall _near_fn
// ASM-DAG: lcall _far_fn
// ASM-LABEL: _loop:
// ASM: ajmp _loop$
// ASM-LABEL: _tail:
// ASM: ajmp _near_fn
// ASM-LABEL: _counted:
// ASM: .+4
// ASM-NEXT: ajmp _counted$
// LONG-LABEL: _main:
// LONG-DAG: lcall _near_fn
// LONG-DAG: lcall _far_fn
void main(void) {
    sim_hex8(near_fn(v1));
    sim_hex8(loop(v1, 5));
    sim_hex8(loop((uint8_t)(v1 + 2), 5));
    sim_hex8(tail(v1));
    vn = 4;
    vx = 1;
    counted();
    sim_hex8(vx);
    gap();
    sim_hex8(far_fn(v7));
    sim_putc('\n');
    // CHECK: 0211890751e0
    sim_exit();
}

static NOINLINE uint8_t far_fn(uint8_t x) { return (uint8_t)(x << 5 | x >> 3); }
