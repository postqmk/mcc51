// The high byte is unused through two calls. Keep the volatile read,
// but drop the high argument move. A returned argument is live even
// when the callee never writes its register.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=--no-outline --link=--no-promote-data %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_call-inputs.asm
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run --link=--demote-all %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"
#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

volatile uint16_t word = 0x1234;
volatile uint8_t flag = 1;
NOINLINE uint8_t low(uint16_t x) { return (uint8_t)x ^ 0x0f; }
NOINLINE uint8_t forward(uint16_t x) { return low(x) + 1; }
NOINLINE uint16_t keep(uint16_t x) { return flag ? x : x ^ 1; }

// ASM-LABEL: _main:
// ASM: mov dptr,#_word
// ASM-NEXT: movx a,@dptr
// ASM-NEXT: mov r7,a
// ASM-NEXT: inc dptr
// ASM-NEXT: movx a,@dptr
// ASM-NEXT: {{[al]call}} _forward
// ASM: mov r6,a
// ASM-NEXT: {{[al]call}} _keep
void main(void) {
    sim_hex8(forward(word));
    sim_hex16(keep(word));
    flag = 0;
    sim_hex16(keep(word));
    sim_putc('\n');
    // 0x34 ^ 0x0f = 0x3b, and 0x1234 ^ 1 sets the low bit.
    // CHECK: 3c12341235
    sim_exit();
}
