// A 16-bit product leaves out partial products whose factor byte is known
// to be zero, and a scaled index skips the high product when the index's
// high byte is. Both operand orders, zero-extended and sign-extended bytes,
// constants with a zero low or high byte, truncation, carries out of the
// low product, and indexed loads and stores with an 18-byte stride.
// RUN: rm -rf %t && mkdir -p %t
// RUN: %run --keep %t %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run --link=--no-peephole %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __SDCC
#define NOINLINE
#else
#define NOINLINE __attribute__((noinline))
#endif

static uint16_t hash;
NOINLINE static void mix(uint16_t v) { hash = (uint16_t)((hash << 3) ^ (hash >> 13) ^ v); }

NOINLINE static uint16_t uu(uint8_t a, uint8_t b) { return (uint16_t)(a * b); }
NOINLINE static uint16_t uw(uint8_t a, uint16_t b) { return (uint16_t)(a * b); }
NOINLINE static uint16_t wu(uint16_t a, uint8_t b) { return (uint16_t)(a * b); }
NOINLINE static uint16_t ss(int8_t a, int8_t b) { return (uint16_t)(a * b); }
NOINLINE static uint16_t su(int8_t a, uint8_t b) { return (uint16_t)(a * b); }
NOINLINE static uint16_t hi_k(uint16_t a) { return (uint16_t)(a * 0x1200u); }
NOINLINE static uint16_t k_hi(uint16_t a) { return (uint16_t)(0x0300u * a); }
NOINLINE static uint16_t k18(uint8_t a) { return (uint16_t)(a * 18u); }
NOINLINE static uint8_t lo8(uint16_t a, uint16_t b) { return (uint8_t)(a * b); }
NOINLINE static uint16_t shifted(uint8_t a, uint8_t b) { return (uint16_t)((uint16_t)(a << 8) * b); }

struct cell { uint8_t v[18]; };
__xdata struct cell grid[20];
NOINLINE static uint8_t load_u(uint8_t i, uint8_t k) { return grid[i].v[k]; }
NOINLINE static uint8_t load_s(int8_t i, uint8_t k) { return grid[10 + i].v[k]; }
NOINLINE static void store_u(uint8_t i, uint8_t k, uint8_t x) { grid[i].v[k] = x; }

static const uint8_t bytes[] = {0x00, 0x01, 0x02, 0x7f, 0x80, 0x81, 0xc3, 0xfe, 0xff};
static const uint16_t words[] = {0x0000, 0x0001, 0x00ff, 0x0100, 0x7fff, 0x8000, 0xa5c3, 0xff00, 0xffff};

void main(void) {
    for (uint8_t i = 0; i < 9; ++i)
        for (uint8_t j = 0; j < 9; ++j) {
            uint8_t a = bytes[i], b = bytes[j];
            uint16_t w = words[j];
            mix(uu(a, b));
            mix(uw(a, w));
            mix(wu(w, a));
            mix(ss((int8_t)a, (int8_t)b));
            mix(su((int8_t)a, b));
            mix(lo8(words[i], w));
            mix(shifted(a, b));
        }
    for (uint8_t j = 0; j < 9; ++j) {
        mix(hi_k(words[j]));
        mix(k_hi(words[j]));
        mix(k18(bytes[j]));
    }
    sim_hex16(hash);
    for (uint8_t i = 0; i < 20; ++i)
        for (uint8_t k = 0; k < 18; ++k) store_u(i, k, (uint8_t)(i * 31 + k * 7));
    uint16_t s = 0;
    for (uint8_t i = 0; i < 20; ++i)
        for (uint8_t k = 0; k < 18; k += 5) s = (uint16_t)(s * 3 + load_u(i, k));
    for (int8_t i = -10; i < 10; i += 3) s = (uint16_t)(s * 5 + load_s(i, 17));
    sim_hex16(s);
    sim_putc('\n'); // CHECK: 83a97d32
    sim_exit();
}
