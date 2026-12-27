// Dense switches use tables of one-byte distances when the cases are in
// reach. jumptable-far.c has cases that are not. Without
// relaxation, test both ljmp entries and address entries. Cases include
// a nonzero low bound, holes that reach the default, values below and
// above the range, a 16-bit switch whose cases share an upper byte,
// a case target that takes a phi value and a default that cannot be
// reached. Every input is swept and folded
// into a checksum, alongside a few direct values.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=NEAR < %t/u0_jumptable.asm
// RUN: %run --keep %t/full --link=--no-peephole %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/full/u0_jumptable.asm
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#define UNREACHABLE()
#else
#define NOINLINE __attribute__((noinline))
#define UNREACHABLE() __builtin_unreachable()
#endif

volatile uint8_t vsel;

// A side effect in one case. Without it the values would come from a table
// instead of code (see switch-values.c).
__sbit __at(0x90) P1_0;

// Nine values from 3 to 12, one hole (8): ljmp entries.
// NEAR-LABEL: _short_table:
// NEAR: mov dptr,#_short_table$jt0
// NEAR-NEXT: movc a,@a+dptr
// NEAR-NEXT: jmp @a+dptr
// NEAR-NEXT: _short_table$jt0:
// NEAR-COUNT-10: .byte _short_table${{[0-9]+}} - _short_table$jt0
// ASM-LABEL: _short_table:
// ASM: mul ab
// ASM: jmp @a+dptr
// ASM: ljmp
static NOINLINE uint8_t short_table(uint8_t v) {
    switch (v) {
    case 3: P1_0 = 1; return 0x31;
    case 4: return 0x42;
    case 5: return 0x53;
    case 6: return 0x64;
    case 7: return 0x75;
    case 9: return 0x97;
    case 10: return 0xa8;
    case 11: return 0xb9;
    case 12: return 0xca;
    default: return 0xee;
    }
}

// Twenty values from 0x40 to 0x55 with holes at 0x45 and 0x50: address
// entries.
// NEAR-LABEL: _long_table:
// NEAR: mov dptr,#_long_table$jt0
// NEAR-NEXT: movc a,@a+dptr
// NEAR-NEXT: jmp @a+dptr
// NEAR-NEXT: _long_table$jt0:
// NEAR-COUNT-22: .byte _long_table${{[0-9]+}} - _long_table$jt0
// ASM-LABEL: _long_table:
// ASM: movc a,@a+dptr
// ASM: movc a,@a+dptr
// ASM: jmp @a+dptr
// ASM: .byte
static NOINLINE uint8_t long_table(uint8_t v) {
    switch (v) {
    case 0x40: P1_0 = 1; return 1;
    case 0x41: return 2;
    case 0x42: return 3;
    case 0x43: return 5;
    case 0x44: return 8;
    case 0x46: return 13;
    case 0x47: return 21;
    case 0x48: return 34;
    case 0x49: return 55;
    case 0x4a: return 89;
    case 0x4b: return 144;
    case 0x4c: return 233;
    case 0x4d: return 7;
    case 0x4e: return 11;
    case 0x4f: return 17;
    case 0x51: return 19;
    case 0x52: return 23;
    case 0x53: return 29;
    case 0x54: return 31;
    case 0x55: return 37;
    default: return 0;
    }
}

// A 16-bit switch whose cases all have upper byte 0x7e, plus one outlier.
// NEAR-LABEL: _wide_table:
// NEAR: jmp @a+dptr
// ASM-LABEL: _wide_table:
// ASM: jmp @a+dptr
static NOINLINE uint8_t wide_table(uint16_t v) {
    switch (v) {
    case 0x7e10: P1_0 = 1; return 'a';
    case 0x7e11: return 'b';
    case 0x7e12: return 'c';
    case 0x7e13: return 'd';
    case 0x7e14: return 'e';
    case 0x7e15: return 'f';
    case 0x7e16: return 'g';
    case 0x7e17: return 'h';
    case 0x0012: return 'z';
    default: return '-';
    }
}

// Shared targets and a phi: r arrives with different values per edge.
// NEAR-LABEL: _phi_table:
// NEAR: jmp @a+dptr
// ASM-LABEL: _phi_table:
// ASM: jmp @a+dptr
static NOINLINE uint8_t phi_table(uint8_t v, uint8_t w) {
    uint8_t r = w;
    switch (v) {
    case 1: r = (uint8_t)(w + 1); break;
    case 2: r = (uint8_t)(w + 2); break;
    case 3: break;
    case 4: r = (uint8_t)(w ^ 0xff); break;
    case 5: r = (uint8_t)(w + 1); break;
    case 6: r = 0x66; break;
    case 7: break;
    default: r = 0; break;
    }
    return (uint8_t)(r + v);
}

// The caller only passes 0..5, and the default is unreachable.
// NEAR-LABEL: _covered:
// NEAR: jmp @a+dptr
// ASM-LABEL: _covered:
// ASM: jmp @a+dptr
static NOINLINE uint8_t covered(uint8_t v) {
    switch (v) {
    case 0: P1_0 = 1; return 9;
    case 1: return 8;
    case 2: return 6;
    case 3: return 3;
    case 4: return 1;
    case 5: return 0;
    default: UNREACHABLE(); return 0;
    }
}

void main(void) {
    uint16_t acc = 0;
    uint8_t v = 0;
    do {
        acc = (uint16_t)(acc * 5 + short_table(v));
        acc = (uint16_t)(acc * 3 + long_table(v));
        acc = (uint16_t)(acc * 7 + wide_table((uint16_t)(0x7e00 | v)));
        acc = (uint16_t)(acc + phi_table(v, (uint8_t)(v + 0x20)));
    } while (++v);
    sim_hex16(acc);
    sim_putc(' ');
    sim_hex8(short_table(vsel + 8));
    sim_hex8(long_table(vsel + 0x55));
    sim_hex8(long_table(vsel + 0x3f));
    sim_putc(wide_table(0x0012));
    sim_putc(wide_table(0x7f12));
    sim_putc(wide_table(0x7e17));
    sim_putc(' ');
    for (uint8_t i = 0; i < 6; ++i) sim_putc('0' + covered(i + vsel));
    sim_putc('\n');
    // CHECK: fb0c ee2500z-h 986310
    sim_exit();
}
