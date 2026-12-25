// Copy in both directions. The first slice ends at 0x02ff inside a
// larger array, the other crosses a page. Guard bytes and XPAGE survive.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_xpage-copy.asm
// RUN: %run --keep %t/off --link=-mcpu=sh68f90 --link=-mno-xpage %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=OFF < %t/off/u0_xpage-copy.asm
// RUN: %run --link=-mcpu=sh68f90 --link=--no-peephole %s | FileCheck %s
// RUN: %run %s | FileCheck %s
#include "sim.h"

__sfr __at(0xf7) page;
__xdata __at(0x02df) uint8_t x[34];
__xdata __at(0x04f0) uint8_t y[34];
volatile uint8_t seed = 7;

// ASM-LABEL: _send:
// ASM: movx a,@r0
// ASM-NEXT: movx @dptr,a
// ASM: inc r0
// ASM: mov 0xf7,
// OFF-LABEL: _send:
// OFF: inc 0x86
__attribute__((noinline)) void send(void) {
    for (uint8_t i = 1; i <= 32; ++i) y[i] = x[i];
}

// ASM-LABEL: _receive:
// ASM: movx a,@dptr
// ASM-NEXT: movx @r0,a
// ASM: inc r0
// ASM: mov 0xf7,
// OFF-LABEL: _receive:
// OFF: inc 0x86
__attribute__((noinline)) void receive(void) {
    for (uint8_t i = 1; i <= 32; ++i) x[i] = y[i];
}

void main(void) {
    for (uint8_t i = 0; i < 34; ++i) {
        x[i] = seed + i;
        y[i] = 0x55;
    }
    page = 9;
    send();
    uint8_t ok = page == 9 && y[0] == 0x55 && y[33] == 0x55;
    for (uint8_t i = 1; i <= 32; ++i) {
        ok &= y[i] == 7 + i;
        y[i] ^= 0x80;
    }
    receive();
    ok &= page == 9 && x[0] == 7 && x[33] == 40;
    for (uint8_t i = 1; i <= 32; ++i) ok &= x[i] == 135 + i;
    sim_hex8(ok);
    // CHECK: 01
    sim_putc('\n');
    sim_exit();
}
