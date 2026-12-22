// Absolute objects defined with __at in one unit and declared extern,
// without an address, in another that the link reads first. The link
// used to keep the first declaration and lose the address.
// RUN: %run %s %S/Inputs/absolute-extern-def.c | FileCheck %s
// RUN: %run %S/Inputs/absolute-extern-def.c %s | FileCheck %s
// RUN: %run-sdcc %s %S/Inputs/absolute-extern-def.c | FileCheck %s
#include "sim.h"

extern uint8_t __data flags;
extern uint16_t __data limit;
extern volatile uint8_t __xdata regs[2];
void define_values(void);

void main(void) {
    define_values();
    flags |= 0x80;
    limit += 2;
    regs[1] = 0x5a;
    // Read back through the fixed addresses of the defining unit.
    sim_hex8(*(volatile __idata uint8_t *)0x30); // CHECK: 81
    sim_putc(' ');
    sim_hex8(*(volatile __idata uint8_t *)0x31);
    sim_hex8(*(volatile __idata uint8_t *)0x32); // CHECK-SAME: 3601
    sim_putc(' ');
    sim_hex8(*(volatile __xdata uint8_t *)0x0201); // CHECK-SAME: 5a
    sim_putc('\n');
    sim_exit();
}
