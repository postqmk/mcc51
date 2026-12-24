// With -mcpu=sh68f90, copies keep the destination in DPTR1, selected by
// INSCON.DPS only around each store. A timer interrupt every 97 cycles
// outlasts its period, so main advances one instruction per interrupt
// and every instruction of the copy and comparison loops is interrupted, inside the DPS
// window too. The handler uses DPTR and copies with DPTR1 itself: it saves
// and clears INSCON before anything else, and saves DPL1 and DPH1. The
// default profile and SDCC print the same.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_dual-dptr.asm
// RUN: FileCheck %s --check-prefix=CRT < %t/prog_crt0.asm
// RUN: %run --link=-mcpu=sh68f90 --link=--no-peephole %s | FileCheck %s
// RUN: %run %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
// CRT: __mcc51_start:
// CRT-NEXT: mov sp,
// CRT-NEXT: mov 0x86,#0x00
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

__sfr __at(0x89) TMOD;
__sfr __at(0x8a) TL0;
__sfr __at(0x8c) TH0;
__sbit __at(0x8c) TR0;
__sbit __at(0xa9) ET0;
__sbit __at(0xaf) EA;

__xdata uint8_t src[300], dst[300], isr_src[40], isr_dst[40];
volatile __xdata uint16_t ticks;

// ASM-LABEL: _timer0_isr$0:
// ASM-NEXT: push 0x86
// ASM-NEXT: mov 0x86,#0x00
// ASM-NEXT: push 0x84
// ASM-NEXT: push 0x85
// ASM-NEXT: push acc
// ASM: inc 0x86
// ASM-NEXT: movx @dptr,a
// ASM-NEXT: inc dptr
// ASM-NEXT: dec 0x86
// ASM: pop 0x85
// ASM-NEXT: pop 0x84
// ASM-NEXT: pop 0x86
// ASM-NEXT: reti
void timer0_isr(void) __interrupt(1) {
    ++ticks;
    for (uint8_t i = 0; i < sizeof isr_dst; ++i) isr_dst[i] = isr_src[i];
}

// ASM-LABEL: _copy:
// ASM: mov 0x84,
// ASM-NEXT: mov 0x85,
// ASM: movx a,@dptr
// ASM-NEXT: inc dptr
// ASM-NEXT: inc 0x86
// ASM-NEXT: movx @dptr,a
// ASM-NEXT: inc dptr
// ASM-NEXT: dec 0x86
// ASM-NEXT: djnz
NOINLINE void copy(__xdata uint8_t *restrict d, const __xdata uint8_t *restrict s) {
    for (uint16_t i = 0; i < 300; ++i) d[i] = s[i];
}

// ASM-LABEL: _matches:
// ASM: inc 0x86
// ASM-NEXT: movx a,@dptr
// ASM-NEXT: inc dptr
// ASM-NEXT: dec 0x86
NOINLINE uint8_t matches(void) {
    for (uint8_t i = 0; i < 32; ++i)
        if (src[i] != dst[i]) return 0;
    return 1;
}

uint16_t sum(const __xdata uint8_t *p, uint16_t n) {
    uint16_t s = 0;
    for (uint16_t i = 0; i < n; ++i) s = (uint16_t)(s * 31u + p[i]);
    return s;
}

void main(void) {
    for (uint16_t i = 0; i < sizeof src; ++i) src[i] = (uint8_t)(i * 7 + 3);
    for (uint8_t i = 0; i < sizeof isr_src; ++i) isr_src[i] = (uint8_t)(i * 13 + 5);
    TMOD = 0x02; // timer 0, 8-bit auto-reload
    TH0 = TL0 = (uint8_t)-97;
    ET0 = 1;
    EA = 1;
    TR0 = 1;
    for (uint8_t k = 0; k < 2; ++k) {
        for (uint16_t i = 0; i < sizeof dst; ++i) dst[i] = 0xee;
        copy(dst, src);
        sim_hex16(sum(dst, sizeof dst));
        sim_putc(' ');
    }
    uint8_t ok = matches();
    TR0 = 0;
    EA = 0;
    sim_hex16(sum(isr_dst, sizeof isr_dst));
    sim_putc(' ');
    sim_putc(ticks > 1000 ? 'y' : 'n');
    sim_putc('\n');
    // CHECK: 335a 335a b484 y
    sim_hex8(ok);
    // CHECK-NEXT: 01
    sim_exit();
}
