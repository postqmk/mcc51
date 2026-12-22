// A volatile overlapping transfer observes each previous store. A
// destination that leaves the peripheral window, nonconsecutive indices,
// and results with other users must stay scalar.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t --link=-mcpu=sh68f90 %s | FileCheck %s
// RUN: FileCheck %s --check-prefix=ASM < %t/u0_xpage-order.asm
// RUN: %run --link=-mcpu=sh68f90 --link=-mno-xpage %s | FileCheck %s
// RUN: %run %s | FileCheck %s
#include "sim.h"

volatile __xdata __at(0xff80) uint8_t bytes[10];
volatile __xdata __at(0x01fd) uint8_t buf[8];

// ASM-LABEL: _chain:
// ASM: movx @r1,a
// ASM: djnz
__attribute__((noinline)) void chain(void) {
#define STEP(i) bytes[(i)+1] = bytes[i] + 1
    STEP(0); STEP(1); STEP(2); STEP(3); STEP(4); STEP(5); STEP(6);
    bytes[8] = bytes[7] + 2;
#undef STEP
}

// ASM-LABEL: _other:
// ASM-NOT: movx @r{{[01]}},a
// ASM: ret
__attribute__((noinline)) void other(void) {
    buf[0] = bytes[0]; buf[1] = bytes[1]; buf[2] = bytes[2]; buf[3] = bytes[3];
    bytes[0] = buf[3]; bytes[1] = buf[2]; bytes[2] = buf[1]; bytes[3] = buf[0];
    bytes[4] = buf[0]; bytes[5] = buf[1]; bytes[7] = buf[2]; bytes[6] = buf[3];
    bytes[0] = buf[0]; bytes[1] = buf[1]; bytes[2] = buf[2];
    uint8_t v = buf[3];
    bytes[3] = v;
    bytes[9] = v;
}

void main(void) {
    bytes[0] = 0x7a;
    chain();
    sim_hex8(bytes[7]);
    sim_hex8(bytes[8]);
    other();
    for (uint8_t i = 0; i < 10; ++i) sim_hex8(bytes[i]);
    sim_putc('\n');
    // CHECK: 81837a7b7c7d7a7b7d7c837d
    sim_exit();
}
