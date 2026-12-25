// Two inputs on page 2 and a third stream crossing from page 4 to 5.
// Skip odd writes, then use three reads to update every output. A pair
// on different pages cannot use the same XPAGE. All exits restore it.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_xpage-three.asm
// RUN: %run --keep %t/off --link=-mcpu=sh68f90 --link=-mno-xpage %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=OFF < %t/off/u0_xpage-three.asm
// RUN: %run --link=-mcpu=sh68f90 --link=--no-peephole %s | FileCheck %s
// RUN: %run %s | FileCheck %s
#include "sim.h"

__sfr __at(0xf7) page;
volatile __xdata __at(0x0200) uint8_t x[32];
volatile __xdata __at(0x02e0) uint8_t y[32];
volatile __xdata __at(0x04f8) uint8_t z[32];
volatile __xdata __at(0x0600) uint8_t w[32];

// ASM-LABEL: _combine:
// ASM: movx a,@r0
// ASM: movx a,@r1
// ASM: movx @dptr,a
// OFF-LABEL: _combine:
// OFF-NOT: movx a,@r
// OFF: ret
__attribute__((noinline)) void combine(void) {
    for (uint8_t i = 0; i < 32; ++i) {
        uint8_t a = x[i], b = y[i];
        if (!(a & 1)) z[i] = a + b;
    }
}

// ASM-LABEL: _update:
// ASM: movx a,@r0
// ASM: movx a,@r1
// ASM: movx a,@dptr
// ASM: movx @dptr,a
__attribute__((noinline)) void update(void) {
    for (uint8_t i = 0; i < 32; ++i) {
        uint8_t a = x[i], b = y[i], c = z[i];
        if (b == 0) return;
        z[i] = a ^ b ^ c;
    }
}

// ASM-LABEL: _split:
// ASM-NOT: movx a,@r1
// ASM: ret
__attribute__((noinline)) void split(void) {
    for (uint8_t i = 0; i < 32; ++i) {
        uint8_t a = x[i], b = w[i];
        z[i] = a + b;
    }
}

void main(void) {
    for (uint8_t i = 0; i < 32; ++i) {
        x[i] = i;
        y[i] = 100 - i;
        z[i] = 55;
        w[i] = 2 * i;
    }
    page = 7;
    combine();
    uint8_t ok = page == 7;
    y[29] = 0;
    update();
    ok &= page == 7;
    for (uint8_t i = 0; i < 32; ++i) {
        uint8_t expected = i & 1 ? 55 : 100;
        if (i < 29) expected ^= i ^ (100 - i);
        ok &= z[i] == expected;
    }
    split();
    for (uint8_t i = 0; i < 32; ++i) ok &= z[i] == 3 * i;
    sim_hex8(ok && page == 7);
    // CHECK: 01
    sim_putc('\n');
    sim_exit();
}
