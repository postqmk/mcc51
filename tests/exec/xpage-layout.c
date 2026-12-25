// The first unit would force the small indexed array across 0x0100.
// Put the indexed unit first without wasting a byte of XRAM. Both
// initialized arrays must keep the correct XINIT bytes after the swap.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=-mcpu=sh68f90 %s %S/Inputs/xpage-layout.c | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u1_xpage-layout.asm
// RUN: %run --link=-mcpu=sh68f90 --link=-mno-xpage %s %S/Inputs/xpage-layout.c | FileCheck %s
// RUN: %run %s %S/Inputs/xpage-layout.c | FileCheck %s
#include "sim.h"

volatile __xdata uint8_t large[240] = {23};
extern volatile __xdata uint8_t small[32];
uint8_t read_at(uint8_t i);

// ASM-LABEL: _read_at:
// ASM: mov dph,#(_small >> 8)
void main(void) {
    sim_hex8(large[0]);
    sim_hex8(read_at(large[0]));
    sim_hex8(read_at(large[1]));
    sim_hex16((uint16_t)large + (uint16_t)small - ((uint16_t)large < (uint16_t)small ? 240 : 32));
    sim_putc('\n');
    // CHECK: 172a180002
    sim_exit();
}
