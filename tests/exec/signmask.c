// A comparison widened to a mask: true is all ones in every byte, also
// when the mask is a single byte.
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"
#include <stdbool.h>

volatile uint8_t a = 3, b = 5;
volatile bool flag = true;
volatile int8_t neg = -2;

void main(void) {
    sim_hex8((uint8_t)-(a < b));
    sim_hex8((uint8_t)-(a > b));
    sim_hex8((uint8_t)-!(a > b));
    sim_hex8((uint8_t)-!(a < b));
    sim_hex8((uint8_t)(a < b ? 0xff : 0));
    sim_hex8((uint8_t)(a < b ? 0 : 0xff));
    sim_hex8((uint8_t)(b & -(uint8_t)(a != 0)));
    sim_hex8((uint8_t)-flag);
    sim_putc('\n'); // CHECK: ff00ff00ff0005ff
    sim_hex16((uint16_t)-(a < b));
    sim_hex16((uint16_t)-(a > b));
    sim_hex32((uint32_t)-(int32_t)(a < b));
    sim_hex16((uint16_t)(int16_t)neg);
    sim_putc('\n'); // CHECK-NEXT: ffff0000fffffffffffe
    sim_exit();
}
