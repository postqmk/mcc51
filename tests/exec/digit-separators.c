// C23 digit separators in pairs, around a brace, before a
// __critical block. Inside the block EA must read 0.
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
#include "sim.h"

__sbit __at(0xaf) EA;
volatile uint16_t v = 5000, w;

void main(void) {
    uint8_t in;
    EA = 1;
    if (v > 1'000) { w = 2'000; }
    w += 0x1'0'0 - 0xf0;
    __critical { in = EA; }
    sim_hex16(w);
    sim_hex8(in);
    sim_hex8(EA);
    sim_putc('\n'); // CHECK: 07e00001
    sim_exit();
}
