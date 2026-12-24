// add a,acc doubles A. When a register R0-R7 is known to equal A, add a,rN
// does the same in one byte. Copies in both directions, a carry into the
// next byte, an unrelated register write in between, and a register that
// stops being equal to A, over all byte values and 16-bit edges.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_acc-reuse.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

volatile uint8_t in8, in8b;
volatile uint16_t in16;

// ASM-LABEL: _dbl8:
// ASM: mov a,r7
// ASM-NEXT: add a,r7
// ASM-NOT: add a,acc
// ASM: ret
NOINLINE uint8_t dbl8(uint8_t v) { return (uint8_t)(v + v); }

// The high byte takes the carry.
// ASM-LABEL: _shl16:
// ASM: add a,r7
// ASM-NEXT: mov r7,a
// ASM-NEXT: mov a,r6
// ASM-NEXT: rlc a
NOINLINE uint16_t shl16(uint16_t v) { return (uint16_t)(v << 1); }

NOINLINE uint16_t keep(uint8_t v) { return (uint16_t)((uint8_t)(v << 1) * 256u + v); }

// Keep both incoming arguments in their ABI registers. The copy of v
// in R5 can change on the zero path, so A must be reloaded at the join.
// ASM-LABEL: _lost:
// ASM-NEXT: _lost$0:
// ASM-NEXT: mov r5,0x07
// ASM-NEXT: mov a,r7
// ASM-NEXT: jnz _lost$2
// ASM: mov r5,0x06
// ASM-NEXT: _lost$2:
// ASM-NEXT: mov a,r5
// ASM-NEXT: add a,r5
// ASM-NEXT: xrl a,r6
NOINLINE uint8_t lost(uint8_t v, uint8_t w) {
    if (v == 0) v = w;
    return (uint8_t)((uint8_t)(v << 1) ^ w);
}

// Here one register can hold both v and its next value.
NOINLINE uint8_t next(uint8_t v, uint8_t w) {
    uint8_t t = v;
    v = (uint8_t)(w ^ 0x5a);
    return (uint8_t)((uint8_t)(v << 1) ^ t);
}

// A is copied to a register, then doubled.
// ASM-LABEL: _tora:
// ASM: mov [[T:r[0-7]]],a
// ASM-NEXT: add a,[[T]]
NOINLINE uint16_t tora(uint8_t v, uint8_t w) {
    uint8_t a = (uint8_t)(v ^ w);
    return (uint16_t)((uint8_t)(a << 1) * 256u + a);
}

// An unrelated register write between the copy and the add.
// ASM-LABEL: _tora2:
// ASM: mov [[U:r[0-7]]],a
// ASM-NEXT: mov r6,#0x00
// ASM-NEXT: add a,[[U]]
NOINLINE uint16_t tora2(uint8_t v, uint8_t w) {
    uint8_t a = (uint8_t)(v + w);
    uint16_t r = (uint16_t)a << 1;
    return (uint16_t)(r ^ a);
}

static uint16_t sum;
static void mix(uint16_t v) { sum = (uint16_t)((sum << 3 | sum >> 13) ^ v); }

static const uint16_t edges[] = {0x0000, 0x0001, 0x007f, 0x0080, 0x00ff, 0x0100,
                                 0x7fff, 0x8000, 0x80ff, 0xff00, 0xfffe, 0xffff};

// Exercise the R7 form above and its indirect entry on the same inputs.
static uint8_t (*volatile via_pointer)(uint8_t) = dbl8;

void main(void) {
    for (uint16_t i = 0; i < 256; ++i) {
        in8 = (uint8_t)i;
        in8b = (uint8_t)(i * 37 + 11);
        if (via_pointer(in8) != dbl8(in8)) sim_exit();
        mix(dbl8(in8));
        mix(keep(in8));
        mix(lost(in8, in8b));
        mix(next(in8, in8b));
        mix(tora(in8, in8b));
        mix(tora2(in8, in8b));
    }
    for (uint8_t i = 0; i < sizeof edges / sizeof edges[0]; ++i) {
        in16 = edges[i];
        mix(shl16(in16));
    }
    sim_hex16(sum);
    sim_putc('\n');
    // CHECK: f41c
    sim_exit();
}
