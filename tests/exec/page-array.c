// The high address byte of an array in XRAM is a constant if the array lies
// within one 256-byte page. The index can then have 8 or 16 bits and come
// with an offset or a sign. XRAM starts at 0x0001, so first is at 0x0001,
// crosses is at 0x00c9 and last is at 0x0191. An array with initial values
// follows them. Every element of each is written and read, forwards and
// backwards from the end, and none may land in another array.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=--no-outline %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_page-array.asm
// RUN: %run %s | FileCheck %s
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

uint8_t first[200];
uint8_t crosses[200];
uint8_t last[100];
uint8_t preset[4] = {1, 2, 3, 4};

// ASM-LABEL: _put_first:
// ASM: add a,#_first
// ASM-NEXT: mov dpl,a
// ASM-NEXT: mov dph,#(_first >> 8)
NOINLINE void put_first(uint8_t i, uint8_t v) { first[i] = v; }

// ASM-LABEL: _put_crosses:
// ASM: add a,#_crosses
// ASM-NEXT: mov dpl,a
// ASM-NEXT: clr a
// ASM-NEXT: addc a,#(_crosses >> 8)
NOINLINE void put_crosses(uint8_t i, uint8_t v) { crosses[i] = v; }

// ASM-LABEL: _put_last:
// ASM: mov dph,#(_last >> 8)
NOINLINE void put_last(uint8_t i, uint8_t v) { last[i] = v; }

// ASM-LABEL: _first_from_end:
// ASM: mov dph,#(_first >> 8)
NOINLINE uint8_t first_from_end(int16_t i) { return (first + 199)[i]; }

// ASM-LABEL: _crosses_from_end:
// ASM: addc a,#((_crosses + 0x00c7) >> 8)
NOINLINE uint8_t crosses_from_end(int16_t i) { return (crosses + 199)[i]; }

// ASM-LABEL: _last_from_end:
// ASM: mov dph,#(_last >> 8)
NOINLINE uint8_t last_from_end(int16_t i) { return (last + 99)[i]; }

NOINLINE uint8_t bump(uint16_t i) { return preset[i] += 0x10; }

void main(void) {
    for (uint8_t i = 0; i < 200; ++i) put_first(i, i ^ 0x11);
    for (uint8_t i = 0; i < 200; ++i) put_crosses(i, i ^ 0x22);
    for (uint8_t i = 0; i < 100; ++i) put_last(i, i ^ 0x44);
    uint8_t wrong = 0;
    for (uint8_t i = 0; i < 200; ++i) {
        if (first_from_end((int16_t)i - 199) != (uint8_t)(i ^ 0x11)) ++wrong;
        if (crosses_from_end((int16_t)i - 199) != (uint8_t)(i ^ 0x22)) ++wrong;
    }
    for (uint8_t i = 0; i < 100; ++i)
        if (last_from_end((int16_t)i - 99) != (uint8_t)(i ^ 0x44)) ++wrong;
    sim_hex8(wrong);
    sim_putc(' ');
    for (uint8_t i = 0; i < 4; ++i) sim_hex8(bump(i));
    sim_putc('\n');
    // CHECK: 00 11121314
    sim_exit();
}
