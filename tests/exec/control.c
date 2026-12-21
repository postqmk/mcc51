// Switches, loops with swapped values, selects and function pointer tables.
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

volatile uint8_t vin[8] = {0, 1, 2, 5, 9, 200, 255, 3};
volatile uint8_t count = 20, odd = 5;

static uint8_t classify(uint8_t v) {
    switch (v) {
    case 0: return 10;
    case 1: return 11;
    case 2: return 12;
    case 5: return 15;
    case 200: return 99;
    default: return 1;
    }
}

static uint16_t add(uint16_t a, uint16_t b) { return a + b; }
static uint16_t sub(uint16_t a, uint16_t b) { return a - b; }
static uint16_t mul(uint16_t a, uint16_t b) { return a * b; }
typedef uint16_t (*op_t)(uint16_t, uint16_t);
op_t ops[3] = {add, sub, mul};
static const op_t cops[3] = {mul, add, sub};

void main(void) {
    for (uint8_t i = 0; i < 8; ++i) sim_hex8(classify(vin[i]));
    sim_putc('\n'); // CHECK: 0a0b0c0f01630101

    for (uint8_t i = 0; i < 8; ++i) {
        uint8_t v = vin[i];
        sim_hex8(v > 100 ? v - 100 : v + 1);
    }
    sim_putc('\n'); // CHECK-NEXT: 010203060a649b04

    uint16_t a = 0, b = 1;
    for (uint8_t i = 0; i < count; ++i) {
        uint16_t t = a + b;
        a = b;
        b = t;
    }
    sim_hex16(a); // CHECK-NEXT: 1a6d 0201
    sim_putc(' ');
    uint8_t x = 1, y = 2;
    for (uint8_t i = 0; i < odd; ++i) {
        uint8_t t = x;
        x = y;
        y = t;
    }
    sim_hex8(x);
    sim_hex8(y);
    sim_putc('\n');

    for (uint8_t i = 0; i < 3; ++i) {
        sim_hex16(ops[i](300, 7));
        sim_putc(' ');
    }
    for (uint8_t i = 0; i < 3; ++i) {
        sim_hex16(cops[i](300, 7));
        sim_putc(' ');
    }
    sim_putc('\n'); // CHECK-NEXT: 0133 0125 0834 0834 0133 0125

    // Nested loops with break and continue.
    uint16_t n = 0;
    for (uint8_t i = 0; i < 10; ++i) {
        if (i == vin[3]) continue;
        for (uint8_t j = 0; j < 10; ++j) {
            if (j > i) break;
            n += (uint16_t)i * j;
        }
    }
    sim_hex16(n); // CHECK-NEXT: 0438
    sim_putc('\n');
    sim_exit();
}
