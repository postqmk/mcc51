// Arguments past the eighth byte arrive in internal RAM. Loading them must
// not disturb the register arguments, including the hidden pointer to a
// large result, and the result must stay inside its object.
// RUN: %run %s | FileCheck %s
// RUN: %run -O0 %s | FileCheck %s
// RUN: %run-sdcc %s | FileCheck %s
#include "sim.h"

#ifdef __MCC51__
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

typedef struct { uint8_t a[9]; } nine_t;
typedef struct { uint8_t a[8]; } eight_t;
struct guarded { uint8_t before[8]; nine_t v; uint8_t after[8]; };

volatile uint8_t one = 1, vk = 11;
struct guarded g;

static NOINLINE nine_t split(uint32_t a, uint32_t b) {
    nine_t t = {{(uint8_t)a, (uint8_t)(a >> 8), (uint8_t)(a >> 16), (uint8_t)(a >> 24), (uint8_t)b,
                 (uint8_t)(b >> 8), (uint8_t)(b >> 16), (uint8_t)(b >> 24), 9}};
    return t;
}
static NOINLINE eight_t eight(uint32_t x, uint32_t y) {
    eight_t t;
    for (uint8_t i = 0; i < 4; ++i) {
        t.a[i] = (uint8_t)x;
        x >>= 8;
        t.a[i + 4] = (uint8_t)y;
        y >>= 8;
    }
    return t;
}
static NOINLINE nine_t nested(uint32_t x, uint32_t y, uint8_t z) {
    nine_t w;
    eight_t t = eight(y, x);
    for (uint8_t i = 0; i < 8; ++i) w.a[i] = t.a[i];
    w.a[8] = z;
    return w;
}
// Every argument byte used at once: eight in registers, five behind them.
static NOINLINE uint8_t weigh(uint8_t a, uint16_t b, uint32_t c, uint8_t d, uint32_t e, uint8_t f) {
    return (uint8_t)(a + 2 * (uint8_t)b + 3 * (uint8_t)(b >> 8) + 5 * (uint8_t)c + 7 * (uint8_t)(c >> 24) + 11 * d +
                     13 * (uint8_t)e + 17 * (uint8_t)(e >> 24) + 19 * f);
}

static void dump(const uint8_t *p, uint8_t n) {
    while (n--) sim_hex8(*p++);
    sim_putc('\n');
}

void main(void) {
    for (uint8_t i = 0; i < 8; ++i) g.before[i] = g.after[i] = 0xcc;
    g.v = split(0x04030200UL + one, 0x08070604UL + one);
    dump(g.before, 25);
    // CHECK: cccccccccccccccc010203040506070809cccccccccccccccc
    g.v = nested(0x04030201UL + vk, 0x08070605UL + vk, vk);
    dump(g.before, 25);
    // CHECK-NEXT: cccccccccccccccc100607080c0203040bcccccccccccccccc
    sim_hex8(weigh(one, (uint16_t)(0x0301 + one), 0x05000003UL + one, (uint8_t)(5 + one), 0x09000006UL + one,
                   (uint8_t)(7 + one)));
    sim_putc('\n'); // CHECK-NEXT: 13
    sim_exit();
}
