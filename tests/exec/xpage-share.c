// Copies with different sources can share the setup, loop and restore
// when the allocated instructions match. Alternate two destinations
// so a block can both restore one page and set up another.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=-mcpu=sh68f90 --link=--outline-all %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_xpage-share.asm
// RUN: %run --keep %t/off --link=-mcpu=sh68f90 --link=--no-outline %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=OFF < %t/off/u0_xpage-share.asm
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run %s | FileCheck %s
#include "sim.h"

__sfr __at(0xf7) page;
__xdata __at(0x0200) uint8_t x[32];
__xdata __at(0x0300) uint8_t y[32];
__xdata __at(0x04f0) uint8_t src[128];
volatile uint8_t seed = 7;

#define COPY(d, off) for (uint8_t i = 0; i < 32; ++i) d[i] = src[(off) + i]

// ASM-LABEL: _transfer:
// ASM: {{[al]call}} [[FIRST:__mcc51_of[0-9]+]]
// ASM: {{[al]call}} [[SECOND:__mcc51_of[0-9]+]]
// ASM: {{[al]call}} [[FIRST]]
// ASM: {{[al](call|jmp)}} [[SECOND]]
// OFF-LABEL: _transfer:
// OFF-COUNT-4: movx @r0,a
__attribute__((noinline)) void transfer(void) {
    COPY(x, 0);
    COPY(y, 32);
    sim_hex8(x[0] + y[0]);
    COPY(x, 64);
    COPY(y, 96);
}

void main(void) {
    for (uint8_t i = 0; i < 128; ++i) src[i] = seed + i;
    page = seed;
    transfer();
    sim_hex8(x[31]);
    sim_hex8(y[31]);
    sim_hex8(page);
    // CHECK: 2e668607
    sim_putc('\n');
    sim_exit();
}
