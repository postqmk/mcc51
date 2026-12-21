// Multi-byte __idata accesses with part of the value unused and the other
// registers live. R0 holds the address, so no byte may be loaded into it
// before the last access.
// RUN: %run %s | FileCheck %s
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

__idata volatile uint16_t half = 0x1234;
__idata volatile uint32_t word = 0x89abcdef;
volatile uint8_t v[7] = {1, 2, 4, 8, 16, 32, 64};

// The arguments fold to 0x7f.
static uint8_t high(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint8_t e, uint8_t f, uint8_t g) {
    uint8_t x = (uint8_t)(half >> 8);
    return a ^ b ^ c ^ d ^ e ^ f ^ g ^ x;
}

static uint8_t third(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint8_t e, uint8_t f, uint8_t g) {
    uint8_t x = (uint8_t)(word >> 16);
    return a ^ b ^ c ^ d ^ e ^ f ^ g ^ x;
}

static uint8_t through(__idata volatile uint32_t *p, uint8_t b, uint8_t c, uint8_t d, uint8_t e, uint8_t f, uint8_t g) {
    uint8_t x = (uint8_t)(*p >> 24);
    return b ^ c ^ d ^ e ^ f ^ g ^ x;
}

void main(void) {
    // 7f^12, 7f^ab, 7e^89
    sim_hex8(high(v[0], v[1], v[2], v[3], v[4], v[5], v[6]));
    sim_hex8(third(v[0], v[1], v[2], v[3], v[4], v[5], v[6]));
    sim_hex8(through(&word, v[1], v[2], v[3], v[4], v[5], v[6]));
    sim_putc('\n'); // CHECK: 6dd4f7
    word = word + half;
    sim_hex32(word);
    sim_putc('\n'); // CHECK-NEXT: 89abe023
    sim_exit();
}
