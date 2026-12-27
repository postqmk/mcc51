// A jump table holds distances of one byte. A case that starts before the
// table or more than 255 bytes behind it goes through a jump that follows
// the entries. The assembler does not report a distance that is too long,
// and the size of inline assembly is unknown, so a function with any keeps
// the older forms. Every case is reached and leaves its own mark.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=--no-outline %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_jumptable-far.asm
// RUN: %run %s | FileCheck %s
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

volatile __xdata uint8_t x[16];
volatile uint8_t n;

// Some 40 bytes that differ from those of any other case.
#define FILL(k) x[k & 7] = k; x[(k + 3) & 7] = k ^ 0x55; x[(k + 5) & 7] += k; x[(k + 1) & 7] ^= k + 9; x[8] += k

// ASM-LABEL: _far_cases:
// ASM: _far_cases$jt0:
// ASM: .byte _far_cases$jt0$0 - _far_cases$jt0
// ASM: _far_cases$jt0$0:
// ASM-NEXT: ljmp _far_cases$
NOINLINE void far_cases(uint8_t v) {
    switch (v) {
    case 0: FILL(1); break;
    case 1: FILL(18); break;
    case 2: FILL(35); break;
    case 3: FILL(52); break;
    case 4: FILL(69); break;
    case 5: FILL(86); break;
    case 6: FILL(103); break;
    case 7: FILL(120); break;
    case 8: FILL(137); break;
    case 9: x[9] = 4; break;
    case 10: x[9] = 5; break;
    case 11: x[9] = 6; break;
    }
}

// Some cases go straight back to the head of the loop.
NOINLINE uint8_t loop(const __code uint8_t *p) {
    uint8_t r = 0;
    for (;;) {
        ++n;
        switch (*p++) {
        case 0: return r;
        case 1: x[10] = r; r += 3; break;
        case 2: r ^= 0x40; break;
        case 3: break;
        case 4: break;
        case 5: x[11] = r; r = (uint8_t)(r << 1); break;
        case 6: break;
        case 7: x[12] = r; --r; break;
        }
    }
}

// ASM-LABEL: _with_asm:
// ASM-NOT: .byte {{.*}} - _with_asm$jt0
// ASM-LABEL: _main:
NOINLINE void with_asm(uint8_t v) {
    switch (v) {
    case 0: x[13] = 7; break;
    case 1: x[13] = 9; __asm__("nop\n\tnop"); break;
    case 2: x[13] = 12; break;
    case 3: x[13] += 5; break;
    case 4: x[13] ^= 0x31; break;
    case 5: x[14] = 1; break;
    case 6: x[14] = 2; break;
    }
}

const __code uint8_t steps[] = {1, 2, 3, 5, 9, 7, 4, 6, 200, 1, 5, 0};

void main(void) {
    uint8_t i, k;
    for (i = 0; i < 15; ++i) x[i] = 0;
    for (i = 0; i < 14; ++i) {
        uint16_t sum = 0;
        far_cases(i);
        for (k = 0; k < 10; ++k) sum = (uint16_t)(sum * 5 + x[k]);
        sim_hex16(sum);
        sim_putc(' ');
    }
    sim_putc('\n');
    sim_hex8(loop(steps));
    sim_hex8(n);
    sim_hex8(x[10]);
    sim_hex8(x[11]);
    sim_hex8(x[12]);
    for (i = 0; i < 8; ++i) with_asm(i);
    sim_hex8(x[13]);
    sim_hex8(x[14]);
    sim_putc('\n');
    // Python: the same steps on a list of bytes.
    // CHECK: e389 8c57 7ab2 b390 17e0 9add 9e43 e2fe 1782 1786 1787 1788 1788 1788
    // CHECK: 100c8588862002
    sim_exit();
}
