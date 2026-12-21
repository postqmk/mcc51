// Initialized __idata objects beyond 0x7f. A direct address up there is a
// special function register, 0x81 the stack pointer, so the startup code
// has to store through a register.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: FileCheck --check-prefix=ASM %s < %t/prog_crt0.asm
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#define ROW(x) x + 1, x + 2, x + 3, x + 4, x + 5, x + 6, x + 7, x + 8, x + 9, x + 10
__idata volatile uint8_t table[130] = {ROW(0),  ROW(10), ROW(20), ROW(30), ROW(40),  ROW(50),
                                       ROW(60), ROW(70), ROW(80), ROW(90), ROW(100), ROW(110), ROW(120)};

// ASM-NOT: mov 0x{{[89a-f][0-9a-f]}},#
// ASM: mov @r0,#0x82
// ASM-NOT: mov 0x{{[89a-f][0-9a-f]}},#
void main(void) {
    uint8_t bad = 0;
    for (uint8_t i = 0; i < sizeof table; i++)
        if (table[i] != (uint8_t)(i + 1)) bad++;
    sim_hex8(bad);
    sim_hex8((uint8_t)(__idata uint8_t *)&table[129] >= 0x80);
    sim_putc('\n'); // CHECK: 0001
    sim_exit();
}
