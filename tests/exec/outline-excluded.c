// What stays in place although it repeats: handlers and everything they
// call, critical functions, and accesses to device registers, which may
// count on what surrounds them.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=--no-promote-data %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_outline-excluded.asm
// RUN: FileCheck %s --check-prefix=SFR < %t/u0_outline-excluded.asm
// RUN: %run %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 --link=--no-promote-data %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

__sfr __at(0xa8) IE;
__sbit __at(0x89) IE0;
__sfr __at(0x90) P1;

uint32_t a0, a1, a2, a3, c0, c1, h0, h1;
volatile uint32_t in = 0x0a0b0c0d;
volatile uint8_t done;

// These share the store.
// ASM-LABEL: _plain0:
// ASM: {{call|jmp}} __mcc51_of
NOINLINE void plain0(uint32_t v) { a0 = v; }
NOINLINE void plain1(uint32_t v) { a1 = v; }
NOINLINE void plain2(uint32_t v) { a2 = v; }
NOINLINE void plain3(uint32_t v) { a3 = v; }

// ASM-LABEL: _crit0:
// ASM-NOT: __mcc51_of
// ASM: ret
// ASM-LABEL: _crit1:
// ASM-NOT: __mcc51_of
// ASM: ret
NOINLINE void crit0(uint32_t v) __critical { c0 = v; }
NOINLINE void crit1(uint32_t v) __critical { c1 = v; }

// The same unlock sequence three times.
// SFR-LABEL: _unlock0:
// SFR: mov _P1,#0x55
// SFR-NEXT: mov _P1,#0xaa
// SFR-NEXT: mov _P1,#0x33
// SFR-NEXT: mov _P1,#0xcc
// SFR-LABEL: _unlock1:
// SFR: mov _P1,#0x55
// SFR-NEXT: mov _P1,#0xaa
// SFR-NEXT: mov _P1,#0x33
// SFR-NEXT: mov _P1,#0xcc
#define UNLOCK P1 = 0x55, P1 = 0xaa, P1 = 0x33, P1 = 0xcc
NOINLINE uint8_t unlock0(uint8_t x) { UNLOCK; return x + 3; }
NOINLINE uint8_t unlock1(uint8_t x) { UNLOCK; return x ^ 3; }

// ASM-LABEL: _from_handler:
// ASM-NOT: __mcc51_of
// ASM: ret
NOINLINE void from_handler(uint32_t v) { h0 = v; }
// ASM-LABEL: _on_int0:
// ASM-NOT: __mcc51_of
// ASM: reti
void on_int0(void) __interrupt(0) {
    from_handler(0x11223344);
    h1 = h0;
    done = 1;
}

NOINLINE void show(void) {
    // CHECK: 0a0b0c0d0a0b0c0e0a0b0c0f0a0b0c100a0b0c110a0b0c121122334411223344 0601
    sim_hex32(a0);
    sim_hex32(a1);
    sim_hex32(a2);
    sim_hex32(a3);
    sim_hex32(c0);
    sim_hex32(c1);
    sim_hex32(h0);
    sim_hex32(h1);
    sim_putc(' ');
    sim_hex8(unlock0(3));
    sim_hex8(unlock1(2));
    sim_exit();
}

void main(void) {
    plain0(in);
    plain1(in + 1);
    plain2(in + 2);
    plain3(in + 3);
    crit0(in + 4);
    crit1(in + 5);
    IE = 0x81;
    IE0 = 1;
    for (;;)
        if (done) show();
}
