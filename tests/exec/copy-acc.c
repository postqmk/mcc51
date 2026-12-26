// A value copied to a second place and then loaded into A goes through A
// instead. MCS-51 has no mov between two registers, so the copy needed a
// direct address. A copy from or to a volatile byte keeps its accesses.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=--no-outline %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_copy-acc.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

__data volatile uint8_t from, to;

// v changes on one path only, so it needs a register of its own.
// ASM-LABEL: _pick:
// ASM: mov a,r7
// ASM-NEXT: mov r5,a
// ASM-NEXT: jnz
NOINLINE uint8_t pick(uint8_t v, uint8_t w) {
    if (v == 0) v = w;
    return (uint8_t)((uint8_t)(v << 1) ^ w);
}

// One read of from, one write of to, and to is read back.
// ASM-LABEL: _move:
// ASM: mov _to,_from
// ASM-NEXT: mov a,_to
// ASM-NOT: _from
// ASM: ret
NOINLINE uint8_t move(void) {
    to = from;
    return (uint8_t)(to + 1);
}

volatile uint8_t zero;

void main(void) {
    sim_hex8(pick(zero, 0x21));
    sim_hex8(pick(zero + 0x40, 0x21));
    sim_hex8(pick(zero + 0xff, 0x0f));
    from = 0x7f + zero;
    sim_hex8(move());
    // 0x42^0x21, 0x80^0x21, 0xfe^0x0f, 0x80
    // CHECK: 63a1f180
    sim_exit();
}
