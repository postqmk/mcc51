// The upper byte of a sum that only takes a carry: "clr a; addc a,X" is a
// byte shorter than "mov a,X; addc a,#0" and leaves the same carry for the
// byte above it. X is a register, a frame slot or a volatile byte, which is
// still read once.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=--no-outline %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_carry-first.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

__data volatile uint8_t high;

// ASM-LABEL: _add16:
// ASM-NOT: addc a,#0x00
// ASM: clr a
// ASM-NEXT: addc a,r6
// ASM: ret
NOINLINE uint16_t add16(uint16_t a, uint8_t b) { return a + b; }

// Each byte passes its carry on.
// ASM-LABEL: _add32:
// ASM-NOT: addc a,#0x00
// ASM: ret
NOINLINE uint32_t add32(uint32_t a, uint8_t b) { return a + b; }

// ASM-LABEL: _add_volatile:
// ASM: _high
// ASM-NOT: _high
// ASM: ret
NOINLINE uint8_t add_volatile(uint8_t a, uint8_t b) {
    uint8_t h = high;
    return (uint8_t)(((uint16_t)((uint16_t)h << 8) + a + b) >> 8);
}

static const uint32_t values[] = {0, 1, 0xff, 0x100, 0xfeff, 0xffff, 0x10000, 0xfffffe, 0xffffff, 0x7fffffff, 0xfffffffe, 0xffffffff};
volatile uint8_t zero;

void main(void) {
    uint32_t sum = 0;
    for (uint8_t i = 0; i < sizeof values / sizeof values[0]; ++i)
        for (uint8_t b = 0; b < 4; ++b) {
            uint8_t add = (uint8_t)(b == 3 ? 255 : b) + zero;
            sum = (sum << 5 | sum >> 27) ^ add32(values[i], add);
            sum = (sum << 3 | sum >> 29) ^ add16((uint16_t)values[i], add);
            high = (uint8_t)values[i];
            sum += add_volatile((uint8_t)values[i], add);
        }
    // CHECK: 07e8020b
    sim_hex32(sum);
    sim_putc('\n');
    sim_hex32(add32(0xffffff + (uint32_t)zero, 1));
    // CHECK: 01000000
    sim_exit();
}
