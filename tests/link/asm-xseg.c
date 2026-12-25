// Selected code relies on the XRAM addresses that mcc51 expects. Inline
// assembly that adds to an area it lays out would move objects unnoticed.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %mcc51 -c %s -o %t/a.bc
// RUN: not %mcc51 link %t/a.bc -o %t/a.hex 2>&1 | FileCheck %s
// RUN: %mcc51 -c -DAREA=XSEG %S/Inputs/asm-area.c -o %t/xseg.bc
// RUN: not %mcc51 link %t/xseg.bc -o %t/xseg.hex 2>&1 | FileCheck %s --check-prefix=SIZE
// RUN: %mcc51 -c -DAREA=XISEG %S/Inputs/asm-area.c -o %t/xiseg.bc
// RUN: not %mcc51 link %t/xiseg.bc -o %t/xiseg.hex 2>&1 | FileCheck %s --check-prefix=SIZE
// SIZE: error: {{XSEG|XISEG}} has 5 bytes instead of 0; inline assembly may not add to it
// CHECK: error: '_buffer' is at XDATA 0x0006 instead of 0x0001; inline assembly may not add to XSEG or XISEG
#include <stdint.h>

uint8_t buffer[16];
__sfr __at(0x90) P1;

void reserve(void) __naked {
    __asm
        ret
        .area XSEG (XDATA)
        .ds 5
        .area CSEG (CODE)
    __endasm;
}

void main(void) {
    reserve();
    for (;;) {
        buffer[P1 & 15] = P1;
        P1 = buffer[P1 & 15];
    }
}
