// Where a function returns right after a shared fragment, it jumps there
// and the fragment returns for it, and one such function runs into the
// fragment. The same fragment is called where the code goes on. A call at
// the end of a fragment is a jump too.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=--no-promote-data %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_outline-tail.asm
// RUN: %run --link=--outline-all %s | FileCheck %s
// RUN: %run --link=--no-outline %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 --link=--no-promote-data %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

uint32_t a0, a1, a2, a3;
uint16_t b0, b1, b2, b3;
volatile uint8_t count, state;
volatile uint32_t in = 0x01020304;

// ASM-LABEL: _set0:
// ASM: mov dptr,#_a0
// ASM-NEXT: [[STORE:__mcc51_of[0-9]+]]:
// ASM-NEXT: mov a,r7
// ASM: mov a,r4
// ASM-NEXT: movx @dptr,a
// ASM-NEXT: ret
NOINLINE void set0(uint32_t v) { a0 = v; }
// ASM-LABEL: _set1:
// ASM: mov dptr,#_a1
// ASM-NEXT: {{[as]jmp}} [[STORE]]
NOINLINE void set1(uint32_t v) { a1 = v; }
// ASM-LABEL: _set2:
// ASM: mov dptr,#_a2
// ASM-NEXT: {{[as]jmp}} [[STORE]]
NOINLINE void set2(uint32_t v) { a2 = v; }
// ASM-LABEL: _set3:
// ASM: mov dptr,#_a3
// ASM-NEXT: acall [[STORE]]
// ASM: ret
NOINLINE void set3(uint32_t v) {
    a3 = v;
    state = 5;
}

NOINLINE void bump(void) { count += state; }
// ASM-LABEL: _then0:
// ASM: mov dptr,#_b0
// ASM-NEXT: [[THEN:__mcc51_of[0-9]+]]:
// ASM: ajmp _bump
// ASM-LABEL: _then1:
// ASM: mov dptr,#_b1
// ASM-NEXT: ajmp [[THEN]]
#define THEN(n, object)                                                        \
    NOINLINE void n(uint16_t v) {                                              \
        object = v;                                                            \
        state = 9;                                                             \
        bump();                                                                \
    }
THEN(then0, b0)
THEN(then1, b1)
THEN(then2, b2)
THEN(then3, b3)

NOINLINE void show(void) {
    // CHECK: 0102030401020305010203060102030703080309030a030b 24
    sim_hex32(a0);
    sim_hex32(a1);
    sim_hex32(a2);
    sim_hex32(a3);
    sim_hex16(b0);
    sim_hex16(b1);
    sim_hex16(b2);
    sim_hex16(b3);
    sim_putc(' ');
    sim_hex8(count);
    sim_exit();
}

void main(void) {
    set0(in);
    set1(in + 1);
    set2(in + 2);
    set3(in + 3);
    then0((uint16_t)in + 4);
    then1((uint16_t)in + 5);
    then2((uint16_t)in + 6);
    then3((uint16_t)in + 7);
    for (;;) show();
}
