// Repeated one-bit masks share a CODE table. The two bytes overlap
// at counts 7 and 8. Count 15 sets the top bit of a 16-bit unsigned.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_mask-table.asm
// RUN: %run --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

volatile uint8_t count;
volatile uint16_t masks[5];

// ASM-LABEL: _main:
// ASM: __mcc51_masks
// ASM: movc a,@a+dptr
// ASM-NOT: djnz
// ASM: __mcc51_masks
// ASM: movc a,@a+dptr
void main(void) {
    for (uint8_t i = 0; i < 16; ++i) {
        count = i;
        masks[0] = 1u << count;
        masks[1] = 1u << (count & 7);
        masks[2] = (uint8_t)(1u << count);
        masks[3] = (uint8_t)((1u << count) >> 8);
        masks[4] = 1u << (count ^ 15);
        if (i == 0 || i == 7 || i == 8 || i == 15) {
            for (uint8_t j = 0; j < 5; ++j) sim_hex16(masks[j]);
            sim_putc('\n');
        }
    }
    // CHECK: 00010001000100008000
    // CHECK-NEXT: 00800080008000000100
    // CHECK-NEXT: 01000001000000010080
    // CHECK-NEXT: 80000080000000800001
    sim_exit();
}
