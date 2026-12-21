// Numeric XDATA addresses converted to generic pointers name the same byte
// in a static initializer, in an expression and through __xdata.
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#define RAW 0x0e10
volatile __xdata __at(RAW) uint8_t raw[4];

uint8_t *volatile direct = (uint8_t *)(__xdata uint8_t *)RAW;
uint8_t *volatile offset = (uint8_t *)(__xdata uint8_t *)(RAW + 1);
volatile uint8_t *volatile object = (volatile uint8_t *)&raw[3];
uint8_t *volatile null = (uint8_t *)(__xdata uint8_t *)0;
__xdata uint8_t *volatile back = (__xdata uint8_t *)(uint8_t *)(__xdata uint8_t *)RAW;

void main(void) {
    for (uint8_t i = 0; i < 4; ++i) raw[i] = (uint8_t)(0x51 + i);
    sim_hex8(*direct);
    sim_hex8(*offset);
    sim_hex8(*object);
    sim_hex8(*back);
    sim_hex8(null == 0);
    sim_hex8(direct == (uint8_t *)(__xdata uint8_t *)RAW);
    *direct = 0x77;
    sim_hex8(raw[0]);
    sim_putc('\n'); // CHECK: 51525451010177
    sim_exit();
}
